# Recovery (LevelDB)

> Note này đọc sau [storage.md](../storage/storage.md) và [lsm.md](../lsm/lsm.md). Từ storage.md cần header của một record log ([mục 5.2](../storage/storage.md#52-ghi-log-và-chèn-memtable)), định dạng MANIFEST ([mục 6](../storage/storage.md#6-manifest-và-versionedit)), cách đổi `CURRENT` ([mục 3.3](../storage/storage.md#33-cập-nhật-current)) và các lỗi khi mở ([mục 3.5](../storage/storage.md#35-lỗi-khi-mở-database)). Từ lsm.md cần flush khi mở ([mục 4.4](../lsm/lsm.md#44-flush-khi-mở-database)) và cách xoá log cũ ([mục 4.3](../lsm/lsm.md#43-xoá-log-cũ)). Lab crash thật ở mục 5 làm theo cách của [lab mất điện trong note recovery của SQLite](../../sqlite/recovery/recovery.md#34-crash-ứng-dụng-và-mất-điện). Note này viết về cách LevelDB 1.23 dựng lại trạng thái sau crash. Bên đọc log (`log::Reader`) quyết định byte nào thành record và byte nào bị bỏ (mục 2). `DB::Open` replay MANIFEST và log (mục 3). `reuse_logs` biến một đuôi log hỏng thành chỗ hỏng giữa file (mục 4). Mục 5 làm sập cả kernel để xem trên đĩa còn lại gì. `RepairDB` dựng lại database từ các file còn sót (mục 6). Mục 7 là bài toán của IndexedDB trong Chromium.
>
> Điều đáng ngạc nhiên nhất: một lần crash có thể làm mất dữ liệu của phiên chạy sau nó, phiên đã đóng sạch. Với `reuse_logs` bật, như Chromium đặt trên desktop, lần mở sau crash dùng tiếp log cũ và ghi nối ngay sau đuôi hỏng mà bên đọc vừa lặng lẽ bỏ qua. Ở lab VM của mục 5.4, sau một lần OS crash, phiên 2 ghi 40 key rồi đóng sạch. Phiên 3 mở với `paranoid_checks` bật, như IndexedDB, thì `Open` lỗi ở cả 3 lần chạy. Tắt `paranoid_checks` thì `Open` trả OK nhưng mất 24, 8 hay 4 trong 40 key đó.
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, x86-64, g++ 11.4, cmake 3.25.2, Python 3.10 và strace 5.16. Thư mục lab nằm trên ZFS (OpenZFS 2.2.2) trên NVMe, trừ hai lab crash thật chạy trong một VM có cấu hình ghi ở mục 5. Note này không đo hiệu năng. Các mốc thời gian của sự kiện ở mục 5 ghi kèm số lần chạy. LevelDB là source ở tag `1.23`, build bằng cmake bản Release, tắt test và benchmark, không có snappy và thư viện crc32c. Chương trình tạo table đặt `compression = kNoCompression`. Chương trình nào kế thừa một lớp của LevelDB thì build thêm `-fno-rtti` ([storage.md mục 8](../storage/storage.md#8-sai-lầm-thường-gặp)). Chương trình nào đọc thành viên private bằng `#define private public` thì build thêm `-DNDEBUG` như thư viện, để bố cục `DBImpl` khớp. Chromium đọc ở tag `155.0.8059.39`.

## 1. Ý chính cần nắm

> Khôi phục của LevelDB là replay. `DB::Open` đọc `CURRENT` để biết MANIFEST nào đang dùng, áp lần lượt mọi `VersionEdit` trong MANIFEST để có tập table, rồi đọc lại các log chưa flush vào memtable. Hai loại file được xử lý ngược nhau. MANIFEST phải nguyên vẹn, một record hỏng là `Open` lỗi. Log thì được đọc dễ dãi hơn: record hỏng bị bỏ và `Open` vẫn trả OK, trừ khi bật `paranoid_checks`. Bên đọc log coi phần cụt ở cuối file là dấu vết của một lần ghi dở, nên bỏ nó mà không báo. Chỗ hỏng nằm trước cuối file thường bị báo, và phần còn lại của block 32 KiB bị bỏ theo. Mục 2.3 chạy cả các ngoại lệ. Vùng byte 0 và byte type bằng 5 hay 6 có thể bị bỏ mà không báo, kể cả giữa file. Type lạ khác chỉ làm mất một record, còn CRC sai ở block cuối vẫn bị báo. Với `reuse_logs`, lần mở sau ghi nối ngay sau đuôi cụt, nên đuôi đó thành chỗ hỏng giữa file và có thể làm mất dữ liệu của một phiên đã đóng sạch (mục 4, 5.4). Với `sync=false`, process chết không mất gì. Trên guest ext4 của mục 5, OS crash mất mọi `Put` chưa được writeback rồi commit qua journal, và cửa sổ mất đó dài tới khoảng 55 s ở mục 5.4.

- **Là gì**: các quy tắc LevelDB 1.23 dùng để dựng lại trạng thái từ file trên đĩa sau khi process chết hay máy sập. Note đi qua định dạng log và bên đọc log (mục 2), các bước khôi phục trong `DB::Open` (mục 3), `reuse_logs` (mục 4), crash thật trong VM (mục 5) và `RepairDB` (mục 6).
- **Để làm gì**: biết chính xác sau một lần crash thì lần ghi nào còn, lần nào mất, khi nào `Open` lỗi, và khi nào dữ liệu mất mà không có dòng nào báo. Ở lab mục 5.1, 200 `Put` với `sync=false` còn đủ khi chỉ process bị kill, nhưng mất cả 200 khi kernel sập ngay sau đó. Với `sync=true`, cả 200 còn trong cả hai trường hợp.
- **Vì sao dễ dùng sai**: nhiều kết quả OK che một lần mất dữ liệu. Một vùng byte 0 giữa log làm bên đọc bỏ phần còn lại của block mà không báo, kể cả khi bật `paranoid_checks` (mục 2.3). Đuôi log sau một lần OS crash ở mục 5.4 có đúng vùng như vậy. Log không đọc được bị bỏ qua, rồi bị chính lần mở đó xoá (mục 3.3). `RepairDB` không kiểm checksum của log, nên đưa value hỏng vào database mà không báo (mục 6.2). Mất `CURRENT`, chạy `RepairDB` rồi OS crash ngay sau đó có thể làm mất lần đổi tên thành `CURRENT`. Mở với `create_if_missing=true` lúc đó trả OK và xoá hết table (mục 6.7).

## 2. Định dạng log

Log và MANIFEST dùng chung một định dạng record. Header 7 byte của một record (CRC có mask, độ dài, type) đã viết ở [storage.md mục 5.2](../storage/storage.md#52-ghi-log-và-chèn-memtable). Mục 2.1 là cách writer chia một batch lớn thành nhiều mảnh trong các block 32 KiB. Mục 2.2 là các quy tắc của bên đọc. Mục 2.3 chạy từng quy tắc trên một file log bị làm hỏng đúng một chỗ.

### 2.1. Block, mảnh và trailer

File log chia thành block 32768 byte để bên đọc có chỗ bắt đầu lại sau một đoạn hỏng. Gặp chỗ hỏng, nó bỏ phần còn lại của block rồi đọc tiếp từ block sau ([`doc/log_format.md` dòng 59-62](https://github.com/google/leveldb/blob/1.23/doc/log_format.md?plain=1#L59-L62)). Để mỗi block bắt đầu bằng một header, header không bao giờ nằm vắt qua hai block, và batch nào dài hơn chỗ còn lại của block thì bị chia thành nhiều mảnh (fragment). Writer làm việc này trong vòng lặp của [`Writer::AddRecord`](https://github.com/google/leveldb/blob/1.23/db/log_writer.cc#L34-L80):

1. Tính `leftover = 32768 - block_offset_`, số byte còn lại trong block. Nếu `leftover < 7`, writer lấp chỗ đó bằng byte 0 (trailer) rồi sang block mới (dòng 44-54).
2. Mảnh dài `min(left, avail)`, với `avail = 32768 - block_offset_ - 7` và `left` là số byte batch chưa ghi (dòng 59-60).
3. Chọn type (dòng 62-72): mảnh vừa là đầu vừa là cuối là FULL (1), mảnh đầu là FIRST (2), mảnh cuối là LAST (4), còn lại là MIDDLE (3).
4. [`EmitPhysicalRecord`](https://github.com/google/leveldb/blob/1.23/db/log_writer.cc#L82-L108) gọi `Append(header)`, `Append(payload)`, rồi `Flush()`. Với env mặc định, hai `Append` vào buffer trong process và `Flush` ghi cả hai bằng một `write()` ([`util/env_posix.cc` dòng 265-345](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L265-L345)).
5. Lặp tới khi hết batch. Vòng `do ... while` chạy ít nhất một lần, nên batch rỗng vẫn thành một record FULL độ dài 0.

Quy tắc ở bước 1 có một ca biên. Khi block còn đúng 7 byte, `7 < 7` sai nên writer không lấp trailer. Lúc đó `avail = 0`, mảnh dài 0, và nếu batch còn dữ liệu thì writer ghi một mảnh FIRST chỉ có header. Lần lặp sau thấy `leftover = 0`, sang block mới, và ghi phần còn lại thành LAST hay MIDDLE.

Chương trình dưới đây tạo database mới, ghi 12 batch rồi đóng. Mỗi batch là một `Put` với key một chữ cái và value là chữ hoa của key lặp lại. Cỡ value được chọn để gặp đủ mọi trường hợp của writer. Một parser Python đọc file log mà không dùng code LevelDB, tính lại CRC32C của từng record, rồi ghép các mảnh thành batch. Một script khác mô phỏng `AddRecord` để tính bố cục dự tính. Output so bố cục thật với bố cục dự tính, và so offset của từng batch với `leveldbutil dump`.

<details>
<summary>Code (logfmt.cpp)</summary>

```cpp
// Create a fresh LevelDB 1.23 database without compression, write 12
// single-Put batches with default WriteOptions (sync = false), close it and
// print the size of db/000003.log. Closing does not flush the memtable, so
// all 12 batches stay in that log.
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//   -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//   logfmt.cpp leveldb-1.23/build/libleveldb.a -o logfmt
// Run: rm -rf db && ./logfmt
#include <cctype>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "leveldb/db.h"
#include "leveldb/env.h"

int main() {
  const std::vector<std::pair<std::string, size_t>> puts = {
      {"a", 100},   {"b", 40000}, {"c", 100},   {"d", 100},
      {"e", 100},   {"f", 24984}, {"g", 70000}, {"h", 100},
      {"i", 28110}, {"j", 1000},  {"k", 100},   {"l", 100}};

  leveldb::Options opts;
  opts.create_if_missing = true;
  opts.compression = leveldb::kNoCompression;
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(opts, "db", &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  for (const auto& p : puts) {
    std::string value(p.second, static_cast<char>(std::toupper(p.first[0])));
    s = db->Put(leveldb::WriteOptions(), p.first, value);
    if (!s.ok()) {
      std::printf("put %s: %s\n", p.first.c_str(), s.ToString().c_str());
      return 1;
    }
  }
  delete db;

  uint64_t size = 0;
  s = leveldb::Env::Default()->GetFileSize("db/000003.log", &size);
  std::printf("puts %zu, db/000003.log %llu bytes (%s)\n", puts.size(),
              static_cast<unsigned long long>(size), s.ToString().c_str());
  return 0;
}
```

</details>

<details>
<summary>Code (parse_log.py)</summary>

```python
# Parse a LevelDB 1.23 .log file without LevelDB code. Check CRC32C on the
# standard vector, then walk 32 KiB blocks: print every physical record
# (offset, block, type, length, stored CRC, recomputed masked CRC), every
# trailer with its bytes, then the logical records rebuilt from
# FULL/FIRST/MIDDLE/LAST with the single Put inside each WriteBatch.
# Run: python3 -I parse_log.py db/000003.log
import struct
import sys

BLOCK = 32768
HEADER = 7
NAMES = {0: "ZERO", 1: "FULL", 2: "FIRST", 3: "MIDDLE", 4: "LAST"}
OPS = {0: "del", 1: "put"}

def make_table():
    table = []
    for i in range(256):
        c = i
        for _ in range(8):
            if c & 1:
                c = (c >> 1) ^ 0x82F63B78
            else:
                c >>= 1
        table.append(c)
    return table

TABLE = make_table()

def crc32c(data):
    c = 0xFFFFFFFF
    for b in data:
        c = TABLE[(c ^ b) & 0xFF] ^ (c >> 8)
    return c ^ 0xFFFFFFFF

def mask(c):
    return ((((c >> 15) | (c << 17)) & 0xFFFFFFFF) + 0xA282EAD8) & 0xFFFFFFFF

def varint(buf, pos):
    shift = 0
    value = 0
    while True:
        b = buf[pos]
        pos += 1
        value |= (b & 0x7F) << shift
        if b < 0x80:
            return value, pos
        shift += 7

def read_physical(data):
    phys = []
    pos = 0
    while pos < len(data):
        left = BLOCK - pos % BLOCK
        if left < HEADER:
            print("off=%6d blk=%d TRAILER len=%d bytes=%s"
                  % (pos, pos // BLOCK, left, data[pos:pos + left].hex()))
            pos += left
            continue
        crc, length, kind = struct.unpack_from("<IHB", data, pos)
        payload = data[pos + HEADER:pos + HEADER + length]
        calc = mask(crc32c(bytes([kind]) + payload))
        if calc == crc:
            verdict = "ok"
        else:
            verdict = "BAD"
        print("off=%6d blk=%d %-6s len=%5d crc=%08x calc=%08x %s"
              % (pos, pos // BLOCK, NAMES.get(kind, "?"), length, crc, calc, verdict))
        phys.append((pos, kind, payload))
        pos += HEADER + length
    return phys, pos

def assemble(phys):
    records = []
    start = None
    parts = []
    for off, kind, payload in phys:
        if kind == 1:
            records.append((off, payload))
        elif kind == 2:
            start, parts = off, [payload]
        elif kind == 3:
            parts.append(payload)
        elif kind == 4:
            parts.append(payload)
            records.append((start, b"".join(parts)))
    return records

def main():
    print("crc32c('123456789') = %08x" % crc32c(b"123456789"))
    data = open(sys.argv[1], "rb").read()
    print("file bytes %d, blocks %d" % (len(data), (len(data) + BLOCK - 1) // BLOCK))
    phys, end = read_physical(data)
    records = assemble(phys)
    print("physical %d, logical %d, end %d" % (len(phys), len(records), end))
    for off, rec in records:
        seq, count = struct.unpack_from("<QI", rec, 0)
        tag = rec[12]
        klen, pos = varint(rec, 13)
        key = rec[pos:pos + klen].decode()
        pos += klen
        vlen, pos = varint(rec, pos)
        value = rec[pos:pos + vlen]
        same = value == key.upper().encode() * vlen
        print("rec off=%6d len=%5d seq=%2d count=%d op=%s key=%s vlen=%5d value=%s*%d %s"
              % (off, len(rec), seq, count, OPS.get(tag, "?"), key, vlen,
                 key.upper(), vlen, "match" if same else "DIFF"))

main()
```

</details>

<details>
<summary>Code (layout.py)</summary>

```python
# Simulate log::Writer::AddRecord (db/log_writer.cc) for 12 single-Put
# batches and print the expected physical layout: offset, type, payload
# length, sequence and key. Batch payload = 12 + 1 + varint(klen) + key
# + varint(vlen) + value.
# Run: python3 -I layout.py
BLOCK = 32768
HEADER = 7
PUTS = [("a", 100), ("b", 40000), ("c", 100), ("d", 100), ("e", 100),
        ("f", 24984), ("g", 70000), ("h", 100), ("i", 28110), ("j", 1000),
        ("k", 100), ("l", 100)]

def varint_len(n):
    size = 1
    while n >= 0x80:
        n >>= 7
        size += 1
    return size

def batch_len(key, vlen):
    return 12 + 1 + varint_len(len(key)) + len(key) + varint_len(vlen) + vlen

def main():
    pos = 0
    for seq, (key, vlen) in enumerate(PUTS, start=1):
        left = batch_len(key, vlen)
        begin = True
        while True:
            leftover = BLOCK - pos % BLOCK
            if leftover < HEADER:
                print("off=%6d TRAILER len=%d" % (pos, leftover))
                pos += leftover
            avail = BLOCK - pos % BLOCK - HEADER
            frag = min(left, avail)
            end = left == frag
            if begin and end:
                kind = "FULL"
            elif begin:
                kind = "FIRST"
            elif end:
                kind = "LAST"
            else:
                kind = "MIDDLE"
            print("off=%6d %-6s len=%5d seq=%2d key=%s" % (pos, kind, frag, seq, key))
            pos += HEADER + frag
            left -= frag
            begin = False
            if left == 0:
                break
    print("file bytes %d, blocks %d, last block %d bytes"
          % (pos, (pos + BLOCK - 1) // BLOCK, pos - (pos - 1) // BLOCK * BLOCK))

main()
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include logfmt.cpp leveldb-1.23/build/libleveldb.a -o logfmt
rm -rf db && ./logfmt
# -> puts 12, db/000003.log 165110 bytes (OK)
ls db | LC_ALL=C sort
# -> 000003.log
# -> CURRENT
# -> LOCK
# -> LOG
# -> MANIFEST-000002
python3 -I parse_log.py db/000003.log
# -> crc32c('123456789') = e3069283
# -> file bytes 165110, blocks 6
# -> off=     0 blk=0 FULL   len=  116 crc=b4f02fac calc=b4f02fac ok
# -> off=   123 blk=0 FIRST  len=32638 crc=9a0df6ad calc=9a0df6ad ok
# -> off= 32768 blk=1 LAST   len= 7380 crc=61135516 calc=61135516 ok
# -> off= 40155 blk=1 FULL   len=  116 crc=550bd02b calc=550bd02b ok
# -> off= 40278 blk=1 FULL   len=  116 crc=10b7c798 calc=10b7c798 ok
# -> off= 40401 blk=1 FULL   len=  116 crc=60c8f6db calc=60c8f6db ok
# -> off= 40524 blk=1 FULL   len=25002 crc=6bf45679 calc=6bf45679 ok
# -> off= 65533 blk=1 TRAILER len=3 bytes=000000
# -> off= 65536 blk=2 FIRST  len=32761 crc=e4119e15 calc=e4119e15 ok
# -> off= 98304 blk=3 MIDDLE len=32761 crc=bbdca951 calc=bbdca951 ok
# -> off=131072 blk=4 LAST   len= 4496 crc=182f80e2 calc=182f80e2 ok
# -> off=135575 blk=4 FULL   len=  116 crc=1a2bf938 calc=1a2bf938 ok
# -> off=135698 blk=4 FULL   len=28128 crc=6c2b6813 calc=6c2b6813 ok
# -> off=163833 blk=4 FIRST  len=    0 crc=e9d05164 calc=e9d05164 ok
# -> off=163840 blk=5 LAST   len= 1017 crc=70bff2c3 calc=70bff2c3 ok
# -> off=164864 blk=5 FULL   len=  116 crc=a9c169fc calc=a9c169fc ok
# -> off=164987 blk=5 FULL   len=  116 crc=7e05318f calc=7e05318f ok
# -> physical 16, logical 12, end 165110
# -> rec off=     0 len=  116 seq= 1 count=1 op=put key=a vlen=  100 value=A*100 match
# -> rec off=   123 len=40018 seq= 2 count=1 op=put key=b vlen=40000 value=B*40000 match
# -> rec off= 40155 len=  116 seq= 3 count=1 op=put key=c vlen=  100 value=C*100 match
# -> rec off= 40278 len=  116 seq= 4 count=1 op=put key=d vlen=  100 value=D*100 match
# -> rec off= 40401 len=  116 seq= 5 count=1 op=put key=e vlen=  100 value=E*100 match
# -> rec off= 40524 len=25002 seq= 6 count=1 op=put key=f vlen=24984 value=F*24984 match
# -> rec off= 65536 len=70018 seq= 7 count=1 op=put key=g vlen=70000 value=G*70000 match
# -> rec off=135575 len=  116 seq= 8 count=1 op=put key=h vlen=  100 value=H*100 match
# -> rec off=135698 len=28128 seq= 9 count=1 op=put key=i vlen=28110 value=I*28110 match
# -> rec off=163833 len= 1017 seq=10 count=1 op=put key=j vlen= 1000 value=J*1000 match
# -> rec off=164864 len=  116 seq=11 count=1 op=put key=k vlen=  100 value=K*100 match
# -> rec off=164987 len=  116 seq=12 count=1 op=put key=l vlen=  100 value=L*100 match
python3 -I layout.py
# -> off=     0 FULL   len=  116 seq= 1 key=a
# -> off=   123 FIRST  len=32638 seq= 2 key=b
# -> off= 32768 LAST   len= 7380 seq= 2 key=b
# -> off= 40155 FULL   len=  116 seq= 3 key=c
# -> off= 40278 FULL   len=  116 seq= 4 key=d
# -> off= 40401 FULL   len=  116 seq= 5 key=e
# -> off= 40524 FULL   len=25002 seq= 6 key=f
# -> off= 65533 TRAILER len=3
# -> off= 65536 FIRST  len=32761 seq= 7 key=g
# -> off= 98304 MIDDLE len=32761 seq= 7 key=g
# -> off=131072 LAST   len= 4496 seq= 7 key=g
# -> off=135575 FULL   len=  116 seq= 8 key=h
# -> off=135698 FULL   len=28128 seq= 9 key=i
# -> off=163833 FIRST  len=    0 seq=10 key=j
# -> off=163840 LAST   len= 1017 seq=10 key=j
# -> off=164864 FULL   len=  116 seq=11 key=k
# -> off=164987 FULL   len=  116 seq=12 key=l
# -> file bytes 165110, blocks 6, last block 1270 bytes
python3 -I parse_log.py db/000003.log | sed -n 's/^off= *\([0-9]*\) blk=[0-9] \([A-Z]*\) *len= *\([0-9]*\).*/\1 \2 \3/p' > phys.txt
python3 -I layout.py | sed -n 's/^off= *\([0-9]*\) \([A-Z]*\) *len= *\([0-9]*\).*/\1 \2 \3/p' > plan.txt
wc -l < plan.txt && diff phys.txt plan.txt && echo layout same
# -> 17
# -> layout same
xxd -s 0 -l 7 db/000003.log
# -> 00000000: ac2f f0b4 7400 01                        ./..t..
xxd -s 7 -l 16 db/000003.log
# -> 00000007: 0100 0000 0000 0000 0100 0000 0101 6164  ..............ad
xxd -s 123 -l 7 db/000003.log
# -> 0000007b: adf6 0d9a 7e7f 02                        ....~..
xxd -s 32768 -l 7 db/000003.log
# -> 00008000: 1655 1361 d41c 04                        .U.a...
xxd -s 65520 -l 16 db/000003.log
# -> 0000fff0: 4646 4646 4646 4646 4646 4646 4600 0000  FFFFFFFFFFFFF...
xxd -s 163828 -l 16 db/000003.log
# -> 00027ff4: 4949 4949 4964 51d0 e900 0002 c3f2 bf70  IIIIIdQ........p
leveldb-1.23/build/leveldbutil dump db/000003.log > dump.txt
wc -l < dump.txt && grep -- '^--- offset' dump.txt
# -> 24
# -> --- offset 0; sequence 1
# -> --- offset 123; sequence 2
# -> --- offset 40155; sequence 3
# -> --- offset 40278; sequence 4
# -> --- offset 40401; sequence 5
# -> --- offset 40524; sequence 6
# -> --- offset 65536; sequence 7
# -> --- offset 135575; sequence 8
# -> --- offset 135698; sequence 9
# -> --- offset 163833; sequence 10
# -> --- offset 164864; sequence 11
# -> --- offset 164987; sequence 12
grep -- '^--- offset' dump.txt | sed 's/^--- offset \([0-9]*\); sequence \([0-9]*\)$/\1 \2/' > util.txt
python3 -I parse_log.py db/000003.log | sed -n 's/^rec off= *\([0-9]*\) .* seq= *\([0-9]*\) .*/\1 \2/p' > mine.txt
wc -l < mine.txt && diff util.txt mine.txt && echo dump same
# -> 12
# -> dump same
```

</details>

Parser đọc 16 record vật lý và một trailer, mọi CRC đều đúng, và ghép được 12 batch. Bố cục thật trùng từng dòng với mô phỏng (`layout same`), và offset cùng sequence của 12 batch trùng với `leveldbutil dump` (`dump same`). Bảng dưới đây gom bố cục đó theo batch:

<div align="center">

| Key | Value (byte) | Payload batch (byte) | Record vật lý (offset: type, độ dài payload) |
|:---|---:|---:|:---|
| `a` | 100 | 116 | 0: FULL 116 |
| `b` | 40000 | 40018 | 123: FIRST 32638; 32768: LAST 7380 |
| `c`, `d`, `e` | 100 | 116 | 40155, 40278, 40401: FULL 116 |
| `f` | 24984 | 25002 | 40524: FULL 25002, rồi trailer 3 byte ở 65533 |
| `g` | 70000 | 70018 | 65536: FIRST 32761; 98304: MIDDLE 32761; 131072: LAST 4496 |
| `h` | 100 | 116 | 135575: FULL 116 |
| `i` | 28110 | 28128 | 135698: FULL 28128 |
| `j` | 1000 | 1017 | 163833: FIRST 0; 163840: LAST 1017 |
| `k`, `l` | 100 | 116 | 164864, 164987: FULL 116 |

</div>

Hình dưới đây vẽ lại bảng trên theo block, mỗi hàng một block, để thấy chỗ batch bị chia và chỗ có trailer:

<p align="center">
  <img src="images/log_blocks.svg" alt="Sáu block của file log: batch b chia FIRST và LAST qua block 0 và 1, trailer 3 byte cuối block 1, batch g chia ba mảnh qua block 2 tới 4, mảnh FIRST rỗng cuối block 4 và mảnh LAST của j ở đầu block 5">
</p>

Payload của một batch một `Put` gồm 12 byte header batch (sequence fixed64, count fixed32), 1 byte type, varint độ dài key (1 byte), key 1 byte, varint độ dài value và value. Value dưới 128 byte cần varint 1 byte, dưới 16384 cần 2 byte, các value lớn hơn ở đây cần 3 byte:

```bash
python3 -c 'print([(k, n, 12 + 1 + 1 + 1 + (n.bit_length() + 6) // 7 + n) for k, n in [("a", 100), ("j", 1000), ("f", 24984), ("i", 28110), ("b", 40000), ("g", 70000)]])'
# -> [('a', 100, 116), ('j', 1000, 1017), ('f', 24984, 25002), ('i', 28110, 28128), ('b', 40000, 40018), ('g', 70000, 70018)]
```

Mỗi offset trong bảng là offset trước cộng header 7 byte và payload. Record `a` chiếm 123 byte, nên `b` bắt đầu ở 123, và block 0 còn `32768 - 123 - 7 = 32638` byte cho payload FIRST. Phần còn lại của `b` thành LAST 7380 byte ở đầu block 1. `f` kết thúc ở 65533, block 1 còn 3 byte, ít hơn một header, nên writer ghi 3 byte 0. `g` dài hơn hai block nên có MIDDLE. `i` kết thúc ở 163833, block 4 còn đúng 7 byte, nên `j` bắt đầu bằng một FIRST rỗng:

```bash
python3 -c 'B = 32768; print(7 + 116, B - 123 - 7, 40018 - 32638, B + 7 + 7380, 40524 + 7 + 25002, 2 * B - 65533, 70018 - 2 * (B - 7), 135698 + 7 + 28128, 5 * B - 163833, 164987 + 123)'
# -> 123 32638 7380 40155 65533 3 4496 163833 7 165110
```

Offset của batch `j` mà `leveldbutil dump` in là 163833, offset của mảnh FIRST rỗng, không phải 163840. Bên đọc lấy offset của batch ở mảnh đầu tiên của nó ([`db/log_reader.cc` dòng 108-121](https://github.com/google/leveldb/blob/1.23/db/log_reader.cc#L108-L121)).

Bảng dưới đây tách byte của hai header trong hex dump của Output: header của `a` ở offset 0 và mảnh FIRST rỗng ở 163833. CRC và độ dài là little-endian ([`db/log_writer.cc` dòng 88-96](https://github.com/google/leveldb/blob/1.23/db/log_writer.cc#L88-L96)).

<div align="center">

| Offset | Byte | Trường | Giá trị | Bên đọc kiểm |
|---:|:---|:---|:---|:---|
| 0-3 | `ac 2f f0 b4` | CRC có mask | `b4f02fac` | CRC32C của type và payload, sau khi bỏ mask |
| 4-5 | `74 00` | Độ dài payload | 116 | 7 + độ dài không vượt phần còn lại của buffer |
| 6 | `01` | Type | FULL | Có là 1-4 không, và có hợp với mảnh trước không |
| 163833-163836 | `64 51 d0 e9` | CRC có mask | `e9d05164` | Như trên, CRC chỉ phủ một byte type |
| 163837-163838 | `00 00` | Độ dài payload | 0 | Như trên |
| 163839 | `02` | Type | FIRST | Như trên |

</div>

CRC trong header là CRC32C của byte type nối payload, rồi được mask: xoay phải 15 bit và cộng `0xa282ead8` ([`util/crc32c.h` dòng 22-38](https://github.com/google/leveldb/blob/1.23/util/crc32c.h#L22-L38)). Parser trong Output tính lại CRC của mọi record và ra đúng giá trị trên đĩa. Mảnh FIRST rỗng không có payload, nên CRC của nó chỉ phụ thuộc byte type `02`. Mọi mảnh FIRST rỗng trong mọi log LevelDB vì vậy mang cùng CRC `e9d05164`:

```bash
python3 -c '
t = []
for i in range(256):
    c = i
    for _ in range(8):
        if c & 1:
            c = (c >> 1) ^ 0x82F63B78
        else:
            c >>= 1
    t.append(c)
def crc(d):
    c = 0xFFFFFFFF
    for b in d:
        c = t[(c ^ b) & 0xFF] ^ (c >> 8)
    return c ^ 0xFFFFFFFF
def mask(c):
    return ((((c >> 15) | (c << 17)) & 0xFFFFFFFF) + 0xA282EAD8) & 0xFFFFFFFF
z = crc(bytes([2]))
print("empty FIRST raw %08x masked %08x" % (z, mask(z)))
'
# -> empty FIRST raw b34623a6 masked e9d05164
```

### 2.2. Quy tắc của bên đọc

Bên đọc phải phân biệt hai thứ trông giống nhau: đuôi của một lần ghi dở lúc crash, và byte hỏng giữa file. LevelDB dùng hai quy tắc. Thiếu byte ở cuối file thì coi như ghi dở và bỏ mà không báo. Hỏng trước cuối file thì báo và bỏ cả phần còn lại của block. Các bước dưới đây cho thấy hai quy tắc đó không phủ hết. Vùng byte 0 bị bỏ mà không báo cả khi nằm giữa file (bước 4). Byte type bằng 5 hay 6 với CRC đúng có thể bị bỏ lặng lẽ, còn type lạ khác chỉ làm mất đúng record đó (cuối mục này). CRC sai thì bị báo cả ở block cuối (bước 5). Bên đọc có hai tầng. `ReadPhysicalRecord` đọc từng block 32768 byte vào `buffer_` và trả một record vật lý. Một lần đọc được ít hơn 32768 byte nghĩa là đã tới block cuối, và cờ `eof_` được bật ([dòng 202-203](https://github.com/google/leveldb/blob/1.23/db/log_reader.cc#L202-L203)). Ngoài type 1-4, hàm còn trả hai giá trị nội bộ: `kEof = 5` và `kBadRecord = 6` ([`db/log_reader.h` dòng 64-73](https://github.com/google/leveldb/blob/1.23/db/log_reader.h#L64-L73)). `ReadRecord` gọi nó và ghép các mảnh thành batch.

Trong mục này, báo là gọi `Reporter::Corruption(bytes, status)` ([dòng 178-187](https://github.com/google/leveldb/blob/1.23/db/log_reader.cc#L178-L187)). Lời báo mang số byte bị bỏ, và hiện ra thành dòng `dropping N bytes` trong `LOG`. Bên đọc không tự quyết định `Open` có lỗi hay không. Reporter của `DB::Open` quyết định việc đó theo `paranoid_checks` (mục 3.5).

[`ReadPhysicalRecord`](https://github.com/google/leveldb/blob/1.23/db/log_reader.cc#L189-L271) kiểm theo thứ tự sau:

1. **Buffer còn dưới 7 byte.** Chưa tới block cuối thì phần còn lại là trailer: xoá buffer và đọc block kế (dòng 191-205). Lần đọc lỗi thì báo 32768 byte, tức hằng `kBlockSize` chứ không phải số byte chưa đọc, rồi trả `kEof` (dòng 197-201). Đã tới block cuối thì đó là header cụt: trả `kEof`, không báo (dòng 206-213).
2. **Đọc header.** Độ dài là byte 4-5, type là byte 6 (dòng 217-221).
3. **`7 + độ dài` vượt phần còn lại của buffer** (dòng 222-233). Chưa tới block cuối thì báo `bad record length` với số byte bằng phần còn lại của buffer, xoá buffer, trả `kBadRecord`. Đã tới block cuối thì coi như writer chết giữa chừng: trả `kEof`, không báo.
4. **Type 0 và độ dài 0**: xoá buffer, trả `kBadRecord`, không báo (dòng 235-241). Comment nói record như vậy do code ghi bằng mmap trong `env_posix.cc` tạo ra, vì code đó cấp phát trước (preallocate) các vùng của file. Env POSIX của 1.23 ghi bằng `write()` ([`util/env_posix.cc` dòng 332-345](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L332-L345)), không còn writer mmap, nhưng nhánh này vẫn chạy với mọi vùng toàn byte 0.
5. **CRC sai**: báo `checksum mismatch` với số byte bằng phần còn lại của buffer, xoá buffer, trả `kBadRecord` (dòng 243-257). Comment ở dòng 248-251 nói lý do bỏ cả buffer: chính trường độ dài có thể là chỗ hỏng, và tin nó để nhảy tới record sau thì có thể đọc nhầm một mẩu dữ liệu trông giống record.
6. Bỏ record khỏi buffer và trả type cùng payload (dòng 259-269).

Hình dưới đây là các nhánh đó. Ba nhánh màu đỏ gọi reporter, các nhánh màu xám bỏ dữ liệu mà không báo gì:

<p align="center">
  <img src="images/reader_rules.svg" alt="Sơ đồ quyết định của ReadPhysicalRecord: buffer dưới 7 byte, độ dài vượt buffer, type 0 độ dài 0, CRC sai; nhánh cuối file trả kEof không báo, các nhánh hỏng giữa file báo lỗi và bỏ cả buffer">
</p>

"Bỏ phần còn lại của buffer" nghĩa là bỏ tới hết block, vì buffer chứa đúng một block. Số byte trong mọi dòng `dropping` của mục 2.3 vì vậy tính từ đầu record hỏng tới hết block chứa nó.

[`ReadRecord`](https://github.com/google/leveldb/blob/1.23/db/log_reader.cc#L56-L174) giữ hai trạng thái: `in_fragmented_record` (đang ghép một batch nhiều mảnh) và `scratch` (các mảnh đã gom). Mỗi giá trị trả về được xử lý theo bảng sau:

<div align="center">

| Nhận được | Đang ghép | Hành động | Báo lỗi |
|:---|:---:|:---|:---|
| FULL | không | trả batch | không |
| FULL | có | bỏ phần đã gom, trả batch | `partial record without end(1)` nếu phần đã gom khác rỗng |
| FIRST | không | bắt đầu gom | không |
| FIRST | có | bỏ phần đã gom, gom lại từ mảnh này | `partial record without end(2)` nếu phần đã gom khác rỗng |
| MIDDLE | không | bỏ mảnh | `missing start of fragmented record(1)` |
| MIDDLE | có | nối vào | không |
| LAST | không | bỏ mảnh | `missing start of fragmented record(2)` |
| LAST | có | nối vào, trả batch | không |
| `kEof` | bất kỳ | bỏ phần đã gom, kết thúc | không |
| `kBadRecord` | có | bỏ phần đã gom | `error in middle of record` |
| `kBadRecord` | không | đọc tiếp | không |
| Type khác | bất kỳ | bỏ mảnh và phần đã gom | `unknown record type %u` |

</div>

Cột "Báo lỗi" chỉ tính lời báo của chính `ReadRecord`. `kBadRecord` đến từ bước 3, 4 hay 5 của `ReadPhysicalRecord`, nơi lời báo nếu có đã xảy ra, hoặc từ một record có byte type bằng 6 mà bước 6 trả về.

Hai dòng `partial record without end` chỉ báo khi phần đã gom khác rỗng. Comment ở dòng 94-97 nói lý do: writer của các bản cũ có thể ghi một FIRST rỗng ở cuối block rồi ghi FULL hay FIRST ở đầu block sau. Với writer 1.23, FIRST rỗng ở cuối block 4 của mục 2.1 được nối bằng mảnh LAST, nên bảng trên ghép `j` bình thường.

Bảng có hai chỗ dễ bỏ sót, cả hai được chạy ở mục 2.3:

- **`kEof` và `kBadRecord` dùng chung miền giá trị với type.** `kEof` là `kMaxRecordType + 1`, tức 5, vì `kMaxRecordType = kLastType = 4` ([`db/log_format.h` dòng 14-25](https://github.com/google/leveldb/blob/1.23/db/log_format.h#L14-L25)). Một record có byte type bằng 5 và CRC đúng được `ReadRecord` hiểu là hết file, nên bên đọc dừng lặng lẽ (ca 9). Byte type bằng 6 trùng `kBadRecord`. Không đang gom thì record đó bị bỏ lặng lẽ (ca 16). Đang gom thì `ReadRecord` báo `error in middle of record` (ca 17).
- **Byte type đọc qua `char` có dấu.** Dòng 220 gán `header[6]`, kiểu `const char`, vào `unsigned int`. Trên x86-64 `char` có dấu, nên byte `0x85` thành -123 rồi thành $2^{32} - 123 = 4294967173$. Trường độ dài thì có `& 0xff` ở dòng 218-219 nên không bị. Số lạ này chỉ đổi con số in trong `LOG`, nhánh chạy vẫn là `default`.

### 2.3. Các ca hỏng

Chương trình dưới đây dựng lại đúng file log của mục 2.1. Với mỗi ca, nó chép database, đổi đúng một chỗ trong file log, rồi mở hai lần, một lần với `paranoid_checks` tắt và một lần bật, mỗi lần trên một bản chép mới. Riêng ca 18 không đổi byte nào: một `EnvWrapper` làm lần `Read` thứ hai trên file log trả `IOError`. Nó in status của `Open`, các key còn, sequence cuối và các dòng `LOG` của lần mở. Ba ca đã chạy ở [storage.md mục 5.2](../storage/storage.md#52-ghi-log-và-chèn-memtable) (CRC sai trong file 26 byte, record dưới 12 byte, tag lạ trong batch) không lặp lại ở đây.

<details>
<summary>Code</summary>

```cpp
// Damage exactly one spot of a LevelDB 1.23 log file, reopen the database
// with paranoid_checks off and on, and show what log::Reader did: the LOG
// lines, the bytes it reported, the writes that survived and what Open
// returned. Every run starts from a fresh copy of the same base database.
// One case leaves the file intact and makes the second Read of the log fail.
// Build and run (-fno-rtti because libleveldb.a has no RTTI):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     damage.cpp leveldb-1.23/build/libleveldb.a -o damage
//   ./damage
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

#include "db/log_format.h"
#include "db/snapshot.h"
#include "db/write_batch_internal.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/write_batch.h"
#include "util/coding.h"
#include "util/crc32c.h"

namespace fs = std::filesystem;

const std::string BASE = "base";
const std::string WORK = "db";
const std::string LOG_FILE = "db/000003.log";
const std::string KEYS = "abcdefghijkl";
const int SIZES[12] = {100,   40000, 100,   100,  100, 24984,
                       70000, 100,   28110, 1000, 100, 100};
const size_t BLOCK = leveldb::log::kBlockSize;
const size_t HEADER = leveldb::log::kHeaderSize;

std::string read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void write_file(const std::string& path, const std::string& data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(data.data(), data.size());
}

void check(const leveldb::Status& s) {
  if (!s.ok()) {
    std::printf("error: %s\n", s.ToString().c_str());
    std::exit(1);
  }
}

std::string value_of(char key, int size) {
  return std::string(size, static_cast<char>(std::toupper(key)));
}

void make_base() {
  fs::remove_all(BASE);
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  leveldb::DB* db = nullptr;
  check(leveldb::DB::Open(opt, BASE, &db));
  for (size_t i = 0; i < KEYS.size(); i++) {
    check(db->Put(leveldb::WriteOptions(), std::string(1, KEYS[i]),
                  value_of(KEYS[i], SIZES[i])));
  }
  delete db;
}

const char* type_name(int t) {
  switch (t) {
    case leveldb::log::kFullType:
      return "FULL";
    case leveldb::log::kFirstType:
      return "FIRST";
    case leveldb::log::kMiddleType:
      return "MIDDLE";
    case leveldb::log::kLastType:
      return "LAST";
    default:
      return "?";
  }
}

// Walk the physical records and print one line per record, with the
// sequence and first key of the logical record it belongs to.
void print_layout(const std::string& f) {
  struct phys {
    size_t off;
    int type;
    size_t len;
    int group;
  };
  std::vector<phys> recs;
  std::vector<std::string> payloads;
  std::string acc;
  int group = 0;
  size_t pos = 0;
  while (pos < f.size()) {
    size_t left = BLOCK - pos % BLOCK;
    if (left < HEADER) {
      recs.push_back({pos, -1, left, -1});
      pos += left;
      continue;
    }
    if (pos + HEADER > f.size()) break;
    size_t len = (f[pos + 4] & 0xff) | ((f[pos + 5] & 0xff) << 8);
    int type = f[pos + 6] & 0xff;
    recs.push_back({pos, type, len, group});
    acc.append(f, pos + HEADER, len);
    if (type == leveldb::log::kFullType || type == leveldb::log::kLastType) {
      payloads.push_back(acc);
      acc.clear();
      group++;
    }
    pos += HEADER + len;
  }
  for (const phys& r : recs) {
    if (r.type < 0) {
      std::printf("trailer off=%-6zu len=%zu\n", r.off, r.len);
      continue;
    }
    const std::string& p = payloads[r.group];
    uint64_t seq = leveldb::DecodeFixed64(p.data());
    // payload: seq(8) count(4) tag(1) keylen varint (1 byte here) key
    char key = p[14];
    std::printf("%-6s off=%-6zu len=%-5zu seq=%-2llu key=%c\n",
                type_name(r.type), r.off, r.len,
                static_cast<unsigned long long>(seq), key);
  }
  std::printf("file size=%zu\n", f.size());
}

std::string hex(const std::string& s) {
  std::string out;
  char buf[4];
  for (unsigned char c : s) {
    std::snprintf(buf, sizeof(buf), "%s%02x", out.empty() ? "" : " ", c);
    out += buf;
  }
  return out;
}

std::string patch(std::string& f, size_t off, const std::string& bytes) {
  std::string old = f.substr(off, bytes.size());
  f.replace(off, bytes.size(), bytes);
  char buf[64];
  std::snprintf(buf, sizeof(buf), "off %zu-%zu: ", off, off + bytes.size() - 1);
  return buf + hex(old) + " -> " + hex(bytes);
}

std::string truncate_to(std::string& f, size_t size) {
  std::string d = "size " + std::to_string(f.size()) + " -> " +
                  std::to_string(size);
  f.resize(size);
  return d;
}

std::string zero_range(std::string& f, size_t from, size_t to) {
  std::fill(f.begin() + from, f.begin() + to + 1, '\0');
  return "off " + std::to_string(from) + "-" + std::to_string(to) + ": " +
         std::to_string(to - from + 1) + " bytes -> 00";
}

std::string flip_bit(std::string& f, size_t off) {
  std::string b(1, static_cast<char>(f[off] ^ 0x01));
  return patch(f, off, b);
}

// A header with a correct masked CRC over (type byte + payload).
std::string make_header(int type, const std::string& payload) {
  std::string t(1, static_cast<char>(type));
  uint32_t crc = leveldb::crc32c::Extend(leveldb::crc32c::Value(t.data(), 1),
                                         payload.data(), payload.size());
  std::string h;
  leveldb::PutFixed32(&h, leveldb::crc32c::Mask(crc));
  h.push_back(static_cast<char>(payload.size() & 0xff));
  h.push_back(static_cast<char>(payload.size() >> 8));
  h += t;
  return h;
}

std::string retype(std::string& f, size_t off, int type) {
  size_t len = (f[off + 4] & 0xff) | ((f[off + 5] & 0xff) << 8);
  std::string payload = f.substr(off + HEADER, len);
  return patch(f, off, make_header(type, payload));
}

std::string replace_last_of_b(std::string& f) {
  leveldb::WriteBatch b;
  b.Put("x", std::string(7363, 'X'));
  leveldb::WriteBatchInternal::SetSequence(&b, 100);
  std::string payload = leveldb::WriteBatchInternal::Contents(&b).ToString();
  std::string header = make_header(leveldb::log::kFullType, payload);
  std::string old = f.substr(32768, HEADER);
  f.replace(32768, HEADER + payload.size(), header + payload);
  return "off 32768-" + std::to_string(32768 + HEADER + payload.size() - 1) +
         ": LAST(b) -> FULL(x seq 100, payload " +
         std::to_string(payload.size()) + "), header " + hex(old) + " -> " +
         hex(header);
}

std::string pad_zero(std::string& f) {
  size_t old = f.size();
  size_t want = (old + 4095) / 4096 * 4096;
  f.append(want - old, '\0');
  return "size " + std::to_string(old) + " -> " + std::to_string(want) +
         " (+" + std::to_string(want - old) + " zero bytes)";
}

// A log file whose second Read (block 1) fails with an IO error.
class fail_file : public leveldb::SequentialFile {
 public:
  explicit fail_file(leveldb::SequentialFile* base) : base_(base) {}
  ~fail_file() override { delete base_; }
  leveldb::Status Read(size_t n, leveldb::Slice* result,
                       char* scratch) override {
    reads_++;
    if (reads_ == 2) {
      *result = leveldb::Slice();
      return leveldb::Status::IOError("injected read error");
    }
    return base_->Read(n, result, scratch);
  }
  leveldb::Status Skip(uint64_t n) override { return base_->Skip(n); }

 private:
  leveldb::SequentialFile* base_;
  int reads_ = 0;
};

// Wraps only .log files; MANIFEST and CURRENT read normally.
class fail_env : public leveldb::EnvWrapper {
 public:
  fail_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  leveldb::Status NewSequentialFile(const std::string& name,
                                    leveldb::SequentialFile** file) override {
    leveldb::Status s = target()->NewSequentialFile(name, file);
    bool is_log = name.size() > 4 && name.substr(name.size() - 4) == ".log";
    if (s.ok() && is_log) *file = new fail_file(*file);
    return s;
  }
};

struct test_case {
  std::string name;
  std::function<std::string(std::string&)> damage;
  bool fail_read = false;
};

struct result {
  std::string status;
  std::vector<std::string> reasons;
  std::vector<std::string> bytes;
  std::string lost;
  std::vector<std::string> body;
};

std::string strip_prefix(const std::string& line) {
  size_t a = line.find(' ');
  if (a == std::string::npos) return line;
  size_t b = line.find(' ', a + 1);
  if (b == std::string::npos) return line;
  return line.substr(b + 1);
}

result run(const test_case& tc, bool paranoid) {
  fs::remove_all(WORK);
  fs::copy(BASE, WORK);
  std::string f = read_file(LOG_FILE);
  std::string what = tc.damage(f);
  write_file(LOG_FILE, f);
  if (!paranoid) std::printf("  change: %s\n", what.c_str());

  fail_env env;
  leveldb::Options opt;
  opt.paranoid_checks = paranoid;
  opt.compression = leveldb::kNoCompression;
  if (tc.fail_read) opt.env = &env;
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(opt, WORK, &db);
  result r;
  r.status = s.ToString();
  std::printf("  paranoid=%d open: %s\n", paranoid ? 1 : 0, r.status.c_str());

  std::string keys;
  if (s.ok()) {
    std::string all = KEYS;
    if (tc.name == "partial-without-end") all += "x";
    std::vector<std::string> bad;
    for (char k : all) {
      std::string v;
      leveldb::Status g = db->Get(leveldb::ReadOptions(), std::string(1, k), &v);
      if (g.IsNotFound()) {
        keys += " -";
        if (k != 'x') r.lost += k;
        continue;
      }
      keys += std::string(" ") + k;
      int size = 7363;
      if (k != 'x') size = SIZES[KEYS.find(k)];
      if (!g.ok() || v != value_of(k, size)) {
        bad.push_back(std::string(1, k) + " size " + std::to_string(v.size()));
      }
    }
    const leveldb::Snapshot* snap = db->GetSnapshot();
    unsigned long long seq =
        static_cast<const leveldb::SnapshotImpl*>(snap)->sequence_number();
    db->ReleaseSnapshot(snap);
    delete db;
    r.body.push_back("keys:" + keys + "  last seq=" + std::to_string(seq));
    for (const std::string& b : bad) r.body.push_back("bad value: " + b);
  }

  std::istringstream log(read_file(WORK + "/LOG"));
  std::string line;
  while (std::getline(log, line)) {
    std::string msg = strip_prefix(line);
    if (msg.rfind("Delete", 0) == 0) continue;
    r.body.push_back("LOG " + msg);
    size_t p = msg.find("dropping ");
    if (p != std::string::npos) {
      size_t q = msg.find(" bytes; ", p);
      r.bytes.push_back(msg.substr(p + 9, q - p - 9));
      std::string why = msg.substr(q + 8);
      if (why.rfind("Corruption: ", 0) == 0) why = why.substr(12);
      r.reasons.push_back(why);
    }
  }
  return r;
}

std::string join(const std::vector<std::string>& v, const std::string& sep) {
  if (v.empty()) return "-";
  std::string out = v[0];
  for (size_t i = 1; i < v.size(); i++) out += sep + v[i];
  return out;
}

int main() {
  make_base();
  print_layout(read_file(BASE + "/000003.log"));

  std::vector<test_case> cases = {
      {"tail-header", [](std::string& f) { return truncate_to(f, 164990); }},
      {"tail-payload", [](std::string& f) { return truncate_to(f, 165050); }},
      {"tail-fragment", [](std::string& f) { return truncate_to(f, 131072); }},
      {"bad-length-mid",
       [](std::string& f) { return patch(f, 40159, "\xff\xff"); }},
      {"bad-length-last",
       [](std::string& f) { return patch(f, 164868, "\xff\xff"); }},
      {"crc-mid", [](std::string& f) { return flip_bit(f, 40277); }},
      {"crc-first", [](std::string& f) { return flip_bit(f, 65643); }},
      {"crc-middle", [](std::string& f) { return flip_bit(f, 98411); }},
      {"unknown-type", [](std::string& f) { return retype(f, 40155, 0x05); }},
      {"unknown-type-high",
       [](std::string& f) { return retype(f, 40155, 0x85); }},
      {"zero-from-record",
       [](std::string& f) { return zero_range(f, 40155, 65535); }},
      {"zero-mid-payload",
       [](std::string& f) { return zero_range(f, 40212, 65535); }},
      {"trailer-garbage",
       [](std::string& f) { return patch(f, 65533, "\xff\xff\xff"); }},
      {"partial-without-end", replace_last_of_b},
      {"zero-tail", pad_zero},
      {"type6", [](std::string& f) { return retype(f, 40155, 6); }},
      {"type6-mid", [](std::string& f) { return retype(f, 98304, 6); }},
      {"read-error",
       [](std::string&) {
         return std::string("none, 2nd Read of the log returns IOError");
       },
       true},
      {"crc-last", [](std::string& f) { return flip_bit(f, 165109); }},
  };

  std::vector<std::string> rows;
  int n = 0;
  for (const test_case& tc : cases) {
    n++;
    std::printf("== %d %s\n", n, tc.name.c_str());
    result off = run(tc, false);
    for (const std::string& b : off.body) std::printf("    %s\n", b.c_str());
    result on = run(tc, true);
    if (on.body == off.body) {
      std::printf("    (keys and LOG same as paranoid=0)\n");
    } else {
      for (const std::string& b : on.body) std::printf("    %s\n", b.c_str());
    }
    std::string reasons = join(off.reasons, "; ");
    std::string bytes = join(off.bytes, "+");
    std::string lost = off.lost.empty() ? "-" : off.lost;
    rows.push_back(std::to_string(n) + " " + tc.name + " | " + reasons +
                   " | " + bytes + " | " + lost + " | " + off.status + " | " +
                   on.status);
  }
  fs::remove_all(WORK);
  std::printf("== summary: case | LOG reason | bytes | lost | open off | open on\n");
  for (const std::string& r : rows) std::printf("%s\n", r.c_str());
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include damage.cpp leveldb-1.23/build/libleveldb.a -o damage
./damage
# -> FULL   off=0      len=116   seq=1  key=a
# -> FIRST  off=123    len=32638 seq=2  key=b
# -> LAST   off=32768  len=7380  seq=2  key=b
# -> FULL   off=40155  len=116   seq=3  key=c
# -> FULL   off=40278  len=116   seq=4  key=d
# -> FULL   off=40401  len=116   seq=5  key=e
# -> FULL   off=40524  len=25002 seq=6  key=f
# -> trailer off=65533  len=3
# -> FIRST  off=65536  len=32761 seq=7  key=g
# -> MIDDLE off=98304  len=32761 seq=7  key=g
# -> LAST   off=131072 len=4496  seq=7  key=g
# -> FULL   off=135575 len=116   seq=8  key=h
# -> FULL   off=135698 len=28128 seq=9  key=i
# -> FIRST  off=163833 len=0     seq=10 key=j
# -> LAST   off=163840 len=1017  seq=10 key=j
# -> FULL   off=164864 len=116   seq=11 key=k
# -> FULL   off=164987 len=116   seq=12 key=l
# -> file size=165110
# -> == 1 tail-header
# ->   change: size 165110 -> 164990
# ->   paranoid=0 open: OK
# ->     keys: a b c d e f g h i j k -  last seq=11
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 165077 bytes OK
# ->   paranoid=1 open: OK
# ->     (keys and LOG same as paranoid=0)
# -> == 2 tail-payload
# ->   change: size 165110 -> 165050
# ->   paranoid=0 open: OK
# ->     keys: a b c d e f g h i j k -  last seq=11
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 165077 bytes OK
# ->   paranoid=1 open: OK
# ->     (keys and LOG same as paranoid=0)
# -> == 3 tail-fragment
# ->   change: size 165110 -> 131072
# ->   paranoid=0 open: OK
# ->     keys: a b c d e f - - - - - -  last seq=6
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 65598 bytes OK
# ->   paranoid=1 open: OK
# ->     (keys and LOG same as paranoid=0)
# -> == 4 bad-length-mid
# ->   change: off 40159-40160: 74 00 -> ff ff
# ->   paranoid=0 open: OK
# ->     keys: a b - - - - g h i j k l  last seq=12
# ->     LOG Recovering log #3
# ->     LOG (ignoring error) db/000003.log: dropping 25381 bytes; Corruption: bad record length
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 139820 bytes OK
# ->   paranoid=1 open: Corruption: bad record length
# ->     LOG Recovering log #3
# ->     LOG db/000003.log: dropping 25381 bytes; Corruption: bad record length
# -> == 5 bad-length-last
# ->   change: off 164868-164869: 74 00 -> ff ff
# ->   paranoid=0 open: OK
# ->     keys: a b c d e f g h i j - -  last seq=10
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 164965 bytes OK
# ->   paranoid=1 open: OK
# ->     (keys and LOG same as paranoid=0)
# -> == 6 crc-mid
# ->   change: off 40277-40277: 43 -> 42
# ->   paranoid=0 open: OK
# ->     keys: a b - - - - g h i j k l  last seq=12
# ->     LOG Recovering log #3
# ->     LOG (ignoring error) db/000003.log: dropping 25381 bytes; Corruption: checksum mismatch
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 139820 bytes OK
# ->   paranoid=1 open: Corruption: checksum mismatch
# ->     LOG Recovering log #3
# ->     LOG db/000003.log: dropping 25381 bytes; Corruption: checksum mismatch
# -> == 7 crc-first
# ->   change: off 65643-65643: 47 -> 46
# ->   paranoid=0 open: OK
# ->     keys: a b c d e f - h i j k l  last seq=12
# ->     LOG Recovering log #3
# ->     LOG (ignoring error) db/000003.log: dropping 32768 bytes; Corruption: checksum mismatch
# ->     LOG (ignoring error) db/000003.log: dropping 32761 bytes; Corruption: missing start of fragmented record(1)
# ->     LOG (ignoring error) db/000003.log: dropping 4496 bytes; Corruption: missing start of fragmented record(2)
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 95140 bytes OK
# ->   paranoid=1 open: Corruption: checksum mismatch
# ->     LOG Recovering log #3
# ->     LOG db/000003.log: dropping 32768 bytes; Corruption: checksum mismatch
# ->     LOG db/000003.log: dropping 32761 bytes; Corruption: missing start of fragmented record(1)
# ->     LOG db/000003.log: dropping 4496 bytes; Corruption: missing start of fragmented record(2)
# -> == 8 crc-middle
# ->   change: off 98411-98411: 47 -> 46
# ->   paranoid=0 open: OK
# ->     keys: a b c d e f - h i j k l  last seq=12
# ->     LOG Recovering log #3
# ->     LOG (ignoring error) db/000003.log: dropping 32768 bytes; Corruption: checksum mismatch
# ->     LOG (ignoring error) db/000003.log: dropping 32761 bytes; Corruption: error in middle of record
# ->     LOG (ignoring error) db/000003.log: dropping 4496 bytes; Corruption: missing start of fragmented record(2)
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 95140 bytes OK
# ->   paranoid=1 open: Corruption: checksum mismatch
# ->     LOG Recovering log #3
# ->     LOG db/000003.log: dropping 32768 bytes; Corruption: checksum mismatch
# ->     LOG db/000003.log: dropping 32761 bytes; Corruption: error in middle of record
# ->     LOG db/000003.log: dropping 4496 bytes; Corruption: missing start of fragmented record(2)
# -> == 9 unknown-type
# ->   change: off 40155-40161: 2b d0 0b 55 74 00 01 -> ca 42 57 06 74 00 05
# ->   paranoid=0 open: OK
# ->     keys: a b - - - - - - - - - -  last seq=2
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 40229 bytes OK
# ->   paranoid=1 open: OK
# ->     (keys and LOG same as paranoid=0)
# -> == 10 unknown-type-high
# ->   change: off 40155-40161: 2b d0 0b 55 74 00 01 -> 3e 2c e5 b3 74 00 85
# ->   paranoid=0 open: OK
# ->     keys: a b - d e f g h i j k l  last seq=12
# ->     LOG Recovering log #3
# ->     LOG (ignoring error) db/000003.log: dropping 116 bytes; Corruption: unknown record type 4294967173
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 165077 bytes OK
# ->   paranoid=1 open: Corruption: unknown record type 4294967173
# ->     LOG Recovering log #3
# ->     LOG db/000003.log: dropping 116 bytes; Corruption: unknown record type 4294967173
# -> == 11 zero-from-record
# ->   change: off 40155-65535: 25381 bytes -> 00
# ->   paranoid=0 open: OK
# ->     keys: a b - - - - g h i j k l  last seq=12
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 139820 bytes OK
# ->   paranoid=1 open: OK
# ->     (keys and LOG same as paranoid=0)
# -> == 12 zero-mid-payload
# ->   change: off 40212-65535: 25324 bytes -> 00
# ->   paranoid=0 open: OK
# ->     keys: a b - - - - g h i j k l  last seq=12
# ->     LOG Recovering log #3
# ->     LOG (ignoring error) db/000003.log: dropping 25381 bytes; Corruption: checksum mismatch
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 139820 bytes OK
# ->   paranoid=1 open: Corruption: checksum mismatch
# ->     LOG Recovering log #3
# ->     LOG db/000003.log: dropping 25381 bytes; Corruption: checksum mismatch
# -> == 13 trailer-garbage
# ->   change: off 65533-65535: 00 00 00 -> ff ff ff
# ->   paranoid=0 open: OK
# ->     keys: a b c d e f g h i j k l  last seq=12
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 165189 bytes OK
# ->   paranoid=1 open: OK
# ->     (keys and LOG same as paranoid=0)
# -> == 14 partial-without-end
# ->   change: off 32768-40154: LAST(b) -> FULL(x seq 100, payload 7380), header 16 55 13 61 d4 1c 04 -> cd 9e 70 0b d4 1c 01
# ->   paranoid=0 open: OK
# ->     keys: a - c d e f g h i j k l x  last seq=100
# ->     LOG Recovering log #3
# ->     LOG (ignoring error) db/000003.log: dropping 32638 bytes; Corruption: partial record without end(1)
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 132516 bytes OK
# ->   paranoid=1 open: Corruption: partial record without end(1)
# ->     LOG Recovering log #3
# ->     LOG db/000003.log: dropping 32638 bytes; Corruption: partial record without end(1)
# -> == 15 zero-tail
# ->   change: size 165110 -> 167936 (+2826 zero bytes)
# ->   paranoid=0 open: OK
# ->     keys: a b c d e f g h i j k l  last seq=12
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 165189 bytes OK
# ->   paranoid=1 open: OK
# ->     (keys and LOG same as paranoid=0)
# -> == 16 type6
# ->   change: off 40155-40161: 2b d0 0b 55 74 00 01 -> be 12 60 2c 74 00 06
# ->   paranoid=0 open: OK
# ->     keys: a b - d e f g h i j k l  last seq=12
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 165077 bytes OK
# ->   paranoid=1 open: OK
# ->     (keys and LOG same as paranoid=0)
# -> == 17 type6-mid
# ->   change: off 98304-98310: 51 a9 dc bb f9 7f 03 -> c8 1f 05 13 f9 7f 06
# ->   paranoid=0 open: OK
# ->     keys: a b c d e f - h i j k l  last seq=12
# ->     LOG Recovering log #3
# ->     LOG (ignoring error) db/000003.log: dropping 32761 bytes; Corruption: error in middle of record
# ->     LOG (ignoring error) db/000003.log: dropping 4496 bytes; Corruption: missing start of fragmented record(2)
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 95140 bytes OK
# ->   paranoid=1 open: Corruption: error in middle of record
# ->     LOG Recovering log #3
# ->     LOG db/000003.log: dropping 32761 bytes; Corruption: error in middle of record
# ->     LOG db/000003.log: dropping 4496 bytes; Corruption: missing start of fragmented record(2)
# -> == 18 read-error
# ->   change: none, 2nd Read of the log returns IOError
# ->   paranoid=0 open: OK
# ->     keys: a - - - - - - - - - - -  last seq=1
# ->     LOG Recovering log #3
# ->     LOG (ignoring error) db/000003.log: dropping 32768 bytes; IO error: injected read error
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 213 bytes OK
# ->   paranoid=1 open: IO error: injected read error
# ->     LOG Recovering log #3
# ->     LOG db/000003.log: dropping 32768 bytes; IO error: injected read error
# -> == 19 crc-last
# ->   change: off 165109-165109: 4c -> 4d
# ->   paranoid=0 open: OK
# ->     keys: a b c d e f g h i j k -  last seq=11
# ->     LOG Recovering log #3
# ->     LOG (ignoring error) db/000003.log: dropping 123 bytes; Corruption: checksum mismatch
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 165077 bytes OK
# ->   paranoid=1 open: Corruption: checksum mismatch
# ->     LOG Recovering log #3
# ->     LOG db/000003.log: dropping 123 bytes; Corruption: checksum mismatch
# -> == summary: case | LOG reason | bytes | lost | open off | open on
# -> 1 tail-header | - | - | l | OK | OK
# -> 2 tail-payload | - | - | l | OK | OK
# -> 3 tail-fragment | - | - | ghijkl | OK | OK
# -> 4 bad-length-mid | bad record length | 25381 | cdef | OK | Corruption: bad record length
# -> 5 bad-length-last | - | - | kl | OK | OK
# -> 6 crc-mid | checksum mismatch | 25381 | cdef | OK | Corruption: checksum mismatch
# -> 7 crc-first | checksum mismatch; missing start of fragmented record(1); missing start of fragmented record(2) | 32768+32761+4496 | g | OK | Corruption: checksum mismatch
# -> 8 crc-middle | checksum mismatch; error in middle of record; missing start of fragmented record(2) | 32768+32761+4496 | g | OK | Corruption: checksum mismatch
# -> 9 unknown-type | - | - | cdefghijkl | OK | OK
# -> 10 unknown-type-high | unknown record type 4294967173 | 116 | c | OK | Corruption: unknown record type 4294967173
# -> 11 zero-from-record | - | - | cdef | OK | OK
# -> 12 zero-mid-payload | checksum mismatch | 25381 | cdef | OK | Corruption: checksum mismatch
# -> 13 trailer-garbage | - | - | - | OK | OK
# -> 14 partial-without-end | partial record without end(1) | 32638 | b | OK | Corruption: partial record without end(1)
# -> 15 zero-tail | - | - | - | OK | OK
# -> 16 type6 | - | - | c | OK | OK
# -> 17 type6-mid | error in middle of record; missing start of fragmented record(2) | 32761+4496 | g | OK | Corruption: error in middle of record
# -> 18 read-error | IO error: injected read error | 32768 | bcdefghijkl | OK | IO error: injected read error
# -> 19 crc-last | checksum mismatch | 123 | l | OK | Corruption: checksum mismatch
```

</details>

Với `paranoid_checks` tắt, cả 19 ca đều mở được. Bảng dưới đây chép dòng tổng kết cuối Output, thêm cột nhánh của bên đọc. Cột cuối là kết quả `Open` khi bật `paranoid_checks`.

<div align="center">

| Ca | Đổi gì | Nhánh của bên đọc | Dòng `LOG` | Byte báo | Key mất | `Open` khi bật |
|:---|:---|:---|:---|---:|:---|:---|
| 1 | Cắt file giữa header của `l` | header cụt ở block cuối (1) | không | - | `l` | OK |
| 2 | Cắt file giữa payload của `l` | độ dài vượt phần còn lại, ở block cuối (3) | không | - | `l` | OK |
| 3 | Cắt file ở 131072, sau MIDDLE của `g` | `kEof` khi đang gom | không | - | `g` tới `l` | OK |
| 4 | Độ dài của `c` thành `0xffff` | độ dài vượt phần còn lại, chưa tới block cuối (3) | `bad record length` | 25381 | `c d e f` | `Corruption: bad record length` |
| 5 | Độ dài của `k` thành `0xffff` | độ dài vượt phần còn lại, ở block cuối (3) | không | - | `k l` | OK |
| 6 | Lật một bit trong payload của `c` | CRC sai (5) | `checksum mismatch` | 25381 | `c d e f` | `Corruption: checksum mismatch` |
| 7 | Đổi một byte payload trong FIRST của `g` | CRC sai, rồi MIDDLE và LAST mồ côi | ba dòng | 32768, 32761, 4496 | `g` | `Corruption: checksum mismatch` |
| 8 | Đổi một byte payload trong MIDDLE của `g` | CRC sai khi đang gom | ba dòng | 32768, 32761, 4496 | `g` | `Corruption: checksum mismatch` |
| 9 | Type của `c` thành 5, CRC tính lại | type 5 = `kEof` | không | - | `c` tới `l`, 10 key | OK |
| 10 | Type của `c` thành `0x85`, CRC tính lại | `default` | `unknown record type 4294967173` | 116 | `c` | `Corruption: unknown record type 4294967173` |
| 11 | Từ header của `c` tới hết block 1 thành byte 0 | type 0 độ dài 0 (4) | không | - | `c d e f` | OK |
| 12 | Từ giữa payload của `c` tới hết block 1 thành byte 0 | CRC sai (5) | `checksum mismatch` | 25381 | `c d e f` | `Corruption: checksum mismatch` |
| 13 | Trailer thành `ff ff ff` | trailer (1) | không | - | không | OK |
| 14 | Thay LAST của `b` bằng một FULL `x` | FULL khi đang gom | `partial record without end(1)` | 32638 | `b` | `Corruption: partial record without end(1)` |
| 15 | Nối 2826 byte 0 sau `l` | type 0 độ dài 0 (4) | không | - | không | OK |
| 16 | Type của `c` thành 6, CRC tính lại | type 6 = `kBadRecord`, trả ở (6), không đang gom | không | - | `c` | OK |
| 17 | Type của MIDDLE của `g` thành 6, CRC tính lại | type 6 = `kBadRecord` khi đang gom, rồi LAST mồ côi | hai dòng | 32761, 4496 | `g` | `Corruption: error in middle of record` |
| 18 | Lần `Read` thứ hai trên log trả `IOError` | đọc lỗi (1), rồi `kEof` khi đang gom | `IO error: injected read error` | 32768 | `b` tới `l`, 11 key | `IO error: injected read error` |
| 19 | Lật một bit trong payload của `l` | CRC sai (5) ở block cuối | `checksum mismatch` | 123 | `l` | `Corruption: checksum mismatch` |

</div>

Số trong ngoặc ở cột thứ ba là bước của `ReadPhysicalRecord` ở mục 2.2. Các con số byte tính lại từ bố cục của mục 2.1:

```bash
python3 -c 'print(65536 - 40155, 131072 - 98304, 32768 - 7, 135575 - 131072 - 7, 32768 - 123 - 7, 165110 - 164864, 7 + 0xffff)'
# -> 25381 32768 32761 4496 32638 246 65542
python3 -c 'print(32761 + 4496, 32761 + 32761 + 4496, 165110 - 32768, 165110 - 164987, 167936 - 165110, 167936 // 4096)'
# -> 37257 70018 132342 123 2826 41
```

Các ca chia thành năm nhóm theo quy tắc ở mục 2.2:

- **Hỏng ở cuối file (ca 1, 2, 3, 5, 19).** Block 5 chỉ dài 1270 byte, nên `eof_` đã bật khi bên đọc tới đó. Ca 1 và 2 rơi vào nhánh header cụt và nhánh độ dài vượt phần còn lại ở block cuối, mất đúng `l`. Ở ca 3, file dài đúng 4 block. Lần đọc block kế trả 0 byte, bật `eof_`, và `ReadRecord` bỏ hai mảnh đã gom của `g` mà không báo ([dòng 144-151](https://github.com/google/leveldb/blob/1.23/db/log_reader.cc#L144-L151)). Ca 5 so với ca 4 cho thấy cùng một độ dài hỏng có hai kết quả. Ở block giữa (ca 4), nó bị báo và chỉ mất phần còn lại của block 1. Ở block cuối (ca 5), buffer còn 246 byte, nhỏ hơn 65542, nên bên đọc coi đó là một lần ghi dở: mất `k` và cả `l` nguyên vẹn phía sau, không có dòng `LOG` nào. Một trường độ dài hỏng ở block cuối không phân biệt được với một lần ghi dở. Ca 19 thì bị báo: lật một bit trong payload của `l` cho `checksum mismatch` với 123 byte, từ header của `l` tới hết file, vì bước 5 không xét `eof_`. Ở block cuối, chỉ header cụt và độ dài vượt phần còn lại mới được coi là ghi dở.
- **Hỏng giữa file (ca 4, 6, 12).** Số byte báo ở cả ba ca là 25381, từ đầu header của `c` tới hết block 1. Ba record `d`, `e`, `f` có CRC đúng vẫn mất theo. Con số không phụ thuộc chỗ hỏng nằm đâu trong record: ca 12 hỏng giữa payload vẫn báo đúng 25381. Từ block 2, bên đọc đọc lại bình thường.
- **Mảnh sai thứ tự (ca 7, 8, 14, 17).** Ở ca 7, FIRST của `g` sai CRC nên cả block 2 bị bỏ (32768). MIDDLE ở block 3 không có FIRST, báo `missing start of fragmented record(1)` với 32761. LAST ở block 4 báo `missing start of fragmented record(2)` với 4496. Ca 8 có cùng ba con số nhưng nghĩa khác: dòng thứ hai là `error in middle of record` với 32761 byte của FIRST đã gom. Ca 17 đổi type của MIDDLE thành 6 và tính lại CRC, nên không có `checksum mismatch`. Bước 6 trả MIDDLE như `kBadRecord`, và `ReadRecord` đang gom nên báo `error in middle of record` với 32761 byte của FIRST. Chính 32761 byte của MIDDLE bị bỏ mà không được báo: tổng byte báo là 37257, trong khi payload của `g` dài 70018 byte. Ở ca 14, FULL `x` có CRC đúng nằm ngay sau FIRST của `b`, nên bên đọc gặp `x` đúng lúc đang gom `b`. Bên đọc báo 32638 byte của FIRST đã gom, rồi trả `x` như một batch bình thường. Sequence cuối thành 100, vì `max_sequence` lấy lớn nhất qua các batch được chèn ([`db/db_impl.cc` dòng 449-453](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L449-L453)) và `x` mang sequence 100.
- **Byte 0 và type lạ (ca 9, 10, 11, 13, 15, 16).** Ca 11 và ca 12 cùng mất `c d e f`, nhưng ca 11 không có dòng `LOG` nào. Ở ca 11 header của `c` cũng thành 0 và rơi vào nhánh type 0 độ dài 0, nên bên đọc coi đó là vùng trống. Ở ca 12 header còn nguyên, nên CRC sai bị báo. Ca 15 nối 2826 byte 0, lấp file tới biên page kế tiếp ở 167936 = 41 × 4096 byte, như đuôi byte 0 sau OS crash ở mục 5.4. Vùng 0 ở cuối file không làm mất gì. Ca 13 vô hại vì bên đọc không bao giờ xét nội dung trailer. Ở ca 9, type 5 là `kEof`, nên bên đọc dừng ở `c` và mất 10 key mà không báo, kể cả khi bật `paranoid_checks`. Ở ca 16, type 6 là `kBadRecord`. Bước 6 đã bỏ record khỏi buffer, và `ReadRecord` không đang gom nên đọc tiếp mà không báo: chỉ mất `c`, kể cả khi bật `paranoid_checks`. Ở ca 10, type `0x85` không trùng giá trị nội bộ nào nên tới nhánh `default`, báo 116 byte và chỉ mất `c`. Nhánh này không xoá buffer, vì record đã được bỏ khỏi buffer ở bước 6. CRC phủ cả byte type ([`db/log_writer.cc` dòng 93-94](https://github.com/google/leveldb/blob/1.23/db/log_writer.cc#L93-L94)), nên một bit lật ở byte type cho `checksum mismatch` chứ không cho type 5 hay 6. Type 5 hay 6 với CRC đúng chỉ xuất hiện khi chính writer ghi ra nó, như lab tính lại CRC ở ca 9 và 16.
- **Lỗi đọc (ca 18).** Lần `Read` thứ hai trả `IOError`, nên bên đọc báo 32768 byte, bật `eof_` và trả `kEof` (dòng 197-201). 32768 là hằng `kBlockSize`, trong khi phần file chưa đọc dài 132342 byte. `ReadRecord` ở nhánh `kEof` bỏ 32638 byte FIRST của `b` đã gom mà không báo, nên chỉ còn `a`. Status là status của lần `Read`, không có tiền tố `Corruption`, và thông báo `injected read error` là của wrapper trong lab. Khi bật `paranoid_checks`, `Open` trả đúng status đó.

Khi bật `paranoid_checks`, `Open` chỉ lỗi ở các ca có dòng `LOG`. Các ca bên đọc bỏ dữ liệu mà không báo (1, 2, 3, 5, 9, 11, 16) vẫn mở được, dù mất từ 1 tới 10 key.

## 3. Khôi phục lúc mở

`DB::Open` dựng lại trạng thái qua một chuỗi bước cố định ([`db/db_impl.cc` dòng 1483-1524](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1483-L1524), [dòng 292-383](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L292-L383)). Mỗi bước có quy tắc riêng về lỗi: có bước luôn làm `Open` lỗi, có bước chỉ lỗi khi bật `paranoid_checks`. Hình dưới đây là các bước đó và chỗ mỗi bước có thể dừng `Open`:

<p align="center">
  <img src="images/open_recovery.svg" alt="Các bước của DB::Open: lấy LOCK, kiểm CURRENT, VersionSet::Recover đọc MANIFEST, chọn log và kiểm table thiếu, RecoverLogFile cho từng log, tạo log mới và LogAndApply, RemoveObsoleteFiles; bên phải là các lỗi luôn dừng Open và các lỗi chỉ dừng khi bật paranoid_checks">
</p>

Chương trình dưới đây chép lại đúng thứ tự lời gọi của `DB::Open` và `DBImpl::Recover`, nhưng gọi thẳng các hàm thật của thư viện: `VersionSet::Recover`, `RecoverLogFile`, `MarkFileNumberUsed`, `NewFileNumber`, `LogAndApply`, `RemoveObsoleteFiles`. Sau mỗi bước, nó in trạng thái bên trong nhờ `#define private public`: các bộ đếm của `VersionSet`, log được chọn, edit đang dựng, file bị xoá. Với mỗi kịch bản, nó cũng chạy `DB::Open` thật trên một bản chép khác của cùng trạng thái. Sau đó nó so status, danh sách file và các dòng `LOG` của hai bên, và in `mirror == DB::Open: yes` khi chúng trùng nhau. Thứ tự các dòng `Delete` theo thứ tự `readdir`, và hai bản chép của một thư mục trên ZFS trả thứ tự khác nhau. Vì vậy phép so sắp xếp lại từng dãy dòng `Delete` liền nhau trước khi so.

Có bảy kịch bản, kịch bản nào cũng mở với `write_buffer_size = 64 KiB`. S1 và S2 dựng trạng thái bằng một process chết thật: một `EnvWrapper` tự gửi SIGKILL ở đúng lời gọi `Env` đã chọn. S1 ghi value 1000 byte cho tới khi memtable chuyển, và in memory usage của memtable quanh `Put` thứ 44-47. S3, S4, S5 đóng database sạch rồi làm hỏng một file. S6 mở lại trạng thái của S1 với `reuse_logs` bật. S7 mở một database đóng sạch với comparator khác tên. Mirror chạy trên một env thăm dò. Env này cho biết mỗi table ghi lúc replay được tạo khi file log còn mở, tức trong vòng đọc, hay sau khi `RecoverLogFile` đã đóng log ở [dòng 469](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L469). Vì mirror gọi thẳng `RecoverLogFile`, nó không thấy memtable bên trong hàm đó. Một chế độ riêng đọc lại log 3 của S1 vào một memtable riêng để in memory usage sau từng batch.

<details>
<summary>Code (open_steps.cpp)</summary>

```cpp
// open_steps.cpp: replays leveldb 1.23 DB::Open one call at a time and prints
// the internal state after each step. It also builds the crash states (a
// forked child kills itself with SIGKILL at a chosen Env call) and runs the
// real DB::Open on another copy, so run.sh can compare both.
// Build:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DNDEBUG
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include open_steps.cpp
//     leveldb-1.23/build/libleveldb.a -o open_steps
//   (one command line; then: bash run.sh)
// Every mode takes a work dir W, changes into it and uses the database "db":
//   ./open_steps build-flush W    S1: SIGKILL right after NewWritableFile(.ldb)
//   ./open_steps build-delete W   S2: SIGKILL at the first RemoveFile of a flush
//   ./open_steps build-close W    S3: a few Puts, clean close
//   ./open_steps build-reopen W   S4/S5: a few Puts, close, reopen, close
//   ./open_steps steps W [reuse] [revcmp]  mirror of DB::Open + DBImpl::Recover
//   ./open_steps open W [paranoid] [reuse] [revcmp] [before] [show]
//                                 the real DB::Open
//   ./open_steps replay-mem W N   S1: memtable usage while log N is replayed
// revcmp opens with RevComparator (name lab.ReverseComparator, reversed
// bytewise order) instead of the default leveldb.BytewiseComparator.
// steps and open both write W/snap.txt (status, final file list, LOG lines
// without timestamp and thread id) for the comparison.
// -fno-rtti: libleveldb.a has no RTTI and this file subclasses EnvWrapper.
// -DNDEBUG: the library is built with it; without it DBImpl's layout differs.

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <condition_variable>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define private public
#include "db/db_impl.h"
#include "db/filename.h"
#include "db/log_reader.h"
#include "db/memtable.h"
#include "db/version_edit.h"
#include "db/version_set.h"
#include "db/write_batch_internal.h"
#include "leveldb/comparator.h"
#include "leveldb/db.h"
#include "leveldb/dumpfile.h"
#include "leveldb/env.h"
#include "leveldb/options.h"
#undef private

using leveldb::DB;
using leveldb::DBImpl;
using leveldb::Env;
using leveldb::FileType;
using leveldb::Options;
using leveldb::SequenceNumber;
using leveldb::Slice;
using leveldb::Status;
using leveldb::VersionEdit;
using leveldb::VersionSet;
using leveldb::SequentialFile;
using leveldb::WritableFile;

static const std::string DBNAME = "db";
static size_t log_off = 0;

// Reversed bytewise order under a different name.
class RevComparator : public leveldb::Comparator {
 public:
  const char* Name() const override { return "lab.ReverseComparator"; }
  int Compare(const Slice& a, const Slice& b) const override {
    return -a.compare(b);
  }
  void FindShortestSeparator(std::string*, const Slice&) const override {}
  void FindShortSuccessor(std::string*) const override {}
};

static RevComparator rev_cmp;
static bool use_rev = false;

static Options make_options(bool paranoid, bool reuse) {
  Options o;
  if (use_rev) o.comparator = &rev_cmp;
  o.write_buffer_size = 64 << 10;
  o.compression = leveldb::kNoCompression;
  o.paranoid_checks = paranoid;
  o.reuse_logs = reuse;
  return o;
}

static const char* type_name(FileType t) {
  switch (t) {
    case leveldb::kLogFile: return "log";
    case leveldb::kDBLockFile: return "lock";
    case leveldb::kTableFile: return "table";
    case leveldb::kDescriptorFile: return "manifest";
    case leveldb::kCurrentFile: return "current";
    case leveldb::kTempFile: return "temp";
    case leveldb::kInfoLogFile: return "infolog";
  }
  return "?";
}

static std::vector<std::string> children() {
  std::vector<std::string> names;
  std::vector<std::string> all;
  Env::Default()->GetChildren(DBNAME, &all);
  for (const std::string& n : all) {
    if (n != "." && n != "..") names.push_back(n);
  }
  std::sort(names.begin(), names.end());
  return names;
}

// LOG size depends on the printed thread id, so it is left out.
static std::string file_list() {
  std::string out;
  for (const std::string& n : children()) {
    uint64_t size = 0;
    Env::Default()->GetFileSize(DBNAME + "/" + n, &size);
    out += "  " + n + " ";
    if (n == "LOG") {
      out += "-";
    } else {
      out += std::to_string(size);
    }
    out += "\n";
  }
  return out;
}

static void print_files(const char* tag) {
  std::printf("%s:\n%s", tag, file_list().c_str());
}

static std::string read_file(const std::string& name) {
  std::string data;
  leveldb::ReadFileToString(Env::Default(), name, &data);
  return data;
}

static void print_current() {
  std::string cur = read_file(leveldb::CurrentFileName(DBNAME));
  if (!cur.empty() && cur.back() == '\n') cur.pop_back();
  std::printf("  CURRENT = %s\n", cur.c_str());
}

// Drops "yyyy/mm/dd-hh:mm:ss.micros threadid " from a LOG line.
static std::string strip_log(const std::string& line) {
  size_t a = line.find(' ');
  if (a == std::string::npos) return line;
  size_t b = line.find(' ', a + 1);
  if (b == std::string::npos) return line;
  return line.substr(b + 1);
}

static std::vector<std::string> log_lines(size_t from) {
  std::string data = read_file(DBNAME + "/LOG");
  std::vector<std::string> out;
  if (from > data.size()) from = data.size();
  std::stringstream ss(data.substr(from));
  std::string line;
  while (std::getline(ss, line)) out.push_back(strip_log(line));
  log_off = data.size();
  return out;
}

static void print_new_log() {
  for (const std::string& l : log_lines(log_off)) {
    std::printf("  LOG: %s\n", l.c_str());
  }
}

static void print_indented(const std::string& text) {
  std::stringstream ss(text);
  std::string line;
  while (std::getline(ss, line)) std::printf("    %s\n", line.c_str());
}

class StringFile : public WritableFile {
 public:
  std::string data;
  Status Append(const Slice& s) override {
    data.append(s.data(), s.size());
    return Status::OK();
  }
  Status Close() override { return Status::OK(); }
  Status Flush() override { return Status::OK(); }
  Status Sync() override { return Status::OK(); }
};

static void dump_manifest(uint64_t number) {
  std::string name = leveldb::DescriptorFileName(DBNAME, number);
  StringFile out;
  Status s = leveldb::DumpFile(Env::Default(), name, &out);
  std::printf("  dump %s (%s):\n", name.c_str(), s.ToString().c_str());
  print_indented(out.data);
}

static void print_vs(VersionSet* vs) {
  std::printf("  manifest_file_number_=%llu next_file_number_=%llu\n",
              (unsigned long long)vs->manifest_file_number_,
              (unsigned long long)vs->next_file_number_);
  std::printf("  last_sequence_=%llu log_number_=%llu prev_log_number_=%llu\n",
              (unsigned long long)vs->last_sequence_,
              (unsigned long long)vs->log_number_,
              (unsigned long long)vs->prev_log_number_);
  std::printf("  files per level:");
  for (int level = 0; level < leveldb::config::kNumLevels; level++) {
    std::printf(" L%d=%d", level, vs->NumLevelFiles(level));
  }
  std::printf("\n");
}

static void print_set(const char* tag, const std::set<uint64_t>& s) {
  std::printf("  %s = {", tag);
  const char* sep = "";
  for (uint64_t n : s) {
    std::printf("%s%llu", sep, (unsigned long long)n);
    sep = ", ";
  }
  std::printf("}\n");
}

// Count keys, close, then write the snapshot used for the comparison.
static void finish(DB* db, const Status& s) {
  std::printf("status: %s\n", s.ToString().c_str());
  if (db != nullptr) {
    leveldb::Iterator* it = db->NewIterator(leveldb::ReadOptions());
    int count = 0;
    std::string first;
    std::string last;
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      if (count == 0) first = it->key().ToString();
      last = it->key().ToString();
      count++;
    }
    delete it;
    std::printf("keys readable: %d (first %s, last %s)\n", count,
                first.c_str(), last.c_str());
    delete db;
  }
  std::string snap = "status: " + s.ToString() + "\nfiles:\n" + file_list();
  // RemoveObsoleteFiles walks GetChildren (readdir) order, which differs
  // between two copies of the same directory, so each run of Delete lines
  // is sorted before the comparison.
  std::vector<std::string> lines = log_lines(0);
  size_t i = 0;
  while (i < lines.size()) {
    size_t j = i;
    while (j < lines.size() && lines[j].rfind("Delete type=", 0) == 0) j++;
    std::sort(lines.begin() + i, lines.begin() + j);
    i = std::max(j, i + 1);
  }
  snap += "LOG:\n";
  for (const std::string& l : lines) snap += "  " + l + "\n";
  FILE* f = std::fopen("snap.txt", "w");
  std::fputs(snap.c_str(), f);
  std::fclose(f);
}

// Env used by the mirror only. When a table file is created it notes whether
// the log being replayed is still open: RecoverLogFile deletes the log reader
// file at line 468, so a flush inside the read loop (lines 455-466) sees it
// open and the flush after the loop (lines 493-500) sees it closed.
class ProbeEnv : public leveldb::EnvWrapper {
 public:
  explicit ProbeEnv(Env* t) : EnvWrapper(t) {}
  std::string open_log;
  std::string msgs;

  class ProbeFile : public SequentialFile {
   public:
    ProbeFile(ProbeEnv* env, SequentialFile* base) : env_(env), base_(base) {}
    ~ProbeFile() override {
      delete base_;
      env_->open_log.clear();
    }
    Status Read(size_t n, Slice* result, char* scratch) override {
      return base_->Read(n, result, scratch);
    }
    Status Skip(uint64_t n) override { return base_->Skip(n); }

   private:
    ProbeEnv* env_;
    SequentialFile* base_;
  };

  Status NewSequentialFile(const std::string& f, SequentialFile** r) override {
    Status s = target()->NewSequentialFile(f, r);
    if (s.ok() && f.size() > 4 && f.compare(f.size() - 4, 4, ".log") == 0) {
      open_log = f;
      *r = new ProbeFile(this, *r);
    }
    return s;
  }

  Status NewWritableFile(const std::string& f, WritableFile** r) override {
    if (f.size() > 4 && f.compare(f.size() - 4, 4, ".ldb") == 0) {
      if (open_log.empty()) {
        msgs += "  probe: NewWritableFile(" + f +
                ") after the log was closed: flush after the loop\n";
      } else {
        msgs += "  probe: NewWritableFile(" + f + ") while " + open_log +
                " is open: flush inside the read loop\n";
      }
    }
    return target()->NewWritableFile(f, r);
  }
};

static ProbeEnv probe_env(Env::Default());

// Mirror of DBImpl::Recover, db/db_impl.cc lines 292-383.
static Status steps_recover(DBImpl* impl, VersionEdit* edit,
                            bool* save_manifest) {
  Env* env = impl->env_;
  env->CreateDir(DBNAME);
  Status s = env->LockFile(leveldb::LockFileName(DBNAME), &impl->db_lock_);
  if (!s.ok()) return s;
  if (!env->FileExists(leveldb::CurrentFileName(DBNAME))) {
    if (impl->options_.create_if_missing) {
      leveldb::Log(impl->options_.info_log,
                   "Creating DB %s since it was missing.", DBNAME.c_str());
      s = impl->NewDB();
      if (!s.ok()) return s;
    } else {
      return Status::InvalidArgument(
          DBNAME, "does not exist (create_if_missing is false)");
    }
  } else if (impl->options_.error_if_exists) {
    return Status::InvalidArgument(DBNAME, "exists (error_if_exists is true)");
  }

  VersionSet* vs = impl->versions_;
  s = vs->Recover(save_manifest);
  std::printf("[1] VersionSet::Recover -> %s, save_manifest=%d\n",
              s.ToString().c_str(), *save_manifest);
  print_new_log();
  if (!s.ok()) return s;
  print_vs(vs);
  SequenceNumber max_sequence(0);

  const uint64_t min_log = vs->LogNumber();
  const uint64_t prev_log = vs->PrevLogNumber();
  std::printf("[2] choose logs: number >= min_log=%llu || number == "
              "prev_log=%llu\n",
              (unsigned long long)min_log, (unsigned long long)prev_log);
  std::vector<std::string> filenames;
  s = env->GetChildren(DBNAME, &filenames);
  if (!s.ok()) return s;
  // Sorting only changes the print order; logs are sorted below (line 364).
  std::sort(filenames.begin(), filenames.end());
  std::set<uint64_t> expected;
  vs->AddLiveFiles(&expected);
  print_set("expected (live tables)", expected);
  uint64_t number;
  FileType type;
  std::vector<uint64_t> logs;
  for (size_t i = 0; i < filenames.size(); i++) {
    if (leveldb::ParseFileName(filenames[i], &number, &type)) {
      expected.erase(number);
      bool chosen = type == leveldb::kLogFile &&
                    ((number >= min_log) || (number == prev_log));
      if (chosen) logs.push_back(number);
      std::printf("  %-16s number=%-3llu type=%-8s chosen=%s\n",
                  filenames[i].c_str(), (unsigned long long)number,
                  type_name(type), chosen ? "yes" : "no");
    }
  }
  print_set("expected after erase", expected);
  if (!expected.empty()) {
    char buf[50];
    std::snprintf(buf, sizeof(buf), "%d missing files; e.g.",
                  static_cast<int>(expected.size()));
    return Status::Corruption(buf,
                              leveldb::TableFileName(DBNAME, *expected.begin()));
  }

  std::sort(logs.begin(), logs.end());
  for (size_t i = 0; i < logs.size(); i++) {
    bool last_log = (i == logs.size() - 1);
    s = impl->RecoverLogFile(logs[i], last_log, save_manifest, edit,
                             &max_sequence);
    std::printf("[3.%zu] RecoverLogFile(%llu, last_log=%d) -> %s\n", i + 1,
                (unsigned long long)logs[i], last_log, s.ToString().c_str());
    std::printf("%s", probe_env.msgs.c_str());
    probe_env.msgs.clear();
    print_new_log();
    std::printf("  edit so far:\n");
    print_indented(edit->DebugString());
    std::printf("  max_sequence=%llu next_file_number_=%llu save_manifest=%d\n",
                (unsigned long long)max_sequence,
                (unsigned long long)vs->next_file_number_, *save_manifest);
    std::printf("  mem_ kept=%s logfile_number_=%llu\n",
                impl->mem_ != nullptr ? "yes" : "no",
                (unsigned long long)impl->logfile_number_);
    if (!s.ok()) return s;
    vs->MarkFileNumberUsed(logs[i]);
    std::printf("  MarkFileNumberUsed(%llu) -> next_file_number_=%llu\n",
                (unsigned long long)logs[i],
                (unsigned long long)vs->next_file_number_);
  }

  if (vs->LastSequence() < max_sequence) {
    vs->SetLastSequence(max_sequence);
  }
  std::printf("[4] last_sequence_=%llu\n",
              (unsigned long long)vs->last_sequence_);
  return Status::OK();
}

// Mirror of DB::Open, db/db_impl.cc lines 1483-1524.
static int cmd_steps(bool reuse) {
  Options options = make_options(false, reuse);
  options.env = &probe_env;
  std::printf("steps: reuse_logs=%d\n", reuse);
  if (use_rev) std::printf("  comparator: %s\n", options.comparator->Name());
  print_files("[0] files before open");
  print_current();
  DBImpl* impl = new DBImpl(options, DBNAME);
  log_off = 0;
  impl->mutex_.Lock();
  VersionEdit edit;
  bool save_manifest = false;
  Status s = steps_recover(impl, &edit, &save_manifest);
  VersionSet* vs = impl->versions_;
  if (s.ok() && impl->mem_ == nullptr) {
    uint64_t new_log_number = vs->NewFileNumber();
    WritableFile* lfile;
    s = options.env->NewWritableFile(leveldb::LogFileName(DBNAME, new_log_number),
                                     &lfile);
    if (s.ok()) {
      edit.SetLogNumber(new_log_number);
      impl->logfile_ = lfile;
      impl->logfile_number_ = new_log_number;
      impl->log_ = new leveldb::log::Writer(lfile);
      impl->mem_ = new leveldb::MemTable(impl->internal_comparator_);
      impl->mem_->Ref();
    }
    std::printf("[5] mem_ empty: new log %llu (%s), next_file_number_=%llu\n",
                (unsigned long long)new_log_number, s.ToString().c_str(),
                (unsigned long long)vs->next_file_number_);
  } else if (s.ok()) {
    std::printf("[5] mem_ kept from replay: no new log, logfile_number_=%llu\n",
                (unsigned long long)impl->logfile_number_);
  }
  if (s.ok() && save_manifest) {
    edit.SetPrevLogNumber(0);
    edit.SetLogNumber(impl->logfile_number_);
    s = vs->LogAndApply(&edit, &impl->mutex_);
    std::printf("[6] LogAndApply -> %s\n", s.ToString().c_str());
    print_new_log();
    print_vs(vs);
    print_current();
    dump_manifest(vs->manifest_file_number_);
  } else if (s.ok()) {
    std::printf("[6] save_manifest=0: no LogAndApply\n");
  }
  if (s.ok()) {
    impl->RemoveObsoleteFiles();
    std::printf("[7] RemoveObsoleteFiles\n");
    print_new_log();
    print_files("  files after");
    impl->MaybeScheduleCompaction();
  }
  impl->mutex_.Unlock();
  DB* db = nullptr;
  if (s.ok()) {
    db = impl;
  } else {
    delete impl;
  }
  finish(db, s);
  return 0;
}

static std::string mem_state(leveldb::MemTable* mem) {
  if (mem == nullptr) return "none";
  return "usage=" + std::to_string(mem->ApproximateMemoryUsage()) +
         " blocks=" + std::to_string(mem->arena_.blocks_.size());
}

// Replays log N the way RecoverLogFile does (log::Reader + InsertInto into a
// fresh MemTable with the same comparator), without writing anything, and
// prints the usage that line 455 compares with write_buffer_size.
static int cmd_replay_mem(uint64_t n) {
  Options options = make_options(false, false);
  leveldb::InternalKeyComparator icmp(options.comparator);
  std::string fname = leveldb::LogFileName(DBNAME, n);
  SequentialFile* file;
  Status s = Env::Default()->NewSequentialFile(fname, &file);
  if (!s.ok()) return 1;
  leveldb::log::Reader reader(file, nullptr, true, 0);
  leveldb::MemTable* mem = new leveldb::MemTable(icmp);
  mem->Ref();
  std::printf("replay %s, write_buffer_size=%zu\n", fname.c_str(),
              options.write_buffer_size);
  std::printf("  empty memtable: %s\n", mem_state(mem).c_str());
  std::string scratch;
  Slice record;
  leveldb::WriteBatch batch;
  int count = 0;
  while (reader.ReadRecord(&record, &scratch)) {
    count++;
    leveldb::WriteBatchInternal::SetContents(&batch, record);
    leveldb::WriteBatchInternal::InsertInto(&batch, mem);
    bool over = mem->ApproximateMemoryUsage() > options.write_buffer_size;
    if (count == 1 || count >= 44) {
      std::printf("  batch #%d seq %llu: %s, > write_buffer_size: %s\n", count,
                  (unsigned long long)leveldb::WriteBatchInternal::Sequence(&batch),
                  mem_state(mem).c_str(), over ? "yes" : "no");
    }
    if (over) {
      std::printf("  line 455 condition first true after batch #%d\n", count);
      break;
    }
  }
  std::printf("  records read: %d\n", count);
  mem->Unref();
  delete file;
  return 0;
}

static int cmd_open(bool paranoid, bool reuse, bool before, bool show) {
  Options options = make_options(paranoid, reuse);
  if (before) print_files("  files before");
  DB* db = nullptr;
  Status s = DB::Open(options, DBNAME, &db);
  std::printf("DB::Open(paranoid_checks=%d, reuse_logs=%d)\n", paranoid, reuse);
  if (use_rev) std::printf("  comparator: %s\n", options.comparator->Name());
  if (show) {
    for (const std::string& l : log_lines(0)) {
      std::printf("  LOG: %s\n", l.c_str());
    }
    print_files("  files after");
  }
  finish(s.ok() ? db : nullptr, s);
  return 0;
}

class KillEnv : public leveldb::EnvWrapper {
 public:
  explicit KillEnv(Env* t) : EnvWrapper(t) {}
  int mode = 0;
  std::thread::id main_id = std::this_thread::get_id();
  std::atomic<bool> armed{false};
  std::atomic<bool> switched{false};
  std::mutex mu;
  std::condition_variable cv;
  bool put_done = false;

  const char* who() {
    if (std::this_thread::get_id() == main_id) return "main thread";
    return "background thread";
  }

  static bool ends_with(const std::string& f, const char* tail) {
    size_t n = std::strlen(tail);
    return f.size() >= n && f.compare(f.size() - n, n, tail) == 0;
  }

  Status NewWritableFile(const std::string& f, WritableFile** r) override {
    Status s = target()->NewWritableFile(f, r);
    if (armed && mode == 1) {
      if (ends_with(f, ".log")) switched = true;
      if (ends_with(f, ".ldb")) {
        std::unique_lock<std::mutex> l(mu);
        cv.wait(l, [this] { return put_done; });
        std::printf("KILL in %s: NewWritableFile(%s) returned %s\n", who(),
                    f.c_str(), s.ToString().c_str());
        kill(getpid(), SIGKILL);
      }
    }
    return s;
  }

  Status RemoveFile(const std::string& f) override {
    if (armed && mode == 2) {
      std::printf("KILL in %s: RemoveFile(%s) before the call\n", who(),
                  f.c_str());
      kill(getpid(), SIGKILL);
    }
    return target()->RemoveFile(f);
  }
};

static DB* open_new(Env* env) {
  Options o = make_options(false, false);
  o.create_if_missing = true;
  o.env = env;
  DB* db = nullptr;
  Status s = DB::Open(o, DBNAME, &db);
  std::printf("phase 1 DB::Open(create) -> %s\n", s.ToString().c_str());
  if (!s.ok()) std::exit(1);
  return db;
}

static void put_small(DB* db, int n) {
  char key[16];
  for (int i = 0; i < n; i++) {
    std::snprintf(key, sizeof(key), "k%04d", i);
    db->Put(leveldb::WriteOptions(), key, std::string("v") + key);
  }
  std::printf("put %d keys k0000..k%04d\n", n, n - 1);
}

static void child_flush() {
  KillEnv env(Env::Default());
  env.mode = 1;
  DB* db = open_new(&env);
  DBImpl* impl = static_cast<DBImpl*>(db);
  std::printf("write_buffer_size=%zu\n", impl->options_.write_buffer_size);
  env.armed = true;
  char key[16];
  for (int i = 0;; i++) {
    std::snprintf(key, sizeof(key), "k%04d", i);
    std::string before;
    if (i >= 43) {
      impl->mutex_.Lock();
      before = mem_state(impl->mem_);
      impl->mutex_.Unlock();
    }
    Status s = db->Put(leveldb::WriteOptions(), key,
                       std::string(1000, static_cast<char>('a' + i % 26)));
    if (!s.ok()) std::exit(1);
    if (i >= 43) {
      impl->mutex_.Lock();
      std::printf("put #%d %s: mem_ before %s, after %s; imm_ %s\n", i + 1, key,
                  before.c_str(), mem_state(impl->mem_).c_str(),
                  mem_state(impl->imm_).c_str());
      impl->mutex_.Unlock();
    }
    if (env.switched) {
      std::printf("put #%d (%s, value 1000 bytes) switched the memtable; "
                  "Put returned OK\n", i + 1, key);
      {
        std::lock_guard<std::mutex> l(env.mu);
        env.put_done = true;
      }
      env.cv.notify_all();
      for (;;) pause();
    }
  }
}

static void child_delete() {
  KillEnv env(Env::Default());
  env.mode = 2;
  DB* db = open_new(&env);
  put_small(db, 5);
  env.armed = true;
  std::printf("TEST_CompactMemTable()\n");
  static_cast<DBImpl*>(db)->TEST_CompactMemTable();
  std::printf("not killed\n");
  std::exit(1);
}

static int run_child(void (*fn)()) {
  std::fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    fn();
    std::exit(1);
  }
  int st = 0;
  waitpid(pid, &st, 0);
  if (WIFSIGNALED(st)) {
    std::printf("phase 1 process: killed by signal %d (%s)\n", WTERMSIG(st),
                WTERMSIG(st) == SIGKILL ? "SIGKILL" : "other");
  } else {
    std::printf("phase 1 process: exit %d\n", WEXITSTATUS(st));
  }
  print_files("state left on disk");
  return 0;
}

static int cmd_close(bool reopen) {
  DB* db = open_new(Env::Default());
  put_small(db, 5);
  delete db;
  std::printf("closed\n");
  if (reopen) {
    Options o = make_options(false, false);
    Status s = DB::Open(o, DBNAME, &db);
    std::printf("phase 2 DB::Open -> %s\n", s.ToString().c_str());
    if (!s.ok()) return 1;
    delete db;
    std::printf("closed\n");
  }
  print_files("state left on disk");
  return 0;
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 3 || chdir(argv[2]) != 0) {
    std::fprintf(stderr, "usage: open_steps MODE WORKDIR [flags]\n");
    return 2;
  }
  std::string mode = argv[1];
  bool paranoid = false;
  bool reuse = false;
  bool show = false;
  bool before = false;
  for (int i = 3; i < argc; i++) {
    std::string a = argv[i];
    if (a == "paranoid") paranoid = true;
    if (a == "reuse") reuse = true;
    if (a == "show") show = true;
    if (a == "before") before = true;
    if (a == "revcmp") use_rev = true;
  }
  if (mode == "build-flush") return run_child(child_flush);
  if (mode == "build-delete") return run_child(child_delete);
  if (mode == "build-close") return cmd_close(false);
  if (mode == "build-reopen") return cmd_close(true);
  if (mode == "steps") return cmd_steps(reuse);
  if (mode == "open") return cmd_open(paranoid, reuse, before, show);
  if (mode == "replay-mem" && argc > 3) return cmd_replay_mem(std::atoll(argv[3]));
  return 2;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# run.sh: builds each scenario state (S1, S2 with a real SIGKILL), copies it,
# runs the step-by-step mirror on copy a and the real DB::Open on copy b, and
# compares their snap.txt. Run from the directory holding open_steps:
#   bash run.sh
set -u
P=./open_steps

copy() {
  mkdir -p "$2"
  cp -a "$1/db" "$2/db"
}

same() {
  if cmp -s "$1/snap.txt" "$2/snap.txt"; then
    echo "mirror == DB::Open: yes"
  else
    echo "mirror == DB::Open: no"
    diff "$1/snap.txt" "$2/snap.txt"
  fi
}

echo "===== S1 kill-during-flush: build"
mkdir -p s1/base
$P build-flush s1/base
copy s1/base s1/a
copy s1/base s1/b
copy s1/base s1/m
echo "===== S1 memtable usage while log 3 is replayed (copy m, read only)"
$P replay-mem s1/m 3
echo "===== S1 steps (copy a)"
$P steps s1/a
echo "===== S1 real DB::Open (copy b)"
$P open s1/b
same s1/a s1/b

echo "===== S2 kill-before-delete: build"
mkdir -p s2/base
$P build-delete s2/base
copy s2/base s2/a
copy s2/base s2/b
echo "===== S2 steps (copy a)"
$P steps s2/a
echo "===== S2 real DB::Open (copy b)"
$P open s2/b
same s2/a s2/b

echo "===== S3 unreadable-log: build"
mkdir -p s3/base
$P build-close s3/base
for c in a b c; do
  copy s3/base s3/$c
  chmod 000 s3/$c/db/000003.log
done
if cat s3/a/db/000003.log > /dev/null 2>&1; then
  echo "000003.log after chmod 000: still readable"
else
  echo "000003.log after chmod 000: not readable"
fi
echo "===== S3 steps, paranoid_checks=false (copy a)"
$P steps s3/a
echo "===== S3 real DB::Open, paranoid_checks=false (copy b)"
$P open s3/b show
same s3/a s3/b
echo "===== S3 real DB::Open, paranoid_checks=true (copy c)"
$P open s3/c paranoid show
for f in s3/[abc]/db/000003.log; do
  chmod 644 "$f"
  echo "permission restored: $f"
done

echo "===== S4 manifest-record0-only: build"
mkdir -p s4/base
$P build-reopen s4/base
M=$(cat s4/base/db/CURRENT)
echo "MANIFEST before the cut ($M):"
leveldb-1.23/build/leveldbutil dump s4/base/db/$M
copy s4/base s4/a
copy s4/base s4/b
for c in a b; do
  python3 -c '
import os, sys
p = sys.argv[1]
h = open(p, "rb").read(7)
n = h[4] | (h[5] << 8)
print("%s: size %d, record #0 type %d length %d -> keep 7+%d = %d bytes"
      % (p, os.path.getsize(p), h[6], n, n, 7 + n))
os.truncate(p, 7 + n)
' s4/$c/db/$M
done
echo "===== S4 steps (copy a)"
$P steps s4/a
echo "===== S4 real DB::Open (copy b)"
$P open s4/b show
same s4/a s4/b

echo "===== S5 missing-table: build from S4 state"
copy s4/base s5/a
copy s4/base s5/b
for c in a b; do
  for t in s5/$c/db/*.ldb; do
    mv "$t" s5/$c/
    echo "moved out of the database: $t"
  done
done
echo "===== S5 steps (copy a)"
$P steps s5/a
echo "===== S5 real DB::Open (copy b)"
$P open s5/b show
same s5/a s5/b

echo "===== S6 reuse-branch: S1 state, reuse_logs=true"
copy s1/base s6/a
copy s1/base s6/b
echo "===== S6 steps reuse (copy a)"
$P steps s6/a reuse
echo "===== S6 real DB::Open reuse (copy b)"
$P open s6/b reuse
same s6/a s6/b

echo "===== S7 comparator-name: build"
mkdir -p s7/base
$P build-close s7/base
copy s7/base s7/a
copy s7/base s7/b
echo "===== S7 steps with lab.ReverseComparator (copy a)"
$P steps s7/a revcmp
echo "===== S7 real DB::Open with lab.ReverseComparator (copy b)"
$P open s7/b revcmp before show
same s7/a s7/b
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DNDEBUG -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include open_steps.cpp leveldb-1.23/build/libleveldb.a -o open_steps
bash run.sh
# -> ===== S1 kill-during-flush: build
# -> phase 1 DB::Open(create) -> OK
# -> write_buffer_size=65536
# -> put #44 k0043: mem_ before usage=61560 blocks=15, after usage=61560 blocks=15; imm_ none
# -> put #45 k0044: mem_ before usage=61560 blocks=15, after usage=61560 blocks=15; imm_ none
# -> put #46 k0045: mem_ before usage=61560 blocks=15, after usage=65664 blocks=16; imm_ none
# -> put #47 k0046: mem_ before usage=65664 blocks=16, after usage=4104 blocks=1; imm_ usage=65664 blocks=16
# -> put #47 (k0046, value 1000 bytes) switched the memtable; Put returned OK
# -> KILL in background thread: NewWritableFile(db/000005.ldb) returned OK
# -> phase 1 process: killed by signal 9 (SIGKILL)
# -> state left on disk:
# ->   000003.log 47295
# ->   000004.log 1028
# ->   000005.ldb 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   MANIFEST-000002 50
# -> ===== S1 memtable usage while log 3 is replayed (copy m, read only)
# -> replay db/000003.log, write_buffer_size=65536
# ->   empty memtable: usage=4104 blocks=1
# ->   batch #1 seq 1: usage=4104 blocks=1, > write_buffer_size: no
# ->   batch #44 seq 44: usage=61560 blocks=15, > write_buffer_size: no
# ->   batch #45 seq 45: usage=61560 blocks=15, > write_buffer_size: no
# ->   batch #46 seq 46: usage=65664 blocks=16, > write_buffer_size: yes
# ->   line 455 condition first true after batch #46
# ->   records read: 46
# -> ===== S1 steps (copy a)
# -> steps: reuse_logs=0
# -> [0] files before open:
# ->   000003.log 47295
# ->   000004.log 1028
# ->   000005.ldb 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   MANIFEST-000002 50
# ->   CURRENT = MANIFEST-000002
# -> [1] VersionSet::Recover -> OK, save_manifest=1
# ->   manifest_file_number_=4 next_file_number_=5
# ->   last_sequence_=0 log_number_=3 prev_log_number_=0
# ->   files per level: L0=0 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# -> [2] choose logs: number >= min_log=3 || number == prev_log=0
# ->   expected (live tables) = {}
# ->   000003.log       number=3   type=log      chosen=yes
# ->   000004.log       number=4   type=log      chosen=yes
# ->   000005.ldb       number=5   type=table    chosen=no
# ->   CURRENT          number=0   type=current  chosen=no
# ->   LOCK             number=0   type=lock     chosen=no
# ->   LOG              number=0   type=infolog  chosen=no
# ->   LOG.old          number=0   type=infolog  chosen=no
# ->   MANIFEST-000002  number=2   type=manifest chosen=no
# ->   expected after erase = {}
# -> [3.1] RecoverLogFile(3, last_log=0) -> OK
# ->   probe: NewWritableFile(db/000005.ldb) while db/000003.log is open: flush inside the read loop
# ->   LOG: Recovering log #3
# ->   LOG: Level-0 table #5: started
# ->   LOG: Level-0 table #5: 47079 bytes OK
# ->   edit so far:
# ->     VersionEdit {
# ->       AddFile: 0 5 47079 'k0000' @ 1 : 1 .. 'k0045' @ 46 : 1
# ->     }
# ->   max_sequence=46 next_file_number_=6 save_manifest=1
# ->   mem_ kept=no logfile_number_=0
# ->   MarkFileNumberUsed(3) -> next_file_number_=6
# -> [3.2] RecoverLogFile(4, last_log=1) -> OK
# ->   probe: NewWritableFile(db/000006.ldb) after the log was closed: flush after the loop
# ->   LOG: Recovering log #4
# ->   LOG: Level-0 table #6: started
# ->   LOG: Level-0 table #6: 1119 bytes OK
# ->   edit so far:
# ->     VersionEdit {
# ->       AddFile: 0 5 47079 'k0000' @ 1 : 1 .. 'k0045' @ 46 : 1
# ->       AddFile: 0 6 1119 'k0046' @ 47 : 1 .. 'k0046' @ 47 : 1
# ->     }
# ->   max_sequence=47 next_file_number_=7 save_manifest=1
# ->   mem_ kept=no logfile_number_=0
# ->   MarkFileNumberUsed(4) -> next_file_number_=7
# -> [4] last_sequence_=47
# -> [5] mem_ empty: new log 7 (OK), next_file_number_=8
# -> [6] LogAndApply -> OK
# ->   manifest_file_number_=4 next_file_number_=8
# ->   last_sequence_=47 log_number_=7 prev_log_number_=0
# ->   files per level: L0=2 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   CURRENT = MANIFEST-000004
# ->   dump db/MANIFEST-000004 (OK):
# ->     --- offset 0; VersionEdit {
# ->       Comparator: leveldb.BytewiseComparator
# ->     }
# ->     --- offset 35; VersionEdit {
# ->       LogNumber: 7
# ->       PrevLogNumber: 0
# ->       NextFile: 8
# ->       LastSeq: 47
# ->       AddFile: 0 5 47079 'k0000' @ 1 : 1 .. 'k0045' @ 46 : 1
# ->       AddFile: 0 6 1119 'k0046' @ 47 : 1 .. 'k0046' @ 47 : 1
# ->     }
# -> [7] RemoveObsoleteFiles
# ->   LOG: Delete type=3 #2
# ->   LOG: Delete type=0 #4
# ->   LOG: Delete type=0 #3
# ->   files after:
# ->   000005.ldb 47079
# ->   000006.ldb 1119
# ->   000007.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   LOG.old 209
# ->   MANIFEST-000004 117
# -> status: OK
# -> keys readable: 47 (first k0000, last k0046)
# -> ===== S1 real DB::Open (copy b)
# -> DB::Open(paranoid_checks=0, reuse_logs=0)
# -> status: OK
# -> keys readable: 47 (first k0000, last k0046)
# -> mirror == DB::Open: yes
# -> ===== S2 kill-before-delete: build
# -> phase 1 DB::Open(create) -> OK
# -> put 5 keys k0000..k0004
# -> TEST_CompactMemTable()
# -> KILL in background thread: RemoveFile(db/000003.log) before the call
# -> phase 1 process: killed by signal 9 (SIGKILL)
# -> state left on disk:
# ->   000003.log 165
# ->   000004.log 0
# ->   000005.ldb 195
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   MANIFEST-000002 98
# -> ===== S2 steps (copy a)
# -> steps: reuse_logs=0
# -> [0] files before open:
# ->   000003.log 165
# ->   000004.log 0
# ->   000005.ldb 195
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   MANIFEST-000002 98
# ->   CURRENT = MANIFEST-000002
# -> [1] VersionSet::Recover -> OK, save_manifest=1
# ->   manifest_file_number_=6 next_file_number_=7
# ->   last_sequence_=5 log_number_=4 prev_log_number_=0
# ->   files per level: L0=0 L1=0 L2=1 L3=0 L4=0 L5=0 L6=0
# -> [2] choose logs: number >= min_log=4 || number == prev_log=0
# ->   expected (live tables) = {5}
# ->   000003.log       number=3   type=log      chosen=no
# ->   000004.log       number=4   type=log      chosen=yes
# ->   000005.ldb       number=5   type=table    chosen=no
# ->   CURRENT          number=0   type=current  chosen=no
# ->   LOCK             number=0   type=lock     chosen=no
# ->   LOG              number=0   type=infolog  chosen=no
# ->   LOG.old          number=0   type=infolog  chosen=no
# ->   MANIFEST-000002  number=2   type=manifest chosen=no
# ->   expected after erase = {}
# -> [3.1] RecoverLogFile(4, last_log=1) -> OK
# ->   LOG: Recovering log #4
# ->   edit so far:
# ->     VersionEdit {
# ->     }
# ->   max_sequence=0 next_file_number_=7 save_manifest=1
# ->   mem_ kept=no logfile_number_=0
# ->   MarkFileNumberUsed(4) -> next_file_number_=7
# -> [4] last_sequence_=5
# -> [5] mem_ empty: new log 7 (OK), next_file_number_=8
# -> [6] LogAndApply -> OK
# ->   manifest_file_number_=6 next_file_number_=8
# ->   last_sequence_=5 log_number_=7 prev_log_number_=0
# ->   files per level: L0=0 L1=0 L2=1 L3=0 L4=0 L5=0 L6=0
# ->   CURRENT = MANIFEST-000006
# ->   dump db/MANIFEST-000006 (OK):
# ->     --- offset 0; VersionEdit {
# ->       Comparator: leveldb.BytewiseComparator
# ->       AddFile: 2 5 195 'k0000' @ 1 : 1 .. 'k0004' @ 5 : 1
# ->     }
# ->     --- offset 68; VersionEdit {
# ->       LogNumber: 7
# ->       PrevLogNumber: 0
# ->       NextFile: 8
# ->       LastSeq: 5
# ->     }
# -> [7] RemoveObsoleteFiles
# ->   LOG: Delete type=3 #2
# ->   LOG: Delete type=0 #3
# ->   LOG: Delete type=0 #4
# ->   files after:
# ->   000005.ldb 195
# ->   000007.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   LOG.old 343
# ->   MANIFEST-000006 83
# -> status: OK
# -> keys readable: 5 (first k0000, last k0004)
# -> ===== S2 real DB::Open (copy b)
# -> DB::Open(paranoid_checks=0, reuse_logs=0)
# -> status: OK
# -> keys readable: 5 (first k0000, last k0004)
# -> mirror == DB::Open: yes
# -> ===== S3 unreadable-log: build
# -> phase 1 DB::Open(create) -> OK
# -> put 5 keys k0000..k0004
# -> closed
# -> state left on disk:
# ->   000003.log 165
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   MANIFEST-000002 50
# -> 000003.log after chmod 000: not readable
# -> ===== S3 steps, paranoid_checks=false (copy a)
# -> steps: reuse_logs=0
# -> [0] files before open:
# ->   000003.log 165
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   MANIFEST-000002 50
# ->   CURRENT = MANIFEST-000002
# -> [1] VersionSet::Recover -> OK, save_manifest=1
# ->   manifest_file_number_=4 next_file_number_=5
# ->   last_sequence_=0 log_number_=3 prev_log_number_=0
# ->   files per level: L0=0 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# -> [2] choose logs: number >= min_log=3 || number == prev_log=0
# ->   expected (live tables) = {}
# ->   000003.log       number=3   type=log      chosen=yes
# ->   CURRENT          number=0   type=current  chosen=no
# ->   LOCK             number=0   type=lock     chosen=no
# ->   LOG              number=0   type=infolog  chosen=no
# ->   LOG.old          number=0   type=infolog  chosen=no
# ->   MANIFEST-000002  number=2   type=manifest chosen=no
# ->   expected after erase = {}
# -> [3.1] RecoverLogFile(3, last_log=1) -> OK
# ->   LOG: Ignoring error IO error: db/000003.log: Permission denied
# ->   edit so far:
# ->     VersionEdit {
# ->     }
# ->   max_sequence=0 next_file_number_=5 save_manifest=1
# ->   mem_ kept=no logfile_number_=0
# ->   MarkFileNumberUsed(3) -> next_file_number_=5
# -> [4] last_sequence_=0
# -> [5] mem_ empty: new log 5 (OK), next_file_number_=6
# -> [6] LogAndApply -> OK
# ->   manifest_file_number_=4 next_file_number_=6
# ->   last_sequence_=0 log_number_=5 prev_log_number_=0
# ->   files per level: L0=0 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   CURRENT = MANIFEST-000004
# ->   dump db/MANIFEST-000004 (OK):
# ->     --- offset 0; VersionEdit {
# ->       Comparator: leveldb.BytewiseComparator
# ->     }
# ->     --- offset 35; VersionEdit {
# ->       LogNumber: 5
# ->       PrevLogNumber: 0
# ->       NextFile: 6
# ->       LastSeq: 0
# ->     }
# -> [7] RemoveObsoleteFiles
# ->   LOG: Delete type=0 #3
# ->   LOG: Delete type=3 #2
# ->   files after:
# ->   000005.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   LOG.old 140
# ->   MANIFEST-000004 50
# -> status: OK
# -> keys readable: 0 (first , last )
# -> ===== S3 real DB::Open, paranoid_checks=false (copy b)
# -> DB::Open(paranoid_checks=0, reuse_logs=0)
# ->   LOG: Ignoring error IO error: db/000003.log: Permission denied
# ->   LOG: Delete type=3 #2
# ->   LOG: Delete type=0 #3
# ->   files after:
# ->   000005.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   LOG.old 140
# ->   MANIFEST-000004 50
# -> status: OK
# -> keys readable: 0 (first , last )
# -> mirror == DB::Open: yes
# -> ===== S3 real DB::Open, paranoid_checks=true (copy c)
# -> DB::Open(paranoid_checks=1, reuse_logs=0)
# ->   files after:
# ->   000003.log 165
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   LOG.old 140
# ->   MANIFEST-000002 50
# -> status: IO error: db/000003.log: Permission denied
# -> permission restored: s3/c/db/000003.log
# -> ===== S4 manifest-record0-only: build
# -> phase 1 DB::Open(create) -> OK
# -> put 5 keys k0000..k0004
# -> closed
# -> phase 2 DB::Open -> OK
# -> closed
# -> state left on disk:
# ->   000005.ldb 195
# ->   000006.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   LOG.old 140
# ->   MANIFEST-000004 83
# -> MANIFEST before the cut (MANIFEST-000004):
# -> --- offset 0; VersionEdit {
# ->   Comparator: leveldb.BytewiseComparator
# -> }
# -> --- offset 35; VersionEdit {
# ->   LogNumber: 6
# ->   PrevLogNumber: 0
# ->   NextFile: 7
# ->   LastSeq: 5
# ->   AddFile: 0 5 195 'k0000' @ 1 : 1 .. 'k0004' @ 5 : 1
# -> }
# -> s4/a/db/MANIFEST-000004: size 83, record #0 type 1 length 28 -> keep 7+28 = 35 bytes
# -> s4/b/db/MANIFEST-000004: size 83, record #0 type 1 length 28 -> keep 7+28 = 35 bytes
# -> ===== S4 steps (copy a)
# -> steps: reuse_logs=0
# -> [0] files before open:
# ->   000005.ldb 195
# ->   000006.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   LOG.old 140
# ->   MANIFEST-000004 35
# ->   CURRENT = MANIFEST-000004
# -> [1] VersionSet::Recover -> Corruption: no meta-nextfile entry in descriptor, save_manifest=0
# ->   LOG: Error recovering version set with 1 records: Corruption: no meta-nextfile entry in descriptor
# -> status: Corruption: no meta-nextfile entry in descriptor
# -> ===== S4 real DB::Open (copy b)
# -> DB::Open(paranoid_checks=0, reuse_logs=0)
# ->   LOG: Error recovering version set with 1 records: Corruption: no meta-nextfile entry in descriptor
# ->   files after:
# ->   000005.ldb 195
# ->   000006.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   LOG.old 324
# ->   MANIFEST-000004 35
# -> status: Corruption: no meta-nextfile entry in descriptor
# -> mirror == DB::Open: yes
# -> ===== S5 missing-table: build from S4 state
# -> moved out of the database: s5/a/db/000005.ldb
# -> moved out of the database: s5/b/db/000005.ldb
# -> ===== S5 steps (copy a)
# -> steps: reuse_logs=0
# -> [0] files before open:
# ->   000006.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   LOG.old 140
# ->   MANIFEST-000004 83
# ->   CURRENT = MANIFEST-000004
# -> [1] VersionSet::Recover -> OK, save_manifest=1
# ->   manifest_file_number_=7 next_file_number_=8
# ->   last_sequence_=5 log_number_=6 prev_log_number_=0
# ->   files per level: L0=1 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# -> [2] choose logs: number >= min_log=6 || number == prev_log=0
# ->   expected (live tables) = {5}
# ->   000006.log       number=6   type=log      chosen=yes
# ->   CURRENT          number=0   type=current  chosen=no
# ->   LOCK             number=0   type=lock     chosen=no
# ->   LOG              number=0   type=infolog  chosen=no
# ->   LOG.old          number=0   type=infolog  chosen=no
# ->   MANIFEST-000004  number=4   type=manifest chosen=no
# ->   expected after erase = {5}
# -> status: Corruption: 1 missing files; e.g.: db/000005.ldb
# -> ===== S5 real DB::Open (copy b)
# -> DB::Open(paranoid_checks=0, reuse_logs=0)
# ->   files after:
# ->   000006.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   LOG.old 324
# ->   MANIFEST-000004 83
# -> status: Corruption: 1 missing files; e.g.: db/000005.ldb
# -> mirror == DB::Open: yes
# -> ===== S6 reuse-branch: S1 state, reuse_logs=true
# -> ===== S6 steps reuse (copy a)
# -> steps: reuse_logs=1
# -> [0] files before open:
# ->   000003.log 47295
# ->   000004.log 1028
# ->   000005.ldb 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   MANIFEST-000002 50
# ->   CURRENT = MANIFEST-000002
# -> [1] VersionSet::Recover -> OK, save_manifest=0
# ->   LOG: Reusing MANIFEST db/MANIFEST-000002
# ->   manifest_file_number_=2 next_file_number_=5
# ->   last_sequence_=0 log_number_=3 prev_log_number_=0
# ->   files per level: L0=0 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# -> [2] choose logs: number >= min_log=3 || number == prev_log=0
# ->   expected (live tables) = {}
# ->   000003.log       number=3   type=log      chosen=yes
# ->   000004.log       number=4   type=log      chosen=yes
# ->   000005.ldb       number=5   type=table    chosen=no
# ->   CURRENT          number=0   type=current  chosen=no
# ->   LOCK             number=0   type=lock     chosen=no
# ->   LOG              number=0   type=infolog  chosen=no
# ->   LOG.old          number=0   type=infolog  chosen=no
# ->   MANIFEST-000002  number=2   type=manifest chosen=no
# ->   expected after erase = {}
# -> [3.1] RecoverLogFile(3, last_log=0) -> OK
# ->   probe: NewWritableFile(db/000005.ldb) while db/000003.log is open: flush inside the read loop
# ->   LOG: Recovering log #3
# ->   LOG: Level-0 table #5: started
# ->   LOG: Level-0 table #5: 47079 bytes OK
# ->   edit so far:
# ->     VersionEdit {
# ->       AddFile: 0 5 47079 'k0000' @ 1 : 1 .. 'k0045' @ 46 : 1
# ->     }
# ->   max_sequence=46 next_file_number_=6 save_manifest=1
# ->   mem_ kept=no logfile_number_=0
# ->   MarkFileNumberUsed(3) -> next_file_number_=6
# -> [3.2] RecoverLogFile(4, last_log=1) -> OK
# ->   LOG: Recovering log #4
# ->   LOG: Reusing old log db/000004.log 
# ->   edit so far:
# ->     VersionEdit {
# ->       AddFile: 0 5 47079 'k0000' @ 1 : 1 .. 'k0045' @ 46 : 1
# ->     }
# ->   max_sequence=47 next_file_number_=6 save_manifest=1
# ->   mem_ kept=yes logfile_number_=4
# ->   MarkFileNumberUsed(4) -> next_file_number_=6
# -> [4] last_sequence_=47
# -> [5] mem_ kept from replay: no new log, logfile_number_=4
# -> [6] LogAndApply -> OK
# ->   manifest_file_number_=2 next_file_number_=6
# ->   last_sequence_=47 log_number_=4 prev_log_number_=0
# ->   files per level: L0=1 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   CURRENT = MANIFEST-000002
# ->   dump db/MANIFEST-000002 (OK):
# ->     --- offset 0; VersionEdit {
# ->       Comparator: leveldb.BytewiseComparator
# ->     }
# ->     --- offset 35; VersionEdit {
# ->       LogNumber: 3
# ->       PrevLogNumber: 0
# ->       NextFile: 4
# ->       LastSeq: 0
# ->     }
# ->     --- offset 50; VersionEdit {
# ->       LogNumber: 4
# ->       PrevLogNumber: 0
# ->       NextFile: 6
# ->       LastSeq: 47
# ->       AddFile: 0 5 47079 'k0000' @ 1 : 1 .. 'k0045' @ 46 : 1
# ->     }
# -> [7] RemoveObsoleteFiles
# ->   LOG: Delete type=0 #3
# ->   files after:
# ->   000004.log 1028
# ->   000005.ldb 47079
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   LOG.old 209
# ->   MANIFEST-000002 99
# -> status: OK
# -> keys readable: 47 (first k0000, last k0046)
# -> ===== S6 real DB::Open reuse (copy b)
# -> DB::Open(paranoid_checks=0, reuse_logs=1)
# -> status: OK
# -> keys readable: 47 (first k0000, last k0046)
# -> mirror == DB::Open: yes
# -> ===== S7 comparator-name: build
# -> phase 1 DB::Open(create) -> OK
# -> put 5 keys k0000..k0004
# -> closed
# -> state left on disk:
# ->   000003.log 165
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   MANIFEST-000002 50
# -> ===== S7 steps with lab.ReverseComparator (copy a)
# -> steps: reuse_logs=0
# ->   comparator: lab.ReverseComparator
# -> [0] files before open:
# ->   000003.log 165
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   MANIFEST-000002 50
# ->   CURRENT = MANIFEST-000002
# -> [1] VersionSet::Recover -> Invalid argument: leveldb.BytewiseComparator does not match existing comparator : lab.ReverseComparator, save_manifest=0
# ->   LOG: Error recovering version set with 1 records: Invalid argument: leveldb.BytewiseComparator does not match existing comparator : lab.ReverseComparator
# -> status: Invalid argument: leveldb.BytewiseComparator does not match existing comparator : lab.ReverseComparator
# -> ===== S7 real DB::Open with lab.ReverseComparator (copy b)
# ->   files before:
# ->   000003.log 165
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   MANIFEST-000002 50
# -> DB::Open(paranoid_checks=0, reuse_logs=0)
# ->   comparator: lab.ReverseComparator
# ->   LOG: Error recovering version set with 1 records: Invalid argument: leveldb.BytewiseComparator does not match existing comparator : lab.ReverseComparator
# ->   files after:
# ->   000003.log 165
# ->   CURRENT 16
# ->   LOCK 0
# ->   LOG -
# ->   LOG.old 140
# ->   MANIFEST-000002 50
# -> status: Invalid argument: leveldb.BytewiseComparator does not match existing comparator : lab.ReverseComparator
# -> mirror == DB::Open: yes
```

</details>

Cả bảy kịch bản in `mirror == DB::Open: yes`. Các mục con dưới đây đi qua từng bước, mỗi bước kèm kịch bản cho thấy nó.

### 3.1. CURRENT và MANIFEST

MANIFEST được đọc chặt vì mỗi edit là một thay đổi của tập file. Bỏ một edit thì version dựng ra có thể trỏ tới table đã bị xoá, hay quên một table đang giữ dữ liệu ([storage.md mục 6](../storage/storage.md#6-manifest-và-versionedit) có các ca cụ thể). [`VersionSet::Recover`](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L862-L993) làm các bước sau:

1. Đọc `CURRENT`. Nội dung phải kết thúc bằng `\n`, nếu không thì trả `CURRENT file does not end with newline` (dòng 876-878).
2. Mở MANIFEST mà `CURRENT` chỉ tới. File không tồn tại thì trả `CURRENT points to a non-existent file` (dòng 885-888).
3. Đọc từng record với một bên đọc luôn kiểm CRC (dòng 906-907). Reporter của MANIFEST ghi lỗi đầu tiên vào status, không phụ thuộc `paranoid_checks` (dòng 863-867), và vòng đọc dừng ngay khi status lỗi (dòng 910). Mỗi record được giải mã thành `VersionEdit`. Tên comparator trong edit phải trùng comparator đang dùng (dòng 915-920).
4. Sau vòng đọc, MANIFEST phải có đủ ba trường `NextFile`, `LogNumber`, `LastSeq`, kiểm theo thứ tự đó (dòng 951-958).
5. Đặt các bộ đếm: `manifest_file_number_ = next_file`, `next_file_number_ = next_file + 1`, `last_sequence_`, `log_number_` (dòng 974-978).
6. Gọi `ReuseManifest`. Hàm này chỉ giữ MANIFEST cũ khi bật `reuse_logs` (mục 4). Không giữ thì đặt `save_manifest = true`, tức `DB::Open` sẽ viết một MANIFEST mới (dòng 981-985).

Bên đọc của MANIFEST là cùng `log::Reader` của mục 2.2, nên nó cũng bỏ lặng lẽ một record cụt ở cuối file. Nhánh im lặng này là chỗ yếu của `reuse_logs` ở mục 4 và mục 5.3.

S4 cho thấy bước 4. Record #0 của một MANIFEST mới là snapshot của version lúc đó: comparator, compact pointer và các `AddFile` ([`db/version_set.cc` dòng 1070-1098](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1070-L1098)). Các bộ đếm nằm trong record #1, là edit mà `LogAndApply` ghi. Trong S4, version lúc ghi snapshot chưa có table nào, nên record #0 chỉ có comparator. Lab cắt `MANIFEST-000004` từ 83 xuống 35 byte, chỉ còn record #0. `Open` trả `Corruption: no meta-nextfile entry in descriptor`, và `LOG` ghi `Error recovering version set with 1 records`. Thông báo chỉ nói về `NextFile` vì trường đó được kiểm trước, dù `LogNumber` và `LastSeq` cũng thiếu. Các lỗi khác của bước 1-3 đã chạy ở storage.md: `CURRENT` thiếu `\n` và `CURRENT` trỏ tới file không có ở [mục 3.5](../storage/storage.md#35-lỗi-khi-mở-database), CRC sai, tag lạ và comparator khác tên ở [mục 6](../storage/storage.md#6-manifest-và-versionedit).

S7 chạy lại ca comparator khác tên trong mirror để thấy `Open` dừng ở đâu. Database tạo bằng `leveldb.BytewiseComparator` được mở với một comparator tên `lab.ReverseComparator`. Record #0 của MANIFEST mang tên comparator cũ, nên `VersionSet::Recover` trả `Invalid argument: leveldb.BytewiseComparator does not match existing comparator : lab.ReverseComparator`, và `LOG` ghi `Error recovering version set with 1 records`. `DBImpl::Recover` trả lỗi đó ngay ([`db/db_impl.cc` dòng 324-327](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L324-L327)), trước khi chọn log nào. Danh sách file sau lần mở giống hệt trước đó, chỉ thêm `LOG.old` vì `LOG` cũ được xoay.

Bước 5 chốt số của MANIFEST kế tiếp theo `NextFile` cũ, trước khi quét log. Ở S1, process chết sau khi đã cấp số 4 cho log mới `000004.log` nhưng chưa ghi số đó vào MANIFEST. Lần mở sau đặt `manifest_file_number_ = 4` và viết `MANIFEST-000004`. Hai file không đụng nhau vì tên khác nhau (`MANIFEST-000004` và `000004.log`), và `000004.log` bị xoá ngay trong lần mở đó.

### 3.2. Chọn log để replay

Log được replay khi số của nó lớn hơn hay bằng `LogNumber`, hoặc bằng `PrevLogNumber` ([`db/db_impl.cc` dòng 337-354](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L337-L354)). Điều kiện "lớn hơn hay bằng" thay cho "bằng" vì lần chạy trước có thể đã tạo log mới mà chưa kịp ghi số của nó vào MANIFEST (comment dòng 330-336). `PrevLogNumber` chỉ còn để đọc database của bản LevelDB cũ.

- **S1.** MANIFEST ghi `LogNumber 3`. Thư mục có `000003.log` và `000004.log`, nên cả hai được chọn. Log 4 được tạo lúc chuyển memtable, và chưa có edit nào ghi số 4.
- **S2.** Process chết sau khi `LogAndApply` của lần flush đã ghi `LogNumber 4`, ngay trước khi xoá `000003.log`. Log 3 không thoả `3 >= 4` nên không được replay. Dữ liệu của nó đã nằm trong table 5, và lần mở này xoá nó.

Cùng vòng lặp đó kiểm table thiếu. Tập `expected` lúc đầu chứa số của mọi table thuộc version. Mỗi file trong thư mục có tên hợp lệ xoá số của mình khỏi tập. Tập còn phần tử thì `Open` trả `N missing files; e.g.` kèm tên của một table thiếu (dòng 356-361). Ở S5, lab xoá `000005.ldb` của một database đã đóng sạch. `Open` trả `Corruption: 1 missing files; e.g.: db/000005.ldb` trước khi replay log nào. Không file dữ liệu nào bị đổi, chỉ `LOG` cũ thành `LOG.old`. Tên trong thông báo do `TableFileName` tạo nên luôn có đuôi `.ldb`.

### 3.3. Replay log

[`RecoverLogFile`](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L385-L503) đọc một log vào memtable theo các bước sau:

1. Mở file log. Lỗi thì đi qua `MaybeIgnoreError` (dòng 406-410): khi `paranoid_checks` tắt, hàm này ghi `Ignoring error ...` vào `LOG` và đổi status thành OK ([dòng 216-223](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L216-L223)).
2. Tạo bên đọc luôn kiểm CRC, kể cả khi `paranoid_checks` tắt (dòng 418-422). Comment nói lý do: thà bỏ cả một batch còn hơn đưa thông tin hỏng vào database, như một sequence quá lớn.
3. Với mỗi batch: batch dưới 12 byte bị báo `log record too small` (dòng 433-437). Batch hợp lệ được chèn vào memtable, và `max_sequence` lấy sequence lớn nhất đã chèn (dòng 438-453).
4. Memtable vượt `write_buffer_size` thì được ghi thành một table level 0 ngay giữa vòng đọc. `compactions` tăng một và `save_manifest = true` (dòng 455-466).
5. Hết log: nhánh `reuse_logs` có thể giữ memtable và log này (dòng 471-491, mục 4). Không thì memtable còn lại được ghi thành table level 0 (dòng 493-500, [lsm.md mục 4.4](../lsm/lsm.md#44-flush-khi-mở-database)).

Sau mỗi log, `Recover` gọi `MarkFileNumberUsed` để `next_file_number_` vượt số của log đó (dòng 372-375). Hết mọi log, `LastSequence` được nâng lên `max_sequence` (dòng 378-380). Table ghi lúc khôi phục luôn ở level 0, vì `WriteLevel0Table` được gọi với `base = nullptr` và chỉ chọn level khác khi có `base` ([dòng 531-540](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L531-L540)).

S1 cho thấy một hệ quả của thứ tự trên. Process bị kill ngay sau khi tạo `000005.ldb` cho lần flush, nên file còn 0 byte, và MANIFEST vẫn ghi `NextFile 4`. Lần mở sau đặt `next_file_number_ = 5`. Khi replay log 3, memtable vượt 64 KiB ngay sau batch thứ 46, đúng như lúc ghi, và table mới lại lấy số 5. `NewWritableFile` mở với `O_TRUNC`, nên file 0 byte cũ bị ghi đè thành 47079 byte. Log 4 thành table 6. Đọc được 47 key, đúng bằng 47 `Put` đã trả OK, kể cả `k0046` trả về ngay trước khi process chết.

Con số 46 đến từ cách memtable đếm bộ nhớ. `ApproximateMemoryUsage()` cộng mọi block mà arena đã cấp, mỗi block 4096 byte cộng 8 byte con trỏ ([`util/arena.cc` dòng 58-64](https://github.com/google/leveldb/blob/1.23/util/arena.cc#L58-L64)). Một entry của S1 dài 1016 byte: varint độ dài internal key 1 byte, internal key 13 byte (key 5 byte cộng tag 8 byte), varint độ dài value 2 byte và value 1000 byte ([`db/memtable.cc` dòng 86-88](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L86-L88)). Entry không quá 1024 byte nên được cắt từ một block 4096 byte, và phần thừa của block bị bỏ khi entry sau không vừa ([`util/arena.cc` dòng 20-30](https://github.com/google/leveldb/blob/1.23/util/arena.cc#L20-L30)). Mỗi entry còn kèm một node của skiplist dài 16 tới 104 byte. Bốn entry cùng bốn node nhỏ nhất đã cần 4128 byte, còn ba entry cùng head node và ba node cao nhất chỉ chiếm 3464 byte, nên mỗi block chứa đúng 3 entry. Lúc ghi, `Put` thứ 44 và 45 thấy 61560 byte (15 block). `Put` thứ 46 mở block thứ 16 và đẩy con số lên 65664. `Put` thứ 47 thấy 65664 vượt 65536 ([`db/db_impl.cc` dòng 1347-1348](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1347-L1348)) nên chuyển memtable. Lúc replay, điều kiện ở dòng 455 đúng lần đầu ngay sau batch thứ 46, với cùng con số 65664:

```bash
python3 -c "e = 1 + 13 + 2 + 1000; print(e, 4 * (e + 16), 104 + 3 * (e + 104), 15 * 4104, 16 * 4104, 64 * 1024)"
# -> 1016 4128 3464 61560 65664 65536
```

S3 cho thấy bước 1. Lab đổi quyền `000003.log` thành `000`, nên user thường không đọc được nó. Với `paranoid_checks` tắt, `LOG` ghi `Ignoring error IO error: db/000003.log: Permission denied` và `Open` trả OK. Lần mở đó đặt `LogNumber 5` cho log mới, rồi `RemoveObsoleteFiles` xoá log 3 vì 3 < 5. Xoá file chỉ cần quyền ghi trên thư mục, không cần quyền trên chính file. Lỗi được bỏ qua, rồi bước sau xoá luôn bản dữ liệu duy nhất: đọc được 0 key. Với `paranoid_checks` bật, `Open` trả `IO error: db/000003.log: Permission denied`, và không file dữ liệu nào bị đổi.

### 3.4. Ghi lại trạng thái

Sau `Recover`, `DB::Open` đưa database về trạng thái chạy bình thường ([dòng 1491-1515](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1491-L1515)):

1. Nếu không giữ memtable nào ở bước 5 của mục 3.3, tạo log mới với số `NewFileNumber()`.
2. Nếu `save_manifest`, đặt `PrevLogNumber 0` và `LogNumber` bằng số log đang dùng, rồi gọi `LogAndApply`. Lần gọi đầu sau khi mở tạo MANIFEST mới tên theo `manifest_file_number_`. File mới có record #0 là snapshot của version, record #1 là edit, rồi được Sync. Sau đó `SetCurrentFile` ghi `<n>.dbtmp`, Sync nó, và đổi tên thành `CURRENT` ([`db/version_set.cc` dòng 804-838](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L804-L838), [`db/filename.cc` dòng 123-139](https://github.com/google/leveldb/blob/1.23/db/filename.cc#L123-L139)).
3. `RemoveObsoleteFiles` xoá log có số nhỏ hơn `LogNumber` (trừ `PrevLogNumber`, [lsm.md mục 4.3](../lsm/lsm.md#43-xoá-log-cũ)), MANIFEST có số nhỏ hơn MANIFEST hiện tại, table không thuộc version nào, và file tạm không thuộc lần ghi nào đang chạy ([dòng 240-262](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L240-L262)).
4. `MaybeScheduleCompaction` lên lịch compaction nếu cần.

Ở S1, log mới là số 7. `MANIFEST-000004` dài 117 byte: record #0 ở offset 0 chỉ có comparator, record #1 ở offset 35 có `LogNumber 7`, `NextFile 8`, `LastSeq 47` và hai `AddFile`. Sau đó log 3, log 4 và `MANIFEST-000002` bị xoá.

Thứ tự ở bước 2 và 3 là điều giữ cho crash giữa chừng an toàn. MANIFEST mới được Sync trước khi `CURRENT` đổi, và file cũ chỉ bị xoá sau khi `CURRENT` đã trỏ tới MANIFEST mới. Crash ở bất kỳ điểm nào giữa chúng để lại hoặc `CURRENT` cũ cùng mọi file cũ, hoặc `CURRENT` mới. Mục 5.2 crash ở từng điểm đó, bằng cả kill lẫn OS crash.

S6 là nhánh `reuse_logs`. MANIFEST cũ dài 50 byte, nhỏ hơn `max_file_size` 2 MiB, nên được giữ: `LOG` ghi `Reusing MANIFEST db/MANIFEST-000002` ([`db/version_set.cc` dòng 995-1024](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L995-L1024)). Lúc replay log 3, memtable vượt 64 KiB ngay sau batch thứ 46 và được ghi thành table 5 trong vòng đọc (dòng 455-466), nên `save_manifest` thành true. Env thăm dò in `flush inside the read loop` cho lần ghi đó. Dù không vượt, log 3 cũng không được giữ, vì nhánh `reuse_logs` chỉ xét log cuối ([dòng 472](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L472)). Log 4 là log cuối và không có lần flush nào trong lúc đọc nó, nên được giữ: `Reusing old log db/000004.log`. Không có log mới. `LogAndApply` nối record mới vào `MANIFEST-000002`, file thành 99 byte, và `CURRENT` không đổi.

### 3.5. `paranoid_checks`

`paranoid_checks` không đổi cách đọc log. Bên đọc luôn kiểm CRC và luôn báo cùng các chỗ hỏng như ở mục 2.2. Option này chỉ đổi việc `DB::Open` làm gì khi nhận được một lần báo. Reporter của `RecoverLogFile` luôn ghi một dòng vào `LOG` ([dòng 388-399](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L388-L399)). Khi `paranoid_checks` tắt, nó không có con trỏ tới status (dòng 417), nên dòng `LOG` mang tiền tố `(ignoring error)` và replay đi tiếp. Khi bật, nó ghi lỗi đầu tiên vào status.

<div align="center">

| Chỗ | `paranoid_checks` tắt (mặc định) | `paranoid_checks` bật |
|:---|:---|:---|
| Bên đọc log báo một chỗ hỏng | `LOG` ghi `(ignoring error) ...`, replay đi tiếp | `LOG` ghi lỗi, replay dừng, `Open` lỗi |
| Không mở được log, chèn batch lỗi (`MaybeIgnoreError`) | `LOG` ghi `Ignoring error ...`, coi như OK | `Open` lỗi |
| Nhánh im lặng của bên đọc (cuối file, byte 0, type 5) | không báo | không báo |
| MANIFEST hỏng | `Open` lỗi | `Open` lỗi |
| Checksum của block khi compaction đọc table | không kiểm | kiểm ([`db/version_set.cc` dòng 1222](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1222)) |
| Checksum của block khi `RepairDB` quét table | không kiểm | kiểm (mục 6.5) |

</div>

Bật `paranoid_checks` không làm replay dừng đúng tại byte hỏng. Vòng đọc là `while (reader.ReadRecord(&record, &scratch) && status.ok())` ([dòng 432](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L432)), và `ReadRecord` chạy trước khi status được kiểm. Sau lần báo đầu tiên, bên đọc vẫn đọc tiếp tới batch nguyên vẹn kế tiếp, và vẫn ghi vào `LOG` các chỗ hỏng gặp trên đường. Ca 7 và 8 ở mục 2.3 có đủ ba dòng `dropping` cả khi bật. Batch đọc được sau đó không được chèn, vòng dừng, và `Open` trả đúng lỗi đầu tiên.

## 4. `reuse_logs` và đuôi log hỏng

`reuse_logs` cho `DB::Open` dùng tiếp log cuối và MANIFEST cũ thay vì flush log và viết MANIFEST mới. Option này có nhãn "EXPERIMENTAL" và mặc định tắt ([`include/leveldb/options.h` dòng 133-137](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L133-L137)). Commit thêm option này nói nó bỏ được ba lần `fdatasync` và một compaction ở mỗi lần mở ([commit `ac1d69d`](https://github.com/google/leveldb/commit/ac1d69da31205a979b5a8510f33c31ae977530f0)). Lần mở không flush log nên cũng không sinh table nhỏ ([lsm.md mục 4.4](../lsm/lsm.md#44-flush-khi-mở-database), [mục 8.2](../lsm/lsm.md#82-giới-hạn-ram)). Cái giá nằm ở chỗ quy tắc của bên đọc giả định đuôi cụt luôn ở cuối file. Khi dùng lại log, writer nối record mới ngay sau đuôi đó mà không kiểm gì. `log::Writer(dest, dest_length)` chỉ đặt `block_offset_ = dest_length % 32768` ([`db/log_writer.cc` dòng 27-30](https://github.com/google/leveldb/blob/1.23/db/log_writer.cc#L27-L30), nhánh reuse ở [`db/db_impl.cc` dòng 471-491](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L471-L491)). Lần mở sau đọc lại đuôi cũ như một header nằm giữa file.

Hình dưới đây là ba phiên của ca D2 trong lab bên dưới. Phiên 1 để lại payload cụt của `c`. Phiên 2 bỏ qua nó và ghi `n1`-`n3` nối ngay sau. Phiên 3 đọc header của `c`, thấy độ dài khai báo giờ phủ lên byte của `n1`, và CRC sai:

<p align="center">
  <img src="images/reuse_torn_tail.svg" alt="Ba phiên của một log khi bật reuse_logs: phiên 1 để lại record c cụt ở cuối file, phiên 2 dừng lặng lẽ ở đó và nối n1 tới n3 tại offset 311, phiên 3 đọc lại header của c, CRC sai và bỏ 437 byte gồm cả n1 tới n3">
</p>

Chương trình dưới đây chạy năm ca, mỗi ca ba phiên, mỗi phiên là một process. Phiên 1 dựng đuôi hỏng. Phiên 2 mở lại, ghi `n1`, `n2`, `n3` (value 100 byte), rồi đóng sạch. Phiên 3 mở hai bản chép của trạng thái sau phiên 2, với `paranoid_checks` tắt và bật. Mỗi ca chạy với `reuse_logs` bật, và chạy lại với `reuse_logs` tắt để đối chứng. D1b dùng cùng đuôi với D1, nhưng phiên 2 ghi một batch `big2` 100000 byte thay cho `n1`-`n3`, để batch mới bắt đầu bằng một mảnh FIRST. Các đuôi hỏng được dựng như sau:

<div align="center">

| Ca | Đuôi hỏng sau phiên 1 | Cách dựng |
|:---|:---|:---|
| D1, D1b | Mảnh FIRST của batch `big` 100000 byte, không có mảnh sau | `EnvWrapper` gửi SIGKILL ngay sau `Flush` của mảnh FIRST: process chết thật giữa hai `write()` |
| D2 | Payload của `c` cụt ở offset 311 | `truncate` file log |
| D3 | 3727 byte 0 sau `c`, tới offset 4096 | nối byte 0 vào file log |
| D4 | Record cuối của MANIFEST chỉ có header và 16 trong 33 byte payload | `EnvWrapper` chỉ cho qua một phần record rồi SIGKILL |

</div>

<details>
<summary>Code (reuse.cpp)</summary>

```cpp
// Lab: LevelDB 1.23 reuse_logs with a damaged tail in the log or MANIFEST.
// One binary, several modes, each run is one process (one "session"):
//   reuse kill-log DIR        new DB, Put a,b,c then big (100000 B); SIGKILL
//                             right after the real Flush() of big's FIRST
//                             fragment (4th Flush of the log file)
//   reuse kill-manifest DIR   new DB with reuse_logs=true, Put a,b,c, force a
//                             memtable flush; the MANIFEST record of that flush
//                             gets its header and half its payload, then the
//                             real Flush() and SIGKILL
//   reuse init DIR            new DB, Put a,b,c, close
//   reuse write DIR REUSE PARANOID FLUSH KEY...
//                             open, Put each KEY (value 100 B, or 100000 B for
//                             keys starting with "big"), optional forced
//                             memtable flush, close
//   reuse read DIR REUSE PARANOID OLD_KEYS NEW_KEYS
//                             open, print status and which keys are present
//   reuse dump FILE           list the physical records of a log/MANIFEST file
// Every mode prints the DB info log lines as "LOG ..." (no timestamp, no tid).
// Build:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     reuse.cpp leveldb-1.23/build/libleveldb.a -o reuse
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "db/log_format.h"
#include "db/version_edit.h"
#include "db/write_batch_internal.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/write_batch.h"
#include "util/coding.h"
#include "util/crc32c.h"

using leveldb::Slice;
using leveldb::Status;

static const size_t BLOCK = leveldb::log::kBlockSize;
static const size_t HEADER = leveldb::log::kHeaderSize;

class stdout_logger : public leveldb::Logger {
 public:
  void Logv(const char* format, std::va_list ap) override {
    char buf[1024];
    std::vsnprintf(buf, sizeof(buf), format, ap);
    size_t n = std::strlen(buf);
    while (n > 0 && buf[n - 1] == '\n') buf[--n] = '\0';
    std::printf("LOG %s\n", buf);
    std::fflush(stdout);
  }
};

static std::string base_name(const std::string& path) {
  size_t p = path.rfind('/');
  if (p == std::string::npos) return path;
  return path.substr(p + 1);
}

// kill_after_flush > 0: SIGKILL right after that many real Flush() calls.
// cut_armed: the next Append pair (header, payload) is cut to header + half
// payload, then real Flush() and SIGKILL.
static int kill_after_flush = 0;
static std::atomic<bool> cut_armed{false};

class killing_file : public leveldb::WritableFile {
 public:
  killing_file(leveldb::WritableFile* target, const std::string& name)
      : target_(target), name_(name) {}
  ~killing_file() override { delete target_; }

  Status Append(const Slice& data) override {
    if (cut_armed.load()) {
      appends_++;
      if (appends_ == 2) {
        size_t half = data.size() / 2;
        std::printf("cut: %s payload %zu bytes, write %zu, then SIGKILL\n",
                    name_.c_str(), data.size(), half);
        target_->Append(Slice(data.data(), half));
        target_->Flush();
        std::fflush(stdout);
        kill(getpid(), SIGKILL);
      }
    }
    return target_->Append(data);
  }
  Status Close() override { return target_->Close(); }
  Status Flush() override {
    Status s = target_->Flush();
    flushes_++;
    if (kill_after_flush > 0 && flushes_ == kill_after_flush) {
      std::printf("SIGKILL after Flush #%d of %s\n", flushes_, name_.c_str());
      std::fflush(stdout);
      kill(getpid(), SIGKILL);
    }
    return s;
  }
  Status Sync() override { return target_->Sync(); }

 private:
  leveldb::WritableFile* target_;
  std::string name_;
  int flushes_ = 0;
  int appends_ = 0;
};

class killing_env : public leveldb::EnvWrapper {
 public:
  explicit killing_env(const std::string& pattern)
      : EnvWrapper(leveldb::Env::Default()), pattern_(pattern) {}

  Status NewWritableFile(const std::string& f,
                         leveldb::WritableFile** r) override {
    return wrap(target()->NewWritableFile(f, r), f, r);
  }
  Status NewAppendableFile(const std::string& f,
                           leveldb::WritableFile** r) override {
    return wrap(target()->NewAppendableFile(f, r), f, r);
  }

 private:
  Status wrap(Status s, const std::string& f, leveldb::WritableFile** r) {
    if (s.ok() && base_name(f).find(pattern_) != std::string::npos) {
      *r = new killing_file(*r, base_name(f));
    }
    return s;
  }
  std::string pattern_;
};

static stdout_logger logger;

static leveldb::Options make_options(bool reuse, bool paranoid) {
  leveldb::Options o;
  o.compression = leveldb::kNoCompression;
  o.reuse_logs = reuse;
  o.paranoid_checks = paranoid;
  o.info_log = &logger;
  return o;
}

static std::string value_for(const std::string& key) {
  size_t len = 100;
  if (key.rfind("big", 0) == 0) len = 100000;
  return std::string(len, key.back());
}

static std::vector<std::string> split(const std::string& s) {
  std::vector<std::string> out;
  std::stringstream in(s);
  std::string item;
  while (std::getline(in, item, ',')) {
    if (!item.empty()) out.push_back(item);
  }
  return out;
}

static leveldb::DB* open_or_die(const leveldb::Options& o,
                                const std::string& dir) {
  leveldb::DB* db = nullptr;
  Status s = leveldb::DB::Open(o, dir, &db);
  std::printf("open: %s\n", s.ToString().c_str());
  if (!s.ok()) std::exit(1);
  return db;
}

static void put(leveldb::DB* db, const std::string& key) {
  Status s = db->Put(leveldb::WriteOptions(), key, value_for(key));
  std::printf("put %s (%zu B): %s\n", key.c_str(), value_for(key).size(),
              s.ToString().c_str());
  std::fflush(stdout);
}

static int mode_kill_log(const std::string& dir) {
  killing_env env(".log");
  leveldb::Options o = make_options(false, false);
  o.create_if_missing = true;
  o.env = &env;
  leveldb::DB* db = open_or_die(o, dir);
  kill_after_flush = 4;
  for (const char* k : {"a", "b", "c", "big"}) put(db, k);
  std::printf("not killed\n");
  return 1;
}

static int mode_kill_manifest(const std::string& dir) {
  killing_env env("MANIFEST");
  leveldb::Options o = make_options(true, false);
  o.create_if_missing = true;
  o.env = &env;
  leveldb::DB* db = open_or_die(o, dir);
  for (const char* k : {"a", "b", "c"}) put(db, k);
  cut_armed.store(true);
  Status s = static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
  std::printf("flush: %s (not killed)\n", s.ToString().c_str());
  return 1;
}

static int mode_init(const std::string& dir) {
  leveldb::Options o = make_options(false, false);
  o.create_if_missing = true;
  leveldb::DB* db = open_or_die(o, dir);
  for (const char* k : {"a", "b", "c"}) put(db, k);
  delete db;
  return 0;
}

static int mode_write(const std::string& dir, bool reuse, bool paranoid,
                      bool flush, const std::vector<std::string>& keys) {
  leveldb::DB* db = open_or_die(make_options(reuse, paranoid), dir);
  for (const std::string& k : keys) put(db, k);
  if (flush) {
    Status s = static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
    std::printf("flush: %s\n", s.ToString().c_str());
  }
  delete db;
  return 0;
}

static int mode_read(const std::string& dir, bool reuse, bool paranoid,
                     const std::string& old_keys, const std::string& new_keys) {
  leveldb::DB* db = nullptr;
  Status s = leveldb::DB::Open(make_options(reuse, paranoid), dir, &db);
  std::printf("open: %s\n", s.ToString().c_str());
  if (!s.ok()) {
    std::printf("RESULT %s|-\n", s.ToString().c_str());
    return 0;
  }
  std::string found_new;
  for (int pass = 0; pass < 2; pass++) {
    std::vector<std::string> keys = split(pass == 0 ? old_keys : new_keys);
    std::string present;
    std::string missing;
    for (const std::string& k : keys) {
      std::string v;
      Status g = db->Get(leveldb::ReadOptions(), k, &v);
      if (g.ok() && v == value_for(k)) {
        present += " " + k;
      } else {
        missing += " " + k;
      }
    }
    std::printf("%s keys: present [%s ] missing [%s ]\n",
                pass == 0 ? "old" : "new", present.c_str(), missing.c_str());
    if (pass == 1) found_new = present;
  }
  if (found_new.empty()) found_new = " none";
  std::printf("RESULT OK|%s\n", found_new.c_str() + 1);
  delete db;
  return 0;
}

class key_lister : public leveldb::WriteBatch::Handler {
 public:
  void Put(const Slice& key, const Slice& value) override {
    out += " put " + key.ToString() + "(" + std::to_string(value.size()) + ")";
  }
  void Delete(const Slice& key) override { out += " del " + key.ToString(); }
  std::string out;
};

static const char* type_name(unsigned t) {
  switch (t) {
    case leveldb::log::kFullType:
      return "FULL";
    case leveldb::log::kFirstType:
      return "FIRST";
    case leveldb::log::kMiddleType:
      return "MIDDLE";
    case leveldb::log::kLastType:
      return "LAST";
    default:
      return "?";
  }
}

// Why the bytes at pos are not a valid physical record ("" if valid).
static std::string invalid_reason(const std::string& d, size_t pos,
                                  size_t block_end) {
  if (pos + HEADER > d.size()) return "header cut by EOF";
  const unsigned char* h = reinterpret_cast<const unsigned char*>(&d[pos]);
  unsigned len = h[4] | (h[5] << 8);
  unsigned type = h[6];
  if (type == 0 && len == 0) return "zero header (type 0, length 0)";
  if (type < 1 || type > 4) return "bad type " + std::to_string(type);
  if (pos + HEADER + len > d.size())
    return "length " + std::to_string(len) + " past EOF";
  if (pos + HEADER + len > block_end)
    return "length " + std::to_string(len) + " past block end";
  uint32_t want = leveldb::crc32c::Unmask(leveldb::DecodeFixed32(&d[pos]));
  uint32_t got = leveldb::crc32c::Value(&d[pos + 6], 1 + len);
  if (want != got) return "checksum mismatch, length " + std::to_string(len);
  return "";
}

static std::string describe(const std::string& file, unsigned type,
                            const std::string& payload) {
  if (type != leveldb::log::kFullType) return "";
  if (base_name(file).rfind("MANIFEST", 0) == 0) {
    leveldb::VersionEdit e;
    if (!e.DecodeFrom(payload).ok()) return " (undecodable edit)";
    std::string s = e.DebugString();
    std::string out;
    bool space = false;
    for (char ch : s) {
      if (ch == '\n' || ch == ' ') {
        space = true;
        continue;
      }
      if (space && !out.empty()) out += ' ';
      space = false;
      out += ch;
    }
    return " " + out;
  }
  if (payload.size() < 12) return " (too small)";
  leveldb::WriteBatch b;
  leveldb::WriteBatchInternal::SetContents(&b, payload);
  key_lister l;
  b.Iterate(&l);
  return " seq " +
         std::to_string(leveldb::WriteBatchInternal::Sequence(&b)) + l.out;
}

static int mode_dump(const std::string& file) {
  std::ifstream in(file, std::ios::binary);
  std::string d((std::istreambuf_iterator<char>(in)),
                std::istreambuf_iterator<char>());
  std::printf("dump %s: %zu bytes\n", base_name(file).c_str(), d.size());
  size_t pos = 0;
  while (pos < d.size()) {
    size_t block_end = (pos / BLOCK + 1) * BLOCK;
    if (block_end - pos < HEADER) {
      std::printf("  %6zu trailer %zu bytes\n", pos, block_end - pos);
      pos = block_end;
      continue;
    }
    std::string why = invalid_reason(d, pos, block_end);
    if (why.empty()) {
      const unsigned char* h = reinterpret_cast<const unsigned char*>(&d[pos]);
      unsigned len = h[4] | (h[5] << 8);
      std::string payload = d.substr(pos + HEADER, len);
      std::printf("  %6zu %-6s len %5u%s\n", pos, type_name(h[6]), len,
                  describe(file, h[6], payload).c_str());
      pos += HEADER + len;
      continue;
    }
    size_t start = pos;
    size_t limit = block_end < d.size() ? block_end : d.size();
    bool all_zero = true;
    while (pos < limit) {
      if (pos > start && invalid_reason(d, pos, block_end).empty()) break;
      if (d[pos] != 0) all_zero = false;
      pos++;
    }
    std::printf("  %6zu junk %zu bytes%s (first: %s)\n", start, pos - start,
                all_zero ? ", all zero" : "", why.c_str());
  }
  return 0;
}

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  if (argc < 3) {
    std::fprintf(stderr, "usage: see header comment\n");
    return 2;
  }
  std::string mode = argv[1];
  std::string dir = argv[2];
  if (mode == "kill-log") return mode_kill_log(dir);
  if (mode == "kill-manifest") return mode_kill_manifest(dir);
  if (mode == "init") return mode_init(dir);
  if (mode == "dump") return mode_dump(dir);
  if (mode == "write" && argc >= 6) {
    std::vector<std::string> keys(argv + 6, argv + argc);
    return mode_write(dir, std::atoi(argv[3]) != 0, std::atoi(argv[4]) != 0,
                      std::atoi(argv[5]) != 0, keys);
  }
  if (mode == "read" && argc == 7) {
    return mode_read(dir, std::atoi(argv[3]) != 0, std::atoi(argv[4]) != 0,
                     argv[5], argv[6]);
  }
  std::fprintf(stderr, "bad arguments\n");
  return 2;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs the three sessions of every case with reuse_logs=1 and the control
# reuse_logs=0, then prints a summary table and the byte arithmetic.
# Each ./reuse call is a separate process. Run from the lab directory:
#   bash run.sh
set -u
R=./reuse
SUMMARY=summary.txt
: > "$SUMMARY"

files_of() {
  for f in $(ls "$1"); do stat -c '  %n %s' "$1/$f"; done
}

dump_all() {
  for f in $(ls "$1" | grep -E '\.log$|^MANIFEST-'); do $R dump "$1/$f"; done
}

# run_case NAME PHASE1 TARGET OLD_KEYS NEW_KEYS FLUSH2 REUSE
#   PHASE1: kill-log | kill-manifest | torn | zero
#   TARGET: file whose tail is damaged (log or MANIFEST)
run_case() {
  local name=$1 phase1=$2 target=$3 old=$4 new=$5 flush2=$6 reuse=$7
  local dir=$name-r$reuse
  echo "=================== $name reuse_logs=$reuse ==================="
  mkdir "$dir"
  echo "--- session 1 ($phase1)"
  case $phase1 in
    kill-log) $R kill-log "$dir/db"; echo "session 1 exit status $?" ;;
    kill-manifest) $R kill-manifest "$dir/db"; echo "session 1 exit status $?" ;;
    torn)
      $R init "$dir/db"
      truncate -s 311 "$dir/db/$target"
      echo "truncated $target to 311 bytes" ;;
    zero)
      $R init "$dir/db"
      truncate -s 4096 "$dir/db/$target"
      echo "extended $target with zero bytes to 4096 bytes" ;;
  esac
  files_of "$dir/db"
  dump_all "$dir/db"
  local cut
  cut=$(stat -c %s "$dir/db/$target")

  echo "--- session 2 (reuse_logs=$reuse, paranoid_checks=0)"
  cp -r "$dir/db" "$dir/p2-paranoid"
  local keys2
  keys2=$(echo "$new" | tr ',' ' ')
  $R write "$dir/db" "$reuse" 0 "$flush2" $keys2
  files_of "$dir/db"
  dump_all "$dir/db"
  if [ -f "$dir/db/$target" ]; then
    echo "hex around the junction at $cut in $target:"
    xxd -s $((cut - 32)) -l 64 "$dir/db/$target"
  else
    echo "$target no longer exists"
  fi
  echo "same session 2 with paranoid_checks=1 on a copy:"
  $R write "$dir/p2-paranoid" "$reuse" 1 "$flush2" $keys2 | grep -E '^open|dropping'
  if diff -r -q "$dir/db" "$dir/p2-paranoid" > /dev/null; then
    echo "files identical to the paranoid_checks=0 run"
  else
    echo "files differ from the paranoid_checks=0 run"
  fi

  local p status
  for p in 0 1; do
    echo "--- session 3 (reuse_logs=$reuse, paranoid_checks=$p, copy of session 2 state)"
    cp -r "$dir/db" "$dir/p3-$p"
    status=$($R read "$dir/p3-$p" "$reuse" "$p" "$old" "$new")
    echo "$status" | grep -v '^RESULT'
    echo "$status" | grep '^RESULT' | sed "s/^RESULT /$name|$reuse|$p|/" >> "$SUMMARY"
  done
}

for reuse in 1 0; do
  run_case D1 kill-log 000003.log a,b,c,big n1,n2,n3 0 "$reuse"
  run_case D1b kill-log 000003.log a,b,c,big big2 0 "$reuse"
  run_case D2 torn 000003.log a,b,c n1,n2,n3 0 "$reuse"
  run_case D3 zero 000003.log a,b,c n1,n2,n3 0 "$reuse"
  run_case D4 kill-manifest MANIFEST-000001 a,b,c n1,n2,n3 0 "$reuse"
done

echo "=================== summary ==================="
echo "case | reuse | session 3 paranoid=0 (status, new keys) | session 3 paranoid=1"
for name in D1 D1b D2 D3 D4; do
  for reuse in 1 0; do
    p0=$(grep "^$name|$reuse|0|" "$SUMMARY" | cut -d'|' -f4,5 | sed 's/|/, new: /')
    p1=$(grep "^$name|$reuse|1|" "$SUMMARY" | cut -d'|' -f4,5 | sed 's/|/, new: /')
    echo "$name | $reuse | $p0 | $p1"
  done
done

echo "=================== arithmetic ==================="
echo -n "batch payload of a 100 B value, key length 1 and 2: "
python3 -c 'print(12 + 1 + 1 + 1 + 1 + 100, 12 + 1 + 1 + 2 + 1 + 100)'
echo -n "big: logical record size, FIRST payload after a,b,c: "
python3 -c 'r = 12 + 1 + 1 + 3 + 3 + 100000; print(r, 32768 - 3 * (7 + 116) - 7)'
echo -n "big2: logical record size, LAST payload after FIRST+2 MIDDLE: "
python3 -c 'r = 12 + 1 + 1 + 4 + 3 + 100000; print(r, r - 3 * (32768 - 7))'
echo -n "D2: cut offset (half of c's payload), bytes from c's header to EOF: "
python3 -c 'c = 2 * 123; print(c + 7 + 116 // 2, 311 + 3 * 124 - c)'
echo -n "D3: zero bytes after c, offset of n1: "
python3 -c 'print(4096 - 3 * 123, 4096 % 32768)'
echo -n "D4: MANIFEST after session 1, after session 2, bytes left after record 1: "
python3 -c 'a = 7 + 34; t = a + 7 + 33 // 2; e = t + 7 + 33; print(t, e, e - a)'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include reuse.cpp leveldb-1.23/build/libleveldb.a -o reuse
bash run.sh
# -> =================== D1 reuse_logs=1 ===================
# -> --- session 1 (kill-log)
# -> LOG Creating DB D1-r1/db since it was missing.
# -> LOG Delete type=3 #1
# -> open: OK
# -> put a (100 B): OK
# -> put b (100 B): OK
# -> put c (100 B): OK
# -> SIGKILL after Flush #4 of 000003.log
# -> run.sh: line 28: 83360 Killed                  $R kill-log "$dir/db"
# -> session 1 exit status 137
# ->   D1-r1/db/000003.log 32768
# ->   D1-r1/db/CURRENT 16
# ->   D1-r1/db/LOCK 0
# ->   D1-r1/db/MANIFEST-000002 50
# -> dump 000003.log: 32768 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# ->      369 FIRST  len 32392
# -> dump MANIFEST-000002: 50 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len     8 VersionEdit { LogNumber: 3 PrevLogNumber: 0 NextFile: 4 LastSeq: 0 }
# -> --- session 2 (reuse_logs=1, paranoid_checks=0)
# -> LOG Reusing MANIFEST D1-r1/db/MANIFEST-000002
# -> LOG Recovering log #3
# -> LOG Reusing old log D1-r1/db/000003.log 
# -> open: OK
# -> put n1 (100 B): OK
# -> put n2 (100 B): OK
# -> put n3 (100 B): OK
# ->   D1-r1/db/000003.log 33140
# ->   D1-r1/db/CURRENT 16
# ->   D1-r1/db/LOCK 0
# ->   D1-r1/db/MANIFEST-000002 50
# -> dump 000003.log: 33140 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# ->      369 FIRST  len 32392
# ->    32768 FULL   len   117 seq 4 put n1(100)
# ->    32892 FULL   len   117 seq 5 put n2(100)
# ->    33016 FULL   len   117 seq 6 put n3(100)
# -> dump MANIFEST-000002: 50 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len     8 VersionEdit { LogNumber: 3 PrevLogNumber: 0 NextFile: 4 LastSeq: 0 }
# -> hex around the junction at 32768 in 000003.log:
# -> 00007fe0: 6767 6767 6767 6767 6767 6767 6767 6767  gggggggggggggggg
# -> 00007ff0: 6767 6767 6767 6767 6767 6767 6767 6767  gggggggggggggggg
# -> 00008000: c59b 59d8 7500 0104 0000 0000 0000 0001  ..Y.u...........
# -> 00008010: 0000 0001 026e 3164 3131 3131 3131 3131  .....n1d11111111
# -> same session 2 with paranoid_checks=1 on a copy:
# -> open: OK
# -> files identical to the paranoid_checks=0 run
# -> --- session 3 (reuse_logs=1, paranoid_checks=0, copy of session 2 state)
# -> LOG Reusing MANIFEST D1-r1/p3-0/MANIFEST-000002
# -> LOG Recovering log #3
# -> LOG (ignoring error) D1-r1/p3-0/000003.log: dropping 32392 bytes; Corruption: partial record without end(1)
# -> LOG Reusing old log D1-r1/p3-0/000003.log 
# -> open: OK
# -> old keys: present [ a b c ] missing [ big ]
# -> new keys: present [ n1 n2 n3 ] missing [ ]
# -> --- session 3 (reuse_logs=1, paranoid_checks=1, copy of session 2 state)
# -> LOG Reusing MANIFEST D1-r1/p3-1/MANIFEST-000002
# -> LOG Recovering log #3
# -> LOG D1-r1/p3-1/000003.log: dropping 32392 bytes; Corruption: partial record without end(1)
# -> open: Corruption: partial record without end(1)
# -> =================== D1b reuse_logs=1 ===================
# -> --- session 1 (kill-log)
# -> LOG Creating DB D1b-r1/db since it was missing.
# -> LOG Delete type=3 #1
# -> open: OK
# -> put a (100 B): OK
# -> put b (100 B): OK
# -> put c (100 B): OK
# -> SIGKILL after Flush #4 of 000003.log
# -> run.sh: line 28: 83406 Killed                  $R kill-log "$dir/db"
# -> session 1 exit status 137
# ->   D1b-r1/db/000003.log 32768
# ->   D1b-r1/db/CURRENT 16
# ->   D1b-r1/db/LOCK 0
# ->   D1b-r1/db/MANIFEST-000002 50
# -> dump 000003.log: 32768 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# ->      369 FIRST  len 32392
# -> dump MANIFEST-000002: 50 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len     8 VersionEdit { LogNumber: 3 PrevLogNumber: 0 NextFile: 4 LastSeq: 0 }
# -> --- session 2 (reuse_logs=1, paranoid_checks=0)
# -> LOG Reusing MANIFEST D1b-r1/db/MANIFEST-000002
# -> LOG Recovering log #3
# -> LOG Reusing old log D1b-r1/db/000003.log 
# -> open: OK
# -> put big2 (100000 B): OK
# ->   D1b-r1/db/000003.log 132817
# ->   D1b-r1/db/CURRENT 16
# ->   D1b-r1/db/LOCK 0
# ->   D1b-r1/db/MANIFEST-000002 50
# -> dump 000003.log: 132817 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# ->      369 FIRST  len 32392
# ->    32768 FIRST  len 32761
# ->    65536 MIDDLE len 32761
# ->    98304 MIDDLE len 32761
# ->   131072 LAST   len  1738
# -> dump MANIFEST-000002: 50 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len     8 VersionEdit { LogNumber: 3 PrevLogNumber: 0 NextFile: 4 LastSeq: 0 }
# -> hex around the junction at 32768 in 000003.log:
# -> 00007fe0: 6767 6767 6767 6767 6767 6767 6767 6767  gggggggggggggggg
# -> 00007ff0: 6767 6767 6767 6767 6767 6767 6767 6767  gggggggggggggggg
# -> 00008000: 14b9 18c6 f97f 0204 0000 0000 0000 0001  ................
# -> 00008010: 0000 0001 0462 6967 32a0 8d06 3232 3232  .....big2...2222
# -> same session 2 with paranoid_checks=1 on a copy:
# -> open: OK
# -> files identical to the paranoid_checks=0 run
# -> --- session 3 (reuse_logs=1, paranoid_checks=0, copy of session 2 state)
# -> LOG Reusing MANIFEST D1b-r1/p3-0/MANIFEST-000002
# -> LOG Recovering log #3
# -> LOG (ignoring error) D1b-r1/p3-0/000003.log: dropping 32392 bytes; Corruption: partial record without end(2)
# -> LOG Reusing old log D1b-r1/p3-0/000003.log 
# -> open: OK
# -> old keys: present [ a b c ] missing [ big ]
# -> new keys: present [ big2 ] missing [ ]
# -> --- session 3 (reuse_logs=1, paranoid_checks=1, copy of session 2 state)
# -> LOG Reusing MANIFEST D1b-r1/p3-1/MANIFEST-000002
# -> LOG Recovering log #3
# -> LOG D1b-r1/p3-1/000003.log: dropping 32392 bytes; Corruption: partial record without end(2)
# -> open: Corruption: partial record without end(2)
# -> =================== D2 reuse_logs=1 ===================
# -> --- session 1 (torn)
# -> LOG Creating DB D2-r1/db since it was missing.
# -> LOG Delete type=3 #1
# -> open: OK
# -> put a (100 B): OK
# -> put b (100 B): OK
# -> put c (100 B): OK
# -> truncated 000003.log to 311 bytes
# ->   D2-r1/db/000003.log 311
# ->   D2-r1/db/CURRENT 16
# ->   D2-r1/db/LOCK 0
# ->   D2-r1/db/MANIFEST-000002 50
# -> dump 000003.log: 311 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 junk 65 bytes (first: length 116 past EOF)
# -> dump MANIFEST-000002: 50 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len     8 VersionEdit { LogNumber: 3 PrevLogNumber: 0 NextFile: 4 LastSeq: 0 }
# -> --- session 2 (reuse_logs=1, paranoid_checks=0)
# -> LOG Reusing MANIFEST D2-r1/db/MANIFEST-000002
# -> LOG Recovering log #3
# -> LOG Reusing old log D2-r1/db/000003.log 
# -> open: OK
# -> put n1 (100 B): OK
# -> put n2 (100 B): OK
# -> put n3 (100 B): OK
# ->   D2-r1/db/000003.log 683
# ->   D2-r1/db/CURRENT 16
# ->   D2-r1/db/LOCK 0
# ->   D2-r1/db/MANIFEST-000002 50
# -> dump 000003.log: 683 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 junk 65 bytes (first: checksum mismatch, length 116)
# ->      311 FULL   len   117 seq 3 put n1(100)
# ->      435 FULL   len   117 seq 4 put n2(100)
# ->      559 FULL   len   117 seq 5 put n3(100)
# -> dump MANIFEST-000002: 50 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len     8 VersionEdit { LogNumber: 3 PrevLogNumber: 0 NextFile: 4 LastSeq: 0 }
# -> hex around the junction at 311 in 000003.log:
# -> 00000117: 6363 6363 6363 6363 6363 6363 6363 6363  cccccccccccccccc
# -> 00000127: 6363 6363 6363 6363 6363 6363 6363 6363  cccccccccccccccc
# -> 00000137: 305d 06b1 7500 0103 0000 0000 0000 0001  0]..u...........
# -> 00000147: 0000 0001 026e 3164 3131 3131 3131 3131  .....n1d11111111
# -> same session 2 with paranoid_checks=1 on a copy:
# -> open: OK
# -> files identical to the paranoid_checks=0 run
# -> --- session 3 (reuse_logs=1, paranoid_checks=0, copy of session 2 state)
# -> LOG Reusing MANIFEST D2-r1/p3-0/MANIFEST-000002
# -> LOG Recovering log #3
# -> LOG (ignoring error) D2-r1/p3-0/000003.log: dropping 437 bytes; Corruption: checksum mismatch
# -> LOG Reusing old log D2-r1/p3-0/000003.log 
# -> open: OK
# -> old keys: present [ a b ] missing [ c ]
# -> new keys: present [ ] missing [ n1 n2 n3 ]
# -> --- session 3 (reuse_logs=1, paranoid_checks=1, copy of session 2 state)
# -> LOG Reusing MANIFEST D2-r1/p3-1/MANIFEST-000002
# -> LOG Recovering log #3
# -> LOG D2-r1/p3-1/000003.log: dropping 437 bytes; Corruption: checksum mismatch
# -> open: Corruption: checksum mismatch
# -> =================== D3 reuse_logs=1 ===================
# -> --- session 1 (zero)
# -> LOG Creating DB D3-r1/db since it was missing.
# -> LOG Delete type=3 #1
# -> open: OK
# -> put a (100 B): OK
# -> put b (100 B): OK
# -> put c (100 B): OK
# -> extended 000003.log with zero bytes to 4096 bytes
# ->   D3-r1/db/000003.log 4096
# ->   D3-r1/db/CURRENT 16
# ->   D3-r1/db/LOCK 0
# ->   D3-r1/db/MANIFEST-000002 50
# -> dump 000003.log: 4096 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# ->      369 junk 3727 bytes, all zero (first: zero header (type 0, length 0))
# -> dump MANIFEST-000002: 50 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len     8 VersionEdit { LogNumber: 3 PrevLogNumber: 0 NextFile: 4 LastSeq: 0 }
# -> --- session 2 (reuse_logs=1, paranoid_checks=0)
# -> LOG Reusing MANIFEST D3-r1/db/MANIFEST-000002
# -> LOG Recovering log #3
# -> LOG Reusing old log D3-r1/db/000003.log 
# -> open: OK
# -> put n1 (100 B): OK
# -> put n2 (100 B): OK
# -> put n3 (100 B): OK
# ->   D3-r1/db/000003.log 4468
# ->   D3-r1/db/CURRENT 16
# ->   D3-r1/db/LOCK 0
# ->   D3-r1/db/MANIFEST-000002 50
# -> dump 000003.log: 4468 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# ->      369 junk 3727 bytes, all zero (first: zero header (type 0, length 0))
# ->     4096 FULL   len   117 seq 4 put n1(100)
# ->     4220 FULL   len   117 seq 5 put n2(100)
# ->     4344 FULL   len   117 seq 6 put n3(100)
# -> dump MANIFEST-000002: 50 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len     8 VersionEdit { LogNumber: 3 PrevLogNumber: 0 NextFile: 4 LastSeq: 0 }
# -> hex around the junction at 4096 in 000003.log:
# -> 00000fe0: 0000 0000 0000 0000 0000 0000 0000 0000  ................
# -> 00000ff0: 0000 0000 0000 0000 0000 0000 0000 0000  ................
# -> 00001000: c59b 59d8 7500 0104 0000 0000 0000 0001  ..Y.u...........
# -> 00001010: 0000 0001 026e 3164 3131 3131 3131 3131  .....n1d11111111
# -> same session 2 with paranoid_checks=1 on a copy:
# -> open: OK
# -> files identical to the paranoid_checks=0 run
# -> --- session 3 (reuse_logs=1, paranoid_checks=0, copy of session 2 state)
# -> LOG Reusing MANIFEST D3-r1/p3-0/MANIFEST-000002
# -> LOG Recovering log #3
# -> LOG Reusing old log D3-r1/p3-0/000003.log 
# -> open: OK
# -> old keys: present [ a b c ] missing [ ]
# -> new keys: present [ ] missing [ n1 n2 n3 ]
# -> --- session 3 (reuse_logs=1, paranoid_checks=1, copy of session 2 state)
# -> LOG Reusing MANIFEST D3-r1/p3-1/MANIFEST-000002
# -> LOG Recovering log #3
# -> LOG Reusing old log D3-r1/p3-1/000003.log 
# -> open: OK
# -> old keys: present [ a b c ] missing [ ]
# -> new keys: present [ ] missing [ n1 n2 n3 ]
# -> =================== D4 reuse_logs=1 ===================
# -> --- session 1 (kill-manifest)
# -> LOG Creating DB D4-r1/db since it was missing.
# -> LOG Reusing MANIFEST D4-r1/db/MANIFEST-000001
# -> open: OK
# -> put a (100 B): OK
# -> put b (100 B): OK
# -> put c (100 B): OK
# -> LOG Level-0 table #5: started
# -> LOG Level-0 table #5: 438 bytes OK
# -> cut: MANIFEST-000001 payload 33 bytes, write 16, then SIGKILL
# -> run.sh: line 28: 83546 Killed                  $R kill-manifest "$dir/db"
# -> session 1 exit status 137
# ->   D4-r1/db/000003.log 369
# ->   D4-r1/db/000004.log 0
# ->   D4-r1/db/000005.ldb 438
# ->   D4-r1/db/CURRENT 16
# ->   D4-r1/db/LOCK 0
# ->   D4-r1/db/MANIFEST-000001 64
# -> dump 000003.log: 369 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# -> dump 000004.log: 0 bytes
# -> dump MANIFEST-000001: 64 bytes
# ->        0 FULL   len    34 VersionEdit { Comparator: leveldb.BytewiseComparator LogNumber: 0 NextFile: 2 LastSeq: 0 }
# ->       41 junk 23 bytes (first: length 33 past EOF)
# -> --- session 2 (reuse_logs=1, paranoid_checks=0)
# -> LOG Reusing MANIFEST D4-r1/db/MANIFEST-000001
# -> LOG Recovering log #3
# -> LOG Level-0 table #3: started
# -> LOG Level-0 table #3: 438 bytes OK
# -> LOG Recovering log #4
# -> LOG Reusing old log D4-r1/db/000004.log 
# -> LOG Delete type=2 #5
# -> LOG Delete type=0 #3
# -> open: OK
# -> put n1 (100 B): OK
# -> put n2 (100 B): OK
# -> put n3 (100 B): OK
# ->   D4-r1/db/000003.ldb 438
# ->   D4-r1/db/000004.log 372
# ->   D4-r1/db/CURRENT 16
# ->   D4-r1/db/LOCK 0
# ->   D4-r1/db/MANIFEST-000001 104
# -> dump 000004.log: 372 bytes
# ->        0 FULL   len   117 seq 4 put n1(100)
# ->      124 FULL   len   117 seq 5 put n2(100)
# ->      248 FULL   len   117 seq 6 put n3(100)
# -> dump MANIFEST-000001: 104 bytes
# ->        0 FULL   len    34 VersionEdit { Comparator: leveldb.BytewiseComparator LogNumber: 0 NextFile: 2 LastSeq: 0 }
# ->       41 junk 23 bytes (first: checksum mismatch, length 33)
# ->       64 FULL   len    33 VersionEdit { LogNumber: 4 PrevLogNumber: 0 NextFile: 5 LastSeq: 3 AddFile: 0 3 438 'a' @ 1 : 1 .. 'c' @ 3 : 1 }
# -> hex around the junction at 64 in MANIFEST-000001:
# -> 00000020: 746f 7202 0003 0204 00f7 49df 9721 0001  tor.......I..!..
# -> 00000030: 0204 0900 0306 0403 0702 05b6 0309 6101  ..............a.
# -> 00000040: 2df3 a10b 2100 0102 0409 0003 0504 0307  -...!...........
# -> 00000050: 0003 b603 0961 0101 0000 0000 0000 0963  .....a.........c
# -> same session 2 with paranoid_checks=1 on a copy:
# -> open: OK
# -> files identical to the paranoid_checks=0 run
# -> --- session 3 (reuse_logs=1, paranoid_checks=0, copy of session 2 state)
# -> LOG Error recovering version set with 1 records: Corruption: checksum mismatch
# -> open: Corruption: checksum mismatch
# -> --- session 3 (reuse_logs=1, paranoid_checks=1, copy of session 2 state)
# -> LOG Error recovering version set with 1 records: Corruption: checksum mismatch
# -> open: Corruption: checksum mismatch
# -> =================== D1 reuse_logs=0 ===================
# -> --- session 1 (kill-log)
# -> LOG Creating DB D1-r0/db since it was missing.
# -> LOG Delete type=3 #1
# -> open: OK
# -> put a (100 B): OK
# -> put b (100 B): OK
# -> put c (100 B): OK
# -> SIGKILL after Flush #4 of 000003.log
# -> run.sh: line 28: 83613 Killed                  $R kill-log "$dir/db"
# -> session 1 exit status 137
# ->   D1-r0/db/000003.log 32768
# ->   D1-r0/db/CURRENT 16
# ->   D1-r0/db/LOCK 0
# ->   D1-r0/db/MANIFEST-000002 50
# -> dump 000003.log: 32768 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# ->      369 FIRST  len 32392
# -> dump MANIFEST-000002: 50 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len     8 VersionEdit { LogNumber: 3 PrevLogNumber: 0 NextFile: 4 LastSeq: 0 }
# -> --- session 2 (reuse_logs=0, paranoid_checks=0)
# -> LOG Recovering log #3
# -> LOG Level-0 table #5: started
# -> LOG Level-0 table #5: 438 bytes OK
# -> LOG Delete type=3 #2
# -> LOG Delete type=0 #3
# -> open: OK
# -> put n1 (100 B): OK
# -> put n2 (100 B): OK
# -> put n3 (100 B): OK
# ->   D1-r0/db/000005.ldb 438
# ->   D1-r0/db/000006.log 372
# ->   D1-r0/db/CURRENT 16
# ->   D1-r0/db/LOCK 0
# ->   D1-r0/db/MANIFEST-000004 75
# -> dump 000006.log: 372 bytes
# ->        0 FULL   len   117 seq 4 put n1(100)
# ->      124 FULL   len   117 seq 5 put n2(100)
# ->      248 FULL   len   117 seq 6 put n3(100)
# -> dump MANIFEST-000004: 75 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len    33 VersionEdit { LogNumber: 6 PrevLogNumber: 0 NextFile: 7 LastSeq: 3 AddFile: 0 5 438 'a' @ 1 : 1 .. 'c' @ 3 : 1 }
# -> 000003.log no longer exists
# -> same session 2 with paranoid_checks=1 on a copy:
# -> open: OK
# -> files identical to the paranoid_checks=0 run
# -> --- session 3 (reuse_logs=0, paranoid_checks=0, copy of session 2 state)
# -> LOG Recovering log #6
# -> LOG Level-0 table #8: started
# -> LOG Level-0 table #8: 439 bytes OK
# -> LOG Delete type=3 #4
# -> LOG Delete type=0 #6
# -> open: OK
# -> old keys: present [ a b c ] missing [ big ]
# -> new keys: present [ n1 n2 n3 ] missing [ ]
# -> --- session 3 (reuse_logs=0, paranoid_checks=1, copy of session 2 state)
# -> LOG Recovering log #6
# -> LOG Level-0 table #8: started
# -> LOG Level-0 table #8: 439 bytes OK
# -> LOG Delete type=3 #4
# -> LOG Delete type=0 #6
# -> open: OK
# -> old keys: present [ a b c ] missing [ big ]
# -> new keys: present [ n1 n2 n3 ] missing [ ]
# -> =================== D1b reuse_logs=0 ===================
# -> --- session 1 (kill-log)
# -> LOG Creating DB D1b-r0/db since it was missing.
# -> LOG Delete type=3 #1
# -> open: OK
# -> put a (100 B): OK
# -> put b (100 B): OK
# -> put c (100 B): OK
# -> SIGKILL after Flush #4 of 000003.log
# -> run.sh: line 28: 83659 Killed                  $R kill-log "$dir/db"
# -> session 1 exit status 137
# ->   D1b-r0/db/000003.log 32768
# ->   D1b-r0/db/CURRENT 16
# ->   D1b-r0/db/LOCK 0
# ->   D1b-r0/db/MANIFEST-000002 50
# -> dump 000003.log: 32768 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# ->      369 FIRST  len 32392
# -> dump MANIFEST-000002: 50 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len     8 VersionEdit { LogNumber: 3 PrevLogNumber: 0 NextFile: 4 LastSeq: 0 }
# -> --- session 2 (reuse_logs=0, paranoid_checks=0)
# -> LOG Recovering log #3
# -> LOG Level-0 table #5: started
# -> LOG Level-0 table #5: 438 bytes OK
# -> LOG Delete type=3 #2
# -> LOG Delete type=0 #3
# -> open: OK
# -> put big2 (100000 B): OK
# ->   D1b-r0/db/000005.ldb 438
# ->   D1b-r0/db/000006.log 100049
# ->   D1b-r0/db/CURRENT 16
# ->   D1b-r0/db/LOCK 0
# ->   D1b-r0/db/MANIFEST-000004 75
# -> dump 000006.log: 100049 bytes
# ->        0 FIRST  len 32761
# ->    32768 MIDDLE len 32761
# ->    65536 MIDDLE len 32761
# ->    98304 LAST   len  1738
# -> dump MANIFEST-000004: 75 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len    33 VersionEdit { LogNumber: 6 PrevLogNumber: 0 NextFile: 7 LastSeq: 3 AddFile: 0 5 438 'a' @ 1 : 1 .. 'c' @ 3 : 1 }
# -> 000003.log no longer exists
# -> same session 2 with paranoid_checks=1 on a copy:
# -> open: OK
# -> files identical to the paranoid_checks=0 run
# -> --- session 3 (reuse_logs=0, paranoid_checks=0, copy of session 2 state)
# -> LOG Recovering log #6
# -> LOG Level-0 table #8: started
# -> LOG Level-0 table #8: 100120 bytes OK
# -> LOG Delete type=3 #4
# -> LOG Delete type=0 #6
# -> open: OK
# -> old keys: present [ a b c ] missing [ big ]
# -> new keys: present [ big2 ] missing [ ]
# -> --- session 3 (reuse_logs=0, paranoid_checks=1, copy of session 2 state)
# -> LOG Recovering log #6
# -> LOG Level-0 table #8: started
# -> LOG Level-0 table #8: 100120 bytes OK
# -> LOG Delete type=3 #4
# -> LOG Delete type=0 #6
# -> open: OK
# -> old keys: present [ a b c ] missing [ big ]
# -> new keys: present [ big2 ] missing [ ]
# -> =================== D2 reuse_logs=0 ===================
# -> --- session 1 (torn)
# -> LOG Creating DB D2-r0/db since it was missing.
# -> LOG Delete type=3 #1
# -> open: OK
# -> put a (100 B): OK
# -> put b (100 B): OK
# -> put c (100 B): OK
# -> truncated 000003.log to 311 bytes
# ->   D2-r0/db/000003.log 311
# ->   D2-r0/db/CURRENT 16
# ->   D2-r0/db/LOCK 0
# ->   D2-r0/db/MANIFEST-000002 50
# -> dump 000003.log: 311 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 junk 65 bytes (first: length 116 past EOF)
# -> dump MANIFEST-000002: 50 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len     8 VersionEdit { LogNumber: 3 PrevLogNumber: 0 NextFile: 4 LastSeq: 0 }
# -> --- session 2 (reuse_logs=0, paranoid_checks=0)
# -> LOG Recovering log #3
# -> LOG Level-0 table #5: started
# -> LOG Level-0 table #5: 326 bytes OK
# -> LOG Delete type=0 #3
# -> LOG Delete type=3 #2
# -> open: OK
# -> put n1 (100 B): OK
# -> put n2 (100 B): OK
# -> put n3 (100 B): OK
# ->   D2-r0/db/000005.ldb 326
# ->   D2-r0/db/000006.log 372
# ->   D2-r0/db/CURRENT 16
# ->   D2-r0/db/LOCK 0
# ->   D2-r0/db/MANIFEST-000004 75
# -> dump 000006.log: 372 bytes
# ->        0 FULL   len   117 seq 3 put n1(100)
# ->      124 FULL   len   117 seq 4 put n2(100)
# ->      248 FULL   len   117 seq 5 put n3(100)
# -> dump MANIFEST-000004: 75 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len    33 VersionEdit { LogNumber: 6 PrevLogNumber: 0 NextFile: 7 LastSeq: 2 AddFile: 0 5 326 'a' @ 1 : 1 .. 'b' @ 2 : 1 }
# -> 000003.log no longer exists
# -> same session 2 with paranoid_checks=1 on a copy:
# -> open: OK
# -> files identical to the paranoid_checks=0 run
# -> --- session 3 (reuse_logs=0, paranoid_checks=0, copy of session 2 state)
# -> LOG Recovering log #6
# -> LOG Level-0 table #8: started
# -> LOG Level-0 table #8: 439 bytes OK
# -> LOG Delete type=0 #6
# -> LOG Delete type=3 #4
# -> open: OK
# -> old keys: present [ a b ] missing [ c ]
# -> new keys: present [ n1 n2 n3 ] missing [ ]
# -> --- session 3 (reuse_logs=0, paranoid_checks=1, copy of session 2 state)
# -> LOG Recovering log #6
# -> LOG Level-0 table #8: started
# -> LOG Level-0 table #8: 439 bytes OK
# -> LOG Delete type=3 #4
# -> LOG Delete type=0 #6
# -> open: OK
# -> old keys: present [ a b ] missing [ c ]
# -> new keys: present [ n1 n2 n3 ] missing [ ]
# -> =================== D3 reuse_logs=0 ===================
# -> --- session 1 (zero)
# -> LOG Creating DB D3-r0/db since it was missing.
# -> LOG Delete type=3 #1
# -> open: OK
# -> put a (100 B): OK
# -> put b (100 B): OK
# -> put c (100 B): OK
# -> extended 000003.log with zero bytes to 4096 bytes
# ->   D3-r0/db/000003.log 4096
# ->   D3-r0/db/CURRENT 16
# ->   D3-r0/db/LOCK 0
# ->   D3-r0/db/MANIFEST-000002 50
# -> dump 000003.log: 4096 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# ->      369 junk 3727 bytes, all zero (first: zero header (type 0, length 0))
# -> dump MANIFEST-000002: 50 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len     8 VersionEdit { LogNumber: 3 PrevLogNumber: 0 NextFile: 4 LastSeq: 0 }
# -> --- session 2 (reuse_logs=0, paranoid_checks=0)
# -> LOG Recovering log #3
# -> LOG Level-0 table #5: started
# -> LOG Level-0 table #5: 438 bytes OK
# -> LOG Delete type=0 #3
# -> LOG Delete type=3 #2
# -> open: OK
# -> put n1 (100 B): OK
# -> put n2 (100 B): OK
# -> put n3 (100 B): OK
# ->   D3-r0/db/000005.ldb 438
# ->   D3-r0/db/000006.log 372
# ->   D3-r0/db/CURRENT 16
# ->   D3-r0/db/LOCK 0
# ->   D3-r0/db/MANIFEST-000004 75
# -> dump 000006.log: 372 bytes
# ->        0 FULL   len   117 seq 4 put n1(100)
# ->      124 FULL   len   117 seq 5 put n2(100)
# ->      248 FULL   len   117 seq 6 put n3(100)
# -> dump MANIFEST-000004: 75 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len    33 VersionEdit { LogNumber: 6 PrevLogNumber: 0 NextFile: 7 LastSeq: 3 AddFile: 0 5 438 'a' @ 1 : 1 .. 'c' @ 3 : 1 }
# -> 000003.log no longer exists
# -> same session 2 with paranoid_checks=1 on a copy:
# -> open: OK
# -> files identical to the paranoid_checks=0 run
# -> --- session 3 (reuse_logs=0, paranoid_checks=0, copy of session 2 state)
# -> LOG Recovering log #6
# -> LOG Level-0 table #8: started
# -> LOG Level-0 table #8: 439 bytes OK
# -> LOG Delete type=3 #4
# -> LOG Delete type=0 #6
# -> open: OK
# -> old keys: present [ a b c ] missing [ ]
# -> new keys: present [ n1 n2 n3 ] missing [ ]
# -> --- session 3 (reuse_logs=0, paranoid_checks=1, copy of session 2 state)
# -> LOG Recovering log #6
# -> LOG Level-0 table #8: started
# -> LOG Level-0 table #8: 439 bytes OK
# -> LOG Delete type=0 #6
# -> LOG Delete type=3 #4
# -> open: OK
# -> old keys: present [ a b c ] missing [ ]
# -> new keys: present [ n1 n2 n3 ] missing [ ]
# -> =================== D4 reuse_logs=0 ===================
# -> --- session 1 (kill-manifest)
# -> LOG Creating DB D4-r0/db since it was missing.
# -> LOG Reusing MANIFEST D4-r0/db/MANIFEST-000001
# -> open: OK
# -> put a (100 B): OK
# -> put b (100 B): OK
# -> put c (100 B): OK
# -> LOG Level-0 table #5: started
# -> LOG Level-0 table #5: 438 bytes OK
# -> cut: MANIFEST-000001 payload 33 bytes, write 16, then SIGKILL
# -> run.sh: line 28: 83803 Killed                  $R kill-manifest "$dir/db"
# -> session 1 exit status 137
# ->   D4-r0/db/000003.log 369
# ->   D4-r0/db/000004.log 0
# ->   D4-r0/db/000005.ldb 438
# ->   D4-r0/db/CURRENT 16
# ->   D4-r0/db/LOCK 0
# ->   D4-r0/db/MANIFEST-000001 64
# -> dump 000003.log: 369 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# -> dump 000004.log: 0 bytes
# -> dump MANIFEST-000001: 64 bytes
# ->        0 FULL   len    34 VersionEdit { Comparator: leveldb.BytewiseComparator LogNumber: 0 NextFile: 2 LastSeq: 0 }
# ->       41 junk 23 bytes (first: length 33 past EOF)
# -> --- session 2 (reuse_logs=0, paranoid_checks=0)
# -> LOG Recovering log #3
# -> LOG Level-0 table #3: started
# -> LOG Level-0 table #3: 438 bytes OK
# -> LOG Recovering log #4
# -> LOG Delete type=0 #3
# -> LOG Delete type=0 #4
# -> LOG Delete type=2 #5
# -> LOG Delete type=3 #1
# -> open: OK
# -> put n1 (100 B): OK
# -> put n2 (100 B): OK
# -> put n3 (100 B): OK
# ->   D4-r0/db/000003.ldb 438
# ->   D4-r0/db/000005.log 372
# ->   D4-r0/db/CURRENT 16
# ->   D4-r0/db/LOCK 0
# ->   D4-r0/db/MANIFEST-000002 75
# -> dump 000005.log: 372 bytes
# ->        0 FULL   len   117 seq 4 put n1(100)
# ->      124 FULL   len   117 seq 5 put n2(100)
# ->      248 FULL   len   117 seq 6 put n3(100)
# -> dump MANIFEST-000002: 75 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len    33 VersionEdit { LogNumber: 5 PrevLogNumber: 0 NextFile: 6 LastSeq: 3 AddFile: 0 3 438 'a' @ 1 : 1 .. 'c' @ 3 : 1 }
# -> MANIFEST-000001 no longer exists
# -> same session 2 with paranoid_checks=1 on a copy:
# -> open: OK
# -> files identical to the paranoid_checks=0 run
# -> --- session 3 (reuse_logs=0, paranoid_checks=0, copy of session 2 state)
# -> LOG Recovering log #5
# -> LOG Level-0 table #7: started
# -> LOG Level-0 table #7: 439 bytes OK
# -> LOG Delete type=3 #2
# -> LOG Delete type=0 #5
# -> open: OK
# -> old keys: present [ a b c ] missing [ ]
# -> new keys: present [ n1 n2 n3 ] missing [ ]
# -> --- session 3 (reuse_logs=0, paranoid_checks=1, copy of session 2 state)
# -> LOG Recovering log #5
# -> LOG Level-0 table #7: started
# -> LOG Level-0 table #7: 439 bytes OK
# -> LOG Delete type=3 #2
# -> LOG Delete type=0 #5
# -> open: OK
# -> old keys: present [ a b c ] missing [ ]
# -> new keys: present [ n1 n2 n3 ] missing [ ]
# -> =================== summary ===================
# -> case | reuse | session 3 paranoid=0 (status, new keys) | session 3 paranoid=1
# -> D1 | 1 | OK, new: n1 n2 n3 | Corruption: partial record without end(1), new: -
# -> D1 | 0 | OK, new: n1 n2 n3 | OK, new: n1 n2 n3
# -> D1b | 1 | OK, new: big2 | Corruption: partial record without end(2), new: -
# -> D1b | 0 | OK, new: big2 | OK, new: big2
# -> D2 | 1 | OK, new: none | Corruption: checksum mismatch, new: -
# -> D2 | 0 | OK, new: n1 n2 n3 | OK, new: n1 n2 n3
# -> D3 | 1 | OK, new: none | OK, new: none
# -> D3 | 0 | OK, new: n1 n2 n3 | OK, new: n1 n2 n3
# -> D4 | 1 | Corruption: checksum mismatch, new: - | Corruption: checksum mismatch, new: -
# -> D4 | 0 | OK, new: n1 n2 n3 | OK, new: n1 n2 n3
# -> =================== arithmetic ===================
# -> batch payload of a 100 B value, key length 1 and 2: 116 117
# -> big: logical record size, FIRST payload after a,b,c: 100020 32392
# -> big2: logical record size, LAST payload after FIRST+2 MIDDLE: 100021 1738
# -> D2: cut offset (half of c's payload), bytes from c's header to EOF: 311 437
# -> D3: zero bytes after c, offset of n1: 3727 4096
# -> D4: MANIFEST after session 1, after session 2, bytes left after record 1: 64 104 63
```

</details>

Bảng tổng kết cuối Output, gom theo ca:

<div align="center">

| Ca | Phiên 3, `reuse_logs` bật, `paranoid_checks` tắt | Phiên 3, `reuse_logs` bật, `paranoid_checks` bật | Phiên 3, `reuse_logs` tắt |
|:---|:---|:---|:---|
| D1 | OK, `n1`-`n3` còn | `Corruption: partial record without end(1)` | OK, `n1`-`n3` còn |
| D1b | OK, `big2` còn | `Corruption: partial record without end(2)` | OK, `big2` còn |
| D2 | OK, `n1`-`n3` mất | `Corruption: checksum mismatch` | OK, `n1`-`n3` còn |
| D3 | OK, `n1`-`n3` mất, không dòng `LOG` nào | OK, `n1`-`n3` mất, không dòng `LOG` nào | OK, `n1`-`n3` còn |
| D4 | `Corruption: checksum mismatch` | `Corruption: checksum mismatch` | OK, `n1`-`n3` còn |

</div>

Ở phiên 2 của mọi ca, đuôi hỏng nằm ở cuối file và rơi vào một nhánh im lặng của bên đọc. Phiên 2 vì vậy mở OK, kể cả khi bật `paranoid_checks`, và trên bản chép bật `paranoid_checks` nó để lại đúng các file như bản tắt. Từng ca:

- **D1.** Mảnh FIRST của `big` lấp tới hết block 0, nên log dài đúng 32768 byte. Phiên 2 gặp hết file khi đang gom `big` và bỏ nó mà không báo. Writer được tạo với `block_offset_ = 32768 % 32768 = 0`, nên `n1` bắt đầu ngay ở đầu block 1. Phiên 3 gom lại FIRST của `big` rồi gặp FULL `n1`, nên báo `partial record without end(1)` với 32392 byte, đúng payload của FIRST. Khi tắt `paranoid_checks`, bên đọc vẫn trả `n1` như batch bình thường, nên chỉ mất `big`, vốn chưa từng được xác nhận. Ở D1b, phiên 2 ghi batch `big2` bắt đầu bằng FIRST, nên phiên 3 báo `partial record without end(2)`.
- **D2.** Phiên 1 cắt log ở `246 + 7 + 58 = 311`, giữa payload 116 byte của `c`. Phiên 2 thấy `7 + 116` vượt phần còn lại của file nên trả `kEof`, không báo. `n1` nối ngay ở 311. Ở phiên 3, file dài 683 byte, nên từ header của `c` còn 437 byte, đủ cho 123 byte. Bên đọc tính CRC trên 58 byte cũ của `c` nối 58 byte đầu của `n1`, CRC sai, và bỏ cả 437 byte còn lại của block: 65 byte của `c` cụt và 3 × 124 byte của `n1`-`n3`.
- **D3.** Header toàn 0 ở offset 369 rơi vào nhánh type 0 độ dài 0. Bên đọc bỏ phần còn lại của block 0 mà không báo, và `n1`-`n3` ở offset 4096-4467 nằm trong phần đó. Không có dòng `LOG` nào, nên `paranoid_checks` không có gì để chặn.
- **D4.** Phiên 1 tạo database với `reuse_logs` bật, nên MANIFEST của `NewDB` (một record 41 byte) được giữ ngay từ đầu. Phiên 1 ép flush, và edit 33 byte của lần flush chỉ được ghi header cùng 16 byte, nên MANIFEST dài 64 byte. Phiên 2 đọc MANIFEST, bỏ lặng lẽ record cụt ở cuối, và giữ lại MANIFEST đó. Log 3 không phải log cuối nên phải flush, `DB::Open` gọi `LogAndApply`, và record mới 33 byte được nối ngay sau 16 byte cụt. Ở phiên 3, header cụt khai độ dài 33, file còn 63 byte từ chỗ đó, nên CRC được tính và sai. Reporter của MANIFEST luôn ghi lỗi vào status, nên `Open` lỗi với cả hai giá trị `paranoid_checks`. Table chứa `a`, `b`, `c` chỉ được record không đọc được đó tham chiếu, còn log 3 đã bị xoá ở phiên 2.

```bash
python3 -c 'print(32768 - 369 - 7, 246 + 7 + 58, 683 - 246, 683 - 246 - 3 * 124, 4096 - 369, 41 + 7 + 16, 104 - 41)'
# -> 32392 311 437 65 3727 64 63
```

Ở D2 và D3, phiên 2 nhận OK cho mọi `Put` và đóng sạch, nhưng dữ liệu của nó mất ở phiên 3. Mất mát rơi vào một phiên không hề crash. Với `reuse_logs` tắt, phiên 2 replay log cũ, bỏ đuôi hỏng bằng đúng các nhánh im lặng trên, ghi memtable thành table, tạo log và MANIFEST mới, rồi xoá log cũ. Đuôi hỏng biến mất cùng file chứa nó, nên phiên 3 mở OK ở mọi ca.

Ở D4, MANIFEST sau phiên 1 không có số của log 3, và `NextFile` vẫn là 2. Đó là vì database mới tạo với `reuse_logs` bật giữ ngay MANIFEST của `NewDB`, nên lần mở đầu không ghi edit nào. Phiên 2 vì vậy cấp số 3 cho table mới trong lúc đang đọc `000003.log` (`Level-0 table #3`). Hai file khác đuôi nên không đè nhau.

Các đuôi ở D2 và D3 dựng bằng tay, còn record MANIFEST cụt ở D4 do wrapper tạo ra. Mục 5.3 và 5.4 cho thấy OS crash thật tạo ra đuôi log nào, và record MANIFEST cụt xuất hiện trong điều kiện nào.

## 5. Crash thật trong VM

Các lab ở mục 2 tới 4 tạo chỗ hỏng bằng cách sửa byte hay kill process. Kill process không đụng tới page cache: mọi byte đã qua `write()` vẫn còn, và lần mở sau đọc thấy chúng. Muốn biết OS crash để lại gì trên đĩa, các lab ở mục này chạy trong một VM QEMU và làm sập cả kernel của guest bằng `sysrq b` ([tài liệu sysrq của kernel v6.8](https://www.kernel.org/doc/html/v6.8/admin-guide/sysrq.html)). Mỗi điểm crash chạy hai lần: kill (SIGKILL, chỉ process chết) và sysrq (guest khởi động lại ngay, không sync, không unmount). Tên lab như E1, E3, E3b hay E6 là nhãn mà chương trình in ở đầu mỗi khối trong Output.

> **Phạm vi.** Guest là ảnh cloud Ubuntu 24.04.5 (`ubuntu-24.04-server-cloudimg-amd64.img`, bản phát hành `release-20261017`), kernel 6.8.0-147-generic, 2 vCPU, 2048 MiB, chạy trên QEMU 6.2 với KVM. Database nằm trên root ext4 của guest, đĩa virtio-blk với ảnh qcow2 và cache mặc định của QEMU (writeback). ext4 mount với `data=ordered`, `delalloc`, `auto_da_alloc`, `barrier` và `commit=30`. `commit=30` nằm ở dòng `/` của `/etc/fstab` trong ảnh cloud, không nằm trên dòng lệnh kernel (Output thứ hai của mục 5.1). Mặc định của ext4 là 5 s ([tài liệu ext4 của kernel v6.8](https://www.kernel.org/doc/html/v6.8/admin-guide/ext4.html)). Chương trình build trên host, link tĩnh `libleveldb.a`, rồi chép vào guest. QEMU ghi đĩa ảo qua page cache của host, nên guest reset chỉ mất dữ liệu còn trong page cache của guest và metadata ext4 chưa commit. Vì vậy lab tương đương OS crash, hay mất điện trên một đĩa tôn trọng lệnh flush. Lab không mô phỏng sector ghi dở, cũng không mô phỏng đĩa mất cache ghi của chính nó. Kết quả về thứ tự rename và unlink chỉ đúng cho ext4 với các tuỳ chọn trên. Mốc writeback và mốc commit ở mục 5.1 ghi kèm số lần chạy. Link source kernel trỏ tới tag `v6.8`, và các đoạn được dẫn có nguyên văn trong kernel Ubuntu 6.8.0-147 của guest, chỉ lệch số dòng.

Guest được dựng bằng lệnh QEMU tối thiểu dưới đây. `noble-lab-prepared.qcow2` là ảnh cloud trên, chỉ cài thêm gói build và gỡ lỗi, và tắt các timer của apt cùng snapd. `seed.iso` là seed cloud-init tạo user đăng nhập bằng khoá ssh, có `sudo` không cần mật khẩu. Lệnh không có `cache=`, nên đĩa dùng cache mặc định writeback. Lệnh cũng không có `-no-reboot`, nên `sysrq b` khởi động lại guest trong cùng process QEMU.

```bash
qemu-img create -f qcow2 -b noble-lab-prepared.qcow2 -F qcow2 guest.qcow2
qemu-system-x86_64 -machine q35 -enable-kvm -cpu host -smp 2 -m 2048 \
  -drive file=guest.qcow2,if=virtio,format=qcow2 \
  -drive file=seed.iso,if=virtio,format=raw,readonly=on \
  -netdev user,id=n0,hostfwd=tcp:127.0.0.1:<port>-:22 -device virtio-net-pci,netdev=n0 \
  -display none -serial file:serial.log -daemonize
```

Script trong guest cần `sudo` không mật khẩu để ghi `/proc/sysrq-trigger` và tracefs ở `/sys/kernel/tracing`. Syscall `cachestat` cần kernel từ 6.5 trở lên.

Output dùng hai ký hiệu. jbd2 là tầng journal của ext4: block mới cấp và cỡ file mới chỉ bền khi transaction chứa chúng đã commit. `jbd2 +a/+b` nghĩa là từ lúc chương trình bắt đầu, jbd2 đã commit a transaction, và b trong số đó là commit được yêu cầu. Hai số lấy từ dòng đầu của `/proc/fs/jbd2/<dev>/info`, dạng `N transactions (M requested)` ([`fs/jbd2/journal.c` dòng 1164-1167](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L1164-L1167)). Một transaction được tính là yêu cầu khi có lời gọi `__jbd2_log_start_commit` cho nó ([dòng 469-493](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L469-L493)). `fsync` và `fdatasync` đi qua đường này ([dòng 813-834](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L813-L834)). Một thao tác ext4 kết thúc khi transaction đã sống quá `commit=` giây cũng vậy ([`fs/jbd2/transaction.c` dòng 109, 1940-1949](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/transaction.c#L1940-L1949)). Commit do bộ hẹn giờ khi không có thao tác nào thì không được tính ([`fs/jbd2/journal.c` dòng 248-252](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L248-L252)). `pages=d/w/c` là số page bẩn, đang writeback và có trong page cache của một file, đọc bằng syscall `cachestat`. Cả hai cách đọc đều không ghi gì xuống đĩa.

### 5.1. Độ bền của log

Một `Put` với `sync=false` chỉ đưa byte vào page cache. Byte đó sống qua OS crash khi hai điều xảy ra theo thứ tự:

1. Writeback ghi page xuống. Với `delalloc`, ext4 chỉ cấp block lúc này ([tài liệu ext4 của kernel v6.8](https://www.kernel.org/doc/html/v6.8/admin-guide/ext4.html), [filesystem.md mục 6.2](../../../filesystem/filesystem.md#62-cấp-phát-trễ)). Sau khi gửi IO, nó nâng `i_disksize`, cỡ file trên đĩa ([`fs/ext4/inode.c` dòng 2259-2276](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L2259-L2276)).
2. jbd2 commit transaction chứa block và `i_disksize` mới. Transaction commit khi quá `commit=30` giây, hoặc sớm hơn khi có yêu cầu commit, như `fsync` hay `fdatasync`.

Với `sync=true`, LevelDB gọi `fdatasync` trên log sau mỗi lần ghi, và lời gọi đó làm cả hai bước xảy ra ngay ([`util/env_posix.cc` dòng 306-323, 381](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L306-L323)). Comment của option `sync` nói đúng điều này: process crash không mất gì kể cả với `sync=false`, còn máy crash có thể mất các lần ghi gần nhất ([`include/leveldb/options.h` dòng 168-182](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L168-L182)). Lab dưới đây đo "gần nhất" là bao nhiêu trên guest này.

Lab E1 mở database mới, ghi 200 `Put` (key 6 byte, value 100 byte) rồi crash. Ba cấu hình là `nosync` (mọi `Put` với `sync=false`), `sync` (mọi `Put` với `sync=true`) và `mixed` (100 `Put` đầu `sync=true`, 100 sau `sync=false`). Sau khi guest khởi động lại, chương trình kiểm in danh sách file, phân tích đuôi log bằng một parser độc lập, rồi mở database với `paranoid_checks` tắt và bật. Lab E6 ở mục 5.4 dùng cùng chương trình. Phía host chạy script điều khiển: nó gọi chương trình trong guest qua ssh và nhận ra guest đã khởi động lại khi `boot_id` đổi. Script trace chạy sau cùng, không crash. Nó bật tracepoint writeback và jbd2 để xem ai ghi các page của log xuống và khi nào jbd2 commit.

<details>
<summary>Code (crash.sh)</summary>

```bash
#!/usr/bin/env bash
# What a LevelDB 1.23 log keeps after an application crash (SIGKILL) and after
# an OS crash: the guest kernel reboots through sysrq b, without sync or
# unmount. E1: 200 small Puts with sync=false / sync=true / mixed. E6: large
# batches with sync=false until the OS crash, then the reuse_logs session chain
# (open, write, clean close, open again) on four copies of the database.
# Runs on the host side because the guest reboots during the lab. Needs a
# disposable Linux VM with an ext4 root and sudo, and the rec binary (rec.cpp)
# already copied to ~/rec/rec in the guest. SSH is a command prefix that runs
# one shell command in the guest:
#   SSH='ssh -p <port> lab@<vm>' bash crash.sh
set -u
: "${SSH:?set SSH to a command prefix that runs a shell command in the guest}"
g() { $SSH "$@"; }

boot_id() { timeout 10 $SSH "cat /proc/sys/kernel/random/boot_id" 2>/dev/null; }

# Wait until the guest answers with a boot_id different from $1.
wait_reboot() {
  local t0=$SECONDS id
  while ((SECONDS - t0 < 300)); do
    id=$(boot_id) && [[ -n $id && $id != "$1" ]] && {
      timeout 90 $SSH "systemctl is-system-running --wait >/dev/null 2>&1"
      return 0
    }
    sleep 2
  done
  return 1
}

# crash_run <rec arguments>: start a sysrq writer as root, answer its "ready"
# with "go", print its lines, then wait for the guest to come back.
crash_run() {
  local old line tmo pid
  old=$(boot_id)
  coproc W { exec $SSH "cd rec && sudo ./rec $*" 2>&1; }
  pid=$W_PID
  exec {rfd}<&"${W[0]}" {wfd}>&"${W[1]}"
  tmo=120
  while IFS= read -r -t $tmo line <&$rfd; do
    echo "  $line"
    if [[ $line == ready ]]; then
      echo go >&$wfd
      tmo=60
    fi
    [[ $line == crash* ]] && break
  done
  kill $pid 2>/dev/null
  wait $pid 2>/dev/null
  exec {rfd}<&- {wfd}>&-
  if wait_reboot "$old"; then
    echo "  guest rebooted (boot_id changed)"
  else
    echo "  guest did not come back within 300 s"
  fi
}

echo "== guest settings"
g "uname -r"
g "findmnt -no SOURCE,FSTYPE,OPTIONS /"
g "tr '\n' ' ' < /proc/fs/ext4/vda1/options; echo"
g "sysctl vm.dirty_expire_centisecs vm.dirty_writeback_centisecs vm.dirty_background_ratio vm.dirty_ratio"
g "echo vda write_cache: \$(cat /sys/block/vda/queue/write_cache)"
g "echo nproc \$(nproc); free -m | grep Mem"
g "sync"  # the rec binary itself must survive the first crash

declare -A KEYS
# e1_run <mode> <label>: label kill, os1..os3 (crash right away), os+15s, os+40s.
e1_run() {
  local mode=$1 label=$2 dir=e1-$1-$2 res w=0
  echo "-- E1 $mode $label"
  if [[ $label == kill ]]; then
    g "cd rec && sudo ./rec e1 $dir $mode kill 0" 2>&1 | sed 's/^/  /'
  else
    [[ $label == os+* ]] && w=${label#os+} && w=${w%s}
    crash_run e1 $dir $mode sysrq $w
  fi
  res=$(g "cd rec && sudo ./rec check $dir")
  echo "$res" | sed 's/^/  /'
  KEYS[$mode:$label]=$(echo "$res" | sed -n 's/^KEYS //p')
}

echo "== E1 (pages = dirty/writeback/cached pages of the log; jbd2 = transactions/requested)"
for l in kill os1 os2 os3 os+15s os+40s; do e1_run nosync $l; done
for l in kill os1 os2 os3; do e1_run sync $l; done
for l in os1 os2; do e1_run mixed $l; done

echo "== E1 keys left / 200 (open with paranoid_checks=0, =1)"
for m in nosync sync mixed; do
  for l in kill os1 os2 os3 os+15s os+40s; do
    [[ -n ${KEYS[$m:$l]:-} ]] || continue
    set -- ${KEYS[$m:$l]}
    printf '%-7s %-7s %s/200 %s/200\n' $m $l $1 $2
  done
done

declare -A TAIL RES
VARIANTS="v1:1:1 v2:1:0 v3:0:1 v4:0:0"  # name:reuse_logs:paranoid_checks
echo "== E6 (one Put of 100000 B every 50 ms, sync=false, OS crash after T s)"
for t in 45 60 75; do
  dir=e6-$t
  echo "-- E6 T=$t"
  crash_run e6 $dir $t
  res=$(g "cd rec && sudo ./rec parse $dir")
  echo "$res" | sed 's/^/  /'
  TAIL[$t]=$(echo "$res" | sed -n 's/^TAIL //p')
  for v in $VARIANTS; do
    IFS=: read -r name reuse para <<< "$v"
    c=$dir.$name
    g "cd rec && sudo cp -a $dir $c"
    echo "  -- $name reuse_logs=$reuse paranoid_checks=$para, session 2"
    g "cd rec && sudo ./rec session $c $reuse $para 2" | sed 's/^/    /'
    echo "  -- $name session 3"
    res=$(g "cd rec && sudo ./rec session $c $reuse $para 3")
    echo "$res" | grep -v '^RESULT' | sed 's/^/    /'
    RES[$t:$name]=$(echo "$res" | sed -n 's/^RESULT //p')
  done
  g "cd rec && sudo rm -rf $dir.v1 $dir.v2 $dir.v3 $dir.v4"
done

echo "== E6 summary: T | tail after reboot | variant: session 3 status, n1-n3 present"
for t in 45 60 75; do
  echo "T=$t tail: ${TAIL[$t]}"
  for v in $VARIANTS; do
    name=${v%%:*}
    IFS='|' read -r st present <<< "${RES[$t:$name]}"
    printf '  %s %s, n1-n3: %s\n' $name "$st" "$present"
  done
done
```

</details>

<details>
<summary>Code (rec.cpp)</summary>

```cpp
// Lab: what a LevelDB 1.23 log keeps after an application crash (SIGKILL) and
// after an OS crash (guest kernel reboot through sysrq b, no sync, no unmount).
// One binary, run inside the guest, one process per run:
//   rec e1 DIR MODE HOW WAIT  new DB, 200 Puts k00001..k00200 (value 100 B);
//                             MODE nosync | sync | mixed (first 100 sync=true);
//                             HOW kill: SIGKILL right after the last Put;
//                             HOW sysrq: print "ready", wait for a line on
//                             stdin, wait WAIT s (a line every 5 s), then
//                             write 'b' to /proc/sysrq-trigger (needs root)
//   rec e6 DIR T              new DB, write_buffer_size 1 GiB, reuse_logs,
//                             paranoid_checks, sync=false; one Put b000001..
//                             (value 100000 B) every 50 ms, a timeline line
//                             every 5 s; after T s "ready", stdin, sysrq b
//   rec check DIR             files, log parse, then open copies DIR.p0 and
//                             DIR.p1 (paranoid_checks false / true): status,
//                             LOG lines, keys k* left and the largest index
//   rec parse DIR             files, log parse, hex dump of the last 48 bytes
//   rec session DIR REUSE PARANOID 2|3
//                             2: open, count b*, Put n1 n2 n3, close
//                             3: open, count b*, look up n1 n2 n3
//                             (write_buffer_size 1 GiB, so the reuse branch
//                             is not blocked by a flush during recovery)
// The DB info log goes to stdout as "LOG ..." in check and session; the
// writers keep the default LOG file. Run from the directory holding DIR.
// Build (on the host; static libleveldb.a, dynamic glibc):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     rec.cpp leveldb-1.23/build/libleveldb.a -o rec
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "db/log_format.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "util/coding.h"
#include "util/crc32c.h"

namespace fs = std::filesystem;
using leveldb::Slice;
using leveldb::Status;

static const size_t BLOCK = leveldb::log::kBlockSize;
static const size_t HEADER = leveldb::log::kHeaderSize;

class stdout_logger : public leveldb::Logger {
 public:
  void Logv(const char* format, std::va_list ap) override {
    char buf[1024];
    std::vsnprintf(buf, sizeof(buf), format, ap);
    size_t n = std::strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == ' ')) buf[--n] = '\0';
    std::printf("  LOG %s\n", buf);
  }
};

static stdout_logger logger;

static double now_s() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

// cachestat(2), Linux 6.5+: page-cache pages of the whole file.
struct cs_range {
  unsigned long long off, len;
};
struct cs_stat {
  unsigned long long cache, dirty, writeback, evicted, recently_evicted;
};

static std::string pages(int fd) {
  cs_range r = {0, 0};
  cs_stat c;
  if (fd < 0 || syscall(451, fd, &r, &c, 0) != 0) return "n/a";
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%llu/%llu/%llu", c.dirty, c.writeback,
                c.cache);
  return buf;
}

static long long fd_size(int fd) {
  struct stat st;
  if (fstat(fd, &st) != 0) return -1;
  return st.st_size;
}

// jbd2 counters of the file system holding dir: first line of
// /proc/fs/jbd2/<dev>-8/info, "N transactions (M requested), ...".
static bool jbd2(const std::string& dir, unsigned long* tx,
                 unsigned long* req) {
  struct stat st;
  char path[128], line[128], dev[64] = "";
  if (stat(dir.c_str(), &st) != 0) return false;
  std::snprintf(path, sizeof(path), "/sys/dev/block/%u:%u/uevent",
                major(st.st_dev), minor(st.st_dev));
  FILE* f = std::fopen(path, "r");
  while (f && std::fgets(line, sizeof(line), f)) {
    if (std::sscanf(line, "DEVNAME=%63s", dev) == 1) break;
  }
  if (f) std::fclose(f);
  std::snprintf(path, sizeof(path), "/proc/fs/jbd2/%s-8/info", dev);
  f = std::fopen(path, "r");
  if (!f) return false;
  int n = std::fscanf(f, "%lu transactions (%lu requested)", tx, req);
  std::fclose(f);
  return n == 2;
}

static std::vector<std::string> list_files(const std::string& dir) {
  std::vector<std::string> names;
  for (const auto& e : fs::directory_iterator(dir)) {
    names.push_back(e.path().filename().string());
  }
  std::sort(names.begin(), names.end());
  return names;
}

static std::string find_log(const std::string& dir) {
  std::string found;
  for (const std::string& n : list_files(dir)) {
    if (n.size() > 4 && n.compare(n.size() - 4, 4, ".log") == 0) found = n;
  }
  return found;
}

static void print_files(const std::string& dir) {
  std::printf("files");
  for (const std::string& n : list_files(dir)) {
    std::printf(" %s=%llu", n.c_str(),
                (unsigned long long)fs::file_size(dir + "/" + n));
  }
  std::printf("\n");
}

static void crash_now(double t_last) {
  int fd = open("/proc/sysrq-trigger", O_WRONLY);
  std::printf("crash +%.1f ms after the last Put\n", (now_s() - t_last) * 1e3);
  std::fflush(stdout);
  if (fd < 0 || write(fd, "b", 1) != 1) std::printf("error: sysrq-trigger\n");
  std::exit(1);
}

static void wait_go() {
  char line[16];
  std::printf("ready\n");
  std::fflush(stdout);
  if (!std::fgets(line, sizeof(line), stdin)) std::exit(1);
}

static leveldb::DB* open_or_die(const leveldb::Options& o,
                                const std::string& dir) {
  leveldb::DB* db = nullptr;
  Status s = leveldb::DB::Open(o, dir, &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    std::exit(1);
  }
  return db;
}

static int mode_e1(const std::string& dir, const std::string& mode,
                   const std::string& how, double wait_s) {
  leveldb::Options o;
  o.create_if_missing = true;
  o.compression = leveldb::kNoCompression;
  leveldb::DB* db = open_or_die(o, dir);
  std::string log = find_log(dir);
  int fd = open((dir + "/" + log).c_str(), O_RDONLY);
  unsigned long tx0 = 0, rq0 = 0, tx1 = 0, rq1 = 0, tx = 0, rq = 0;
  jbd2(dir, &tx0, &rq0);
  int last = 0;
  for (int i = 1; i <= 200; i++) {
    leveldb::WriteOptions w;
    w.sync = mode == "sync" || (mode == "mixed" && i <= 100);
    char key[16];
    std::snprintf(key, sizeof(key), "k%05d", i);
    if (!db->Put(w, key, std::string(100, 'v')).ok()) break;
    last = i;
  }
  double t_last = now_s();
  jbd2(dir, &tx1, &rq1);
  std::printf("app_last=%d %s size=%lld pages=%s jbd2 +%lu/+%lu during Puts\n",
              last, log.c_str(), fd_size(fd), pages(fd).c_str(), tx1 - tx0,
              rq1 - rq0);
  if (how == "kill") {
    std::printf("crash +%.1f ms after the last Put\n", (now_s() - t_last) * 1e3);
    std::fflush(stdout);
    kill(getpid(), SIGKILL);
  }
  wait_go();
  for (int step = 1; step * 5.0 <= wait_s; step++) {
    while (now_s() - t_last < step * 5.0) usleep(10000);
    jbd2(dir, &tx, &rq);
    std::printf("t+%.1fs size=%lld pages=%s jbd2 +%lu/+%lu since the last Put\n",
                now_s() - t_last, fd_size(fd), pages(fd).c_str(), tx - tx1,
                rq - rq1);
  }
  crash_now(t_last);
  return 1;
}

static int mode_e6(const std::string& dir, double t_end) {
  leveldb::Options o;
  o.create_if_missing = true;
  o.compression = leveldb::kNoCompression;
  o.write_buffer_size = 1 << 30;
  o.reuse_logs = true;
  o.paranoid_checks = true;
  leveldb::DB* db = open_or_die(o, dir);
  std::string log = find_log(dir);
  int fd = open((dir + "/" + log).c_str(), O_RDONLY);
  unsigned long tx0 = 0, rq0 = 0, tx = 0, rq = 0;
  jbd2(dir, &tx0, &rq0);
  double t0 = now_s();
  double t_last = t0;
  int batches = 0;
  int line = 1;
  while (now_s() - t0 < t_end) {
    double next = t0 + batches * 0.05;
    while (now_s() < next) usleep(1000);
    char key[16];
    std::snprintf(key, sizeof(key), "b%06d", batches + 1);
    std::string v(100000, static_cast<char>('a' + (batches + 1) % 26));
    if (!db->Put(leveldb::WriteOptions(), key, v).ok()) break;
    batches++;
    t_last = now_s();
    if (t_last - t0 >= line * 5.0) {
      jbd2(dir, &tx, &rq);
      std::printf("t=%.1fs batches=%d %s size=%lld pages=%s jbd2 +%lu/+%lu\n",
                  t_last - t0, batches, log.c_str(), fd_size(fd),
                  pages(fd).c_str(), tx - tx0, rq - rq0);
      line++;
    }
  }
  jbd2(dir, &tx, &rq);
  std::printf("end t=%.1fs batches=%d last=b%06d %s size=%lld pages=%s jbd2 +%lu/+%lu\n",
              t_last - t0, batches, batches, log.c_str(), fd_size(fd),
              pages(fd).c_str(), tx - tx0, rq - rq0);
  wait_go();
  crash_now(t_last);
  return 1;
}

static const char* type_name(unsigned t) {
  switch (t) {
    case leveldb::log::kFullType:
      return "FULL";
    case leveldb::log::kFirstType:
      return "FIRST";
    case leveldb::log::kMiddleType:
      return "MIDDLE";
    case leveldb::log::kLastType:
      return "LAST";
    default:
      return "?";
  }
}

// Why the bytes at pos are not a valid physical record ("" if valid).
static std::string invalid_reason(const std::string& d, size_t pos,
                                  size_t block_end) {
  if (pos + HEADER > d.size()) {
    return "header cut by EOF (" + std::to_string(d.size() - pos) + " of 7)";
  }
  const unsigned char* h = reinterpret_cast<const unsigned char*>(&d[pos]);
  unsigned len = h[4] | (h[5] << 8);
  unsigned type = h[6];
  if (type == 0 && len == 0) return "zero header (type 0, length 0)";
  if (type < 1 || type > 4) return "bad type " + std::to_string(type);
  if (pos + HEADER + len > block_end) {
    return "length " + std::to_string(len) + " past block end";
  }
  if (pos + HEADER + len > d.size()) {
    return std::string(type_name(type)) + " payload cut by EOF (" +
           std::to_string(d.size() - pos - HEADER) + " of " +
           std::to_string(len) + ")";
  }
  uint32_t want = leveldb::crc32c::Unmask(leveldb::DecodeFixed32(&d[pos]));
  uint32_t got = leveldb::crc32c::Value(&d[pos + 6], 1 + len);
  if (want != got) return "checksum mismatch, length " + std::to_string(len);
  return "";
}

struct parse_result {
  std::string tail;  // short tail state for the summary table
};

// Independent parse of a log file: physical records with a good CRC,
// logical records (batches), and whatever follows the last good record.
static parse_result parse_log(const std::string& path, const std::string& name,
                              bool hex) {
  std::ifstream in(path, std::ios::binary);
  std::string d((std::istreambuf_iterator<char>(in)),
                std::istreambuf_iterator<char>());
  size_t n_type[5] = {0, 0, 0, 0, 0};
  size_t batches = 0, batch_end = 0, phys_end = 0, pos = 0;
  bool in_frag = false;
  size_t frag_start = 0;
  std::string frag;  // types of the open logical record
  std::vector<std::string> notes;
  std::string last_why;  // reason of the last junk run
  while (pos < d.size()) {
    size_t block_end = (pos / BLOCK + 1) * BLOCK;
    if (block_end - pos < HEADER) {
      size_t limit = std::min(block_end, d.size());
      bool zero = std::all_of(d.begin() + pos, d.begin() + limit,
                              [](char c) { return c == 0; });
      if (!zero) notes.push_back("non-zero trailer at " + std::to_string(pos));
      pos = limit;
      if (!in_frag) batch_end = pos;
      phys_end = pos;
      continue;
    }
    std::string why = invalid_reason(d, pos, block_end);
    if (!why.empty()) {
      size_t start = pos;
      size_t limit = std::min(block_end, d.size());
      bool zero = true;
      while (pos < limit) {
        if (pos > start && invalid_reason(d, pos, block_end).empty()) break;
        if (d[pos] != 0) zero = false;
        pos++;
      }
      last_why = why;
      notes.push_back("junk at " + std::to_string(start) + ": " +
                      std::to_string(pos - start) + " bytes" +
                      (zero ? ", all zero" : ", not all zero") + " (" + why +
                      ")");
      continue;
    }
    const unsigned char* h = reinterpret_cast<const unsigned char*>(&d[pos]);
    unsigned len = h[4] | (h[5] << 8);
    unsigned type = h[6];
    n_type[type]++;
    if (type == leveldb::log::kFullType || type == leveldb::log::kFirstType) {
      if (in_frag) {
        notes.push_back("logical record from " + std::to_string(frag_start) +
                        " (" + frag + ") never ended");
      }
      in_frag = type == leveldb::log::kFirstType;
      frag_start = pos;
      frag = type_name(type);
    } else if (!in_frag) {
      notes.push_back(std::string(type_name(type)) + " without FIRST at " +
                      std::to_string(pos));
    } else {
      frag += std::string(" ") + type_name(type);
      if (type == leveldb::log::kLastType) in_frag = false;
    }
    pos += HEADER + len;
    phys_end = pos;
    if (!in_frag) {
      batches++;
      batch_end = pos;
    }
  }
  std::printf("log %s size=%zu mod4096=%zu mod32768=%zu\n", name.c_str(),
              d.size(), d.size() % 4096, d.size() % BLOCK);
  std::printf("  physical ok: FULL %zu FIRST %zu MIDDLE %zu LAST %zu | batches %zu end at %zu | last good record ends at %zu\n",
              n_type[1], n_type[2], n_type[3], n_type[4], batches, batch_end,
              phys_end);
  for (const std::string& s : notes) std::printf("  %s\n", s.c_str());
  parse_result r;
  if (in_frag) {
    std::printf("  open logical record at %zu: %s, %zu bytes, no LAST\n",
                frag_start, frag.c_str(), phys_end - frag_start);
    r.tail = "open " + frag;
  }
  size_t tail = d.size() - phys_end;
  bool zero = std::all_of(d.begin() + phys_end, d.end(),
                          [](char c) { return c == 0; });
  std::string zero_text;
  if (tail > 0) zero_text = zero ? ", all zero" : ", not all zero";
  std::printf("  after the last good record: %zu bytes%s\n", tail,
              zero_text.c_str());
  if (!last_why.empty()) {
    if (!r.tail.empty()) r.tail += " + ";
    r.tail += last_why;
  }
  if (r.tail.empty() && notes.empty() && tail == 0) {
    r.tail = "clean, ends after a batch";
  } else if (r.tail.empty()) {
    r.tail = "damaged";
  }
  if (hex) {
    size_t from = d.size() > 48 ? d.size() - 48 : 0;
    for (size_t row = from; row < d.size(); row += 16) {
      std::printf("  %08zx ", row);
      for (size_t i = row; i < std::min(row + 16, d.size()); i++) {
        std::printf(" %02x", static_cast<unsigned char>(d[i]));
      }
      std::printf("\n");
    }
  }
  std::printf("TAIL %s\n", r.tail.c_str());
  return r;
}

static leveldb::Options read_options(bool reuse, bool paranoid) {
  leveldb::Options o;
  o.compression = leveldb::kNoCompression;
  o.write_buffer_size = 1 << 30;
  o.reuse_logs = reuse;
  o.paranoid_checks = paranoid;
  o.info_log = &logger;
  return o;
}

// Number of keys with this prefix and the largest one ("-" if none).
static int count_keys(leveldb::DB* db, char prefix, std::string* max_key) {
  leveldb::Iterator* it = db->NewIterator(leveldb::ReadOptions());
  int n = 0;
  *max_key = "-";
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    std::string k = it->key().ToString();
    if (!k.empty() && k[0] == prefix) {
      n++;
      *max_key = k;
    }
  }
  delete it;
  return n;
}

static int mode_check(const std::string& dir) {
  print_files(dir);
  std::string log = find_log(dir);
  if (log.empty()) {
    std::printf("no log file\n");
  } else {
    parse_log(dir + "/" + log, log, false);
  }
  std::string keys[2];
  for (int p = 0; p < 2; p++) {
    std::string copy = dir + ".p" + std::to_string(p);
    fs::remove_all(copy);
    fs::copy(dir, copy);
    std::printf("open paranoid_checks=%d\n", p);
    leveldb::DB* db = nullptr;
    Status s = leveldb::DB::Open(read_options(false, p == 1), copy, &db);
    std::printf("  status: %s\n", s.ToString().c_str());
    if (!s.ok()) {
      keys[p] = "fail";
      continue;
    }
    std::string max_key;
    int n = count_keys(db, 'k', &max_key);
    std::printf("  keys k*: %d, largest %s\n", n, max_key.c_str());
    keys[p] = std::to_string(n);
    delete db;
  }
  std::printf("KEYS %s %s\n", keys[0].c_str(), keys[1].c_str());
  return 0;
}

static int mode_parse(const std::string& dir) {
  print_files(dir);
  std::string log = find_log(dir);
  if (log.empty()) {
    std::printf("no log file\nTAIL no log\n");
    return 0;
  }
  parse_log(dir + "/" + log, log, true);
  return 0;
}

static int mode_session(const std::string& dir, bool reuse, bool paranoid,
                        int phase) {
  leveldb::DB* db = nullptr;
  Status s = leveldb::DB::Open(read_options(reuse, paranoid), dir, &db);
  std::printf("  status: %s\n", s.ToString().c_str());
  if (!s.ok()) {
    std::printf("RESULT %s|-\n", s.ToString().c_str());
    return 0;
  }
  std::string max_key;
  int n = count_keys(db, 'b', &max_key);
  std::printf("  batches b*: %d, largest %s\n", n, max_key.c_str());
  const char* extra[] = {"n1", "n2", "n3"};
  if (phase == 2) {
    for (const char* k : extra) {
      Status w = db->Put(leveldb::WriteOptions(), k, std::string(100, 'n'));
      std::printf("  put %s: %s\n", k, w.ToString().c_str());
    }
    delete db;
    std::string log = find_log(dir);
    std::printf("  closed; %s size=%llu\n", log.c_str(),
                (unsigned long long)fs::file_size(dir + "/" + log));
    return 0;
  }
  std::string present;
  for (const char* k : extra) {
    std::string v;
    if (db->Get(leveldb::ReadOptions(), k, &v).ok()) present += " " + std::string(k);
  }
  if (present.empty()) present = " none";
  std::printf("  n1-n3 present:%s\n", present.c_str());
  std::printf("RESULT OK|%s\n", present.c_str() + 1);
  delete db;
  return 0;
}

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  std::string mode = argc > 1 ? argv[1] : "";
  if (mode == "e1" && argc == 6) {
    return mode_e1(argv[2], argv[3], argv[4], std::atof(argv[5]));
  }
  if (mode == "e6" && argc == 4) return mode_e6(argv[2], std::atof(argv[3]));
  if (mode == "check" && argc == 3) return mode_check(argv[2]);
  if (mode == "parse" && argc == 3) return mode_parse(argv[2]);
  if (mode == "session" && argc == 6) {
    return mode_session(argv[2], std::atoi(argv[3]) != 0,
                        std::atoi(argv[4]) != 0, std::atoi(argv[5]));
  }
  std::fprintf(stderr, "usage: see the comment at the top\n");
  return 2;
}
```

</details>

<details>
<summary>Code (trace.sh)</summary>

```bash
#!/usr/bin/env bash
# Who writes the dirty log pages back, and when jbd2 commits, in the same
# guest as crash.sh, without a crash: rec e1 nosync kill (200 Puts, SIGKILL),
# then 45 s of tracing. Times are seconds after the SIGKILL (trace_marker).
# Events: writeback:writeback_start (reason of each flusher run on vda),
# writeback:writeback_queue_io (runs that queued inodes, enqueue > 0),
# writeback:writeback_single_inode (only the log inode), jbd2:jbd2_start_commit
# (only vda1). cgroup_ino 1 is the root cgroup's writeback context.
#   SSH='ssh -p <port> lab@<vm>' bash trace.sh [db_dir]   (default tr-nosync)
set -u
: "${SSH:?set SSH to a command prefix that runs a shell command in the guest}"
$SSH "sudo bash -s ${1:-tr-nosync}" <<'EOF'
cd rec || exit 1
DB=$1
T=/sys/kernel/tracing
echo 0 > $T/tracing_on
echo > $T/trace
echo 1 > $T/events/writeback/writeback_start/enable
echo 1 > $T/events/writeback/writeback_queue_io/enable
echo 1 > $T/events/writeback/writeback_single_inode/enable
echo 1 > $T/events/jbd2/jbd2_start_commit/enable
echo 1 > $T/tracing_on
./rec e1 $DB nosync kill 0 2>/dev/null
echo sigkill > $T/trace_marker
ino=$(stat -c %i $DB/000003.log)
dev=$(stat -c '%Hd,%Ld' $DB/000003.log)
echo "log inode $ino on dev $dev"
sleep 45
echo 0 > $T/tracing_on
echo 0 > $T/events/enable
awk -v ino="ino=$ino" -v dev="dev $dev" -v bdi="bdi ${dev%,*}:0:" '
  { for (i = 1; i <= NF; i++) if ($i ~ /^[0-9]+\.[0-9]+:$/) { ts = substr($i, 1, length($i) - 1); ev = $(i + 1); f = i + 2 } }
  /tracing_mark_write: sigkill/ { t0 = ts; next }
  t0 == "" { next }
  ev == "writeback_start:" && index($0, bdi) { line = ""; for (i = f; i <= NF; i++) if ($i ~ /^(kupdate|background|reason|cgroup_ino)=/) line = line " " $i; printf "t+%6.2fs writeback_start%s\n", ts - t0, line }
  ev == "writeback_queue_io:" && index($0, bdi) && !/enqueue=0 / { line = ""; for (i = f; i <= NF; i++) if ($i ~ /^(enqueue|reason|cgroup_ino)=/) line = line " " $i; printf "t+%6.2fs writeback_queue_io%s\n", ts - t0, line }
  ev == "writeback_single_inode:" && index($0, ino " ") { line = ""; for (i = f; i <= NF; i++) if ($i ~ /^(to_write|wrote|cgroup_ino)=/) line = line " " $i; printf "t+%6.2fs writeback_single_inode log%s\n", ts - t0, line }
  ev == "jbd2_start_commit:" && index($0, dev " ") { printf "t+%6.2fs jbd2_start_commit %s %s\n", ts - t0, $(NF - 1), $NF }
' $T/trace
EOF
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include rec.cpp leveldb-1.23/build/libleveldb.a -o rec
ssh -p <port> lab@<vm> mkdir -p rec && scp -P <port> rec lab@<vm>:rec/rec
SSH='ssh -p <port> lab@<vm>' bash crash.sh
# -> == guest settings
# -> 6.8.0-147-generic
# -> /dev/vda1 ext4   rw,relatime,discard,errors=remount-ro,commit=30
# -> rw bsddf nogrpid block_validity dioread_nolock discard delalloc nowarn_on_error journal_checksum barrier auto_da_alloc user_xattr acl noquota resuid=0 resgid=0 errors=remount-ro commit=30 min_batch_time=0 max_batch_time=15000 stripe=0 data=ordered inode_readahead_blks=32 init_itable=10 max_dir_size_kb=0
# -> vm.dirty_expire_centisecs = 3000
# -> vm.dirty_writeback_centisecs = 500
# -> vm.dirty_background_ratio = 10
# -> vm.dirty_ratio = 20
# -> vda write_cache: write back
# -> nproc 2
# -> Mem:            1967         289        1353           0         472        1678
# -> == E1 (pages = dirty/writeback/cached pages of the log; jbd2 = transactions/requested)
# -> -- E1 nosync kill
# ->   app_last=200 000003.log size=25600 pages=7/0/7 jbd2 +0/+0 during Puts
# ->   crash +0.1 ms after the last Put
# ->   files 000003.log=25600 CURRENT=16 LOCK=0 LOG=152 MANIFEST-000002=50
# ->   log 000003.log size=25600 mod4096=1024 mod32768=25600
# ->     physical ok: FULL 200 FIRST 0 MIDDLE 0 LAST 0 | batches 200 end at 25600 | last good record ends at 25600
# ->     after the last good record: 0 bytes
# ->   TAIL clean, ends after a batch
# ->   open paranoid_checks=0
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 22835 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 200, largest k00200
# ->   open paranoid_checks=1
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 22835 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 200, largest k00200
# ->   KEYS 200 200
# -> -- E1 nosync os1
# ->   app_last=200 000003.log size=25600 pages=7/0/7 jbd2 +0/+0 during Puts
# ->   ready
# ->   crash +0.7 ms after the last Put
# ->   guest rebooted (boot_id changed)
# ->   files 000002.dbtmp=16 000003.log=0 CURRENT=16 LOCK=0 LOG=0 MANIFEST-000001=41 MANIFEST-000002=50
# ->   log 000003.log size=0 mod4096=0 mod32768=0
# ->     physical ok: FULL 0 FIRST 0 MIDDLE 0 LAST 0 | batches 0 end at 0 | last good record ends at 0
# ->     after the last good record: 0 bytes
# ->   TAIL clean, ends after a batch
# ->   open paranoid_checks=0
# ->     LOG Recovering log #3
# ->     LOG Delete type=3 #1
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 0, largest -
# ->   open paranoid_checks=1
# ->     LOG Recovering log #3
# ->     LOG Delete type=3 #1
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 0, largest -
# ->   KEYS 0 0
# -> -- E1 nosync os2
# ->   app_last=200 000003.log size=25600 pages=7/0/7 jbd2 +0/+0 during Puts
# ->   ready
# ->   crash +0.8 ms after the last Put
# ->   guest rebooted (boot_id changed)
# ->   files 000002.dbtmp=16 000003.log=0 CURRENT=16 LOCK=0 LOG=0 MANIFEST-000001=41 MANIFEST-000002=50
# ->   log 000003.log size=0 mod4096=0 mod32768=0
# ->     physical ok: FULL 0 FIRST 0 MIDDLE 0 LAST 0 | batches 0 end at 0 | last good record ends at 0
# ->     after the last good record: 0 bytes
# ->   TAIL clean, ends after a batch
# ->   open paranoid_checks=0
# ->     LOG Recovering log #3
# ->     LOG Delete type=3 #1
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 0, largest -
# ->   open paranoid_checks=1
# ->     LOG Recovering log #3
# ->     LOG Delete type=3 #1
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 0, largest -
# ->   KEYS 0 0
# -> -- E1 nosync os3
# ->   app_last=200 000003.log size=25600 pages=7/0/7 jbd2 +0/+0 during Puts
# ->   ready
# ->   crash +0.6 ms after the last Put
# ->   guest rebooted (boot_id changed)
# ->   files 000002.dbtmp=16 000003.log=0 CURRENT=16 LOCK=0 LOG=0 MANIFEST-000001=41 MANIFEST-000002=50
# ->   log 000003.log size=0 mod4096=0 mod32768=0
# ->     physical ok: FULL 0 FIRST 0 MIDDLE 0 LAST 0 | batches 0 end at 0 | last good record ends at 0
# ->     after the last good record: 0 bytes
# ->   TAIL clean, ends after a batch
# ->   open paranoid_checks=0
# ->     LOG Recovering log #3
# ->     LOG Delete type=3 #1
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 0, largest -
# ->   open paranoid_checks=1
# ->     LOG Recovering log #3
# ->     LOG Delete type=3 #1
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 0, largest -
# ->   KEYS 0 0
# -> -- E1 nosync os+15s
# ->   app_last=200 000003.log size=25600 pages=7/0/7 jbd2 +0/+0 during Puts
# ->   ready
# ->   t+5.0s size=25600 pages=7/0/7 jbd2 +0/+0 since the last Put
# ->   t+10.0s size=25600 pages=0/0/7 jbd2 +0/+0 since the last Put
# ->   t+15.0s size=25600 pages=0/0/7 jbd2 +0/+0 since the last Put
# ->   crash +15009.1 ms after the last Put
# ->   guest rebooted (boot_id changed)
# ->   files 000002.dbtmp=16 000003.log=0 CURRENT=16 LOCK=0 LOG=0 MANIFEST-000001=41 MANIFEST-000002=50
# ->   log 000003.log size=0 mod4096=0 mod32768=0
# ->     physical ok: FULL 0 FIRST 0 MIDDLE 0 LAST 0 | batches 0 end at 0 | last good record ends at 0
# ->     after the last good record: 0 bytes
# ->   TAIL clean, ends after a batch
# ->   open paranoid_checks=0
# ->     LOG Recovering log #3
# ->     LOG Delete type=3 #1
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 0, largest -
# ->   open paranoid_checks=1
# ->     LOG Recovering log #3
# ->     LOG Delete type=3 #1
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 0, largest -
# ->   KEYS 0 0
# -> -- E1 nosync os+40s
# ->   app_last=200 000003.log size=25600 pages=7/0/7 jbd2 +0/+0 during Puts
# ->   ready
# ->   t+5.0s size=25600 pages=0/0/7 jbd2 +0/+0 since the last Put
# ->   t+10.0s size=25600 pages=0/0/7 jbd2 +0/+0 since the last Put
# ->   t+15.0s size=25600 pages=0/0/7 jbd2 +0/+0 since the last Put
# ->   t+20.0s size=25600 pages=0/0/7 jbd2 +0/+0 since the last Put
# ->   t+25.0s size=25600 pages=0/0/7 jbd2 +0/+0 since the last Put
# ->   t+30.0s size=25600 pages=0/0/7 jbd2 +0/+0 since the last Put
# ->   t+35.0s size=25600 pages=0/0/7 jbd2 +1/+0 since the last Put
# ->   t+40.0s size=25600 pages=0/0/7 jbd2 +1/+0 since the last Put
# ->   crash +40001.4 ms after the last Put
# ->   guest rebooted (boot_id changed)
# ->   files 000003.log=25600 CURRENT=16 LOCK=0 LOG=154 MANIFEST-000002=50
# ->   log 000003.log size=25600 mod4096=1024 mod32768=25600
# ->     physical ok: FULL 200 FIRST 0 MIDDLE 0 LAST 0 | batches 200 end at 25600 | last good record ends at 25600
# ->     after the last good record: 0 bytes
# ->   TAIL clean, ends after a batch
# ->   open paranoid_checks=0
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 22835 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 200, largest k00200
# ->   open paranoid_checks=1
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 22835 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 200, largest k00200
# ->   KEYS 200 200
# -> -- E1 sync kill
# ->   app_last=200 000003.log size=25600 pages=0/0/7 jbd2 +200/+200 during Puts
# ->   crash +0.1 ms after the last Put
# ->   files 000003.log=25600 CURRENT=16 LOCK=0 LOG=150 MANIFEST-000002=50
# ->   log 000003.log size=25600 mod4096=1024 mod32768=25600
# ->     physical ok: FULL 200 FIRST 0 MIDDLE 0 LAST 0 | batches 200 end at 25600 | last good record ends at 25600
# ->     after the last good record: 0 bytes
# ->   TAIL clean, ends after a batch
# ->   open paranoid_checks=0
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 22835 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 200, largest k00200
# ->   open paranoid_checks=1
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 22835 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 200, largest k00200
# ->   KEYS 200 200
# -> -- E1 sync os1
# ->   app_last=200 000003.log size=25600 pages=0/0/7 jbd2 +200/+200 during Puts
# ->   ready
# ->   crash +0.8 ms after the last Put
# ->   guest rebooted (boot_id changed)
# ->   files 000003.log=25600 CURRENT=16 LOCK=0 LOG=0 MANIFEST-000002=50
# ->   log 000003.log size=25600 mod4096=1024 mod32768=25600
# ->     physical ok: FULL 200 FIRST 0 MIDDLE 0 LAST 0 | batches 200 end at 25600 | last good record ends at 25600
# ->     after the last good record: 0 bytes
# ->   TAIL clean, ends after a batch
# ->   open paranoid_checks=0
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 22835 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 200, largest k00200
# ->   open paranoid_checks=1
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 22835 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 200, largest k00200
# ->   KEYS 200 200
# -> -- E1 sync os2
# ->   app_last=200 000003.log size=25600 pages=0/0/7 jbd2 +200/+200 during Puts
# ->   ready
# ->   crash +0.9 ms after the last Put
# ->   guest rebooted (boot_id changed)
# ->   files 000003.log=25600 CURRENT=16 LOCK=0 LOG=0 MANIFEST-000002=50
# ->   log 000003.log size=25600 mod4096=1024 mod32768=25600
# ->     physical ok: FULL 200 FIRST 0 MIDDLE 0 LAST 0 | batches 200 end at 25600 | last good record ends at 25600
# ->     after the last good record: 0 bytes
# ->   TAIL clean, ends after a batch
# ->   open paranoid_checks=0
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 22835 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 200, largest k00200
# ->   open paranoid_checks=1
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 22835 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 200, largest k00200
# ->   KEYS 200 200
# -> -- E1 sync os3
# ->   app_last=200 000003.log size=25600 pages=0/0/7 jbd2 +200/+200 during Puts
# ->   ready
# ->   crash +0.9 ms after the last Put
# ->   guest rebooted (boot_id changed)
# ->   files 000003.log=25600 CURRENT=16 LOCK=0 LOG=0 MANIFEST-000002=50
# ->   log 000003.log size=25600 mod4096=1024 mod32768=25600
# ->     physical ok: FULL 200 FIRST 0 MIDDLE 0 LAST 0 | batches 200 end at 25600 | last good record ends at 25600
# ->     after the last good record: 0 bytes
# ->   TAIL clean, ends after a batch
# ->   open paranoid_checks=0
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 22835 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 200, largest k00200
# ->   open paranoid_checks=1
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 22835 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 200, largest k00200
# ->   KEYS 200 200
# -> -- E1 mixed os1
# ->   app_last=200 000003.log size=25600 pages=4/0/7 jbd2 +100/+100 during Puts
# ->   ready
# ->   crash +1.0 ms after the last Put
# ->   guest rebooted (boot_id changed)
# ->   files 000003.log=12800 CURRENT=16 LOCK=0 LOG=0 MANIFEST-000002=50
# ->   log 000003.log size=12800 mod4096=512 mod32768=12800
# ->     physical ok: FULL 100 FIRST 0 MIDDLE 0 LAST 0 | batches 100 end at 12800 | last good record ends at 12800
# ->     after the last good record: 0 bytes
# ->   TAIL clean, ends after a batch
# ->   open paranoid_checks=0
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 100, largest k00100
# ->   open paranoid_checks=1
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 100, largest k00100
# ->   KEYS 100 100
# -> -- E1 mixed os2
# ->   app_last=200 000003.log size=25600 pages=4/0/7 jbd2 +100/+100 during Puts
# ->   ready
# ->   crash +0.9 ms after the last Put
# ->   guest rebooted (boot_id changed)
# ->   files 000003.log=12800 CURRENT=16 LOCK=0 LOG=0 MANIFEST-000002=50
# ->   log 000003.log size=12800 mod4096=512 mod32768=12800
# ->     physical ok: FULL 100 FIRST 0 MIDDLE 0 LAST 0 | batches 100 end at 12800 | last good record ends at 12800
# ->     after the last good record: 0 bytes
# ->   TAIL clean, ends after a batch
# ->   open paranoid_checks=0
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 100, largest k00100
# ->   open paranoid_checks=1
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     status: OK
# ->     keys k*: 100, largest k00100
# ->   KEYS 100 100
# -> == E1 keys left / 200 (open with paranoid_checks=0, =1)
# -> nosync  kill    200/200 200/200
# -> nosync  os1     0/200 0/200
# -> nosync  os2     0/200 0/200
# -> nosync  os3     0/200 0/200
# -> nosync  os+15s  0/200 0/200
# -> nosync  os+40s  200/200 200/200
# -> sync    kill    200/200 200/200
# -> sync    os1     200/200 200/200
# -> sync    os2     200/200 200/200
# -> sync    os3     200/200 200/200
# -> mixed   os1     100/200 100/200
# -> mixed   os2     100/200 100/200
# -> == E6 (one Put of 100000 B every 50 ms, sync=false, OS crash after T s)
# -> -- E6 T=45
# ->   t=5.0s batches=101 000003.log size=10105287 pages=2468/0/2468 jbd2 +0/+0
# ->   t=10.0s batches=201 000003.log size=20110522 pages=2395/0/4910 jbd2 +0/+0
# ->   t=15.0s batches=301 000003.log size=30115764 pages=4838/0/7353 jbd2 +0/+0
# ->   t=20.0s batches=401 000003.log size=40120999 pages=7281/0/9796 jbd2 +0/+0
# ->   t=25.0s batches=501 000003.log size=50126234 pages=9723/0/12238 jbd2 +0/+0
# ->   t=30.0s batches=601 000003.log size=60131476 pages=2175/0/14681 jbd2 +0/+0
# ->   t=35.0s batches=701 000003.log size=70136711 pages=4618/0/17124 jbd2 +1/+1
# ->   t=40.0s batches=801 000003.log size=80141946 pages=7060/0/19566 jbd2 +1/+1
# ->   t=45.0s batches=901 000003.log size=90147188 pages=9503/0/22009 jbd2 +1/+1
# ->   end t=45.0s batches=901 last=b000901 000003.log size=90147188 pages=9503/0/22009 jbd2 +1/+1
# ->   ready
# ->   crash +3.2 ms after the last Put
# ->   guest rebooted (boot_id changed)
# ->   files 000003.log=51228672 CURRENT=16 LOCK=0 LOG=165 MANIFEST-000001=41
# ->   log 000003.log size=51228672 mod4096=0 mod32768=12288
# ->     physical ok: FULL 0 FIRST 512 MIDDLE 1051 LAST 512 | batches 512 end at 51226813 | last good record ends at 51226813
# ->     junk at 51226813: 1859 bytes, all zero (zero header (type 0, length 0))
# ->     after the last good record: 1859 bytes, all zero
# ->     030dafd0  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# ->     030dafe0  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# ->     030daff0  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# ->   TAIL zero header (type 0, length 0)
# ->   -- v1 reuse_logs=1 paranoid_checks=1, session 2
# ->       LOG Reusing MANIFEST e6-45.v1/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-45.v1/000003.log
# ->       status: OK
# ->       batches b*: 512, largest b000512
# ->       put n1: OK
# ->       put n2: OK
# ->       put n3: OK
# ->       closed; 000003.log size=51229044
# ->   -- v1 session 3
# ->       LOG Reusing MANIFEST e6-45.v1/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-45.v1/000003.log
# ->       status: OK
# ->       batches b*: 512, largest b000512
# ->       n1-n3 present: none
# ->   -- v2 reuse_logs=1 paranoid_checks=0, session 2
# ->       LOG Reusing MANIFEST e6-45.v2/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-45.v2/000003.log
# ->       status: OK
# ->       batches b*: 512, largest b000512
# ->       put n1: OK
# ->       put n2: OK
# ->       put n3: OK
# ->       closed; 000003.log size=51229044
# ->   -- v2 session 3
# ->       LOG Reusing MANIFEST e6-45.v2/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-45.v2/000003.log
# ->       status: OK
# ->       batches b*: 512, largest b000512
# ->       n1-n3 present: none
# ->   -- v3 reuse_logs=0 paranoid_checks=1, session 2
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #3: started
# ->       LOG Level-0 table #3: 51231785 bytes OK
# ->       LOG Delete type=3 #1
# ->       LOG Delete type=0 #3
# ->       status: OK
# ->       batches b*: 512, largest b000512
# ->       put n1: OK
# ->       put n2: OK
# ->       put n3: OK
# ->       closed; 000004.log size=372
# ->   -- v3 session 3
# ->       LOG Recovering log #4
# ->       LOG Level-0 table #6: started
# ->       LOG Level-0 table #6: 439 bytes OK
# ->       LOG Delete type=0 #4
# ->       LOG Delete type=3 #2
# ->       status: OK
# ->       batches b*: 512, largest b000512
# ->       n1-n3 present: n1 n2 n3
# ->   -- v4 reuse_logs=0 paranoid_checks=0, session 2
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #3: started
# ->       LOG Level-0 table #3: 51231785 bytes OK
# ->       LOG Delete type=3 #1
# ->       LOG Delete type=0 #3
# ->       status: OK
# ->       batches b*: 512, largest b000512
# ->       put n1: OK
# ->       put n2: OK
# ->       put n3: OK
# ->       closed; 000004.log size=372
# ->   -- v4 session 3
# ->       LOG Recovering log #4
# ->       LOG Level-0 table #6: started
# ->       LOG Level-0 table #6: 439 bytes OK
# ->       LOG Delete type=0 #4
# ->       LOG Delete type=3 #2
# ->       status: OK
# ->       batches b*: 512, largest b000512
# ->       n1-n3 present: n1 n2 n3
# -> -- E6 T=60
# ->   t=5.0s batches=101 000003.log size=10105287 pages=2468/0/2468 jbd2 +0/+0
# ->   t=10.0s batches=201 000003.log size=20110522 pages=2419/0/4910 jbd2 +0/+0
# ->   t=15.0s batches=301 000003.log size=30115764 pages=4862/0/7353 jbd2 +0/+0
# ->   t=20.0s batches=401 000003.log size=40120999 pages=7305/0/9796 jbd2 +0/+0
# ->   t=25.0s batches=501 000003.log size=50126234 pages=9747/0/12238 jbd2 +0/+0
# ->   t=30.0s batches=601 000003.log size=60131476 pages=12190/0/14681 jbd2 +0/+0
# ->   t=35.0s batches=701 000003.log size=70136711 pages=14633/0/17124 jbd2 +1/+1
# ->   t=40.0s batches=801 000003.log size=80141946 pages=2052/0/19566 jbd2 +1/+1
# ->   t=45.0s batches=901 000003.log size=90147188 pages=4495/0/22009 jbd2 +1/+1
# ->   t=50.0s batches=1001 000003.log size=100152423 pages=6938/0/24452 jbd2 +1/+1
# ->   t=55.0s batches=1101 000003.log size=110157658 pages=9380/0/26894 jbd2 +1/+1
# ->   t=60.0s batches=1201 000003.log size=120162900 pages=11823/0/29337 jbd2 +1/+1
# ->   end t=60.0s batches=1201 last=b001201 000003.log size=120162900 pages=11823/0/29337 jbd2 +1/+1
# ->   ready
# ->   crash +3.9 ms after the last Put
# ->   guest rebooted (boot_id changed)
# ->   files 000003.log=10207232 CURRENT=16 LOCK=0 LOG=165 MANIFEST-000001=41
# ->   log 000003.log size=10207232 mod4096=0 mod32768=16384
# ->     physical ok: FULL 0 FIRST 102 MIDDLE 209 LAST 102 | batches 102 end at 10205339 | last good record ends at 10205339
# ->     junk at 10205339: 1893 bytes, not all zero (FIRST payload cut by EOF (1886 of 18270))
# ->     after the last good record: 1893 bytes, not all zero
# ->     009bbfd0  7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a
# ->     009bbfe0  7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a
# ->     009bbff0  7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a 7a
# ->   TAIL FIRST payload cut by EOF (1886 of 18270)
# ->   -- v1 reuse_logs=1 paranoid_checks=1, session 2
# ->       LOG Reusing MANIFEST e6-60.v1/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-60.v1/000003.log
# ->       status: OK
# ->       batches b*: 102, largest b000102
# ->       put n1: OK
# ->       put n2: OK
# ->       put n3: OK
# ->       closed; 000003.log size=10207604
# ->   -- v1 session 3
# ->       LOG Reusing MANIFEST e6-60.v1/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-60.v1/000003.log
# ->       status: OK
# ->       batches b*: 102, largest b000102
# ->       n1-n3 present: none
# ->   -- v2 reuse_logs=1 paranoid_checks=0, session 2
# ->       LOG Reusing MANIFEST e6-60.v2/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-60.v2/000003.log
# ->       status: OK
# ->       batches b*: 102, largest b000102
# ->       put n1: OK
# ->       put n2: OK
# ->       put n3: OK
# ->       closed; 000003.log size=10207604
# ->   -- v2 session 3
# ->       LOG Reusing MANIFEST e6-60.v2/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-60.v2/000003.log
# ->       status: OK
# ->       batches b*: 102, largest b000102
# ->       n1-n3 present: none
# ->   -- v3 reuse_logs=0 paranoid_checks=1, session 2
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #3: started
# ->       LOG Level-0 table #3: 10206365 bytes OK
# ->       LOG Delete type=3 #1
# ->       LOG Delete type=0 #3
# ->       status: OK
# ->       batches b*: 102, largest b000102
# ->       put n1: OK
# ->       put n2: OK
# ->       put n3: OK
# ->       closed; 000004.log size=372
# ->   -- v3 session 3
# ->       LOG Recovering log #4
# ->       LOG Level-0 table #6: started
# ->       LOG Level-0 table #6: 439 bytes OK
# ->       LOG Delete type=0 #4
# ->       LOG Delete type=3 #2
# ->       status: OK
# ->       batches b*: 102, largest b000102
# ->       n1-n3 present: n1 n2 n3
# ->   -- v4 reuse_logs=0 paranoid_checks=0, session 2
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #3: started
# ->       LOG Level-0 table #3: 10206365 bytes OK
# ->       LOG Delete type=3 #1
# ->       LOG Delete type=0 #3
# ->       status: OK
# ->       batches b*: 102, largest b000102
# ->       put n1: OK
# ->       put n2: OK
# ->       put n3: OK
# ->       closed; 000004.log size=372
# ->   -- v4 session 3
# ->       LOG Recovering log #4
# ->       LOG Level-0 table #6: started
# ->       LOG Level-0 table #6: 439 bytes OK
# ->       LOG Delete type=0 #4
# ->       LOG Delete type=3 #2
# ->       status: OK
# ->       batches b*: 102, largest b000102
# ->       n1-n3 present: n1 n2 n3
# -> -- E6 T=75
# ->   t=5.0s batches=101 000003.log size=10105287 pages=26/0/2468 jbd2 +0/+0
# ->   t=10.0s batches=201 000003.log size=20110522 pages=2468/0/4910 jbd2 +0/+0
# ->   t=15.0s batches=301 000003.log size=30115764 pages=4911/0/7353 jbd2 +0/+0
# ->   t=20.0s batches=401 000003.log size=40120999 pages=7354/0/9796 jbd2 +0/+0
# ->   t=25.0s batches=501 000003.log size=50126234 pages=9796/0/12238 jbd2 +0/+0
# ->   t=30.0s batches=601 000003.log size=60131476 pages=12239/0/14681 jbd2 +0/+0
# ->   t=35.0s batches=701 000003.log size=70136711 pages=2151/0/17124 jbd2 +1/+1
# ->   t=40.0s batches=801 000003.log size=80141946 pages=4593/0/19566 jbd2 +1/+1
# ->   t=45.0s batches=901 000003.log size=90147188 pages=7036/0/22009 jbd2 +1/+1
# ->   t=50.0s batches=1001 000003.log size=100152423 pages=9479/0/24452 jbd2 +1/+1
# ->   t=55.0s batches=1101 000003.log size=110157658 pages=11921/0/26894 jbd2 +1/+1
# ->   t=60.0s batches=1201 000003.log size=120162900 pages=14364/0/29337 jbd2 +1/+1
# ->   t=65.0s batches=1301 000003.log size=130168135 pages=1809/0/31780 jbd2 +2/+2
# ->   t=70.0s batches=1401 000003.log size=140173370 pages=4252/0/34223 jbd2 +2/+2
# ->   t=75.0s batches=1501 000003.log size=150178612 pages=6694/0/36665 jbd2 +2/+2
# ->   end t=75.0s batches=1501 last=b001501 000003.log size=150178612 pages=6694/0/36665 jbd2 +2/+2
# ->   ready
# ->   crash +4.8 ms after the last Put
# ->   guest rebooted (boot_id changed)
# ->   files 000003.log=61333504 CURRENT=16 LOCK=0 LOG=165 MANIFEST-000001=41
# ->   log 000003.log size=61333504 mod4096=0 mod32768=24576
# ->     physical ok: FULL 0 FIRST 613 MIDDLE 1258 LAST 613 | batches 613 end at 61332100 | last good record ends at 61332100
# ->     junk at 61332100: 1404 bytes, not all zero (FIRST payload cut by EOF (1397 of 9589))
# ->     after the last good record: 1404 bytes, not all zero
# ->     03a7dfd0  71 71 71 71 71 71 71 71 71 71 71 71 71 71 71 71
# ->     03a7dfe0  71 71 71 71 71 71 71 71 71 71 71 71 71 71 71 71
# ->     03a7dff0  71 71 71 71 71 71 71 71 71 71 71 71 71 71 71 71
# ->   TAIL FIRST payload cut by EOF (1397 of 9589)
# ->   -- v1 reuse_logs=1 paranoid_checks=1, session 2
# ->       LOG Reusing MANIFEST e6-75.v1/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-75.v1/000003.log
# ->       status: OK
# ->       batches b*: 613, largest b000613
# ->       put n1: OK
# ->       put n2: OK
# ->       put n3: OK
# ->       closed; 000003.log size=61333876
# ->   -- v1 session 3
# ->       LOG Reusing MANIFEST e6-75.v1/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-75.v1/000003.log
# ->       status: OK
# ->       batches b*: 613, largest b000613
# ->       n1-n3 present: none
# ->   -- v2 reuse_logs=1 paranoid_checks=0, session 2
# ->       LOG Reusing MANIFEST e6-75.v2/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-75.v2/000003.log
# ->       status: OK
# ->       batches b*: 613, largest b000613
# ->       put n1: OK
# ->       put n2: OK
# ->       put n3: OK
# ->       closed; 000003.log size=61333876
# ->   -- v2 session 3
# ->       LOG Reusing MANIFEST e6-75.v2/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-75.v2/000003.log
# ->       status: OK
# ->       batches b*: 613, largest b000613
# ->       n1-n3 present: none
# ->   -- v3 reuse_logs=0 paranoid_checks=1, session 2
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #3: started
# ->       LOG Level-0 table #3: 61338047 bytes OK
# ->       LOG Delete type=3 #1
# ->       LOG Delete type=0 #3
# ->       status: OK
# ->       batches b*: 613, largest b000613
# ->       put n1: OK
# ->       put n2: OK
# ->       put n3: OK
# ->       closed; 000004.log size=372
# ->   -- v3 session 3
# ->       LOG Recovering log #4
# ->       LOG Level-0 table #6: started
# ->       LOG Level-0 table #6: 439 bytes OK
# ->       LOG Delete type=0 #4
# ->       LOG Delete type=3 #2
# ->       status: OK
# ->       batches b*: 613, largest b000613
# ->       n1-n3 present: n1 n2 n3
# ->   -- v4 reuse_logs=0 paranoid_checks=0, session 2
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #3: started
# ->       LOG Level-0 table #3: 61338047 bytes OK
# ->       LOG Delete type=3 #1
# ->       LOG Delete type=0 #3
# ->       status: OK
# ->       batches b*: 613, largest b000613
# ->       put n1: OK
# ->       put n2: OK
# ->       put n3: OK
# ->       closed; 000004.log size=372
# ->   -- v4 session 3
# ->       LOG Recovering log #4
# ->       LOG Level-0 table #6: started
# ->       LOG Level-0 table #6: 439 bytes OK
# ->       LOG Delete type=0 #4
# ->       LOG Delete type=3 #2
# ->       status: OK
# ->       batches b*: 613, largest b000613
# ->       n1-n3 present: n1 n2 n3
# -> == E6 summary: T | tail after reboot | variant: session 3 status, n1-n3 present
# -> T=45 tail: zero header (type 0, length 0)
# ->   v1 OK, n1-n3: none
# ->   v2 OK, n1-n3: none
# ->   v3 OK, n1-n3: n1 n2 n3
# ->   v4 OK, n1-n3: n1 n2 n3
# -> T=60 tail: FIRST payload cut by EOF (1886 of 18270)
# ->   v1 OK, n1-n3: none
# ->   v2 OK, n1-n3: none
# ->   v3 OK, n1-n3: n1 n2 n3
# ->   v4 OK, n1-n3: n1 n2 n3
# -> T=75 tail: FIRST payload cut by EOF (1397 of 9589)
# ->   v1 OK, n1-n3: none
# ->   v2 OK, n1-n3: none
# ->   v3 OK, n1-n3: n1 n2 n3
# ->   v4 OK, n1-n3: n1 n2 n3
SSH='ssh -p <port> lab@<vm>' bash trace.sh
# -> app_last=200 000003.log size=25600 pages=7/0/7 jbd2 +0/+0 during Puts
# -> crash +0.0 ms after the last Put
# -> bash: line 10:  1934 Killed                  ./rec e1 tr-nosync nosync kill 0 2> /dev/null
# -> log inode 264906 on dev 253,1
# -> t+  0.06s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# -> t+  4.67s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# -> t+  4.67s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2734
# -> t+  5.18s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# -> t+  5.18s writeback_start kupdate=0 background=1 reason=background cgroup_ino=1
# -> t+  5.18s writeback_queue_io enqueue=1 reason=background cgroup_ino=1
# -> t+  5.18s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# -> t+  5.18s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=5569
# -> t+  5.18s writeback_start kupdate=0 background=1 reason=background cgroup_ino=5569
# -> t+  5.18s writeback_queue_io enqueue=5 reason=background cgroup_ino=5569
# -> t+  5.18s writeback_single_inode log to_write=13312 wrote=7 cgroup_ino=5569
# -> t+  9.79s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2734
# -> t+  9.79s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# -> t+ 10.30s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# -> t+ 14.91s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# -> t+ 14.91s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2734
# -> t+ 15.42s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# -> t+ 15.42s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# -> t+ 20.03s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2734
# -> t+ 20.03s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# -> t+ 20.54s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# -> t+ 20.54s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# -> t+ 25.15s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# -> t+ 25.15s writeback_queue_io enqueue=2 reason=periodic cgroup_ino=448
# -> t+ 25.15s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2734
# -> t+ 25.15s writeback_queue_io enqueue=2 reason=periodic cgroup_ino=2734
# -> t+ 25.15s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2734
# -> t+ 25.15s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# -> t+ 25.66s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# -> t+ 25.66s writeback_queue_io enqueue=1 reason=periodic cgroup_ino=238
# -> t+ 25.66s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# -> t+ 25.66s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# -> t+ 30.78s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# -> t+ 30.78s jbd2_start_commit sync 0
# -> t+ 35.90s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# -> t+ 35.90s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# -> t+ 41.02s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# -> t+ 41.02s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# -> t+ 41.02s writeback_queue_io enqueue=1 reason=periodic cgroup_ino=2020
# -> t+ 41.02s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
```

</details>

Mỗi `Put` là một record FULL 128 byte, nên 200 record là 25600 byte, nằm trong 7 page và trong block 32 KiB đầu. 100 record đầu kết thúc ở byte 12800. Bốn số cuối là page chứa byte đó, page cuối của file (đếm từ 0), rồi byte đầu và byte cuối của vùng page đó:

```bash
python3 -c "r = 7 + 12 + 1 + 1 + 6 + 1 + 100; a = r * 100 // 4096; b = (r * 200 - 1) // 4096; print(r, r * 200, -(-r * 200 // 4096), r * 100, a, b, a * 4096, (b + 1) * 4096 - 1)"
# -> 128 25600 7 12800 3 6 12288 28671
```

Bảng dưới đây gom các khối `-- E1` của Output. Cột "Key còn" giống nhau với `paranoid_checks` tắt và bật:

<div align="center">

| Cấu hình | Crash | Lúc crash | Sau crash | Key còn |
|:---|:---|:---|:---|---:|
| `nosync` | kill | 7 page bẩn, jbd2 +0/+0 | log 25600 byte | 200 |
| `nosync` | OS crash ngay, 3 lần | 7 page bẩn, jbd2 +0/+0 | log 0 byte, còn `000002.dbtmp` và `MANIFEST-000001` | 0 |
| `nosync` | OS crash sau 15 s, 1 lần | page hết bẩn giữa t+5 s và t+10 s, jbd2 +0/+0 | log 0 byte | 0 |
| `nosync` | OS crash sau 40 s, 1 lần | jbd2 +1/+0 từ t+35 s | log 25600 byte | 200 |
| `sync` | kill và OS crash ngay, 3 lần | 0 page bẩn, jbd2 +200/+200 | log 25600 byte | 200 |
| `mixed` | OS crash ngay, 2 lần | 4 page bẩn, jbd2 +100/+100 | log 12800 byte | 100 |

</div>

Từng dòng:

- **Kill.** Kernel vẫn chạy, nên lần mở sau đọc đủ 25600 byte qua page cache. `sync=false` không mất gì khi chỉ process chết.
- **OS crash ngay.** 7 page còn bẩn, chưa có block nào được cấp, nên log trên đĩa là file rỗng. Bước đổi `CURRENT` của lần `Open` tạo database ở đầu lab cũng mất: `000002.dbtmp` đã được Sync nhưng chưa đổi tên thành `CURRENT`, và `MANIFEST-000001` chưa bị xoá. Lần mở sau chỉ xoá `MANIFEST-000001` (`Delete type=3 #1`), còn ở lần kill nó xoá `MANIFEST-000002` (`#2`). Từ đó suy ra `CURRENT` trên đĩa vẫn trỏ tới `MANIFEST-000001`, nên lần mở sau dùng lại số 2 cho MANIFEST mới.
- **OS crash sau 15 s.** Page đã hết bẩn ở t+10 s, tức data đã tới QEMU. Nhưng jbd2 chưa commit lần nào sau `Put` cuối, nên block và `i_disksize` mới chỉ nằm trong transaction đang mở. Sau crash, file vẫn 0 byte.
- **OS crash sau 40 s.** Commit định kỳ xảy ra giữa t+30 s và t+35 s (+1/+0: một commit, không ai yêu cầu), khớp `commit=30`. Đủ 200 key.
- **`sync`.** Mỗi `Put` gọi `fdatasync` và tạo một commit được yêu cầu: +200/+200. Đủ 200 key ở cả kill lẫn ba lần OS crash.
- **`mixed`.** `fdatasync` của `Put` thứ 100 đưa xuống mọi byte tới 12800. 100 `Put` sau chỉ làm bẩn lại 4 page cuối, từ byte 12288 tới 28671 (page 3 tới 6, đếm từ 0), nên file sau crash dừng đúng ở 12800 = 100 × 128 byte.

Ở mọi lần chạy E1, log sau crash kết thúc đúng sau record nguyên vẹn cuối: không có byte 0, không có record cụt, và không có dòng `dropping`. Vì vậy `paranoid_checks` không đổi kết quả nào.

Phần trace cuối Output cho biết ai ghi log xuống. Inode của log được ghi ở t+5.18 s sau SIGKILL (`writeback_single_inode log to_write=13312 wrote=7`). Lần writeback đó có `reason=background` và thuộc context `cgroup_ino=5569`, không phải context gốc `cgroup_ino=1`. Ngưỡng hết hạn `dirty_expire_centisecs = 3000` (30 s) chưa tới, nên đây không phải writeback do page quá hạn. jbd2 commit đầu tiên sau đó ở t+30.78 s. Lab không kiểm vì sao writeback nền chạy sớm như vậy.

Hai mốc trên là của một lần trace. Script dưới đây chạy lại trace sáu lần trong cùng guest, mỗi lần trên một database mới. Mỗi lần, nó lấy mốc writeback của inode log và mốc commit jbd2 đầu tiên từ đó trở đi, rồi in trung vị và min-max của hai mốc. Trước đó, nó in dòng `/` của `/etc/fstab`, dòng lệnh kernel và tuỳ chọn mount đang dùng. Script trace ở trên nhận tên thư mục database làm tham số, mặc định là `tr-nosync` như ở Output trên.

<details>
<summary>Code (loop.sh)</summary>

```bash
#!/usr/bin/env bash
# Runs trace.sh N times in the same guest, each time on a fresh database, then
# prints one row per run: when the log inode was written back (seconds after
# SIGKILL, wrote=, cgroup_ino=, reason of the queue_io in that writeback
# context), and the first jbd2 commit at or after that point; then median and
# min-max of both marks. Also prints where the root mount options come from.
# Needs trace.sh in the current directory and rec in ~/rec/ of the guest.
#   SSH='ssh -p <port> lab@<vm>' N=6 bash loop.sh
set -u
: "${SSH:?set SSH to a command prefix that runs a shell command in the guest}"
export SSH LC_ALL=C  # awk number parsing must not follow a comma-decimal locale
N=${N:-6}

echo "== guest"
$SSH "uname -r"
$SSH "grep -E '^[^#][^ ]*[[:space:]]+/[[:space:]]' /etc/fstab"
$SSH "cat /proc/cmdline"
$SSH "findmnt -no OPTIONS /"

rows=""
for i in $(seq 1 "$N"); do
  echo "== run $i (database tr-$i)"
  $SSH "sudo rm -rf rec/tr-$i"  # fresh database even when loop.sh runs again
  out=$(bash trace.sh "tr-$i" 2>&1)
  echo "$out" | sed 's/^/  /'
  row=$(echo "$out" | awk '
    function t_of(line) { sub(/^ *t\+ */, "", line); sub(/s .*/, "", line); return line + 0 }
    function field(name,   i) { for (i = 1; i <= NF; i++) if (index($i, name "=") == 1) return substr($i, length(name) + 2); return "" }
    /writeback_queue_io/ && wb == "" { qr[field("cgroup_ino")] = field("reason") }
    /writeback_single_inode log/ && wb == "" { wb = t_of($0); wrote = field("wrote"); cg = field("cgroup_ino"); reason = qr[cg] }
    /jbd2_start_commit/ && wb != "" && jb == "" && t_of($0) >= wb { jb = t_of($0) }
    END { if (reason == "") reason = "-"; if (jb == "") jb = "-"
          if (wb == "") print "- - - - -"; else printf "%.2f %s %s %s %s\n", wb, wrote, cg, reason, jb }')
  rows+="$i $row"$'\n'
done

echo "== per run: run writeback_s wrote cgroup_ino reason first_commit_s"
printf '%s' "$rows"
printf '%s' "$rows" | python3 -c '
import statistics, sys
rows = [l.split() for l in sys.stdin if l.strip()]
for name, col in (("writeback", 1), ("first commit", 5)):
    v = [float(r[col]) for r in rows if r[col] != "-"]
    if v:
        print("%s: n=%d median=%.2f s min=%.2f s max=%.2f s" % (name, len(v), statistics.median(v), min(v), max(v)))
    else:
        print("%s: n=0" % name)
gap = [float(r[5]) - float(r[1]) for r in rows if r[1] != "-" and r[5] != "-"]
if gap:
    print("commit - writeback: n=%d median=%.2f s min=%.2f s max=%.2f s" % (len(gap), statistics.median(gap), min(gap), max(gap)))
'
```

</details>

<details>
<summary>Output</summary>

```bash
ssh -p <port> lab@<vm> mkdir -p rec && scp -P <port> rec lab@<vm>:rec/rec
SSH='ssh -p <port> lab@<vm>' N=6 bash loop.sh
# -> == guest
# -> 6.8.0-147-generic
# -> LABEL=cloudimg-rootfs	/	 ext4	discard,commit=30,errors=remount-ro	0 1
# -> BOOT_IMAGE=/vmlinuz-6.8.0-147-generic root=LABEL=cloudimg-rootfs ro console=tty1 console=ttyS0
# -> rw,relatime,discard,errors=remount-ro,commit=30
# -> == run 1 (database tr-1)
# ->   app_last=200 000003.log size=25600 pages=7/0/7 jbd2 +0/+0 during Puts
# ->   crash +0.0 ms after the last Put
# ->   bash: line 11:  2576 Killed                  ./rec e1 $DB nosync kill 0 2> /dev/null
# ->   log inode 262253 on dev 253,1
# ->   t+  1.61s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=6234
# ->   t+  1.61s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+  2.64s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+  2.64s writeback_queue_io enqueue=2 reason=periodic cgroup_ino=448
# ->   t+  2.64s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+  4.17s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2776
# ->   t+  4.17s writeback_start kupdate=0 background=1 reason=background cgroup_ino=2776
# ->   t+  4.17s writeback_queue_io enqueue=2 reason=background cgroup_ino=2776
# ->   t+  4.17s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+  5.19s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# ->   t+  5.19s writeback_start kupdate=0 background=1 reason=background cgroup_ino=1
# ->   t+  5.19s writeback_queue_io enqueue=1 reason=background cgroup_ino=1
# ->   t+  5.20s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=6577
# ->   t+  5.20s writeback_start kupdate=0 background=1 reason=background cgroup_ino=6577
# ->   t+  5.20s writeback_queue_io enqueue=5 reason=background cgroup_ino=6577
# ->   t+  5.20s writeback_single_inode log to_write=13312 wrote=7 cgroup_ino=6577
# ->   t+  6.73s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+  6.73s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=6234
# ->   t+  9.29s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 11.85s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=6234
# ->   t+ 11.85s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 14.41s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 16.97s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 16.97s writeback_queue_io enqueue=1 reason=periodic cgroup_ino=238
# ->   t+ 16.97s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 16.97s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=6234
# ->   t+ 16.97s writeback_queue_io enqueue=5 reason=periodic cgroup_ino=6234
# ->   t+ 16.97s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=6234
# ->   t+ 19.53s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 22.09s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 22.09s writeback_queue_io enqueue=1 reason=periodic cgroup_ino=238
# ->   t+ 22.09s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 24.65s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 29.77s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 29.77s writeback_queue_io enqueue=1 reason=periodic cgroup_ino=2020
# ->   t+ 29.77s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 30.28s jbd2_start_commit sync 0
# ->   t+ 35.40s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# ->   t+ 35.40s writeback_start kupdate=0 background=1 reason=background cgroup_ino=1
# ->   t+ 35.40s writeback_queue_io enqueue=1 reason=background cgroup_ino=1
# -> == run 2 (database tr-2)
# ->   app_last=200 000003.log size=25600 pages=7/0/7 jbd2 +0/+0 during Puts
# ->   crash +0.1 ms after the last Put
# ->   bash: line 11:  2687 Killed                  ./rec e1 $DB nosync kill 0 2> /dev/null
# ->   log inode 262257 on dev 253,1
# ->   t+  4.84s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+  4.84s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+  4.84s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2776
# ->   t+  4.84s writeback_start kupdate=0 background=1 reason=background cgroup_ino=2776
# ->   t+  4.84s writeback_queue_io enqueue=2 reason=background cgroup_ino=2776
# ->   t+  5.35s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# ->   t+  5.35s writeback_start kupdate=0 background=1 reason=background cgroup_ino=1
# ->   t+  5.35s writeback_queue_io enqueue=1 reason=background cgroup_ino=1
# ->   t+  5.35s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=6675
# ->   t+  5.35s writeback_start kupdate=0 background=1 reason=background cgroup_ino=6675
# ->   t+  5.35s writeback_queue_io enqueue=5 reason=background cgroup_ino=6675
# ->   t+  5.35s writeback_single_inode log to_write=13312 wrote=7 cgroup_ino=6675
# ->   t+  9.96s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 15.08s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 20.20s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 25.32s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 28.90s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 30.44s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 30.44s writeback_queue_io enqueue=2 reason=periodic cgroup_ino=448
# ->   t+ 30.44s jbd2_start_commit sync 0
# ->   t+ 30.45s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 34.02s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 35.56s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# ->   t+ 35.56s writeback_start kupdate=0 background=1 reason=background cgroup_ino=1
# ->   t+ 35.56s writeback_queue_io enqueue=1 reason=background cgroup_ino=1
# ->   t+ 39.14s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 44.26s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# -> == run 3 (database tr-3)
# ->   app_last=200 000003.log size=25600 pages=7/0/7 jbd2 +0/+0 during Puts
# ->   crash +0.1 ms after the last Put
# ->   bash: line 11:  2807 Killed                  ./rec e1 $DB nosync kill 0 2> /dev/null
# ->   log inode 262263 on dev 253,1
# ->   t+  3.80s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+  4.83s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2776
# ->   t+  4.83s writeback_start kupdate=0 background=1 reason=background cgroup_ino=2776
# ->   t+  4.83s writeback_queue_io enqueue=2 reason=background cgroup_ino=2776
# ->   t+  4.83s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+  4.83s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+  5.34s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=6773
# ->   t+  5.34s writeback_start kupdate=0 background=1 reason=background cgroup_ino=6773
# ->   t+  5.34s writeback_queue_io enqueue=5 reason=background cgroup_ino=6773
# ->   t+  5.34s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# ->   t+  5.34s writeback_start kupdate=0 background=1 reason=background cgroup_ino=1
# ->   t+  5.34s writeback_queue_io enqueue=1 reason=background cgroup_ino=1
# ->   t+  5.34s writeback_single_inode log to_write=13312 wrote=7 cgroup_ino=6773
# ->   t+  8.92s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+  8.92s writeback_queue_io enqueue=1 reason=periodic cgroup_ino=2020
# ->   t+  8.92s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+  9.94s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+  9.94s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 15.06s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 15.06s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 20.18s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 20.18s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 25.30s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 25.30s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 30.42s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 30.42s writeback_queue_io enqueue=1 reason=periodic cgroup_ino=238
# ->   t+ 30.42s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 30.42s jbd2_start_commit sync 0
# ->   t+ 30.42s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 30.42s writeback_queue_io enqueue=2 reason=periodic cgroup_ino=448
# ->   t+ 30.43s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 35.04s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 35.55s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# ->   t+ 35.55s writeback_start kupdate=0 background=1 reason=background cgroup_ino=1
# ->   t+ 35.55s writeback_queue_io enqueue=1 reason=background cgroup_ino=1
# ->   t+ 40.17s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# -> == run 4 (database tr-4)
# ->   app_last=200 000003.log size=25600 pages=7/0/7 jbd2 +0/+0 during Puts
# ->   crash +0.1 ms after the last Put
# ->   bash: line 11:  2918 Killed                  ./rec e1 $DB nosync kill 0 2> /dev/null
# ->   log inode 262269 on dev 253,1
# ->   t+  4.98s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=6871
# ->   t+  4.98s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# ->   t+  4.98s writeback_start kupdate=0 background=1 reason=background cgroup_ino=6871
# ->   t+  4.98s writeback_queue_io enqueue=5 reason=background cgroup_ino=6871
# ->   t+  4.98s writeback_start kupdate=0 background=1 reason=background cgroup_ino=1
# ->   t+  4.98s writeback_queue_io enqueue=1 reason=background cgroup_ino=1
# ->   t+  4.98s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+  4.98s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2776
# ->   t+  4.98s writeback_start kupdate=0 background=1 reason=background cgroup_ino=2776
# ->   t+  4.98s writeback_queue_io enqueue=2 reason=background cgroup_ino=2776
# ->   t+  4.98s writeback_single_inode log to_write=13312 wrote=7 cgroup_ino=6871
# ->   t+  4.98s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+  4.98s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 10.11s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 10.11s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 15.23s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 15.23s writeback_queue_io enqueue=1 reason=periodic cgroup_ino=2020
# ->   t+ 15.23s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 15.23s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 20.36s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 25.49s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 30.61s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 30.61s writeback_queue_io enqueue=2 reason=periodic cgroup_ino=448
# ->   t+ 30.61s jbd2_start_commit sync 0
# ->   t+ 30.62s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 35.74s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# ->   t+ 35.74s writeback_start kupdate=0 background=1 reason=background cgroup_ino=1
# ->   t+ 35.74s writeback_queue_io enqueue=1 reason=background cgroup_ino=1
# -> == run 5 (database tr-5)
# ->   app_last=200 000003.log size=25600 pages=7/0/7 jbd2 +0/+0 during Puts
# ->   crash +0.0 ms after the last Put
# ->   bash: line 11:  3038 Killed                  ./rec e1 $DB nosync kill 0 2> /dev/null
# ->   log inode 262275 on dev 253,1
# ->   t+  4.43s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2776
# ->   t+  4.43s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+  4.43s writeback_start kupdate=0 background=1 reason=background cgroup_ino=2776
# ->   t+  4.43s writeback_queue_io enqueue=2 reason=background cgroup_ino=2776
# ->   t+  4.94s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+  5.45s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=6969
# ->   t+  5.45s writeback_start kupdate=0 background=1 reason=background cgroup_ino=6969
# ->   t+  5.45s writeback_queue_io enqueue=5 reason=background cgroup_ino=6969
# ->   t+  5.45s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# ->   t+  5.45s writeback_start kupdate=0 background=1 reason=background cgroup_ino=1
# ->   t+  5.45s writeback_queue_io enqueue=1 reason=background cgroup_ino=1
# ->   t+  5.45s writeback_single_inode log to_write=13312 wrote=7 cgroup_ino=6969
# ->   t+  9.55s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 10.07s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 12.11s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 14.68s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 15.19s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 16.28s jbd2_start_commit sync 0
# ->   t+ 16.28s jbd2_start_commit sync 0
# ->   t+ 16.29s jbd2_start_commit sync 0
# ->   t+ 16.29s jbd2_start_commit sync 0
# ->   t+ 17.24s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 19.80s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 20.31s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 21.34s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# ->   t+ 21.34s writeback_start kupdate=0 background=1 reason=background cgroup_ino=1
# ->   t+ 21.34s writeback_queue_io enqueue=1 reason=background cgroup_ino=1
# ->   t+ 22.36s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 24.92s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 25.43s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 27.48s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 30.05s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 30.05s writeback_queue_io enqueue=2 reason=periodic cgroup_ino=448
# ->   t+ 30.05s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 30.56s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 30.56s writeback_queue_io enqueue=1 reason=periodic cgroup_ino=238
# ->   t+ 30.56s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+ 32.61s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 37.73s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 37.73s writeback_queue_io enqueue=1 reason=periodic cgroup_ino=2020
# ->   t+ 37.73s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# -> == run 6 (database tr-6)
# ->   app_last=200 000003.log size=25600 pages=7/0/7 jbd2 +0/+0 during Puts
# ->   crash +0.1 ms after the last Put
# ->   bash: line 11:  3152 Killed                  ./rec e1 $DB nosync kill 0 2> /dev/null
# ->   log inode 262281 on dev 253,1
# ->   t+  5.09s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=238
# ->   t+  5.09s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=7067
# ->   t+  5.09s writeback_start kupdate=0 background=1 reason=background cgroup_ino=7067
# ->   t+  5.09s writeback_queue_io enqueue=5 reason=background cgroup_ino=7067
# ->   t+  5.09s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2776
# ->   t+  5.09s writeback_start kupdate=0 background=1 reason=background cgroup_ino=2776
# ->   t+  5.09s writeback_queue_io enqueue=2 reason=background cgroup_ino=2776
# ->   t+  5.09s writeback_single_inode log to_write=13312 wrote=7 cgroup_ino=7067
# ->   t+  5.09s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+  5.09s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# ->   t+  5.09s writeback_start kupdate=0 background=1 reason=background cgroup_ino=1
# ->   t+  5.09s writeback_queue_io enqueue=1 reason=background cgroup_ino=1
# ->   t+ 10.21s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 15.34s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 20.46s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 25.58s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 30.70s jbd2_start_commit sync 0
# ->   t+ 30.70s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 30.70s writeback_queue_io enqueue=2 reason=periodic cgroup_ino=448
# ->   t+ 30.70s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=448
# ->   t+ 35.82s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=1
# ->   t+ 35.82s writeback_start kupdate=0 background=1 reason=background cgroup_ino=1
# ->   t+ 35.82s writeback_queue_io enqueue=1 reason=background cgroup_ino=1
# ->   t+ 36.85s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# ->   t+ 41.97s writeback_start kupdate=1 background=0 reason=periodic cgroup_ino=2020
# -> == per run: run writeback_s wrote cgroup_ino reason first_commit_s
# -> 1 5.20 7 6577 background 30.28
# -> 2 5.35 7 6675 background 30.44
# -> 3 5.34 7 6773 background 30.42
# -> 4 4.98 7 6871 background 30.61
# -> 5 5.45 7 6969 background 16.28
# -> 6 5.09 7 7067 background 30.7
# -> writeback: n=6 median=5.27 s min=4.98 s max=5.45 s
# -> first commit: n=6 median=30.43 s min=16.28 s max=30.70 s
# -> commit - writeback: n=6 median=25.09 s min=10.83 s max=25.63 s
```

</details>

Sáu lần cho cùng một kiểu:

- **Writeback.** Inode của log được ghi ở trung vị t+5.27 s, min-max 4.98-5.45 s. Cả sáu lần đều là writeback `reason=background` với `wrote=7`, và mỗi lần `cgroup_ino` là một số khác 1.
- **Commit.** Năm lần có commit đầu tiên là commit định kỳ, ở t+30.28 tới 30.70 s. Lần 5 có bốn dòng `jbd2_start_commit` liền nhau ở t+16.28 tới 16.29 s. Trace chỉ bật tracepoint writeback và `jbd2_start_commit`, nên không biết ai đã yêu cầu commit đó.
- **`commit=30`.** Tuỳ chọn nằm ở dòng `/` của `/etc/fstab`, không nằm trên dòng lệnh kernel.

Hai mốc giải thích dòng 15 s của bảng E1. Data xuống ở khoảng t+5 s, nhưng commit đầu tiên sau đó chỉ tới ở khoảng t+30 s, trừ khi có một yêu cầu commit sớm hơn như ở lần 5. Trên máy khác, mốc writeback sẽ khác, còn mốc commit theo `commit=` hay theo yêu cầu commit.

Kết luận trong phạm vi lab: với `sync=false` trên guest này, một `Put` đã trả OK chỉ sống qua OS crash khi page của nó đã được writeback và sau đó có một commit jbd2. Data đã ghi xuống đĩa vẫn mất nếu transaction chứa cỡ file chưa commit. Cửa sổ mất vì vậy gồm cả thời gian chờ writeback lẫn thời gian chờ commit, không chỉ `commit=30`. Ở E6 của mục 5.4, crash ở T=60 mất mọi `Put` trả OK sau khoảng t=5.1 s, tức gần 55 s cuối.

### 5.2. Crash giữa các bước của Open

Mục 3.4 nói thứ tự các bước của `DB::Open` giữ cho crash giữa chừng an toàn, và [storage.md mục 3.3](../storage/storage.md#33-cập-nhật-current) mô tả các bước đổi `CURRENT`. Lab P kiểm điều đó bằng crash thật. Phiên 1 ghi 100 `Put` với `sync=true`, đóng database, rồi chạy lệnh `sync` của guest. Phiên 2 mở lại với option mặc định, và một `EnvWrapper` in từng lời gọi `Env` (dòng `ev`) rồi crash tại điểm đã chọn. Wrapper không fsync gì ngoài những gì LevelDB tự gọi. Phiên 3 mở lại sau crash, vẫn qua wrapper nhưng không crash, để thấy file nào cùng tên bị ghi đè (`existed: inode ..., size ...`).

Phiên 2 đi qua các bước sau, mỗi bước kèm bộ đếm jbd2 ngay sau nó:

1. Replay log 3 thành table 5 (11448 byte) và Sync table: +1/+1.
2. Tạo log mới `000006.log`.
3. Viết `MANIFEST-000004` (85 byte) và Sync: +3/+3. Một lần Sync của MANIFEST là hai commit: `SyncDirIfManifest` fsync thư mục trước, rồi `fdatasync` file ([`util/env_posix.cc` dòng 347-361](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L347-L361)).
4. Ghi `000004.dbtmp` 16 byte và Sync (+4/+4), rồi đổi tên thành `CURRENT`. Không có fsync thư mục sau lần đổi tên.
5. Xoá `MANIFEST-000002` và `000003.log`.

Năm điểm crash là:

<div align="center">

| Điểm | Crash tại | Bước đã xong |
|:---|:---|:---|
| P1 | lời gọi `NewWritableFile(000004.dbtmp)` | MANIFEST mới đã Sync |
| P2 | lời gọi `RenameFile(000004.dbtmp, CURRENT)` | `000004.dbtmp` đã Sync |
| P3 | `RenameFile` vừa trả về | đổi tên |
| P4 | `DB::Open` vừa trả về | hai lần xoá |
| P5 | một `Put` với `sync=true` vừa trả về, sau `Open` | `fdatasync` của log |

</div>

Ba chương trình dưới đây dùng chung cho mục 5.2, 5.3, 5.4 và 6.7, mỗi mục một Output. Script phía host bắt tay `ready`/`go` với chương trình bị crash, đọc tới dòng `crash ...`, và với sysrq thì chờ `boot_id` đổi. Chương trình chính gồm wrapper, các bước dựng trạng thái đầu, các bước có crash, một parser độc lập cho MANIFEST và log, và bước mở lại. Chương trình Python là phép thử short write của mục 5.3. Mọi lần mở dùng một `Logger` in ra stdout (dòng `LOG ...`), nên thư mục database không có file `LOG`.

<details>
<summary>Code (crashpoints.sh)</summary>

```bash
#!/usr/bin/env bash
# LevelDB 1.23 crash points, each as an application crash (kill: SIGKILL of
# the process) and as an OS crash (sysrq: the guest kernel reboots through
# sysrq b, without sync or unmount). Runs on the host side because the guest
# reboots during the lab. Needs a disposable Linux VM with an ext4 root and
# sudo, crashpt (crashpt.cpp) and shortwrite.py already copied to ~/cpt in the
# guest. SSH is a command prefix that runs one shell command in the guest.
# Arguments pick the scenarios, in this order: settings p e3 e3b e4 e5 e6
#   SSH='ssh -p <port> lab@<vm>' bash crashpoints.sh settings p
# Before every crash the initial state is built in its own process and the
# guest runs sync, so that state is on disk before the step with the crash.
set -u
: "${SSH:?set SSH to a command prefix that runs a shell command in the guest}"
g() { $SSH "$@"; }
c() { g "cd cpt && sudo ./crashpt $*"; }
ind() { sed "s/^/${1:-  }/"; }

boot_id() { timeout 10 $SSH "cat /proc/sys/kernel/random/boot_id" 2>/dev/null; }

# Wait until the guest answers with a boot_id different from $1.
wait_reboot() {
  local t0=$SECONDS id
  while ((SECONDS - t0 < 300)); do
    id=$(boot_id) && [[ -n $id && $id != "$1" ]] && {
      timeout 90 $SSH "systemctl is-system-running --wait >/dev/null 2>&1"
      return 0
    }
    sleep 2
  done
  return 1
}

# crash_run <how> <crashpt arguments>: start crashpt as root, answer its
# "ready" with "go", print its lines up to "crash ...", and after sysrq wait
# for the guest to come back.
crash_run() {
  local how=$1 old line tmo pid
  shift
  old=$(boot_id)
  coproc W { exec $SSH "cd cpt && sudo ./crashpt $*" 2>&1; }
  pid=$W_PID
  exec {rfd}<&"${W[0]}" {wfd}>&"${W[1]}"
  tmo=120
  while IFS= read -r -t $tmo line <&$rfd; do
    echo "  $line"
    if [[ $line == ready ]]; then
      echo go >&$wfd
      tmo=60
    fi
    [[ $line == crash* ]] && break
  done
  [[ $line == crash* ]] || echo "  (no crash line read)"
  kill $pid 2>/dev/null
  wait $pid 2>/dev/null
  exec {rfd}<&- {wfd}>&-
  [[ $how == sysrq ]] || return 0
  if wait_reboot "$old"; then
    echo "  guest rebooted (boot_id changed)"
  else
    echo "  guest did not come back within 300 s"
  fi
}

settings() {
  echo "== guest settings"
  g "uname -r"
  g "findmnt -no SOURCE,FSTYPE,OPTIONS /"
  g "tr '\n' ' ' < /proc/fs/ext4/vda1/options; echo"
  g "sysctl vm.dirty_expire_centisecs vm.dirty_writeback_centisecs vm.dirty_background_ratio vm.dirty_ratio"
  g "echo vda write_cache: \$(cat /sys/block/vda/queue/write_cache)"
  g "echo nproc \$(nproc); free -m | grep Mem"
  g "sync"  # crashpt itself must survive the first crash
}

# init <crashpt init mode> <dir>: build the initial state, then sync.
init() {
  c "$1 $2" | ind
  g "sync" && echo "  sync (guest command) done"
}

scen_p() {
  echo "== P: DB::Open steps that change MANIFEST and CURRENT"
  local pt how d
  for pt in p1 p2 p3 p4 p5; do
    for how in kill sysrq; do
      d=p-$pt-$how
      echo "-- P $pt $how"
      init p-init $d
      crash_run $how p-crash $d $pt $how
      echo "  after the crash:"
      c "show $d" | ind "    "
      echo "  session 3:"
      c "open $d" | ind "    "
    done
  done
}

scen_e3() {
  echo "== E3: MANIFEST record half written while the DB runs"
  local how d
  for how in kill sysrq; do
    d=e3-$how
    echo "-- E3 $how"
    init e-init $d
    crash_run $how e3 $d $how
    echo "  after the crash:"
    c "show $d" | ind "    "
    g "cd cpt && sudo cp -a $d $d.a && sudo cp -a $d $d.b"
    echo "  chain A (reuse_logs=0), session 2:"
    c "open $d.a 0 0 0" | ind "    "
    echo "  chain A, session 3:"
    c "open $d.a 0 0 0" | ind "    "
    echo "  chain B (reuse_logs=1), session 2:"
    c "open $d.b 1 0 3" | ind "    "
    echo "  chain B, session 3:"
    c "open $d.b 1 0 0" | ind "    "
    c "show $d.b" | grep '^MANIFEST\|^  rec\|^  last\|^  junk\|^  open' | ind "    "
  done
}

scen_e3b() {
  echo "== E3b: a short write() on a full file system"
  echo "-- tmpfs size=64k"
  g "mkdir -p cpt/sw && sudo mount -t tmpfs -o size=64k tmpfs cpt/sw && findmnt -no FSTYPE,OPTIONS cpt/sw"
  g "cd cpt && sudo python3 shortwrite.py sw" | ind
  g "sudo umount cpt/sw"
  echo "-- ext4 on a loop device, 1 MiB image, mkfs.ext4 -m 0"
  g "cd cpt && truncate -s 1M sw.img && mkfs.ext4 -q -m 0 sw.img && sudo mount -o loop sw.img sw && findmnt -no FSTYPE,OPTIONS sw && df -B1 --output=size,used,avail sw"
  g "cd cpt && sudo python3 shortwrite.py sw" | ind
  g "cd cpt && sudo umount sw && rm -f sw.img && rmdir sw && ls"
}

scen_e4() {
  echo "== E4: table half written during a memtable flush"
  local how d
  for how in kill sysrq; do
    d=e4-$how
    echo "-- E4 $how"
    init e-init $d
    crash_run $how e4 $d $how
    echo "  after the crash:"
    c "show $d" | ind "    "
    echo "  session 2:"
    c "open $d" | ind "    "
  done
}

scen_e5() {
  echo "== E5: RepairDB, then a crash right away"
  local k how d n
  for k in i:sysrq i:kill ii:sysrq; do
    how=${k#*:}
    d=e5-${k%%:*}-$how
    echo "-- E5 (${k%%:*}) $how"
    init e5-init $d
    if [[ ${k%%:*} == i ]]; then
      g "cd cpt && sudo rm $d/CURRENT && ls $d"
      echo "  removed CURRENT"
    else
      n=$(g "cd cpt && sudo cat $d/CURRENT")
      c "flip $d/$n 10" | ind
    fi
    g "sync" && echo "  sync (guest command) done"
    crash_run $how e5-repair $d $how
    echo "  after the crash:"
    c "show $d" | ind "    "
    g "cd cpt && for s in c1 c2 c3; do sudo cp -a $d $d.\$s; done"
    echo "  copy c1:"
    c "open $d.c1 0 0" | ind "    "
    echo "  copy c2:"
    c "open $d.c2 0 1" | ind "    "
    echo "  copy c3: RepairDB again, then open"
    c "repair $d.c3" | ind "    "
    c "open $d.c3 0 0" | ind "    "
  done
}

scen_e6() {
  echo "== E6b: reuse_logs chain after a real OS crash, session 2 writes 40 x 1000 B"
  local t d v name reuse para c res
  local variants="v1:1:1 v2:1:0 v4:0:0"  # name:reuse_logs:paranoid_checks
  declare -A TAIL RES
  for t in "$@"; do
    d=e6-$t
    echo "-- E6b T=$t"
    crash_run sysrq e6 $d $t
    res=$(c "parse $d")
    echo "$res" | ind
    TAIL[$t]=$(echo "$res" | sed -n 's/^TAIL //p')
    for v in $variants; do
      IFS=: read -r name reuse para <<< "$v"
      c=$d.$name
      g "cd cpt && sudo cp -a $d $c"
      echo "  -- $name reuse_logs=$reuse paranoid_checks=$para, session 2"
      c "session $c $reuse $para 2" | ind "    "
      echo "  -- $name session 3"
      res=$(c "session $c $reuse $para 3")
      echo "$res" | grep -v '^RESULT' | ind "    "
      RES[$t:$name]=$(echo "$res" | sed -n 's/^RESULT //p')
    done
    g "cd cpt && sudo rm -rf $d $d.v1 $d.v2 $d.v4"
  done
  echo "== E6b summary: T | tail after reboot | variant: session 3 status, n present"
  for t in "$@"; do
    echo "T=$t tail: ${TAIL[$t]}"
    for v in $variants; do
      name=${v%%:*}
      IFS='|' read -r st present <<< "${RES[$t:$name]}"
      printf '  %s %s, n present %s\n' $name "$st" "$present"
    done
  done
}

for s in "$@"; do
  case $s in
    settings) settings ;;
    p) scen_p ;;
    e3) scen_e3 ;;
    e3b) scen_e3b ;;
    e4) scen_e4 ;;
    e5) scen_e5 ;;
    e6) scen_e6 ${E6_T:-45 60 75} ;;
  esac
done
```

</details>

<details>
<summary>Code (crashpt.cpp)</summary>

```cpp
// Lab: LevelDB 1.23 crash points, each one as an application crash (SIGKILL)
// and as an OS crash (guest kernel reboot through sysrq b, no sync, no
// unmount). A leveldb::EnvWrapper (crash_env) wraps Env::Default(): it traces
// MANIFEST, .ldb, .dbtmp and .log files, RenameFile and RemoveFile, prints the
// jbd2 counters after every Sync, and crashes at the chosen point.
// One binary, run inside the guest as root, one process per step:
//   crashpt p-init DIR               new DB, 100 Puts k00001..k00100 (100 B,
//                                    sync=true), clean close
//   crashpt p-crash DIR PT HOW       DB::Open with crash_env, crash at PT:
//                                    p1 NewWritableFile(<n>.dbtmp) is called,
//                                    p2 RenameFile(<n>.dbtmp, CURRENT) is
//                                    called, p3 that RenameFile returned,
//                                    p4 DB::Open returned, p5 one more Put
//                                    (k00101, sync=true) returned
//   crashpt e-init DIR               new empty DB, clean close
//   crashpt e3 DIR HOW               write_buffer_size 64 KiB, Puts k* (1000 B,
//                                    sync=true); the first MANIFEST record
//                                    after Open gets its 7 byte header and
//                                    half of its payload in one write(), crash
//   crashpt e4 DIR HOW               write_buffer_size 1 MiB, Puts k* (1000 B,
//                                    sync=true) until the memtable switch;
//                                    the first .ldb gets > 256 KiB, Flush, crash
//   crashpt e5-init DIR              new DB, write_buffer_size 100 KiB, 2000
//                                    Puts k00001..k02000 (100 B, sync=true)
//   crashpt flip FILE OFFSET         xor one byte of FILE with 0x01
//   crashpt e5-repair DIR HOW        RepairDB(DIR), files, crash
//   crashpt e6 DIR T                 one Put b000001.. (100000 B, sync=false)
//                                    every 50 ms, write_buffer_size 1 GiB,
//                                    reuse_logs, paranoid_checks; after T s
//                                    "ready", stdin, sysrq b
//   crashpt show DIR                 files (size, inode), lost/, CURRENT,
//                                    *.dbtmp, MANIFEST records and tail, logs
//   crashpt open DIR [REUSE [CREATE [PUTS]]]
//                                    DB::Open with the trace-only crash_env,
//                                    status, keys, PUTS more Puts x001.. then
//                                    a clean close, files
//   crashpt repair DIR               RepairDB(DIR), status
//   crashpt parse DIR                log tail of an e6 DB, hex dump
//   crashpt session DIR REUSE PARANOID 2|3
//                                    2: open, count b*, Put n01..n40 (1000 B),
//                                    close, offsets; 3: open, count, look up n*
// HOW is kill (SIGKILL: the process dies, the kernel keeps its page cache) or
// sysrq (needs root; the guest kernel reboots). Crash modes print "ready" and
// wait for a line on stdin before they start. The DB info log goes to stdout
// as "LOG ..." (an info_log object, so no LOG file is written).
// Build (on the host; static libleveldb.a, dynamic glibc):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     crashpt.cpp leveldb-1.23/build/libleveldb.a -o crashpt
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "db/log_format.h"
#include "db/version_edit.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "util/coding.h"
#include "util/crc32c.h"

namespace fs = std::filesystem;
using leveldb::Slice;
using leveldb::Status;

static const size_t BLOCK = leveldb::log::kBlockSize;
static const size_t HEADER = leveldb::log::kHeaderSize;

class stdout_logger : public leveldb::Logger {
 public:
  void Logv(const char* format, std::va_list ap) override {
    char buf[1024];
    std::vsnprintf(buf, sizeof(buf), format, ap);
    size_t n = std::strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == ' ')) buf[--n] = '\0';
    std::printf("  LOG %s\n", buf);
  }
};

class quiet_logger : public leveldb::Logger {
 public:
  void Logv(const char*, std::va_list) override {}
};

static stdout_logger logger;
static quiet_logger quiet;

static std::string g_dir;
static std::string g_how;
static std::string g_point = "none";
static int g_sysrq = -1;
static unsigned long g_tx0 = 0, g_rq0 = 0;
static std::atomic<bool> g_armed{false};
static std::atomic<bool> g_switched{false};
static std::atomic<bool> g_main_done{false};
static std::atomic<int> g_puts{0};

static double now_s() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

static bool ends_with(const std::string& s, const std::string& end) {
  return s.size() >= end.size() &&
         s.compare(s.size() - end.size(), end.size(), end) == 0;
}

static std::string base(const std::string& p) {
  size_t i = p.rfind('/');
  if (i == std::string::npos) return p;
  return p.substr(i + 1);
}

// Path relative to the DB directory, so lost/ files show as lost/NAME.
static std::string rel(const std::string& p) {
  if (p.compare(0, g_dir.size() + 1, g_dir + "/") == 0) {
    return p.substr(g_dir.size() + 1);
  }
  return p;
}

static long long path_size(const std::string& p) {
  struct stat st;
  if (stat(p.c_str(), &st) != 0) return -1;
  return st.st_size;
}

// cachestat(2), Linux 6.5+: dirty/writeback/cached pages of the whole file.
struct cs_range {
  unsigned long long off, len;
};
struct cs_stat {
  unsigned long long cache, dirty, writeback, evicted, recently_evicted;
};

static std::string pages(const std::string& path) {
  int fd = open(path.c_str(), O_RDONLY);
  cs_range r = {0, 0};
  cs_stat c;
  if (fd < 0) return "n/a";
  long rc = syscall(451, fd, &r, &c, 0);
  close(fd);
  if (rc != 0) return "n/a";
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%llu/%llu/%llu", c.dirty, c.writeback,
                c.cache);
  return buf;
}

// jbd2 counters of the file system holding dir: first line of
// /proc/fs/jbd2/<dev>-8/info, "N transactions (M requested), ...".
static bool jbd2(const std::string& dir, unsigned long* tx,
                 unsigned long* req) {
  struct stat st;
  char path[128], line[128], dev[64] = "";
  if (stat(dir.c_str(), &st) != 0) return false;
  std::snprintf(path, sizeof(path), "/sys/dev/block/%u:%u/uevent",
                major(st.st_dev), minor(st.st_dev));
  FILE* f = std::fopen(path, "r");
  while (f && std::fgets(line, sizeof(line), f)) {
    if (std::sscanf(line, "DEVNAME=%63s", dev) == 1) break;
  }
  if (f) std::fclose(f);
  std::snprintf(path, sizeof(path), "/proc/fs/jbd2/%s-8/info", dev);
  f = std::fopen(path, "r");
  if (!f) return false;
  int n = std::fscanf(f, "%lu transactions (%lu requested)", tx, req);
  std::fclose(f);
  return n == 2;
}

static void jbd2_base() {
  std::string d = g_dir;
  if (!fs::exists(d)) d = ".";
  jbd2(d, &g_tx0, &g_rq0);
}

// Transactions committed / commits requested since jbd2_base().
static std::string jbd2_text() {
  unsigned long tx = 0, rq = 0;
  if (!jbd2(".", &tx, &rq)) return "n/a";
  char buf[64];
  std::snprintf(buf, sizeof(buf), "+%lu/+%lu", tx - g_tx0, rq - g_rq0);
  return buf;
}

static void crash(const std::string& what, const std::string& file) {
  std::string cs;
  if (!file.empty()) cs = " cachestat(d/wb/c) " + base(file) + " " + pages(file);
  std::printf("crash %s: %s; jbd2 %s%s\n", g_how.c_str(), what.c_str(),
              jbd2_text().c_str(), cs.c_str());
  std::fflush(stdout);
  if (g_how == "kill") kill(getpid(), SIGKILL);
  if (g_sysrq < 0 || write(g_sysrq, "b", 1) != 1) {
    std::printf("error: sysrq-trigger\n");
  }
  std::fflush(stdout);
  std::_Exit(1);
}

static void prepare_crash(const std::string& how) {
  g_how = how;
  if (how == "sysrq") {
    g_sysrq = open("/proc/sysrq-trigger", O_WRONLY);
    if (g_sysrq < 0) std::printf("error: cannot open /proc/sysrq-trigger\n");
  }
  char line[16];
  std::printf("ready\n");
  std::fflush(stdout);
  if (!std::fgets(line, sizeof(line), stdin)) std::exit(1);
  jbd2_base();
}

enum file_kind { K_OTHER, K_LOG, K_MANIFEST, K_TABLE, K_TEMP };

static file_kind kind_of(const std::string& name) {
  if (ends_with(name, ".log")) return K_LOG;
  if (name.compare(0, 9, "MANIFEST-") == 0) return K_MANIFEST;
  if (ends_with(name, ".ldb")) return K_TABLE;
  if (ends_with(name, ".dbtmp")) return K_TEMP;
  return K_OTHER;
}

class traced_file : public leveldb::WritableFile {
 public:
  traced_file(leveldb::WritableFile* t, const std::string& path, file_kind k,
              bool e4_target)
      : t_(t), path_(path), name_(rel(path)), kind_(k), e4_(e4_target) {}
  ~traced_file() override { delete t_; }

  Status Append(const Slice& d) override {
    if (g_point == "e3" && kind_ == K_MANIFEST && g_armed) return e3_append(d);
    appended_ += d.size();
    if (kind_ == K_MANIFEST || kind_ == K_TEMP) {
      std::printf("  ev Append %s %zu bytes\n", name_.c_str(), d.size());
    }
    Status s = t_->Append(d);
    if (e4_ && appended_ > (256u << 10)) {
      while (!g_main_done) usleep(1000);
      Status f = t_->Flush();
      std::printf("  ev e4 %s appended %llu bytes, Flush: %s, size %lld\n",
                  name_.c_str(), (unsigned long long)appended_,
                  f.ToString().c_str(), path_size(path_));
      crash("e4: table half written", path_);
    }
    return s;
  }

  Status Close() override {
    Status s = t_->Close();
    if (kind_ != K_LOG) {
      std::printf("  ev Close %s size=%lld\n", name_.c_str(),
                  path_size(path_));
    }
    return s;
  }

  Status Flush() override { return t_->Flush(); }

  Status Sync() override {
    Status s = t_->Sync();
    if (kind_ != K_LOG) {
      std::printf("  ev Sync %s size=%lld: jbd2 %s\n", name_.c_str(),
                  path_size(path_), jbd2_text().c_str());
    }
    return s;
  }

 private:
  // log::Writer emits a physical record as Append(header), Append(payload),
  // Flush(). Pass the header and half of the payload, write them, crash.
  Status e3_append(const Slice& d) {
    if (e3_step_ == 0) {
      std::printf("  ev e3 %s size before the record %lld, header %zu bytes\n",
                  name_.c_str(), path_size(path_), d.size());
      e3_step_ = 1;
      return t_->Append(d);
    }
    size_t half = d.size() / 2;
    Status s = t_->Append(Slice(d.data(), half));
    Status f = t_->Flush();
    std::printf("  ev e3 %s payload %zu bytes, passed %zu, Flush: %s, size %lld, puts done %d\n",
                name_.c_str(), d.size(), half, f.ToString().c_str(),
                path_size(path_), g_puts.load());
    crash("e3: MANIFEST record half written", path_);
    return s;
  }

  leveldb::WritableFile* t_;
  std::string path_, name_;
  file_kind kind_;
  bool e4_;
  unsigned long long appended_ = 0;
  int e3_step_ = 0;
};

class crash_env : public leveldb::EnvWrapper {
 public:
  crash_env() : EnvWrapper(leveldb::Env::Default()) {}

  Status NewWritableFile(const std::string& f,
                         leveldb::WritableFile** r) override {
    std::string name = rel(f);
    file_kind k = kind_of(base(f));
    if (g_point == "p1" && k == K_TEMP) {
      crash("p1: NewWritableFile(" + name + ") called", "");
    }
    struct stat st;
    std::string before;
    if (stat(f.c_str(), &st) == 0) {
      before = " (existed: inode " + std::to_string(st.st_ino) + ", size " +
               std::to_string(st.st_size) + ")";
    }
    Status s = target()->NewWritableFile(f, r);
    if (!s.ok() || k == K_OTHER) return s;
    if (k == K_LOG && g_armed) g_switched = true;
    bool e4 = false;
    if (g_point == "e4" && k == K_TABLE && g_armed && !e4_taken_) {
      e4 = true;
      e4_taken_ = true;
    }
    if (stat(f.c_str(), &st) != 0) st.st_ino = 0;
    std::printf("  ev NewWritableFile %s inode %lu%s\n", name.c_str(),
                (unsigned long)st.st_ino, before.c_str());
    *r = new traced_file(*r, f, k, e4);
    return s;
  }

  Status NewAppendableFile(const std::string& f,
                           leveldb::WritableFile** r) override {
    std::printf("  ev NewAppendableFile %s size %lld\n", rel(f).c_str(),
                path_size(f));
    return target()->NewAppendableFile(f, r);
  }

  Status RenameFile(const std::string& src, const std::string& dst) override {
    bool current = base(dst) == "CURRENT";
    std::string what = "RenameFile(" + rel(src) + ", " + rel(dst) + ")";
    if (current && g_point == "p2") crash("p2: " + what + " called", "");
    Status s = target()->RenameFile(src, dst);
    std::printf("  ev %s: %s\n", what.c_str(), s.ToString().c_str());
    if (current && g_point == "p3") crash("p3: " + what + " returned", "");
    return s;
  }

  Status RemoveFile(const std::string& f) override {
    Status s = target()->RemoveFile(f);
    std::printf("  ev RemoveFile %s: %s\n", rel(f).c_str(),
                s.ToString().c_str());
    return s;
  }

 private:
  bool e4_taken_ = false;
};

static crash_env* env() {
  static crash_env* e = new crash_env;
  return e;
}

struct entry {
  std::string name;
  long long size;
  unsigned long ino;
};

static std::vector<entry> list_dir(const std::string& dir) {
  std::vector<entry> out;
  if (!fs::is_directory(dir)) return out;
  for (const auto& e : fs::directory_iterator(dir)) {
    struct stat st;
    std::string p = e.path().string();
    if (stat(p.c_str(), &st) != 0) continue;
    out.push_back({e.path().filename().string(), (long long)st.st_size,
                   (unsigned long)st.st_ino});
  }
  std::sort(out.begin(), out.end(),
            [](const entry& a, const entry& b) { return a.name < b.name; });
  return out;
}

static void print_files(const std::string& dir, const char* label) {
  std::printf("%s", label);
  for (const entry& e : list_dir(dir)) {
    if (e.name == "lost") continue;
    std::printf(" %s=%lld#%lu", e.name.c_str(), e.size, e.ino);
  }
  std::printf("\n");
  if (fs::is_directory(dir + "/lost")) {
    std::printf("  lost/");
    for (const entry& e : list_dir(dir + "/lost")) {
      std::printf(" %s=%lld", e.name.c_str(), e.size);
    }
    std::printf("\n");
  }
}

static std::string read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

static std::string escape(const std::string& s) {
  std::string r;
  for (unsigned char c : s) {
    if (c == '\n') {
      r += "\\n";
    } else if (c < 32 || c > 126) {
      char buf[8];
      std::snprintf(buf, sizeof(buf), "\\x%02x", c);
      r += buf;
    } else {
      r += static_cast<char>(c);
    }
  }
  return r;
}

static const char* type_name(unsigned t) {
  switch (t) {
    case leveldb::log::kFullType:
      return "FULL";
    case leveldb::log::kFirstType:
      return "FIRST";
    case leveldb::log::kMiddleType:
      return "MIDDLE";
    case leveldb::log::kLastType:
      return "LAST";
    default:
      return "?";
  }
}

// Why the bytes at pos are not a valid physical record ("" if valid).
static std::string invalid_reason(const std::string& d, size_t pos,
                                  size_t block_end) {
  if (pos + HEADER > d.size()) {
    return "header cut by EOF (" + std::to_string(d.size() - pos) + " of 7)";
  }
  const unsigned char* h = reinterpret_cast<const unsigned char*>(&d[pos]);
  unsigned len = h[4] | (h[5] << 8);
  unsigned type = h[6];
  if (type == 0 && len == 0) return "zero header (type 0, length 0)";
  if (type < 1 || type > 4) return "bad type " + std::to_string(type);
  if (pos + HEADER + len > block_end) {
    return "length " + std::to_string(len) + " past block end";
  }
  if (pos + HEADER + len > d.size()) {
    return std::string(type_name(type)) + " payload cut by EOF (" +
           std::to_string(d.size() - pos - HEADER) + " of " +
           std::to_string(len) + ")";
  }
  uint32_t want = leveldb::crc32c::Unmask(leveldb::DecodeFixed32(&d[pos]));
  uint32_t got = leveldb::crc32c::Value(&d[pos + 6], 1 + len);
  if (want != got) return "checksum mismatch, length " + std::to_string(len);
  return "";
}

// Independent parse of a log-format file (log or MANIFEST).
struct scan_result {
  std::string data;
  std::vector<std::pair<size_t, std::string>> records;  // offset, payload
  size_t n_type[5] = {0, 0, 0, 0, 0};
  size_t rec_end = 0;   // end of the last complete logical record
  size_t phys_end = 0;  // end of the last good physical record
  bool in_frag = false;
  size_t frag_start = 0;
  std::string frag;  // types of the open logical record
  std::vector<std::string> notes;
  std::string last_why;  // reason of the last junk run
};

static scan_result scan_log(const std::string& path) {
  scan_result r;
  r.data = read_file(path);
  const std::string& d = r.data;
  std::string payload;
  size_t pos = 0;
  while (pos < d.size()) {
    size_t block_end = (pos / BLOCK + 1) * BLOCK;
    if (block_end - pos < HEADER) {
      size_t limit = std::min(block_end, d.size());
      bool zero = std::all_of(d.begin() + pos, d.begin() + limit,
                              [](char c) { return c == 0; });
      if (!zero) r.notes.push_back("non-zero trailer at " + std::to_string(pos));
      pos = limit;
      if (!r.in_frag) r.rec_end = pos;
      r.phys_end = pos;
      continue;
    }
    std::string why = invalid_reason(d, pos, block_end);
    if (!why.empty()) {
      size_t start = pos;
      size_t limit = std::min(block_end, d.size());
      bool zero = true;
      while (pos < limit) {
        if (pos > start && invalid_reason(d, pos, block_end).empty()) break;
        if (d[pos] != 0) zero = false;
        pos++;
      }
      r.last_why = why;
      r.notes.push_back("junk at " + std::to_string(start) + ": " +
                        std::to_string(pos - start) + " bytes" +
                        (zero ? ", all zero" : ", not all zero") + " (" + why +
                        ")");
      continue;
    }
    const unsigned char* h = reinterpret_cast<const unsigned char*>(&d[pos]);
    unsigned len = h[4] | (h[5] << 8);
    unsigned type = h[6];
    r.n_type[type]++;
    if (type == leveldb::log::kFullType || type == leveldb::log::kFirstType) {
      if (r.in_frag) {
        r.notes.push_back("logical record from " +
                          std::to_string(r.frag_start) + " (" + r.frag +
                          ") never ended");
      }
      r.in_frag = type == leveldb::log::kFirstType;
      r.frag_start = pos;
      r.frag = type_name(type);
      payload.assign(d, pos + HEADER, len);
    } else if (!r.in_frag) {
      r.notes.push_back(std::string(type_name(type)) + " without FIRST at " +
                        std::to_string(pos));
    } else {
      r.frag += std::string(" ") + type_name(type);
      payload.append(d, pos + HEADER, len);
      if (type == leveldb::log::kLastType) r.in_frag = false;
    }
    pos += HEADER + len;
    r.phys_end = pos;
    if (!r.in_frag) {
      r.records.push_back({r.frag_start, payload});
      r.rec_end = pos;
    }
  }
  return r;
}

static void print_tail(const scan_result& r, const char* indent) {
  for (const std::string& s : r.notes) std::printf("%s%s\n", indent, s.c_str());
  if (r.in_frag) {
    std::printf("%sopen logical record at %zu: %s, %zu bytes, no LAST\n",
                indent, r.frag_start, r.frag.c_str(),
                r.phys_end - r.frag_start);
  }
  size_t tail = r.data.size() - r.phys_end;
  bool zero = std::all_of(r.data.begin() + r.phys_end, r.data.end(),
                          [](char c) { return c == 0; });
  std::string zero_text;
  if (tail > 0) zero_text = zero ? ", all zero" : ", not all zero";
  std::printf("%slast complete record ends at %zu, last good physical record at %zu, then %zu bytes%s\n",
              indent, r.rec_end, r.phys_end, tail, zero_text.c_str());
}

// VersionEdit::DebugString on one line.
static std::string edit_text(const std::string& payload) {
  leveldb::VersionEdit e;
  Status s = e.DecodeFrom(payload);
  if (!s.ok()) return "decode error: " + s.ToString();
  std::string t = e.DebugString();
  std::string out;
  size_t i = t.find('{');
  t = t.substr(i + 1);
  for (size_t p = 0; p < t.size(); p++) {
    if (t[p] == '\n') {
      while (p + 1 < t.size() && t[p + 1] == ' ') p++;
      if (!out.empty() && p + 1 < t.size() && t[p + 1] != '}') out += "; ";
    } else if (t[p] != '}') {
      out += t[p];
    }
  }
  return out;
}

static void show_manifest(const std::string& path) {
  scan_result r = scan_log(path);
  std::printf("%s size=%zu\n", rel(path).c_str(), r.data.size());
  for (size_t i = 0; i < r.records.size(); i++) {
    std::printf("  rec @%zu len %zu: %s\n", r.records[i].first,
                r.records[i].second.size(),
                edit_text(r.records[i].second).c_str());
  }
  print_tail(r, "  ");
}

static void show_log(const std::string& path) {
  scan_result r = scan_log(path);
  unsigned long long keys = 0, first = 0, last = 0;
  for (const auto& rec : r.records) {
    if (rec.second.size() < 12) continue;
    uint64_t seq = leveldb::DecodeFixed64(rec.second.data());
    uint32_t n = leveldb::DecodeFixed32(rec.second.data() + 8);
    if (keys == 0) first = seq;
    keys += n;
    last = seq + n - 1;
  }
  std::printf("%s size=%zu batches %zu keys %llu seq %llu..%llu\n",
              rel(path).c_str(), r.data.size(), r.records.size(), keys, first,
              last);
  print_tail(r, "  ");
}

static int mode_show(const std::string& dir) {
  print_files(dir, "files");
  std::vector<entry> files = list_dir(dir);
  for (const entry& e : files) {
    if (e.name == "CURRENT" || ends_with(e.name, ".dbtmp")) {
      std::printf("%s: \"%s\"\n", e.name.c_str(),
                  escape(read_file(dir + "/" + e.name)).c_str());
    }
  }
  for (const entry& e : files) {
    if (kind_of(e.name) == K_MANIFEST) show_manifest(dir + "/" + e.name);
  }
  for (const entry& e : list_dir(dir + "/lost")) {
    if (kind_of(e.name) == K_MANIFEST) show_manifest(dir + "/lost/" + e.name);
  }
  for (const entry& e : files) {
    if (kind_of(e.name) == K_LOG) show_log(dir + "/" + e.name);
  }
  return 0;
}

static leveldb::Options base_options(bool quiet_log) {
  leveldb::Options o;
  o.compression = leveldb::kNoCompression;
  o.info_log = &logger;
  if (quiet_log) o.info_log = &quiet;
  return o;
}

static leveldb::DB* open_or_die(const leveldb::Options& o,
                                const std::string& dir) {
  leveldb::DB* db = nullptr;
  Status s = leveldb::DB::Open(o, dir, &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    std::exit(1);
  }
  return db;
}

static std::string key_of(char prefix, int i) {
  char key[16];
  std::snprintf(key, sizeof(key), "%c%05d", prefix, i);
  return key;
}

static bool put_sync(leveldb::DB* db, const std::string& k, size_t len) {
  leveldb::WriteOptions w;
  w.sync = true;
  return db->Put(w, k, std::string(len, 'v')).ok();
}

static std::string count_text(leveldb::DB* db) {
  std::map<char, int> by;
  int n = 0;
  std::string first = "-", last = "-";
  leveldb::Iterator* it = db->NewIterator(leveldb::ReadOptions());
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    std::string k = it->key().ToString();
    if (n == 0) first = k;
    last = k;
    n++;
    by[k.empty() ? '?' : k[0]]++;
  }
  delete it;
  std::string out = "keys " + std::to_string(n);
  for (const auto& p : by) {
    out += std::string(" ") + p.first + "*=" + std::to_string(p.second);
  }
  return out + ", first " + first + ", last " + last;
}

static int mode_p_init(const std::string& dir) {
  leveldb::Options o = base_options(true);
  o.create_if_missing = true;
  leveldb::DB* db = open_or_die(o, dir);
  int ok = 0;
  for (int i = 1; i <= 100; i++) ok += put_sync(db, key_of('k', i), 100);
  delete db;
  std::printf("init: 100 Puts sync=true, %d OK, closed\n", ok);
  print_files(dir, "files");
  return 0;
}

static int mode_p_crash(const std::string& dir, const std::string& point,
                        const std::string& how) {
  g_point = point;
  prepare_crash(how);
  leveldb::Options o = base_options(false);
  o.env = env();
  leveldb::DB* db = nullptr;
  Status s = leveldb::DB::Open(o, dir, &db);
  std::printf("  DB::Open returned: %s\n", s.ToString().c_str());
  if (!s.ok()) return 1;
  if (point == "p4") crash("p4: DB::Open returned", "");
  bool ok = put_sync(db, key_of('k', 101), 100);
  std::printf("  Put k00101 sync=true: %s\n", ok ? "OK" : "error");
  crash("p5: Put returned", "");
  return 1;
}

static int mode_e_init(const std::string& dir) {
  leveldb::Options o = base_options(true);
  o.create_if_missing = true;
  leveldb::DB* db = open_or_die(o, dir);
  delete db;
  std::printf("init: new empty DB, closed\n");
  print_files(dir, "files");
  return 0;
}

static int mode_e3(const std::string& dir, const std::string& how) {
  g_point = "e3";
  prepare_crash(how);
  leveldb::Options o = base_options(false);
  o.env = env();
  o.write_buffer_size = 64 << 10;
  o.reuse_logs = false;
  leveldb::DB* db = open_or_die(o, dir);
  print_files(dir, "  after Open:");
  g_armed = true;
  for (int i = 1; i <= 200; i++) {
    if (!put_sync(db, key_of('k', i), 1000)) break;
    g_puts = i;
  }
  std::printf("  200 Puts done, no crash yet\n");
  for (;;) pause();
}

static int mode_e4(const std::string& dir, const std::string& how) {
  g_point = "e4";
  prepare_crash(how);
  leveldb::Options o = base_options(false);
  o.env = env();
  o.write_buffer_size = 1 << 20;
  leveldb::DB* db = open_or_die(o, dir);
  print_files(dir, "  after Open:");
  g_armed = true;
  int i = 0;
  while (!g_switched && i < 5000) {
    i++;
    if (!put_sync(db, key_of('k', i), 1000)) break;
  }
  std::printf("  puts done %d (sync=true); the memtable switched during Put %d\n",
              i, i);
  for (const entry& e : list_dir(dir)) {
    if (kind_of(e.name) == K_LOG) {
      std::printf("  log %s size=%lld\n", e.name.c_str(), e.size);
    }
  }
  std::fflush(stdout);
  g_main_done = true;
  for (;;) pause();
}

static int mode_e5_init(const std::string& dir) {
  leveldb::Options o = base_options(true);
  o.create_if_missing = true;
  o.write_buffer_size = 100 << 10;
  leveldb::DB* db = open_or_die(o, dir);
  int ok = 0;
  for (int i = 1; i <= 2000; i++) ok += put_sync(db, key_of('k', i), 100);
  delete db;
  std::printf("init: 2000 Puts sync=true, %d OK, closed\n", ok);
  print_files(dir, "files");
  return 0;
}

static int mode_flip(const std::string& file, long off) {
  std::fstream f(file, std::ios::in | std::ios::out | std::ios::binary);
  char c = 0;
  f.seekg(off);
  f.read(&c, 1);
  char n = static_cast<char>(c ^ 1);
  f.seekp(off);
  f.write(&n, 1);
  std::printf("flip %s offset %ld: 0x%02x -> 0x%02x\n", rel(file).c_str(), off,
              static_cast<unsigned char>(c), static_cast<unsigned char>(n));
  return f.good() ? 0 : 1;
}

static int mode_e5_repair(const std::string& dir, const std::string& how) {
  prepare_crash(how);
  leveldb::Options o = base_options(false);
  o.env = env();
  Status s = leveldb::RepairDB(dir, o);
  std::printf("  RepairDB: %s\n", s.ToString().c_str());
  print_files(dir, "  files");
  crash("RepairDB returned", "");
  return 1;
}

static int mode_open(const std::string& dir, bool reuse, bool create,
                     int puts) {
  std::printf("open reuse_logs=%d create_if_missing=%d\n", reuse, create);
  leveldb::Options o = base_options(false);
  o.env = env();
  o.reuse_logs = reuse;
  o.create_if_missing = create;
  leveldb::DB* db = nullptr;
  Status s = leveldb::DB::Open(o, dir, &db);
  std::printf("  status: %s\n", s.ToString().c_str());
  if (s.ok()) {
    std::printf("  %s\n", count_text(db).c_str());
    for (int i = 1; i <= puts; i++) {
      std::string k = key_of('x', i);
      std::printf("  put %s sync=true: %s\n", k.c_str(),
                  put_sync(db, k, 100) ? "OK" : "error");
    }
    delete db;
    std::printf("  closed\n");
  }
  print_files(dir, "  files");
  return 0;
}

static int mode_repair(const std::string& dir) {
  leveldb::Options o = base_options(false);
  o.env = env();
  Status s = leveldb::RepairDB(dir, o);
  std::printf("  RepairDB: %s\n", s.ToString().c_str());
  print_files(dir, "  files");
  return 0;
}

static std::string find_log(const std::string& dir) {
  std::string found;
  for (const entry& e : list_dir(dir)) {
    if (kind_of(e.name) == K_LOG) found = e.name;
  }
  return found;
}

static int mode_e6(const std::string& dir, double t_end) {
  g_how = "sysrq";
  g_sysrq = open("/proc/sysrq-trigger", O_WRONLY);
  leveldb::Options o = base_options(true);
  o.create_if_missing = true;
  o.write_buffer_size = 1 << 30;
  o.reuse_logs = true;
  o.paranoid_checks = true;
  leveldb::DB* db = open_or_die(o, dir);
  g_dir = dir;
  jbd2_base();
  std::string log = dir + "/" + find_log(dir);
  double t0 = now_s();
  double t_last = t0;
  int batches = 0;
  int line = 1;
  while (now_s() - t0 < t_end) {
    double next = t0 + batches * 0.05;
    while (now_s() < next) usleep(1000);
    char key[16];
    std::snprintf(key, sizeof(key), "b%06d", batches + 1);
    std::string v(100000, static_cast<char>('a' + (batches + 1) % 26));
    if (!db->Put(leveldb::WriteOptions(), key, v).ok()) break;
    batches++;
    t_last = now_s();
    if (t_last - t0 >= line * 5.0) {
      std::printf("t=%.1fs batches=%d %s size=%lld pages=%s jbd2 %s\n",
                  t_last - t0, batches, base(log).c_str(), path_size(log),
                  pages(log).c_str(), jbd2_text().c_str());
      line++;
    }
  }
  std::printf("end t=%.1fs batches=%d last=b%06d %s size=%lld pages=%s jbd2 %s\n",
              t_last - t0, batches, batches, base(log).c_str(), path_size(log),
              pages(log).c_str(), jbd2_text().c_str());
  char buf[16];
  std::printf("ready\n");
  std::fflush(stdout);
  if (!std::fgets(buf, sizeof(buf), stdin)) std::exit(1);
  char what[64];
  std::snprintf(what, sizeof(what), "%.1f ms after the last Put",
                (now_s() - t_last) * 1e3);
  crash(what, "");
  return 1;
}

static int mode_parse(const std::string& dir) {
  print_files(dir, "files");
  std::string name = find_log(dir);
  if (name.empty()) {
    std::printf("no log file\nTAIL no log\n");
    return 0;
  }
  scan_result r = scan_log(dir + "/" + name);
  const std::string& d = r.data;
  std::printf("log %s size=%zu mod4096=%zu mod32768=%zu\n", name.c_str(),
              d.size(), d.size() % 4096, d.size() % BLOCK);
  std::printf("  physical ok: FULL %zu FIRST %zu MIDDLE %zu LAST %zu | batches %zu end at %zu\n",
              r.n_type[1], r.n_type[2], r.n_type[3], r.n_type[4],
              r.records.size(), r.rec_end);
  print_tail(r, "  ");
  std::string tail;
  if (r.in_frag) tail = "open " + r.frag;
  if (!r.last_why.empty()) {
    if (!tail.empty()) tail += " + ";
    tail += r.last_why;
  }
  if (tail.empty() && r.notes.empty() && r.phys_end == d.size()) {
    tail = "clean, ends after a batch";
  } else if (tail.empty()) {
    tail = "damaged";
  }
  size_t from = d.size() > 48 ? d.size() - 48 : 0;
  for (size_t row = from; row < d.size(); row += 16) {
    std::printf("  %08zx ", row);
    for (size_t i = row; i < std::min(row + 16, d.size()); i++) {
      std::printf(" %02x", static_cast<unsigned char>(d[i]));
    }
    std::printf("\n");
  }
  std::printf("TAIL %s\n", tail.c_str());
  return 0;
}

static int count_prefix(leveldb::DB* db, char prefix, std::string* max_key) {
  leveldb::Iterator* it = db->NewIterator(leveldb::ReadOptions());
  int n = 0;
  *max_key = "-";
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    std::string k = it->key().ToString();
    if (!k.empty() && k[0] == prefix) {
      n++;
      *max_key = k;
    }
  }
  delete it;
  return n;
}

static std::string where(long long off) {
  char buf[96];
  std::snprintf(buf, sizeof(buf), "%lld (block %lld + %lld)", off,
                off / (long long)BLOCK, off % (long long)BLOCK);
  return buf;
}

static int mode_session(const std::string& dir, bool reuse, bool paranoid,
                        int phase) {
  leveldb::Options o = base_options(false);
  o.write_buffer_size = 1 << 30;
  o.reuse_logs = reuse;
  o.paranoid_checks = paranoid;
  leveldb::DB* db = nullptr;
  Status s = leveldb::DB::Open(o, dir, &db);
  std::printf("  status: %s\n", s.ToString().c_str());
  if (!s.ok()) {
    std::printf("RESULT %s|-\n", s.ToString().c_str());
    return 0;
  }
  std::string max_key;
  int n = count_prefix(db, 'b', &max_key);
  std::printf("  batches b*: %d, largest %s\n", n, max_key.c_str());
  char key[8];
  if (phase == 2) {
    std::string log = dir + "/" + find_log(dir);
    long long start0 = path_size(log);
    std::printf("  log %s size before the n Puts: %s\n", base(log).c_str(),
                where(start0).c_str());
    int bad = 0;
    std::string cross;
    long long first_end = 0, last_start = 0;
    for (int i = 1; i <= 40; i++) {
      std::snprintf(key, sizeof(key), "n%02d", i);
      long long a = path_size(log);
      if (!db->Put(leveldb::WriteOptions(), key, std::string(1000, 'n')).ok()) {
        bad++;
      }
      long long b = path_size(log);
      if (i == 1) first_end = b;
      if (i == 40) last_start = a;
      if (a / (long long)BLOCK != (b - 1) / (long long)BLOCK) {
        cross += std::string(" ") + key + " " + std::to_string(a) + ".." +
                 std::to_string(b);
      }
    }
    std::printf("  40 Puts n01..n40 (1000 B, sync=false), errors %d\n", bad);
    std::printf("  n01 %s .. %lld; n40 %s .. %lld\n", where(start0).c_str(),
                first_end, where(last_start).c_str(), path_size(log));
    if (cross.empty()) cross = " none";
    std::printf("  n records crossing a block boundary:%s\n", cross.c_str());
    delete db;
    std::printf("  closed; %s size=%s\n", base(log).c_str(),
                where(path_size(log)).c_str());
    return 0;
  }
  std::string present;
  int run_start = 0, prev = 0, count = 0;
  for (int i = 1; i <= 41; i++) {
    std::string v;
    bool have = false;
    if (i <= 40) {
      std::snprintf(key, sizeof(key), "n%02d", i);
      have = db->Get(leveldb::ReadOptions(), key, &v).ok();
    }
    if (have) {
      count++;
      if (run_start == 0) run_start = i;
      prev = i;
    } else if (run_start != 0) {
      char buf[32];
      if (run_start == prev) {
        std::snprintf(buf, sizeof(buf), " n%02d", run_start);
      } else {
        std::snprintf(buf, sizeof(buf), " n%02d-n%02d", run_start, prev);
      }
      present += buf;
      run_start = 0;
    }
  }
  if (present.empty()) present = " none";
  std::printf("  n present (%d of 40):%s\n", count, present.c_str());
  std::printf("RESULT OK|%d:%s\n", count, present.c_str());
  delete db;
  return 0;
}

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  std::string mode = argc > 1 ? argv[1] : "";
  if (argc > 2) g_dir = argv[2];
  if (g_dir.size() > 1 && g_dir.back() == '/') g_dir.pop_back();
  jbd2_base();
  if (mode == "p-init" && argc == 3) return mode_p_init(g_dir);
  if (mode == "p-crash" && argc == 5) {
    return mode_p_crash(g_dir, argv[3], argv[4]);
  }
  if (mode == "e-init" && argc == 3) return mode_e_init(g_dir);
  if (mode == "e3" && argc == 4) return mode_e3(g_dir, argv[3]);
  if (mode == "e4" && argc == 4) return mode_e4(g_dir, argv[3]);
  if (mode == "e5-init" && argc == 3) return mode_e5_init(g_dir);
  if (mode == "flip" && argc == 4) {
    g_dir = ".";
    return mode_flip(argv[2], std::atol(argv[3]));
  }
  if (mode == "e5-repair" && argc == 4) return mode_e5_repair(g_dir, argv[3]);
  if (mode == "e6" && argc == 4) return mode_e6(g_dir, std::atof(argv[3]));
  if (mode == "show" && argc == 3) return mode_show(g_dir);
  if (mode == "open" && argc >= 3 && argc <= 6) {
    bool reuse = argc > 3 && std::atoi(argv[3]) != 0;
    bool create = argc > 4 && std::atoi(argv[4]) != 0;
    int puts = 0;
    if (argc > 5) puts = std::atoi(argv[5]);
    return mode_open(g_dir, reuse, create, puts);
  }
  if (mode == "repair" && argc == 3) return mode_repair(g_dir);
  if (mode == "parse" && argc == 3) return mode_parse(g_dir);
  if (mode == "session" && argc == 6) {
    return mode_session(g_dir, std::atoi(argv[3]) != 0,
                        std::atoi(argv[4]) != 0, std::atoi(argv[5]));
  }
  std::fprintf(stderr, "usage: see the comment at the top\n");
  return 2;
}
```

</details>

<details>
<summary>Code (shortwrite.py)</summary>

```python
#!/usr/bin/env python3
# Short write on Linux: on a nearly full file system, write() returns fewer
# bytes than asked (no error), and only the next write() fails with ENOSPC.
# File b gets 5000 bytes (not a multiple of 4096), file a fills the rest of
# the file system with 4096-byte writes, then one write() of 10000 bytes goes
# to b. Run as root in a scratch mount point (tmpfs or a small ext4):
#   sudo python3 shortwrite.py DIR
import errno
import os
import sys

d = sys.argv[1]
b = os.open(os.path.join(d, "b"), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
print("b: write(5000) ->", os.write(b, b"b" * 5000))
a = os.open(os.path.join(d, "a"), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
short = 0
while True:
    try:
        n = os.write(a, b"a" * 4096)
    except OSError as e:
        print("a: filled with", os.fstat(a).st_size, "bytes, then", errno.errorcode[e.errno])
        break
    if n < 4096:
        short += 1
print("a: short writes while filling:", short)
try:
    n = os.write(b, b"c" * 10000)
    print("b: write(10000) ->", n, "; size now", os.fstat(b).st_size)
except OSError as e:
    print("b: write(10000) ->", errno.errorcode[e.errno])
try:
    n = os.write(b, b"c" * 10000)
    print("b: write(10000) again ->", n)
except OSError as e:
    print("b: write(10000) again ->", errno.errorcode[e.errno], "(" + os.strerror(e.errno) + ")")
print("b: size", os.fstat(b).st_size)
os.close(a)
os.close(b)
os.unlink(os.path.join(d, "a"))
os.unlink(os.path.join(d, "b"))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include crashpt.cpp leveldb-1.23/build/libleveldb.a -o crashpt
ssh -p <port> lab@<vm> mkdir -p cpt && scp -P <port> crashpt shortwrite.py lab@<vm>:cpt/
SSH='ssh -p <port> lab@<vm>' bash crashpoints.sh settings p
# -> == guest settings
# -> 6.8.0-147-generic
# -> /dev/vda1 ext4   rw,relatime,discard,errors=remount-ro,commit=30
# -> rw bsddf nogrpid block_validity dioread_nolock discard delalloc nowarn_on_error journal_checksum barrier auto_da_alloc user_xattr acl noquota resuid=0 resgid=0 errors=remount-ro commit=30 min_batch_time=0 max_batch_time=15000 stripe=0 data=ordered inode_readahead_blks=32 init_itable=10 max_dir_size_kb=0 
# -> vm.dirty_expire_centisecs = 3000
# -> vm.dirty_writeback_centisecs = 500
# -> vm.dirty_background_ratio = 10
# -> vm.dirty_ratio = 20
# -> vda write_cache: write back
# -> nproc 2
# -> Mem:            1967         262        1370           0         483        1705
# -> == P: DB::Open steps that change MANIFEST and CURRENT
# -> -- P p1 kill
# ->   init: 100 Puts sync=true, 100 OK, closed
# ->   files 000003.log=12800#262251 CURRENT=16#262253 LOCK=0#262248 MANIFEST-000002=50#262252
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     ev NewWritableFile 000005.ldb inode 262249
# ->     ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->     ev Close 000005.ldb size=11448
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     ev NewWritableFile 000006.log inode 262250
# ->     ev NewWritableFile MANIFEST-000004 inode 262254
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 43 bytes
# ->     ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->   crash kill: p1: NewWritableFile(000004.dbtmp) called; jbd2 +3/+3
# ->   after the crash:
# ->     files 000003.log=12800#262251 000005.ldb=11448#262249 000006.log=0#262250 CURRENT=16#262253 LOCK=0#262248 MANIFEST-000002=50#262252 MANIFEST-000004=85#262254
# ->     CURRENT: "MANIFEST-000002\n"
# ->     MANIFEST-000002 size=50
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 3; PrevLogNumber: 0; NextFile: 4; LastSeq: 0
# ->       last complete record ends at 50, last good physical record at 50, then 0 bytes
# ->     MANIFEST-000004 size=85
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 43: LogNumber: 6; PrevLogNumber: 0; NextFile: 7; LastSeq: 100; AddFile: 0 5 11448 'k00001' @ 1 : 1 .. 'k00100' @ 100 : 1
# ->       last complete record ends at 85, last good physical record at 85, then 0 bytes
# ->     000003.log size=12800 batches 100 keys 100 seq 1..100
# ->       last complete record ends at 12800, last good physical record at 12800, then 0 bytes
# ->     000006.log size=0 batches 0 keys 0 seq 0..0
# ->       last complete record ends at 0, last good physical record at 0, then 0 bytes
# ->   session 3:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #5: started
# ->       ev NewWritableFile 000005.ldb inode 262249 (existed: inode 262249, size 11448)
# ->       ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->       ev Close 000005.ldb size=11448
# ->       LOG Level-0 table #5: 11448 bytes OK
# ->       LOG Recovering log #6
# ->       ev NewWritableFile 000007.log inode 262255
# ->       ev NewWritableFile MANIFEST-000004 inode 262254 (existed: inode 262254, size 85)
# ->       ev Append MANIFEST-000004 7 bytes
# ->       ev Append MANIFEST-000004 28 bytes
# ->       ev Append MANIFEST-000004 7 bytes
# ->       ev Append MANIFEST-000004 43 bytes
# ->       ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->       ev NewWritableFile 000004.dbtmp inode 262256
# ->       ev Append 000004.dbtmp 16 bytes
# ->       ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->       ev Close 000004.dbtmp size=16
# ->       ev RenameFile(000004.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #2
# ->       LOG Delete type=0 #3
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000002: OK
# ->       ev RemoveFile 000003.log: OK
# ->       status: OK
# ->       keys 100 k*=100, first k00001, last k00100
# ->       closed
# ->       files 000005.ldb=11448#262249 000007.log=0#262255 CURRENT=16#262256 LOCK=0#262248 MANIFEST-000004=85#262254
# -> -- P p1 sysrq
# ->   init: 100 Puts sync=true, 100 OK, closed
# ->   files 000003.log=12800#262257 CURRENT=16#262259 LOCK=0#262251 MANIFEST-000002=50#262258
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     ev NewWritableFile 000005.ldb inode 262252
# ->     ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->     ev Close 000005.ldb size=11448
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     ev NewWritableFile 000006.log inode 262253
# ->     ev NewWritableFile MANIFEST-000004 inode 262260
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 43 bytes
# ->     ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->   crash sysrq: p1: NewWritableFile(000004.dbtmp) called; jbd2 +3/+3
# ->   guest rebooted (boot_id changed)
# ->   after the crash:
# ->     files 000003.log=12800#262257 000005.ldb=11448#262252 000006.log=0#262253 CURRENT=16#262259 LOCK=0#262251 MANIFEST-000002=50#262258 MANIFEST-000004=85#262260
# ->     CURRENT: "MANIFEST-000002\n"
# ->     MANIFEST-000002 size=50
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 3; PrevLogNumber: 0; NextFile: 4; LastSeq: 0
# ->       last complete record ends at 50, last good physical record at 50, then 0 bytes
# ->     MANIFEST-000004 size=85
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 43: LogNumber: 6; PrevLogNumber: 0; NextFile: 7; LastSeq: 100; AddFile: 0 5 11448 'k00001' @ 1 : 1 .. 'k00100' @ 100 : 1
# ->       last complete record ends at 85, last good physical record at 85, then 0 bytes
# ->     000003.log size=12800 batches 100 keys 100 seq 1..100
# ->       last complete record ends at 12800, last good physical record at 12800, then 0 bytes
# ->     000006.log size=0 batches 0 keys 0 seq 0..0
# ->       last complete record ends at 0, last good physical record at 0, then 0 bytes
# ->   session 3:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #5: started
# ->       ev NewWritableFile 000005.ldb inode 262252 (existed: inode 262252, size 11448)
# ->       ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->       ev Close 000005.ldb size=11448
# ->       LOG Level-0 table #5: 11448 bytes OK
# ->       LOG Recovering log #6
# ->       ev NewWritableFile 000007.log inode 262261
# ->       ev NewWritableFile MANIFEST-000004 inode 262260 (existed: inode 262260, size 85)
# ->       ev Append MANIFEST-000004 7 bytes
# ->       ev Append MANIFEST-000004 28 bytes
# ->       ev Append MANIFEST-000004 7 bytes
# ->       ev Append MANIFEST-000004 43 bytes
# ->       ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->       ev NewWritableFile 000004.dbtmp inode 262262
# ->       ev Append 000004.dbtmp 16 bytes
# ->       ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->       ev Close 000004.dbtmp size=16
# ->       ev RenameFile(000004.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #2
# ->       LOG Delete type=0 #3
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000002: OK
# ->       ev RemoveFile 000003.log: OK
# ->       status: OK
# ->       keys 100 k*=100, first k00001, last k00100
# ->       closed
# ->       files 000005.ldb=11448#262252 000007.log=0#262261 CURRENT=16#262262 LOCK=0#262251 MANIFEST-000004=85#262260
# -> -- P p2 kill
# ->   init: 100 Puts sync=true, 100 OK, closed
# ->   files 000003.log=12800#262263 CURRENT=16#262265 LOCK=0#262257 MANIFEST-000002=50#262264
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     ev NewWritableFile 000005.ldb inode 262258
# ->     ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->     ev Close 000005.ldb size=11448
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     ev NewWritableFile 000006.log inode 262259
# ->     ev NewWritableFile MANIFEST-000004 inode 262266
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 43 bytes
# ->     ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->     ev NewWritableFile 000004.dbtmp inode 262267
# ->     ev Append 000004.dbtmp 16 bytes
# ->     ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->     ev Close 000004.dbtmp size=16
# ->   crash kill: p2: RenameFile(000004.dbtmp, CURRENT) called; jbd2 +4/+4
# ->   after the crash:
# ->     files 000003.log=12800#262263 000004.dbtmp=16#262267 000005.ldb=11448#262258 000006.log=0#262259 CURRENT=16#262265 LOCK=0#262257 MANIFEST-000002=50#262264 MANIFEST-000004=85#262266
# ->     000004.dbtmp: "MANIFEST-000004\n"
# ->     CURRENT: "MANIFEST-000002\n"
# ->     MANIFEST-000002 size=50
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 3; PrevLogNumber: 0; NextFile: 4; LastSeq: 0
# ->       last complete record ends at 50, last good physical record at 50, then 0 bytes
# ->     MANIFEST-000004 size=85
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 43: LogNumber: 6; PrevLogNumber: 0; NextFile: 7; LastSeq: 100; AddFile: 0 5 11448 'k00001' @ 1 : 1 .. 'k00100' @ 100 : 1
# ->       last complete record ends at 85, last good physical record at 85, then 0 bytes
# ->     000003.log size=12800 batches 100 keys 100 seq 1..100
# ->       last complete record ends at 12800, last good physical record at 12800, then 0 bytes
# ->     000006.log size=0 batches 0 keys 0 seq 0..0
# ->       last complete record ends at 0, last good physical record at 0, then 0 bytes
# ->   session 3:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #5: started
# ->       ev NewWritableFile 000005.ldb inode 262258 (existed: inode 262258, size 11448)
# ->       ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->       ev Close 000005.ldb size=11448
# ->       LOG Level-0 table #5: 11448 bytes OK
# ->       LOG Recovering log #6
# ->       ev NewWritableFile 000007.log inode 262268
# ->       ev NewWritableFile MANIFEST-000004 inode 262266 (existed: inode 262266, size 85)
# ->       ev Append MANIFEST-000004 7 bytes
# ->       ev Append MANIFEST-000004 28 bytes
# ->       ev Append MANIFEST-000004 7 bytes
# ->       ev Append MANIFEST-000004 43 bytes
# ->       ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->       ev NewWritableFile 000004.dbtmp inode 262267 (existed: inode 262267, size 16)
# ->       ev Append 000004.dbtmp 16 bytes
# ->       ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->       ev Close 000004.dbtmp size=16
# ->       ev RenameFile(000004.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #2
# ->       LOG Delete type=0 #3
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000002: OK
# ->       ev RemoveFile 000003.log: OK
# ->       status: OK
# ->       keys 100 k*=100, first k00001, last k00100
# ->       closed
# ->       files 000005.ldb=11448#262258 000007.log=0#262268 CURRENT=16#262267 LOCK=0#262257 MANIFEST-000004=85#262266
# -> -- P p2 sysrq
# ->   init: 100 Puts sync=true, 100 OK, closed
# ->   files 000003.log=12800#262269 CURRENT=16#262271 LOCK=0#262263 MANIFEST-000002=50#262270
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     ev NewWritableFile 000005.ldb inode 262264
# ->     ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->     ev Close 000005.ldb size=11448
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     ev NewWritableFile 000006.log inode 262265
# ->     ev NewWritableFile MANIFEST-000004 inode 262272
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 43 bytes
# ->     ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->     ev NewWritableFile 000004.dbtmp inode 262273
# ->     ev Append 000004.dbtmp 16 bytes
# ->     ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->     ev Close 000004.dbtmp size=16
# ->   crash sysrq: p2: RenameFile(000004.dbtmp, CURRENT) called; jbd2 +4/+4
# ->   guest rebooted (boot_id changed)
# ->   after the crash:
# ->     files 000003.log=12800#262269 000004.dbtmp=16#262273 000005.ldb=11448#262264 000006.log=0#262265 CURRENT=16#262271 LOCK=0#262263 MANIFEST-000002=50#262270 MANIFEST-000004=85#262272
# ->     000004.dbtmp: "MANIFEST-000004\n"
# ->     CURRENT: "MANIFEST-000002\n"
# ->     MANIFEST-000002 size=50
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 3; PrevLogNumber: 0; NextFile: 4; LastSeq: 0
# ->       last complete record ends at 50, last good physical record at 50, then 0 bytes
# ->     MANIFEST-000004 size=85
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 43: LogNumber: 6; PrevLogNumber: 0; NextFile: 7; LastSeq: 100; AddFile: 0 5 11448 'k00001' @ 1 : 1 .. 'k00100' @ 100 : 1
# ->       last complete record ends at 85, last good physical record at 85, then 0 bytes
# ->     000003.log size=12800 batches 100 keys 100 seq 1..100
# ->       last complete record ends at 12800, last good physical record at 12800, then 0 bytes
# ->     000006.log size=0 batches 0 keys 0 seq 0..0
# ->       last complete record ends at 0, last good physical record at 0, then 0 bytes
# ->   session 3:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #5: started
# ->       ev NewWritableFile 000005.ldb inode 262264 (existed: inode 262264, size 11448)
# ->       ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->       ev Close 000005.ldb size=11448
# ->       LOG Level-0 table #5: 11448 bytes OK
# ->       LOG Recovering log #6
# ->       ev NewWritableFile 000007.log inode 262274
# ->       ev NewWritableFile MANIFEST-000004 inode 262272 (existed: inode 262272, size 85)
# ->       ev Append MANIFEST-000004 7 bytes
# ->       ev Append MANIFEST-000004 28 bytes
# ->       ev Append MANIFEST-000004 7 bytes
# ->       ev Append MANIFEST-000004 43 bytes
# ->       ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->       ev NewWritableFile 000004.dbtmp inode 262273 (existed: inode 262273, size 16)
# ->       ev Append 000004.dbtmp 16 bytes
# ->       ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->       ev Close 000004.dbtmp size=16
# ->       ev RenameFile(000004.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #2
# ->       LOG Delete type=0 #3
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000002: OK
# ->       ev RemoveFile 000003.log: OK
# ->       status: OK
# ->       keys 100 k*=100, first k00001, last k00100
# ->       closed
# ->       files 000005.ldb=11448#262264 000007.log=0#262274 CURRENT=16#262273 LOCK=0#262263 MANIFEST-000004=85#262272
# -> -- P p3 kill
# ->   init: 100 Puts sync=true, 100 OK, closed
# ->   files 000003.log=12800#262275 CURRENT=16#262277 LOCK=0#262269 MANIFEST-000002=50#262276
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     ev NewWritableFile 000005.ldb inode 262270
# ->     ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->     ev Close 000005.ldb size=11448
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     ev NewWritableFile 000006.log inode 262271
# ->     ev NewWritableFile MANIFEST-000004 inode 262278
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 43 bytes
# ->     ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->     ev NewWritableFile 000004.dbtmp inode 262279
# ->     ev Append 000004.dbtmp 16 bytes
# ->     ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->     ev Close 000004.dbtmp size=16
# ->     ev RenameFile(000004.dbtmp, CURRENT): OK
# ->   crash kill: p3: RenameFile(000004.dbtmp, CURRENT) returned; jbd2 +4/+4
# ->   after the crash:
# ->     files 000003.log=12800#262275 000005.ldb=11448#262270 000006.log=0#262271 CURRENT=16#262279 LOCK=0#262269 MANIFEST-000002=50#262276 MANIFEST-000004=85#262278
# ->     CURRENT: "MANIFEST-000004\n"
# ->     MANIFEST-000002 size=50
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 3; PrevLogNumber: 0; NextFile: 4; LastSeq: 0
# ->       last complete record ends at 50, last good physical record at 50, then 0 bytes
# ->     MANIFEST-000004 size=85
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 43: LogNumber: 6; PrevLogNumber: 0; NextFile: 7; LastSeq: 100; AddFile: 0 5 11448 'k00001' @ 1 : 1 .. 'k00100' @ 100 : 1
# ->       last complete record ends at 85, last good physical record at 85, then 0 bytes
# ->     000003.log size=12800 batches 100 keys 100 seq 1..100
# ->       last complete record ends at 12800, last good physical record at 12800, then 0 bytes
# ->     000006.log size=0 batches 0 keys 0 seq 0..0
# ->       last complete record ends at 0, last good physical record at 0, then 0 bytes
# ->   session 3:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #6
# ->       ev NewWritableFile 000008.log inode 262277
# ->       ev NewWritableFile MANIFEST-000007 inode 262280
# ->       ev Append MANIFEST-000007 7 bytes
# ->       ev Append MANIFEST-000007 63 bytes
# ->       ev Append MANIFEST-000007 7 bytes
# ->       ev Append MANIFEST-000007 8 bytes
# ->       ev Sync MANIFEST-000007 size=85: jbd2 +2/+2
# ->       ev NewWritableFile 000007.dbtmp inode 262281
# ->       ev Append 000007.dbtmp 16 bytes
# ->       ev Sync 000007.dbtmp size=16: jbd2 +3/+3
# ->       ev Close 000007.dbtmp size=16
# ->       ev RenameFile(000007.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #4
# ->       LOG Delete type=3 #2
# ->       LOG Delete type=0 #3
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000004: OK
# ->       ev RemoveFile MANIFEST-000002: OK
# ->       ev RemoveFile 000003.log: OK
# ->       status: OK
# ->       keys 100 k*=100, first k00001, last k00100
# ->       closed
# ->       files 000005.ldb=11448#262270 000008.log=0#262277 CURRENT=16#262281 LOCK=0#262269 MANIFEST-000007=85#262280
# -> -- P p3 sysrq
# ->   init: 100 Puts sync=true, 100 OK, closed
# ->   files 000003.log=12800#262279 CURRENT=16#262283 LOCK=0#262275 MANIFEST-000002=50#262282
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     ev NewWritableFile 000005.ldb inode 262276
# ->     ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->     ev Close 000005.ldb size=11448
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     ev NewWritableFile 000006.log inode 262278
# ->     ev NewWritableFile MANIFEST-000004 inode 262284
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 43 bytes
# ->     ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->     ev NewWritableFile 000004.dbtmp inode 262285
# ->     ev Append 000004.dbtmp 16 bytes
# ->     ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->     ev Close 000004.dbtmp size=16
# ->     ev RenameFile(000004.dbtmp, CURRENT): OK
# ->   crash sysrq: p3: RenameFile(000004.dbtmp, CURRENT) returned; jbd2 +4/+4
# ->   guest rebooted (boot_id changed)
# ->   after the crash:
# ->     files 000003.log=12800#262279 000004.dbtmp=16#262285 000005.ldb=11448#262276 000006.log=0#262278 CURRENT=16#262283 LOCK=0#262275 MANIFEST-000002=50#262282 MANIFEST-000004=85#262284
# ->     000004.dbtmp: "MANIFEST-000004\n"
# ->     CURRENT: "MANIFEST-000002\n"
# ->     MANIFEST-000002 size=50
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 3; PrevLogNumber: 0; NextFile: 4; LastSeq: 0
# ->       last complete record ends at 50, last good physical record at 50, then 0 bytes
# ->     MANIFEST-000004 size=85
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 43: LogNumber: 6; PrevLogNumber: 0; NextFile: 7; LastSeq: 100; AddFile: 0 5 11448 'k00001' @ 1 : 1 .. 'k00100' @ 100 : 1
# ->       last complete record ends at 85, last good physical record at 85, then 0 bytes
# ->     000003.log size=12800 batches 100 keys 100 seq 1..100
# ->       last complete record ends at 12800, last good physical record at 12800, then 0 bytes
# ->     000006.log size=0 batches 0 keys 0 seq 0..0
# ->       last complete record ends at 0, last good physical record at 0, then 0 bytes
# ->   session 3:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #5: started
# ->       ev NewWritableFile 000005.ldb inode 262276 (existed: inode 262276, size 11448)
# ->       ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->       ev Close 000005.ldb size=11448
# ->       LOG Level-0 table #5: 11448 bytes OK
# ->       LOG Recovering log #6
# ->       ev NewWritableFile 000007.log inode 262286
# ->       ev NewWritableFile MANIFEST-000004 inode 262284 (existed: inode 262284, size 85)
# ->       ev Append MANIFEST-000004 7 bytes
# ->       ev Append MANIFEST-000004 28 bytes
# ->       ev Append MANIFEST-000004 7 bytes
# ->       ev Append MANIFEST-000004 43 bytes
# ->       ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->       ev NewWritableFile 000004.dbtmp inode 262285 (existed: inode 262285, size 16)
# ->       ev Append 000004.dbtmp 16 bytes
# ->       ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->       ev Close 000004.dbtmp size=16
# ->       ev RenameFile(000004.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #2
# ->       LOG Delete type=0 #3
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000002: OK
# ->       ev RemoveFile 000003.log: OK
# ->       status: OK
# ->       keys 100 k*=100, first k00001, last k00100
# ->       closed
# ->       files 000005.ldb=11448#262276 000007.log=0#262286 CURRENT=16#262285 LOCK=0#262275 MANIFEST-000004=85#262284
# -> -- P p4 kill
# ->   init: 100 Puts sync=true, 100 OK, closed
# ->   files 000003.log=12800#262287 CURRENT=16#262289 LOCK=0#262279 MANIFEST-000002=50#262288
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     ev NewWritableFile 000005.ldb inode 262282
# ->     ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->     ev Close 000005.ldb size=11448
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     ev NewWritableFile 000006.log inode 262283
# ->     ev NewWritableFile MANIFEST-000004 inode 262290
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 43 bytes
# ->     ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->     ev NewWritableFile 000004.dbtmp inode 262291
# ->     ev Append 000004.dbtmp 16 bytes
# ->     ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->     ev Close 000004.dbtmp size=16
# ->     ev RenameFile(000004.dbtmp, CURRENT): OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     ev RemoveFile MANIFEST-000002: OK
# ->     ev RemoveFile 000003.log: OK
# ->     DB::Open returned: OK
# ->   crash kill: p4: DB::Open returned; jbd2 +4/+4
# ->   after the crash:
# ->     files 000005.ldb=11448#262282 000006.log=0#262283 CURRENT=16#262291 LOCK=0#262279 MANIFEST-000004=85#262290
# ->     CURRENT: "MANIFEST-000004\n"
# ->     MANIFEST-000004 size=85
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 43: LogNumber: 6; PrevLogNumber: 0; NextFile: 7; LastSeq: 100; AddFile: 0 5 11448 'k00001' @ 1 : 1 .. 'k00100' @ 100 : 1
# ->       last complete record ends at 85, last good physical record at 85, then 0 bytes
# ->     000006.log size=0 batches 0 keys 0 seq 0..0
# ->       last complete record ends at 0, last good physical record at 0, then 0 bytes
# ->   session 3:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #6
# ->       ev NewWritableFile 000008.log inode 262287
# ->       ev NewWritableFile MANIFEST-000007 inode 262288
# ->       ev Append MANIFEST-000007 7 bytes
# ->       ev Append MANIFEST-000007 63 bytes
# ->       ev Append MANIFEST-000007 7 bytes
# ->       ev Append MANIFEST-000007 8 bytes
# ->       ev Sync MANIFEST-000007 size=85: jbd2 +2/+2
# ->       ev NewWritableFile 000007.dbtmp inode 262289
# ->       ev Append 000007.dbtmp 16 bytes
# ->       ev Sync 000007.dbtmp size=16: jbd2 +3/+3
# ->       ev Close 000007.dbtmp size=16
# ->       ev RenameFile(000007.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #4
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000004: OK
# ->       status: OK
# ->       keys 100 k*=100, first k00001, last k00100
# ->       closed
# ->       files 000005.ldb=11448#262282 000008.log=0#262287 CURRENT=16#262289 LOCK=0#262279 MANIFEST-000007=85#262288
# -> -- P p4 sysrq
# ->   init: 100 Puts sync=true, 100 OK, closed
# ->   files 000003.log=12800#262293 CURRENT=16#264692 LOCK=0#262290 MANIFEST-000002=50#264079
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     ev NewWritableFile 000005.ldb inode 262291
# ->     ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->     ev Close 000005.ldb size=11448
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     ev NewWritableFile 000006.log inode 262292
# ->     ev NewWritableFile MANIFEST-000004 inode 264693
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 43 bytes
# ->     ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->     ev NewWritableFile 000004.dbtmp inode 264694
# ->     ev Append 000004.dbtmp 16 bytes
# ->     ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->     ev Close 000004.dbtmp size=16
# ->     ev RenameFile(000004.dbtmp, CURRENT): OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     ev RemoveFile MANIFEST-000002: OK
# ->     ev RemoveFile 000003.log: OK
# ->     DB::Open returned: OK
# ->   crash sysrq: p4: DB::Open returned; jbd2 +4/+4
# ->   guest rebooted (boot_id changed)
# ->   after the crash:
# ->     files 000003.log=12800#262293 000004.dbtmp=16#264694 000005.ldb=11448#262291 000006.log=0#262292 CURRENT=16#264692 LOCK=0#262290 MANIFEST-000002=50#264079 MANIFEST-000004=85#264693
# ->     000004.dbtmp: "MANIFEST-000004\n"
# ->     CURRENT: "MANIFEST-000002\n"
# ->     MANIFEST-000002 size=50
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 3; PrevLogNumber: 0; NextFile: 4; LastSeq: 0
# ->       last complete record ends at 50, last good physical record at 50, then 0 bytes
# ->     MANIFEST-000004 size=85
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 43: LogNumber: 6; PrevLogNumber: 0; NextFile: 7; LastSeq: 100; AddFile: 0 5 11448 'k00001' @ 1 : 1 .. 'k00100' @ 100 : 1
# ->       last complete record ends at 85, last good physical record at 85, then 0 bytes
# ->     000003.log size=12800 batches 100 keys 100 seq 1..100
# ->       last complete record ends at 12800, last good physical record at 12800, then 0 bytes
# ->     000006.log size=0 batches 0 keys 0 seq 0..0
# ->       last complete record ends at 0, last good physical record at 0, then 0 bytes
# ->   session 3:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #5: started
# ->       ev NewWritableFile 000005.ldb inode 262291 (existed: inode 262291, size 11448)
# ->       ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->       ev Close 000005.ldb size=11448
# ->       LOG Level-0 table #5: 11448 bytes OK
# ->       LOG Recovering log #6
# ->       ev NewWritableFile 000007.log inode 264695
# ->       ev NewWritableFile MANIFEST-000004 inode 264693 (existed: inode 264693, size 85)
# ->       ev Append MANIFEST-000004 7 bytes
# ->       ev Append MANIFEST-000004 28 bytes
# ->       ev Append MANIFEST-000004 7 bytes
# ->       ev Append MANIFEST-000004 43 bytes
# ->       ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->       ev NewWritableFile 000004.dbtmp inode 264694 (existed: inode 264694, size 16)
# ->       ev Append 000004.dbtmp 16 bytes
# ->       ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->       ev Close 000004.dbtmp size=16
# ->       ev RenameFile(000004.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #2
# ->       LOG Delete type=0 #3
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000002: OK
# ->       ev RemoveFile 000003.log: OK
# ->       status: OK
# ->       keys 100 k*=100, first k00001, last k00100
# ->       closed
# ->       files 000005.ldb=11448#262291 000007.log=0#264695 CURRENT=16#264694 LOCK=0#262290 MANIFEST-000004=85#264693
# -> -- P p5 kill
# ->   init: 100 Puts sync=true, 100 OK, closed
# ->   files 000003.log=12800#264696 CURRENT=16#264698 LOCK=0#262293 MANIFEST-000002=50#264697
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     ev NewWritableFile 000005.ldb inode 264079
# ->     ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->     ev Close 000005.ldb size=11448
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     ev NewWritableFile 000006.log inode 264692
# ->     ev NewWritableFile MANIFEST-000004 inode 264699
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 43 bytes
# ->     ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->     ev NewWritableFile 000004.dbtmp inode 264700
# ->     ev Append 000004.dbtmp 16 bytes
# ->     ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->     ev Close 000004.dbtmp size=16
# ->     ev RenameFile(000004.dbtmp, CURRENT): OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     ev RemoveFile MANIFEST-000002: OK
# ->     ev RemoveFile 000003.log: OK
# ->     DB::Open returned: OK
# ->     Put k00101 sync=true: OK
# ->   crash kill: p5: Put returned; jbd2 +5/+5
# ->   after the crash:
# ->     files 000005.ldb=11448#264079 000006.log=128#264692 CURRENT=16#264700 LOCK=0#262293 MANIFEST-000004=85#264699
# ->     CURRENT: "MANIFEST-000004\n"
# ->     MANIFEST-000004 size=85
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 43: LogNumber: 6; PrevLogNumber: 0; NextFile: 7; LastSeq: 100; AddFile: 0 5 11448 'k00001' @ 1 : 1 .. 'k00100' @ 100 : 1
# ->       last complete record ends at 85, last good physical record at 85, then 0 bytes
# ->     000006.log size=128 batches 1 keys 1 seq 101..101
# ->       last complete record ends at 128, last good physical record at 128, then 0 bytes
# ->   session 3:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #6
# ->       LOG Level-0 table #8: started
# ->       ev NewWritableFile 000008.ldb inode 264696
# ->       ev Sync 000008.ldb size=218: jbd2 +1/+1
# ->       ev Close 000008.ldb size=218
# ->       LOG Level-0 table #8: 218 bytes OK
# ->       ev NewWritableFile 000009.log inode 264697
# ->       ev NewWritableFile MANIFEST-000007 inode 264698
# ->       ev Append MANIFEST-000007 7 bytes
# ->       ev Append MANIFEST-000007 63 bytes
# ->       ev Append MANIFEST-000007 7 bytes
# ->       ev Append MANIFEST-000007 43 bytes
# ->       ev Sync MANIFEST-000007 size=120: jbd2 +3/+3
# ->       ev NewWritableFile 000007.dbtmp inode 264701
# ->       ev Append 000007.dbtmp 16 bytes
# ->       ev Sync 000007.dbtmp size=16: jbd2 +4/+4
# ->       ev Close 000007.dbtmp size=16
# ->       ev RenameFile(000007.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #4
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000004: OK
# ->       status: OK
# ->       keys 101 k*=101, first k00001, last k00101
# ->       closed
# ->       files 000005.ldb=11448#264079 000008.ldb=218#264696 000009.log=0#264697 CURRENT=16#264701 LOCK=0#262293 MANIFEST-000007=120#264698
# -> -- P p5 sysrq
# ->   init: 100 Puts sync=true, 100 OK, closed
# ->   files 000003.log=12800#264703 CURRENT=16#264705 LOCK=0#264699 MANIFEST-000002=50#264704
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     LOG Level-0 table #5: started
# ->     ev NewWritableFile 000005.ldb inode 264700
# ->     ev Sync 000005.ldb size=11448: jbd2 +1/+1
# ->     ev Close 000005.ldb size=11448
# ->     LOG Level-0 table #5: 11448 bytes OK
# ->     ev NewWritableFile 000006.log inode 264702
# ->     ev NewWritableFile MANIFEST-000004 inode 264706
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 43 bytes
# ->     ev Sync MANIFEST-000004 size=85: jbd2 +3/+3
# ->     ev NewWritableFile 000004.dbtmp inode 264707
# ->     ev Append 000004.dbtmp 16 bytes
# ->     ev Sync 000004.dbtmp size=16: jbd2 +4/+4
# ->     ev Close 000004.dbtmp size=16
# ->     ev RenameFile(000004.dbtmp, CURRENT): OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     ev RemoveFile MANIFEST-000002: OK
# ->     ev RemoveFile 000003.log: OK
# ->     DB::Open returned: OK
# ->     Put k00101 sync=true: OK
# ->   crash sysrq: p5: Put returned; jbd2 +5/+5
# ->   guest rebooted (boot_id changed)
# ->   after the crash:
# ->     files 000005.ldb=11448#264700 000006.log=128#264702 CURRENT=16#264707 LOCK=0#264699 MANIFEST-000004=85#264706
# ->     CURRENT: "MANIFEST-000004\n"
# ->     MANIFEST-000004 size=85
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 43: LogNumber: 6; PrevLogNumber: 0; NextFile: 7; LastSeq: 100; AddFile: 0 5 11448 'k00001' @ 1 : 1 .. 'k00100' @ 100 : 1
# ->       last complete record ends at 85, last good physical record at 85, then 0 bytes
# ->     000006.log size=128 batches 1 keys 1 seq 101..101
# ->       last complete record ends at 128, last good physical record at 128, then 0 bytes
# ->   session 3:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #6
# ->       LOG Level-0 table #8: started
# ->       ev NewWritableFile 000008.ldb inode 264703
# ->       ev Sync 000008.ldb size=218: jbd2 +1/+1
# ->       ev Close 000008.ldb size=218
# ->       LOG Level-0 table #8: 218 bytes OK
# ->       ev NewWritableFile 000009.log inode 264704
# ->       ev NewWritableFile MANIFEST-000007 inode 264705
# ->       ev Append MANIFEST-000007 7 bytes
# ->       ev Append MANIFEST-000007 63 bytes
# ->       ev Append MANIFEST-000007 7 bytes
# ->       ev Append MANIFEST-000007 43 bytes
# ->       ev Sync MANIFEST-000007 size=120: jbd2 +3/+3
# ->       ev NewWritableFile 000007.dbtmp inode 264708
# ->       ev Append 000007.dbtmp 16 bytes
# ->       ev Sync 000007.dbtmp size=16: jbd2 +4/+4
# ->       ev Close 000007.dbtmp size=16
# ->       ev RenameFile(000007.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #4
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000004: OK
# ->       status: OK
# ->       keys 101 k*=101, first k00001, last k00101
# ->       closed
# ->       files 000005.ldb=11448#264700 000008.ldb=218#264703 000009.log=0#264704 CURRENT=16#264708 LOCK=0#264699 MANIFEST-000007=120#264705
```

</details>

Bảng tổng kết:

<div align="center">

| Điểm | Kill, sau crash | Sysrq, sau crash | Phiên 3, cả hai kiểu |
|:---|:---|:---|:---|
| P1 | `CURRENT` trỏ `MANIFEST-000002`; `MANIFEST-000004` đủ 85 byte nhưng không ai trỏ tới | giống kill | OK, 100 key |
| P2 | như P1, thêm `000004.dbtmp` | giống kill | OK, 100 key |
| P3 | `CURRENT` trỏ `MANIFEST-000004`; `MANIFEST-000002` và log 3 còn | như P2: đổi tên mất | OK, 100 key |
| P4 | `CURRENT` trỏ `MANIFEST-000004`; `MANIFEST-000002` và log 3 đã xoá | như P2: đổi tên và hai lần xoá mất | OK, 100 key |
| P5 | như P4, log 6 có `k00101` | giống kill | OK, 101 key |

</div>

Với sysrq, P3 và P4 cho đúng trạng thái của P2. Ở P3 sysrq, `CURRENT` mang inode cũ và nội dung `MANIFEST-000002`, còn `000004.dbtmp` vẫn nằm đó. Dòng `crash` của P3 và P4 in +4/+4, đúng bằng giá trị ngay sau Sync của `000004.dbtmp`. Không có commit nào sau lần đổi tên và hai lần xoá, nên chúng chỉ nằm trong transaction đang mở trong bộ nhớ và mất khi kernel sập.

Ở P5, `fdatasync` của log tạo commit thứ năm, và danh sách file sau sysrq giống hệt sau kill. Source của Linux v6.8 cho biết vì sao. Mỗi journal jbd2 chỉ có một transaction đang chạy ([`include/linux/jbd2.h` dòng 799-806](https://github.com/torvalds/linux/blob/v6.8/include/linux/jbd2.h#L799-L806)), và mọi thao tác mới của ext4 nhập vào transaction đó ([`fs/jbd2/transaction.c` dòng 418-450](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/transaction.c#L418-L450)). `fdatasync` chờ commit của transaction mà inode ghi trong `i_datasync_tid` ([`fs/ext4/fsync.c` dòng 102](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/fsync.c#L102), [`fs/ext4/fast_commit.c` dòng 1198-1199](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/fast_commit.c#L1198-L1199), [`fs/jbd2/journal.c` dòng 813-834](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L813-L834)). Commit lấy cả transaction đang chạy ([`fs/jbd2/commit.c` dòng 431](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/commit.c#L431)). Ở P5, bộ đếm tăng từ +4 lên +5, nên lời gọi đó đã commit transaction đang chạy, và lần đổi tên cùng hai lần xoá nằm trong chính transaction này. Lab chỉ thấy bộ đếm và danh sách file, và chỉ với một `fdatasync` của log có dữ liệu mới.

Không lần nào mất key, vì phiên 3 làm lại đúng các bước với đúng các số:

- **`CURRENT` trỏ `MANIFEST-000002`** (P1, P2, P3 sysrq, P4 sysrq). `NextFile` vẫn là 4, nên `manifest_file_number_ = 4` và `next_file_number_ = 5`. Log 3 lại thành table 5: `NewWritableFile 000005.ldb ... (existed: inode X, size 11448)`, cùng inode, mở với `O_TRUNC`, ghi lại đúng 11448 byte. Log 6 rỗng, và `MarkFileNumberUsed(6)` làm log mới mang số 7. `MANIFEST-000004` và `000004.dbtmp` (nếu còn) bị ghi đè bằng đúng nội dung cũ.
- **`CURRENT` trỏ `MANIFEST-000004`** (P3 kill, P4 kill). `NextFile` là 7, nên MANIFEST mới là `MANIFEST-000007` và log mới là `#8`. Ở P3 kill, `MANIFEST-000002` và log 3 sót lại bị xoá ở lần này.

Một `Open` đã trả OK chưa chắc đã bền. Sau P4 sysrq, trạng thái trên đĩa là trạng thái trước lần `Open` đó. Ở đây không mất gì, vì log 3 vẫn còn và được đọc lại. Lần đổi tên chỉ bền sau một commit: commit định kỳ, hay một commit được yêu cầu như `fdatasync` của log khi `Put` với `sync=true` ở P5.

### 5.3. Crash giữa record MANIFEST và giữa table

Lab E3 làm crash ngay giữa một record MANIFEST. Database rỗng được mở với `write_buffer_size = 64 KiB`, `reuse_logs = false` và mọi `Put` với `sync=true`. Tới `Put` thứ 47, memtable chuyển sang log 6, và lần flush ghi table 7 (47102 byte, Sync). Sau đó `LogAndApply` ghi record của lần flush. Wrapper cho qua header 7 byte và 22 trong 44 byte payload, để `Flush` ghi chúng bằng một `write()`, rồi crash. Hai chuỗi mở lại sau crash là A (`reuse_logs = false`) và B (`reuse_logs = true`). Ở chuỗi A, phiên 2 mở lại rồi đóng. Ở chuỗi B, phiên 2 mở lại, ghi 3 `Put` với `sync=true` rồi đóng. Phiên 3 của mỗi chuỗi mở lại lần nữa.

Lab E3b thử xem `write()` có trả về ít byte hơn yêu cầu (short write) không, trên một filesystem gần đầy. Lab E4 làm crash giữa lúc ghi một table: `write_buffer_size = 1 MiB`, value 1000 byte, `sync=true`, crash khi table của lần flush vừa vượt 256 KiB và chưa Sync.

<details>
<summary>Output</summary>

```bash
SSH='ssh -p <port> lab@<vm>' bash crashpoints.sh e3 e3b e4
# -> == E3: MANIFEST record half written while the DB runs
# -> -- E3 kill
# ->   init: new empty DB, closed
# ->   files 000003.log=0#264710 CURRENT=16#264712 LOCK=0#264706 MANIFEST-000002=50#264711
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     ev NewWritableFile 000005.log inode 264707
# ->     ev NewWritableFile MANIFEST-000004 inode 264709
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 8 bytes
# ->     ev Sync MANIFEST-000004 size=50: jbd2 +2/+2
# ->     ev NewWritableFile 000004.dbtmp inode 264713
# ->     ev Append 000004.dbtmp 16 bytes
# ->     ev Sync 000004.dbtmp size=16: jbd2 +3/+3
# ->     ev Close 000004.dbtmp size=16
# ->     ev RenameFile(000004.dbtmp, CURRENT): OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     ev RemoveFile MANIFEST-000002: OK
# ->     ev RemoveFile 000003.log: OK
# ->     after Open: 000005.log=0#264707 CURRENT=16#264713 LOCK=0#264706 MANIFEST-000004=50#264709
# ->     ev NewWritableFile 000006.log inode 264710
# ->     LOG Level-0 table #7: started
# ->     ev NewWritableFile 000007.ldb inode 264711
# ->     ev Sync 000007.ldb size=47102: jbd2 +51/+51
# ->     ev Close 000007.ldb size=47102
# ->     LOG Level-0 table #7: 47102 bytes OK
# ->     ev e3 MANIFEST-000004 size before the record 50, header 7 bytes
# ->     ev e3 MANIFEST-000004 payload 44 bytes, passed 22, Flush: OK, size 79, puts done 47
# ->   crash kill: e3: MANIFEST record half written; jbd2 +51/+51 cachestat(d/wb/c) MANIFEST-000004 1/0/1
# ->   after the crash:
# ->     files 000005.log=47341#264707 000006.log=2058#264710 000007.ldb=47102#264711 CURRENT=16#264713 LOCK=0#264706 MANIFEST-000004=79#264709
# ->     CURRENT: "MANIFEST-000004\n"
# ->     MANIFEST-000004 size=79
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 5; PrevLogNumber: 0; NextFile: 6; LastSeq: 0
# ->       junk at 50: 29 bytes, not all zero (FULL payload cut by EOF (22 of 44))
# ->       last complete record ends at 50, last good physical record at 50, then 29 bytes, not all zero
# ->     000005.log size=47341 batches 46 keys 46 seq 1..46
# ->       last complete record ends at 47341, last good physical record at 47341, then 0 bytes
# ->     000006.log size=2058 batches 2 keys 2 seq 47..48
# ->       last complete record ends at 2058, last good physical record at 2058, then 0 bytes
# ->   chain A (reuse_logs=0), session 2:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #5
# ->       LOG Level-0 table #7: started
# ->       ev NewWritableFile 000007.ldb inode 264718 (existed: inode 264718, size 47102)
# ->       ev Sync 000007.ldb size=47102: jbd2 +1/+1
# ->       ev Close 000007.ldb size=47102
# ->       LOG Level-0 table #7: 47102 bytes OK
# ->       LOG Recovering log #6
# ->       LOG Level-0 table #8: started
# ->       ev NewWritableFile 000008.ldb inode 264727
# ->       ev Sync 000008.ldb size=2133: jbd2 +2/+2
# ->       ev Close 000008.ldb size=2133
# ->       LOG Level-0 table #8: 2133 bytes OK
# ->       ev NewWritableFile 000009.log inode 264728
# ->       ev NewWritableFile MANIFEST-000006 inode 264729
# ->       ev Append MANIFEST-000006 7 bytes
# ->       ev Append MANIFEST-000006 28 bytes
# ->       ev Append MANIFEST-000006 7 bytes
# ->       ev Append MANIFEST-000006 79 bytes
# ->       ev Sync MANIFEST-000006 size=121: jbd2 +4/+4
# ->       ev NewWritableFile 000006.dbtmp inode 264730
# ->       ev Append 000006.dbtmp 16 bytes
# ->       ev Sync 000006.dbtmp size=16: jbd2 +5/+5
# ->       ev Close 000006.dbtmp size=16
# ->       ev RenameFile(000006.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #5
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #4
# ->       ev RemoveFile 000005.log: OK
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000004: OK
# ->       status: OK
# ->       keys 48 k*=48, first k00001, last k00048
# ->       closed
# ->       files 000007.ldb=47102#264718 000008.ldb=2133#264727 000009.log=0#264728 CURRENT=16#264730 LOCK=0#264714 MANIFEST-000006=121#264729
# ->   chain A, session 3:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #9
# ->       ev NewWritableFile 000011.log inode 264715
# ->       ev NewWritableFile MANIFEST-000010 inode 264716
# ->       ev Append MANIFEST-000010 7 bytes
# ->       ev Append MANIFEST-000010 99 bytes
# ->       ev Append MANIFEST-000010 7 bytes
# ->       ev Append MANIFEST-000010 8 bytes
# ->       ev Sync MANIFEST-000010 size=121: jbd2 +2/+2
# ->       ev NewWritableFile 000010.dbtmp inode 264717
# ->       ev Append 000010.dbtmp 16 bytes
# ->       ev Sync 000010.dbtmp size=16: jbd2 +3/+3
# ->       ev Close 000010.dbtmp size=16
# ->       ev RenameFile(000010.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #9
# ->       LOG Delete type=3 #6
# ->       ev RemoveFile 000009.log: OK
# ->       ev RemoveFile MANIFEST-000006: OK
# ->       status: OK
# ->       keys 48 k*=48, first k00001, last k00048
# ->       closed
# ->       files 000007.ldb=47102#264718 000008.ldb=2133#264727 000011.log=0#264715 CURRENT=16#264717 LOCK=0#264714 MANIFEST-000010=121#264716
# ->   chain B (reuse_logs=1), session 2:
# ->     open reuse_logs=1 create_if_missing=0
# ->       ev NewAppendableFile MANIFEST-000004 size 79
# ->       LOG Reusing MANIFEST e3-kill.b/MANIFEST-000004
# ->       LOG Recovering log #5
# ->       LOG Level-0 table #7: started
# ->       ev NewWritableFile 000007.ldb inode 264725 (existed: inode 264725, size 47102)
# ->       ev Sync 000007.ldb size=47102: jbd2 +1/+1
# ->       ev Close 000007.ldb size=47102
# ->       LOG Level-0 table #7: 47102 bytes OK
# ->       LOG Recovering log #6
# ->       ev NewAppendableFile 000006.log size 2058
# ->       LOG Reusing old log e3-kill.b/000006.log
# ->       LOG Delete type=0 #5
# ->       ev RemoveFile 000005.log: OK
# ->       status: OK
# ->       keys 48 k*=48, first k00001, last k00048
# ->       put x00001 sync=true: OK
# ->       put x00002 sync=true: OK
# ->       put x00003 sync=true: OK
# ->       closed
# ->       files 000006.log=2442#264724 000007.ldb=47102#264725 CURRENT=16#264726 LOCK=0#264721 MANIFEST-000004=130#264723
# ->   chain B, session 3:
# ->     open reuse_logs=1 create_if_missing=0
# ->       LOG Error recovering version set with 2 records: Corruption: checksum mismatch
# ->       status: Corruption: checksum mismatch
# ->       files 000006.log=2442#264724 000007.ldb=47102#264725 CURRENT=16#264726 LOCK=0#264721 MANIFEST-000004=130#264723
# ->     MANIFEST-000004 size=130
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 5; PrevLogNumber: 0; NextFile: 6; LastSeq: 0
# ->       rec @79 len 44: LogNumber: 6; PrevLogNumber: 0; NextFile: 8; LastSeq: 48; AddFile: 0 7 47102 'k00001' @ 1 : 1 .. 'k00046' @ 46 : 1
# ->       junk at 50: 29 bytes, not all zero (checksum mismatch, length 44)
# ->       last complete record ends at 130, last good physical record at 130, then 0 bytes
# ->       last complete record ends at 2442, last good physical record at 2442, then 0 bytes
# -> -- E3 sysrq
# ->   init: new empty DB, closed
# ->   files 000003.log=0#264730 CURRENT=16#264732 LOCK=0#264722 MANIFEST-000002=50#264731
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     ev NewWritableFile 000005.log inode 264728
# ->     ev NewWritableFile MANIFEST-000004 inode 264729
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 8 bytes
# ->     ev Sync MANIFEST-000004 size=50: jbd2 +2/+2
# ->     ev NewWritableFile 000004.dbtmp inode 264733
# ->     ev Append 000004.dbtmp 16 bytes
# ->     ev Sync 000004.dbtmp size=16: jbd2 +3/+3
# ->     ev Close 000004.dbtmp size=16
# ->     ev RenameFile(000004.dbtmp, CURRENT): OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     ev RemoveFile MANIFEST-000002: OK
# ->     ev RemoveFile 000003.log: OK
# ->     after Open: 000005.log=0#264728 CURRENT=16#264733 LOCK=0#264722 MANIFEST-000004=50#264729
# ->     ev NewWritableFile 000006.log inode 264730
# ->     LOG Level-0 table #7: started
# ->     ev NewWritableFile 000007.ldb inode 264731
# ->     ev Sync 000007.ldb size=47102: jbd2 +51/+51
# ->     ev Close 000007.ldb size=47102
# ->     LOG Level-0 table #7: 47102 bytes OK
# ->     ev e3 MANIFEST-000004 size before the record 50, header 7 bytes
# ->     ev e3 MANIFEST-000004 payload 44 bytes, passed 22, Flush: OK, size 79, puts done 47
# ->   crash sysrq: e3: MANIFEST record half written; jbd2 +51/+51 cachestat(d/wb/c) MANIFEST-000004 1/0/1
# ->   guest rebooted (boot_id changed)
# ->   after the crash:
# ->     files 000005.log=47341#264728 000006.log=2058#264730 000007.ldb=47102#264731 CURRENT=16#264733 LOCK=0#264722 MANIFEST-000004=50#264729
# ->     CURRENT: "MANIFEST-000004\n"
# ->     MANIFEST-000004 size=50
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 5; PrevLogNumber: 0; NextFile: 6; LastSeq: 0
# ->       last complete record ends at 50, last good physical record at 50, then 0 bytes
# ->     000005.log size=47341 batches 46 keys 46 seq 1..46
# ->       last complete record ends at 47341, last good physical record at 47341, then 0 bytes
# ->     000006.log size=2058 batches 2 keys 2 seq 47..48
# ->       last complete record ends at 2058, last good physical record at 2058, then 0 bytes
# ->   chain A (reuse_logs=0), session 2:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #5
# ->       LOG Level-0 table #7: started
# ->       ev NewWritableFile 000007.ldb inode 264738 (existed: inode 264738, size 47102)
# ->       ev Sync 000007.ldb size=47102: jbd2 +1/+1
# ->       ev Close 000007.ldb size=47102
# ->       LOG Level-0 table #7: 47102 bytes OK
# ->       LOG Recovering log #6
# ->       LOG Level-0 table #8: started
# ->       ev NewWritableFile 000008.ldb inode 264747
# ->       ev Sync 000008.ldb size=2133: jbd2 +2/+2
# ->       ev Close 000008.ldb size=2133
# ->       LOG Level-0 table #8: 2133 bytes OK
# ->       ev NewWritableFile 000009.log inode 264748
# ->       ev NewWritableFile MANIFEST-000006 inode 264749
# ->       ev Append MANIFEST-000006 7 bytes
# ->       ev Append MANIFEST-000006 28 bytes
# ->       ev Append MANIFEST-000006 7 bytes
# ->       ev Append MANIFEST-000006 79 bytes
# ->       ev Sync MANIFEST-000006 size=121: jbd2 +4/+4
# ->       ev NewWritableFile 000006.dbtmp inode 264750
# ->       ev Append 000006.dbtmp 16 bytes
# ->       ev Sync 000006.dbtmp size=16: jbd2 +5/+5
# ->       ev Close 000006.dbtmp size=16
# ->       ev RenameFile(000006.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #5
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #4
# ->       ev RemoveFile 000005.log: OK
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000004: OK
# ->       status: OK
# ->       keys 48 k*=48, first k00001, last k00048
# ->       closed
# ->       files 000007.ldb=47102#264738 000008.ldb=2133#264747 000009.log=0#264748 CURRENT=16#264750 LOCK=0#264734 MANIFEST-000006=121#264749
# ->   chain A, session 3:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #9
# ->       ev NewWritableFile 000011.log inode 264735
# ->       ev NewWritableFile MANIFEST-000010 inode 264736
# ->       ev Append MANIFEST-000010 7 bytes
# ->       ev Append MANIFEST-000010 99 bytes
# ->       ev Append MANIFEST-000010 7 bytes
# ->       ev Append MANIFEST-000010 8 bytes
# ->       ev Sync MANIFEST-000010 size=121: jbd2 +2/+2
# ->       ev NewWritableFile 000010.dbtmp inode 264737
# ->       ev Append 000010.dbtmp 16 bytes
# ->       ev Sync 000010.dbtmp size=16: jbd2 +3/+3
# ->       ev Close 000010.dbtmp size=16
# ->       ev RenameFile(000010.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #9
# ->       LOG Delete type=3 #6
# ->       ev RemoveFile 000009.log: OK
# ->       ev RemoveFile MANIFEST-000006: OK
# ->       status: OK
# ->       keys 48 k*=48, first k00001, last k00048
# ->       closed
# ->       files 000007.ldb=47102#264738 000008.ldb=2133#264747 000011.log=0#264735 CURRENT=16#264737 LOCK=0#264734 MANIFEST-000010=121#264736
# ->   chain B (reuse_logs=1), session 2:
# ->     open reuse_logs=1 create_if_missing=0
# ->       ev NewAppendableFile MANIFEST-000004 size 50
# ->       LOG Reusing MANIFEST e3-sysrq.b/MANIFEST-000004
# ->       LOG Recovering log #5
# ->       LOG Level-0 table #7: started
# ->       ev NewWritableFile 000007.ldb inode 264745 (existed: inode 264745, size 47102)
# ->       ev Sync 000007.ldb size=47102: jbd2 +1/+1
# ->       ev Close 000007.ldb size=47102
# ->       LOG Level-0 table #7: 47102 bytes OK
# ->       LOG Recovering log #6
# ->       ev NewAppendableFile 000006.log size 2058
# ->       LOG Reusing old log e3-sysrq.b/000006.log
# ->       LOG Delete type=0 #5
# ->       ev RemoveFile 000005.log: OK
# ->       status: OK
# ->       keys 48 k*=48, first k00001, last k00048
# ->       put x00001 sync=true: OK
# ->       put x00002 sync=true: OK
# ->       put x00003 sync=true: OK
# ->       closed
# ->       files 000006.log=2442#264744 000007.ldb=47102#264745 CURRENT=16#264746 LOCK=0#264741 MANIFEST-000004=101#264743
# ->   chain B, session 3:
# ->     open reuse_logs=1 create_if_missing=0
# ->       ev NewAppendableFile MANIFEST-000004 size 101
# ->       LOG Reusing MANIFEST e3-sysrq.b/MANIFEST-000004
# ->       LOG Recovering log #6
# ->       ev NewAppendableFile 000006.log size 2442
# ->       LOG Reusing old log e3-sysrq.b/000006.log
# ->       status: OK
# ->       keys 51 k*=48 x*=3, first k00001, last x00003
# ->       closed
# ->       files 000006.log=2442#264744 000007.ldb=47102#264745 CURRENT=16#264746 LOCK=0#264741 MANIFEST-000004=101#264743
# ->     MANIFEST-000004 size=101
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 5; PrevLogNumber: 0; NextFile: 6; LastSeq: 0
# ->       rec @50 len 44: LogNumber: 6; PrevLogNumber: 0; NextFile: 8; LastSeq: 48; AddFile: 0 7 47102 'k00001' @ 1 : 1 .. 'k00046' @ 46 : 1
# ->       last complete record ends at 101, last good physical record at 101, then 0 bytes
# ->       last complete record ends at 2442, last good physical record at 2442, then 0 bytes
# -> == E3b: a short write() on a full file system
# -> -- tmpfs size=64k
# -> tmpfs  rw,relatime,size=64k,inode64
# ->   b: write(5000) -> 5000
# ->   a: filled with 57344 bytes, then ENOSPC
# ->   a: short writes while filling: 0
# ->   b: write(10000) -> 3192 ; size now 8192
# ->   b: write(10000) again -> ENOSPC (No space left on device)
# ->   b: size 8192
# -> -- ext4 on a loop device, 1 MiB image, mkfs.ext4 -m 0
# ->
# -> Filesystem too small for a journal
# -> ext4   rw,relatime
# -> 1B-blocks  Used  Avail
# ->    999424 24576 954368
# ->   b: write(5000) -> 5000
# ->   a: filled with 942080 bytes, then ENOSPC
# ->   a: short writes while filling: 0
# ->   b: write(10000) -> 3192 ; size now 8192
# ->   b: write(10000) again -> ENOSPC (No space left on device)
# ->   b: size 8192
# -> crashpt
# -> e3-kill
# -> e3-kill.a
# -> e3-kill.b
# -> e3-sysrq
# -> e3-sysrq.a
# -> e3-sysrq.b
# -> p-p1-kill
# -> p-p1-sysrq
# -> p-p2-kill
# -> p-p2-sysrq
# -> p-p3-kill
# -> p-p3-sysrq
# -> p-p4-kill
# -> p-p4-sysrq
# -> p-p5-kill
# -> p-p5-sysrq
# -> shortwrite.py
# -> == E4: table half written during a memtable flush
# -> -- E4 kill
# ->   init: new empty DB, closed
# ->   files 000003.log=0#264750 CURRENT=16#264752 LOCK=0#264742 MANIFEST-000002=50#264751
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     ev NewWritableFile 000005.log inode 264748
# ->     ev NewWritableFile MANIFEST-000004 inode 264749
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 8 bytes
# ->     ev Sync MANIFEST-000004 size=50: jbd2 +2/+2
# ->     ev NewWritableFile 000004.dbtmp inode 264753
# ->     ev Append 000004.dbtmp 16 bytes
# ->     ev Sync 000004.dbtmp size=16: jbd2 +3/+3
# ->     ev Close 000004.dbtmp size=16
# ->     ev RenameFile(000004.dbtmp, CURRENT): OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     ev RemoveFile MANIFEST-000002: OK
# ->     ev RemoveFile 000003.log: OK
# ->     after Open: 000005.log=0#264748 CURRENT=16#264753 LOCK=0#264742 MANIFEST-000004=50#264749
# ->     ev NewWritableFile 000006.log inode 264750
# ->     LOG Level-0 table #7: started
# ->     ev NewWritableFile 000007.ldb inode 264751
# ->     puts done 767 (sync=true); the memtable switched during Put 767
# ->     log 000005.log size=788382
# ->     log 000006.log size=1029
# ->     ev e4 000007.ldb appended 264339 bytes, Flush: OK, size 264339
# ->   crash kill: e4: table half written; jbd2 +770/+770 cachestat(d/wb/c) 000007.ldb 65/0/65
# ->   after the crash:
# ->     files 000005.log=788382#264748 000006.log=1029#264750 000007.ldb=264339#264751 CURRENT=16#264753 LOCK=0#264742 MANIFEST-000004=50#264749
# ->     CURRENT: "MANIFEST-000004\n"
# ->     MANIFEST-000004 size=50
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 5; PrevLogNumber: 0; NextFile: 6; LastSeq: 0
# ->       last complete record ends at 50, last good physical record at 50, then 0 bytes
# ->     000005.log size=788382 batches 766 keys 766 seq 1..766
# ->       last complete record ends at 788382, last good physical record at 788382, then 0 bytes
# ->     000006.log size=1029 batches 1 keys 1 seq 767..767
# ->       last complete record ends at 1029, last good physical record at 1029, then 0 bytes
# ->   session 2:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #5
# ->       LOG Level-0 table #7: started
# ->       ev NewWritableFile 000007.ldb inode 264751 (existed: inode 264751, size 264339)
# ->       ev Sync 000007.ldb size=782877: jbd2 +1/+1
# ->       ev Close 000007.ldb size=782877
# ->       LOG Level-0 table #7: 782877 bytes OK
# ->       LOG Recovering log #6
# ->       LOG Level-0 table #8: started
# ->       ev NewWritableFile 000008.ldb inode 264752
# ->       ev Sync 000008.ldb size=1120: jbd2 +2/+2
# ->       ev Close 000008.ldb size=1120
# ->       LOG Level-0 table #8: 1120 bytes OK
# ->       ev NewWritableFile 000009.log inode 264754
# ->       ev NewWritableFile MANIFEST-000006 inode 264755
# ->       ev Append MANIFEST-000006 7 bytes
# ->       ev Append MANIFEST-000006 28 bytes
# ->       ev Append MANIFEST-000006 7 bytes
# ->       ev Append MANIFEST-000006 80 bytes
# ->       ev Sync MANIFEST-000006 size=122: jbd2 +4/+4
# ->       ev NewWritableFile 000006.dbtmp inode 264756
# ->       ev Append 000006.dbtmp 16 bytes
# ->       ev Sync 000006.dbtmp size=16: jbd2 +5/+5
# ->       ev Close 000006.dbtmp size=16
# ->       ev RenameFile(000006.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #5
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #4
# ->       ev RemoveFile 000005.log: OK
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000004: OK
# ->       status: OK
# ->       keys 767 k*=767, first k00001, last k00767
# ->       closed
# ->       files 000007.ldb=782877#264751 000008.ldb=1120#264752 000009.log=0#264754 CURRENT=16#264756 LOCK=0#264742 MANIFEST-000006=122#264755
# -> -- E4 sysrq
# ->   init: new empty DB, closed
# ->   files 000003.log=0#264757 CURRENT=16#264759 LOCK=0#264749 MANIFEST-000002=50#264758
# ->   sync (guest command) done
# ->   ready
# ->     LOG Recovering log #3
# ->     ev NewWritableFile 000005.log inode 264750
# ->     ev NewWritableFile MANIFEST-000004 inode 264753
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 28 bytes
# ->     ev Append MANIFEST-000004 7 bytes
# ->     ev Append MANIFEST-000004 8 bytes
# ->     ev Sync MANIFEST-000004 size=50: jbd2 +2/+2
# ->     ev NewWritableFile 000004.dbtmp inode 264760
# ->     ev Append 000004.dbtmp 16 bytes
# ->     ev Sync 000004.dbtmp size=16: jbd2 +3/+3
# ->     ev Close 000004.dbtmp size=16
# ->     ev RenameFile(000004.dbtmp, CURRENT): OK
# ->     LOG Delete type=3 #2
# ->     LOG Delete type=0 #3
# ->     ev RemoveFile MANIFEST-000002: OK
# ->     ev RemoveFile 000003.log: OK
# ->     after Open: 000005.log=0#264750 CURRENT=16#264760 LOCK=0#264749 MANIFEST-000004=50#264753
# ->     ev NewWritableFile 000006.log inode 264757
# ->     LOG Level-0 table #7: started
# ->     ev NewWritableFile 000007.ldb inode 264758
# ->     puts done 767 (sync=true); the memtable switched during Put 767
# ->     log 000005.log size=788382
# ->     log 000006.log size=1029
# ->     ev e4 000007.ldb appended 264339 bytes, Flush: OK, size 264339
# ->   crash sysrq: e4: table half written; jbd2 +770/+770 cachestat(d/wb/c) 000007.ldb 65/0/65
# ->   guest rebooted (boot_id changed)
# ->   after the crash:
# ->     files 000005.log=788382#264750 000006.log=1029#264757 000007.ldb=0#264758 CURRENT=16#264760 LOCK=0#264749 MANIFEST-000004=50#264753
# ->     CURRENT: "MANIFEST-000004\n"
# ->     MANIFEST-000004 size=50
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 5; PrevLogNumber: 0; NextFile: 6; LastSeq: 0
# ->       last complete record ends at 50, last good physical record at 50, then 0 bytes
# ->     000005.log size=788382 batches 766 keys 766 seq 1..766
# ->       last complete record ends at 788382, last good physical record at 788382, then 0 bytes
# ->     000006.log size=1029 batches 1 keys 1 seq 767..767
# ->       last complete record ends at 1029, last good physical record at 1029, then 0 bytes
# ->   session 2:
# ->     open reuse_logs=0 create_if_missing=0
# ->       LOG Recovering log #5
# ->       LOG Level-0 table #7: started
# ->       ev NewWritableFile 000007.ldb inode 264758 (existed: inode 264758, size 0)
# ->       ev Sync 000007.ldb size=782877: jbd2 +1/+1
# ->       ev Close 000007.ldb size=782877
# ->       LOG Level-0 table #7: 782877 bytes OK
# ->       LOG Recovering log #6
# ->       LOG Level-0 table #8: started
# ->       ev NewWritableFile 000008.ldb inode 264759
# ->       ev Sync 000008.ldb size=1120: jbd2 +2/+2
# ->       ev Close 000008.ldb size=1120
# ->       LOG Level-0 table #8: 1120 bytes OK
# ->       ev NewWritableFile 000009.log inode 264761
# ->       ev NewWritableFile MANIFEST-000006 inode 264762
# ->       ev Append MANIFEST-000006 7 bytes
# ->       ev Append MANIFEST-000006 28 bytes
# ->       ev Append MANIFEST-000006 7 bytes
# ->       ev Append MANIFEST-000006 80 bytes
# ->       ev Sync MANIFEST-000006 size=122: jbd2 +4/+4
# ->       ev NewWritableFile 000006.dbtmp inode 264763
# ->       ev Append 000006.dbtmp 16 bytes
# ->       ev Sync 000006.dbtmp size=16: jbd2 +5/+5
# ->       ev Close 000006.dbtmp size=16
# ->       ev RenameFile(000006.dbtmp, CURRENT): OK
# ->       LOG Delete type=0 #5
# ->       LOG Delete type=0 #6
# ->       LOG Delete type=3 #4
# ->       ev RemoveFile 000005.log: OK
# ->       ev RemoveFile 000006.log: OK
# ->       ev RemoveFile MANIFEST-000004: OK
# ->       status: OK
# ->       keys 767 k*=767, first k00001, last k00767
# ->       closed
# ->       files 000007.ldb=782877#264758 000008.ldb=1120#264759 000009.log=0#264761 CURRENT=16#264763 LOCK=0#264749 MANIFEST-000006=122#264762
```

</details>

```bash
python3 -c "print(50 + 7 + 22, 79 + 7 + 44, 50 + 7 + 44, 8192 - 5000, 264339 - 256 * 1024, -(-264339 // 4096))"
# -> 79 130 101 3192 2195 65
```

Kết quả E3:

<div align="center">

| | Kill | Sysrq |
|:---|:---|:---|
| Sau crash | MANIFEST 79 byte: 2 record, rồi 29 byte của record cụt (22/44 byte payload) | MANIFEST 50 byte, record cụt mất |
| Chuỗi A, phiên 2 và 3 | OK, 48 key | OK, 48 key |
| Chuỗi B, phiên 2 | OK, `Reusing MANIFEST`, MANIFEST 79 → 130 byte | OK, MANIFEST 50 → 101 byte |
| Chuỗi B, phiên 3 | `Corruption: checksum mismatch` | OK, 51 key |

</div>

- **Sau kill.** MANIFEST dài 79 = 50 + 7 + 22 byte. Table 7 còn nhưng không record nào tham chiếu nó. Hai log có đủ 48 key, dù dòng `crash` in `puts done 47`. `Put` thứ 48 đã ghi và `fdatasync` xong vào log 6, nhưng chưa trả về lúc crash.
- **Sau sysrq.** MANIFEST còn 50 byte. 29 byte của record cụt chỉ nằm trong page cache (`cachestat 1/0/1`, một page bẩn), và không có commit nào sau đó.
- **Chuỗi A.** Phiên 2 dừng lặng lẽ ở record cụt, vì độ dài khai báo vượt quá cuối file. `NextFile` là 6, nên log 5 lại thành table số 7, ghi đè file cũ cùng inode. Log 6 thành table 8, và `MANIFEST-000006` mới thay file có record cụt.
- **Chuỗi B, kill.** Phiên 2 giữ MANIFEST 79 byte và nối record mới 7 + 44 byte ngay sau 29 byte rác. Ở phiên 3, header ở offset 50 khai một FULL dài 44, tức kết thúc ở 101, giờ nằm trong file 130 byte. Bên đọc kiểm CRC trên 22 byte cũ nối với đầu record mới, và CRC sai. Record mới ở offset 79 vẫn nguyên vẹn, parser in `rec @79 ... AddFile: 0 7 47102`, nhưng bên đọc đã bỏ phần còn lại của block. Mọi file còn đủ, và 51 key nằm trong một database không mở được.

Record MANIFEST cụt chỉ thành chỗ hỏng khi byte cụt tới được đĩa. Với env mặc định, header và payload của một record đi xuống bằng một `write()` ([mục 2.1](#21-block-mảnh-và-trailer)). Vì vậy kill không cắt đôi được record, còn ở E3 sysrq thì cả record mất. Đường còn lại là short write. E3b cho thấy short write có thật khi filesystem đầy. Trên tmpfs `size=64k`, `write(10000)` trả về 3192, đúng phần còn lại của page cuối, và lần gọi sau trả `ENOSPC`. Một ext4 1 MiB trên loop device cho cùng con số 3192. Filesystem nhỏ này không có journal, vì mkfs báo `Filesystem too small for a journal`. Khi `write()` ghi thiếu, `WriteUnbuffered` gọi tiếp cho phần còn lại ([`util/env_posix.cc` dòng 332-345](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L332-L345)). Lần sau trả `ENOSPC`, `LogAndApply` ghi `MANIFEST write: ...` vào `LOG` và trả lỗi ([`db/version_set.cc` dòng 829-831](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L829-L831)). Các byte đã ghi nằm lại trong file. Chuỗi từ lỗi tới file này suy ra từ source, lab không đo.

Kết quả E4:

- **Sau kill.** `000007.ldb` dài 264339 byte, 65 page bẩn, chưa Sync. MANIFEST vẫn 50 byte và không nhắc tới table 7. Hai log có đủ 767 key.
- **Sau sysrq.** `000007.ldb` còn tên nhưng 0 byte. Entry thư mục đã commit, còn data chưa từng được ghi xuống, vì `delalloc` chưa cấp block và không có Sync.
- **Phiên 2.** `NextFile` là 6, nên log 5 lại thành table số 7. `NewWritableFile` in `existed: ... size 264339` (sysrq: `size 0`), và file cũ bị mở với `O_TRUNC` rồi ghi thành 782877 byte. Table dở không bị `RemoveObsoleteFiles` xoá, mà bị ghi đè vì số của nó được cấp lại trước khi lệnh xoá chạy. 767 key, đúng bằng 767 `Put` đã trả về.

Table chỉ được tham chiếu sau khi đã Sync ([`db/builder.cc` dòng 51-53](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L51-L53)) và `LogAndApply` đã ghi edit của nó. `WriteLevel0Table` chỉ thêm `AddFile` khi `BuildTable` thành công ([`db/db_impl.cc` dòng 519-539](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L519-L539)). `LogAndApply` chỉ cài version mới sau khi record đã được ghi và MANIFEST đã Sync ([`db/version_set.cc` dòng 822-845](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L822-L845)). Vì vậy một table ghi dở không bao giờ vào version, và lần mở sau ghi lại nó từ log.

### 5.4. Đuôi log và `reuse_logs` sau OS crash

Mục 4 dựng đuôi log hỏng bằng tay. Lab E6 xem OS crash thật để lại đuôi nào. Writer mở database mới với `write_buffer_size = 1 GiB` và `reuse_logs = true`, rồi cứ 50 ms ghi một batch 100000 byte với `sync=false`. Write buffer lớn để không có lần chuyển memtable nào, nên mọi batch nằm trong log 3. Guest bị sysrq sau T = 45, 60 và 75 s. Output là khối `== E6` của lab ở mục 5.1. Mỗi batch có payload 100024 byte, thành bốn hay năm record vật lý FIRST, MIDDLE, ..., LAST.

<div align="center">

| T | Batch đã trả OK | Batch còn | Cỡ log trước crash | Cỡ log sau crash | Đuôi |
|:---|---:|---:|---:|---:|:---|
| 45 | 901 | 512 | 90147188 | 51228672 | 1859 byte 0 tới biên page |
| 60 | 1201 | 102 | 120162900 | 10207232 | FIRST cụt, 1886 trong 18270 byte payload |
| 75 | 1501 | 613 | 150178612 | 61333504 | FIRST cụt, 1397 trong 9589 byte payload |

</div>

Cỡ log sau crash là bội của 4096 ở cả ba lần. Bảng dưới đây đọc hai mốc từ các dòng `t=` của khối `== E6`, mỗi dòng cách nhau 5 s, mỗi giá trị T một lần chạy. Commit jbd2 cuối là khoảng mà số đầu của `jbd2` tăng lần cuối. Writeback là khoảng mà số page bẩn, số đầu của `pages`, giảm dù writer vẫn ghi.

<div align="center">

| T | Commit jbd2 cuối | Writeback cuối trước commit đó | Batch còn | Batch còn cuối ghi ở |
|:---|:---|:---|---:|---:|
| 45 | t=30 tới 35 s (+0 thành +1) | t=25 tới 30 s (9723 thành 2175) | 512 | khoảng 25.6 s |
| 60 | t=30 tới 35 s (+0 thành +1) | t=5 tới 10 s (2468 thành 2419) | 102 | khoảng 5.1 s |
| 75 | t=60 tới 65 s (+1 thành +2) | t=30 tới 35 s (12239 thành 2151) | 613 | khoảng 30.65 s |

</div>

Batch thứ n được ghi ở khoảng t = 0.05n s, vì dòng `t=5.0s` đã có 101 batch. Cột cuối khớp cột writeback ở cả ba lần: cỡ trên đĩa là phần data đã writeback trước commit cuối. Ở T=60, writeback kế tiếp chạy giữa t=35 và 40 s (14633 thành 2052), sau commit, và không commit nào ghi lại nó. Ở T=75, một writeback khác chạy trong cùng khoảng t=60 tới 65 s với commit cuối. Thứ tự hai việc trong cùng một khoảng 5 s không đo được, nhưng con số 613 batch cho thấy data của lần writeback đó chưa được commit. Crash ở T=60 vì vậy mất mọi batch đã trả OK sau khoảng t=5.1 s, tức gần 55 s cuối:

```bash
python3 -c "print(12 + 1 + 1 + 7 + 3 + 100000, [round(n * 0.05, 2) for n in (512, 102, 613)], round(60 - 102 * 0.05, 2), 7 + 12 + 1 + 1 + 3 + 2 + 1000)"
# -> 100024 [25.6, 5.1, 30.65] 54.9 1026
```

Các số in ra lần lượt là payload của một batch, thời điểm ghi batch còn cuối ở ba lần, cửa sổ mất ở T=60, và độ dài một record của E6b dưới đây. Payload gồm header 12 byte, tag, độ dài key, key 7 byte, độ dài value 3 byte và value. Record của E6b gồm header 7 byte, header batch 12 byte, tag, độ dài key, key 3 byte, độ dài value 2 byte và value 1000 byte.

Hai loại đuôi là hai ca của mục 4. Đuôi T=45 giống D3: header toàn 0 ở offset 51226813, rồi byte 0 tới hết page. Đuôi T=60 và T=75 giống D2: một mảnh FIRST bị cắt ở biên page.

Sau đó lab chạy chuỗi phiên của mục 4 trên bốn bản chép. Phiên 2 mở lại, ghi `n1`, `n2`, `n3` (372 byte), rồi đóng sạch. Phiên 3 mở lại lần nữa. Bốn biến thể là V1 (`reuse_logs` và `paranoid_checks` bật), V2 (chỉ `reuse_logs`), V3 (chỉ `paranoid_checks`) và V4 (mặc định). Ở cả ba giá trị T, V1 và V2 mở OK nhưng `n1`-`n3` mất, không có dòng `LOG` nào. V3 và V4 mở OK và còn `n1`-`n3`. Offset trong Output cho biết lý do:

```bash
python3 -c "
print(51226813 % 32768, 51228672 % 32768)
print(10205339 % 32768, 10205339 % 32768 + 7 + 18270, 10207232 % 32768, 10207604 % 32768)"
# -> 10429 12288
# -> 14491 32768 16384 16756
```

- **T=45.** Header toàn 0 ở offset 10429 của block, và `n1` bắt đầu ở 12288 cùng block. Bên đọc bỏ phần còn lại của block mà không báo, kéo theo `n1`-`n3`.
- **T=60.** Mảnh FIRST ở offset 14491 khai 18270 byte, tức kéo tới hết block. Sau phiên 2, block mới có 16756 byte, nên record vẫn vượt quá cuối file, và bên đọc trả `kEof` mà không báo. T=75 giống vậy.

372 byte chưa lấp đầy block. Lab E6b chạy lại cả thí nghiệm, kể cả ba lần OS crash, nên đuôi sau crash khác E6. Phiên 2 ghi 40 key `n01`-`n40`, mỗi key value 1000 byte. Mỗi record dài 1026 byte, nên 40 record vượt qua hết block chứa đuôi hỏng. E6b chỉ chạy V1, V2 và V4. Ở E6, V3 cho cùng kết quả với V4, vì khi tắt `reuse_logs`, phiên 2 đọc đuôi cụt qua các nhánh im lặng ở cuối file rồi ghi `n` vào log mới.

<details>
<summary>Output</summary>

```bash
SSH='ssh -p <port> lab@<vm>' bash crashpoints.sh e6
# -> == E6b: reuse_logs chain after a real OS crash, session 2 writes 40 x 1000 B
# -> -- E6b T=45
# ->   t=5.0s batches=101 000003.log size=10105287 pages=2468/0/2468 jbd2 +0/+0
# ->   t=10.0s batches=201 000003.log size=20110522 pages=2272/0/4910 jbd2 +0/+0
# ->   t=15.0s batches=301 000003.log size=30115764 pages=4715/0/7353 jbd2 +0/+0
# ->   t=20.0s batches=401 000003.log size=40120999 pages=7158/0/9796 jbd2 +0/+0
# ->   t=25.0s batches=501 000003.log size=50126234 pages=2101/0/12238 jbd2 +0/+0
# ->   t=30.0s batches=601 000003.log size=60131476 pages=4544/0/14681 jbd2 +0/+0
# ->   t=35.0s batches=701 000003.log size=70136711 pages=6987/0/17124 jbd2 +1/+1
# ->   t=40.0s batches=801 000003.log size=80141946 pages=9429/0/19566 jbd2 +1/+1
# ->   t=45.0s batches=901 000003.log size=90147188 pages=11872/0/22009 jbd2 +1/+1
# ->   end t=45.0s batches=901 last=b000901 000003.log size=90147188 pages=11872/0/22009 jbd2 +1/+1
# ->   ready
# ->   crash sysrq: 3.1 ms after the last Put; jbd2 +1/+1
# ->   guest rebooted (boot_id changed)
# ->   files 000003.log=41525248#264893 CURRENT=16#264892 LOCK=0#264888 MANIFEST-000001=41#264891
# ->   log 000003.log size=41525248 mod4096=0 mod32768=8192
# ->     physical ok: FULL 0 FIRST 415 MIDDLE 852 LAST 415 | batches 415 end at 41521734
# ->     junk at 41521734: 3514 bytes, all zero (zero header (type 0, length 0))
# ->     last complete record ends at 41521734, last good physical record at 41521734, then 3514 bytes, all zero
# ->     02799fd0  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# ->     02799fe0  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# ->     02799ff0  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# ->   TAIL zero header (type 0, length 0)
# ->   -- v1 reuse_logs=1 paranoid_checks=1, session 2
# ->       LOG Reusing MANIFEST e6-45.v1/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-45.v1/000003.log
# ->       status: OK
# ->       batches b*: 415, largest b000415
# ->       log 000003.log size before the n Puts: 41525248 (block 1267 + 8192)
# ->       40 Puts n01..n40 (1000 B, sync=false), errors 0
# ->       n01 41525248 (block 1267 + 8192) .. 41526274; n40 41565269 (block 1268 + 15445) .. 41566295
# ->       n records crossing a block boundary: n24 41548846..41549879
# ->       closed; 000003.log size=41566295 (block 1268 + 16471)
# ->   -- v1 session 3
# ->       LOG Reusing MANIFEST e6-45.v1/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG e6-45.v1/000003.log: dropping 48 bytes; Corruption: missing start of fragmented record(2)
# ->       status: Corruption: missing start of fragmented record(2)
# ->   -- v2 reuse_logs=1 paranoid_checks=0, session 2
# ->       LOG Reusing MANIFEST e6-45.v2/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-45.v2/000003.log
# ->       status: OK
# ->       batches b*: 415, largest b000415
# ->       log 000003.log size before the n Puts: 41525248 (block 1267 + 8192)
# ->       40 Puts n01..n40 (1000 B, sync=false), errors 0
# ->       n01 41525248 (block 1267 + 8192) .. 41526274; n40 41565269 (block 1268 + 15445) .. 41566295
# ->       n records crossing a block boundary: n24 41548846..41549879
# ->       closed; 000003.log size=41566295 (block 1268 + 16471)
# ->   -- v2 session 3
# ->       LOG Reusing MANIFEST e6-45.v2/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG (ignoring error) e6-45.v2/000003.log: dropping 48 bytes; Corruption: missing start of fragmented record(2)
# ->       LOG Reusing old log e6-45.v2/000003.log
# ->       status: OK
# ->       batches b*: 415, largest b000415
# ->       n present (16 of 40): n25-n40
# ->   -- v4 reuse_logs=0 paranoid_checks=0, session 2
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #3: started
# ->       LOG Level-0 table #3: 41525771 bytes OK
# ->       LOG Delete type=3 #1
# ->       LOG Delete type=0 #3
# ->       status: OK
# ->       batches b*: 415, largest b000415
# ->       log 000004.log size before the n Puts: 0 (block 0 + 0)
# ->       40 Puts n01..n40 (1000 B, sync=false), errors 0
# ->       n01 0 (block 0 + 0) .. 1026; n40 40021 (block 1 + 7253) .. 41047
# ->       n records crossing a block boundary: n32 31806..32839
# ->       closed; 000004.log size=41047 (block 1 + 8279)
# ->   -- v4 session 3
# ->       LOG Recovering log #4
# ->       LOG Level-0 table #6: started
# ->       LOG Level-0 table #6: 40891 bytes OK
# ->       LOG Delete type=0 #4
# ->       LOG Delete type=3 #2
# ->       status: OK
# ->       batches b*: 415, largest b000415
# ->       n present (40 of 40): n01-n40
# -> -- E6b T=60
# ->   t=5.0s batches=101 000003.log size=10105287 pages=2468/0/2468 jbd2 +0/+0
# ->   t=10.0s batches=201 000003.log size=20110522 pages=2321/0/4910 jbd2 +0/+0
# ->   t=15.0s batches=301 000003.log size=30115764 pages=4764/0/7353 jbd2 +0/+0
# ->   t=20.0s batches=401 000003.log size=40120999 pages=7207/0/9796 jbd2 +0/+0
# ->   t=25.0s batches=501 000003.log size=50126234 pages=9649/0/12238 jbd2 +0/+0
# ->   t=30.0s batches=601 000003.log size=60131476 pages=12092/0/14681 jbd2 +0/+0
# ->   t=35.0s batches=701 000003.log size=70136711 pages=14535/0/17124 jbd2 +1/+1
# ->   t=40.0s batches=801 000003.log size=80141946 pages=1955/0/19566 jbd2 +1/+1
# ->   t=45.0s batches=901 000003.log size=90147188 pages=4398/0/22009 jbd2 +1/+1
# ->   t=50.0s batches=1001 000003.log size=100152423 pages=6841/0/24452 jbd2 +1/+1
# ->   t=55.0s batches=1101 000003.log size=110157658 pages=9283/0/26894 jbd2 +1/+1
# ->   t=60.0s batches=1201 000003.log size=120162900 pages=11726/0/29337 jbd2 +1/+1
# ->   end t=60.0s batches=1201 last=b001201 000003.log size=120162900 pages=11726/0/29337 jbd2 +1/+1
# ->   ready
# ->   crash sysrq: 3.5 ms after the last Put; jbd2 +1/+1
# ->   guest rebooted (boot_id changed)
# ->   files 000003.log=10608640#264893 CURRENT=16#264892 LOCK=0#264888 MANIFEST-000001=41#264891
# ->   log 000003.log size=10608640 mod4096=0 mod32768=24576
# ->     physical ok: FULL 0 FIRST 106 MIDDLE 217 LAST 106 | batches 106 end at 10605547
# ->     junk at 10605547: 3093 bytes, not all zero (FIRST payload cut by EOF (3086 of 11278))
# ->     last complete record ends at 10605547, last good physical record at 10605547, then 3093 bytes, not all zero
# ->     00a1dfd0  64 64 64 64 64 64 64 64 64 64 64 64 64 64 64 64
# ->     00a1dfe0  64 64 64 64 64 64 64 64 64 64 64 64 64 64 64 64
# ->     00a1dff0  64 64 64 64 64 64 64 64 64 64 64 64 64 64 64 64
# ->   TAIL FIRST payload cut by EOF (3086 of 11278)
# ->   -- v1 reuse_logs=1 paranoid_checks=1, session 2
# ->       LOG Reusing MANIFEST e6-60.v1/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-60.v1/000003.log
# ->       status: OK
# ->       batches b*: 106, largest b000106
# ->       log 000003.log size before the n Puts: 10608640 (block 323 + 24576)
# ->       40 Puts n01..n40 (1000 B, sync=false), errors 0
# ->       n01 10608640 (block 323 + 24576) .. 10609666; n40 10648661 (block 324 + 31829) .. 10649694
# ->       n records crossing a block boundary: n08 10615822..10616855 n40 10648661..10649694
# ->       closed; 000003.log size=10649694 (block 325 + 94)
# ->   -- v1 session 3
# ->       LOG Reusing MANIFEST e6-60.v1/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG e6-60.v1/000003.log: dropping 11285 bytes; Corruption: checksum mismatch
# ->       LOG e6-60.v1/000003.log: dropping 16 bytes; Corruption: missing start of fragmented record(2)
# ->       status: Corruption: checksum mismatch
# ->   -- v2 reuse_logs=1 paranoid_checks=0, session 2
# ->       LOG Reusing MANIFEST e6-60.v2/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-60.v2/000003.log
# ->       status: OK
# ->       batches b*: 106, largest b000106
# ->       log 000003.log size before the n Puts: 10608640 (block 323 + 24576)
# ->       40 Puts n01..n40 (1000 B, sync=false), errors 0
# ->       n01 10608640 (block 323 + 24576) .. 10609666; n40 10648661 (block 324 + 31829) .. 10649694
# ->       n records crossing a block boundary: n08 10615822..10616855 n40 10648661..10649694
# ->       closed; 000003.log size=10649694 (block 325 + 94)
# ->   -- v2 session 3
# ->       LOG Reusing MANIFEST e6-60.v2/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG (ignoring error) e6-60.v2/000003.log: dropping 11285 bytes; Corruption: checksum mismatch
# ->       LOG (ignoring error) e6-60.v2/000003.log: dropping 16 bytes; Corruption: missing start of fragmented record(2)
# ->       LOG Reusing old log e6-60.v2/000003.log
# ->       status: OK
# ->       batches b*: 106, largest b000106
# ->       n present (32 of 40): n09-n40
# ->   -- v4 reuse_logs=0 paranoid_checks=0, session 2
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #3: started
# ->       LOG Level-0 table #3: 10606613 bytes OK
# ->       LOG Delete type=3 #1
# ->       LOG Delete type=0 #3
# ->       status: OK
# ->       batches b*: 106, largest b000106
# ->       log 000004.log size before the n Puts: 0 (block 0 + 0)
# ->       40 Puts n01..n40 (1000 B, sync=false), errors 0
# ->       n01 0 (block 0 + 0) .. 1026; n40 40021 (block 1 + 7253) .. 41047
# ->       n records crossing a block boundary: n32 31806..32839
# ->       closed; 000004.log size=41047 (block 1 + 8279)
# ->   -- v4 session 3
# ->       LOG Recovering log #4
# ->       LOG Level-0 table #6: started
# ->       LOG Level-0 table #6: 40891 bytes OK
# ->       LOG Delete type=0 #4
# ->       LOG Delete type=3 #2
# ->       status: OK
# ->       batches b*: 106, largest b000106
# ->       n present (40 of 40): n01-n40
# -> -- E6b T=75
# ->   t=5.0s batches=101 000003.log size=10105287 pages=2468/0/2468 jbd2 +0/+0
# ->   t=10.0s batches=201 000003.log size=20110522 pages=2370/0/4910 jbd2 +0/+0
# ->   t=15.0s batches=301 000003.log size=30115764 pages=4813/0/7353 jbd2 +0/+0
# ->   t=20.0s batches=401 000003.log size=40120999 pages=7256/0/9796 jbd2 +0/+0
# ->   t=25.0s batches=501 000003.log size=50126234 pages=9698/0/12238 jbd2 +0/+0
# ->   t=30.0s batches=601 000003.log size=60131476 pages=12141/0/14681 jbd2 +0/+0
# ->   t=35.0s batches=701 000003.log size=70136711 pages=2078/0/17124 jbd2 +1/+1
# ->   t=40.0s batches=801 000003.log size=80141946 pages=4520/0/19566 jbd2 +1/+1
# ->   t=45.0s batches=901 000003.log size=90147188 pages=6963/0/22009 jbd2 +1/+1
# ->   t=50.0s batches=1001 000003.log size=100152423 pages=9406/0/24452 jbd2 +1/+1
# ->   t=55.0s batches=1101 000003.log size=110157658 pages=11848/0/26894 jbd2 +1/+1
# ->   t=60.0s batches=1201 000003.log size=120162900 pages=14291/0/29337 jbd2 +1/+1
# ->   t=65.0s batches=1301 000003.log size=130168135 pages=1735/0/31780 jbd2 +2/+2
# ->   t=70.0s batches=1401 000003.log size=140173370 pages=4178/0/34223 jbd2 +2/+2
# ->   t=75.0s batches=1501 000003.log size=150178612 pages=6620/0/36665 jbd2 +2/+2
# ->   end t=75.0s batches=1501 last=b001501 000003.log size=150178612 pages=6620/0/36665 jbd2 +2/+2
# ->   ready
# ->   crash sysrq: 4.8 ms after the last Put; jbd2 +2/+2
# ->   guest rebooted (boot_id changed)
# ->   files 000003.log=61632512#264893 CURRENT=16#264892 LOCK=0#264888 MANIFEST-000001=41#264891
# ->   log 000003.log size=61632512 mod4096=0 mod32768=28672
# ->     physical ok: FULL 0 FIRST 616 MIDDLE 1264 LAST 616 | batches 616 end at 61632256
# ->     junk at 61632256: 256 bytes, not all zero (FIRST payload cut by EOF (249 of 4345))
# ->     last complete record ends at 61632256, last good physical record at 61632256, then 256 bytes, not all zero
# ->     03ac6fd0  74 74 74 74 74 74 74 74 74 74 74 74 74 74 74 74
# ->     03ac6fe0  74 74 74 74 74 74 74 74 74 74 74 74 74 74 74 74
# ->     03ac6ff0  74 74 74 74 74 74 74 74 74 74 74 74 74 74 74 74
# ->   TAIL FIRST payload cut by EOF (249 of 4345)
# ->   -- v1 reuse_logs=1 paranoid_checks=1, session 2
# ->       LOG Reusing MANIFEST e6-75.v1/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-75.v1/000003.log
# ->       status: OK
# ->       batches b*: 616, largest b000616
# ->       log 000003.log size before the n Puts: 61632512 (block 1880 + 28672)
# ->       40 Puts n01..n40 (1000 B, sync=false), errors 0
# ->       n01 61632512 (block 1880 + 28672) .. 61633538; n40 61672540 (block 1882 + 3164) .. 61673566
# ->       n records crossing a block boundary: n04 61635590..61636623 n36 61668429..61669462
# ->       closed; 000003.log size=61673566 (block 1882 + 4190)
# ->   -- v1 session 3
# ->       LOG Reusing MANIFEST e6-75.v1/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG e6-75.v1/000003.log: dropping 4352 bytes; Corruption: checksum mismatch
# ->       LOG e6-75.v1/000003.log: dropping 8 bytes; Corruption: missing start of fragmented record(2)
# ->       status: Corruption: checksum mismatch
# ->   -- v2 reuse_logs=1 paranoid_checks=0, session 2
# ->       LOG Reusing MANIFEST e6-75.v2/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG Reusing old log e6-75.v2/000003.log
# ->       status: OK
# ->       batches b*: 616, largest b000616
# ->       log 000003.log size before the n Puts: 61632512 (block 1880 + 28672)
# ->       40 Puts n01..n40 (1000 B, sync=false), errors 0
# ->       n01 61632512 (block 1880 + 28672) .. 61633538; n40 61672540 (block 1882 + 3164) .. 61673566
# ->       n records crossing a block boundary: n04 61635590..61636623 n36 61668429..61669462
# ->       closed; 000003.log size=61673566 (block 1882 + 4190)
# ->   -- v2 session 3
# ->       LOG Reusing MANIFEST e6-75.v2/MANIFEST-000001
# ->       LOG Recovering log #3
# ->       LOG (ignoring error) e6-75.v2/000003.log: dropping 4352 bytes; Corruption: checksum mismatch
# ->       LOG (ignoring error) e6-75.v2/000003.log: dropping 8 bytes; Corruption: missing start of fragmented record(2)
# ->       LOG Reusing old log e6-75.v2/000003.log
# ->       status: OK
# ->       batches b*: 616, largest b000616
# ->       n present (36 of 40): n05-n40
# ->   -- v4 reuse_logs=0 paranoid_checks=0, session 2
# ->       LOG Recovering log #3
# ->       LOG Level-0 table #3: started
# ->       LOG Level-0 table #3: 61638233 bytes OK
# ->       LOG Delete type=3 #1
# ->       LOG Delete type=0 #3
# ->       status: OK
# ->       batches b*: 616, largest b000616
# ->       log 000004.log size before the n Puts: 0 (block 0 + 0)
# ->       40 Puts n01..n40 (1000 B, sync=false), errors 0
# ->       n01 0 (block 0 + 0) .. 1026; n40 40021 (block 1 + 7253) .. 41047
# ->       n records crossing a block boundary: n32 31806..32839
# ->       closed; 000004.log size=41047 (block 1 + 8279)
# ->   -- v4 session 3
# ->       LOG Recovering log #4
# ->       LOG Level-0 table #6: started
# ->       LOG Level-0 table #6: 40891 bytes OK
# ->       LOG Delete type=0 #4
# ->       LOG Delete type=3 #2
# ->       status: OK
# ->       batches b*: 616, largest b000616
# ->       n present (40 of 40): n01-n40
# -> == E6b summary: T | tail after reboot | variant: session 3 status, n present
# -> T=45 tail: zero header (type 0, length 0)
# ->   v1 Corruption: missing start of fragmented record(2), n present -
# ->   v2 OK, n present 16: n25-n40
# ->   v4 OK, n present 40: n01-n40
# -> T=60 tail: FIRST payload cut by EOF (3086 of 11278)
# ->   v1 Corruption: checksum mismatch, n present -
# ->   v2 OK, n present 32: n09-n40
# ->   v4 OK, n present 40: n01-n40
# -> T=75 tail: FIRST payload cut by EOF (249 of 4345)
# ->   v1 Corruption: checksum mismatch, n present -
# ->   v2 OK, n present 36: n05-n40
# ->   v4 OK, n present 40: n01-n40
```

</details>

```bash
python3 -c "
B = 32768
for T, bad, ln, n1, cross in [(45, 41521734, 0, 41525248, 41548846), (60, 10605547, 11278, 10608640, 10615822), (75, 61632256, 4345, 61632512, 61635590)]:
  last = cross + 1033 - (cross // B + 1) * B
  print(T, bad // B, bad % B, bad % B + 7 + ln if ln else '-', n1 // B, n1 % B, cross // B, last - 7, 7 + ln if ln else '-')"
# -> 45 1267 4678 - 1267 8192 1267 48 -
# -> 60 323 21483 32768 323 24576 323 16 11285
# -> 75 1880 28416 32768 1880 28672 1880 8 4352
```

Các cột là: T, block chứa chỗ hỏng, offset trong block, chỗ kết thúc mà mảnh FIRST cụt khai, block và offset của `n01`, block nơi record vắt qua biên bắt đầu, độ dài payload của mảnh LAST ở block sau, và số byte bên đọc bỏ khi CRC sai. Record vắt qua biên dài 1033 byte, vì thêm một header 7 byte.

<div align="center">

| T | Đuôi sau crash | V1, phiên 3 | V2, phiên 3 | V4, phiên 3 |
|:---|:---|:---|:---|:---|
| 45 | 415 batch nguyên, rồi 3514 byte 0 | `Corruption: missing start of fragmented record(2)` | OK, còn `n25`-`n40` (16/40) | OK, 40/40 |
| 60 | 106 batch nguyên, rồi FIRST cụt 3086/11278 | `Corruption: checksum mismatch` | OK, còn `n09`-`n40` (32/40) | OK, 40/40 |
| 75 | 616 batch nguyên, rồi FIRST cụt 249/4345 | `Corruption: checksum mismatch` | OK, còn `n05`-`n40` (36/40) | OK, 40/40 |

</div>

- **T=45.** Header toàn 0 ở offset 4678 của block 1267 làm bên đọc bỏ lặng lẽ phần còn lại của block, gồm `n01`-`n23`. `n24` bắt đầu trong block 1267, và mảnh LAST 48 byte của nó nằm ở đầu block 1268. Mảnh mồ côi này bị báo `missing start of fragmented record(2)`, nên V1 lỗi `Open` như ở T=60 và T=75. Với header toàn 0, bên đọc luôn bỏ phần còn lại của block, dù phiên 2 đã ghi record mới vào đó. Record vắt qua biên thì để lại một chỗ hỏng có báo ở block sau.
- **T=60.** Mảnh FIRST cụt ở offset 21483 của block 323 khai tới hết block. `n01`-`n07` nằm sau nó trong cùng block, và `n08` vắt sang block 324. Ở phiên 3, block 323 đã đầy, nên bên đọc đọc đủ độ dài khai báo và kiểm CRC trên byte của các record `n`. CRC sai, bên đọc báo `dropping 11285 bytes; Corruption: checksum mismatch` (7 + 11278) và bỏ phần còn lại của block. Ở block 324, mảnh LAST của `n08` không có FIRST, nên bị báo `missing start of fragmented record(2)` với 16 byte. V1 dừng ở lỗi đầu tiên, `Open` lỗi. V2 mất `n01`-`n08`. T=75 giống vậy với 4352 và 8 byte.
- **V4.** Phiên 2 replay log cũ thành table 3, xoá log 3, và ghi `n01`-`n40` vào log mới từ offset 0. Đủ 40 key ở cả ba lần.

Trong phạm vi lab, một lần OS crash với `sync=false` để lại đuôi log cụt ở biên page. Với `reuse_logs` bật, đuôi đó làm mất dữ liệu của phiên chạy sau, phiên đã đóng sạch. Lượng mất tuỳ chỗ đuôi nằm trong block: 24, 8 và 4 trong 40 key ở ba lần chạy. Bật thêm `paranoid_checks` thì `Open` lỗi ở cả ba lần. Tắt `reuse_logs` thì phiên 2 thay log cũ bằng table và log mới, và cả 40 key còn.

## 6. `RepairDB`

`RepairDB` dựng lại database khi `Open` lỗi, chỉ từ các log và table còn trong thư mục ([`include/leveldb/db.h` dòng 158-163](https://github.com/google/leveldb/blob/1.23/include/leveldb/db.h#L158-L163)). Nó không đọc MANIFEST nào. Comment đầu file liệt kê ý định ([`db/repair.cc` dòng 5-25](https://github.com/google/leveldb/blob/1.23/db/repair.cc#L5-L25)), và [`Run`](https://github.com/google/leveldb/blob/1.23/db/repair.cc#L70-L90) làm bốn bước:

1. **`FindFiles`** (dòng 98-129) liệt kê thư mục bằng `GetChildren`. Tên MANIFEST được ghi lại để chuyển đi sau, và số của chúng không được tính. Mọi file khác có tên hợp lệ nâng `next_file_number_` lên số của nó cộng một. Log và table được ghi vào hai danh sách, theo thứ tự `GetChildren` trả về.
2. **`ConvertLogFilesToTables`** (dòng 131-141) đọc từng log theo thứ tự đó, không sắp xếp. `DBImpl::Recover` thì sắp log theo số trước khi replay ([`db/db_impl.cc` dòng 363-364](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L363-L364)). Mỗi log được đọc vào một memtable rồi ghi thành table bằng `BuildTable`, có Sync ([`db/builder.cc` dòng 51-53](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L51-L53)). Table mới lấy số `next_file_number_++` (dòng 204), nên số của table đổi theo thứ tự `readdir` của từng lần chạy. Table rỗng không được thêm (dòng 210-213). Log luôn bị chuyển vào thư mục con `lost/`, kể cả khi chuyển đổi lỗi (dòng 139).
3. **`ExtractMetaData`** gọi `ScanTable` cho từng table (dòng 221-292). Nó duyệt mọi entry để lấy key nhỏ nhất, key lớn nhất và sequence lớn nhất. Table nào làm iterator báo lỗi thì đi qua `RepairTable` (dòng 294-346). Các entry đọc được chép sang một table mới, và bản gốc vào `lost/`. Bản chép chỉ đổi tên đè lên tên cũ khi chép được ít nhất một entry và không bước nào lỗi (dòng 334-342). Nó chỉ bị xoá khi có bước lỗi (dòng 343-345).
4. **`WriteDescriptor`** (dòng 348-406) viết một record duy nhất: comparator, `LogNumber 0`, `NextFile` bằng `next_file_number_`, `LastSeq` bằng sequence lớn nhất của mọi table, và một `AddFile` ở level 0 cho mỗi table. Record được ghi vào `000001.dbtmp` rồi chỉ `Close`, không Sync. Các MANIFEST cũ vào `lost/`, file tạm đổi tên thành `MANIFEST-000001`, và `SetCurrentFile(1)` cho `CURRENT` trỏ tới nó.

Mục 6.1 xem bốn bước này trên hai ca mà `Open` không qua được: mất `CURRENT` và MANIFEST hỏng. Bốn bước cũng để lại năm hệ quả, mỗi hệ quả một mục con từ 6.2 tới 6.6. Đó là log không được kiểm checksum, key đã xoá có thể sống lại, mọi table vào level 0, table hỏng mất cả block, và không có `LOCK`. Mục 6.7 crash ngay sau `RepairDB` trong VM của mục 5.

### 6.1. Mất `CURRENT` và MANIFEST hỏng

Lab F chạy bảy ca F1-F7. Chương trình chính có nhiều lệnh con: dựng một ca, chạy `RepairDB`, hay mở database rồi in số file mỗi level, các key và `Get`. `LOG` của mọi lần chạy đi qua một `Logger` in ra stdout, với tiền tố `repair-LOG` hay `open-LOG`. Script chép thư mục, xoá `CURRENT`, lật một bit bằng Python và dump file bằng `leveldbutil`. Hai file dùng chung ba Output: Output đầu là F1, F2, F3, F4, F6, Output ở mục 6.4 là F5, Output ở mục 6.6 là F7.

<details>
<summary>Code (rp.cpp)</summary>

```cpp
// rp.cpp: lab tool for RepairDB in LevelDB 1.23. Each subcommand builds one
// case, runs RepairDB, or opens the database and prints what is readable.
// LOG lines go to stdout through a Logger without timestamp or thread id.
// Build and run (run.sh drives the cases):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     rp.cpp leveldb-1.23/build/libleveldb.a -o rp
//   bash run.sh f1 f2 f3 f4 f6 ; bash run.sh f5 ; bash run.sh f7
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "db/snapshot.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

namespace fs = std::filesystem;

class print_logger : public leveldb::Logger {
 public:
  explicit print_logger(const char* tag) : tag_(tag) {}
  void Logv(const char* fmt, va_list ap) override {
    if (tag_ == nullptr) return;
    char buf[4096];
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    std::string s(buf);
    while (!s.empty() && s.back() == '\n') s.pop_back();
    std::printf("%s %s\n", tag_, s.c_str());
  }

 private:
  const char* tag_;
};

static print_logger quiet_log(nullptr);
static print_logger repair_log("  repair-LOG:");
static print_logger open_log("  open-LOG:");
static print_logger p1_log("  P1-LOG:");

static leveldb::Options make_options(leveldb::Logger* log) {
  leveldb::Options o;
  o.compression = leveldb::kNoCompression;
  o.info_log = log;
  return o;
}

static void check(const leveldb::Status& s, const char* what) {
  if (!s.ok()) {
    std::printf("%s: %s\n", what, s.ToString().c_str());
    std::exit(1);
  }
}

static leveldb::DB* open_db(const std::string& dir, leveldb::Options o) {
  leveldb::DB* db = nullptr;
  check(leveldb::DB::Open(o, dir, &db), "open");
  return db;
}

static std::string value_of(char tag, int i) {
  char unit[8];
  std::snprintf(unit, sizeof(unit), "%c%03d.", tag, i);
  std::string v;
  while (v.size() < 1000) v += unit;
  return v;
}

static std::string levels(leveldb::DB* db) {
  std::string out;
  for (int l = 0; l < 7; l++) {
    std::string n;
    db->GetProperty("leveldb.num-files-at-level" + std::to_string(l), &n);
    if (l > 0) out += " ";
    out += "L" + std::to_string(l) + "=" + n;
  }
  return out;
}

// Waits until stats, file counts and the directory listing (names and sizes)
// stay the same for 3 s, i.e. no background compaction is writing.
static void wait_quiet(leveldb::DB* db, const std::string& dir) {
  std::string last;
  int same = 0;
  while (same < 6) {
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    std::string now;
    db->GetProperty("leveldb.stats", &now);
    now += levels(db);
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
      now += e.path().filename().string() + ":" + std::to_string(e.file_size(ec)) + " ";
    }
    if (now == last) {
      same++;
    } else {
      same = 0;
      last = now;
    }
  }
}

static void print_stats(leveldb::DB* db) {
  std::string st;
  db->GetProperty("leveldb.stats", &st);
  size_t pos = 0;
  while (pos < st.size()) {
    size_t nl = st.find('\n', pos);
    if (nl == std::string::npos) nl = st.size();
    std::printf("  %s\n", st.substr(pos, nl - pos).c_str());
    pos = nl + 1;
  }
}

static std::string show(const std::string& v) {
  if (v.size() > 40) return std::to_string(v.size()) + " bytes";
  std::string out = "\"";
  for (unsigned char c : v) {
    if (c >= 0x20 && c < 0x7f) {
      out += static_cast<char>(c);
    } else {
      char hex[8];
      std::snprintf(hex, sizeof(hex), "\\x%02x", c);
      out += hex;
    }
  }
  return out + "\"";
}

static std::string status_text(const leveldb::Status& s) {
  if (s.IsNotFound()) return "NotFound";
  return s.ToString();
}

// ---- builders --------------------------------------------------------------

static void build_f1(const std::string& dir) {
  leveldb::Options o = make_options(&quiet_log);
  o.create_if_missing = true;
  leveldb::DB* db = open_db(dir, o);
  for (int i = 0; i < 40; i++) {
    char k[8];
    std::snprintf(k, sizeof(k), "a%02d", i);
    db->Put(leveldb::WriteOptions(), k, "A-" + std::to_string(i));
  }
  delete db;
  delete open_db(dir, o);
  db = open_db(dir, o);
  for (int i = 0; i < 20; i++) {
    char k[8];
    std::snprintf(k, sizeof(k), "b%02d", i);
    db->Put(leveldb::WriteOptions(), k, "B-" + std::to_string(i));
  }
  delete db;
}

static void build_f2(const std::string& dir) {
  leveldb::Options o = make_options(&quiet_log);
  o.create_if_missing = true;
  o.write_buffer_size = 100 * 1024;
  leveldb::DB* db = open_db(dir, o);
  for (int i = 0; i < 400; i++) {
    char k[16];
    std::snprintf(k, sizeof(k), "key-%03d", i);
    db->Put(leveldb::WriteOptions(), k, value_of('V', i));
  }
  delete db;
}

static void build_f3a(const std::string& dir) {
  leveldb::Options o = make_options(&quiet_log);
  o.create_if_missing = true;
  leveldb::DB* db = open_db(dir, o);
  const char* vals[] = {"value-one", "value-two", "value-three", "value-four",
                        "value-five"};
  for (int i = 0; i < 5; i++) {
    db->Put(leveldb::WriteOptions(), "k" + std::to_string(i + 1), vals[i]);
  }
  delete db;
}

static void build_f3b(const std::string& dir) {
  leveldb::Options o = make_options(&quiet_log);
  o.create_if_missing = true;
  leveldb::DB* db = open_db(dir, o);
  db->Put(leveldb::WriteOptions(), "k", "old");
  db->Put(leveldb::WriteOptions(), "pad", std::string(40000, 'p'));
  db->Put(leveldb::WriteOptions(), "k", "new");
  delete db;
}

// Kills the process at the first RemoveFile of a .ldb file, or, when
// only is set, at the RemoveFile of that one file name.
class kill_env : public leveldb::EnvWrapper {
 public:
  kill_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  std::string only;
  leveldb::Status RemoveFile(const std::string& f) override {
    std::printf("  RemoveFile(%s)\n", f.c_str());
    bool hit = f.size() > 4 && f.compare(f.size() - 4, 4, ".ldb") == 0;
    if (!only.empty()) hit = fs::path(f).filename() == only;
    if (hit) {
      std::printf("  -> SIGKILL before removing it\n");
      std::fflush(stdout);
      kill(getpid(), SIGKILL);
    }
    return target()->RemoveFile(f);
  }
};

static void build_f4(const std::string& dir, const std::string& only) {
  leveldb::Options o = make_options(&quiet_log);
  o.create_if_missing = true;
  leveldb::DB* db = open_db(dir, o);
  const char* keys[] = {"a", "c", "k", "m", "z"};
  for (const char* k : keys) {
    std::string v = "v1";
    if (std::strcmp(k, "k") != 0) v = std::string("val-") + k;
    db->Put(leveldb::WriteOptions(), k, v);
  }
  delete db;
  delete open_db(dir, o);
  std::printf("  session 1 done: k=v1 flushed to a table at Open\n");
  static kill_env env;
  env.only = only;
  o.env = &env;
  db = open_db(dir, o);
  db->Delete(leveldb::WriteOptions(), "k");
  std::printf("  session 2: Delete(k), CompactRange(nullptr, nullptr)\n");
  db->CompactRange(nullptr, nullptr);
  std::printf("  not reached\n");
}

// Prints every NewWritableFile and whether the name already existed.
class trace_env : public leveldb::EnvWrapper {
 public:
  trace_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  leveldb::Status NewWritableFile(const std::string& f,
                                  leveldb::WritableFile** r) override {
    struct stat st;
    if (::stat(f.c_str(), &st) == 0) {
      std::printf("  NewWritableFile(%s) existed: inode %llu, size %lld\n", f.c_str(),
                  static_cast<unsigned long long>(st.st_ino),
                  static_cast<long long>(st.st_size));
    } else {
      std::printf("  NewWritableFile(%s) new file\n", f.c_str());
    }
    return target()->NewWritableFile(f, r);
  }
};

static void build_f5(const std::string& dir) {
  leveldb::Options o = make_options(&quiet_log);
  o.create_if_missing = true;
  leveldb::DB* db = open_db(dir, o);
  std::mt19937_64 rng(42);
  std::uniform_int_distribution<unsigned long long> pick(0, 9999999999999999ULL);
  for (int i = 0; i < 100000; i++) {
    char k[24];
    std::snprintf(k, sizeof(k), "%016llu", pick(rng));
    db->Put(leveldb::WriteOptions(), k, std::string(1000, 'a' + i % 26));
  }
  wait_quiet(db, dir);
  std::printf("  after 100000 puts and quiet compaction: %s\n", levels(db).c_str());
  print_stats(db);
  delete db;
}

static void build_f6(const std::string& dir) {
  leveldb::Options o = make_options(&quiet_log);
  o.create_if_missing = true;
  leveldb::DB* db = open_db(dir, o);
  for (int i = 0; i < 200; i++) {
    char k[16];
    std::snprintf(k, sizeof(k), "key-%03d", i);
    db->Put(leveldb::WriteOptions(), k, value_of('V', i));
  }
  delete db;
  delete open_db(dir, o);
  db = open_db(dir, o);
  for (int i = 0; i < 50; i++) {
    char k[16];
    std::snprintf(k, sizeof(k), "m-%03d", i);
    db->Put(leveldb::WriteOptions(), k, value_of('M', i));
  }
  delete db;
  delete open_db(dir, o);
}

// ---- repair, open, list ----------------------------------------------------

static void do_repair(const std::string& dir, bool paranoid) {
  leveldb::Options o = make_options(&repair_log);
  o.paranoid_checks = paranoid;
  leveldb::Status s = leveldb::RepairDB(dir, o);
  std::printf("  RepairDB(paranoid_checks=%d) -> %s\n", paranoid,
              s.ToString().c_str());
}

static void do_open(const std::string& dir, const std::vector<std::string>& args) {
  leveldb::Options o = make_options(&open_log);
  for (const std::string& a : args) {
    if (a == "create") o.create_if_missing = true;
    if (a == "paranoid") o.paranoid_checks = true;
    if (a == "nolog") o.info_log = &quiet_log;
    if (a == "trace") {
      static trace_env env;
      o.env = &env;
    }
  }
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(o, dir, &db);
  std::printf("  DB::Open(create_if_missing=%d, paranoid_checks=%d) -> %s\n",
              o.create_if_missing, o.paranoid_checks, s.ToString().c_str());
  if (!s.ok()) return;
  std::printf("  files per level: %s\n", levels(db).c_str());
  for (const std::string& a : args) {
    if (a.rfind("get=", 0) == 0) {
      std::string v;
      leveldb::Status g = db->Get(leveldb::ReadOptions(), a.substr(4), &v);
      if (g.ok()) {
        std::printf("  Get(%s) = %s\n", a.substr(4).c_str(), show(v).c_str());
      } else {
        std::printf("  Get(%s) -> %s\n", a.substr(4).c_str(), status_text(g).c_str());
      }
    } else if (a.rfind("diff=", 0) == 0) {
      std::string key = a.substr(5);
      std::string v;
      leveldb::Status g = db->Get(leveldb::ReadOptions(), key, &v);
      if (!g.ok()) {
        std::printf("  Get(%s) -> %s\n", key.c_str(), status_text(g).c_str());
        continue;
      }
      std::string want = value_of('V', std::stoi(key.substr(4)));
      std::printf("  Get(%s): %zu bytes", key.c_str(), v.size());
      int n = 0;
      for (size_t i = 0; i < v.size() && i < want.size(); i++) {
        if (v[i] != want[i]) {
          std::printf(", byte %zu is 0x%02x ('%c'), written 0x%02x ('%c')", i,
                      static_cast<unsigned char>(v[i]), v[i],
                      static_cast<unsigned char>(want[i]), want[i]);
          n++;
        }
      }
      if (n == 0) std::printf(", same as written");
      std::printf("\n");
    } else if (a.rfind("count=", 0) == 0) {
      std::string prefix = a.substr(6);
      int n = 0;
      leveldb::Iterator* it = db->NewIterator(leveldb::ReadOptions());
      for (it->Seek(prefix); it->Valid() && it->key().starts_with(prefix); it->Next()) {
        n++;
      }
      std::printf("  keys with prefix \"%s\": %d (iterator status %s)\n",
                  prefix.c_str(), n, it->status().ToString().c_str());
      delete it;
    } else if (a.rfind("missing=", 0) == 0) {
      // missing=key-:200 lists key-000..key-199 that Get cannot find
      std::string spec = a.substr(8);
      std::string prefix = spec.substr(0, spec.find(':'));
      int total = std::stoi(spec.substr(spec.find(':') + 1));
      std::string list;
      int n = 0;
      for (int i = 0; i < total; i++) {
        char k[24];
        std::snprintf(k, sizeof(k), "%s%03d", prefix.c_str(), i);
        std::string v;
        if (!db->Get(leveldb::ReadOptions(), k, &v).ok()) {
          list += std::string(" ") + k;
          n++;
        }
      }
      std::printf("  missing %s000..%s%03d: %d:%s\n", prefix.c_str(), prefix.c_str(),
                  total - 1, n, list.c_str());
    } else if (a == "total") {
      int n = 0;
      leveldb::Iterator* it = db->NewIterator(leveldb::ReadOptions());
      for (it->SeekToFirst(); it->Valid(); it->Next()) n++;
      std::printf("  total keys: %d (iterator status %s)\n", n,
                  it->status().ToString().c_str());
      delete it;
    } else if (a == "seq") {
      const leveldb::Snapshot* snap = db->GetSnapshot();
      std::printf("  last sequence: %llu\n",
                  static_cast<unsigned long long>(
                      static_cast<const leveldb::SnapshotImpl*>(snap)->sequence_number()));
      db->ReleaseSnapshot(snap);
    } else if (a.rfind("put=", 0) == 0) {
      std::string kv = a.substr(4);
      std::string k = kv.substr(0, kv.find('='));
      db->Put(leveldb::WriteOptions(), k, kv.substr(kv.find('=') + 1));
      std::printf("  Put(%s)\n", k.c_str());
    } else if (a == "wait") {
      wait_quiet(db, dir);
      std::printf("  after quiet compaction: %s\n", levels(db).c_str());
    } else if (a == "stats") {
      print_stats(db);
    } else if (a == "tables") {
      std::string t;
      db->GetProperty("leveldb.sstables", &t);
      size_t pos = 0;
      while (pos < t.size()) {
        size_t nl = t.find('\n', pos);
        if (nl == std::string::npos) nl = t.size();
        std::printf("  %s\n", t.substr(pos, nl - pos).c_str());
        pos = nl + 1;
      }
    }
  }
  delete db;
}

static void do_ls(const std::string& dir, bool inode) {
  std::vector<std::string> lines;
  unsigned long long total = 0;
  for (const auto& e : fs::recursive_directory_iterator(dir)) {
    if (!e.is_regular_file()) continue;
    std::string rel = fs::relative(e.path(), dir).string();
    std::string line = "  " + rel + " " + std::to_string(e.file_size());
    struct stat st;
    if (inode && ::stat(e.path().c_str(), &st) == 0) {
      line += " inode " + std::to_string(st.st_ino);
    }
    lines.push_back(line);
    total += e.file_size();
  }
  std::sort(lines.begin(), lines.end());
  for (const std::string& l : lines) std::printf("%s\n", l.c_str());
  std::printf("  (%zu files, %llu bytes)\n", lines.size(), total);
}

static void do_hold(const std::string& dir) {
  leveldb::Options o = make_options(&p1_log);
  o.create_if_missing = true;
  leveldb::DB* db = open_db(dir, o);
  for (int i = 0; i < 10; i++) {
    db->Put(leveldb::WriteOptions(), "p1-a-" + std::to_string(i), "before");
  }
  std::printf("  P1: opened, wrote 10 keys p1-a-*, holding the database\n");
  std::fflush(stdout);
  std::FILE* f = std::fopen((dir + ".ready").c_str(), "w");
  std::fclose(f);
  char line[64];
  if (std::fgets(line, sizeof(line), stdin) == nullptr) return;
  for (int i = 0; i < 10; i++) {
    db->Put(leveldb::WriteOptions(), "p1-b-" + std::to_string(i), "after");
  }
  std::printf("  P1: wrote 10 keys p1-b-* after the repair, closing\n");
  delete db;
  std::printf("  P1: closed\n");
}

static void do_destroy(const std::string& dir) {
  leveldb::Status s = leveldb::DestroyDB(dir, make_options(&quiet_log));
  std::printf("  DestroyDB -> %s\n", s.ToString().c_str());
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  if (argc < 3) {
    std::fprintf(stderr, "usage: rp <cmd> <dir> [args]\n");
    return 2;
  }
  std::string cmd = argv[1];
  std::string dir = argv[2];
  std::vector<std::string> args(argv + 3, argv + argc);
  if (cmd == "build_f1") build_f1(dir);
  else if (cmd == "build_f2") build_f2(dir);
  else if (cmd == "build_f3a") build_f3a(dir);
  else if (cmd == "build_f3b") build_f3b(dir);
  else if (cmd == "build_f4") build_f4(dir, args.empty() ? "" : args[0]);
  else if (cmd == "build_f5") build_f5(dir);
  else if (cmd == "build_f6") build_f6(dir);
  else if (cmd == "repair") do_repair(dir, !args.empty() && args[0] == "paranoid");
  else if (cmd == "open") do_open(dir, args);
  else if (cmd == "ls") do_ls(dir, !args.empty() && args[0] == "inode");
  else if (cmd == "hold") do_hold(dir);
  else if (cmd == "destroy") do_destroy(dir);
  else return 2;
  return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
# run.sh: drives the RepairDB cases with rp. Run from the lab directory:
#   bash run.sh f1 f2 f3 f4 f6 ; bash run.sh f5 ; bash run.sh f7
U=leveldb-1.23/build/leveldbutil

# flip FILE OFFSET BIT: xor one bit in place and print the byte before/after
FLIP='import sys
p, o, b = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
d = bytearray(open(p, "rb").read())
old = d[o]
d[o] ^= 1 << b
open(p, "wb").write(d)
print(f"  flip {p} byte {o} bit {b}: 0x{old:02x} -> 0x{d[o]:02x}")'

# find FILE TEXT: offset of the first occurrence of TEXT
FIND='import sys
d = open(sys.argv[1], "rb").read()
print(d.find(sys.argv[2].encode()))'

# list the physical records of a log-format file (log or MANIFEST)
RECS='import sys
d = open(sys.argv[1], "rb").read()
off = 0
while off + 7 <= len(d):
    left = 32768 - off % 32768
    if left < 7:
        off += left
        continue
    n = d[off + 4] | d[off + 5] << 8
    t = d[off + 6]
    print(f"  record at {off}: type {t}, payload {off + 7}..{off + 6 + n} ({n} bytes)")
    off += 7 + n'

# list data blocks of a table from its index block; mark the one holding OFFSET
BLOCKS='import sys
d = open(sys.argv[1], "rb").read()
target = int(sys.argv[2])
def varint(p):
    r = s = 0
    while True:
        b = d[p]
        p += 1
        r |= (b & 127) << s
        s += 7
        if b < 128:
            return r, p
f = len(d) - 48
_, p = varint(f)
_, p = varint(p)
io, p = varint(p)
isz, p = varint(p)
nr = int.from_bytes(d[io + isz - 4:io + isz], "little")
end = io + isz - 4 - 4 * nr
p = io
blocks = []
while p < end:
    sh, p = varint(p)
    ns, p = varint(p)
    vl, p = varint(p)
    p += ns
    bo, q = varint(p)
    bs, q = varint(q)
    p += vl
    blocks.append((bo, bs))
print(f"  {sys.argv[1]}: {len(d)} bytes, {len(blocks)} data blocks, index block at {io} ({isz} bytes)")
for i, (bo, bs) in enumerate(blocks):
    if bo <= target < bo + bs + 5:
        print(f"  offset {target} is in data block {i}: bytes {bo}..{bo + bs + 4} (data {bs} + trailer 5)")'

# next number above every numbered file in DIR and DIR/lost
NEXT='import os, re, sys
nums = []
for d in (sys.argv[1], sys.argv[1] + "/lost"):
    for f in os.listdir(d):
        m = re.match(r"(?:MANIFEST-)?(\d+)", f)
        if m:
            nums.append(int(m.group(1)))
print(max(nums) + 1)'

fresh() { rm -rf "$@"; }

f1() {
  echo "== F1 lost-current"
  fresh f1 f1a f1b
  ./rp build_f1 f1
  echo "-- before: A (a00..a39) flushed to a table at reopen, B (b00..b19) only in the log"
  ./rp ls f1
  $U dump f1/MANIFEST-000007
  cp -r f1 f1a
  cp -r f1 f1b
  rm f1a/CURRENT f1b/CURRENT
  echo "-- (a) CURRENT removed, DB::Open with create_if_missing"
  ./rp open f1a create count=a count=b
  ./rp ls f1a
  echo "-- (b) CURRENT removed, RepairDB"
  ./rp repair f1b
  ./rp ls f1b
  $U dump f1b/MANIFEST-000001
  echo "-- (b) DB::Open after repair"
  ./rp open f1b count=a count=b
  ./rp ls f1b
}

f2() {
  echo "== F2 corrupt-manifest"
  fresh f2 f2n
  ./rp build_f2 f2
  ./rp ls f2
  M=$(cd f2 && ls MANIFEST-*)
  python3 -c "$RECS" f2/$M
  echo "-- last MANIFEST record, and first/last key of 000013.ldb"
  $U dump f2/$M | tail -7
  $U dump f2/000013.ldb | sed -n '1p;$p' | cut -c1-36
  cp -r f2 f2n
  echo "-- flip one bit in the middle of record 2 (AddFile of table 5), not the last record"
  python3 -c 'import sys; a, b = int(sys.argv[1]), int(sys.argv[2]); print((a + b) // 2)' 57 103
  python3 -c "$FLIP" f2/$M 80 3
  ./rp open f2
  ./rp open f2 paranoid
  echo "-- RepairDB"
  ./rp repair f2
  ./rp ls f2
  for t in f2/*.ldb; do echo "  $t: $($U dump $t | awk 'NR == 1 {f = $1 " @ " $3} END {print f " .. " $1 " @ " $3}')"; done
  ./rp open f2 count=key- total
  echo "-- (n) copy taken before the flip: plain DB::Open, no RepairDB"
  ./rp ls f2n inode
  ./rp open f2n trace tables count=key- total
  ./rp ls f2n inode
  for t in f2n/*.ldb; do echo "  $t: $($U dump $t | awk 'NR == 1 {f = $1 " @ " $3} END {print f " .. " $1 " @ " $3}')"; done
}

f3() {
  echo "== F3a log-no-checksum: damaged value byte"
  fresh f3a f3a1 f3a2
  ./rp build_f3a f3a
  ./rp ls f3a
  python3 -c "$RECS" f3a/000003.log
  O=$(python3 -c "$FIND" f3a/000003.log value-three)
  echo "  \"value-three\" starts at byte $O"
  cp -r f3a f3a1
  python3 -c "$FLIP" f3a1/000003.log $O 0
  cp -r f3a1 f3a2
  echo "-- copy 1: DB::Open"
  ./rp open f3a1 get=k1 get=k2 get=k3 get=k4 get=k5
  echo "-- copy 2: RepairDB, then DB::Open"
  ./rp repair f3a2
  ./rp ls f3a2
  ./rp open f3a2 get=k1 get=k2 get=k3 get=k4 get=k5

  echo "== F3b log-no-checksum: damaged sequence number"
  fresh f3b f3b1 f3b2
  ./rp build_f3b f3b
  ./rp ls f3b
  python3 -c "$RECS" f3b/000003.log
  python3 -c 'd = open("f3b/000003.log", "rb").read(); print("seq of first batch:", int.from_bytes(d[7:15], "little"))'
  cp -r f3b f3b1
  python3 -c "$FLIP" f3b1/000003.log 12 0
  python3 -c 'd = open("f3b1/000003.log", "rb").read(); s = int.from_bytes(d[7:15], "little"); print("seq now:", s, "= 1 + 2**40:", s == 1 + 2**40, "< 2**56:", s < 2**56)'
  cp -r f3b1 f3b2
  echo "-- copy 1: DB::Open"
  ./rp open f3b1 get=k seq
  echo "-- copy 2: RepairDB, then DB::Open"
  ./rp repair f3b2
  ./rp open f3b2 get=k seq put=k2=after seq
  for t in f3b2/*.ldb; do echo "  $t:"; $U dump $t | cut -c1-60; done
}

f4() {
  echo "== F4 obsolete-table-resurrects-key"
  echo "-- (i) SIGKILL at the first RemoveFile of a .ldb"
  fresh f4 f4a f4b
  ./rp build_f4 f4
  ./rp ls f4
  for t in f4/*.ldb; do echo "  $t:"; $U dump $t; done
  $U dump f4/MANIFEST-000007 | tail -9
  cp -r f4 f4a
  cp -r f4 f4b
  echo "-- (i-a) DB::Open"
  ./rp open f4a get=k
  ./rp ls f4a
  echo "-- (i-b) CURRENT removed, RepairDB, DB::Open"
  rm f4b/CURRENT
  ./rp repair f4b
  $U dump f4b/MANIFEST-000001
  ./rp open f4b get=k
  echo "-- (ii) SIGKILL at the RemoveFile of 000005.ldb itself"
  echo "--      (RemoveObsoleteFiles removes in readdir order; retry until 000010.ldb went first)"
  for i in 1 2 3 4 5 6 7 8; do
    fresh f4x$i
    out=$(./rp build_f4 f4x$i 000005.ldb)
    if [ ! -e f4x$i/000010.ldb ]; then
      echo "  attempt $i: 000010.ldb removed before 000005.ldb"
      echo "$out"
      X=f4x$i
      break
    fi
    echo "  attempt $i: 000005.ldb came first, 000010.ldb still there"
  done
  ./rp ls $X
  cp -r $X ${X}a
  cp -r $X ${X}b
  echo "-- (ii-a) DB::Open"
  ./rp open ${X}a get=k
  echo "-- (ii-b) CURRENT removed, RepairDB, DB::Open"
  rm ${X}b/CURRENT
  ./rp repair ${X}b
  $U dump ${X}b/MANIFEST-000001
  ./rp open ${X}b get=k seq put=k2=after seq
}

f5() {
  echo "== F5 all-level0"
  fresh f5
  ./rp build_f5 f5
  ./rp ls f5 | tail -1
  rm f5/CURRENT
  echo "-- RepairDB"
  ./rp repair f5
  echo "  AddFile records in MANIFEST-000001: $($U dump f5/MANIFEST-000001 | grep -c AddFile)," \
       "at level 0: $($U dump f5/MANIFEST-000001 | grep -c 'AddFile: 0 ')"
  ./rp ls f5 | tail -1
  echo "-- DB::Open, then wait for background compaction"
  ./rp open f5 nolog total wait stats
  ./rp ls f5 | tail -1
}

f6() {
  echo "== F6 damaged-table"
  fresh f6 f6a f6b f6c
  ./rp build_f6 f6
  ./rp ls f6
  O=$(python3 -c "$FIND" f6/000005.ldb V100.V100.)
  echo "  value of key-100 starts at byte $O"
  O=$(python3 -c 'import sys; print(int(sys.argv[1]) + 500)' $O)
  echo "  byte 500 of that value is file byte $O"
  python3 -c "$BLOCKS" f6/000005.ldb $O
  python3 -c 'print("entries per block:", 200 // 40, "; first key of block 20: key-%03d" % (20 * 5))'
  cp -r f6 f6a
  cp -r f6 f6b
  cp -r f6 f6c
  python3 -c "$FLIP" f6a/000005.ldb $O 0
  python3 -c "$FLIP" f6b/000005.ldb $O 0
  echo "-- (a) RepairDB with paranoid_checks=false"
  ./rp repair f6a
  ./rp ls f6a
  ./rp open f6a diff=key-100 count=key- count=m-
  echo "-- (b) RepairDB with paranoid_checks=true"
  ./rp repair f6b paranoid
  ./rp ls f6b
  ./rp open f6b count=key- count=m- missing=key-:200
  echo "-- (c) table 000010.ldb (m-*) cut by its 48-byte footer"
  python3 -c 'import os; p = "f6c/000010.ldb"; n = os.path.getsize(p); os.truncate(p, n - 48); print(f"  {p}: {n} -> {os.path.getsize(p)} bytes")'
  ./rp repair f6c
  ./rp ls f6c
  ./rp open f6c count=key- count=m-
  ./rp ls f6c
  echo "-- (c2) copy lost/000010.ldb back under a new number, RepairDB again"
  N=$(python3 -c "$NEXT" f6c)
  echo "  next free number: $N"
  cp f6c/lost/000010.ldb f6c/$(printf %06d $N).ldb
  ./rp repair f6c
  ./rp ls f6c
  ./rp open f6c count=key- count=m-
}

f7() {
  echo "== F7 no-lock"
  echo "  lines matching LockFile: db/repair.cc $(grep -c LockFile leveldb-1.23/db/repair.cc)," \
       "DestroyDB (db_impl.cc 1528-1560) $(sed -n 1528,1560p leveldb-1.23/db/db_impl.cc | grep -c LockFile)"
  fresh f7 f7.ready f7.ctl
  mkfifo f7.ctl
  ./rp hold f7 < f7.ctl &
  p1=$!
  exec 3> f7.ctl
  while [ ! -e f7.ready ]; do sleep 0.1; done
  ./rp ls f7
  echo "-- P2: DestroyDB while P1 holds the database"
  ./rp destroy f7
  echo "-- P2: RepairDB while P1 holds the database"
  ./rp repair f7
  ./rp ls f7
  echo "-- P1 continues"
  echo go >&3
  exec 3>&-
  wait $p1
  ./rp ls f7
  echo "-- reopen"
  ./rp open f7 count=p1-a count=p1-b
  ./rp ls f7
  python3 -c 'import glob; d = open(glob.glob("f7/lost/*.log")[0], "rb").read(); print("  lost log holds p1-b keys:", d.count(b"p1-b-"))'
  echo "-- recover the lost log: copy it back under a number above every file"
  N=$(python3 -c "$NEXT" f7)
  echo "  next free number: $N"
  cp f7/lost/000003.log f7/$(printf %06d $N).log
  ./rp ls f7
  ./rp repair f7
  ./rp ls f7
  for t in f7/*.ldb; do echo "  $t:"; $U dump $t | awk '{print "  " $0}'; done
  ./rp open f7 count=p1-a count=p1-b total seq
  fresh f7.ctl f7.ready
}

for c in "$@"; do "$c"; done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include rp.cpp leveldb-1.23/build/libleveldb.a -o rp
bash run.sh f1 f2 f3 f4 f6
# -> == F1 lost-current
# -> -- before: A (a00..a39) flushed to a table at reopen, B (b00..b19) only in the log
# ->   000005.ldb 749
# ->   000008.log 570
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000007 79
# ->   (5 files, 1414 bytes)
# -> --- offset 0; VersionEdit {
# ->   Comparator: leveldb.BytewiseComparator
# ->   AddFile: 0 5 749 'a00' @ 1 : 1 .. 'a39' @ 40 : 1
# -> }
# -> --- offset 64; VersionEdit {
# ->   LogNumber: 8
# ->   PrevLogNumber: 0
# ->   NextFile: 9
# ->   LastSeq: 40
# -> }
# -> -- (a) CURRENT removed, DB::Open with create_if_missing
# ->   open-LOG: Creating DB f1a since it was missing.
# ->   open-LOG: Recovering log #8
# ->   open-LOG: Level-0 table #3: started
# ->   open-LOG: Level-0 table #3: 421 bytes OK
# ->   open-LOG: Delete type=0 #8
# ->   open-LOG: Delete type=3 #1
# ->   open-LOG: Delete type=2 #5
# ->   DB::Open(create_if_missing=1, paranoid_checks=0) -> OK
# ->   files per level: L0=1 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   keys with prefix "a": 0 (iterator status OK)
# ->   keys with prefix "b": 20 (iterator status OK)
# ->   000003.ldb 421
# ->   000009.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000002 79
# ->   MANIFEST-000007 79
# ->   (6 files, 595 bytes)
# -> -- (b) CURRENT removed, RepairDB
# ->   repair-LOG: Log #8: 20 ops saved to Table #9 OK
# ->   repair-LOG: Archiving f1b/000008.log: OK
# ->   repair-LOG: Table #5: 40 entries OK
# ->   repair-LOG: Table #9: 20 entries OK
# ->   repair-LOG: Archiving f1b/MANIFEST-000007: OK
# ->   repair-LOG: **** Repaired leveldb f1b; recovered 2 files; 1170 bytes. Some data may have been lost. ****
# ->   RepairDB(paranoid_checks=0) -> OK
# ->   000005.ldb 749
# ->   000009.ldb 421
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000001 99
# ->   lost/000008.log 570
# ->   lost/MANIFEST-000007 79
# ->   (7 files, 1934 bytes)
# -> --- offset 0; VersionEdit {
# ->   Comparator: leveldb.BytewiseComparator
# ->   LogNumber: 0
# ->   NextFile: 10
# ->   LastSeq: 60
# ->   AddFile: 0 5 749 'a00' @ 1 : 1 .. 'a39' @ 40 : 1
# ->   AddFile: 0 9 421 'b00' @ 41 : 1 .. 'b19' @ 60 : 1
# -> }
# -> -- (b) DB::Open after repair
# ->   open-LOG: Delete type=3 #1
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=2 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   keys with prefix "a": 40 (iterator status OK)
# ->   keys with prefix "b": 20 (iterator status OK)
# ->   000005.ldb 749
# ->   000009.ldb 421
# ->   000011.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000010 108
# ->   lost/000008.log 570
# ->   lost/MANIFEST-000007 79
# ->   (8 files, 1943 bytes)
# -> == F2 corrupt-manifest
# ->   000005.ldb 74698
# ->   000007.ldb 74706
# ->   000009.ldb 74706
# ->   000010.log 75204
# ->   000011.ldb 74706
# ->   000012.log 36057
# ->   000013.ldb 74706
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000002 266
# ->   (10 files, 485065 bytes)
# ->   record at 0: type 1, payload 7..34 (28 bytes)
# ->   record at 35: type 1, payload 42..49 (8 bytes)
# ->   record at 50: type 1, payload 57..103 (47 bytes)
# ->   record at 104: type 1, payload 111..157 (47 bytes)
# ->   record at 158: type 1, payload 165..211 (47 bytes)
# ->   record at 212: type 1, payload 219..265 (47 bytes)
# -> -- last MANIFEST record, and first/last key of 000013.ldb
# -> --- offset 212; VersionEdit {
# ->   LogNumber: 10
# ->   PrevLogNumber: 0
# ->   NextFile: 12
# ->   LastSeq: 365
# ->   AddFile: 2 11 74706 'key-219' @ 220 : 1 .. 'key-291' @ 292 : 1
# -> }
# -> 'key-292' @ 293 : val => 'V292.V292.
# -> 'key-364' @ 365 : val => 'V364.V364.
# -> -- flip one bit in the middle of record 2 (AddFile of table 5), not the last record
# -> 80
# ->   flip f2/MANIFEST-000002 byte 80 bit 3: 0x01 -> 0x09
# ->   open-LOG: Error recovering version set with 2 records: Corruption: checksum mismatch
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> Corruption: checksum mismatch
# ->   open-LOG: Error recovering version set with 2 records: Corruption: checksum mismatch
# ->   DB::Open(create_if_missing=0, paranoid_checks=1) -> Corruption: checksum mismatch
# -> -- RepairDB
# ->   repair-LOG: Log #12: 35 ops saved to Table #14 OK
# ->   repair-LOG: Archiving f2/000012.log: OK
# ->   repair-LOG: Log #10: 73 ops saved to Table #15 OK
# ->   repair-LOG: Archiving f2/000010.log: OK
# ->   repair-LOG: Table #5: 73 entries OK
# ->   repair-LOG: Table #13: 73 entries OK
# ->   repair-LOG: Table #11: 73 entries OK
# ->   repair-LOG: Table #9: 73 entries OK
# ->   repair-LOG: Table #7: 73 entries OK
# ->   repair-LOG: Table #14: 35 entries OK
# ->   repair-LOG: Table #15: 73 entries OK
# ->   repair-LOG: Archiving f2/MANIFEST-000002: OK
# ->   repair-LOG: **** Repaired leveldb f2; recovered 7 files; 484064 bytes. Some data may have been lost. ****
# ->   RepairDB(paranoid_checks=0) -> OK
# ->   000005.ldb 74698
# ->   000007.ldb 74706
# ->   000009.ldb 74706
# ->   000011.ldb 74706
# ->   000013.ldb 74706
# ->   000014.ldb 35836
# ->   000015.ldb 74706
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000001 308
# ->   lost/000010.log 75204
# ->   lost/000012.log 36057
# ->   lost/MANIFEST-000002 266
# ->   (13 files, 595915 bytes)
# ->   f2/000005.ldb: 'key-000' @ 1 .. 'key-072' @ 73
# ->   f2/000007.ldb: 'key-073' @ 74 .. 'key-145' @ 146
# ->   f2/000009.ldb: 'key-146' @ 147 .. 'key-218' @ 219
# ->   f2/000011.ldb: 'key-219' @ 220 .. 'key-291' @ 292
# ->   f2/000013.ldb: 'key-292' @ 293 .. 'key-364' @ 365
# ->   f2/000014.ldb: 'key-365' @ 366 .. 'key-399' @ 400
# ->   f2/000015.ldb: 'key-292' @ 293 .. 'key-364' @ 365
# ->   open-LOG: Delete type=3 #1
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=7 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   keys with prefix "key-": 400 (iterator status OK)
# ->   total keys: 400 (iterator status OK)
# ->   open-LOG: Moved #5 to level-1 74698 bytes OK: files[ 6 1 0 0 0 0 0 ]
# -> -- (n) copy taken before the flip: plain DB::Open, no RepairDB
# ->   000005.ldb 74698 inode 2761544
# ->   000007.ldb 74706 inode 2761546
# ->   000009.ldb 74706 inode 2761548
# ->   000010.log 75204 inode 2763964
# ->   000011.ldb 74706 inode 2763962
# ->   000012.log 36057 inode 2763966
# ->   000013.ldb 74706 inode 2761542
# ->   CURRENT 16 inode 2763968
# ->   LOCK 0 inode 2761540
# ->   MANIFEST-000002 266 inode 2763970
# ->   (10 files, 485065 bytes)
# ->   open-LOG: Recovering log #10
# ->   open-LOG: Level-0 table #13: started
# ->   NewWritableFile(f2n/000013.ldb) existed: inode 2761542, size 74706
# ->   open-LOG: Level-0 table #13: 74706 bytes OK
# ->   open-LOG: Recovering log #12
# ->   open-LOG: Level-0 table #14: started
# ->   NewWritableFile(f2n/000014.ldb) new file
# ->   open-LOG: Level-0 table #14: 35836 bytes OK
# ->   NewWritableFile(f2n/000015.log) new file
# ->   NewWritableFile(f2n/MANIFEST-000012) new file
# ->   NewWritableFile(f2n/000012.dbtmp) new file
# ->   open-LOG: Delete type=0 #10
# ->   open-LOG: Delete type=3 #2
# ->   open-LOG: Delete type=0 #12
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=2 L1=0 L2=4 L3=0 L4=0 L5=0 L6=0
# ->   --- level 0 ---
# ->    13:74706['key-292' @ 293 : 1 .. 'key-364' @ 365 : 1]
# ->    14:35836['key-365' @ 366 : 1 .. 'key-399' @ 400 : 1]
# ->   --- level 1 ---
# ->   --- level 2 ---
# ->    5:74698['key-000' @ 1 : 1 .. 'key-072' @ 73 : 1]
# ->    7:74706['key-073' @ 74 : 1 .. 'key-145' @ 146 : 1]
# ->    9:74706['key-146' @ 147 : 1 .. 'key-218' @ 219 : 1]
# ->    11:74706['key-219' @ 220 : 1 .. 'key-291' @ 292 : 1]
# ->   --- level 3 ---
# ->   --- level 4 ---
# ->   --- level 5 ---
# ->   --- level 6 ---
# ->   keys with prefix "key-": 400 (iterator status OK)
# ->   total keys: 400 (iterator status OK)
# ->   000005.ldb 74698 inode 2761544
# ->   000007.ldb 74706 inode 2761546
# ->   000009.ldb 74706 inode 2761548
# ->   000011.ldb 74706 inode 2763962
# ->   000013.ldb 74706 inode 2761542
# ->   000014.ldb 35836 inode 2761838
# ->   000015.log 0 inode 2761550
# ->   CURRENT 16 inode 2761972
# ->   LOCK 0 inode 2761540
# ->   MANIFEST-000012 279 inode 2761552
# ->   (10 files, 409653 bytes)
# ->   f2n/000005.ldb: 'key-000' @ 1 .. 'key-072' @ 73
# ->   f2n/000007.ldb: 'key-073' @ 74 .. 'key-145' @ 146
# ->   f2n/000009.ldb: 'key-146' @ 147 .. 'key-218' @ 219
# ->   f2n/000011.ldb: 'key-219' @ 220 .. 'key-291' @ 292
# ->   f2n/000013.ldb: 'key-292' @ 293 .. 'key-364' @ 365
# ->   f2n/000014.ldb: 'key-365' @ 366 .. 'key-399' @ 400
# -> == F3a log-no-checksum: damaged value byte
# ->   000003.log 169
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000002 50
# ->   (4 files, 235 bytes)
# ->   record at 0: type 1, payload 7..32 (26 bytes)
# ->   record at 33: type 1, payload 40..65 (26 bytes)
# ->   record at 66: type 1, payload 73..100 (28 bytes)
# ->   record at 101: type 1, payload 108..134 (27 bytes)
# ->   record at 135: type 1, payload 142..168 (27 bytes)
# ->   "value-three" starts at byte 90
# ->   flip f3a1/000003.log byte 90 bit 0: 0x76 -> 0x77
# -> -- copy 1: DB::Open
# ->   open-LOG: Recovering log #3
# ->   open-LOG: (ignoring error) f3a1/000003.log: dropping 103 bytes; Corruption: checksum mismatch
# ->   open-LOG: Level-0 table #5: started
# ->   open-LOG: Level-0 table #5: 144 bytes OK
# ->   open-LOG: Delete type=0 #3
# ->   open-LOG: Delete type=3 #2
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=1 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   Get(k1) = "value-one"
# ->   Get(k2) = "value-two"
# ->   Get(k3) -> NotFound
# ->   Get(k4) -> NotFound
# ->   Get(k5) -> NotFound
# -> -- copy 2: RepairDB, then DB::Open
# ->   repair-LOG: Log #3: 5 ops saved to Table #4 OK
# ->   repair-LOG: Archiving f3a2/000003.log: OK
# ->   repair-LOG: Table #4: 5 entries OK
# ->   repair-LOG: Archiving f3a2/MANIFEST-000002: OK
# ->   repair-LOG: **** Repaired leveldb f3a2; recovered 1 files; 211 bytes. Some data may have been lost. ****
# ->   RepairDB(paranoid_checks=0) -> OK
# ->   000004.ldb 211
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000001 68
# ->   lost/000003.log 169
# ->   lost/MANIFEST-000002 50
# ->   (6 files, 514 bytes)
# ->   open-LOG: Delete type=3 #1
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=1 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   Get(k1) = "value-one"
# ->   Get(k2) = "value-two"
# ->   Get(k3) = "walue-three"
# ->   Get(k4) = "value-four"
# ->   Get(k5) = "value-five"
# -> == F3b log-no-checksum: damaged sequence number
# ->   000003.log 40086
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000002 50
# ->   (4 files, 40152 bytes)
# ->   record at 0: type 1, payload 7..25 (19 bytes)
# ->   record at 26: type 2, payload 33..32767 (32735 bytes)
# ->   record at 32768: type 4, payload 32775..40059 (7285 bytes)
# ->   record at 40060: type 1, payload 40067..40085 (19 bytes)
# -> seq of first batch: 1
# ->   flip f3b1/000003.log byte 12 bit 0: 0x00 -> 0x01
# -> seq now: 1099511627777 = 1 + 2**40: True < 2**56: True
# -> -- copy 1: DB::Open
# ->   open-LOG: Recovering log #3
# ->   open-LOG: (ignoring error) f3b1/000003.log: dropping 32768 bytes; Corruption: checksum mismatch
# ->   open-LOG: (ignoring error) f3b1/000003.log: dropping 7285 bytes; Corruption: missing start of fragmented record(2)
# ->   open-LOG: Level-0 table #5: started
# ->   open-LOG: Level-0 table #5: 116 bytes OK
# ->   open-LOG: Delete type=3 #2
# ->   open-LOG: Delete type=0 #3
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=1 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   Get(k) = "new"
# ->   last sequence: 3
# -> -- copy 2: RepairDB, then DB::Open
# ->   repair-LOG: Log #3: 3 ops saved to Table #4 OK
# ->   repair-LOG: Archiving f3b2/000003.log: OK
# ->   repair-LOG: Table #4: 3 entries OK
# ->   repair-LOG: Archiving f3b2/MANIFEST-000002: OK
# ->   repair-LOG: **** Repaired leveldb f3b2; recovered 1 files; 40147 bytes. Some data may have been lost. ****
# ->   RepairDB(paranoid_checks=0) -> OK
# ->   open-LOG: Delete type=3 #1
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=1 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   Get(k) = "old"
# ->   last sequence: 1099511627777
# ->   Put(k2)
# ->   last sequence: 1099511627778
# ->   f3b2/000004.ldb:
# -> 'k' @ 1099511627777 : val => 'old'
# -> 'k' @ 3 : val => 'new'
# -> 'pad' @ 2 : val => 'pppppppppppppppppppppppppppppppppppppppp
# -> == F4 obsolete-table-resurrects-key
# -> -- (i) SIGKILL at the first RemoveFile of a .ldb
# ->   session 1 done: k=v1 flushed to a table at Open
# ->   RemoveFile(f4/000006.log)
# ->   RemoveFile(f4/MANIFEST-000004)
# ->   session 2: Delete(k), CompactRange(nullptr, nullptr)
# ->   RemoveFile(f4/000008.log)
# ->   RemoveFile(f4/000010.ldb)
# ->   -> SIGKILL before removing it
# -> run.sh: line 167: 309060 Killed                  ./rp build_f4 f4
# ->   000005.ldb 183
# ->   000009.log 0
# ->   000010.ldb 113
# ->   000011.ldb 169
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000007 172
# ->   (7 files, 653 bytes)
# ->   f4/000005.ldb:
# -> 'a' @ 1 : val => 'val-a'
# -> 'c' @ 2 : val => 'val-c'
# -> 'k' @ 3 : val => 'v1'
# -> 'm' @ 4 : val => 'val-m'
# -> 'z' @ 5 : val => 'val-z'
# ->   f4/000010.ldb:
# -> 'k' @ 6 : del => ''
# ->   f4/000011.ldb:
# -> 'a' @ 1 : val => 'val-a'
# -> 'c' @ 2 : val => 'val-c'
# -> 'm' @ 4 : val => 'val-m'
# -> 'z' @ 5 : val => 'val-z'
# ->   LogNumber: 9
# ->   PrevLogNumber: 0
# ->   NextFile: 12
# ->   LastSeq: 6
# ->   CompactPointer: 0 'z' @ 5 : 1
# ->   RemoveFile: 0 5
# ->   RemoveFile: 0 10
# ->   AddFile: 1 11 169 'a' @ 1 : 1 .. 'z' @ 5 : 1
# -> }
# -> -- (i-a) DB::Open
# ->   open-LOG: Recovering log #9
# ->   open-LOG: Delete type=3 #7
# ->   open-LOG: Delete type=0 #9
# ->   open-LOG: Delete type=2 #10
# ->   open-LOG: Delete type=2 #5
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=0 L1=1 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   Get(k) -> NotFound
# ->   000011.ldb 169
# ->   000013.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000012 87
# ->   (5 files, 272 bytes)
# -> -- (i-b) CURRENT removed, RepairDB, DB::Open
# ->   repair-LOG: Log #9: 0 ops saved to Table #12 OK
# ->   repair-LOG: Archiving f4b/000009.log: OK
# ->   repair-LOG: Table #5: 5 entries OK
# ->   repair-LOG: Table #10: 1 entries OK
# ->   repair-LOG: Table #11: 4 entries OK
# ->   repair-LOG: Archiving f4b/MANIFEST-000007: OK
# ->   repair-LOG: **** Repaired leveldb f4b; recovered 3 files; 465 bytes. Some data may have been lost. ****
# ->   RepairDB(paranoid_checks=0) -> OK
# -> --- offset 0; VersionEdit {
# ->   Comparator: leveldb.BytewiseComparator
# ->   LogNumber: 0
# ->   NextFile: 13
# ->   LastSeq: 6
# ->   AddFile: 0 5 183 'a' @ 1 : 1 .. 'z' @ 5 : 1
# ->   AddFile: 0 10 113 'k' @ 6 : 0 .. 'k' @ 6 : 0
# ->   AddFile: 0 11 169 'a' @ 1 : 1 .. 'z' @ 5 : 1
# -> }
# ->   open-LOG: Delete type=3 #1
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=3 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   Get(k) -> NotFound
# -> -- (ii) SIGKILL at the RemoveFile of 000005.ldb itself
# -> --      (RemoveObsoleteFiles removes in readdir order; retry until 000010.ldb went first)
# ->   attempt 1: 000005.ldb came first, 000010.ldb still there
# ->   attempt 2: 000005.ldb came first, 000010.ldb still there
# ->   attempt 3: 000005.ldb came first, 000010.ldb still there
# ->   attempt 4: 000005.ldb came first, 000010.ldb still there
# ->   attempt 5: 000010.ldb removed before 000005.ldb
# ->   session 1 done: k=v1 flushed to a table at Open
# ->   RemoveFile(f4x5/000006.log)
# ->   RemoveFile(f4x5/MANIFEST-000004)
# ->   session 2: Delete(k), CompactRange(nullptr, nullptr)
# ->   RemoveFile(f4x5/000008.log)
# ->   RemoveFile(f4x5/000010.ldb)
# ->   RemoveFile(f4x5/000005.ldb)
# ->   -> SIGKILL before removing it
# ->   000005.ldb 183
# ->   000009.log 0
# ->   000011.ldb 169
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000007 172
# ->   (6 files, 540 bytes)
# -> -- (ii-a) DB::Open
# ->   open-LOG: Recovering log #9
# ->   open-LOG: Delete type=0 #9
# ->   open-LOG: Delete type=3 #7
# ->   open-LOG: Delete type=2 #5
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=0 L1=1 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   Get(k) -> NotFound
# -> -- (ii-b) CURRENT removed, RepairDB, DB::Open
# ->   repair-LOG: Log #9: 0 ops saved to Table #12 OK
# ->   repair-LOG: Archiving f4x5b/000009.log: OK
# ->   repair-LOG: Table #11: 4 entries OK
# ->   repair-LOG: Table #5: 5 entries OK
# ->   repair-LOG: Archiving f4x5b/MANIFEST-000007: OK
# ->   repair-LOG: **** Repaired leveldb f4x5b; recovered 2 files; 352 bytes. Some data may have been lost. ****
# ->   RepairDB(paranoid_checks=0) -> OK
# -> --- offset 0; VersionEdit {
# ->   Comparator: leveldb.BytewiseComparator
# ->   LogNumber: 0
# ->   NextFile: 13
# ->   LastSeq: 5
# ->   AddFile: 0 11 169 'a' @ 1 : 1 .. 'z' @ 5 : 1
# ->   AddFile: 0 5 183 'a' @ 1 : 1 .. 'z' @ 5 : 1
# -> }
# ->   open-LOG: Delete type=3 #1
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=2 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   Get(k) = "v1"
# ->   last sequence: 5
# ->   Put(k2)
# ->   last sequence: 6
# -> == F6 damaged-table
# ->   000005.ldb 204499
# ->   000010.ldb 51131
# ->   000011.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000009 123
# ->   (6 files, 255769 bytes)
# ->   value of key-100 starts at byte 101699
# ->   byte 500 of that value is file byte 102199
# ->   f6/000005.ldb: 204499 bytes, 40 data blocks, index block at 203373 (1073 bytes)
# ->   offset 102199 is in data block 20: bytes 101680..106763 (data 5079 + trailer 5)
# -> entries per block: 5 ; first key of block 20: key-100
# ->   flip f6a/000005.ldb byte 102199 bit 0: 0x56 -> 0x57
# ->   flip f6b/000005.ldb byte 102199 bit 0: 0x56 -> 0x57
# -> -- (a) RepairDB with paranoid_checks=false
# ->   repair-LOG: Log #11: 0 ops saved to Table #12 OK
# ->   repair-LOG: Archiving f6a/000011.log: OK
# ->   repair-LOG: Table #5: 200 entries OK
# ->   repair-LOG: Table #10: 50 entries OK
# ->   repair-LOG: Archiving f6a/MANIFEST-000009: OK
# ->   repair-LOG: **** Repaired leveldb f6a; recovered 2 files; 255630 bytes. Some data may have been lost. ****
# ->   RepairDB(paranoid_checks=0) -> OK
# ->   000005.ldb 204499
# ->   000010.ldb 51131
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000001 114
# ->   lost/000011.log 0
# ->   lost/MANIFEST-000009 123
# ->   (7 files, 255883 bytes)
# ->   open-LOG: Delete type=3 #1
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=2 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   Get(key-100): 1000 bytes, byte 500 is 0x57 ('W'), written 0x56 ('V')
# ->   keys with prefix "key-": 200 (iterator status OK)
# ->   keys with prefix "m-": 50 (iterator status OK)
# -> -- (b) RepairDB with paranoid_checks=true
# ->   repair-LOG: Log #11: 0 ops saved to Table #12 OK
# ->   repair-LOG: Archiving f6b/000011.log: OK
# ->   repair-LOG: Table #5: 195 entries Corruption: block checksum mismatch
# ->   repair-LOG: Archiving f6b/000005.ldb: OK
# ->   repair-LOG: Table #5: 195 entries repaired
# ->   repair-LOG: Table #10: 50 entries OK
# ->   repair-LOG: Archiving f6b/MANIFEST-000009: OK
# ->   repair-LOG: **** Repaired leveldb f6b; recovered 2 files; 250519 bytes. Some data may have been lost. ****
# ->   RepairDB(paranoid_checks=1) -> OK
# ->   000005.ldb 199388
# ->   000010.ldb 51131
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000001 114
# ->   lost/000005.ldb 204499
# ->   lost/000011.log 0
# ->   lost/MANIFEST-000009 123
# ->   (8 files, 455271 bytes)
# ->   open-LOG: Delete type=3 #1
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=2 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   keys with prefix "key-": 195 (iterator status OK)
# ->   keys with prefix "m-": 50 (iterator status OK)
# ->   missing key-000..key-199: 5: key-100 key-101 key-102 key-103 key-104
# -> -- (c) table 000010.ldb (m-*) cut by its 48-byte footer
# ->   f6c/000010.ldb: 51131 -> 51083 bytes
# ->   repair-LOG: Log #11: 0 ops saved to Table #12 OK
# ->   repair-LOG: Archiving f6c/000011.log: OK
# ->   repair-LOG: Table #10: 0 entries Corruption: not an sstable (bad magic number)
# ->   repair-LOG: Archiving f6c/000010.ldb: OK
# ->   repair-LOG: Table #5: 200 entries OK
# ->   repair-LOG: Archiving f6c/MANIFEST-000009: OK
# ->   repair-LOG: **** Repaired leveldb f6c; recovered 1 files; 204499 bytes. Some data may have been lost. ****
# ->   RepairDB(paranoid_checks=0) -> OK
# ->   000005.ldb 204499
# ->   000013.ldb 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000001 80
# ->   lost/000010.ldb 51083
# ->   lost/000011.log 0
# ->   lost/MANIFEST-000009 123
# ->   (8 files, 255801 bytes)
# ->   open-LOG: Delete type=3 #1
# ->   open-LOG: Delete type=2 #13
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=1 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   keys with prefix "key-": 200 (iterator status OK)
# ->   keys with prefix "m-": 0 (iterator status OK)
# ->   000005.ldb 204499
# ->   000015.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000014 89
# ->   lost/000010.ldb 51083
# ->   lost/000011.log 0
# ->   lost/MANIFEST-000009 123
# ->   (8 files, 255810 bytes)
# -> -- (c2) copy lost/000010.ldb back under a new number, RepairDB again
# ->   next free number: 16
# ->   repair-LOG: Log #15: 0 ops saved to Table #17 OK
# ->   repair-LOG: Archiving f6c/000015.log: OK
# ->   repair-LOG: Table #16: 0 entries Corruption: not an sstable (bad magic number)
# ->   repair-LOG: Archiving f6c/000016.ldb: OK
# ->   repair-LOG: Table #5: 200 entries OK
# ->   repair-LOG: Archiving f6c/MANIFEST-000014: OK
# ->   repair-LOG: **** Repaired leveldb f6c; recovered 1 files; 204499 bytes. Some data may have been lost. ****
# ->   RepairDB(paranoid_checks=0) -> OK
# ->   000005.ldb 204499
# ->   000018.ldb 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000001 80
# ->   lost/000010.ldb 51083
# ->   lost/000011.log 0
# ->   lost/000015.log 0
# ->   lost/000016.ldb 51083
# ->   lost/MANIFEST-000009 123
# ->   lost/MANIFEST-000014 89
# ->   (11 files, 306973 bytes)
# ->   open-LOG: Delete type=2 #18
# ->   open-LOG: Delete type=3 #1
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=1 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   keys with prefix "key-": 200 (iterator status OK)
# ->   keys with prefix "m-": 0 (iterator status OK)
```

</details>

Ca F1 chạy bốn bước trên một database mất `CURRENT`. Trước khi xoá, nhóm A (`a00`-`a39`, sequence 1-40) nằm trong `000005.ldb` ở level 0, còn nhóm B (`b00`-`b19`, sequence 41-60) chỉ có trong `000008.log`. Mở với `create_if_missing` thì mất nhóm A, như ca d1 của [storage.md mục 3.5](../storage/storage.md#35-lỗi-khi-mở-database): `Open` trả OK, đọc được 0 key `a` và 20 key `b`. `RepairDB` thì làm như sau:

1. `FindFiles` thấy table 5, log 8 và `MANIFEST-000007`. Số lớn nhất không tính MANIFEST là 8, nên `next_file_number_ = 9`.
2. `Log #8: 20 ops saved to Table #9`, rồi log 8 vào `lost/`.
3. `Table #5: 40 entries OK` và `Table #9: 20 entries OK`.
4. `MANIFEST-000007` vào `lost/`. `MANIFEST-000001` mới dài 99 byte, có `LogNumber 0`, `NextFile 10`, `LastSeq 60` và hai `AddFile` ở level 0.

Sau đó `Open` đọc đủ 40 key `a` và 20 key `b`, với 2 file ở L0. Không có dòng `Recovering log` nào, vì mọi log đã vào `lost/`.

Ca F2 làm hỏng MANIFEST thay vì xoá `CURRENT`. Lab lật một bit ở byte 80, giữa payload của record thứ ba trong sáu record. `Open` trả `Corruption: checksum mismatch` với cả hai giá trị `paranoid_checks`, kèm dòng `Error recovering version set with 2 records`. `RepairDB` không đọc MANIFEST nên không gặp chỗ hỏng. Log 12 đứng trước log 10 trong `readdir`, nên được đọc trước và thành `Table #14` (35 op), còn log 10 thành `Table #15` (73 op). Bảy table được quét, và `Open` sau đó đọc đủ 400 key.

F2 còn cho thấy `RepairDB` nhận cả table mồ côi. Record cuối của MANIFEST cũ có `LogNumber 10` và `NextFile 12`, nhưng không có `AddFile` cho `000013.ldb`, dù file nằm trên đĩa với `key-292` tới `key-364`. Đó là table của lần flush đang chạy lúc đóng database: `CompactMemTable` bỏ `LogAndApply` khi database đang đóng ([`db/db_impl.cc` dòng 560-568](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L560-L568)). `RepairDB` giữ cả table 13 lẫn table 15 làm từ log 10, nên 73 entry có mặt hai lần. Số key vẫn là 400, vì hai bản trùng có cùng sequence.

Phần (n) của F2 mở bằng `Open` bình thường một bản chép lấy trước khi lật bit, thư mục `f2n`. `Open` không xoá table 13 mà làm lại nó. `VersionSet::Recover` lấy số 12 cho MANIFEST mới và đặt số kế tiếp là 13 ([`db/version_set.cc` dòng 974-975](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L974-L975)). Replay log 10 vì vậy tạo table mang lại số 13. `NewWritableFile` mở file với `O_TRUNC` ([`util/env_posix.cc` dòng 545-548](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L545-L548)), nên `000013.ldb` có sẵn bị ghi đè tại chỗ: cùng inode, cùng 74706 byte, cùng 73 entry. Đây là cùng cơ chế với phiên 2 của E4 ở mục 5.3. Log 12 thành table 14. Sau `Open`, table 13 và 14 ở level 0, table 5, 7, 9, 11 ở level 2, và đọc đủ 400 key mà không có bản trùng.

### 6.2. Checksum của log trong `RepairDB`

`RepairDB` đọc log mà không kiểm checksum, nên byte hỏng trong một record vào thẳng database mà không bị báo. `ConvertLogToTable` tạo bên đọc với `false /*do not checksum*/` ([`db/repair.cc` dòng 173](https://github.com/google/leveldb/blob/1.23/db/repair.cc#L173-L174)). Comment ngay phía trên nói điều ngược lại: bên đọc kiểm checksum để một commit hỏng bị bỏ cả, thay vì đưa thông tin sai như một sequence quá lớn vào database (dòng 169-172). Với checksum tắt, bên đọc bỏ qua nhánh CRC ở mục 2.2 và trả mọi record có header hợp lý.

Ca F3a ghi năm batch `k1`-`k5`, mỗi batch một record, rồi lật bit 0 của byte 90, trong value `value-three` của `k3`. Byte `v` (0x76) thành `w` (0x77).

- **`Open` bình thường.** CRC của record `k3` sai, nên bên đọc bỏ phần còn lại của block: `dropping 103 bytes` gồm record `k3`, `k4`, `k5`. `Get(k1)` và `Get(k2)` trả đúng, `k3`-`k5` không còn.
- **`RepairDB` rồi `Open`.** `LOG` chỉ có `5 ops saved` và `5 entries OK`, không dòng nào báo hỏng. `Get(k3)` trả `walue-three`, còn `k4` và `k5` quay lại đúng. `RepairDB` cứu được hai key mà `Open` bỏ, nhưng đưa vào database một value sai mà không báo.

Ca F3b lật một bit trong sequence của batch `k=old`. Ba batch là `k=old` (sequence 1), một batch `pad` 40000 byte, và `k=new` (sequence 3). Batch `pad` đẩy `new` sang block 1, để chỗ hỏng ở block 0 không kéo `new` theo. Sequence là fixed64 little-endian ở byte 7-14 của record. Lật bit 0 của byte 12 cộng thêm $2^{40}$, nên sequence thành $1 + 2^{40} = 1099511627777$.

- **`Open` bình thường.** Record `old` sai CRC nên block 0 bị bỏ, kéo theo mảnh FIRST của `pad`. Mảnh LAST của `pad` ở block 1 bị báo `missing start of fragmented record(2)`. `Get(k)` trả `new`.
- **`RepairDB` rồi `Open`.** Cả ba batch vào table. `leveldbutil dump` in `'k' @ 1099511627777 : old` trước `'k' @ 3 : new`, và `Get(k)` trả `old`, vì bản có sequence lớn hơn thắng. `WriteDescriptor` lấy `LastSeq` bằng sequence lớn nhất, nên sequence của database nhảy lên 1099511627777, và `Put` kế tiếp nhận 1099511627778. Đây đúng là "overly large sequence numbers" mà comment dòng 169-172 muốn chặn.

### 6.3. Table lỗi thời và bản xoá

Sau `RepairDB`, một key đã xoá có thể sống lại. `RepairDB` coi mọi table trên đĩa là còn sống, vì nó không đọc các edit `RemoveFile` trong MANIFEST. Một table đã bị compaction thay thế nhưng chưa kịp xoá sẽ quay lại database. Nếu bản xoá của một key đã bị bỏ trong compaction đó, bản cũ của key quay lại theo table lỗi thời.

Ca F4 dựng đúng tình huống đó qua hai phiên:

1. Phiên 1 ghi `a`, `c`, `k`, `m`, `z` (sequence 1-5) với `k = v1`. Lần mở lại flush chúng thành T1 = `000005.ldb` ở level 0.
2. Phiên 2 gọi `Delete(k)` (sequence 6), rồi `CompactRange`. Memtable thành `000010.ldb`, chỉ chứa bản xoá `'k' @ 6`. Compaction gộp table 5 và table 10 thành `000011.ldb` ở level 1. Không level sâu hơn nào chứa `k`, nên bản xoá và `k = v1` đều bị bỏ ([`db/db_impl.cc` dòng 961-974](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L961-L974)), và table 11 chỉ còn `a`, `c`, `m`, `z`. Edit của compaction ghi `RemoveFile 0 5`, `RemoveFile 0 10`, `AddFile 1 11`.
3. Sau `LogAndApply`, `RemoveObsoleteFiles` xoá table 5 và table 10. Lab gửi SIGKILL tại một trong hai lần xoá đó.

Hai điểm kill cho hai kết quả:

- **Kill ở lần xoá `.ldb` đầu tiên.** Ở lần chạy này đó là table 10, nên cả T1 lẫn table chứa bản xoá còn trên đĩa. `RepairDB` đưa cả ba table vào level 0 với `LastSeq 6`. Bản xoá sequence 6 vẫn che `v1` sequence 3, nên `Get(k)` không thấy `k`.
- **Kill ở lần xoá T1.** `RemoveObsoleteFiles` xoá theo thứ tự `readdir`, và thứ tự đó đổi theo từng thư mục trên ZFS. Script chạy lại tới khi table 10 bị xoá trước T1. Lần thử thứ 5 cho trạng thái đó: còn T1, không còn bản xoá. `Open` bình thường xoá T1 và không thấy `k`. `RepairDB` quét T1 và table 11, và `Get(k)` trả `v1`: key đã xoá sống lại.

Ở điểm kill thứ hai, MANIFEST mới có `LastSeq 5` ([`db/repair.cc` dòng 366](https://github.com/google/leveldb/blob/1.23/db/repair.cc#L366)), nhỏ hơn sequence 6 của lần `Delete`. Sequence của database lùi lại. Sau `Open`, sequence cuối là 5, và `Put(k2)` kế tiếp nhận lại sequence 6 của lần `Delete` đã mất.

### 6.4. Level của table sau `RepairDB`

Sau `RepairDB`, mọi table nằm ở level 0, nên compaction kế tiếp đọc và ghi lại toàn bộ dữ liệu. `WriteDescriptor` đặt mọi table ở level 0, với comment `TODO(opt): separate out into multiple levels` ([`db/repair.cc` dòng 368-373](https://github.com/google/leveldb/blob/1.23/db/repair.cc#L368-L373)). Level 0 cho phép các file chồng khoá nhau, nên đặt như vậy luôn đúng. Ca F5 ghi 100000 key ngẫu nhiên rồi chạy `RepairDB` trên database đã có compaction thật:

<details>
<summary>Output</summary>

```bash
bash run.sh f5
# -> == F5 all-level0
# ->   after 100000 puts and quiet compaction: L0=2 L1=5 L2=42 L3=0 L4=0 L5=0 L6=0
# ->                                  Compactions
# ->   Level  Files Size(MB) Time(sec) Read(MB) Write(MB)
# ->   --------------------------------------------------
# ->     0        2        8         0        0        91
# ->     1        5        9         1      105       109
# ->     2       42       82         1      170       174
# ->   (53 files, 103614640 bytes)
# -> -- RepairDB
# ->   repair-LOG: Log #146: 475 ops saved to Table #197 OK
# ->   repair-LOG: Archiving f5/000146.log: OK
# ->   repair-LOG: Table #109: 2040 entries OK
# ->   repair-LOG: Table #175: 2040 entries OK
# ->   repair-LOG: Table #172: 2040 entries OK
# ->   repair-LOG: Table #100: 2040 entries OK
# ->   repair-LOG: Table #149: 2040 entries OK
# ->   repair-LOG: Table #147: 3981 entries OK
# ->   repair-LOG: Table #196: 2040 entries OK
# ->   repair-LOG: Table #191: 2040 entries OK
# ->   repair-LOG: Table #180: 2040 entries OK
# ->   repair-LOG: Table #151: 2040 entries OK
# ->   repair-LOG: Table #187: 2040 entries OK
# ->   repair-LOG: Table #156: 2040 entries OK
# ->   repair-LOG: Table #189: 768 entries OK
# ->   repair-LOG: Table #158: 2040 entries OK
# ->   repair-LOG: Table #116: 2040 entries OK
# ->   repair-LOG: Table #163: 2040 entries OK
# ->   repair-LOG: Table #118: 2040 entries OK
# ->   repair-LOG: Table #190: 2040 entries OK
# ->   repair-LOG: Table #106: 2040 entries OK
# ->   repair-LOG: Table #101: 2040 entries OK
# ->   repair-LOG: Table #173: 2040 entries OK
# ->   repair-LOG: Table #108: 2040 entries OK
# ->   repair-LOG: Table #165: 2040 entries OK
# ->   repair-LOG: Table #117: 2040 entries OK
# ->   repair-LOG: Table #122: 2040 entries OK
# ->   repair-LOG: Table #188: 311 entries OK
# ->   repair-LOG: Table #159: 2040 entries OK
# ->   repair-LOG: Table #186: 2040 entries OK
# ->   repair-LOG: Table #161: 2040 entries OK
# ->   repair-LOG: Table #166: 2040 entries OK
# ->   repair-LOG: Table #168: 2040 entries OK
# ->   repair-LOG: Table #121: 724 entries OK
# ->   repair-LOG: Table #182: 2040 entries OK
# ->   repair-LOG: Table #185: 2040 entries OK
# ->   repair-LOG: Table #154: 2040 entries OK
# ->   repair-LOG: Table #145: 2040 entries OK
# ->   repair-LOG: Table #194: 2040 entries OK
# ->   repair-LOG: Table #193: 2040 entries OK
# ->   repair-LOG: Table #179: 2040 entries OK
# ->   repair-LOG: Table #177: 2040 entries OK
# ->   repair-LOG: Table #170: 2040 entries OK
# ->   repair-LOG: Table #184: 2040 entries OK
# ->   repair-LOG: Table #152: 2040 entries OK
# ->   repair-LOG: Table #120: 3981 entries OK
# ->   repair-LOG: Table #104: 2040 entries OK
# ->   repair-LOG: Table #103: 2040 entries OK
# ->   repair-LOG: Table #143: 2040 entries OK
# ->   repair-LOG: Table #144: 2040 entries OK
# ->   repair-LOG: Table #195: 2040 entries OK
# ->   repair-LOG: Table #197: 475 entries OK
# ->   repair-LOG: Archiving f5/MANIFEST-000002: OK
# ->   repair-LOG: **** Repaired leveldb f5; recovered 50 files; 103601606 bytes. Some data may have been lost. ****
# ->   RepairDB(paranoid_checks=0) -> OK
# ->   AddFile records in MANIFEST-000001: 50, at level 0: 50
# ->   (55 files, 104110169 bytes)
# -> -- DB::Open, then wait for background compaction
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=50 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   total keys: 100000 (iterator status OK)
# ->   after quiet compaction: L0=0 L1=4 L2=45 L3=0 L4=0 L5=0 L6=0
# ->                                  Compactions
# ->   Level  Files Size(MB) Time(sec) Read(MB) Write(MB)
# ->   --------------------------------------------------
# ->     1        4        8         0       99        99
# ->     2       45       91         0        0         0
# ->   (55 files, 104106090 bytes)
```

</details>

- **Trước `RepairDB`.** Database có `L0=2 L1=5 L2=42`. Số file mỗi level tuỳ lúc compaction nền chạy, nên đây là số của một lần chạy.
- **`RepairDB`.** Log cuối thành `Table #197` (475 op). 50 table được quét, và MANIFEST mới có 50 `AddFile`, cả 50 ở level 0.
- **Ngay sau `Open`.** `L0=50`, vượt xa `kL0_SlowdownWritesTrigger = 8` và `kL0_StopWritesTrigger = 12` ([`db/dbformat.h` dòng 31-34](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L31-L34)). Một lần ghi lúc này sẽ bị trễ 1 ms rồi chờ khi memtable đầy, cho tới khi level 0 xuống dưới 12 ([lsm.md mục 3.2](../lsm/lsm.md#32-chuyển-memtable-và-chặn-ghi)). Lab không đo điều này.
- **Sau compaction nền.** `L0=0 L1=4 L2=45`. Hàng level 1 của bảng `Compactions` có Read 99 và Write 99. Cột `MB` là MiB, vì [`db/db_impl.cc` dòng 1418-1423](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1418-L1423) chia số byte cho 1048576. Key ngẫu nhiên nên 50 file level 0 chồng khoá nhau, và compaction level 0 lấy mọi file level 0 chồng với file được chọn. Một compaction như vậy đọc và ghi lại toàn bộ dữ liệu. Hàng level 2 có Read và Write bằng 0, vì các file xuống level 2 bằng trivial move.

Cái giá của "mọi table vào level 0" ở đây là ghi lại 99 MiB một lần sau `RepairDB`.

### 6.5. Table hỏng và thư mục `lost`

`ScanTable` chỉ kiểm checksum của block khi bật `paranoid_checks` ([`db/repair.cc` dòng 227-233](https://github.com/google/leveldb/blob/1.23/db/repair.cc#L227-L233)). Ca F6 dùng table 5 gồm 200 key `key-000`-`key-199`, value 1000 byte, 40 data block, mỗi block 5 entry. Lab lật bit 0 của byte 500 trong value của `key-100`, nằm ở data block 20. Byte `V` (0x56) thành `W` (0x57). Table 10 giữ 50 key `m-*`.

- **F6a, `paranoid_checks` tắt.** `Table #5: 200 entries OK`, không báo gì. Sau `Open`, đọc đủ 250 key, và `Get(key-100)` trả value có byte 500 là `W`. Value hỏng nằm lại trong database. Đọc với `ReadOptions` mặc định cũng không kiểm checksum.
- **F6b, `paranoid_checks` bật.** `Table #5: 195 entries Corruption: block checksum mismatch`. Iterator hai tầng bỏ block lỗi rồi đi tiếp, nên đếm được 195 entry. `RepairTable` chép 195 entry sang table số 13, chuyển bản gốc vào `lost/000005.ldb`, rồi đổi tên bản chép thành `000005.ldb` (`195 entries repaired`). Sau `Open`, mất đúng 5 key của block 20, `key-100`-`key-104`.
- **F6c, table cụt.** Lab cắt 48 byte footer của table 10. `ScanTable` báo `0 entries Corruption: not an sstable (bad magic number)`. `RepairTable` tạo `000013.ldb`, nhưng không có entry nào để chép nên gọi `Abandon`. Bản chép chỉ được đổi tên khi chép được ít nhất một entry, và chỉ bị xoá khi có bước lỗi ([`db/repair.cc` dòng 316-345](https://github.com/google/leveldb/blob/1.23/db/repair.cc#L316-L345)). Ở đây số entry là 0 và `Close` thành công, nên một `000013.ldb` 0 byte nằm lại, và lần `Open` sau xoá nó vì không thuộc version nào. 50 key `m-*` chỉ còn trong `lost/000010.ldb`.

`lost/` giữ mọi thứ `RepairDB` bỏ: log đã chuyển thành table, MANIFEST cũ, và table gốc trước khi chép. LevelDB không tự đọc lại `lost/`. Muốn lấy lại một file, phải chép nó về thư mục database rồi chạy `RepairDB` lần nữa, như bước 6 của ca F7 ở mục 6.6. Table mất footer thì không lấy lại được theo cách đó. Phần (c2) của F6 chép `lost/000010.ldb` về thành `000016.ldb`, và `RepairDB` lại báo `Table #16: 0 entries Corruption: not an sstable (bad magic number)`. `Table::Open` đọc 48 byte cuối file làm footer để tìm index block ([`table/table.cc` dòng 41-55](https://github.com/google/leveldb/blob/1.23/table/table.cc#L41-L55)). Mất footer thì không tìm được block nào, dù các data block còn nguyên, nên vẫn chỉ đọc được 200 key `key-*` và 0 key `m-*`.

### 6.6. `RepairDB` và file `LOCK`

`RepairDB` không lấy lock trên file `LOCK`, nên vẫn chạy khi một process khác đang mở database. `DB::Open` lấy lock ở [`db/db_impl.cc` dòng 300](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L300), `DestroyDB` ở [dòng 1537-1540](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1537-L1540), còn `db/repair.cc` không gọi `LockFile` lần nào. Ca F7 chạy `RepairDB` trong lúc một process khác đang mở database, rồi lấy lại các lần ghi bị mất từ `lost/`:

<details>
<summary>Output</summary>

```bash
bash run.sh f7
# -> == F7 no-lock
# ->   lines matching LockFile: db/repair.cc 0, DestroyDB (db_impl.cc 1528-1560) 3
# ->   P1-LOG: Creating DB f7 since it was missing.
# ->   P1-LOG: Delete type=3 #1
# ->   P1: opened, wrote 10 keys p1-a-*, holding the database
# ->   000003.log 340
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000002 50
# ->   (4 files, 406 bytes)
# -> -- P2: DestroyDB while P1 holds the database
# ->   DestroyDB -> IO error: lock f7/LOCK: Resource temporarily unavailable
# -> -- P2: RepairDB while P1 holds the database
# ->   repair-LOG: Log #3: 10 ops saved to Table #4 OK
# ->   repair-LOG: Archiving f7/000003.log: OK
# ->   repair-LOG: Table #4: 10 entries OK
# ->   repair-LOG: Archiving f7/MANIFEST-000002: OK
# ->   repair-LOG: **** Repaired leveldb f7; recovered 1 files; 287 bytes. Some data may have been lost. ****
# ->   RepairDB(paranoid_checks=0) -> OK
# ->   000004.ldb 287
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000001 76
# ->   lost/000003.log 340
# ->   lost/MANIFEST-000002 50
# ->   (6 files, 769 bytes)
# -> -- P1 continues
# ->   P1: wrote 10 keys p1-b-* after the repair, closing
# ->   P1: closed
# ->   000004.ldb 287
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000001 76
# ->   lost/000003.log 670
# ->   lost/MANIFEST-000002 50
# ->   (6 files, 1099 bytes)
# -> -- reopen
# ->   open-LOG: Delete type=3 #1
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=1 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   keys with prefix "p1-a": 10 (iterator status OK)
# ->   keys with prefix "p1-b": 0 (iterator status OK)
# ->   000004.ldb 287
# ->   000006.log 0
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000005 85
# ->   lost/000003.log 670
# ->   lost/MANIFEST-000002 50
# ->   (7 files, 1108 bytes)
# ->   lost log holds p1-b keys: 10
# -> -- recover the lost log: copy it back under a number above every file
# ->   next free number: 7
# ->   000004.ldb 287
# ->   000006.log 0
# ->   000007.log 670
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000005 85
# ->   lost/000003.log 670
# ->   lost/MANIFEST-000002 50
# ->   (8 files, 1778 bytes)
# ->   repair-LOG: Log #7: 20 ops saved to Table #8 OK
# ->   repair-LOG: Archiving f7/000007.log: OK
# ->   repair-LOG: Log #6: 0 ops saved to Table #9 OK
# ->   repair-LOG: Archiving f7/000006.log: OK
# ->   repair-LOG: Table #4: 10 entries OK
# ->   repair-LOG: Table #8: 20 entries OK
# ->   repair-LOG: Archiving f7/MANIFEST-000005: OK
# ->   repair-LOG: **** Repaired leveldb f7; recovered 2 files; 755 bytes. Some data may have been lost. ****
# ->   RepairDB(paranoid_checks=0) -> OK
# ->   000004.ldb 287
# ->   000008.ldb 468
# ->   CURRENT 16
# ->   LOCK 0
# ->   MANIFEST-000001 111
# ->   lost/000003.log 670
# ->   lost/000006.log 0
# ->   lost/000007.log 670
# ->   lost/MANIFEST-000002 50
# ->   lost/MANIFEST-000005 85
# ->   (10 files, 2357 bytes)
# ->   f7/000004.ldb:
# ->   'p1-a-0' @ 1 : val => 'before'
# ->   'p1-a-1' @ 2 : val => 'before'
# ->   'p1-a-2' @ 3 : val => 'before'
# ->   'p1-a-3' @ 4 : val => 'before'
# ->   'p1-a-4' @ 5 : val => 'before'
# ->   'p1-a-5' @ 6 : val => 'before'
# ->   'p1-a-6' @ 7 : val => 'before'
# ->   'p1-a-7' @ 8 : val => 'before'
# ->   'p1-a-8' @ 9 : val => 'before'
# ->   'p1-a-9' @ 10 : val => 'before'
# ->   f7/000008.ldb:
# ->   'p1-a-0' @ 1 : val => 'before'
# ->   'p1-a-1' @ 2 : val => 'before'
# ->   'p1-a-2' @ 3 : val => 'before'
# ->   'p1-a-3' @ 4 : val => 'before'
# ->   'p1-a-4' @ 5 : val => 'before'
# ->   'p1-a-5' @ 6 : val => 'before'
# ->   'p1-a-6' @ 7 : val => 'before'
# ->   'p1-a-7' @ 8 : val => 'before'
# ->   'p1-a-8' @ 9 : val => 'before'
# ->   'p1-a-9' @ 10 : val => 'before'
# ->   'p1-b-0' @ 11 : val => 'after'
# ->   'p1-b-1' @ 12 : val => 'after'
# ->   'p1-b-2' @ 13 : val => 'after'
# ->   'p1-b-3' @ 14 : val => 'after'
# ->   'p1-b-4' @ 15 : val => 'after'
# ->   'p1-b-5' @ 16 : val => 'after'
# ->   'p1-b-6' @ 17 : val => 'after'
# ->   'p1-b-7' @ 18 : val => 'after'
# ->   'p1-b-8' @ 19 : val => 'after'
# ->   'p1-b-9' @ 20 : val => 'after'
# ->   open-LOG: Delete type=3 #1
# ->   DB::Open(create_if_missing=0, paranoid_checks=0) -> OK
# ->   files per level: L0=2 L1=0 L2=0 L3=0 L4=0 L5=0 L6=0
# ->   keys with prefix "p1-a": 10 (iterator status OK)
# ->   keys with prefix "p1-b": 10 (iterator status OK)
# ->   total keys: 20 (iterator status OK)
# ->   last sequence: 20
```

</details>

1. P1 mở database, ghi 10 key `p1-a-*` vào `000003.log`, và giữ database mở.
2. P2 gọi `DestroyDB` và nhận `IO error: lock f7/LOCK: Resource temporarily unavailable`. Không file nào bị xoá.
3. P2 gọi `RepairDB` và nhận OK. Log đang mở của P1 thành `Table #4`. `000003.log` và `MANIFEST-000002` của P1 vào `lost/`, và `MANIFEST-000001` cùng `CURRENT` mới được ghi.
4. P1 không biết gì, ghi tiếp 10 key `p1-b-*` rồi đóng. P1 vẫn giữ fd của log đã bị đổi tên, nên các lần ghi đi vào `lost/000003.log`, file lớn từ 340 lên 670 byte.
5. Mở lại: đủ 10 key `p1-a`, và 0 key `p1-b`.
6. Các key `p1-b` được lấy lại bằng tay. Số lớn nhất trong thư mục và trong `lost/` lúc đó là 6, của `000006.log` mà lần mở ở bước 5 tạo ra. Lab chép `lost/000003.log` về thành `000007.log` rồi chạy `RepairDB`: `Log #7: 20 ops saved to Table #8`. Sau `Open`, đọc được 10 key `p1-a`, 10 key `p1-b`, và sequence cuối là 20.

Các lần ghi của P1 sau `RepairDB` đều nhận OK, nhưng chỉ còn trong `lost/` cho tới khi được chép về. Cách lấy lại ở bước 6 có hai ràng buộc. File chép về phải mang một số chưa dùng, cả trong thư mục lẫn trong `lost/`. `RepairDB` chuyển log vào `lost/` bằng `RenameFile`, và rename đè lên file trùng tên ở đó ([`db/repair.cc` dòng 408-426](https://github.com/google/leveldb/blob/1.23/db/repair.cc#L408-L426)). Lab lấy số lớn hơn mọi số ở hai nơi đó, ở đây là 7. Các entry cũng quay lại với sequence cũ. Table 8 có lại 10 key `p1-a` với đúng sequence 1-10 như table 4, nên database giữ 30 entry cho 20 key cho tới khi compaction gộp. Hai bản `p1-a` cùng sequence và cùng value, nên đọc ra giống nhau. `RepairDB` chỉ an toàn khi chắc chắn không process nào đang mở database.

### 6.7. OS crash ngay sau `RepairDB`

`RepairDB` chỉ Sync table làm từ log (bước 2) và file tạm của `CURRENT`. Table chép lại ở `RepairTable` và descriptor `000001.dbtmp` chỉ được `Close` ([`db/repair.cc` dòng 329, 384](https://github.com/google/leveldb/blob/1.23/db/repair.cc#L384)). Kể cả nếu descriptor được Sync, tên `000001.dbtmp` cũng không làm `SyncDirIfManifest` fsync thư mục, vì hàm đó chỉ áp cho file tên `MANIFEST`. Các lần đổi tên cũng không có fsync thư mục. Lab E5 chạy trong VM của mục 5 để xem điều đó để lại gì.

Trạng thái đầu có 2000 key, value 100 byte, `write_buffer_size = 100 KiB`, mọi `Put` với `sync=true`. Table 5 và table 7 giữ 698 key mỗi table, log 6 giữ 604 key, và `MANIFEST-000002` dài 154 byte. Có hai cách làm hỏng. Cách (i) xoá `CURRENT`. Cách (ii) đổi byte ở offset 10 của `MANIFEST-000002`, trong tên comparator. Sau đó `RepairDB` chạy, và process bị crash ngay khi `RepairDB` trả về. Sau crash, ba cách mở được thử trên ba bản chép: c1 mở với `create_if_missing = false`, c2 mở với `create_if_missing = true`, c3 chạy `RepairDB` lần nữa rồi mở.

<details>
<summary>Output</summary>

```bash
SSH='ssh -p <port> lab@<vm>' bash crashpoints.sh e5
# -> == E5: RepairDB, then a crash right away
# -> -- E5 (i) sysrq
# ->   init: 2000 Puts sync=true, 2000 OK, closed
# ->   files 000005.ldb=79475#264760 000006.log=77312#264764 000007.ldb=79476#264767 CURRENT=16#264766 LOCK=0#264753 MANIFEST-000002=154#264765
# ->   sync (guest command) done
# -> 000005.ldb
# -> 000006.log
# -> 000007.ldb
# -> LOCK
# -> MANIFEST-000002
# ->   removed CURRENT
# ->   sync (guest command) done
# ->   ready
# ->     ev NewWritableFile 000008.ldb inode 264757
# ->     ev Sync 000008.ldb size=68808: jbd2 +1/+1
# ->     ev Close 000008.ldb size=68808
# ->     LOG Log #6: 604 ops saved to Table #8 OK
# ->     ev RenameFile(000006.log, lost/000006.log): OK
# ->     LOG Archiving e5-i-sysrq/000006.log: OK
# ->     LOG Table #7: 698 entries OK
# ->     LOG Table #5: 698 entries OK
# ->     LOG Table #8: 604 entries OK
# ->     ev NewWritableFile 000001.dbtmp inode 264768
# ->     ev Append 000001.dbtmp 7 bytes
# ->     ev Append 000001.dbtmp 143 bytes
# ->     ev Close 000001.dbtmp size=150
# ->     ev RenameFile(MANIFEST-000002, lost/MANIFEST-000002): OK
# ->     LOG Archiving e5-i-sysrq/MANIFEST-000002: OK
# ->     ev RenameFile(000001.dbtmp, MANIFEST-000001): OK
# ->     ev NewWritableFile 000001.dbtmp inode 264769
# ->     ev Append 000001.dbtmp 16 bytes
# ->     ev Sync 000001.dbtmp size=16: jbd2 +2/+2
# ->     ev Close 000001.dbtmp size=16
# ->     ev RenameFile(000001.dbtmp, CURRENT): OK
# ->     LOG **** Repaired leveldb e5-i-sysrq; recovered 3 files; 227759 bytes. Some data may have been lost. ****
# ->     RepairDB: OK
# ->     files 000005.ldb=79475#264760 000007.ldb=79476#264767 000008.ldb=68808#264757 CURRENT=16#264769 LOCK=0#264753 MANIFEST-000001=150#264768
# ->     lost/ 000006.log=77312 MANIFEST-000002=154
# ->   crash sysrq: RepairDB returned; jbd2 +2/+2
# ->   guest rebooted (boot_id changed)
# ->   after the crash:
# ->     files 000001.dbtmp=16#264769 000005.ldb=79475#264760 000007.ldb=79476#264767 000008.ldb=68808#264757 LOCK=0#264753 MANIFEST-000001=0#264768
# ->       lost/ 000006.log=77312 MANIFEST-000002=154
# ->     000001.dbtmp: "MANIFEST-000001\n"
# ->     MANIFEST-000001 size=0
# ->       last complete record ends at 0, last good physical record at 0, then 0 bytes
# ->     lost/MANIFEST-000002 size=154
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 3; PrevLogNumber: 0; NextFile: 4; LastSeq: 0
# ->       rec @50 len 45: LogNumber: 4; PrevLogNumber: 0; NextFile: 6; LastSeq: 699; AddFile: 2 5 79475 'k00001' @ 1 : 1 .. 'k00698' @ 698 : 1
# ->       rec @102 len 45: LogNumber: 6; PrevLogNumber: 0; NextFile: 8; LastSeq: 1397; AddFile: 2 7 79476 'k00699' @ 699 : 1 .. 'k01396' @ 1396 : 1
# ->       last complete record ends at 154, last good physical record at 154, then 0 bytes
# ->   copy c1:
# ->     open reuse_logs=0 create_if_missing=0
# ->       status: Invalid argument: e5-i-sysrq.c1: does not exist (create_if_missing is false)
# ->       files 000001.dbtmp=16#264779 000005.ldb=79475#264773 000007.ldb=79476#264777 000008.ldb=68808#264772 LOCK=0#264771 MANIFEST-000001=0#264778
# ->       lost/ 000006.log=77312 MANIFEST-000002=154
# ->   copy c2:
# ->     open reuse_logs=0 create_if_missing=1
# ->       LOG Creating DB e5-i-sysrq.c2 since it was missing.
# ->       ev NewWritableFile MANIFEST-000001 inode 264788 (existed: inode 264788, size 0)
# ->       ev Append MANIFEST-000001 7 bytes
# ->       ev Append MANIFEST-000001 34 bytes
# ->       ev Sync MANIFEST-000001 size=41: jbd2 +2/+2
# ->       ev Close MANIFEST-000001 size=41
# ->       ev NewWritableFile 000001.dbtmp inode 264789 (existed: inode 264789, size 16)
# ->       ev Append 000001.dbtmp 16 bytes
# ->       ev Sync 000001.dbtmp size=16: jbd2 +3/+3
# ->       ev Close 000001.dbtmp size=16
# ->       ev RenameFile(000001.dbtmp, CURRENT): OK
# ->       ev NewWritableFile 000003.log inode 264800
# ->       ev NewWritableFile MANIFEST-000002 inode 264801
# ->       ev Append MANIFEST-000002 7 bytes
# ->       ev Append MANIFEST-000002 28 bytes
# ->       ev Append MANIFEST-000002 7 bytes
# ->       ev Append MANIFEST-000002 8 bytes
# ->       ev Sync MANIFEST-000002 size=50: jbd2 +5/+5
# ->       ev NewWritableFile 000002.dbtmp inode 264802
# ->       ev Append 000002.dbtmp 16 bytes
# ->       ev Sync 000002.dbtmp size=16: jbd2 +6/+6
# ->       ev Close 000002.dbtmp size=16
# ->       ev RenameFile(000002.dbtmp, CURRENT): OK
# ->       LOG Delete type=3 #1
# ->       LOG Delete type=2 #8
# ->       LOG Delete type=2 #7
# ->       LOG Delete type=2 #5
# ->       ev RemoveFile MANIFEST-000001: OK
# ->       ev RemoveFile 000008.ldb: OK
# ->       ev RemoveFile 000007.ldb: OK
# ->       ev RemoveFile 000005.ldb: OK
# ->       status: OK
# ->       keys 0, first -, last -
# ->       closed
# ->       files 000003.log=0#264800 CURRENT=16#264802 LOCK=0#264781 MANIFEST-000002=50#264801
# ->       lost/ 000006.log=77312 MANIFEST-000002=154
# ->   copy c3: RepairDB again, then open
# ->       LOG Table #8: 604 entries OK
# ->       LOG Table #7: 698 entries OK
# ->       LOG Table #5: 698 entries OK
# ->       ev NewWritableFile 000001.dbtmp inode 264799 (existed: inode 264799, size 16)
# ->       ev Append 000001.dbtmp 7 bytes
# ->       ev Append 000001.dbtmp 143 bytes
# ->       ev Close 000001.dbtmp size=150
# ->       ev RenameFile(MANIFEST-000001, lost/MANIFEST-000001): OK
# ->       LOG Archiving e5-i-sysrq.c3/MANIFEST-000001: OK
# ->       ev RenameFile(000001.dbtmp, MANIFEST-000001): OK
# ->       ev NewWritableFile 000001.dbtmp inode 264782
# ->       ev Append 000001.dbtmp 16 bytes
# ->       ev Sync 000001.dbtmp size=16: jbd2 +1/+1
# ->       ev Close 000001.dbtmp size=16
# ->       ev RenameFile(000001.dbtmp, CURRENT): OK
# ->       LOG **** Repaired leveldb e5-i-sysrq.c3; recovered 3 files; 227759 bytes. Some data may have been lost. ****
# ->       RepairDB: OK
# ->       files 000005.ldb=79475#264793 000007.ldb=79476#264797 000008.ldb=68808#264792 CURRENT=16#264782 LOCK=0#264791 MANIFEST-000001=150#264799
# ->       lost/ 000006.log=77312 MANIFEST-000001=0 MANIFEST-000002=154
# ->     open reuse_logs=0 create_if_missing=0
# ->       ev NewWritableFile 000010.log inode 264783
# ->       ev NewWritableFile MANIFEST-000009 inode 264787
# ->       ev Append MANIFEST-000009 7 bytes
# ->       ev Append MANIFEST-000009 136 bytes
# ->       ev Append MANIFEST-000009 7 bytes
# ->       ev Append MANIFEST-000009 9 bytes
# ->       ev Sync MANIFEST-000009 size=159: jbd2 +2/+2
# ->       ev NewWritableFile 000009.dbtmp inode 264788
# ->       ev Append 000009.dbtmp 16 bytes
# ->       ev Sync 000009.dbtmp size=16: jbd2 +3/+3
# ->       ev Close 000009.dbtmp size=16
# ->       ev RenameFile(000009.dbtmp, CURRENT): OK
# ->       LOG Delete type=3 #1
# ->       ev RemoveFile MANIFEST-000001: OK
# ->       status: OK
# ->       keys 2000 k*=2000, first k00001, last k02000
# ->       closed
# ->       files 000005.ldb=79475#264793 000007.ldb=79476#264797 000008.ldb=68808#264792 000010.log=0#264783 CURRENT=16#264788 LOCK=0#264791 MANIFEST-000009=159#264787
# ->       lost/ 000006.log=77312 MANIFEST-000001=0 MANIFEST-000002=154
# -> -- E5 (i) kill
# ->   init: 2000 Puts sync=true, 2000 OK, closed
# ->   files 000005.ldb=79475#264803 000006.log=77312#264804 000007.ldb=79476#264807 CURRENT=16#264806 LOCK=0#264789 MANIFEST-000002=154#264805
# ->   sync (guest command) done
# -> 000005.ldb
# -> 000006.log
# -> 000007.ldb
# -> LOCK
# -> MANIFEST-000002
# ->   removed CURRENT
# ->   sync (guest command) done
# ->   ready
# ->     ev NewWritableFile 000008.ldb inode 264799
# ->     ev Sync 000008.ldb size=68808: jbd2 +1/+1
# ->     ev Close 000008.ldb size=68808
# ->     LOG Log #6: 604 ops saved to Table #8 OK
# ->     ev RenameFile(000006.log, lost/000006.log): OK
# ->     LOG Archiving e5-i-kill/000006.log: OK
# ->     LOG Table #7: 698 entries OK
# ->     LOG Table #5: 698 entries OK
# ->     LOG Table #8: 604 entries OK
# ->     ev NewWritableFile 000001.dbtmp inode 264808
# ->     ev Append 000001.dbtmp 7 bytes
# ->     ev Append 000001.dbtmp 143 bytes
# ->     ev Close 000001.dbtmp size=150
# ->     ev RenameFile(MANIFEST-000002, lost/MANIFEST-000002): OK
# ->     LOG Archiving e5-i-kill/MANIFEST-000002: OK
# ->     ev RenameFile(000001.dbtmp, MANIFEST-000001): OK
# ->     ev NewWritableFile 000001.dbtmp inode 264809
# ->     ev Append 000001.dbtmp 16 bytes
# ->     ev Sync 000001.dbtmp size=16: jbd2 +2/+2
# ->     ev Close 000001.dbtmp size=16
# ->     ev RenameFile(000001.dbtmp, CURRENT): OK
# ->     LOG **** Repaired leveldb e5-i-kill; recovered 3 files; 227759 bytes. Some data may have been lost. ****
# ->     RepairDB: OK
# ->     files 000005.ldb=79475#264803 000007.ldb=79476#264807 000008.ldb=68808#264799 CURRENT=16#264809 LOCK=0#264789 MANIFEST-000001=150#264808
# ->     lost/ 000006.log=77312 MANIFEST-000002=154
# ->   crash kill: RepairDB returned; jbd2 +2/+2
# ->   after the crash:
# ->     files 000005.ldb=79475#264803 000007.ldb=79476#264807 000008.ldb=68808#264799 CURRENT=16#264809 LOCK=0#264789 MANIFEST-000001=150#264808
# ->       lost/ 000006.log=77312 MANIFEST-000002=154
# ->     CURRENT: "MANIFEST-000001\n"
# ->     MANIFEST-000001 size=150
# ->       rec @0 len 143: Comparator: leveldb.BytewiseComparator; LogNumber: 0; NextFile: 9; LastSeq: 2000; AddFile: 0 7 79476 'k00699' @ 699 : 1 .. 'k01396' @ 1396 : 1; AddFile: 0 5 79475 'k00001' @ 1 : 1 .. 'k00698' @ 698 : 1; AddFile: 0 8 68808 'k01397' @ 1397 : 1 .. 'k02000' @ 2000 : 1
# ->       last complete record ends at 150, last good physical record at 150, then 0 bytes
# ->     lost/MANIFEST-000002 size=154
# ->       rec @0 len 28: Comparator: leveldb.BytewiseComparator
# ->       rec @35 len 8: LogNumber: 3; PrevLogNumber: 0; NextFile: 4; LastSeq: 0
# ->       rec @50 len 45: LogNumber: 4; PrevLogNumber: 0; NextFile: 6; LastSeq: 699; AddFile: 2 5 79475 'k00001' @ 1 : 1 .. 'k00698' @ 698 : 1
# ->       rec @102 len 45: LogNumber: 6; PrevLogNumber: 0; NextFile: 8; LastSeq: 1397; AddFile: 2 7 79476 'k00699' @ 699 : 1 .. 'k01396' @ 1396 : 1
# ->       last complete record ends at 154, last good physical record at 154, then 0 bytes
# ->   copy c1:
# ->     open reuse_logs=0 create_if_missing=0
# ->       ev NewWritableFile 000010.log inode 264840
# ->       ev NewWritableFile MANIFEST-000009 inode 264841
# ->       ev Append MANIFEST-000009 7 bytes
# ->       ev Append MANIFEST-000009 136 bytes
# ->       ev Append MANIFEST-000009 7 bytes
# ->       ev Append MANIFEST-000009 9 bytes
# ->       ev Sync MANIFEST-000009 size=159: jbd2 +2/+2
# ->       ev NewWritableFile 000009.dbtmp inode 264842
# ->       ev Append 000009.dbtmp 16 bytes
# ->       ev Sync 000009.dbtmp size=16: jbd2 +3/+3
# ->       ev Close 000009.dbtmp size=16
# ->       ev RenameFile(000009.dbtmp, CURRENT): OK
# ->       LOG Delete type=3 #1
# ->       ev RemoveFile MANIFEST-000001: OK
# ->       status: OK
# ->       keys 2000 k*=2000, first k00001, last k02000
# ->       closed
# ->       files 000005.ldb=79475#264813 000007.ldb=79476#264817 000008.ldb=68808#264812 000010.log=0#264840 CURRENT=16#264842 LOCK=0#264811 MANIFEST-000009=159#264841
# ->       lost/ 000006.log=77312 MANIFEST-000002=154
# ->   copy c2:
# ->     open reuse_logs=0 create_if_missing=1
# ->       ev NewWritableFile 000010.log inode 264818
# ->       ev NewWritableFile MANIFEST-000009 inode 264819
# ->       ev Append MANIFEST-000009 7 bytes
# ->       ev Append MANIFEST-000009 136 bytes
# ->       ev Append MANIFEST-000009 7 bytes
# ->       ev Append MANIFEST-000009 9 bytes
# ->       ev Sync MANIFEST-000009 size=159: jbd2 +2/+2
# ->       ev NewWritableFile 000009.dbtmp inode 264843
# ->       ev Append 000009.dbtmp 16 bytes
# ->       ev Sync 000009.dbtmp size=16: jbd2 +3/+3
# ->       ev Close 000009.dbtmp size=16
# ->       ev RenameFile(000009.dbtmp, CURRENT): OK
# ->       LOG Delete type=3 #1
# ->       ev RemoveFile MANIFEST-000001: OK
# ->       status: OK
# ->       keys 2000 k*=2000, first k00001, last k02000
# ->       closed
# ->       files 000005.ldb=79475#264823 000007.ldb=79476#264827 000008.ldb=68808#264822 000010.log=0#264818 CURRENT=16#264843 LOCK=0#264821 MANIFEST-000009=159#264819
# ->       lost/ 000006.log=77312 MANIFEST-000002=154
# ->   copy c3: RepairDB again, then open
# ->       LOG Table #8: 604 entries OK
# ->       LOG Table #7: 698 entries OK
# ->       LOG Table #5: 698 entries OK
# ->       ev NewWritableFile 000001.dbtmp inode 264828
# ->       ev Append 000001.dbtmp 7 bytes
# ->       ev Append 000001.dbtmp 143 bytes
# ->       ev Close 000001.dbtmp size=150
# ->       ev RenameFile(MANIFEST-000001, lost/MANIFEST-000001): OK
# ->       LOG Archiving e5-i-kill.c3/MANIFEST-000001: OK
# ->       ev RenameFile(000001.dbtmp, MANIFEST-000001): OK
# ->       ev NewWritableFile 000001.dbtmp inode 264829
# ->       ev Append 000001.dbtmp 16 bytes
# ->       ev Sync 000001.dbtmp size=16: jbd2 +1/+1
# ->       ev Close 000001.dbtmp size=16
# ->       ev RenameFile(000001.dbtmp, CURRENT): OK
# ->       LOG **** Repaired leveldb e5-i-kill.c3; recovered 3 files; 227759 bytes. Some data may have been lost. ****
# ->       RepairDB: OK
# ->       files 000005.ldb=79475#264833 000007.ldb=79476#264837 000008.ldb=68808#264832 CURRENT=16#264829 LOCK=0#264831 MANIFEST-000001=150#264828
# ->       lost/ 000006.log=77312 MANIFEST-000001=150 MANIFEST-000002=154
# ->     open reuse_logs=0 create_if_missing=0
# ->       ev NewWritableFile 000010.log inode 264839
# ->       ev NewWritableFile MANIFEST-000009 inode 264844
# ->       ev Append MANIFEST-000009 7 bytes
# ->       ev Append MANIFEST-000009 136 bytes
# ->       ev Append MANIFEST-000009 7 bytes
# ->       ev Append MANIFEST-000009 9 bytes
# ->       ev Sync MANIFEST-000009 size=159: jbd2 +2/+2
# ->       ev NewWritableFile 000009.dbtmp inode 264845
# ->       ev Append 000009.dbtmp 16 bytes
# ->       ev Sync 000009.dbtmp size=16: jbd2 +3/+3
# ->       ev Close 000009.dbtmp size=16
# ->       ev RenameFile(000009.dbtmp, CURRENT): OK
# ->       LOG Delete type=3 #1
# ->       ev RemoveFile MANIFEST-000001: OK
# ->       status: OK
# ->       keys 2000 k*=2000, first k00001, last k02000
# ->       closed
# ->       files 000005.ldb=79475#264833 000007.ldb=79476#264837 000008.ldb=68808#264832 000010.log=0#264839 CURRENT=16#264845 LOCK=0#264831 MANIFEST-000009=159#264844
# ->       lost/ 000006.log=77312 MANIFEST-000001=150 MANIFEST-000002=154
# -> -- E5 (ii) sysrq
# ->   init: 2000 Puts sync=true, 2000 OK, closed
# ->   files 000005.ldb=79475#264847 000006.log=77312#264848 000007.ldb=79476#264851 CURRENT=16#264850 LOCK=0#264829 MANIFEST-000002=154#264849
# ->   sync (guest command) done
# ->   flip e5-ii-sysrq/MANIFEST-000002 offset 10: 0x65 -> 0x64
# ->   sync (guest command) done
# ->   ready
# ->     ev NewWritableFile 000008.ldb inode 264846
# ->     ev Sync 000008.ldb size=68808: jbd2 +1/+1
# ->     ev Close 000008.ldb size=68808
# ->     LOG Log #6: 604 ops saved to Table #8 OK
# ->     ev RenameFile(000006.log, lost/000006.log): OK
# ->     LOG Archiving e5-ii-sysrq/000006.log: OK
# ->     LOG Table #7: 698 entries OK
# ->     LOG Table #5: 698 entries OK
# ->     LOG Table #8: 604 entries OK
# ->     ev NewWritableFile 000001.dbtmp inode 264853
# ->     ev Append 000001.dbtmp 7 bytes
# ->     ev Append 000001.dbtmp 143 bytes
# ->     ev Close 000001.dbtmp size=150
# ->     ev RenameFile(MANIFEST-000002, lost/MANIFEST-000002): OK
# ->     LOG Archiving e5-ii-sysrq/MANIFEST-000002: OK
# ->     ev RenameFile(000001.dbtmp, MANIFEST-000001): OK
# ->     ev NewWritableFile 000001.dbtmp inode 264854
# ->     ev Append 000001.dbtmp 16 bytes
# ->     ev Sync 000001.dbtmp size=16: jbd2 +2/+2
# ->     ev Close 000001.dbtmp size=16
# ->     ev RenameFile(000001.dbtmp, CURRENT): OK
# ->     LOG **** Repaired leveldb e5-ii-sysrq; recovered 3 files; 227759 bytes. Some data may have been lost. ****
# ->   (no crash line read)
# ->   guest rebooted (boot_id changed)
# ->   after the crash:
# ->     files 000001.dbtmp=16#264854 000005.ldb=79475#264847 000007.ldb=79476#264851 000008.ldb=68808#264846 CURRENT=16#264850 LOCK=0#264829 MANIFEST-000001=0#264853
# ->       lost/ 000006.log=77312 MANIFEST-000002=154
# ->     000001.dbtmp: "MANIFEST-000001\n"
# ->     CURRENT: "MANIFEST-000002\n"
# ->     MANIFEST-000001 size=0
# ->       last complete record ends at 0, last good physical record at 0, then 0 bytes
# ->     lost/MANIFEST-000002 size=154
# ->       rec @35 len 8: LogNumber: 3; PrevLogNumber: 0; NextFile: 4; LastSeq: 0
# ->       rec @50 len 45: LogNumber: 4; PrevLogNumber: 0; NextFile: 6; LastSeq: 699; AddFile: 2 5 79475 'k00001' @ 1 : 1 .. 'k00698' @ 698 : 1
# ->       rec @102 len 45: LogNumber: 6; PrevLogNumber: 0; NextFile: 8; LastSeq: 1397; AddFile: 2 7 79476 'k00699' @ 699 : 1 .. 'k01396' @ 1396 : 1
# ->       junk at 0: 35 bytes, not all zero (checksum mismatch, length 28)
# ->       last complete record ends at 154, last good physical record at 154, then 0 bytes
# ->   copy c1:
# ->     open reuse_logs=0 create_if_missing=0
# ->       status: Corruption: CURRENT points to a non-existent file: NotFound: e5-ii-sysrq.c1/MANIFEST-000002: No such file or directory
# ->       files 000001.dbtmp=16#264865 000005.ldb=79475#264858 000007.ldb=79476#264860 000008.ldb=68808#264857 CURRENT=16#264859 LOCK=0#264856 MANIFEST-000001=0#264864
# ->       lost/ 000006.log=77312 MANIFEST-000002=154
# ->   copy c2:
# ->     open reuse_logs=0 create_if_missing=1
# ->       status: Corruption: CURRENT points to a non-existent file: NotFound: e5-ii-sysrq.c2/MANIFEST-000002: No such file or directory
# ->       files 000001.dbtmp=16#264876 000005.ldb=79475#264869 000007.ldb=79476#264871 000008.ldb=68808#264868 CURRENT=16#264870 LOCK=0#264867 MANIFEST-000001=0#264875
# ->       lost/ 000006.log=77312 MANIFEST-000002=154
# ->   copy c3: RepairDB again, then open
# ->       LOG Table #8: 604 entries OK
# ->       LOG Table #7: 698 entries OK
# ->       LOG Table #5: 698 entries OK
# ->       ev NewWritableFile 000001.dbtmp inode 264887 (existed: inode 264887, size 16)
# ->       ev Append 000001.dbtmp 7 bytes
# ->       ev Append 000001.dbtmp 143 bytes
# ->       ev Close 000001.dbtmp size=150
# ->       ev RenameFile(MANIFEST-000001, lost/MANIFEST-000001): OK
# ->       LOG Archiving e5-ii-sysrq.c3/MANIFEST-000001: OK
# ->       ev RenameFile(000001.dbtmp, MANIFEST-000001): OK
# ->       ev NewWritableFile 000001.dbtmp inode 264888
# ->       ev Append 000001.dbtmp 16 bytes
# ->       ev Sync 000001.dbtmp size=16: jbd2 +1/+1
# ->       ev Close 000001.dbtmp size=16
# ->       ev RenameFile(000001.dbtmp, CURRENT): OK
# ->       LOG **** Repaired leveldb e5-ii-sysrq.c3; recovered 3 files; 227759 bytes. Some data may have been lost. ****
# ->       RepairDB: OK
# ->       files 000005.ldb=79475#264880 000007.ldb=79476#264882 000008.ldb=68808#264879 CURRENT=16#264888 LOCK=0#264878 MANIFEST-000001=150#264887
# ->       lost/ 000006.log=77312 MANIFEST-000001=0 MANIFEST-000002=154
# ->     open reuse_logs=0 create_if_missing=0
# ->       ev NewWritableFile 000010.log inode 264881
# ->       ev NewWritableFile MANIFEST-000009 inode 264889
# ->       ev Append MANIFEST-000009 7 bytes
# ->       ev Append MANIFEST-000009 136 bytes
# ->       ev Append MANIFEST-000009 7 bytes
# ->       ev Append MANIFEST-000009 9 bytes
# ->       ev Sync MANIFEST-000009 size=159: jbd2 +2/+2
# ->       ev NewWritableFile 000009.dbtmp inode 264890
# ->       ev Append 000009.dbtmp 16 bytes
# ->       ev Sync 000009.dbtmp size=16: jbd2 +3/+3
# ->       ev Close 000009.dbtmp size=16
# ->       ev RenameFile(000009.dbtmp, CURRENT): OK
# ->       LOG Delete type=3 #1
# ->       ev RemoveFile MANIFEST-000001: OK
# ->       status: OK
# ->       keys 2000 k*=2000, first k00001, last k02000
# ->       closed
# ->       files 000005.ldb=79475#264880 000007.ldb=79476#264882 000008.ldb=68808#264879 000010.log=0#264881 CURRENT=16#264890 LOCK=0#264878 MANIFEST-000009=159#264889
# ->       lost/ 000006.log=77312 MANIFEST-000001=0 MANIFEST-000002=154
```

</details>

```bash
python3 -c "print(698 + 698 + 604, 7 + 143, 698 + 698)"
# -> 2000 150 1396
```

Ba con số là tổng entry của ba table, cỡ descriptor (header 7 byte cộng record 143 byte), và số key mà `MANIFEST-000002` đã ghi trong table 5 và 7. 604 key còn lại chỉ nằm trong log 6.

`RepairDB` chạy cùng một chuỗi ở cả ba lần. Log 6 thành table 8, có Sync (jbd2 +1/+1), và log 6 vào `lost/`. Descriptor 150 byte được ghi vào `000001.dbtmp` rồi chỉ `Close`, không có dòng `ev Sync`. `MANIFEST-000002` vào `lost/`, và `000001.dbtmp` đổi tên thành `MANIFEST-000001`. `SetCurrentFile(1)` ghi một `000001.dbtmp` mới 16 byte, Sync nó (+2/+2), rồi đổi tên thành `CURRENT`. Dòng `crash` in +2/+2, tức không có commit nào sau lần đổi tên cuối.

<div align="center">

| Kiểu | Sau crash | c1 `create_if_missing=false` | c2 `create_if_missing=true` | c3 `RepairDB` rồi mở |
|:---|:---|:---|:---|:---|
| (i) sysrq | không có `CURRENT`; `000001.dbtmp` 16 byte; `MANIFEST-000001` 0 byte; 3 table | `Invalid argument: ... does not exist` | OK, 0 key; 3 table bị xoá | OK, 2000 key |
| (i) kill | `CURRENT` trỏ `MANIFEST-000001` 150 byte | OK, 2000 key | OK, 2000 key | OK, 2000 key |
| (ii) sysrq | `CURRENT` cũ trỏ `MANIFEST-000002`, file đó đã ở `lost/`; `MANIFEST-000001` 0 byte | `Corruption: CURRENT points to a non-existent file` | như c1 | OK, 2000 key |

</div>

- **(i) sysrq, sau crash.** Các lần đổi tên trước Sync của `.dbtmp` thứ hai đã commit, còn lần đổi tên thành `CURRENT` thì mất. `MANIFEST-000001` mang inode của descriptor tạm nhưng dài 0 byte. Descriptor chưa từng được Sync. Với `delalloc`, ext4 chỉ cấp block và nâng cỡ file trên đĩa khi writeback (mục 5.1). Nếu writeback của descriptor chưa chạy trước commit +2, commit đó ghi entry thư mục và inode với cỡ trên đĩa là 0. `auto_da_alloc` không giúp, vì nó chỉ cấp block trước lần đổi tên khi tên đích đã có file ([`fs/ext4/namei.c` dòng 3875-3876](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L3875-L3876)), mà `MANIFEST-000001` chưa có. Lab không đo page của descriptor trước crash, nên việc writeback chưa chạy là suy ra từ cỡ 0 byte.
- **(i) sysrq, c2.** Không có `CURRENT`, nên `create_if_missing` chạy `NewDB`, rồi `Open` tạo `MANIFEST-000002` và log 3. `RemoveObsoleteFiles` xoá table 8, 7 và 5, vì chúng không thuộc version mới. `Open` trả OK với 0 key: cả 2000 key mất mà không có lỗi nào. 604 key cuối chỉ còn trong `lost/000006.log`.
- **(ii) sysrq.** Lần chuyển `MANIFEST-000002` vào `lost/` đã commit, nhưng `CURRENT` cũ vẫn trỏ tới nó. c1 và c2 cùng lỗi `Corruption: CURRENT points to a non-existent file`, vì `CURRENT` có tồn tại nên `create_if_missing` không có tác dụng. Output thiếu các dòng sau dòng `**** Repaired ...`, gồm cả dòng `crash`. Các dòng đó chưa kịp qua ssh trước khi guest reset, và script in `(no crash line read)`.
- **c3.** Chạy `RepairDB` lần nữa luôn cho đủ 2000 key. Lần chạy thứ hai chuyển `MANIFEST-000001` 0 byte vào `lost/` và viết descriptor mới từ ba table còn nguyên.

Trong phạm vi lab, sau một lần OS crash ngay sau `RepairDB`, mở với `create_if_missing = true` có thể xoá hết table mà vẫn trả OK. Chạy lại `RepairDB` thì lấy lại được, vì table và `lost/` vẫn còn trên đĩa.

## 7. Ứng dụng trong Chromium

IndexedDB của Chromium lưu database của mỗi origin trên đĩa bằng LevelDB. Nó khác Local Storage ([storage.md mục 7](../storage/storage.md#7-ứng-dụng-trong-chromium)) ở hai option, `paranoid_checks` và `reuse_logs`, và hai option đó tạo ra một bài toán riêng. Chromium 155.0.8059.39 còn có backend SQLite, nhưng database trên đĩa chỉ dùng nó khi bật feature `kIdbSqliteBackingStore` hay `kIdbSqliteOnDiskRollout` ([bucket_context.cc dòng 226-242](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/content/browser/indexed_db/instance/bucket_context.cc#226)). Cả hai mặc định tắt ([content_features.cc dòng 533-537](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/content/public/common/content_features.cc#533)), còn database in-memory thì luôn dùng SQLite. Chromium có thể bật feature cho một phần người dùng qua field trial, nên mục này chỉ nói về mặc định trong code. Bản LevelDB trong Chromium 155.0.8059.39 ở commit `7ee830d` ([README.chromium dòng 4-5](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/README.chromium#4)). Từ tag `1.23` tới commit đó ([so sánh trên GitHub](https://github.com/google/leveldb/compare/1.23...7ee830d02b623e8ffe0b95d59a74db1e58da04c5)), không commit nào đổi `db/log_reader.cc`, `db/log_writer.cc`, `db/repair.cc`, nhánh `reuse_logs` hay `ReuseManifest`, nên các quy tắc ở mục 2 tới 6 áp nguyên.

**Bài toán.** IndexedDB mở LevelDB với `paranoid_checks = true` và env là `ChromiumEnv` ([backing_store.cc dòng 153-181](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/content/browser/indexed_db/instance/leveldb/backing_store.cc#153)). `write_buffer_size` là 4 MiB khi đĩa từ 40 MiB trở lên ([dòng 216-217](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/content/browser/indexed_db/instance/leveldb/backing_store.cc#216), [env_chromium.cc dòng 688-702](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/env_chromium.cc#688)). `reuse_logs` lấy từ constructor của `leveldb_env::Options` ([env_chromium.cc dòng 476-501](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/env_chromium.cc#476)). Trên Chrome OS nó là false. Trên nền khác nó là true, trừ máy yếu (low-end), vì lý do RAM ở [lsm.md mục 8.2](../lsm/lsm.md#82-giới-hạn-ram). Vậy trên desktop, IndexedDB chạy đúng tổ hợp V1 của mục 4 và 5.4: `reuse_logs` cùng `paranoid_checks`. Ba điều khác làm tổ hợp này đáng lo:

- **Commit mặc định không sync.** Transaction có durability `Default` lấy durability của bucket ([connection.cc dòng 347-356](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/content/browser/indexed_db/instance/connection.cc#347)). Bucket mặc định là `kRelaxed` ([bucket_info.h dòng 64-65](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/public/cpp/buckets/bucket_info.h#64)), và từ M124 bucket mặc định luôn là relaxed ([quota_database.cc dòng 146-150](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/storage/browser/quota/quota_database.cc#146)). Relaxed cho `ShouldSyncOnCommit` trả false ([backing_store.cc dòng 1460-1470](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/content/browser/indexed_db/instance/leveldb/backing_store.cc#1460)), và cờ đó thành `write_options.sync` ([leveldb_scope.cc dòng 406-408](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/indexed_db/scopes/leveldb_scope.cc#406)). Đây là cách ghi của lab E6 ở mục 5.4.
- **Một record là hai lần `write()`.** `ChromiumWritableFile::Append` gọi `write()` ngay ([env_chromium.cc dòng 354-362](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/env_chromium.cc#354)), còn `Flush` không làm gì (dòng 369-373). `EmitPhysicalRecord` gọi `Append(header)` rồi `Append(payload)`, nên header và payload đi xuống bằng hai syscall. Process chết giữa hai lần đó để lại một header 7 byte lẻ ở cuối log. Với env mặc định, đuôi cụt chỉ xuất hiện khi OS crash, khi short write, hay khi process chết giữa các mảnh của một record nhiều mảnh (ca D1).
- **`Open` lỗi `Corruption` là mất cả database.** `OpenAndVerify` ghi `corruption_info.json` khi gặp corruption ([backing_store.cc dòng 1633-1647](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/content/browser/indexed_db/instance/leveldb/backing_store.cc#1633)). `InitBackingStore` thử mở hai lần ([bucket_context.cc dòng 1288-1323](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/content/browser/indexed_db/instance/bucket_context.cc#1288)). Lần thứ hai đọc file đó, đặt `dataLoss` là `Total` với thông báo `IndexedDB (database was corrupt): ...`, rồi gọi `DestroyDatabase`, tức `leveldb::DestroyDB` ([backing_store.cc dòng 1496-1523](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/content/browser/indexed_db/instance/leveldb/backing_store.cc#1496), [dòng 312-315](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/content/browser/indexed_db/instance/leveldb/backing_store.cc#312)). IndexedDB không gọi `RepairDB`.

Chromium đã gặp bài toán này. Comment ở constructor trên nói dùng lại log trên Chrome OS cho tỷ lệ hỏng cao không chấp nhận được, ít nhất với IndexedDB, và trỏ tới crbug 460568. Issue đó có tiêu đề "IndexedDB data loss rates increase when reusing leveldb manifests" ([issues.chromium.org/41158734](https://issues.chromium.org/issues/41158734)). Mô tả công khai chỉ nêu triệu chứng trên Chrome OS: bật `reuse_logs`, chờ khoảng 10 ngày, số database hỏng tăng dần, còn các nền khác thì không đổi. Mô tả không nêu nguyên nhân.

**Cách làm.** Chromium đặt `reuse_logs = false` trên Chrome OS và giữ `reuse_logs` trên desktop, trừ máy yếu. Với database hỏng, nó không sửa mà huỷ, rồi báo cho trang qua `dataLoss`. Trang muốn commit bền thì đặt durability `strict` cho transaction, và commit khi đó chạy với `sync=true`. Lab G dưới đây cho thấy vì sao tắt `reuse_logs` giải quyết được đúng loại hỏng mà cách ghi của `ChromiumEnv` tạo ra.

Lab G không chạy Chromium. Một env mô phỏng chép cách ghi của `ChromiumWritableFile`: `Append` gọi `write()` ngay, `Flush` không làm gì, `Sync` là `fdatasync`, và file MANIFEST thì sync thư mục cha trước. Option giống IndexedDB desktop: `paranoid_checks = true`, `write_buffer_size = 4 MiB`, `WriteOptions` mặc định, và `reuse_logs` theo biến thể. Phần đầu đếm `write()` của một `Put` bằng strace. Phần sau dùng một wrapper gửi SIGKILL ngay sau khi `Append` header của record `d` trả về, rồi chạy ba phiên như mục 4. Phiên 1 ghi `a`, `b`, `c`, `d`. Phiên 2 ghi `n1`, `n2`, `n3` rồi đóng sạch. Phiên 3 mở lại.

<details>
<summary>Code (chrome.cpp)</summary>

```cpp
// Lab: LevelDB 1.23 log tail left by a process killed under a Chromium-style
// WritableFile (one write() per Append, Flush does nothing), with reuse_logs.
// One binary, several modes, each run is one process (one "session").
// ENV is "chromium" (simulated ChromiumWritableFile) or "default" (Posix env).
//   chrome trace ENV DIR      new DB, Put k (value 100 B), close; prints
//                             "MARK ..." lines so strace shows the Put
//   chrome kill ENV DIR REUSE new DB, Put a,b,c,d; SIGKILL right after the
//                             Append of d's 7-byte header returns (the 7th
//                             Append on the .log file)
//   chrome write ENV DIR REUSE PARANOID KEY...
//                             open, Put each KEY (value 100 B), close
//   chrome read ENV DIR REUSE PARANOID OLD_KEYS NEW_KEYS
//                             open, print status and which keys are present
//   chrome dump FILE          list the physical records of a log/MANIFEST file
// Options as Indexed DB on desktop: paranoid_checks from PARANOID (1 there),
// write_buffer_size 4 MiB, reuse_logs from REUSE; no snappy in this build, so
// compression is off. DB info log lines are printed as "LOG ...".
// Build:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     chrome.cpp leveldb-1.23/build/libleveldb.a -o chrome
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "db/log_format.h"
#include "db/version_edit.h"
#include "db/write_batch_internal.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/write_batch.h"
#include "util/coding.h"
#include "util/crc32c.h"

using leveldb::Slice;
using leveldb::Status;

static const size_t BLOCK = leveldb::log::kBlockSize;
static const size_t HEADER = leveldb::log::kHeaderSize;

class stdout_logger : public leveldb::Logger {
 public:
  void Logv(const char* format, std::va_list ap) override {
    char buf[1024];
    std::vsnprintf(buf, sizeof(buf), format, ap);
    size_t n = std::strlen(buf);
    while (n > 0 && buf[n - 1] == '\n') buf[--n] = '\0';
    std::printf("LOG %s\n", buf);
    std::fflush(stdout);
  }
};

static std::string base_name(const std::string& path) {
  size_t p = path.rfind('/');
  if (p == std::string::npos) return path;
  return path.substr(p + 1);
}

static std::string dir_name(const std::string& path) {
  size_t p = path.rfind('/');
  if (p == std::string::npos) return ".";
  return path.substr(0, p);
}

static Status io_error(const std::string& name) {
  return Status::IOError(name, std::strerror(errno));
}

// Copies the write path of ChromiumWritableFile (env_chromium.cc): Append is
// one write() at once (WriteAtCurrentPosAndCheck), Flush does nothing, Sync is
// fdatasync (base::File::Flush on Linux), and for a MANIFEST the parent
// directory is synced first.
class chromium_file : public leveldb::WritableFile {
 public:
  chromium_file(const std::string& name, int fd) : name_(name), fd_(fd) {}
  ~chromium_file() override {
    if (fd_ >= 0) ::close(fd_);
  }

  Status Append(const Slice& data) override {
    const char* p = data.data();
    size_t left = data.size();
    while (left > 0) {
      ssize_t n = ::write(fd_, p, left);
      if (n < 0) {
        if (errno == EINTR) continue;
        return io_error(name_);
      }
      p += n;
      left -= n;
    }
    return Status::OK();
  }
  Status Close() override {
    ::close(fd_);
    fd_ = -1;
    return Status::OK();
  }
  Status Flush() override { return Status::OK(); }
  Status Sync() override {
    if (base_name(name_).rfind("MANIFEST", 0) == 0) {
      int dfd = ::open(dir_name(name_).c_str(), O_RDONLY | O_CLOEXEC);
      if (dfd < 0) return io_error(dir_name(name_));
      int r = ::fdatasync(dfd);
      ::close(dfd);
      if (r != 0) return io_error(dir_name(name_));
    }
    if (::fdatasync(fd_) != 0) return io_error(name_);
    return Status::OK();
  }

 private:
  std::string name_;
  int fd_;
};

class chromium_env : public leveldb::EnvWrapper {
 public:
  chromium_env() : EnvWrapper(leveldb::Env::Default()) {}

  Status NewWritableFile(const std::string& f,
                         leveldb::WritableFile** r) override {
    return open_file(f, O_WRONLY | O_CREAT | O_TRUNC, r);
  }
  Status NewAppendableFile(const std::string& f,
                           leveldb::WritableFile** r) override {
    return open_file(f, O_WRONLY | O_CREAT | O_APPEND, r);
  }

 private:
  Status open_file(const std::string& f, int flags, leveldb::WritableFile** r) {
    int fd = ::open(f.c_str(), flags | O_CLOEXEC, 0644);
    if (fd < 0) {
      *r = nullptr;
      return io_error(f);
    }
    *r = new chromium_file(f, fd);
    return Status::OK();
  }
};

// kill_after_append > 0: SIGKILL right after that many Append calls on the
// .log file have returned from the wrapped file.
static int kill_after_append = 0;

class killing_file : public leveldb::WritableFile {
 public:
  killing_file(leveldb::WritableFile* target, const std::string& name)
      : target_(target), name_(name) {}
  ~killing_file() override { delete target_; }

  Status Append(const Slice& data) override {
    Status s = target_->Append(data);
    appends_++;
    if (kill_after_append > 0 && appends_ == kill_after_append) {
      std::printf("SIGKILL after Append #%d (%zu bytes) of %s\n", appends_,
                  data.size(), name_.c_str());
      std::fflush(stdout);
      kill(getpid(), SIGKILL);
    }
    return s;
  }
  Status Close() override { return target_->Close(); }
  Status Flush() override { return target_->Flush(); }
  Status Sync() override { return target_->Sync(); }

 private:
  leveldb::WritableFile* target_;
  std::string name_;
  int appends_ = 0;
};

class killing_env : public leveldb::EnvWrapper {
 public:
  explicit killing_env(leveldb::Env* base) : EnvWrapper(base) {}

  Status NewWritableFile(const std::string& f,
                         leveldb::WritableFile** r) override {
    return wrap(target()->NewWritableFile(f, r), f, r);
  }
  Status NewAppendableFile(const std::string& f,
                           leveldb::WritableFile** r) override {
    return wrap(target()->NewAppendableFile(f, r), f, r);
  }

 private:
  Status wrap(Status s, const std::string& f, leveldb::WritableFile** r) {
    if (s.ok() && base_name(f).find(".log") != std::string::npos) {
      *r = new killing_file(*r, base_name(f));
    }
    return s;
  }
};

static stdout_logger logger;
static chromium_env chromium;

static leveldb::Env* env_named(const std::string& name) {
  if (name == "chromium") return &chromium;
  if (name == "default") return leveldb::Env::Default();
  std::fprintf(stderr, "unknown env %s\n", name.c_str());
  std::exit(2);
}

static leveldb::Options make_options(leveldb::Env* env, bool reuse,
                                     bool paranoid) {
  leveldb::Options o;
  o.env = env;
  o.compression = leveldb::kNoCompression;
  o.write_buffer_size = 4 << 20;
  o.reuse_logs = reuse;
  o.paranoid_checks = paranoid;
  o.info_log = &logger;
  return o;
}

static std::string value_for(const std::string& key) {
  return std::string(100, key.back());
}

static std::vector<std::string> split(const std::string& s) {
  std::vector<std::string> out;
  std::stringstream in(s);
  std::string item;
  while (std::getline(in, item, ',')) {
    if (!item.empty()) out.push_back(item);
  }
  return out;
}

static leveldb::DB* open_or_die(const leveldb::Options& o,
                                const std::string& dir) {
  leveldb::DB* db = nullptr;
  Status s = leveldb::DB::Open(o, dir, &db);
  std::printf("open: %s\n", s.ToString().c_str());
  if (!s.ok()) std::exit(1);
  return db;
}

static void put(leveldb::DB* db, const std::string& key) {
  Status s = db->Put(leveldb::WriteOptions(), key, value_for(key));
  std::printf("put %s (%zu B): %s\n", key.c_str(), value_for(key).size(),
              s.ToString().c_str());
}

static int mode_trace(leveldb::Env* env, const std::string& dir) {
  leveldb::Options o = make_options(env, true, true);
  o.create_if_missing = true;
  leveldb::DB* db = open_or_die(o, dir);
  std::printf("MARK put k\n");
  put(db, "k");
  std::printf("MARK close\n");
  delete db;
  return 0;
}

static int mode_kill(leveldb::Env* env, const std::string& dir, bool reuse) {
  killing_env kenv(env);
  leveldb::Options o = make_options(&kenv, reuse, true);
  o.create_if_missing = true;
  leveldb::DB* db = open_or_die(o, dir);
  kill_after_append = 7;
  for (const char* k : {"a", "b", "c", "d"}) put(db, k);
  std::printf("not killed\n");
  return 1;
}

static int mode_write(leveldb::Env* env, const std::string& dir, bool reuse,
                      bool paranoid, const std::vector<std::string>& keys) {
  leveldb::DB* db = open_or_die(make_options(env, reuse, paranoid), dir);
  for (const std::string& k : keys) put(db, k);
  delete db;
  return 0;
}

static int mode_read(leveldb::Env* env, const std::string& dir, bool reuse,
                     bool paranoid, const std::string& old_keys,
                     const std::string& new_keys) {
  leveldb::DB* db = nullptr;
  Status s = leveldb::DB::Open(make_options(env, reuse, paranoid), dir, &db);
  std::printf("open: %s\n", s.ToString().c_str());
  if (!s.ok()) {
    std::printf("RESULT %s|-\n", s.ToString().c_str());
    return 0;
  }
  std::string found_new;
  for (int pass = 0; pass < 2; pass++) {
    std::vector<std::string> keys = split(pass == 0 ? old_keys : new_keys);
    std::string present;
    std::string missing;
    for (const std::string& k : keys) {
      std::string v;
      Status g = db->Get(leveldb::ReadOptions(), k, &v);
      if (g.ok() && v == value_for(k)) {
        present += " " + k;
      } else {
        missing += " " + k;
      }
    }
    std::printf("%s keys: present [%s ] missing [%s ]\n",
                pass == 0 ? "old" : "new", present.c_str(), missing.c_str());
    if (pass == 1) found_new = present;
  }
  if (found_new.empty()) found_new = " none";
  std::printf("RESULT OK|%s\n", found_new.c_str() + 1);
  delete db;
  return 0;
}

class key_lister : public leveldb::WriteBatch::Handler {
 public:
  void Put(const Slice& key, const Slice& value) override {
    out += " put " + key.ToString() + "(" + std::to_string(value.size()) + ")";
  }
  void Delete(const Slice& key) override { out += " del " + key.ToString(); }
  std::string out;
};

static const char* type_name(unsigned t) {
  switch (t) {
    case leveldb::log::kFullType:
      return "FULL";
    case leveldb::log::kFirstType:
      return "FIRST";
    case leveldb::log::kMiddleType:
      return "MIDDLE";
    case leveldb::log::kLastType:
      return "LAST";
    default:
      return "?";
  }
}

// Why the bytes at pos are not a valid physical record ("" if valid).
static std::string invalid_reason(const std::string& d, size_t pos,
                                  size_t block_end) {
  if (pos + HEADER > d.size()) return "header cut by EOF";
  const unsigned char* h = reinterpret_cast<const unsigned char*>(&d[pos]);
  unsigned len = h[4] | (h[5] << 8);
  unsigned type = h[6];
  if (type == 0 && len == 0) return "zero header (type 0, length 0)";
  if (type < 1 || type > 4) return "bad type " + std::to_string(type);
  if (pos + HEADER + len > d.size())
    return "type " + std::to_string(type) + ", length " + std::to_string(len) +
           " past EOF";
  if (pos + HEADER + len > block_end)
    return "length " + std::to_string(len) + " past block end";
  uint32_t want = leveldb::crc32c::Unmask(leveldb::DecodeFixed32(&d[pos]));
  uint32_t got = leveldb::crc32c::Value(&d[pos + 6], 1 + len);
  if (want != got) return "checksum mismatch, length " + std::to_string(len);
  return "";
}

static std::string describe(const std::string& file, unsigned type,
                            const std::string& payload) {
  if (type != leveldb::log::kFullType) return "";
  if (base_name(file).rfind("MANIFEST", 0) == 0) {
    leveldb::VersionEdit e;
    if (!e.DecodeFrom(payload).ok()) return " (undecodable edit)";
    std::string s = e.DebugString();
    std::string out;
    bool space = false;
    for (char ch : s) {
      if (ch == '\n' || ch == ' ') {
        space = true;
        continue;
      }
      if (space && !out.empty()) out += ' ';
      space = false;
      out += ch;
    }
    return " " + out;
  }
  if (payload.size() < 12) return " (too small)";
  leveldb::WriteBatch b;
  leveldb::WriteBatchInternal::SetContents(&b, payload);
  key_lister l;
  b.Iterate(&l);
  return " seq " +
         std::to_string(leveldb::WriteBatchInternal::Sequence(&b)) + l.out;
}

static int mode_dump(const std::string& file) {
  std::ifstream in(file, std::ios::binary);
  std::string d((std::istreambuf_iterator<char>(in)),
                std::istreambuf_iterator<char>());
  std::printf("dump %s: %zu bytes\n", base_name(file).c_str(), d.size());
  size_t pos = 0;
  while (pos < d.size()) {
    size_t block_end = (pos / BLOCK + 1) * BLOCK;
    if (block_end - pos < HEADER) {
      std::printf("  %6zu trailer %zu bytes\n", pos, block_end - pos);
      pos = block_end;
      continue;
    }
    std::string why = invalid_reason(d, pos, block_end);
    if (why.empty()) {
      const unsigned char* h = reinterpret_cast<const unsigned char*>(&d[pos]);
      unsigned len = h[4] | (h[5] << 8);
      std::string payload = d.substr(pos + HEADER, len);
      std::printf("  %6zu %-6s len %5u%s\n", pos, type_name(h[6]), len,
                  describe(file, h[6], payload).c_str());
      pos += HEADER + len;
      continue;
    }
    size_t start = pos;
    size_t limit = block_end < d.size() ? block_end : d.size();
    while (pos < limit) {
      if (pos > start && invalid_reason(d, pos, block_end).empty()) break;
      pos++;
    }
    std::printf("  %6zu junk %zu bytes (first: %s)\n", start, pos - start,
                why.c_str());
  }
  return 0;
}

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  if (argc < 3) {
    std::fprintf(stderr, "usage: see header comment\n");
    return 2;
  }
  std::string mode = argv[1];
  if (mode == "dump") return mode_dump(argv[2]);
  if (argc < 4) {
    std::fprintf(stderr, "bad arguments\n");
    return 2;
  }
  leveldb::Env* env = env_named(argv[2]);
  std::string dir = argv[3];
  if (mode == "trace") return mode_trace(env, dir);
  if (mode == "kill" && argc == 5) {
    return mode_kill(env, dir, std::atoi(argv[4]) != 0);
  }
  if (mode == "write" && argc >= 6) {
    std::vector<std::string> keys(argv + 6, argv + argc);
    return mode_write(env, dir, std::atoi(argv[4]) != 0,
                      std::atoi(argv[5]) != 0, keys);
  }
  if (mode == "read" && argc == 8) {
    return mode_read(env, dir, std::atoi(argv[4]) != 0,
                     std::atoi(argv[5]) != 0, argv[6], argv[7]);
  }
  std::fprintf(stderr, "bad arguments\n");
  return 2;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Part 1: strace of one Put with each env. Parts 2-4: three sessions (one
# process each) per variant, session 1 killed right after d's header Append,
# then a summary table and the byte arithmetic. Run from the lab directory:
#   bash run.sh
# strace -y prints absolute paths; writes() keeps only the file name.
set -u
C=./chrome
SUMMARY=summary.txt
: > "$SUMMARY"

writes() {
  sed -E 's#<[^>]*/([^/>]*)>#<\1>#g' "$1" |
    grep -E 'write\([0-9]+<[^>]*(\.log|MANIFEST-[0-9]+|CURRENT|\.dbtmp|\.ldb)>|MARK|\+\+\+'
}

files_of() {
  for f in $(ls "$1"); do stat -c '  %n %s' "$1/$f"; done
}

dump_all() {
  for f in $(ls "$1" | grep -E '\.log$|^MANIFEST-'); do $C dump "$1/$f"; done
}

for env in default chromium; do
  echo "=================== part 1: one Put, env=$env ==================="
  strace -f -y -x -s 12 -e trace=write -o "trace-$env.txt" \
    $C trace "$env" "trace-$env" > "trace-$env.out"
  cat "trace-$env.out"
  writes "trace-$env.txt"
  writes "trace-$env.txt" | awk -v e="$env" '/MARK put/ {on = 1} /MARK close/ {on = 0}
    on && /\.log>/ {n++; s = s " " $NF}
    END {print "env=" e ": " n " write() on the .log during Put, sizes" s}'
done

# run_variant NAME ENV REUSE
run_variant() {
  local name=$1 env=$2 reuse=$3
  local dir=$name
  echo "=================== $name: env=$env reuse_logs=$reuse paranoid_checks=1 ==================="
  mkdir "$dir"
  echo "--- session 1 (kill after the Append of d's header)"
  strace -f -y -x -s 12 -e trace=write -o "$dir-s1.txt" $C kill "$env" "$dir/db" "$reuse"
  echo "session 1 exit status $?"
  echo "strace, writes to the .log file and the end:"
  writes "$dir-s1.txt" | grep -E '\.log>|\+\+\+'
  files_of "$dir/db"
  dump_all "$dir/db"
  local cut
  cut=$(stat -c %s "$dir/db/000003.log")

  echo "--- session 2 (reuse_logs=$reuse, paranoid_checks=1)"
  $C write "$env" "$dir/db" "$reuse" 1 n1 n2 n3
  files_of "$dir/db"
  dump_all "$dir/db"
  if [ -f "$dir/db/000003.log" ]; then
    echo "hex around the junction at $cut in 000003.log:"
    xxd -s $((cut - 16)) -l 48 "$dir/db/000003.log"
  else
    echo "000003.log no longer exists"
  fi

  local p status
  for p in 1 0; do
    echo "--- session 3 (reuse_logs=$reuse, paranoid_checks=$p, copy of session 2 state)"
    cp -r "$dir/db" "$dir/p3-$p"
    status=$($C read "$env" "$dir/p3-$p" "$reuse" "$p" a,b,c,d n1,n2,n3)
    echo "$status" | grep -v '^RESULT'
    echo "$status" | grep '^RESULT' | sed "s/^RESULT /$env|$reuse|$p|/" >> "$SUMMARY"
  done
}

run_variant chromium-reuse chromium 1
run_variant chromium-noreuse chromium 0
run_variant default-reuse default 1

echo "=================== summary ==================="
echo "write path | reuse | paranoid | session 3 status | new keys present"
while IFS='|' read -r env reuse p status found; do
  if [ "$env" = chromium ]; then
    path="simulated Chromium"
  else
    path="default (Posix)"
  fi
  echo "$path | $reuse | $p | $status | $found"
done < "$SUMMARY"

echo "=================== arithmetic ==================="
echo -n "batch payload of a 100 B value, key length 1 and 2: "
python3 -c 'print(12 + 1 + 1 + 1 + 1 + 100, 12 + 1 + 1 + 2 + 1 + 100)'
echo -n "offsets of a, b, c, d; log size with d's header only: "
python3 -c 'r = 7 + 116; print(0, r, 2 * r, 3 * r, 3 * r + 7)'
echo -n "simulated Chromium: n1 offset, log size after session 2, bytes from d's header to EOF: "
python3 -c 'e = 3 * 123 + 7; t = e + 3 * (7 + 117); print(e, t, t - 3 * 123)'
echo -n "default env: n1 offset, log size after session 2: "
python3 -c 'e = 3 * 123; print(e, e + 3 * (7 + 117))'
echo -n "length field of d and n1 headers (0x74, 0x75), xxd row offsets 0x178 and 0x171: "
python3 -c 'print(0x74, 0x75, 0x178, 0x171)'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include chrome.cpp leveldb-1.23/build/libleveldb.a -o chrome
bash run.sh
# -> =================== part 1: one Put, env=default ===================
# -> LOG Creating DB trace-default since it was missing.
# -> LOG Reusing MANIFEST trace-default/MANIFEST-000001
# -> open: OK
# -> MARK put k
# -> put k (100 B): OK
# -> MARK close
# -> 199957 write(4<MANIFEST-000001>, "\x95\x7c\xb9\xc5\x22\x00\x01\x01\x1a\x6c\x65\x76"..., 41) = 41
# -> 199957 write(4<000001.dbtmp>, "MANIFEST-000"..., 16) = 16
# -> 199957 write(1<trace-default.out>, "MARK put k\n", 11) = 11
# -> 199957 write(5<000003.log>, "\x02\xfc\x0e\xe9\x74\x00\x01\x01\x00\x00\x00\x00"..., 123) = 123
# -> 199957 write(1<trace-default.out>, "MARK close\n", 11) = 11
# -> 199957 +++ exited with 0 +++
# -> env=default: 1 write() on the .log during Put, sizes 123
# -> =================== part 1: one Put, env=chromium ===================
# -> LOG Creating DB trace-chromium since it was missing.
# -> LOG Reusing MANIFEST trace-chromium/MANIFEST-000001
# -> open: OK
# -> MARK put k
# -> put k (100 B): OK
# -> MARK close
# -> 199968 write(4<MANIFEST-000001>, "\x95\x7c\xb9\xc5\x22\x00\x01", 7) = 7
# -> 199968 write(4<MANIFEST-000001>, "\x01\x1a\x6c\x65\x76\x65\x6c\x64\x62\x2e\x42\x79"..., 34) = 34
# -> 199968 write(4<000001.dbtmp>, "MANIFEST-000"..., 16) = 16
# -> 199968 write(1<trace-chromium.out>, "MARK put k\n", 11) = 11
# -> 199968 write(5<000003.log>, "\x02\xfc\x0e\xe9\x74\x00\x01", 7) = 7
# -> 199968 write(5<000003.log>, "\x01\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00"..., 116) = 116
# -> 199968 write(1<trace-chromium.out>, "MARK close\n", 11) = 11
# -> 199968 +++ exited with 0 +++
# -> env=chromium: 2 write() on the .log during Put, sizes 7 116
# -> =================== chromium-reuse: env=chromium reuse_logs=1 paranoid_checks=1 ===================
# -> --- session 1 (kill after the Append of d's header)
# -> LOG Creating DB chromium-reuse/db since it was missing.
# -> LOG Reusing MANIFEST chromium-reuse/db/MANIFEST-000001
# -> open: OK
# -> put a (100 B): OK
# -> put b (100 B): OK
# -> put c (100 B): OK
# -> SIGKILL after Append #7 (7 bytes) of 000003.log
# -> run.sh: line 37: 199977 Killed                  strace -f -y -x -s 12 -e trace=write -o "$dir-s1.txt" $C kill "$env" "$dir/db" "$reuse"
# -> session 1 exit status 137
# -> strace, writes to the .log file and the end:
# -> 199980 write(5<000003.log>, "\xa4\x04\xe9\x54\x74\x00\x01", 7) = 7
# -> 199980 write(5<000003.log>, "\x01\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00"..., 116) = 116
# -> 199980 write(5<000003.log>, "\x60\x53\x74\x65\x74\x00\x01", 7) = 7
# -> 199980 write(5<000003.log>, "\x02\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00"..., 116) = 116
# -> 199980 write(5<000003.log>, "\x23\xa3\x06\xb5\x74\x00\x01", 7) = 7
# -> 199980 write(5<000003.log>, "\x03\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00"..., 116) = 116
# -> 199980 write(5<000003.log>, "\xb0\x6c\xc2\x70\x74\x00\x01", 7) = 7
# -> 199980 +++ killed by SIGKILL +++
# ->   chromium-reuse/db/000003.log 376
# ->   chromium-reuse/db/CURRENT 16
# ->   chromium-reuse/db/LOCK 0
# ->   chromium-reuse/db/MANIFEST-000001 41
# -> dump 000003.log: 376 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# ->      369 junk 7 bytes (first: type 1, length 116 past EOF)
# -> dump MANIFEST-000001: 41 bytes
# ->        0 FULL   len    34 VersionEdit { Comparator: leveldb.BytewiseComparator LogNumber: 0 NextFile: 2 LastSeq: 0 }
# -> --- session 2 (reuse_logs=1, paranoid_checks=1)
# -> LOG Reusing MANIFEST chromium-reuse/db/MANIFEST-000001
# -> LOG Recovering log #3
# -> LOG Reusing old log chromium-reuse/db/000003.log 
# -> open: OK
# -> put n1 (100 B): OK
# -> put n2 (100 B): OK
# -> put n3 (100 B): OK
# ->   chromium-reuse/db/000003.log 748
# ->   chromium-reuse/db/CURRENT 16
# ->   chromium-reuse/db/LOCK 0
# ->   chromium-reuse/db/MANIFEST-000001 41
# -> dump 000003.log: 748 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# ->      369 junk 7 bytes (first: checksum mismatch, length 116)
# ->      376 FULL   len   117 seq 4 put n1(100)
# ->      500 FULL   len   117 seq 5 put n2(100)
# ->      624 FULL   len   117 seq 6 put n3(100)
# -> dump MANIFEST-000001: 41 bytes
# ->        0 FULL   len    34 VersionEdit { Comparator: leveldb.BytewiseComparator LogNumber: 0 NextFile: 2 LastSeq: 0 }
# -> hex around the junction at 376 in 000003.log:
# -> 00000168: 6363 6363 6363 6363 63b0 6cc2 7074 0001  ccccccccc.l.pt..
# -> 00000178: c59b 59d8 7500 0104 0000 0000 0000 0001  ..Y.u...........
# -> 00000188: 0000 0001 026e 3164 3131 3131 3131 3131  .....n1d11111111
# -> --- session 3 (reuse_logs=1, paranoid_checks=1, copy of session 2 state)
# -> LOG Reusing MANIFEST chromium-reuse/p3-1/MANIFEST-000001
# -> LOG Recovering log #3
# -> LOG chromium-reuse/p3-1/000003.log: dropping 379 bytes; Corruption: checksum mismatch
# -> open: Corruption: checksum mismatch
# -> --- session 3 (reuse_logs=1, paranoid_checks=0, copy of session 2 state)
# -> LOG Reusing MANIFEST chromium-reuse/p3-0/MANIFEST-000001
# -> LOG Recovering log #3
# -> LOG (ignoring error) chromium-reuse/p3-0/000003.log: dropping 379 bytes; Corruption: checksum mismatch
# -> LOG Reusing old log chromium-reuse/p3-0/000003.log 
# -> open: OK
# -> old keys: present [ a b c ] missing [ d ]
# -> new keys: present [ ] missing [ n1 n2 n3 ]
# -> =================== chromium-noreuse: env=chromium reuse_logs=0 paranoid_checks=1 ===================
# -> --- session 1 (kill after the Append of d's header)
# -> LOG Creating DB chromium-noreuse/db since it was missing.
# -> LOG Delete type=3 #1
# -> open: OK
# -> put a (100 B): OK
# -> put b (100 B): OK
# -> put c (100 B): OK
# -> SIGKILL after Append #7 (7 bytes) of 000003.log
# -> run.sh: line 37: 200023 Killed                  strace -f -y -x -s 12 -e trace=write -o "$dir-s1.txt" $C kill "$env" "$dir/db" "$reuse"
# -> session 1 exit status 137
# -> strace, writes to the .log file and the end:
# -> 200026 write(4<000003.log>, "\xa4\x04\xe9\x54\x74\x00\x01", 7) = 7
# -> 200026 write(4<000003.log>, "\x01\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00"..., 116) = 116
# -> 200026 write(4<000003.log>, "\x60\x53\x74\x65\x74\x00\x01", 7) = 7
# -> 200026 write(4<000003.log>, "\x02\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00"..., 116) = 116
# -> 200026 write(4<000003.log>, "\x23\xa3\x06\xb5\x74\x00\x01", 7) = 7
# -> 200026 write(4<000003.log>, "\x03\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00"..., 116) = 116
# -> 200026 write(4<000003.log>, "\xb0\x6c\xc2\x70\x74\x00\x01", 7) = 7
# -> 200026 +++ killed by SIGKILL +++
# ->   chromium-noreuse/db/000003.log 376
# ->   chromium-noreuse/db/CURRENT 16
# ->   chromium-noreuse/db/LOCK 0
# ->   chromium-noreuse/db/MANIFEST-000002 50
# -> dump 000003.log: 376 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# ->      369 junk 7 bytes (first: type 1, length 116 past EOF)
# -> dump MANIFEST-000002: 50 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len     8 VersionEdit { LogNumber: 3 PrevLogNumber: 0 NextFile: 4 LastSeq: 0 }
# -> --- session 2 (reuse_logs=0, paranoid_checks=1)
# -> LOG Recovering log #3
# -> LOG Level-0 table #5: started
# -> LOG Level-0 table #5: 438 bytes OK
# -> LOG Delete type=3 #2
# -> LOG Delete type=0 #3
# -> open: OK
# -> put n1 (100 B): OK
# -> put n2 (100 B): OK
# -> put n3 (100 B): OK
# ->   chromium-noreuse/db/000005.ldb 438
# ->   chromium-noreuse/db/000006.log 372
# ->   chromium-noreuse/db/CURRENT 16
# ->   chromium-noreuse/db/LOCK 0
# ->   chromium-noreuse/db/MANIFEST-000004 75
# -> dump 000006.log: 372 bytes
# ->        0 FULL   len   117 seq 4 put n1(100)
# ->      124 FULL   len   117 seq 5 put n2(100)
# ->      248 FULL   len   117 seq 6 put n3(100)
# -> dump MANIFEST-000004: 75 bytes
# ->        0 FULL   len    28 VersionEdit { Comparator: leveldb.BytewiseComparator }
# ->       35 FULL   len    33 VersionEdit { LogNumber: 6 PrevLogNumber: 0 NextFile: 7 LastSeq: 3 AddFile: 0 5 438 'a' @ 1 : 1 .. 'c' @ 3 : 1 }
# -> 000003.log no longer exists
# -> --- session 3 (reuse_logs=0, paranoid_checks=1, copy of session 2 state)
# -> LOG Recovering log #6
# -> LOG Level-0 table #8: started
# -> LOG Level-0 table #8: 439 bytes OK
# -> LOG Delete type=3 #4
# -> LOG Delete type=0 #6
# -> open: OK
# -> old keys: present [ a b c ] missing [ d ]
# -> new keys: present [ n1 n2 n3 ] missing [ ]
# -> --- session 3 (reuse_logs=0, paranoid_checks=0, copy of session 2 state)
# -> LOG Recovering log #6
# -> LOG Level-0 table #8: started
# -> LOG Level-0 table #8: 439 bytes OK
# -> LOG Delete type=0 #6
# -> LOG Delete type=3 #4
# -> open: OK
# -> old keys: present [ a b c ] missing [ d ]
# -> new keys: present [ n1 n2 n3 ] missing [ ]
# -> =================== default-reuse: env=default reuse_logs=1 paranoid_checks=1 ===================
# -> --- session 1 (kill after the Append of d's header)
# -> LOG Creating DB default-reuse/db since it was missing.
# -> LOG Reusing MANIFEST default-reuse/db/MANIFEST-000001
# -> open: OK
# -> put a (100 B): OK
# -> put b (100 B): OK
# -> put c (100 B): OK
# -> SIGKILL after Append #7 (7 bytes) of 000003.log
# -> run.sh: line 37: 200069 Killed                  strace -f -y -x -s 12 -e trace=write -o "$dir-s1.txt" $C kill "$env" "$dir/db" "$reuse"
# -> session 1 exit status 137
# -> strace, writes to the .log file and the end:
# -> 200072 write(5<000003.log>, "\xa4\x04\xe9\x54\x74\x00\x01\x01\x00\x00\x00\x00"..., 123) = 123
# -> 200072 write(5<000003.log>, "\x60\x53\x74\x65\x74\x00\x01\x02\x00\x00\x00\x00"..., 123) = 123
# -> 200072 write(5<000003.log>, "\x23\xa3\x06\xb5\x74\x00\x01\x03\x00\x00\x00\x00"..., 123) = 123
# -> 200072 +++ killed by SIGKILL +++
# ->   default-reuse/db/000003.log 369
# ->   default-reuse/db/CURRENT 16
# ->   default-reuse/db/LOCK 0
# ->   default-reuse/db/MANIFEST-000001 41
# -> dump 000003.log: 369 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# -> dump MANIFEST-000001: 41 bytes
# ->        0 FULL   len    34 VersionEdit { Comparator: leveldb.BytewiseComparator LogNumber: 0 NextFile: 2 LastSeq: 0 }
# -> --- session 2 (reuse_logs=1, paranoid_checks=1)
# -> LOG Reusing MANIFEST default-reuse/db/MANIFEST-000001
# -> LOG Recovering log #3
# -> LOG Reusing old log default-reuse/db/000003.log 
# -> open: OK
# -> put n1 (100 B): OK
# -> put n2 (100 B): OK
# -> put n3 (100 B): OK
# ->   default-reuse/db/000003.log 741
# ->   default-reuse/db/CURRENT 16
# ->   default-reuse/db/LOCK 0
# ->   default-reuse/db/MANIFEST-000001 41
# -> dump 000003.log: 741 bytes
# ->        0 FULL   len   116 seq 1 put a(100)
# ->      123 FULL   len   116 seq 2 put b(100)
# ->      246 FULL   len   116 seq 3 put c(100)
# ->      369 FULL   len   117 seq 4 put n1(100)
# ->      493 FULL   len   117 seq 5 put n2(100)
# ->      617 FULL   len   117 seq 6 put n3(100)
# -> dump MANIFEST-000001: 41 bytes
# ->        0 FULL   len    34 VersionEdit { Comparator: leveldb.BytewiseComparator LogNumber: 0 NextFile: 2 LastSeq: 0 }
# -> hex around the junction at 369 in 000003.log:
# -> 00000161: 6363 6363 6363 6363 6363 6363 6363 6363  cccccccccccccccc
# -> 00000171: c59b 59d8 7500 0104 0000 0000 0000 0001  ..Y.u...........
# -> 00000181: 0000 0001 026e 3164 3131 3131 3131 3131  .....n1d11111111
# -> --- session 3 (reuse_logs=1, paranoid_checks=1, copy of session 2 state)
# -> LOG Reusing MANIFEST default-reuse/p3-1/MANIFEST-000001
# -> LOG Recovering log #3
# -> LOG Reusing old log default-reuse/p3-1/000003.log 
# -> open: OK
# -> old keys: present [ a b c ] missing [ d ]
# -> new keys: present [ n1 n2 n3 ] missing [ ]
# -> --- session 3 (reuse_logs=1, paranoid_checks=0, copy of session 2 state)
# -> LOG Reusing MANIFEST default-reuse/p3-0/MANIFEST-000001
# -> LOG Recovering log #3
# -> LOG Reusing old log default-reuse/p3-0/000003.log 
# -> open: OK
# -> old keys: present [ a b c ] missing [ d ]
# -> new keys: present [ n1 n2 n3 ] missing [ ]
# -> =================== summary ===================
# -> write path | reuse | paranoid | session 3 status | new keys present
# -> simulated Chromium | 1 | 1 | Corruption: checksum mismatch | -
# -> simulated Chromium | 1 | 0 | OK | none
# -> simulated Chromium | 0 | 1 | OK | n1 n2 n3
# -> simulated Chromium | 0 | 0 | OK | n1 n2 n3
# -> default (Posix) | 1 | 1 | OK | n1 n2 n3
# -> default (Posix) | 1 | 0 | OK | n1 n2 n3
# -> =================== arithmetic ===================
# -> batch payload of a 100 B value, key length 1 and 2: 116 117
# -> offsets of a, b, c, d; log size with d's header only: 0 123 246 369 376
# -> simulated Chromium: n1 offset, log size after session 2, bytes from d's header to EOF: 376 748 379
# -> default env: n1 offset, log size after session 2: 369 741
# -> length field of d and n1 headers (0x74, 0x75), xxd row offsets 0x178 and 0x171: 116 117 376 369
```

</details>

Với env mặc định, một `Put` nhỏ là một `write()` 123 byte, vì `PosixWritableFile` gom header và payload vào buffer rồi `Flush` ghi một lần. Env mô phỏng gọi hai `write()`, 7 rồi 116 byte. Record MANIFEST cũng tách như vậy: 41 byte so với 7 và 34 byte.

<div align="center">

| Cách ghi | `reuse_logs` | `paranoid_checks` | Phiên 3 | `n1`-`n3` |
|:---|:---:|:---:|:---|:---|
| Mô phỏng `ChromiumEnv` | 1 | 1 | `Corruption: checksum mismatch` | không mở được |
| Mô phỏng `ChromiumEnv` | 1 | 0 | OK, `dropping 379 bytes` | mất cả ba |
| Mô phỏng `ChromiumEnv` | 0 | 1 và 0 | OK | còn |
| Mặc định | 1 | 1 và 0 | OK | còn |

</div>

- **Sau SIGKILL.** Log dài 376 = 369 + 7 byte: ba record 123 byte rồi header lẻ của `d`, khai độ dài 116. `Put("d")` chưa trả về.
- **Phiên 2.** Tại 369, phần còn lại của file đúng 7 byte, nên bên đọc đọc được header. `7 + 116` vượt cuối file, nên nó trả `kEof` mà không báo. Log được dùng lại với `block_offset_ = 376`, và `n1` nối ngay tại 376.
- **Phiên 3.** File dài 748 byte, nên từ header của `d` còn 379 byte, đủ cho 123. CRC được tính trên 116 byte kế tiếp, tức header và 109 byte đầu payload của `n1`, và sai. Bên đọc bỏ 379 byte, tức header lẻ cùng `n1`, `n2`, `n3` (3 × 124). Với `paranoid_checks` bật, `Open` lỗi.
- **`reuse_logs` tắt.** Phiên 2 bỏ header lẻ bằng cùng nhánh im lặng, nhưng ghi memtable thành table, tạo log mới và xoá log cũ. Header lẻ biến mất cùng file chứa nó.
- **Env mặc định.** Lúc SIGKILL, header của `d` mới nằm trong buffer của process, chưa qua `write()`. Log kết thúc sạch sau `c`, nên không có gì để hỏng.

Trong IndexedDB, lỗi `Open` ở dòng đầu bảng sẽ dẫn tới `DestroyDB` và `dataLoss` là `Total`. Đây là suy luận từ code đã dẫn, vì lab không chạy Chromium. Lab cũng không chứng minh cơ chế này là nguyên nhân của crbug 460568. Nó chỉ cho thấy với cách ghi của `ChromiumEnv`, một lần process chết đúng giữa hai `write()` đủ để lần mở thứ hai sau đó lỗi. Mục 5.4 cho kết quả tương tự với OS crash và `sync=false`: V1 lỗi `Open` ở cả 3 lần chạy. Tắt `reuse_logs` loại cả hai đường, vì đuôi hỏng không bao giờ nằm giữa file.

## 8. Sai lầm thường gặp

- **Nghĩ `Open` trả OK là không mất gì.** Một byte type bằng 5 làm bên đọc dừng lặng lẽ (mục 2.3), header toàn 0 bỏ phần còn lại của block mà không báo (mục 2.2, ca D3 ở mục 4), và log không mở được bị bỏ qua rồi bị xoá (mục 3.3). Cả ba trả OK.
- **Nghĩ `paranoid_checks` làm bên đọc log chặt hơn.** Bên đọc luôn kiểm CRC. Option này chỉ đổi việc `Open` làm gì sau một lần báo, còn các nhánh im lặng vẫn im lặng (mục 3.5).
- **Nghĩ `sync=false` chỉ mất dữ liệu khi process chết.** Ngược lại: process chết không mất gì, còn OS crash mất các lần ghi chưa được writeback rồi commit qua journal. Cửa sổ mất gồm cả thời gian chờ writeback. Trên guest ext4 với `commit=30` ở mục 5, crash ở T=60 của E6 mất các `Put` của gần 55 s cuối (mục 5.1, 5.4).
- **Nghĩ `DB::Open` trả về là các thay đổi file của nó đã bền.** Lần đổi tên `CURRENT` và các lần xoá chưa có commit nào sau chúng. Sau OS crash, đĩa có thể quay về trạng thái trước lần `Open` đó (mục 5.2).
- **Bật `reuse_logs` mà không tính tới đuôi log hỏng.** Đuôi hỏng sau crash thành chỗ hỏng giữa file ở lần mở thứ hai. Dữ liệu của một phiên đóng sạch có thể mất, hay `Open` lỗi khi bật `paranoid_checks` (mục 4, 5.4, 7).
- **Tin `RepairDB` như một phép kiểm.** Nó không kiểm checksum của log (mục 6.2), có thể làm key đã xoá sống lại (mục 6.3), đưa mọi table vào level 0 (mục 6.4), không lấy `LOCK` (mục 6.6) và không Sync descriptor (mục 6.7).
- **Mở với `create_if_missing = true` sau một lần OS crash ngay sau `RepairDB`.** Nếu `RepairDB` chạy vì mất `CURRENT`, crash có thể làm mất lần đổi tên thành `CURRENT`. `Open` lúc đó trả OK và xoá mọi table (mục 6.7, ca (i) sysrq). Đây là cùng cơ chế với ca mất `CURRENT` ở [storage.md mục 3.5](../storage/storage.md#35-lỗi-khi-mở-database). Chạy lại `RepairDB` thì lấy lại được dữ liệu.

## 9. Tóm tắt nhanh (cheat sheet)

- **Log**: block 32768 byte, header 7 byte, mảnh FULL, FIRST, MIDDLE, LAST. Block còn dưới 7 byte thì writer lấp byte 0. Còn đúng 7 byte thì mảnh đầu của một batch là FIRST rỗng.
- **Bên đọc log**: chỗ cụt ở cuối file bị bỏ lặng lẽ. Chỗ hỏng trước cuối file bị báo và kéo theo phần còn lại của block. Header toàn 0 làm bên đọc bỏ lặng lẽ phần còn lại của block, còn type 5 có CRC đúng làm nó dừng hẳn mà không báo. Mảnh sai thứ tự bị báo với tên `partial record without end` hay `missing start of fragmented record`.
- **`DB::Open`**: đọc `CURRENT`, áp mọi edit của MANIFEST, kiểm table thiếu, replay mọi log có số từ `LogNumber` trở lên, ghi memtable thành table level 0, viết MANIFEST mới, đổi `CURRENT`, rồi xoá file cũ. MANIFEST hỏng luôn làm `Open` lỗi. Log hỏng chỉ làm `Open` lỗi khi bật `paranoid_checks`.
- **`reuse_logs`**: giữ log cuối và MANIFEST cũ, ghi nối ngay sau đuôi cũ. Đuôi cụt thành chỗ hỏng giữa file ở lần mở thứ hai.
- **Độ bền trên ext4 `data=ordered` của mục 5**: process chết không mất gì. OS crash mất các lần append chưa qua commit jbd2 (`Put` với `sync=false`), cùng lần đổi tên `CURRENT` và các lần xoá của `Open`. Ở P5 của mục 5.2, `fdatasync` của log làm các thay đổi đó bền theo, vì nó commit transaction đang chạy, mà mỗi journal chỉ có một transaction đang chạy.
- **`RepairDB`**: đọc log không kiểm CRC, quét mọi table, đặt mọi table ở level 0, ghi một MANIFEST số 1, chuyển phần bỏ đi vào `lost/`. Không lấy `LOCK`, không Sync descriptor.
- **IndexedDB trong Chromium**: `paranoid_checks` bật, `reuse_logs` bật trên desktop và tắt trên Chrome OS, commit mặc định không sync. `Open` lỗi `Corruption` thì database bị huỷ bằng `DestroyDB` và trang nhận `dataLoss`.

## 10. Nguồn tham khảo

- Google, *LevelDB*, mã nguồn tag `1.23`, 2021. Dùng nhiều nhất: `db/log_reader.cc` và `db/log_writer.cc` về định dạng log, `db/db_impl.cc` về `DB::Open` và replay log, `db/version_set.cc` về đọc MANIFEST và `reuse_logs`, `db/repair.cc` về `RepairDB`, cùng `db/filename.cc`, `db/builder.cc`, `util/env_posix.cc`, `include/leveldb/options.h` và `include/leveldb/db.h`. [github.com](https://github.com/google/leveldb/tree/1.23)
- J. Dean, S. Ghemawat, *leveldb Log format* (`doc/log_format.md`), bản ở tag `1.23`, 2021, về block, mảnh và cách bên đọc bắt đầu lại sau chỗ hỏng. [log_format.md](https://github.com/google/leveldb/blob/1.23/doc/log_format.md)
- S. Ghemawat, *LevelDB now attempts to reuse the preceding MANIFEST and log file when re-opened*, commit `ac1d69d`, 2014, về mục đích của `reuse_logs`: bỏ ba lần `fdatasync` và một compaction ở mỗi lần mở. [github.com](https://github.com/google/leveldb/commit/ac1d69da31205a979b5a8510f33c31ae977530f0)
- The kernel development community, *ext4 General Information*, tài liệu kernel Linux v6.8, mục Mount options về `commit`, `data=ordered`, `delalloc` và `auto_da_alloc`. [kernel.org](https://www.kernel.org/doc/html/v6.8/admin-guide/ext4.html)
- The kernel development community, *Linux Magic System Request Key Hacks*, tài liệu kernel Linux v6.8, về lệnh `b` của `/proc/sysrq-trigger`: khởi động lại ngay, không sync, không unmount. [kernel.org](https://www.kernel.org/doc/html/v6.8/admin-guide/sysrq.html)
- Linux, mã nguồn tag `v6.8`, 2024. `include/linux/jbd2.h`, `fs/jbd2/transaction.c`, `fs/jbd2/journal.c` và `fs/jbd2/commit.c` về transaction đang chạy, commit được yêu cầu và dòng đầu của `/proc/fs/jbd2/<dev>/info`. `fs/ext4/fsync.c`, `fs/ext4/fast_commit.c`, `fs/ext4/inode.c` và `fs/ext4/namei.c` về `fdatasync`, `i_disksize` và `auto_da_alloc`. Các đoạn được dẫn có nguyên văn trong kernel Ubuntu 6.8.0-147 của guest. [github.com](https://github.com/torvalds/linux/tree/v6.8)
- Chromium, mã nguồn tag `155.0.8059.39`, 2026. `third_party/leveldatabase/` (`README.chromium`, `env_chromium.cc`) về bản LevelDB đi kèm, `reuse_logs` theo nền và cách ghi của `ChromiumWritableFile`. `content/browser/indexed_db/instance/` (`leveldb/backing_store.cc`, `bucket_context.cc`, `connection.cc`), `components/services/storage/` (`public/cpp/buckets/bucket_info.h`, `indexed_db/scopes/leveldb_scope.cc`) và `storage/browser/quota/quota_database.cc` về option của IndexedDB, durability và cách xử lý database hỏng. `content/public/common/content_features.cc` cùng `bucket_context.cc` về backend SQLite, mặc định tắt. [chromium.googlesource.com](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/)
- Chromium issue tracker, *IndexedDB data loss rates increase when reusing leveldb manifests* (crbug 460568), 2015, phần mô tả công khai về triệu chứng trên Chrome OS. [issues.chromium.org](https://issues.chromium.org/issues/41158734)
