# Memtable (LevelDB)

> Note này đọc sau [storage.md](../storage.md), note về cách LevelDB đặt dữ liệu lên đĩa, và sau [lsm.md](../../lsm/lsm.md), note về cấu trúc LSM-tree của LevelDB. Cần nắm trước internal key và sequence number ([storage.md mục 4.2](../storage.md#42-internal-key) tới [4.4](../storage.md#44-sequence-number-và-snapshot)), và đường ghi qua log rồi memtable ([storage.md mục 5.2](../storage.md#52-ghi-log-và-chèn-memtable)). Mục 6 dùng store release và load acquire, viết ở [release.md](../../../../multithread/memory-order/types/release/release.md) và [acquire.md](../../../../multithread/memory-order/types/acquire/acquire.md). Ở đây là cấu trúc bên trong memtable của LevelDB 1.23: byte của một entry, skip list, arena cấp bộ nhớ, quy tắc đọc ghi đồng thời, cách `Get` tìm trong memtable, và vòng đời của immutable memtable. Lý thuyết skip list nói chung (phân tích xác suất, các biến thể) chỉ có phần cần dùng, phần còn lại sẽ viết ở `ds/skip-list/`.
>
> Điều đáng ngạc nhiên nhất: một memtable 4 MiB chứa được 3981 entry có value 1000 byte, nhưng chỉ 3067 entry có value 990 byte (mục 5.4). Entry nhỏ hơn mà chứa được ít hơn, vì arena xử lý object trên và dưới 1024 byte theo hai cách khác nhau. Thêm nữa, xoá key làm memtable lớn thêm: 1000 lần `Delete` làm usage tăng 49248 byte, tức 12 block 4104 byte (mục 5.2).
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, x86-64, CPU Intel Core Ultra 7 165H với 22 CPU logic (6 P-core hai luồng, 8 E-core, 2 LP E-core), g++ 11.4, cmake 3.25.2, Python 3.10, glibc 2.35 và gdb 12.1. LevelDB là source ở tag `1.23`, build bằng cmake bản Release, tắt test và benchmark, không có snappy và thư viện crc32c. Lệnh build trong các khối Output chạy trong thư mục chứa source `leveldb-1.23/`, với thư mục build cmake là `leveldb-1.23/build/`. Lab đồng thời ở mục 6 chạy không ghim CPU, và kết quả của chúng đổi theo lịch chạy thread. Mọi chương trình khác đều tất định: chạy 5 lần cho cùng một output.

## 1. Ý chính cần nắm

> **Memtable là bảng đã sắp xếp trong RAM, nhận mọi lần ghi sau khi lần ghi đó đã vào log.** Mỗi `Put` hay `Delete` thêm một entry mới vào skip list. Entry cũ không bao giờ bị sửa hay xoá khỏi memtable. Bộ nhớ lấy từ arena theo block 4096 byte, riêng object lớn hơn 1024 byte có block riêng đúng cỡ, và mọi block chỉ được trả lại khi cả memtable bị huỷ. Một writer chèn trong lúc nhiều reader đọc mà không lock: writer nối node bằng store release, reader đọc con trỏ bằng load acquire.

- **Là gì:** một `MemTable` gồm một skip list và một arena. Arena chứa cả entry lẫn node của skip list. Mỗi node giữ con trỏ tới một entry, và entry là chuỗi byte `varint32(độ dài internal key) | internal key | varint32(độ dài value) | value`.
- **Để làm gì:** giữ các lần ghi mới nhất theo thứ tự internal key. `Get` hỏi memtable trước mọi file, nên đọc được dữ liệu vừa ghi. Khi đầy, memtable được ghi ra một file table đã sắp sẵn ([lsm.md mục 4.1](../../lsm/lsm.md#41-ghi-memtable-thành-table)).
- **Vì sao skip list và arena:** skip list chèn và tìm trong $O(\log n)$ kỳ vọng, và cho phép đọc không lock khi chỉ có một writer. Arena cấp bộ nhớ chỉ bằng cách tăng một con trỏ. Nó không cần hàm giải phóng từng phần, vì memtable không bao giờ xoá entry.

## 2. Vai trò của memtable

Memtable là nơi đầu tiên chứa dữ liệu mới, và là nơi đầu tiên `Get` tìm. Mỗi lần ghi đi theo thứ tự sau:

1. `DBImpl::Write` gom các batch đang chờ thành một nhóm ([lsm.md mục 3.1](../../lsm/lsm.md#31-hàng-đợi-writer-và-group-commit)).
2. Writer đứng đầu nhóm ghi nhóm đó thành một record của log, rồi gọi `WriteBatchInternal::InsertInto` để chèn vào memtable ([storage.md mục 5.2](../storage.md#52-ghi-log-và-chèn-memtable)).
3. `InsertInto` gọi `MemTable::Add` cho từng `Put` và `Delete`, mỗi thao tác một sequence number tăng dần ([`db/write_batch.cc` dòng 121-128](https://github.com/google/leveldb/blob/1.23/db/write_batch.cc#L121-L128)). `Delete` cũng là một lần `Add`, với type `kTypeDeletion` và value rỗng.

Đường đọc đi ngược lại. `DBImpl::Get` hỏi memtable đang ghi (`mem_`), rồi immutable memtable (`imm_`) nếu có, rồi mới tới các file ([`db/db_impl.cc` dòng 1140-1149](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1140-L1149), [lsm.md mục 6.1](../../lsm/lsm.md#61-get)).

Ý tưởng này có từ trước LevelDB. LSM-tree giữ thành phần C0 hoàn toàn trong bộ nhớ: mỗi bản ghi mới được ghi log trước, rồi chèn vào C0, và mọi lần tìm xem C0 trước thành phần trên đĩa ([O'Neil và cộng sự, 1996](https://doi.org/10.1007/s002360050048), mục 2). Bigtable gọi bộ đệm đó là memtable: "the recently committed ones are stored in memory in a sorted buffer called a memtable" ([Chang và cộng sự, 2006](https://www.usenix.org/conference/osdi-06/bigtable-distributed-storage-system-structured-data), mục 5.3). Paper LSM-tree gợi ý cây 2-3 hay cây AVL cho C0 (mục 2.1). LevelDB dùng skip list, và cấu trúc này cho phép reader đọc không lock khi chỉ có một writer (mục 6).

Database giữ tối đa hai memtable cùng lúc. Ba thành viên của `DBImpl` giữ chúng ([`db/db_impl.h` dòng 177-179](https://github.com/google/leveldb/blob/1.23/db/db_impl.h#L177-L179)):

<div align="center">

| Thành viên | Kiểu | Vai trò |
|:---|:---|:---|
| `mem_` | `MemTable*` | Memtable đang nhận ghi (mutable) |
| `imm_` | `MemTable*` | Memtable đã đầy, chờ thread nền flush (immutable); `nullptr` khi không có |
| `has_imm_` | `std::atomic<bool>` | Cho thread nền biết `imm_` khác `nullptr` mà không cần lock |

</div>

Trước mỗi nhóm ghi, `MakeRoomForWrite` kiểm `mem_->ApproximateMemoryUsage() <= options_.write_buffer_size` ([`db/db_impl.cc` dòng 1347-1350](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1347-L1350)). Còn chỗ thì ghi tiếp vào `mem_`. Hết chỗ mà `imm_` đang rỗng thì LevelDB mở log mới, chuyển `mem_` thành `imm_`, tạo memtable mới và xếp lịch flush ([dòng 1360-1381](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1360-L1381)). Hết chỗ mà `imm_` chưa flush xong thì writer chờ. Cả ba nhánh đã được đo ở [lsm.md mục 3.2](../../lsm/lsm.md#32-chuyển-memtable-và-chặn-ghi). Flush xong, `CompactMemTable` bỏ tham chiếu của `imm_` và đặt `imm_ = nullptr` ([dòng 572-575](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L572-L575)).

Memtable cũng được chuyển khi còn chỗ. `CompactRange` gọi `Write(nullptr)` qua `TEST_CompactMemTable` để flush memtable trước khi compact ([dòng 593](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L593), [dòng 638-640](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L638-L640)). `Write` truyền `force = true` cho `MakeRoomForWrite` ([dòng 1216](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1216)). `force` tắt lần chờ 1 ms khi level 0 nhiều file ([dòng 1328](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1328)) và tắt nhánh còn chỗ ([dòng 1347-1348](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1347-L1348)), nên memtable được chuyển kể cả khi rỗng ([lsm.md mục 3.2](../../lsm/lsm.md#32-chuyển-memtable-và-chặn-ghi)). Flush một memtable rỗng không tạo file table nào ([lsm.md mục 4.1](../../lsm/lsm.md#41-ghi-memtable-thành-table)).

`write_buffer_size` mặc định là 4 MiB ([`include/leveldb/options.h` dòng 82](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L82)), và bị kẹp vào khoảng 64 KiB tới 1 GiB khi mở database ([`db/db_impl.cc` dòng 102](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L102)). Comment ở `options.h` nhắc rằng có thể có hai write buffer trong bộ nhớ cùng lúc ([dòng 78-79](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L78-L79)): đó là `mem_` và `imm_`. Iterator còn có thể giữ thêm một memtable đã flush (mục 8.2). `doc/impl.md` mô tả ngưỡng chuyển là cỡ file log: "When the log file grows above a certain size (4MB by default)" ([`doc/impl.md` dòng 67](https://github.com/google/leveldb/blob/1.23/doc/impl.md?plain=1#L67)). Code thì kiểm cỡ arena của memtable, và cỡ đó còn tính node skip list và phần block bị bỏ (mục 5).

> **Cỡ memtable là bộ nhớ arena, không phải số byte người dùng ghi.** `ApproximateMemoryUsage()` trả `arena_.MemoryUsage()` ([`db/memtable.cc` dòng 26](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L26)). Con số đó tính cả node skip list, phần đệm và phần block bị bỏ. Với key 16 byte và value 10 byte, nó gấp 2.271 lần số byte key và value (mục 5.4).

Giao diện của `MemTable` nhỏ ([`db/memtable.h` dòng 20-83](https://github.com/google/leveldb/blob/1.23/db/memtable.h#L20-L83)):

<div align="center">

| Hàm | Việc | Mục |
|:---|:---|:---|
| `Ref()`, `Unref()` | Tăng, giảm `refs_`; về 0 thì `delete this` | 8.1 |
| `Add(seq, type, key, value)` | Mã hoá entry vào arena, rồi chèn con trỏ tới nó vào skip list | 3, 4.4 |
| `Get(lkey, &value, &s)` | Tìm entry mới nhất của user key có sequence không quá sequence của `lkey` | 7 |
| `NewIterator()` | Iterator duyệt mọi entry theo thứ tự internal key, kể cả bản cũ và bản xoá | 7.2 |
| `ApproximateMemoryUsage()` | Bộ nhớ arena đã cấp | 5 |

</div>

Bốn thành viên dữ liệu khai báo theo thứ tự dưới đây ([`db/memtable.h` dòng 75-82](https://github.com/google/leveldb/blob/1.23/db/memtable.h#L75-L82)):

```cpp
  typedef SkipList<const char*, KeyComparator> Table;

  ~MemTable();  // Private since only Unref() should be used to delete it

  KeyComparator comparator_;
  int refs_;
  Arena arena_;
  Table table_;
```

Key của skip list là `const char*`, trỏ tới đầu một entry trong arena. `KeyComparator` đọc internal key có tiền tố độ dài ở hai con trỏ, rồi so bằng `InternalKeyComparator` ([`db/memtable.cc` dòng 28-34](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L28-L34)). `arena_` khai báo trước `table_`, nên được dựng trước. Thứ tự này cần thiết: constructor của skip list cấp head node từ arena ([`db/memtable.cc` dòng 21-22](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L21-L22)). Destructor để private, nên chỉ `Unref()` mới xoá được memtable.

## 3. Định dạng entry

Mỗi lần `Add` ghi một entry là một khối byte liền trong arena. Gọi $k$ là độ dài user key và $v$ là độ dài value, tính bằng byte:

$$
\begin{aligned}
\texttt{entry} &= \texttt{varint32}(k+8) \,\|\, \texttt{user\_key} \,\|\, \texttt{tag} \,\|\, \texttt{varint32}(v) \,\|\, \texttt{value} \\
\texttt{tag} &= (\texttt{sequence} \ll 8) \mid \texttt{type} \quad \text{(fixed64, little-endian)} \\
\texttt{encoded\_len} &= \mathrm{VarintLength}(k+8) + k + 8 + \mathrm{VarintLength}(v) + v
\end{aligned}
$$

Ba trường giữa là internal key: user key nối với tag 8 byte ([storage.md mục 4.2](../storage.md#42-internal-key)). Tag giữ sequence number ở 56 bit cao và type ở 8 bit thấp. Tag ghi little-endian, nên byte đầu tiên của tag là type. Type chỉ có hai giá trị, `kTypeDeletion = 0x0` và `kTypeValue = 0x1` ([`db/dbformat.h` dòng 54](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L54)). Varint là số nguyên mỗi byte mang 7 bit ([storage.md mục 4.1](../storage.md#41-fixed-width-và-varint)).

`MemTable::Add` tính `encoded_len`, xin đúng chừng ấy byte từ arena, ghi lần lượt năm trường, rồi chèn con trỏ tới entry vào skip list ([`db/memtable.cc` dòng 83-98](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L83-L98)):

```cpp
  size_t key_size = key.size();
  size_t val_size = value.size();
  size_t internal_key_size = key_size + 8;
  const size_t encoded_len = VarintLength(internal_key_size) +
                             internal_key_size + VarintLength(val_size) +
                             val_size;
  char* buf = arena_.Allocate(encoded_len);
  char* p = EncodeVarint32(buf, internal_key_size);
  std::memcpy(p, key.data(), key_size);
  p += key_size;
  EncodeFixed64(p, (s << 8) | type);
  p += 8;
  p = EncodeVarint32(p, val_size);
  std::memcpy(p, value.data(), val_size);
  assert(p + val_size == buf + encoded_len);
  table_.Insert(buf);
```

Mọi type đều có đủ năm trường. Bản xoá cũng ghi trường độ dài value, với giá trị 0. Entry trong memtable không nén gì: mỗi entry chứa trọn internal key của nó. Khi ghi ra file table, key được nén theo phần đầu chung với key đứng trước ([sstable.md mục 4.1](../sstable/sstable.md#41-entry-và-prefix-compression)).

Chương trình dưới đây tạo một memtable, `Add` bốn entry, rồi in byte thật của từng entry. Ký hiệu `abc@5` nghĩa là user key `abc` với sequence 5. Bốn entry khác nhau đúng một yếu tố:

- `abc@5`: entry thường, value `hello`.
- `abc@6`: cùng user key, là bản xoá.
- `k@7`: value 200 byte, nên độ dài value cần varint 2 byte.
- `K...K@8`: user key 130 byte, nên độ dài internal key 138 cần varint 2 byte.

Sau mỗi `Add`, chương trình in `encoded_len` theo công thức và trạng thái arena. Sau đó nó duyệt memtable bằng `NewIterator()`, giải mã lại từng trường bằng hàm của LevelDB, và ghi byte thô của các entry theo thứ tự iterator ra một file. Trạng thái arena là thành viên private, nên chương trình bọc các `#include` của LevelDB trong `#define private public`. Các chương trình sau đọc thành viên private theo cùng cách.

<details>
<summary>Code</summary>

```cpp
// Dumps the real bytes of memtable entries and decodes each field with
// LevelDB's own coding helpers. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     entry.cpp leveldb-1.23/build/libleveldb.a -o entry && ./entry
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "db/dbformat.h"
// Expose MemTable::arena_ and the Arena allocation state, read only.
#define private public
#include "db/memtable.h"
#include "util/arena.h"
#undef private
#include "leveldb/comparator.h"
#include "leveldb/iterator.h"
#include "util/coding.h"

struct add_op {
  uint64_t seq;
  leveldb::ValueType type;
  std::string key;
  std::string value;
  size_t encoded_len;
};

static std::string hex(const char* p, size_t n) {
  std::string s;
  char b[4];
  for (size_t i = 0; i < n; i++) {
    std::snprintf(b, sizeof(b), "%02x", static_cast<unsigned char>(p[i]));
    if (i > 0) s += ' ';
    s += b;
  }
  return s;
}

static std::string show_bytes(const char* p, size_t n) {
  if (n <= 32) return hex(p, n);
  return hex(p, 24) + " ... " + hex(p + n - 8, 8);
}

static std::string show_key(const leveldb::Slice& k) {
  if (k.size() <= 8) return "'" + k.ToString() + "'";
  return "'" + std::string(1, k[0]) + "' x " + std::to_string(k.size());
}

int main() {
  leveldb::InternalKeyComparator icmp(leveldb::BytewiseComparator());
  leveldb::MemTable* mem = new leveldb::MemTable(icmp);
  mem->Ref();

  std::vector<add_op> ops = {
      {5, leveldb::kTypeValue, "abc", "hello", 0},
      {6, leveldb::kTypeDeletion, "abc", "", 0},
      {7, leveldb::kTypeValue, "k", std::string(200, 'v'), 0},
      {8, leveldb::kTypeValue, std::string(130, 'K'), "x", 0},
  };

  std::printf("before any Add: %zu blocks, %zu left in block, memory usage %zu\n",
              mem->arena_.blocks_.size(), mem->arena_.alloc_bytes_remaining_,
              mem->ApproximateMemoryUsage());
  for (add_op& op : ops) {
    size_t k = op.key.size(), v = op.value.size();
    // Same formula as MemTable::Add (db/memtable.cc:83-88)
    op.encoded_len = leveldb::VarintLength(k + 8) + k + 8 +
                     leveldb::VarintLength(v) + v;
    leveldb::Arena& a = mem->arena_;
    uintptr_t p0 = reinterpret_cast<uintptr_t>(a.alloc_ptr_);
    size_t r0 = a.alloc_bytes_remaining_;
    mem->Add(op.seq, op.type, op.key, op.value);
    size_t used = r0 - a.alloc_bytes_remaining_;
    // Add allocates the entry (unaligned), then the node (8-byte aligned).
    size_t pad = (8 - (p0 + op.encoded_len) % 8) % 8;
    size_t node = used - op.encoded_len - pad;
    std::printf("Add seq=%llu type=%d key=%s vlen=%zu: encoded_len = %d+%zu+8+%d+%zu = %zu\n",
                static_cast<unsigned long long>(op.seq), op.type,
                show_key(op.key).c_str(), v, leveldb::VarintLength(k + 8), k,
                leveldb::VarintLength(v), v, op.encoded_len);
    std::printf("  arena: %zu bytes taken = entry %zu + pad %zu + node %zu (height %zu), %zu left in block, memory usage %zu\n",
                used, op.encoded_len, pad, node, (node - 8) / 8,
                a.alloc_bytes_remaining_, mem->ApproximateMemoryUsage());
  }

  std::string all;
  leveldb::Iterator* it = mem->NewIterator();
  int n = 0;
  for (it->SeekToFirst(); it->Valid(); it->Next(), n++) {
    leveldb::Slice ikey = it->key();
    const char* start = ikey.data() - leveldb::VarintLength(ikey.size());
    const char* value_end = it->value().data() + it->value().size();
    size_t len = value_end - start;

    // Decode every field again from the entry start.
    uint32_t klen, vlen;
    const char* p = leveldb::GetVarint32Ptr(start, start + 5, &klen);
    size_t klen_bytes = p - start;
    leveldb::Slice user_key(p, klen - 8);
    uint64_t tag = leveldb::DecodeFixed64(p + klen - 8);
    const char* q = leveldb::GetVarint32Ptr(p + klen, p + klen + 5, &vlen);
    size_t vlen_bytes = q - (p + klen);

    const add_op* op = nullptr;
    for (const add_op& o : ops)
      if (o.seq == (tag >> 8)) op = &o;

    std::printf("entry %d at +%zu in entries.bin, %zu bytes: %s\n", n,
                all.size(), len, show_bytes(start, len).c_str());
    std::printf("  klen varint %s = %u | user key %s | tag %s = 0x%016llx: seq %llu type %llu\n",
                hex(start, klen_bytes).c_str(), klen,
                show_key(user_key).c_str(), hex(p + klen - 8, 8).c_str(),
                static_cast<unsigned long long>(tag),
                static_cast<unsigned long long>(tag >> 8),
                static_cast<unsigned long long>(tag & 0xff));
    std::printf("  vlen varint %s = %u | value %s\n",
                hex(p + klen, vlen_bytes).c_str(), vlen,
                show_key(leveldb::Slice(q, vlen)).c_str());
    std::printf("  value end - entry start = %zu, encoded_len = %zu: %s\n",
                len, op->encoded_len, len == op->encoded_len ? "match" : "MISMATCH");
    all.append(start, len);
  }
  delete it;

  FILE* f = std::fopen("entries.bin", "wb");
  std::fwrite(all.data(), 1, all.size(), f);
  std::fclose(f);
  std::printf("wrote %d entries, %zu bytes to entries.bin\n", n, all.size());

  mem->Unref();
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  entry.cpp leveldb-1.23/build/libleveldb.a -o entry && ./entry
# -> before any Add: 1 blocks, 3992 left in block, memory usage 4104
# -> Add seq=5 type=1 key='abc' vlen=5: encoded_len = 1+3+8+1+5 = 18
# ->   arena: 48 bytes taken = entry 18 + pad 6 + node 24 (height 2), 3944 left in block, memory usage 4104
# -> Add seq=6 type=0 key='abc' vlen=0: encoded_len = 1+3+8+1+0 = 13
# ->   arena: 32 bytes taken = entry 13 + pad 3 + node 16 (height 1), 3912 left in block, memory usage 4104
# -> Add seq=7 type=1 key='k' vlen=200: encoded_len = 1+1+8+2+200 = 212
# ->   arena: 232 bytes taken = entry 212 + pad 4 + node 16 (height 1), 3680 left in block, memory usage 4104
# -> Add seq=8 type=1 key='K' x 130 vlen=1: encoded_len = 2+130+8+1+1 = 142
# ->   arena: 160 bytes taken = entry 142 + pad 2 + node 16 (height 1), 3520 left in block, memory usage 4104
# -> entry 0 at +0 in entries.bin, 142 bytes: 8a 01 4b 4b 4b 4b 4b 4b 4b 4b 4b 4b 4b 4b 4b 4b 4b 4b 4b 4b 4b 4b 4b 4b ... 00 00 00 00 00 00 01 78
# ->   klen varint 8a 01 = 138 | user key 'K' x 130 | tag 01 08 00 00 00 00 00 00 = 0x0000000000000801: seq 8 type 1
# ->   vlen varint 01 = 1 | value 'x'
# ->   value end - entry start = 142, encoded_len = 142: match
# -> entry 1 at +142 in entries.bin, 13 bytes: 0b 61 62 63 00 06 00 00 00 00 00 00 00
# ->   klen varint 0b = 11 | user key 'abc' | tag 00 06 00 00 00 00 00 00 = 0x0000000000000600: seq 6 type 0
# ->   vlen varint 00 = 0 | value ''
# ->   value end - entry start = 13, encoded_len = 13: match
# -> entry 2 at +155 in entries.bin, 18 bytes: 0b 61 62 63 01 05 00 00 00 00 00 00 05 68 65 6c 6c 6f
# ->   klen varint 0b = 11 | user key 'abc' | tag 01 05 00 00 00 00 00 00 = 0x0000000000000501: seq 5 type 1
# ->   vlen varint 05 = 5 | value 'hello'
# ->   value end - entry start = 18, encoded_len = 18: match
# -> entry 3 at +173 in entries.bin, 212 bytes: 09 6b 01 07 00 00 00 00 00 00 c8 01 76 76 76 76 76 76 76 76 76 76 76 76 ... 76 76 76 76 76 76 76 76
# ->   klen varint 09 = 9 | user key 'k' | tag 01 07 00 00 00 00 00 00 = 0x0000000000000701: seq 7 type 1
# ->   vlen varint c8 01 = 200 | value 'v' x 200
# ->   value end - entry start = 212, encoded_len = 212: match
# -> wrote 4 entries, 385 bytes to entries.bin
```

</details>

Đọc output:

- **Thứ tự iterator** là `K...K@8`, `abc@6`, `abc@5`, `k@7`, khác thứ tự `Add`. `InternalKeyComparator` so user key trước, theo byte: `0x4b` (`K`) nhỏ hơn `0x61` (`a`), và `0x61` nhỏ hơn `0x6b` (`k`). Cùng user key thì tag lớn đứng trước ([`db/dbformat.cc` dòng 47-63](https://github.com/google/leveldb/blob/1.23/db/dbformat.cc#L47-L63)). Tag `0x600` của `abc@6` lớn hơn `0x501` của `abc@5`, nên bản xoá mới hơn đứng trước bản ghi cũ ([storage.md mục 4.3](../storage.md#43-thứ-tự-của-internal-key)).
- **`encoded_len` là 18, 13, 212 và 142**, đúng công thức. Dòng `value end - entry start = encoded_len: match` cho thấy cuối value cách đầu entry đúng `encoded_len` byte, tức không có byte nào chen giữa các trường. `assert` ở dòng 97 của `memtable.cc` cũng kiểm điều này, nhưng `libleveldb.a` build với `-DNDEBUG` nên `assert` đó không chạy.
- **Varint 2 byte:** độ dài internal key 138 ghi thành `8a 01`, độ dài value 200 ghi thành `c8 01`. Byte đầu mang 7 bit thấp và bật bit 7, báo còn byte sau.
- **Tag:** `01 05 00 00 00 00 00 00` là `0x501`. Byte đầu `01` là type, bảy byte sau là sequence 5. Bản xoá `abc@6` có byte type `00`, theo sau là trường độ dài value `00` và không có value.
- **Vị trí trong file byte thô:** +0, +142, +155, +173, tổng 385 byte. Mỗi offset là tổng `encoded_len` của các entry đứng trước theo thứ tự iterator.
- **Các dòng `arena:`** cho thấy mỗi `Add` lấy entry, vài byte đệm, rồi một node. Memory usage đứng yên ở 4104 vì bốn entry vẫn vừa block đầu. Mục 4.1 và 5.1 giải thích từng con số.

Các phép tính ở trên:

```bash
python3 - <<'PY'
# varint32 bytes of 138 and 200: low 7 bits with bit 7 set, then the rest
for n in (138, 200):
    print(n, "->", "%02x %02x" % (n & 0x7F | 0x80, n >> 7))
# tag = (sequence << 8) | type, stored little-endian
for seq, typ in ((8, 1), (6, 0), (5, 1), (7, 1)):
    t = (seq << 8) | typ
    print("seq %d type %d -> tag 0x%x -> bytes %s" % (seq, typ, t, t.to_bytes(8, "little").hex(" ")))
# encoded_len = VarintLength(k+8) + k + 8 + VarintLength(v) + v
def vl(x):
    return 1 if x < 128 else 2
for k, v in ((3, 5), (3, 0), (1, 200), (130, 1)):
    print("k=%d v=%d -> %d" % (k, v, vl(k + 8) + k + 8 + vl(v) + v))
# offsets in entries.bin and file size
print("offsets", 0, 142, 142 + 13, 142 + 13 + 18, "size", 142 + 13 + 18 + 212)
# arena: first block, head node, bytes taken by the four Adds
print("block + pointer", 4096 + 8, "head node", 4096 - 3992, "= 8 + 8*12 =", 8 + 8 * 12)
print("four Adds", 48 + 32 + 232 + 160, "left", 3992 - (48 + 32 + 232 + 160))
PY
# -> 138 -> 8a 01
# -> 200 -> c8 01
# -> seq 8 type 1 -> tag 0x801 -> bytes 01 08 00 00 00 00 00 00
# -> seq 6 type 0 -> tag 0x600 -> bytes 00 06 00 00 00 00 00 00
# -> seq 5 type 1 -> tag 0x501 -> bytes 01 05 00 00 00 00 00 00
# -> seq 7 type 1 -> tag 0x701 -> bytes 01 07 00 00 00 00 00 00
# -> k=3 v=5 -> 18
# -> k=3 v=0 -> 13
# -> k=1 v=200 -> 212
# -> k=130 v=1 -> 142
# -> offsets 0 142 155 173 size 385
# -> block + pointer 4104 head node 104 = 8 + 8*12 = 104
# -> four Adds 472 left 3520
```

Bảng dưới đây tách từng trường của entry `abc@5`. Byte lấy từ dòng `entry 2 at +155` của Output, offset tính trong entry, trong ngoặc là offset trong file byte thô:

<div align="center">

| Offset | Độ dài | Byte | Trường | Ý nghĩa | Bên đọc kiểm gì |
|---:|---:|:---|:---|:---|:---|
| 0 (155) | 1 | `0b` | Độ dài internal key, varint32 | 11 = 3 byte user key + 8 byte tag | Không kiểm |
| 1 (156) | 3 | `61 62 63` | User key | `abc` | `Get` so với user key cần tìm |
| 4 (159) | 8 | `01 05 00 00 00 00 00 00` | Tag, fixed64 little-endian | `0x501`: type 1 (`kTypeValue`), sequence 5 | Comparator dùng để xếp; `Get` chỉ nhận type 0 hay 1 |
| 12 (167) | 1 | `05` | Độ dài value, varint32 | 5 | Không kiểm |
| 13 (168) | 5 | `68 65 6c 6c 6f` | Value | `hello` | Không kiểm, chép nguyên vào kết quả |

</div>

Bản xoá `abc@6` (dòng `entry 1 at +142`) chỉ khác ở tag và phần value:

<div align="center">

| Offset | Độ dài | Byte | Trường | Ý nghĩa | Bên đọc kiểm gì |
|---:|---:|:---|:---|:---|:---|
| 0 (142) | 1 | `0b` | Độ dài internal key, varint32 | 11 = 3 + 8 | Không kiểm |
| 1 (143) | 3 | `61 62 63` | User key | `abc` | `Get` so user key |
| 4 (146) | 8 | `00 06 00 00 00 00 00 00` | Tag | `0x600`: type 0 (`kTypeDeletion`), sequence 6 | `Get` gặp type 0 thì trả `NotFound` |
| 12 (154) | 1 | `00` | Độ dài value, varint32 | 0 | Không đọc tới |
| 13 (155) | 0 | | Value | Rỗng | |

</div>

Hai bảng trên đối chiếu được với dump của file byte thô bằng `od`, không qua code LevelDB hay Python. Dòng đầu là `abc@6` (13 byte, từ +142 tới +154) nối tiếp bởi 3 byte đầu của `abc@5`. Dòng hai là phần còn lại của `abc@5`, hết ở +172:

<details>
<summary>Output</summary>

```bash
od -A d -t x1 -j 142 -N 31 entries.bin
# -> 0000142 0b 61 62 63 00 06 00 00 00 00 00 00 00 0b 61 62
# -> 0000158 63 01 05 00 00 00 00 00 00 05 68 65 6c 6c 6f
# -> 0000173
```

</details>

Script dưới đây parse lại file byte thô mà không dùng code LevelDB, chỉ theo định dạng ở đầu mục. Nó tách từng entry, in các trường, tính lại `encoded_len`, và kiểm đã dùng hết file. Ca lỗi chạy trên bản sao của file đó bỏ byte cuối:

<details>
<summary>Code</summary>

```python
# Run: python3 -I parse_entries.py [file], file defaults to entries.bin
import sys

# Parse memtable entries written back to back, without LevelDB code.
path = sys.argv[1] if len(sys.argv) > 1 else "entries.bin"
data = open(path, "rb").read()

def varint(buf, pos):
    shift, val = 0, 0
    while True:
        if pos >= len(buf):
            raise ValueError("varint runs past end of file at %d" % pos)
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        if b < 0x80:
            return val, pos
        shift += 7

def varint_len(v):
    n = 1
    while v >= 0x80:
        v >>= 7
        n += 1
    return n

def short(b):
    if len(b) <= 8:
        return repr(b.decode())
    return "%r x %d" % (chr(b[0]), len(b))

def parse():
    pos = 0
    while pos < len(data):
        start = pos
        klen, pos = varint(data, pos)
        if pos + klen > len(data):
            raise ValueError("entry at %d: key of %d bytes runs past end" % (start, klen))
        user_key = data[pos:pos + klen - 8]
        tag = int.from_bytes(data[pos + klen - 8:pos + klen], "little")
        pos += klen
        vlen, pos = varint(data, pos)
        if pos + vlen > len(data):
            raise ValueError("entry at %d: value of %d bytes runs past end" % (start, vlen))
        value = data[pos:pos + vlen]
        pos += vlen
        enc = varint_len(klen) + klen + varint_len(vlen) + vlen
        print("offset %3d: klen %3d user key %-12s tag 0x%016x seq %d type %d vlen %3d value %-10s encoded_len %3d"
              % (start, klen, short(user_key), tag, tag >> 8, tag & 0xFF,
                 vlen, short(value), enc))
        assert pos - start == enc
    print("parsed %d bytes of %d: %s" % (pos, len(data), "all used" if pos == len(data) else "LEFTOVER"))

try:
    parse()
except ValueError as e:
    print("error:", e)
    sys.exit(1)
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I parse_entries.py
# -> offset   0: klen 138 user key 'K' x 130    tag 0x0000000000000801 seq 8 type 1 vlen   1 value 'x'        encoded_len 142
# -> offset 142: klen  11 user key 'abc'        tag 0x0000000000000600 seq 6 type 0 vlen   0 value ''         encoded_len  13
# -> offset 155: klen  11 user key 'abc'        tag 0x0000000000000501 seq 5 type 1 vlen   5 value 'hello'    encoded_len  18
# -> offset 173: klen   9 user key 'k'          tag 0x0000000000000701 seq 7 type 1 vlen 200 value 'v' x 200  encoded_len 212
# -> parsed 385 bytes of 385: all used
head -c 384 entries.bin > cut.bin && python3 -I parse_entries.py cut.bin
# -> offset   0: klen 138 user key 'K' x 130    tag 0x0000000000000801 seq 8 type 1 vlen   1 value 'x'        encoded_len 142
# -> offset 142: klen  11 user key 'abc'        tag 0x0000000000000600 seq 6 type 0 vlen   0 value ''         encoded_len  13
# -> offset 155: klen  11 user key 'abc'        tag 0x0000000000000501 seq 5 type 1 vlen   5 value 'hello'    encoded_len  18
# -> error: entry at 173: value of 200 bytes runs past end
```

</details>

Bốn dòng của file byte thô khớp từng trường với Output của chương trình C++, và `parsed 385 bytes of 385: all used`. Vậy định dạng ở đầu mục đủ để tách entry khỏi một chuỗi byte liền. Với bản bỏ byte cuối, ba entry đầu vẫn parse đúng. Entry ở offset 173 báo value 200 byte nhưng chỉ còn 199 byte, nên script báo lỗi và thoát với mã 1.

> **Memtable không kiểm entry của chính nó.** `GetLengthPrefixedSlice` đọc varint bằng `GetVarint32Ptr(p, p + 5, &len)` kèm comment `// +5: we assume "p" is not corrupted`, và không kiểm giá trị trả về ([`db/memtable.cc` dòng 14-19](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L14-L19)). Hàm này nằm trên mọi đường đọc entry: comparator, `key()` và `value()` của iterator, và lúc `Get` đọc value. Entry chỉ do `MemTable::Add` ghi, trong bộ nhớ của process. Dữ liệu từ ngoài vào đã được kiểm trước đó: record log có checksum, và `WriteBatch::Iterate` trả `Corruption("unknown WriteBatch tag")` khi gặp type lạ ([`db/write_batch.cc` dòng 72](https://github.com/google/leveldb/blob/1.23/db/write_batch.cc#L72)).

Hai bước kiểm thật sự khi đọc nằm trong `MemTable::Get`: so user key, và chỉ nhận type 0 hay 1. Mục 7.2 chạy cả hai bước, kèm ca type lạ.

## 4. Skip list

Skip list là danh sách liên kết đã sắp, có thêm các level phía trên để tìm nhanh (Pugh, 1990). Level 0 nối mọi node theo thứ tự key. Mỗi level phía trên chỉ nối một phần node của level ngay dưới. Node có chiều cao $h$ có mặt ở level 0 tới $h-1$. Lần tìm bắt đầu ở level cao nhất của head node. Nó đi sang phải khi key của node kế còn nhỏ hơn key cần tìm, và xuống một level khi không đi tiếp được.

Bản của LevelDB nằm trọn trong [`db/skiplist.h`](https://github.com/google/leveldb/blob/1.23/db/skiplist.h), là template theo kiểu key và comparator. Bốn đặc điểm quyết định mọi thứ phía sau:

- Chiều cao tối đa là `kMaxHeight = 12` ([dòng 102](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L102)). Chiều cao mỗi node chọn ngẫu nhiên, mỗi level giữ khoảng 1/4 số node của level dưới (mục 4.2).
- Không có hàm xoá node. Node chỉ biến mất khi cả skip list bị huỷ (mục 4.5).
- Không có con trỏ ngược. `Prev` của iterator là một lần tìm mới từ head (mục 4.3).
- Một writer chèn, nhiều reader đọc không lock (mục 6).

Hình dưới đây là list của lab ở mục 4.4: 8 node key 10 tới 80, vẽ sau khi chèn key 55 thành 9 node. Head có 12 con trỏ, nhưng chỉ hai level dưới khác null. Lần tìm 55 đi từ head và so 6 lần. Ở mỗi level, node cuối cùng có key nhỏ hơn 55 (gọi là `prev[i]`, mục 4.4) là chỗ node 55 được nối vào sau: `prev[1] = 10`, `prev[0] = 50`.

<p align="center">
  <img src="images/skiplist_insert.svg" alt="Skip list 9 node sau khi chèn 55: đường tìm qua head, 10, 20, 30, 40, 50, sáu lần so sánh, prev[1] = 10, prev[0] = 50, và hai con trỏ mới trỏ tới node 55">
</p>

### 4.1. Node và chiều cao

Một node gồm key và một mảng con trỏ `next_`, mỗi level một con trỏ ([`db/skiplist.h` dòng 146-187](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L146-L187), đã bỏ các hàm truy cập con trỏ):

```cpp
template <typename Key, class Comparator>
struct SkipList<Key, Comparator>::Node {
  explicit Node(const Key& k) : key(k) {}

  Key const key;

 private:
  // Array of length equal to the node height.  next_[0] is lowest level link.
  std::atomic<Node*> next_[1];
};

  char* const node_memory = arena_->AllocateAligned(
      sizeof(Node) + sizeof(std::atomic<Node*>) * (height - 1));
  return new (node_memory) Node(key);
```

`next_` khai báo một phần tử, nhưng `NewNode` cấp thêm `height - 1` con trỏ ngay sau struct. Vì vậy `next_[i]` với `i < height` nằm trong vùng cấp thêm đó. Một node cao $h$ chiếm $16 + 8(h-1)$ byte trên x86-64: 8 byte key và $h$ con trỏ 8 byte. Với memtable, key là `const char*` trỏ tới entry, nên node không chứa byte nào của entry. Node cũng không lưu chiều cao của nó.

Constructor của skip list tạo head node cao `kMaxHeight`, đặt cả 12 con trỏ của head về `nullptr`, và khởi tạo `max_height_` bằng 1 ([dòng 324-334](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L324-L334)). Head cao 12 nên chiếm $16 + 8 \cdot 11 = 104$ byte. `max_height_` là chiều cao của node cao nhất từng được chèn, và lần tìm bắt đầu từ level `max_height_ - 1`.

Chương trình dưới đây dựng skip list key `uint64_t` trên một arena riêng, như test của LevelDB. Nó in cỡ node theo chiều cao, rồi offset của từng node trong block arena, và cuối cùng 24 byte của node 50 (phần A). Phần B lặp lại mẫu cấp phát của `MemTable::Add`: một chuỗi cấp không căn lề, rồi một node.

<details>
<summary>Code</summary>

```cpp
// Node size and arena placement of LevelDB 1.23 skip list nodes. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include layout.cpp leveldb-1.23/build/libleveldb.a -o layout && ./layout
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

// Expose SkipList/Arena private members (head_, next_, blocks_, ...) to read state.
#define private public
#include "db/skiplist.h"
#undef private

struct cmp {
  int operator()(const uint64_t& a, const uint64_t& b) const {
    if (a < b) return -1;
    if (a > b) return +1;
    return 0;
  }
};

struct str_cmp {
  int operator()(const char* a, const char* b) const { return strcmp(a, b); }
};

using skip_list = leveldb::SkipList<uint64_t, cmp>;
using skip_node = skip_list::Node;
using str_list = leveldb::SkipList<const char*, str_cmp>;
using str_node = str_list::Node;

// Height of a node: count the levels whose chain from head_ contains it.
template <class L, class N>
int height_of(const L& list, N* node) {
  int h = 0;
  for (int i = 0; i < L::kMaxHeight; i++) {
    for (N* x = list.head_->Next(i); x != nullptr; x = x->Next(i)) {
      if (x == node) h = i + 1;
    }
  }
  return h;
}

static long off(const leveldb::Arena& arena, const void* p) {
  return static_cast<const char*>(p) - arena.blocks_[0];
}

static void arena_state(const char* tag, const leveldb::Arena& arena) {
  printf("%s: MemoryUsage=%zu blocks=%zu alloc_bytes_remaining_=%zu\n", tag,
         arena.MemoryUsage(), arena.blocks_.size(),
         arena.alloc_bytes_remaining_);
}

int main() {
  printf("sizeof(Node) SkipList<const char*,_> = %zu\n", sizeof(str_node));
  printf("sizeof(Node) SkipList<uint64_t,_>    = %zu\n", sizeof(skip_node));
  printf("sizeof(std::atomic<Node*>) = %zu, alignof(Node) = %zu\n",
         sizeof(std::atomic<skip_node*>), alignof(skip_node));
  for (int h = 1; h <= skip_list::kMaxHeight; h++) {
    printf("height %2d -> node bytes %3zu\n", h,
           sizeof(skip_node) + sizeof(std::atomic<skip_node*>) * (h - 1));
  }

  // Part A: uint64_t keys, nodes are the only arena allocations.
  leveldb::Arena arena;
  arena_state("A fresh arena", arena);
  skip_list list(cmp(), &arena);
  arena_state("A empty list ", arena);
  printf("A head_ offset %ld, max_height_ %d\n", off(arena, list.head_),
         list.GetMaxHeight());

  const uint64_t keys[] = {50, 20, 80, 10, 70, 30, 100, 60, 90, 40};
  long prev_off = off(arena, list.head_);
  size_t prev_size = sizeof(skip_node) + 8 * (skip_list::kMaxHeight - 1);
  for (int i = 0; i < 10; i++) {
    list.Insert(keys[i]);
    skip_node* n = list.FindGreaterOrEqual(keys[i], nullptr);
    int h = height_of(list, n);
    long o = off(arena, n);
    size_t size = sizeof(skip_node) + 8 * (h - 1);
    printf("A insert %d key %3lu height %d offset %4ld size %2zu "
           "diff %3ld prev_size %3zu pad %ld\n",
           i, (unsigned long)keys[i], h, o, size, o - prev_off, prev_size,
           (o - prev_off) - (long)prev_size);
    prev_off = o;
    prev_size = size;
  }
  arena_state("A after 10   ", arena);
  printf("A max_height_ %d\n", list.GetMaxHeight());

  // Node 50 byte by byte: key, then next_[0] and next_[1]. Pointers are
  // printed as block offsets, their absolute values change between runs.
  skip_node* n50 = list.FindGreaterOrEqual(50, nullptr);
  const unsigned char* b = reinterpret_cast<const unsigned char*>(n50);
  printf("A node 50 at offset %ld, %d bytes\n", off(arena, n50),
         16 + 8 * (height_of(list, n50) - 1));
  printf("A   +0  key     ");
  for (int i = 0; i < 8; i++) printf(" %02x", b[i]);
  printf(" = %lu\n", (unsigned long)n50->key);
  for (int i = 0; i < 2; i++) {
    skip_node* p;
    memcpy(&p, b + 8 + 8 * i, sizeof(p));
    printf("A   +%-2d next_[%d] -> offset %ld (key %lu)\n", 8 + 8 * i, i,
           off(arena, p), (unsigned long)p->key);
  }

  // Part B: memtable-like pattern, an unaligned entry (Allocate) before each
  // node (AllocateAligned), keys are const char* into the entry bytes.
  leveldb::Arena arena2;
  str_list slist(str_cmp(), &arena2);
  arena_state("B empty list ", arena2);
  const char* words[] = {"apple", "kiwi", "banana", "fig", "cherry"};
  for (int i = 0; i < 5; i++) {
    size_t len = strlen(words[i]) + 1;
    char* buf = arena2.Allocate(len);
    memcpy(buf, words[i], len);
    slist.Insert(buf);
    str_node* n = slist.FindGreaterOrEqual(buf, nullptr);
    int h = height_of(slist, n);
    long eo = off(arena2, buf);
    long no = off(arena2, n);
    size_t size = sizeof(str_node) + 8 * (h - 1);
    printf("B insert %d entry \"%s\" offset %4ld len %zu | node offset %4ld "
           "pad %ld height %d size %zu\n",
           i, words[i], eo, len, no, no - (eo + (long)len), h, size);
  }
  arena_state("B after 5    ", arena2);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include layout.cpp leveldb-1.23/build/libleveldb.a -o layout && ./layout
# -> sizeof(Node) SkipList<const char*,_> = 16
# -> sizeof(Node) SkipList<uint64_t,_>    = 16
# -> sizeof(std::atomic<Node*>) = 8, alignof(Node) = 8
# -> height  1 -> node bytes  16
# -> height  2 -> node bytes  24
# -> height  3 -> node bytes  32
# -> height  4 -> node bytes  40
# -> height  5 -> node bytes  48
# -> height  6 -> node bytes  56
# -> height  7 -> node bytes  64
# -> height  8 -> node bytes  72
# -> height  9 -> node bytes  80
# -> height 10 -> node bytes  88
# -> height 11 -> node bytes  96
# -> height 12 -> node bytes 104
# -> A fresh arena: MemoryUsage=0 blocks=0 alloc_bytes_remaining_=0
# -> A empty list : MemoryUsage=4104 blocks=1 alloc_bytes_remaining_=3992
# -> A head_ offset 0, max_height_ 1
# -> A insert 0 key  50 height 2 offset  104 size 24 diff 104 prev_size 104 pad 0
# -> A insert 1 key  20 height 1 offset  128 size 16 diff  24 prev_size  24 pad 0
# -> A insert 2 key  80 height 1 offset  144 size 16 diff  16 prev_size  16 pad 0
# -> A insert 3 key  10 height 1 offset  160 size 16 diff  16 prev_size  16 pad 0
# -> A insert 4 key  70 height 1 offset  176 size 16 diff  16 prev_size  16 pad 0
# -> A insert 5 key  30 height 1 offset  192 size 16 diff  16 prev_size  16 pad 0
# -> A insert 6 key 100 height 1 offset  208 size 16 diff  16 prev_size  16 pad 0
# -> A insert 7 key  60 height 1 offset  224 size 16 diff  16 prev_size  16 pad 0
# -> A insert 8 key  90 height 2 offset  240 size 24 diff  16 prev_size  16 pad 0
# -> A insert 9 key  40 height 1 offset  264 size 16 diff  24 prev_size  24 pad 0
# -> A after 10   : MemoryUsage=4104 blocks=1 alloc_bytes_remaining_=3816
# -> A max_height_ 2
# -> A node 50 at offset 104, 24 bytes
# -> A   +0  key      32 00 00 00 00 00 00 00 = 50
# -> A   +8  next_[0] -> offset 224 (key 60)
# -> A   +16 next_[1] -> offset 240 (key 90)
# -> B empty list : MemoryUsage=4104 blocks=1 alloc_bytes_remaining_=3992
# -> B insert 0 entry "apple" offset  104 len 6 | node offset  112 pad 2 height 2 size 24
# -> B insert 1 entry "kiwi" offset  136 len 5 | node offset  144 pad 3 height 1 size 16
# -> B insert 2 entry "banana" offset  160 len 7 | node offset  168 pad 1 height 1 size 16
# -> B insert 3 entry "fig" offset  184 len 4 | node offset  192 pad 4 height 1 size 16
# -> B insert 4 entry "cherry" offset  208 len 7 | node offset  216 pad 1 height 1 size 16
# -> B after 5    : MemoryUsage=4104 blocks=1 alloc_bytes_remaining_=3864
```

</details>

Đọc output:

- **`sizeof(Node) = 16`** cho cả key con trỏ lẫn key `uint64_t`: 8 byte key và `next_[0]`. Bảng chiều cao 1 tới 12 cho 16 tới 104 byte, đúng $16 + 8(h-1)$.
- **`A fresh arena`:** arena mới chưa có block nào. **`A empty list`:** head 104 byte là lần cấp đầu tiên, nên arena mở một block 4096 byte. `MemoryUsage` là 4104 và còn 3992 byte. Mục 5.1 giải thích con số 4104.
- **Các dòng `A insert`:** key chèn theo thứ tự 50, 20, 80, 10, ..., nhưng offset tăng theo thứ tự chèn, không theo key. Hiệu offset giữa hai node liên tiếp (`diff`) đúng bằng cỡ node trước (`prev_size`), không có đệm. Chiều cao `2 1 1 1 1 1 1 1 2 1` là 10 giá trị đầu của dãy ở mục 4.2.
- **Các dòng `B insert`:** mỗi node bị đẩy lên bội của 8 kế tiếp sau chuỗi đứng trước nó. Chuỗi `"apple"` 6 byte kết thúc ở offset 110, nên node bắt đầu ở 112 và có 2 byte đệm (`pad 2`). Memtable thật cũng có đệm như vậy (mục 3, mục 5.1).

Dòng `A node 50` in 24 byte của node 50, cao 2, ở offset 104. Con trỏ in dạng offset so với đầu block, vì địa chỉ tuyệt đối đổi giữa các lần chạy:

<div align="center">

| Offset | Độ dài | Giá trị trong output | Ý nghĩa |
|---:|---:|:---|:---|
| 0 | 8 | `32 00 00 00 00 00 00 00` | `key` = 50, little-endian |
| 8 | 8 | offset 224 | `next_[0]`: node 60, node kế ở level 0 |
| 16 | 8 | offset 240 | `next_[1]`: node 90, node kế ở level 1 |

</div>

Node kết thúc ở 104 + 24 = 128, đúng offset của node chèn kế tiếp (key 20). Không byte nào ghi chiều cao. Lần tìm không cần nó, vì chỉ đọc `next_[i]` của một node khi đã tới node đó ở level `i` trở lên (mục 6.2). Script gdb ở mục 6.4 đọc node theo đúng các offset này.

Các phép tính ở trên:

```bash
python3 - <<'PY'
print("head node 16 + 8*11 =", 16 + 8 * 11)
print("MemoryUsage after first block 4096 + 8 =", 4096 + 8)
print("remaining after head 4096 - 104 =", 4096 - 104)
a = 8 * 16 + 2 * 24
print("A: 8 nodes of 16 + 2 nodes of 24 =", a, "; 4096 - 104 -", a, "=", 4096 - 104 - a)
print("A node 50 key bytes, little-endian:", (50).to_bytes(8, "little").hex(" "), "; node 50 ends at 104 + 24 =", 104 + 24)
for name, eo, ln in [("apple", 104, 6), ("kiwi", 136, 5), ("banana", 160, 7),
                     ("fig", 184, 4), ("cherry", 208, 7)]:
    end = eo + ln
    node = (end + 7) // 8 * 8
    print("B %-6s entry end %d -> next multiple of 8 = %d, pad %d" % (name, end, node, node - end))
print("B node diff 144 - 112 =", 144 - 112, "= prev node 24 + entry 5 + pad 3 =", 24 + 5 + 3)
print("B node diff 168 - 144 =", 168 - 144, "= prev node 16 + entry 7 + pad 1 =", 16 + 7 + 1)
print("B end of last node 216 + 16 =", 216 + 16, "; 4096 - 232 =", 4096 - 232)
PY
# -> head node 16 + 8*11 = 104
# -> MemoryUsage after first block 4096 + 8 = 4104
# -> remaining after head 4096 - 104 = 3992
# -> A: 8 nodes of 16 + 2 nodes of 24 = 176 ; 4096 - 104 - 176 = 3816
# -> A node 50 key bytes, little-endian: 32 00 00 00 00 00 00 00 ; node 50 ends at 104 + 24 = 128
# -> B apple  entry end 110 -> next multiple of 8 = 112, pad 2
# -> B kiwi   entry end 141 -> next multiple of 8 = 144, pad 3
# -> B banana entry end 167 -> next multiple of 8 = 168, pad 1
# -> B fig    entry end 188 -> next multiple of 8 = 192, pad 4
# -> B cherry entry end 215 -> next multiple of 8 = 216, pad 1
# -> B node diff 144 - 112 = 32 = prev node 24 + entry 5 + pad 3 = 32
# -> B node diff 168 - 144 = 24 = prev node 16 + entry 7 + pad 1 = 24
# -> B end of last node 216 + 16 = 232 ; 4096 - 232 = 3864
```

### 4.2. Chọn chiều cao node

`Insert` chọn chiều cao của node mới bằng `RandomHeight` ([`db/skiplist.h` dòng 241-252](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L241-L252)):

```cpp
template <typename Key, class Comparator>
int SkipList<Key, Comparator>::RandomHeight() {
  // Increase height with probability 1 in kBranching
  static const unsigned int kBranching = 4;
  int height = 1;
  while (height < kMaxHeight && ((rnd_.Next() % kBranching) == 0)) {
    height++;
  }
  assert(height > 0);
  assert(height <= kMaxHeight);
  return height;
}
```

Mỗi lần lặp tăng chiều cao với xác suất $p = 1/4$. Gọi $N$ là số node. Node có mặt ở level $i$ khi chiều cao lớn hơn $i$, với xác suất $p^i$, nên level $i$ có kỳ vọng $N/4^i$ node. Số con trỏ trung bình mỗi node là $\sum_{i \ge 0} p^i = 1/(1-p) = 4/3$.

`rnd_` là bộ sinh Lehmer $s \leftarrow 16807 \cdot s \bmod (2^{31}-1)$ ([`util/random.h` dòng 20-46](https://github.com/google/leveldb/blob/1.23/util/random.h#L20-L46)). Constructor của skip list khởi tạo nó bằng hằng số `0xdeadbeef` ([`db/skiplist.h` dòng 330](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L330)). Mỗi `Insert` gọi `RandomHeight()` đúng một lần ([dòng 346](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L346)), và hàm này không đọc key.

> **Chiều cao của node thứ $i$ chỉ phụ thuộc $i$, không phụ thuộc key.** Mọi memtable có cùng dãy chiều cao theo thứ tự chèn: `2 1 1 1 1 1 1 1 2 1 ...`. Nhờ vậy số đo bộ nhớ và số lần so sánh trong note này lặp lại y hệt giữa các lần chạy.

Chương trình dưới đây chèn $N = 10^6$ key hai lần: theo thứ tự tăng dần (`[asc]`) và theo một hoán vị cố định (`[perm]`). Với mỗi lần, nó đếm số node ở từng level bằng cách đi `Next(level)` từ head, tổng số con trỏ, và lần chèn đầu tiên làm `max_height_` đạt mỗi giá trị.

<details>
<summary>Code</summary>

```cpp
// Node heights of a LevelDB 1.23 skip list after 1000000 inserts, ascending
// order vs a fixed random permutation. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include heights.cpp leveldb-1.23/build/libleveldb.a -o heights && ./heights
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

// Expose SkipList/Arena private members (head_, max_height_, blocks_) to read state.
#define private public
#include "db/skiplist.h"
#undef private

struct cmp {
  int operator()(const uint64_t& a, const uint64_t& b) const {
    if (a < b) return -1;
    if (a > b) return +1;
    return 0;
  }
};

using skip_list = leveldb::SkipList<uint64_t, cmp>;
using skip_node = skip_list::Node;

const uint64_t N = 1000000;

// splitmix64, only to build a fixed permutation of the keys
static uint64_t mix_state = 42;
static uint64_t mix() {
  uint64_t z = (mix_state += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

// Inserts keys in the given order; returns node heights indexed by insert order.
static std::vector<int> run(const char* name, const std::vector<uint64_t>& order,
                            std::vector<long>* first_reach) {
  leveldb::Arena arena;
  skip_list list(cmp(), &arena);
  int seen = list.GetMaxHeight();
  for (uint64_t i = 0; i < N; i++) {
    list.Insert(order[i]);
    if (first_reach != nullptr) {
      for (int h = seen + 1; h <= list.GetMaxHeight(); h++) (*first_reach)[h] = i;
    }
    seen = list.GetMaxHeight();
  }

  std::vector<int> height_by_key(N, 0);
  uint64_t per_level[skip_list::kMaxHeight] = {};
  for (int i = 0; i < skip_list::kMaxHeight; i++) {
    for (skip_node* x = list.head_->Next(i); x != nullptr; x = x->Next(i)) {
      per_level[i]++;
      height_by_key[x->key] = i + 1;
    }
  }
  uint64_t ptrs = 0, bytes = 0;
  for (uint64_t k = 0; k < N; k++) {
    ptrs += height_by_key[k];
    bytes += sizeof(skip_node) + 8 * (height_by_key[k] - 1);
  }
  printf("[%s] max_height_ %d\n", name, list.GetMaxHeight());
  double expect = N;
  for (int i = 0; i < skip_list::kMaxHeight; i++) {
    printf("[%s] level %2d nodes %7lu expected N/4^i %12.3f\n", name, i,
           (unsigned long)per_level[i], expect);
    expect /= 4;
  }
  printf("[%s] next_ pointers %lu, per node %.6f, node bytes %lu\n", name,
         (unsigned long)ptrs, (double)ptrs / N, (unsigned long)bytes);
  printf("[%s] arena MemoryUsage %zu, blocks %zu\n", name, arena.MemoryUsage(),
         arena.blocks_.size());

  std::vector<int> by_order(N);
  for (uint64_t i = 0; i < N; i++) by_order[i] = height_by_key[order[i]];
  return by_order;
}

int main() {
  std::vector<uint64_t> asc(N), perm(N);
  for (uint64_t i = 0; i < N; i++) asc[i] = perm[i] = i;
  for (uint64_t i = N - 1; i > 0; i--) {  // Fisher-Yates
    uint64_t j = mix() % (i + 1);
    uint64_t t = perm[i];
    perm[i] = perm[j];
    perm[j] = t;
  }
  printf("perm first keys: %lu %lu %lu %lu %lu\n", (unsigned long)perm[0],
         (unsigned long)perm[1], (unsigned long)perm[2], (unsigned long)perm[3],
         (unsigned long)perm[4]);

  std::vector<long> first_reach(skip_list::kMaxHeight + 1, -1);
  std::vector<int> h_asc = run("asc", asc, &first_reach);
  std::vector<int> h_perm = run("perm", perm, nullptr);

  printf("heights by insert order identical: %s\n",
         h_asc == h_perm ? "yes" : "no");
  printf("first 20 heights (asc, key = insert index):");
  for (int i = 0; i < 20; i++) printf(" %d", h_asc[i]);
  printf("\n");
  for (int h = 2; h <= skip_list::kMaxHeight; h++) {
    if (first_reach[h] >= 0) {
      printf("max_height_ %2d first reached by insert index %ld\n", h,
             first_reach[h]);
    }
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include heights.cpp leveldb-1.23/build/libleveldb.a -o heights && ./heights
# -> perm first keys: 992795 408181 862459 899070 453822
# -> [asc] max_height_ 11
# -> [asc] level  0 nodes 1000000 expected N/4^i  1000000.000
# -> [asc] level  1 nodes  251081 expected N/4^i   250000.000
# -> [asc] level  2 nodes   62378 expected N/4^i    62500.000
# -> [asc] level  3 nodes   15587 expected N/4^i    15625.000
# -> [asc] level  4 nodes    3917 expected N/4^i     3906.250
# -> [asc] level  5 nodes     940 expected N/4^i      976.562
# -> [asc] level  6 nodes     236 expected N/4^i      244.141
# -> [asc] level  7 nodes      62 expected N/4^i       61.035
# -> [asc] level  8 nodes      17 expected N/4^i       15.259
# -> [asc] level  9 nodes       7 expected N/4^i        3.815
# -> [asc] level 10 nodes       2 expected N/4^i        0.954
# -> [asc] level 11 nodes       0 expected N/4^i        0.238
# -> [asc] next_ pointers 1334227, per node 1.334227, node bytes 18673816
# -> [asc] arena MemoryUsage 18738864, blocks 4566
# -> [perm] max_height_ 11
# -> [perm] level  0 nodes 1000000 expected N/4^i  1000000.000
# -> [perm] level  1 nodes  251081 expected N/4^i   250000.000
# -> [perm] level  2 nodes   62378 expected N/4^i    62500.000
# -> [perm] level  3 nodes   15587 expected N/4^i    15625.000
# -> [perm] level  4 nodes    3917 expected N/4^i     3906.250
# -> [perm] level  5 nodes     940 expected N/4^i      976.562
# -> [perm] level  6 nodes     236 expected N/4^i      244.141
# -> [perm] level  7 nodes      62 expected N/4^i       61.035
# -> [perm] level  8 nodes      17 expected N/4^i       15.259
# -> [perm] level  9 nodes       7 expected N/4^i        3.815
# -> [perm] level 10 nodes       2 expected N/4^i        0.954
# -> [perm] level 11 nodes       0 expected N/4^i        0.238
# -> [perm] next_ pointers 1334227, per node 1.334227, node bytes 18673816
# -> [perm] arena MemoryUsage 18738864, blocks 4566
# -> heights by insert order identical: yes
# -> first 20 heights (asc, key = insert index): 2 1 1 1 1 1 1 1 2 1 1 1 1 1 2 1 3 1 1 1
# -> max_height_  2 first reached by insert index 0
# -> max_height_  3 first reached by insert index 16
# -> max_height_  4 first reached by insert index 86
# -> max_height_  5 first reached by insert index 105
# -> max_height_  6 first reached by insert index 105
# -> max_height_  7 first reached by insert index 1263
# -> max_height_  8 first reached by insert index 1263
# -> max_height_  9 first reached by insert index 18194
# -> max_height_ 10 first reached by insert index 24769
# -> max_height_ 11 first reached by insert index 716556
```

</details>

Script Python dưới đây cài lại `Random` và `RandomHeight`, không dùng code LevelDB, rồi tính lại mọi dòng của phần `[asc]`. Lệnh `diff` cuối so từng dòng với chương trình C++:

<details>
<summary>Code</summary>

```python
# Recompute LevelDB 1.23 skip list node heights and arena blocks for
# N = 1000000 inserts, without LevelDB code.
# Run: python3 -I heights.py
M = 2147483647  # 2^31 - 1
N = 1000000

class rng:
    def __init__(self, s):
        self.seed = s & 0x7fffffff
        if self.seed == 0 or self.seed == M:
            self.seed = 1

    def next(self):
        self.seed = self.seed * 16807 % M
        return self.seed

def random_height(rnd):
    h = 1
    while h < 12 and rnd.next() % 4 == 0:
        h += 1
    return h

rnd = rng(0xdeadbeef)
heights = [random_height(rnd) for _ in range(N)]

first_reach = {}
max_h = 1
for i, h in enumerate(heights):
    for v in range(max_h + 1, h + 1):
        first_reach[v] = i
    max_h = max(max_h, h)

print(f"max_height_ {max_h}")
for i in range(12):
    count = sum(1 for h in heights if h > i)
    print(f"level {i:2d} nodes {count:7d} expected N/4^i {N / 4 ** i:12.3f}")
ptrs = sum(heights)
sizes = [16 + 8 * (h - 1) for h in heights]
print(f"next_ pointers {ptrs}, per node {ptrs / N:.6f}, node bytes {sum(sizes)}")

# Arena: 4096-byte blocks, head node (104 bytes) first, every size is a
# multiple of 8 so AllocateAligned never pads.
blocks, remaining = 0, 0
for size in [104] + sizes:
    if size > remaining:
        blocks, remaining = blocks + 1, 4096
    remaining -= size
print(f"arena MemoryUsage {blocks * (4096 + 8)}, blocks {blocks}")

print("first 20 heights (asc, key = insert index):",
      " ".join(str(h) for h in heights[:20]))
for v in sorted(first_reach):
    print(f"max_height_ {v:2d} first reached by insert index {first_reach[v]}")
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I heights.py
# -> max_height_ 11
# -> level  0 nodes 1000000 expected N/4^i  1000000.000
# -> level  1 nodes  251081 expected N/4^i   250000.000
# -> level  2 nodes   62378 expected N/4^i    62500.000
# -> level  3 nodes   15587 expected N/4^i    15625.000
# -> level  4 nodes    3917 expected N/4^i     3906.250
# -> level  5 nodes     940 expected N/4^i      976.562
# -> level  6 nodes     236 expected N/4^i      244.141
# -> level  7 nodes      62 expected N/4^i       61.035
# -> level  8 nodes      17 expected N/4^i       15.259
# -> level  9 nodes       7 expected N/4^i        3.815
# -> level 10 nodes       2 expected N/4^i        0.954
# -> level 11 nodes       0 expected N/4^i        0.238
# -> next_ pointers 1334227, per node 1.334227, node bytes 18673816
# -> arena MemoryUsage 18738864, blocks 4566
# -> first 20 heights (asc, key = insert index): 2 1 1 1 1 1 1 1 2 1 1 1 1 1 2 1 3 1 1 1
# -> max_height_  2 first reached by insert index 0
# -> max_height_  3 first reached by insert index 16
# -> max_height_  4 first reached by insert index 86
# -> max_height_  5 first reached by insert index 105
# -> max_height_  6 first reached by insert index 105
# -> max_height_  7 first reached by insert index 1263
# -> max_height_  8 first reached by insert index 1263
# -> max_height_  9 first reached by insert index 18194
# -> max_height_ 10 first reached by insert index 24769
# -> max_height_ 11 first reached by insert index 716556
diff <(./heights | grep -v -e '^\[perm\]' -e '^perm ' -e '^heights by' | sed 's/^\[asc\] //') <(python3 -I heights.py) && echo "C++ [asc] and Python: identical"
# -> C++ [asc] and Python: identical
```

</details>

Đọc output:

- **Số node mỗi level bám sát $N/4^i$:** level 0 tới 7 lệch kỳ vọng dưới 4%. Level 8 tới 10 chỉ có 17, 7 và 2 node, nên lệch tương đối lớn.
- **`per node 1.334227`**, so với kỳ vọng $4/3$. Tổng byte node là $16N + 8 \cdot (1334227 - N) = 18673816$.
- **`max_height_ 11`:** sau $10^6$ lần chèn, chưa node nào cao 12. Xác suất một node cao 12 là $(1/4)^{11} = 1/4194304$.
- **`[perm]` ra cùng mọi con số**, và `heights by insert order identical: yes` so cả dãy $10^6$ chiều cao. Đây là bằng chứng cho khẳng định ở trên: chiều cao không phụ thuộc key.
- **`max_height_` tăng theo bước nhảy.** Lần chèn thứ 105 (đếm từ 0) tạo node cao 6 khi `max_height_` đang là 4, nên `max_height_` nhảy thẳng lên 6.
- **`arena MemoryUsage 18738864, blocks 4566`:** mọi node đều nhỏ hơn 1024 byte, nên arena chỉ mở block 4096 byte. Mỗi block bỏ phí trung bình 6.22 byte cuối, vì node kế không vừa phần còn lại (mục 5.1).
- **`C++ [asc] and Python: identical`:** Python tính lại đúng mọi dòng.

Các phép tính ở trên:

```bash
python3 - <<'PY'
import math
N = 1000000
print("log4(N) = %.4f" % math.log(N, 4))
p12 = 0.25 ** 11
print("P(height = 12) = (1/4)^11 = %.6e = 1/%d" % (p12, 4 ** 11))
print("expected nodes of height 12 among N: N * (1/4)^11 = %.4f" % (N * p12))
print("P(at least one height-12 node in N inserts) = 1 - (1 - (1/4)^11)^N = %.4f" % (1 - (1 - p12) ** N))
print("Pugh MaxLevel 12 with p = 1/4 fits N up to 4^12 =", 4 ** 12)
print("expected nodes at level 11 for N = 4^12: 4^12 / 4^11 =", 4 ** 12 // 4 ** 11)
print("expected pointers per node 1/(1 - 1/4) = %.6f; measured 1334227 / N = %.6f" % (1 / 0.75, 1334227 / N))
print("node bytes 16*N + 8*(1334227 - N) =", 16 * N + 8 * (1334227 - N))
print("expected node bytes 8*N + 8*N*4/3 = %.0f" % (8 * N + 8 * N * 4 / 3))
print("arena 4566 * (4096 + 8) =", 4566 * 4104)
print("block bytes not used by nodes: 4566*4096 - 104 - 18673816 =", 4566 * 4096 - 104 - 18673816)
print("unused bytes per block 28416 / 4566 = %.2f" % (28416 / 4566))
for i, c in enumerate([1000000, 251081, 62378, 15587, 3917, 940, 236, 62, 17, 7, 2, 0]):
    print("level %2d measured/expected = %.3f" % (i, c / (N / 4 ** i)))
PY
# -> log4(N) = 9.9658
# -> P(height = 12) = (1/4)^11 = 2.384186e-07 = 1/4194304
# -> expected nodes of height 12 among N: N * (1/4)^11 = 0.2384
# -> P(at least one height-12 node in N inserts) = 1 - (1 - (1/4)^11)^N = 0.2121
# -> Pugh MaxLevel 12 with p = 1/4 fits N up to 4^12 = 16777216
# -> expected nodes at level 11 for N = 4^12: 4^12 / 4^11 = 4
# -> expected pointers per node 1/(1 - 1/4) = 1.333333; measured 1334227 / N = 1.334227
# -> node bytes 16*N + 8*(1334227 - N) = 18673816
# -> expected node bytes 8*N + 8*N*4/3 = 18666667
# -> arena 4566 * (4096 + 8) = 18738864
# -> block bytes not used by nodes: 4566*4096 - 104 - 18673816 = 28416
# -> unused bytes per block 28416 / 4566 = 6.22
# -> level  0 measured/expected = 1.000
# -> level  1 measured/expected = 1.004
# -> level  2 measured/expected = 0.998
# -> level  3 measured/expected = 0.998
# -> level  4 measured/expected = 1.003
# -> level  5 measured/expected = 0.963
# -> level  6 measured/expected = 0.967
# -> level  7 measured/expected = 1.016
# -> level  8 measured/expected = 1.114
# -> level  9 measured/expected = 1.835
# -> level 10 measured/expected = 2.097
# -> level 11 measured/expected = 0.000
```

`kMaxHeight = 12` đủ cho memtable với cỡ mặc định. Pugh chọn số level tối đa bằng $L(N) = \log_{1/p} N$, với $N$ là cận trên của số phần tử ([Pugh, 1990](https://doi.org/10.1145/78973.78977), đoạn "Determining MaxLevel"). Với $p = 1/4$, 12 level ứng với $N = 4^{12} = 16777216$. Mỗi `Add` nhỏ nhất lấy 32 byte arena. Entry nhỏ nhất (key rỗng, value rỗng) dài 10 byte. Entry bắt đầu ngay sau một node, ở địa chỉ chia hết cho 8, nên node sau nó cần 6 byte đệm, rồi tới node nhỏ nhất 16 byte (mục 5.1). Vậy 4 MiB arena chứa nhiều nhất 131072 entry, ít hơn $4^{12}$ 128 lần. Với `write_buffer_size` lớn nhất là 1 GiB, cùng phép tính cho tới $2^{25} = 33554432$ entry, gấp đôi $4^{12}$. Ca này chỉ là phép tính, không đo: level 11 khi đó có kỳ vọng $N/4^{11} = 8$ node, list vẫn đúng, chỉ có lần tìm đi thêm vài bước ở level trên cùng.

```bash
python3 - <<'PY'
print("4^12 =", 4 ** 12)
print("smallest Add: entry 1 + 0 + 8 + 1 + 0 =", 1 + 0 + 8 + 1 + 0, "; slop to a multiple of 8:", (8 - 10 % 8) % 8, "; with node 16:", 10 + 6 + 16)
print("4 MiB / 32 =", 4194304 // 32, "; 4^12 / 131072 =", 4 ** 12 // 131072)
print("1 GiB / 32 =", 2 ** 30 // 32, "; = 2 * 4^12:", 2 ** 30 // 32 == 2 * 4 ** 12, "; expected nodes at level 11:", 2 ** 30 // 32 / 4 ** 11)
PY
# -> 4^12 = 16777216
# -> smallest Add: entry 1 + 0 + 8 + 1 + 0 = 10 ; slop to a multiple of 8: 6 ; with node 16: 32
# -> 4 MiB / 32 = 131072 ; 4^12 / 131072 = 128
# -> 1 GiB / 32 = 33554432 ; = 2 * 4^12: True ; expected nodes at level 11: 8.0
```

### 4.3. Tìm kiếm

Mọi thao tác đọc đều dựa trên `FindGreaterOrEqual(key, prev)`: nó trả node đầu tiên có key không nhỏ hơn `key`, hay `nullptr` nếu không có ([`db/skiplist.h` dòng 260-281](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L260-L281)):

```cpp
  Node* x = head_;
  int level = GetMaxHeight() - 1;
  while (true) {
    Node* next = x->Next(level);
    if (KeyIsAfterNode(key, next)) {
      // Keep searching in this list
      x = next;
    } else {
      if (prev != nullptr) prev[level] = x;
      if (level == 0) {
        return next;
      } else {
        // Switch to next list
        level--;
      }
    }
  }
```

Quy tắc ở mỗi bước:

1. Lần tìm bắt đầu ở head, level `max_height_ - 1`.
2. `KeyIsAfterNode(key, next)` đúng khi `next` khác null và key của `next` nhỏ hơn `key` ([dòng 254-258](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L254-L258)). Null được coi là lớn hơn mọi key, và không tốn lần so sánh nào.
3. Đúng thì đi sang phải. Sai thì ghi `prev[level] = x` nếu có mảng `prev`, rồi xuống một level. Ở level 0 thì trả `next`.

Ở hình đầu mục 4, lần tìm 55 so với 10 ở level 1. Node kế của 10 ở level 1 lúc đó là null, nên lần tìm xuống level 0 mà không so. Ở level 0 nó so với 20, 30, 40, 50 và đi sang phải, rồi so với 60 và dừng. Tổng cộng 6 lần so sánh, kết quả là node 60.

Iterator của skip list chỉ là một con trỏ tới node hiện tại, cộng các hàm tìm ([dòng 190-239](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L190-L239)):

<div align="center">

| Thao tác | Cách làm | Số lần so sánh |
|:---|:---|:---|
| `Seek(target)` | `FindGreaterOrEqual(target, nullptr)` | Một lần tìm |
| `Next()` | Đọc `next_[0]` của node hiện tại | 0 |
| `SeekToFirst()` | Đọc `next_[0]` của head | 0 |
| `Prev()` | `FindLessThan(key hiện tại)`: tìm lại từ head node cuối cùng có key nhỏ hơn | Một lần tìm |
| `SeekToLast()` | `FindLast()`: đi tới cuối từng level, chỉ kiểm null | 0 |
| `Contains(key)` | `FindGreaterOrEqual`, rồi so bằng nhau nếu kết quả khác null | Một lần tìm, cộng 1 |

</div>

`Prev` đắt vì node không có con trỏ ngược. Comment ở [dòng 214-215](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L214-L215) viết: "Instead of using explicit "prev" links, we just search for the last node that falls before key". Đổi lại, mỗi node bớt được một con trỏ cho mỗi level.

Pugh phân tích độ dài kỳ vọng của đường tìm, tức số bước nhảy giữa các vị trí trên đường đi. Gọi $n$ là số node và $L(n) = \log_{1/p} n$. Độ dài kỳ vọng không quá $L(n)/p + 1/(1-p)$, và số lần so sánh bằng độ dài đường tìm cộng 1. Cận của số lần so sánh kỳ vọng vì vậy là $L(n)/p + 1/(1-p) + 1$ ([Pugh, 1990](https://doi.org/10.1145/78973.78977), đoạn "Analysis of expected search cost" và "Number of comparisons"). Với $p = 1/4$ thì $L(n)/p = 4 \log_4 n = 2\log_2 n$. Cận này vì vậy khoảng gấp đôi số lần so sánh của tìm nhị phân trên mảng đã sắp, vốn cần khoảng $\log_2 n$ lần. Phân tích xác suất chi tiết sẽ viết ở `ds/skip-list/`.

Chương trình dưới đây đếm số lần comparator được gọi. Comparator tăng một biến đếm toàn cục, vì skip list giữ bản sao của comparator. Với mỗi $N$ trong $10^3$, $10^4$, $10^5$, $10^6$, nó chèn $N$ key 64 bit ngẫu nhiên, rồi tra 100000 key có trong list và 100000 key không có. Ở $N = 10^5$ nó duyệt xuôi và duyệt ngược cả list. Ở $N = 10^6$, hàm `walk` đi lại vòng lặp của `FindGreaterOrEqual` trên chính các node của list. Nó kiểm mình ra đúng node và đúng số lần so của hàm thật, rồi đếm số lần so lại một node đã so trong cùng lần tìm (`repeats`). Chương trình dùng thẳng template `SkipList`, nên skip list được biên dịch với cờ của chính chương trình: không có `-DNDEBUG` thì các `assert` trong `db/skiplist.h` so thêm key. Bản chính build `-DNDEBUG` như `libleveldb.a` bản Release.

<details>
<summary>Code</summary>

```cpp
// Count key comparisons made by leveldb::SkipList (LevelDB 1.23) for Insert,
// Contains, Iterator::Seek, forward and backward iteration, and count the
// comparisons that repeat a node already compared in the same search.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     search.cpp leveldb-1.23/build/libleveldb.a -o search && ./search
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <unordered_set>
#include <vector>

// Expose SkipList::head_, GetMaxHeight() and Node to walk the real structure.
#define private public
#include "db/skiplist.h"
#include "util/arena.h"
#undef private

static uint64_t g_cmp = 0;

struct cmp {
  int operator()(const uint64_t& a, const uint64_t& b) const {
    ++g_cmp;
    if (a < b) return -1;
    if (a > b) return 1;
    return 0;
  }
};

using skip_list = leveldb::SkipList<uint64_t, cmp>;
using skip_node = skip_list::Node;

const int m = 100000;

std::vector<uint64_t> make_keys(int n, std::unordered_set<uint64_t>& seen) {
  std::mt19937_64 rng(42);
  std::vector<uint64_t> keys;
  while (static_cast<int>(keys.size()) < n) {
    uint64_t k = rng();
    if (seen.insert(k).second) keys.push_back(k);
  }
  return keys;
}

std::vector<uint64_t> sample_hits(const std::vector<uint64_t>& keys) {
  std::mt19937_64 rng(7);
  std::vector<uint64_t> out;
  for (int i = 0; i < m; i++) out.push_back(keys[rng() % keys.size()]);
  return out;
}

std::vector<uint64_t> sample_misses(const std::unordered_set<uint64_t>& seen) {
  std::mt19937_64 rng(9);
  std::vector<uint64_t> out;
  while (static_cast<int>(out.size()) < m) {
    uint64_t k = rng();
    if (seen.count(k) == 0) out.push_back(k);
  }
  return out;
}

struct path {
  uint64_t cmps = 0;
  uint64_t repeats = 0;       // compares a node already compared in this search
  uint64_t stop_repeats = 0;  // ... the node that last sent the search down
};

// Same loop as FindGreaterOrEqual (db/skiplist.h:261-281), compares with '<'.
skip_node* walk(const skip_list& list, uint64_t key, path& p) {
  skip_node* x = list.head_;
  int level = list.GetMaxHeight() - 1;
  std::vector<skip_node*> seen;
  skip_node* stop = nullptr;
  while (true) {
    skip_node* next = x->Next(level);
    if (next != nullptr) {
      p.cmps++;
      if (std::find(seen.begin(), seen.end(), next) != seen.end()) {
        p.repeats++;
        if (next == stop) p.stop_repeats++;
      } else {
        seen.push_back(next);
      }
    }
    if (next != nullptr && next->key < key) {
      x = next;
    } else {
      if (next != nullptr) stop = next;
      if (level == 0) return next;
      level--;
    }
  }
}

void measure(int n) {
  std::unordered_set<uint64_t> seen;
  std::vector<uint64_t> keys = make_keys(n, seen);
  std::vector<uint64_t> hits = sample_hits(keys);
  std::vector<uint64_t> misses = sample_misses(seen);

  leveldb::Arena arena;
  skip_list list(cmp(), &arena);
  g_cmp = 0;
  for (uint64_t k : keys) list.Insert(k);
  uint64_t c_insert = g_cmp;

  // Inserts whose FindGreaterOrEqual returns nullptr: key above all earlier keys.
  int to_end = 0;
  uint64_t top = 0;
  for (size_t i = 0; i < keys.size(); i++) {
    if (i == 0 || keys[i] > top) {
      to_end++;
      top = keys[i];
    }
  }

  g_cmp = 0;
  int found = 0;
  for (uint64_t k : hits) found += list.Contains(k);
  uint64_t c_hit = g_cmp;

  g_cmp = 0;
  int false_hits = 0;
  for (uint64_t k : misses) false_hits += list.Contains(k);
  uint64_t c_miss = g_cmp;

  g_cmp = 0;
  skip_list::Iterator it(&list);
  int at_key = 0;
  for (uint64_t k : hits) {
    it.Seek(k);
    at_key += (it.Valid() && it.key() == k);
  }
  uint64_t c_seek = g_cmp;

  std::printf("N=%d max_height_=%d\n", n, list.GetMaxHeight());
  std::printf("  Insert   total=%llu avg=%.3f to_end=%d\n",
              (unsigned long long)c_insert, (double)c_insert / n, to_end);
  std::printf("  Contains hit  total=%llu avg=%.3f found=%d/%d\n",
              (unsigned long long)c_hit, (double)c_hit / m, found, m);
  std::printf("  Contains miss total=%llu avg=%.3f found=%d/%d\n",
              (unsigned long long)c_miss, (double)c_miss / m, false_hits, m);
  std::printf("  Seek hit total=%llu avg=%.3f at_key=%d/%d\n",
              (unsigned long long)c_seek, (double)c_seek / m, at_key, m);

  if (n == 100000) {
    g_cmp = 0;
    int steps = 0;
    bool sorted = true;
    uint64_t prev_key = 0;
    for (it.SeekToFirst(); it.Valid(); it.Next()) {
      if (steps > 0 && it.key() <= prev_key) sorted = false;
      prev_key = it.key();
      steps++;
    }
    std::printf("  forward SeekToFirst+Next: nodes=%d sorted=%d cmps=%llu\n",
                steps, sorted, (unsigned long long)g_cmp);

    g_cmp = 0;
    it.SeekToLast();
    std::printf("  SeekToLast: valid=%d is_max=%d cmps=%llu\n", it.Valid(),
                it.key() == prev_key, (unsigned long long)g_cmp);
    g_cmp = 0;
    int back = 1;
    int prevs = 0;
    while (true) {
      it.Prev();
      prevs++;
      if (!it.Valid()) break;
      back++;
    }
    std::printf("  backward Prev: calls=%d nodes=%d cmps=%llu avg=%.3f\n",
                prevs, back, (unsigned long long)g_cmp, (double)g_cmp / prevs);
  }

  if (n == 1000000) {
    path total;
    int same = 0;
    for (int round = 0; round < 2; round++) {
      const std::vector<uint64_t>& keys_in = (round == 0) ? hits : misses;
      for (uint64_t k : keys_in) {
        path p;
        skip_node* mine = walk(list, k, p);
        uint64_t before = g_cmp;
        skip_node* real = list.FindGreaterOrEqual(k, nullptr);
        uint64_t real_cmps = g_cmp - before;
        same += (mine == real && p.cmps == real_cmps);
        if (round == 1) continue;
        total.cmps += p.cmps;
        total.repeats += p.repeats;
        total.stop_repeats += p.stop_repeats;
      }
    }
    std::printf("  walk == FindGreaterOrEqual (node and cmps): %d/%d\n", same,
                2 * m);
    std::printf("  walk of %d hit searches: cmps=%llu repeats=%llu"
                " (node that last sent the search down: %llu)\n",
                m, (unsigned long long)total.cmps,
                (unsigned long long)total.repeats,
                (unsigned long long)total.stop_repeats);
  }
}

int main() {
  const int sizes[] = {1000, 10000, 100000, 1000000};
  for (int n : sizes) measure(n);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -DNDEBUG \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  search.cpp leveldb-1.23/build/libleveldb.a -o search && ./search
# -> N=1000 max_height_=6
# ->   Insert   total=14301 avg=14.301 to_end=6
# ->   Contains hit  total=1791634 avg=17.916 found=100000/100000
# ->   Contains miss total=1798998 avg=17.990 found=0/100000
# ->   Seek hit total=1691634 avg=16.916 at_key=100000/100000
# -> N=10000 max_height_=8
# ->   Insert   total=208456 avg=20.846 to_end=7
# ->   Contains hit  total=2401469 avg=24.015 found=100000/100000
# ->   Contains miss total=2399177 avg=23.992 found=0/100000
# ->   Seek hit total=2301469 avg=23.015 at_key=100000/100000
# -> N=100000 max_height_=10
# ->   Insert   total=2712990 avg=27.130 to_end=11
# ->   Contains hit  total=3130889 avg=31.309 found=100000/100000
# ->   Contains miss total=3138473 avg=31.385 found=0/100000
# ->   Seek hit total=3030889 avg=30.309 at_key=100000/100000
# ->   forward SeekToFirst+Next: nodes=100000 sorted=1 cmps=0
# ->   SeekToLast: valid=1 is_max=1 cmps=0
# ->   backward Prev: calls=100000 nodes=100000 cmps=3031756 avg=30.318
# -> N=1000000 max_height_=11
# ->   Insert   total=33496327 avg=33.496 to_end=14
# ->   Contains hit  total=3743268 avg=37.433 found=100000/100000
# ->   Contains miss total=3743141 avg=37.431 found=0/100000
# ->   Seek hit total=3643268 avg=36.433 at_key=100000/100000
# ->   walk == FindGreaterOrEqual (node and cmps): 200000/200000
# ->   walk of 100000 hit searches: cmps=3643268 repeats=233387 (node that last sent the search down: 233387)
```

</details>

Cùng chương trình build không có `-DNDEBUG`, lọc các dòng `Insert` và `Prev`. Các dòng không in ra giống hệt lần chạy trên:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  search.cpp leveldb-1.23/build/libleveldb.a -o search_dbg && ./search_dbg | grep -E '^N=|Insert|Prev'
# -> N=1000 max_height_=6
# ->   Insert   total=15295 avg=15.295 to_end=6
# -> N=10000 max_height_=8
# ->   Insert   total=218449 avg=21.845 to_end=7
# -> N=100000 max_height_=10
# ->   Insert   total=2812979 avg=28.130 to_end=11
# ->   backward Prev: calls=100000 nodes=100000 cmps=5916308 avg=59.163
# -> N=1000000 max_height_=11
# ->   Insert   total=34496313 avg=34.496 to_end=14
```

</details>

Đọc output:

- **`Seek hit avg`** là số lần so sánh của riêng một lần tìm: 16.916, 23.015, 30.309, 36.433. Mỗi lần $N$ tăng 10 lần, con số tăng thêm một lượng gần như không đổi, đúng dạng $\log n$. Nó bằng 0.760 tới 0.863 lần cận số lần so sánh $L(n)/p + 1/(1-p) + 1$ của Pugh, và 1.697 tới 1.828 lần $\log_2 n$.
- **`Contains`** lớn hơn `Seek` đúng 1 lần mỗi lần tìm khi key có trong list: đó là lần so bằng nhau. **Key không có** tốn gần như cùng số lần so sánh: độ dài đường tìm phụ thuộc vị trí của key giữa các node, không phụ thuộc key có hay không.
- **`Insert avg`** thấp hơn `Seek` trên list đầy, vì lần chèn thứ $i$ chỉ tìm trên list $i-1$ node.
- **`forward ... cmps=0`, `SeekToLast ... cmps=0`:** duyệt xuôi và nhảy về cuối không so sánh lần nào. **`backward Prev ... avg=30.318`:** mỗi bước lùi tốn đúng bằng một lần tìm (30.309 ở cùng $N$).
- **`walk == FindGreaterOrEqual (node and cmps): 200000/200000`:** với 100000 key có và 100000 key không có, `walk` ra đúng node và đúng số lần so của hàm thật. Tổng `cmps=3643268` của 100000 lần tìm key có bằng đúng tổng của `Seek hit` ở cùng $N$.
- **`repeats=233387`:** 233387 lần so là so lại một node đã so trong cùng lần tìm, trung bình 2.334 lần mỗi lần tìm, chiếm 6.4% số lần so. Lần tìm xuống level khi node kế `y` không nhỏ hơn key. `y` có mặt ở level đó nên có mặt ở mọi level dưới. Ở level dưới, lần tìm đi sang phải qua các node nằm giữa node hiện tại và `y`. Nếu các node đó đều nhỏ hơn key, nó tới lại `y` và so lần nữa. Ví dụ ở lab mục 4.4 (lần chạy `16 125`), `Contains(85)` so `(90,85)` ở level 1, xuống level 0, đi qua 20 tới 80, rồi so lại `(90,85)`. Node nhỏ hơn key chỉ bị so một lần, vì sau khi đi qua nó lần tìm chỉ so các node đứng sau. Vì vậy node bị so lại luôn là node vừa làm lần tìm xuống level: số trong ngoặc của dòng `walk of` bằng đúng `repeats`. Pugh ghi rằng có thể sửa thuật toán để không bao giờ so key tìm với một node hai lần ([Pugh, 1990](https://doi.org/10.1145/78973.78977), đoạn "Constant factors"), nhưng LevelDB 1.23 không làm.
- **Bản không có `-DNDEBUG`:** `Insert` so thêm đúng $N$ trừ `to_end` lần, là `assert` chống chèn trùng ([dòng 344](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L344)). `to_end` đếm số lần chèn key lớn hơn mọi key đã có: lần tìm khi đó trả null, và `assert` không so. `Prev` tăng từ 30.318 lên 59.163 vì `assert` ở đầu vòng lặp của `FindLessThan` ([dòng 289](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L289)). Memtable dùng skip list trong `libleveldb.a` bản Release, nên số của bản `-DNDEBUG` mới là số của memtable.

Các phép tính ở trên:

```bash
cat > calc.py <<'PY'
import math
p = 0.25
m = 100000
# (N, Contains hit, Seek hit) from ./search
rows = [
    (1000, 1791634, 1691634),
    (10000, 2401469, 2301469),
    (100000, 3130889, 3030889),
    (1000000, 3743268, 3643268),
]
print("N        L(n)   seek/M  pugh_cmp log2N  seek/pugh_cmp seek/log2N")
for n, hit, seek in rows:
    l = math.log(n, 1 / p)
    pugh_cmp = l / p + 1 / (1 - p) + 1
    log2n = math.log2(n)
    print(f"{n:<8} {l:6.3f} {seek/m:7.3f} {pugh_cmp:8.3f} {log2n:6.3f}"
          f" {seek/m/pugh_cmp:13.3f} {seek/m/log2n:10.3f}")
print("L(n)/p == 2*log2(n) for p=1/4:", all(abs(math.log(n, 4) / p - 2 * math.log2(n)) < 1e-9 for n, *_ in rows))
print("Contains hit - Seek hit (one Equal per search):", [hit - seek for _, hit, seek in rows])
print("Prev avg:", round(3031756 / 100000, 3), " Seek avg N=100000:", round(3030889 / m, 3))
print("repeats per search:", round(233387 / m, 3), " share of compares:", round(233387 / 3643268, 3))
# assert-on build (no -DNDEBUG): extra compares; to_end from ./search
for n, dbg, nd, to_end in [(1000, 15295, 14301, 6), (10000, 218449, 208456, 7),
                           (100000, 2812979, 2712990, 11), (1000000, 34496313, 33496327, 14)]:
    print(f"N={n} Insert extra={dbg - nd} N-to_end={n - to_end}")
print("Prev extra:", 5916308 - 3031756, " avg Prev with asserts:", 5916308 / 100000)
PY
python3 -I calc.py
# -> N        L(n)   seek/M  pugh_cmp log2N  seek/pugh_cmp seek/log2N
# -> 1000      4.983  16.916   22.265  9.966         0.760      1.697
# -> 10000     6.644  23.015   28.909 13.288         0.796      1.732
# -> 100000    8.305  30.309   35.553 16.610         0.853      1.825
# -> 1000000   9.966  36.433   42.196 19.932         0.863      1.828
# -> L(n)/p == 2*log2(n) for p=1/4: True
# -> Contains hit - Seek hit (one Equal per search): [100000, 100000, 100000, 100000]
# -> Prev avg: 30.318  Seek avg N=100000: 30.309
# -> repeats per search: 2.334  share of compares: 0.064
# -> N=1000 Insert extra=994 N-to_end=994
# -> N=10000 Insert extra=9993 N-to_end=9993
# -> N=100000 Insert extra=99989 N-to_end=99989
# -> N=1000000 Insert extra=999986 N-to_end=999986
# -> Prev extra: 2884552  avg Prev with asserts: 59.16308
```

### 4.4. Chèn

`Insert` tìm chỗ chèn một lần, chọn chiều cao, rồi nối node mới từ level 0 lên ([`db/skiplist.h` dòng 336-368](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L336-L368), bỏ comment TODO đầu hàm và comment về `max_height_`, mục 6.3 trích lại comment này):

```cpp
  Node* prev[kMaxHeight];
  Node* x = FindGreaterOrEqual(key, prev);

  // Our data structure does not allow duplicate insertion
  assert(x == nullptr || !Equal(key, x->key));

  int height = RandomHeight();
  if (height > GetMaxHeight()) {
    for (int i = GetMaxHeight(); i < height; i++) {
      prev[i] = head_;
    }
    max_height_.store(height, std::memory_order_relaxed);
  }

  x = NewNode(key, height);
  for (int i = 0; i < height; i++) {
    // NoBarrier_SetNext() suffices since we will add a barrier when
    // we publish a pointer to "x" in prev[i].
    x->NoBarrier_SetNext(i, prev[i]->NoBarrier_Next(i));
    prev[i]->SetNext(i, x);
  }
```

Các bước:

1. `FindGreaterOrEqual(key, prev)` điền `prev[i]` cho mọi level dưới `max_height_`. `prev[i]` là node cuối cùng ở level `i` có key nhỏ hơn key chèn, có thể là head.
2. Node mới cao hơn `max_height_` thì các level mới chưa có node nào. `prev` của các level đó là head, và `max_height_` được nâng lên chiều cao mới.
3. Với từng level `i` từ 0 lên: node mới trỏ tới node mà `prev[i]` đang trỏ, rồi `prev[i]` trỏ tới node mới. Thứ tự hai lần ghi này là điều kiện để reader đọc không lock (mục 6.2). Thứ tự các level, từ 0 lên, cũng là điều kiện đó: nối từ level cao xuống thì reader có thể đọc `next_[0]` chưa ghi của node mới, và mục 6.2 có lab cho ca này.

Chương trình dưới đây dựng list với các key 10, 20, 30, ..., rồi chèn một key. Nó in từng level trước và sau khi chèn, các bước của lần tìm, mảng `prev`, và mọi cặp key mà comparator nhận. Hàm `walk` đi lại vòng lặp của `FindGreaterOrEqual`, và dòng `walk matches comparator log` kiểm `walk` so đúng dãy node mà hàm thật so. Chương trình build không có `-DNDEBUG`, để thấy cả lần so của `assert`. Tham số thứ nhất là số key có sẵn, tham số thứ hai là key chèn. Lần chạy `8 55` là list của hình đầu mục 4. Lần chạy `16 125` cho node mới cao hơn `max_height_`: theo output của chương trình in chiều cao node ở mục 4.2, `max_height_` lên 3 lần đầu ở lần chèn có chỉ số 16.

<details>
<summary>Code</summary>

```cpp
// Search path and pointer changes of one SkipList::Insert in LevelDB 1.23.
// Usage: ./insert <initial nodes> <new key>; initial keys are 10, 20, ...
// inserted in ascending order. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include insert.cpp leveldb-1.23/build/libleveldb.a -o insert && ./insert 8 55
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

// Expose SkipList private members (head_, max_height_, next_,
// FindGreaterOrEqual) to read state.
#define private public
#include "db/skiplist.h"
#undef private

// Every comparison made by the list, as (first, second) arguments.
static std::vector<std::pair<uint64_t, uint64_t>> cmp_log;

struct cmp {
  int operator()(const uint64_t& a, const uint64_t& b) const {
    cmp_log.push_back({a, b});
    if (a < b) return -1;
    if (a > b) return +1;
    return 0;
  }
};

using skip_list = leveldb::SkipList<uint64_t, cmp>;
using skip_node = skip_list::Node;

static std::string name(const skip_list& l, skip_node* n) {
  if (n == nullptr) return "null";
  if (n == l.head_) return "head";
  return std::to_string(n->key);
}

static int height_of(const skip_list& l, skip_node* node) {
  int h = 0;
  for (int i = 0; i < skip_list::kMaxHeight; i++) {
    for (skip_node* x = l.head_->Next(i); x != nullptr; x = x->Next(i)) {
      if (x == node) h = i + 1;
    }
  }
  return h;
}

static void rows(const skip_list& l) {
  printf("max_height_ %d\n", l.GetMaxHeight());
  for (int i = l.GetMaxHeight() - 1; i >= 0; i--) {
    printf("  level %d: head", i);
    for (skip_node* x = l.head_->Next(i); x != nullptr; x = x->Next(i)) {
      printf(" -> %lu", (unsigned long)x->key);
    }
    printf(" -> null\n");
  }
}

static void table(const skip_list& l) {
  printf("  %-5s %-6s next_[0..h-1]\n", "node", "height");
  printf("  %-5s %-6d", "head", skip_list::kMaxHeight);
  for (int i = 0; i < skip_list::kMaxHeight; i++) {
    printf(" %s", name(l, l.head_->Next(i)).c_str());
  }
  printf("\n");
  for (skip_node* x = l.head_->Next(0); x != nullptr; x = x->Next(0)) {
    int h = height_of(l, x);
    printf("  %-5lu %-6d", (unsigned long)x->key, h);
    for (int i = 0; i < h; i++) printf(" %s", name(l, x->Next(i)).c_str());
    printf("\n");
  }
}

// Replays the FindGreaterOrEqual loop (db/skiplist.h:261-281) reading next_
// directly, prints each step, and returns the keys it compared and the result.
static std::pair<std::vector<uint64_t>, skip_node*> walk(
    const skip_list& l, uint64_t key, bool with_prev) {
  std::vector<uint64_t> compared;
  skip_node* x = l.head_;
  int level = l.GetMaxHeight() - 1;
  while (true) {
    skip_node* next = x->Next(level);
    printf("  level %d: at %s, next %s", level, name(l, x).c_str(),
           name(l, next).c_str());
    if (next != nullptr) compared.push_back(next->key);
    if (next != nullptr && next->key < key) {
      printf(" < %lu: move right\n", (unsigned long)key);
      x = next;
      continue;
    }
    if (next != nullptr) printf(" >= %lu", (unsigned long)key);
    printf(": %s", level == 0 ? "stop" : "go down");
    if (with_prev) printf(", prev[%d] = %s", level, name(l, x).c_str());
    printf("\n");
    if (level == 0) return {compared, next};
    level--;
  }
}

static void print_log(const char* what) {
  printf("%s comparisons (%zu):", what, cmp_log.size());
  for (auto& p : cmp_log) {
    printf(" (%lu,%lu)", (unsigned long)p.first, (unsigned long)p.second);
  }
  printf("\n");
}

static void check_walk(const std::vector<uint64_t>& w, size_t extra) {
  bool same = cmp_log.size() == w.size() + extra;
  for (size_t i = 0; same && i < w.size(); i++) same = cmp_log[i].first == w[i];
  printf("walk matches comparator log: %s\n", same ? "yes" : "no");
}

static void find(const skip_list& l, uint64_t key) {
  printf("-- Contains(%lu)\n", (unsigned long)key);
  auto w = walk(l, key, false);
  cmp_log.clear();
  bool r = l.Contains(key);
  printf("Contains(%lu) = %s\n", (unsigned long)key, r ? "true" : "false");
  print_log("Contains");
  // Contains adds Equal(key, x->key) when FindGreaterOrEqual returned a node.
  check_walk(w.first, w.second != nullptr ? 1 : 0);
}

int main(int argc, char** argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: %s <initial nodes> <new key>\n", argv[0]);
    return 2;
  }
  int count = atoi(argv[1]);
  uint64_t key = strtoull(argv[2], nullptr, 10);

  leveldb::Arena arena;
  skip_list list(cmp(), &arena);
  for (int i = 1; i <= count; i++) list.Insert(10 * i);

  printf("== before Insert(%lu)\n", (unsigned long)key);
  rows(list);
  table(list);

  printf("-- FindGreaterOrEqual(%lu, prev)\n", (unsigned long)key);
  auto w = walk(list, key, true);
  skip_node* prev[skip_list::kMaxHeight];
  cmp_log.clear();
  skip_node* found = list.FindGreaterOrEqual(key, prev);
  printf("returned %s\n", name(list, found).c_str());
  for (int i = list.GetMaxHeight() - 1; i >= 0; i--) {
    printf("  prev[%d] = %s\n", i, name(list, prev[i]).c_str());
  }
  print_log("FindGreaterOrEqual");
  check_walk(w.first, 0);

  int old_max = list.GetMaxHeight();
  cmp_log.clear();
  list.Insert(key);
  print_log("Insert");

  printf("== after Insert(%lu)\n", (unsigned long)key);
  rows(list);
  skip_node* n = list.FindGreaterOrEqual(key, nullptr);
  int h = height_of(list, n);
  printf("new node %lu height %d, max_height_ %d -> %d\n", (unsigned long)key,
         h, old_max, list.GetMaxHeight());
  for (int i = h - 1; i >= 0; i--) {
    skip_node* before = list.head_;
    while (before->Next(i) != n) before = before->Next(i);
    printf("  level %d: %s -> %lu -> %s\n", i, name(list, before).c_str(),
           (unsigned long)key, name(list, n->Next(i)).c_str());
  }
  table(list);

  find(list, 10 * count);
  find(list, 10 * count / 2 + 5);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include insert.cpp leveldb-1.23/build/libleveldb.a -o insert && ./insert 8 55
# -> == before Insert(55)
# -> max_height_ 2
# ->   level 1: head -> 10 -> null
# ->   level 0: head -> 10 -> 20 -> 30 -> 40 -> 50 -> 60 -> 70 -> 80 -> null
# ->   node  height next_[0..h-1]
# ->   head  12     10 10 null null null null null null null null null null
# ->   10    2      20 null
# ->   20    1      30
# ->   30    1      40
# ->   40    1      50
# ->   50    1      60
# ->   60    1      70
# ->   70    1      80
# ->   80    1      null
# -> -- FindGreaterOrEqual(55, prev)
# ->   level 1: at head, next 10 < 55: move right
# ->   level 1: at 10, next null: go down, prev[1] = 10
# ->   level 0: at 10, next 20 < 55: move right
# ->   level 0: at 20, next 30 < 55: move right
# ->   level 0: at 30, next 40 < 55: move right
# ->   level 0: at 40, next 50 < 55: move right
# ->   level 0: at 50, next 60 >= 55: stop, prev[0] = 50
# -> returned 60
# ->   prev[1] = 10
# ->   prev[0] = 50
# -> FindGreaterOrEqual comparisons (6): (10,55) (20,55) (30,55) (40,55) (50,55) (60,55)
# -> walk matches comparator log: yes
# -> Insert comparisons (7): (10,55) (20,55) (30,55) (40,55) (50,55) (60,55) (55,60)
# -> == after Insert(55)
# -> max_height_ 2
# ->   level 1: head -> 10 -> 55 -> null
# ->   level 0: head -> 10 -> 20 -> 30 -> 40 -> 50 -> 55 -> 60 -> 70 -> 80 -> null
# -> new node 55 height 2, max_height_ 2 -> 2
# ->   level 1: 10 -> 55 -> null
# ->   level 0: 50 -> 55 -> 60
# ->   node  height next_[0..h-1]
# ->   head  12     10 10 null null null null null null null null null null
# ->   10    2      20 55
# ->   20    1      30
# ->   30    1      40
# ->   40    1      50
# ->   50    1      55
# ->   55    2      60 null
# ->   60    1      70
# ->   70    1      80
# ->   80    1      null
# -> -- Contains(80)
# ->   level 1: at head, next 10 < 80: move right
# ->   level 1: at 10, next 55 < 80: move right
# ->   level 1: at 55, next null: go down
# ->   level 0: at 55, next 60 < 80: move right
# ->   level 0: at 60, next 70 < 80: move right
# ->   level 0: at 70, next 80 >= 80: stop
# -> Contains(80) = true
# -> Contains comparisons (6): (10,80) (55,80) (60,80) (70,80) (80,80) (80,80)
# -> walk matches comparator log: yes
# -> -- Contains(45)
# ->   level 1: at head, next 10 < 45: move right
# ->   level 1: at 10, next 55 >= 45: go down
# ->   level 0: at 10, next 20 < 45: move right
# ->   level 0: at 20, next 30 < 45: move right
# ->   level 0: at 30, next 40 < 45: move right
# ->   level 0: at 40, next 50 >= 45: stop
# -> Contains(45) = false
# -> Contains comparisons (7): (10,45) (55,45) (20,45) (30,45) (40,45) (50,45) (45,50)
# -> walk matches comparator log: yes
./insert 16 125
# -> == before Insert(125)
# -> max_height_ 2
# ->   level 1: head -> 10 -> 90 -> 150 -> null
# ->   level 0: head -> 10 -> 20 -> 30 -> 40 -> 50 -> 60 -> 70 -> 80 -> 90 -> 100 -> 110 -> 120 -> 130 -> 140 -> 150 -> 160 -> null
# ->   node  height next_[0..h-1]
# ->   head  12     10 10 null null null null null null null null null null
# ->   10    2      20 90
# ->   20    1      30
# ->   30    1      40
# ->   40    1      50
# ->   50    1      60
# ->   60    1      70
# ->   70    1      80
# ->   80    1      90
# ->   90    2      100 150
# ->   100   1      110
# ->   110   1      120
# ->   120   1      130
# ->   130   1      140
# ->   140   1      150
# ->   150   2      160 null
# ->   160   1      null
# -> -- FindGreaterOrEqual(125, prev)
# ->   level 1: at head, next 10 < 125: move right
# ->   level 1: at 10, next 90 < 125: move right
# ->   level 1: at 90, next 150 >= 125: go down, prev[1] = 90
# ->   level 0: at 90, next 100 < 125: move right
# ->   level 0: at 100, next 110 < 125: move right
# ->   level 0: at 110, next 120 < 125: move right
# ->   level 0: at 120, next 130 >= 125: stop, prev[0] = 120
# -> returned 130
# ->   prev[1] = 90
# ->   prev[0] = 120
# -> FindGreaterOrEqual comparisons (7): (10,125) (90,125) (150,125) (100,125) (110,125) (120,125) (130,125)
# -> walk matches comparator log: yes
# -> Insert comparisons (8): (10,125) (90,125) (150,125) (100,125) (110,125) (120,125) (130,125) (125,130)
# -> == after Insert(125)
# -> max_height_ 3
# ->   level 2: head -> 125 -> null
# ->   level 1: head -> 10 -> 90 -> 125 -> 150 -> null
# ->   level 0: head -> 10 -> 20 -> 30 -> 40 -> 50 -> 60 -> 70 -> 80 -> 90 -> 100 -> 110 -> 120 -> 125 -> 130 -> 140 -> 150 -> 160 -> null
# -> new node 125 height 3, max_height_ 2 -> 3
# ->   level 2: head -> 125 -> null
# ->   level 1: 90 -> 125 -> 150
# ->   level 0: 120 -> 125 -> 130
# ->   node  height next_[0..h-1]
# ->   head  12     10 10 125 null null null null null null null null null
# ->   10    2      20 90
# ->   20    1      30
# ->   30    1      40
# ->   40    1      50
# ->   50    1      60
# ->   60    1      70
# ->   70    1      80
# ->   80    1      90
# ->   90    2      100 125
# ->   100   1      110
# ->   110   1      120
# ->   120   1      125
# ->   125   3      130 150 null
# ->   130   1      140
# ->   140   1      150
# ->   150   2      160 null
# ->   160   1      null
# -> -- Contains(160)
# ->   level 2: at head, next 125 < 160: move right
# ->   level 2: at 125, next null: go down
# ->   level 1: at 125, next 150 < 160: move right
# ->   level 1: at 150, next null: go down
# ->   level 0: at 150, next 160 >= 160: stop
# -> Contains(160) = true
# -> Contains comparisons (4): (125,160) (150,160) (160,160) (160,160)
# -> walk matches comparator log: yes
# -> -- Contains(85)
# ->   level 2: at head, next 125 >= 85: go down
# ->   level 1: at head, next 10 < 85: move right
# ->   level 1: at 10, next 90 >= 85: go down
# ->   level 0: at 10, next 20 < 85: move right
# ->   level 0: at 20, next 30 < 85: move right
# ->   level 0: at 30, next 40 < 85: move right
# ->   level 0: at 40, next 50 < 85: move right
# ->   level 0: at 50, next 60 < 85: move right
# ->   level 0: at 60, next 70 < 85: move right
# ->   level 0: at 70, next 80 < 85: move right
# ->   level 0: at 80, next 90 >= 85: stop
# -> Contains(85) = false
# -> Contains comparisons (12): (125,85) (10,85) (90,85) (20,85) (30,85) (40,85) (50,85) (60,85) (70,85) (80,85) (90,85) (85,90)
# -> walk matches comparator log: yes
```

</details>

Cùng chương trình build với `-DNDEBUG`, chỉ in dòng số lần so sánh của `Insert`:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include -DNDEBUG insert.cpp leveldb-1.23/build/libleveldb.a -o insert_ndebug
./insert_ndebug 8 55 | grep '^Insert'
# -> Insert comparisons (6): (10,55) (20,55) (30,55) (40,55) (50,55) (60,55)
./insert_ndebug 16 125 | grep '^Insert'
# -> Insert comparisons (7): (10,125) (90,125) (150,125) (100,125) (110,125) (120,125) (130,125)
```

</details>

Đọc output:

- **`FindGreaterOrEqual(55, prev)`:** đúng các bước ở mục 4.3, 6 lần so sánh, trả node 60, với `prev[1] = 10` và `prev[0] = 50`.
- **`Insert comparisons (7)`** là 6 lần của lần tìm cộng cặp `(55,60)` của `assert` chống chèn trùng. Bản `-DNDEBUG` chỉ có 6.
- **`after Insert(55)`:** node 55 cao 2, là phần tử chỉ số 8 (đếm từ 0) của dãy chiều cao, vì list đã có 8 node. Level 1 thành `10 -> 55 -> null`, level 0 thành `50 -> 55 -> 60`. So với trước khi chèn, chỉ hai con trỏ của node cũ đổi: `next_[1]` của 10 (từ null) và `next_[0]` của 50 (từ 60).
- **`Contains(80)` và `Contains(45)`** dùng level mới: lần tìm 80 đi head, 10, 55 ở level 1 rồi mới xuống. Lần tìm 45 dừng ở level 1 khi gặp 55, xuống ở node 10.
- **Lần chạy `16 125`:** node 125 cao 3, lớn hơn `max_height_ = 2`. `prev[2]` là head, nên sau khi chèn head có `next_[2] = 125` và `max_height_` thành 3. Level 2 lúc này chỉ có node 125. Lần tìm key nhỏ hơn 125 so thêm một lần với 125 ở level 2 rồi xuống: `Contains(85)` mở đầu bằng cặp `(125,85)`, tổng 12 lần so. Lần tìm key lớn hơn 125 thì nhảy qua mọi node đứng trước 125: `Contains(160)` chỉ cần 4 lần so.

`Insert` đòi chưa có key nào bằng key chèn ("REQUIRES: nothing that compares equal to key is currently in the list", [dòng 55-57](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L55-L57)). Chương trình dưới đây chèn 5, 7, 9 rồi 7 lần nữa, build hai cách: có và không có `assert`. Nó in offset của node trong block arena để phân biệt hai node 7:

<details>
<summary>Code</summary>

```cpp
// Inserting a key twice into a LevelDB 1.23 SkipList breaks its precondition.
// Build and run, assert on, then assert off:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include dup.cpp leveldb-1.23/build/libleveldb.a -o dup && ./dup
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DNDEBUG -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include dup.cpp leveldb-1.23/build/libleveldb.a -o dup_ndebug && ./dup_ndebug
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

// Expose SkipList/Arena private members (head_, next_, blocks_) to read state.
#define private public
#include "db/skiplist.h"
#undef private

struct cmp {
  int operator()(const uint64_t& a, const uint64_t& b) const {
    if (a < b) return -1;
    if (a > b) return +1;
    return 0;
  }
};

using skip_list = leveldb::SkipList<uint64_t, cmp>;
using skip_node = skip_list::Node;

int main() {
#ifdef NDEBUG
  printf("assert: off (NDEBUG)\n");
#else
  printf("assert: on\n");
#endif
  leveldb::Arena arena;
  skip_list list(cmp(), &arena);
  const uint64_t keys[] = {5, 7, 9, 7};
  for (uint64_t k : keys) {
    printf("Insert(%lu)\n", (unsigned long)k);
    fflush(stdout);
    list.Insert(k);
  }
  int nodes = 0;
  // Node offsets from the arena block start: a later Insert has a larger offset.
  printf("level 0: head");
  for (skip_node* x = list.head_->Next(0); x != nullptr; x = x->Next(0)) {
    printf(" -> %lu@%ld", (unsigned long)x->key,
           (long)(reinterpret_cast<char*>(x) - arena.blocks_[0]));
    nodes++;
  }
  printf(" -> null\n");
  printf("nodes %d\n", nodes);
  printf("Contains(7) = %s\n", list.Contains(7) ? "true" : "false");
  int n7 = 0;
  skip_list::Iterator it(&list);
  for (it.Seek(7); it.Valid() && it.key() == 7; it.Next()) n7++;
  printf("Iterator from Seek(7) sees key 7 %d times\n", n7);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include dup.cpp leveldb-1.23/build/libleveldb.a -o dup && ./dup 2>&1 | cat; echo "exit ${PIPESTATUS[0]}"
# -> assert: on
# -> Insert(5)
# -> Insert(7)
# -> Insert(9)
# -> Insert(7)
# -> dup: leveldb-1.23/db/skiplist.h:344: void leveldb::SkipList<Key, Comparator>::Insert(const Key&) [with Key = long unsigned int; Comparator = cmp]: Assertion `x == nullptr || !Equal(key, x->key)' failed.
# -> exit 134
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include -DNDEBUG dup.cpp leveldb-1.23/build/libleveldb.a -o dup_ndebug && ./dup_ndebug; echo "exit $?"
# -> assert: off (NDEBUG)
# -> Insert(5)
# -> Insert(7)
# -> Insert(9)
# -> Insert(7)
# -> level 0: head -> 5@104 -> 7@160 -> 7@128 -> 9@144 -> null
# -> nodes 4
# -> Contains(7) = true
# -> Iterator from Seek(7) sees key 7 2 times
# -> exit 0
```

</details>

Khi có `assert`, lần `Insert(7)` thứ hai tìm thấy node 7 cũ, `assert` sai, và `abort()` cho mã thoát 134 = 128 + 6 (SIGABRT). Khi build `-DNDEBUG`, list nhận cả hai node mà không báo gì. Node 7 mới (offset 160, cấp sau cùng) đứng trước node 7 cũ (offset 128), vì `FindGreaterOrEqual` dừng ở node 7 cũ và node mới được nối ngay trước nó. Iterator gặp key 7 hai lần. Mã thoát và các offset tính như sau:

```bash
python3 - <<'PY'
import signal
print("exit code 128 + SIGABRT =", 128 + int(signal.SIGABRT))
print("offsets: first 7 = 104 + 24 =", 104 + 24, "; 9 =", 128 + 16, "; second 7 =", 144 + 16)
PY
# -> exit code 128 + SIGABRT = 134
# -> offsets: first 7 = 104 + 24 = 128 ; 9 = 144 ; second 7 = 160
```

Memtable không bao giờ gặp ca này. Key của skip list trong memtable là internal key, gồm user key và tag có sequence number. Mỗi thao tác trong batch nhận một sequence riêng ([`db/write_batch.cc` dòng 121-128](https://github.com/google/leveldb/blob/1.23/db/write_batch.cc#L121-L128)), nên hai entry không bao giờ bằng nhau theo `InternalKeyComparator`. Ghi đè một user key chỉ thêm một internal key mới, đứng trước bản cũ.

### 4.5. Xoá và giải phóng bộ nhớ

Skip list của LevelDB không có hàm xoá node. Comment đầu file ghi rõ bất biến đó: "Allocated nodes are never deleted until the SkipList is destroyed. This is trivially guaranteed by the code since we never delete any skip list nodes." ([`db/skiplist.h` dòng 18-20](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L18-L20)). Thuật toán gốc của Pugh có hàm xoá ([Pugh, 1990](https://doi.org/10.1145/78973.78977), đoạn "Insertion and Deletion Algorithms"), nhưng LevelDB không cần nó vì ba lý do:

- **`Delete` của người dùng là một entry mới.** `MemTableInserter::Delete` gọi `Add` với type `kTypeDeletion` và value rỗng ([`db/write_batch.cc` dòng 125-128](https://github.com/google/leveldb/blob/1.23/db/write_batch.cc#L125-L128)). Entry này che các bản cũ hơn của cùng user key (mục 7.2). Với key 16 byte, bản xoá dài 1 + 24 + 1 = 26 byte, cộng một node. Lab ở mục 5.2 đo: 1000 lần xoá lấy thêm 50520 byte arena và làm usage tăng 12 block, tức 49248 byte, và iterator vẫn thấy cả 2000 entry.
- **Không xoá thì reader không cần lock.** Node đã nối vào list không bao giờ bị gỡ ra hay bị giải phóng, nên reader đang đứng ở bất kỳ node nào cũng đi tiếp được (mục 6).
- **Bộ nhớ trả lại một lần, cho cả memtable.** Khi `Unref()` đưa `refs_` về 0, `delete this` huỷ `MemTable`, rồi destructor của `Arena` giải phóng từng block ([`util/arena.cc` dòng 14-18](https://github.com/google/leveldb/blob/1.23/util/arena.cc#L14-L18)). Mục 8.3 đo thời điểm đó.

Bản cũ và bản xoá chỉ thật sự biến mất khi compaction gộp file ([lsm.md mục 7.2](../../lsm/lsm.md#72-bỏ-bản-cũ-và-bản-xoá)). Lúc flush, `BuildTable` ghi mọi entry mà iterator của memtable trả về, kể cả bản cũ và bản xoá ([`db/builder.cc` dòng 34-37](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L34-L37)). Cách các entry đó được xếp thành block trong file viết ở [sstable.md mục 9](../sstable/sstable.md#9-ghi-một-table).

## 5. Arena

Mọi byte của memtable, cả entry lẫn node, lấy từ một `Arena` riêng của memtable đó. Arena xin bộ nhớ theo block bằng `new char[]`, rồi cắt dần từng đoạn cho entry và node. Nó không có hàm trả lại một đoạn. Mọi block chỉ được `delete[]` trong destructor của `Arena`, tức khi memtable bị huỷ ([`util/arena.cc` dòng 14-18](https://github.com/google/leveldb/blob/1.23/util/arena.cc#L14-L18)). Cách này hợp với memtable vì memtable chỉ thêm entry, không bao giờ xoá (mục 4.5).

Trạng thái của arena gồm bốn thành viên ([`util/arena.h` dòng 41-52](https://github.com/google/leveldb/blob/1.23/util/arena.h#L41-L52)):

```cpp
  // Allocation state
  char* alloc_ptr_;
  size_t alloc_bytes_remaining_;

  // Array of new[] allocated memory blocks
  std::vector<char*> blocks_;

  // Total memory usage of the arena.
  //
  // TODO(costan): This member is accessed via atomics, but the others are
  //               accessed without any locking. Is this OK?
  std::atomic<size_t> memory_usage_;
```

- **`alloc_ptr_`** trỏ tới byte trống đầu tiên của block hiện tại (current block), còn **`alloc_bytes_remaining_`** là số byte trống còn lại trong block đó.
- **`blocks_`** giữ mọi block đã cấp, để destructor giải phóng.
- **`memory_usage_`** là tổng cỡ đã cấp, và là con số mà `MemTable::ApproximateMemoryUsage()` trả về ([`db/memtable.cc` dòng 26](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L26)). Nó là atomic vì có thể bị đọc cùng lúc với lần cấp: `GetProperty("leveldb.approximate-memory-usage")` đọc nó khi giữ mutex của database ([`db/db_impl.cc` dòng 1390](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1390), [dòng 1431-1438](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1431-L1438)), còn writer cấp từ arena sau khi đã thả mutex đó ([dòng 1224-1241](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1224-L1241), [storage.md mục 5.2](../storage.md#52-ghi-log-và-chèn-memtable)). Ba thành viên còn lại chỉ writer đụng tới. Mục 6.1 dùng điều này để trả lời câu hỏi trong comment TODO.

### 5.1. Quy tắc cấp phát

`Allocate` lấy byte từ block hiện tại nếu còn đủ, không căn lề ([`util/arena.h` dòng 55-67](https://github.com/google/leveldb/blob/1.23/util/arena.h#L55-L67)):

```cpp
  if (bytes <= alloc_bytes_remaining_) {
    char* result = alloc_ptr_;
    alloc_ptr_ += bytes;
    alloc_bytes_remaining_ -= bytes;
    return result;
  }
  return AllocateFallback(bytes);
```

`AllocateAligned` làm như vậy, nhưng trước đó bỏ qua vài byte đệm (`slop`) để địa chỉ trả về chia hết cho 8 ([`util/arena.cc` dòng 38-56](https://github.com/google/leveldb/blob/1.23/util/arena.cc#L38-L56)):

```cpp
  size_t current_mod = reinterpret_cast<uintptr_t>(alloc_ptr_) & (align - 1);
  size_t slop = (current_mod == 0 ? 0 : align - current_mod);
  size_t needed = bytes + slop;
  char* result;
  if (needed <= alloc_bytes_remaining_) {
    result = alloc_ptr_ + slop;
    alloc_ptr_ += needed;
    alloc_bytes_remaining_ -= needed;
  } else {
    // AllocateFallback always returned aligned memory
    result = AllocateFallback(bytes);
  }
```

Block hiện tại không đủ chỗ thì `AllocateFallback` quyết định theo cỡ object ([dòng 20-36](https://github.com/google/leveldb/blob/1.23/util/arena.cc#L20-L36)), với `kBlockSize = 4096` ([dòng 9](https://github.com/google/leveldb/blob/1.23/util/arena.cc#L9)):

```cpp
char* Arena::AllocateFallback(size_t bytes) {
  if (bytes > kBlockSize / 4) {
    // Object is more than a quarter of our block size.  Allocate it separately
    // to avoid wasting too much space in leftover bytes.
    char* result = AllocateNewBlock(bytes);
    return result;
  }

  // We waste the remaining space in the current block.
  alloc_ptr_ = AllocateNewBlock(kBlockSize);
  alloc_bytes_remaining_ = kBlockSize;

  char* result = alloc_ptr_;
  alloc_ptr_ += bytes;
  alloc_bytes_remaining_ -= bytes;
  return result;
}
```

Mỗi block mới, dù 4096 byte hay cỡ riêng, đi qua `AllocateNewBlock` ([dòng 58-64](https://github.com/google/leveldb/blob/1.23/util/arena.cc#L58-L64)):

```cpp
char* Arena::AllocateNewBlock(size_t block_bytes) {
  char* result = new char[block_bytes];
  blocks_.push_back(result);
  memory_usage_.fetch_add(block_bytes + sizeof(char*),
                          std::memory_order_relaxed);
  return result;
}
```

Gộp lại thành năm quy tắc:

<div align="center">

| Lời gọi | Điều kiện | Kết quả |
|:---|:---|:---|
| `Allocate(n)` | $n \le$ phần còn lại | Lấy $n$ byte đầu phần còn lại, không đệm |
| `AllocateAligned(n)` | $n$ + đệm $\le$ phần còn lại | Bỏ 0 tới 7 byte đệm, rồi lấy $n$ byte |
| Cả hai, không vừa | $n > 1024$ | Block riêng đúng $n$ byte. Block hiện tại giữ nguyên và vẫn được dùng tiếp |
| Cả hai, không vừa | $n \le 1024$ | Block 4096 byte mới thành block hiện tại. Phần còn lại của block cũ bị bỏ |
| Mọi block mới | Luôn luôn | `MemoryUsage()` cộng cỡ block và thêm 8 byte |

</div>

8 byte cộng thêm là `sizeof(char*)`, đúng cỡ một con trỏ trong `blocks_`. Block mới lấy từ `new char[]`, mà `operator new` cấp bằng `malloc` của glibc (mục 8.3 thấy các block này trong số liệu của `malloc`). Địa chỉ `malloc` trả về luôn là bội của 16 trên hệ 64 bit ([glibc 2.35 manual, mục 3.2.3.6](https://sourceware.org/glibc/manual/2.35/html_node/Aligned-Memory-Blocks.html)). Vì vậy đường `AllocateFallback` không cần tính đệm, như comment trong `AllocateAligned` nói.

Memtable dùng arena theo một trình tự cố định:

1. Constructor của skip list cấp head node 104 byte bằng `AllocateAligned` (mục 4.1). Arena mới có `alloc_bytes_remaining_ = 0` ([`util/arena.cc` dòng 11-12](https://github.com/google/leveldb/blob/1.23/util/arena.cc#L11-L12)), nên lần cấp này mở block 4096 byte đầu tiên.
2. Mỗi `Add` cấp entry bằng `Allocate(encoded_len)` ([`db/memtable.cc` dòng 89](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L89)), không đệm.
3. Ngay sau đó, `Insert` cấp node cao $h$ bằng `AllocateAligned(16 + 8(h-1))` ([`db/skiplist.h` dòng 182-187](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L182-L187)). Node chứa con trỏ atomic nên phải căn 8, vì vậy node có thể kéo theo vài byte đệm sau entry.

Entry và node của một `Add` vì vậy thường nằm sát nhau, chỉ cách vài byte đệm. Có hai ngoại lệ. Entry lớn hơn 1024 byte không vừa block hiện tại thì nằm trong block riêng, còn node vẫn lấy từ block hiện tại. Node không vừa phần còn lại thì mở block mới, tách khỏi entry.

### 5.2. Bộ nhớ của một memtable

Hình dưới đây vẽ byte trong arena của hai memtable. Hàng trên là memtable bốn entry ở mục 3: head, bốn entry, bốn node và đệm nằm chung block đầu. Hàng dưới là ca value 4096 byte: mỗi entry nằm trong block riêng, còn 15 node xếp nối nhau trong block đầu, sau head.

<p align="center"><img src="images/arena_layout.svg" alt="Byte của hai memtable trong arena: bốn entry nhỏ xen với node và đệm trong block đầu, và 15 entry 4123 byte mỗi entry một block riêng"></p>

Chương trình dưới đây gọi thẳng `MemTable::Add`, rồi đọc số block và `alloc_bytes_remaining_` của arena sau mỗi lần thêm. Nó có sáu phần:

- **A:** memtable rỗng.
- **B:** key 16 byte, value 4096 byte, giới hạn 65536 byte. Trước mỗi `Add` nó kiểm `ApproximateMemoryUsage() <= 65536` như `MakeRoomForWrite`. Đây là ca của [lsm.md mục 3.2](../../lsm/lsm.md#32-chuyển-memtable-và-chặn-ghi).
- **C:** cùng 16 `Put` như B, nhưng trên một database thật. Một `EnvWrapper` giữ job flush lại thay vì chạy ngay, để thấy `mem_` và `imm_` cùng lúc trước khi flush. Nó in property `leveldb.approximate-memory-usage`, cỡ block cache, cỡ của `mem_` và `imm_`, số file log và số file table.
- **D:** key 16 byte, value 10 tới 4096 byte, giới hạn mặc định 4194304 byte (mục 5.4).
- **E:** key 31 byte, value 1000 byte, ba kiểu key: key tăng dần, cùng các key đó chèn giảm dần, và key số. Đây là ca của [lsm.md mục 8.2](../../lsm/lsm.md#82-giới-hạn-ram).
- **F:** 1000 `Put` value 100 byte, rồi 1000 `Delete` cùng các key đó.

Lớp giữ job của phần C kế thừa `leveldb::EnvWrapper`. `libleveldb.a` bản Release build không RTTI ([`CMakeLists.txt` dòng 74-76](https://github.com/google/leveldb/blob/1.23/CMakeLists.txt#L74-L76)), nên chương trình build thêm `-fno-rtti`.

<details>
<summary>Code</summary>

```cpp
// How a LevelDB 1.23 memtable spends arena memory, entry by entry.
//   A: empty memtable (head node only)
//   B: 16-byte keys, 4096-byte values, write_buffer_size 65536
//   C: the same 16 Puts on a real DB, background jobs held back
//   D: memory per value size, write_buffer_size 4194304
//   E: 31-byte keys, 1000-byte values, 3900 and 3924 entries
//   F: deletions add entries, they never free memory
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     arena_trace.cpp leveldb-1.23/build/libleveldb.a -o arena_trace
//   ./arena_trace | tee trace.txt
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

// Read private state (Arena::blocks_, alloc_bytes_remaining_, MemTable::arena_,
// MemTable::table_, SkipList::head_, DBImpl::mem_, imm_) without patching LevelDB.
#define private public
#include "db/db_impl.h"
#include "db/memtable.h"
#include "db/skiplist.h"
#include "util/arena.h"
#undef private
#include "leveldb/cache.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "util/coding.h"

using leveldb::MemTable;
using skip_node = MemTable::Table::Node;

static const leveldb::InternalKeyComparator icmp(leveldb::BytewiseComparator());

static MemTable* new_mem() {
  MemTable* m = new MemTable(icmp);
  m->Ref();
  return m;
}

static std::string key16(long i) {
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(i));
  return buf;
}

// Length of one stored entry, parsed from the bytes the node points to.
static size_t entry_len(const char* p) {
  uint32_t klen, vlen;
  const char* q = leveldb::GetVarint32Ptr(p, p + 5, &klen);
  q += klen;
  q = leveldb::GetVarint32Ptr(q, q + 5, &vlen);
  return static_cast<size_t>(q - p) + vlen;
}

struct walk_sum {
  long nodes = 0;
  size_t entry_bytes = 0;
  size_t node_bytes = 0;
};

// Level 0 gives every entry; a node of height h is on levels 0..h-1, so the
// count on levels >= 1 sums (h - 1) over all nodes.
static walk_sum walk(MemTable* m) {
  walk_sum w;
  skip_node* head = m->table_.head_;
  size_t extra = 0;
  for (int level = 0; level < MemTable::Table::kMaxHeight; level++) {
    for (skip_node* x = head->Next(level); x != nullptr; x = x->Next(level)) {
      if (level == 0) {
        w.nodes++;
        w.entry_bytes += entry_len(x->key);
      } else {
        extra++;
      }
    }
  }
  const size_t ptr = sizeof(std::atomic<skip_node*>);
  const size_t head_bytes = sizeof(skip_node) + ptr * (MemTable::Table::kMaxHeight - 1);
  w.node_bytes = head_bytes + sizeof(skip_node) * w.nodes + ptr * extra;
  return w;
}

static void part_a() {
  MemTable* m = new_mem();
  std::printf("A empty: usage=%zu blocks=%zu remaining=%zu head=%zu\n",
              m->ApproximateMemoryUsage(), m->arena_.blocks_.size(),
              m->arena_.alloc_bytes_remaining_,
              sizeof(skip_node) + sizeof(std::atomic<skip_node*>) *
                                      (MemTable::Table::kMaxHeight - 1));
  m->Unref();
}

static void part_b() {
  const size_t limit = 65536;
  const std::string value(4096, 'v');
  MemTable* m = new_mem();
  for (long n = 1;; n++) {
    size_t before = m->ApproximateMemoryUsage();
    if (before > limit) {
      std::printf("B switch before Add #%ld: usage=%zu > %zu\n", n, before, limit);
      break;
    }
    size_t rem = m->arena_.alloc_bytes_remaining_;
    m->Add(n, leveldb::kTypeValue, key16(n - 1), value);
    size_t after = m->ApproximateMemoryUsage();
    std::printf("B add=%ld usage=%zu delta=%zu blocks=%zu remaining=%zu node=%zu\n",
                n, after, after - before, m->arena_.blocks_.size(),
                m->arena_.alloc_bytes_remaining_,
                rem - m->arena_.alloc_bytes_remaining_);
  }
  walk_sum w = walk(m);
  std::printf("B entries=%ld entry_bytes=%zu node_bytes=%zu (head included)\n",
              w.nodes, w.entry_bytes, w.node_bytes);
  m->Unref();
}

// Keeps background jobs (compactions) until the program runs them.
class hold_env : public leveldb::EnvWrapper {
 public:
  hold_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  void Schedule(void (*f)(void*), void* arg) override {
    std::lock_guard<std::mutex> l(mu_);
    jobs_.emplace_back(f, arg);
  }
  int drain() {
    int ran = 0;
    for (;;) {
      std::pair<void (*)(void*), void*> job;
      {
        std::lock_guard<std::mutex> l(mu_);
        if (jobs_.empty()) return ran;
        job = jobs_.front();
        jobs_.pop_front();
      }
      job.first(job.second);
      ran++;
    }
  }
  size_t pending() {
    std::lock_guard<std::mutex> l(mu_);
    return jobs_.size();
  }

 private:
  std::mutex mu_;
  std::deque<std::pair<void (*)(void*), void*>> jobs_;
};

static int count_files(leveldb::Env* env, const char* suffix) {
  std::vector<std::string> names;
  env->GetChildren("db", &names);
  int c = 0;
  size_t sl = std::strlen(suffix);
  for (const std::string& s : names) {
    if (s.size() > sl && s.compare(s.size() - sl, sl, suffix) == 0) c++;
  }
  return c;
}

static void print_db(const char* tag, leveldb::DB* db, hold_env* env) {
  leveldb::DBImpl* impl = static_cast<leveldb::DBImpl*>(db);
  std::string u;
  db->GetProperty("leveldb.approximate-memory-usage", &u);
  size_t mem = impl->mem_ ? impl->mem_->ApproximateMemoryUsage() : 0;
  size_t imm = impl->imm_ ? impl->imm_->ApproximateMemoryUsage() : 0;
  std::printf("C %s approximate-memory-usage=%s mem=%zu imm=%zu cache=%zu "
              "logs=%d ldb=%d jobs=%zu\n",
              tag, u.c_str(), mem, imm,
              impl->options_.block_cache->TotalCharge(),
              count_files(env, ".log"), count_files(env, ".ldb"), env->pending());
}

static void part_c() {
  hold_env env;
  leveldb::Options o;
  o.create_if_missing = true;
  o.write_buffer_size = 65536;
  o.compression = leveldb::kNoCompression;
  o.env = &env;
  leveldb::DestroyDB("db", o);
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(o, "db", &db);
  if (!s.ok()) {
    std::printf("C open: %s\n", s.ToString().c_str());
    return;
  }
  print_db("open:  ", db, &env);
  const std::string value(4096, 'v');
  for (long n = 1; n <= 16; n++) {
    s = db->Put(leveldb::WriteOptions(), key16(n - 1), value);
    if (!s.ok()) {
      std::printf("C put %ld: %s\n", n, s.ToString().c_str());
      break;
    }
    char tag[16];
    std::snprintf(tag, sizeof(tag), "put=%-2ld", n);
    print_db(tag, db, &env);
  }
  int ran = env.drain();
  std::printf("C ran %d held job(s)\n", ran);
  print_db("drain: ", db, &env);
  delete db;
  leveldb::DestroyDB("db", o);
}

static void part_d() {
  const size_t limit = 4194304;
  const int vs[] = {10, 100, 990, 1000, 4096};
  for (int v : vs) {
    const std::string value(v, 'v');
    MemTable* m = new_mem();
    long n = 0;
    while (m->ApproximateMemoryUsage() <= limit) {
      m->Add(n + 1, leveldb::kTypeValue, key16(n), value);
      n++;
    }
    walk_sum w = walk(m);
    size_t usage = m->ApproximateMemoryUsage();
    size_t blocks = m->arena_.blocks_.size();
    size_t user = static_cast<size_t>(n) * (16 + v);
    size_t other = usage - 8 * blocks - w.entry_bytes - w.node_bytes;
    std::printf("D v=%d n=%ld usage=%zu blocks=%zu remaining=%zu user=%zu "
                "entry=%zu node=%zu other=%zu ratio=%.3f\n",
                v, n, usage, blocks, m->arena_.alloc_bytes_remaining_, user,
                w.entry_bytes, w.node_bytes, other,
                static_cast<double>(usage) / user);
    m->Unref();
  }
}

static std::string hub_key(long i) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "item%05ld", i);
  return std::string("_https://site.example") + '\0' + buf;
}

static std::string num_key(long i) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%031ld", i * 7919);
  return buf;
}

static std::string hub_value(long i) {
  std::string v(1000, 'v');
  std::snprintf(&v[0], 16, "value%05ld", i);
  v[10] = 'v';
  return v;
}

static void part_e() {
  const size_t limit = 4194304;
  const char* names[] = {"hub-forward", "hub-reverse", "numeric"};
  for (int kind = 0; kind < 3; kind++) {
    MemTable* m = new_mem();
    long n_limit = 0;
    for (long n = 1; n <= 3924; n++) {
      if (n_limit == 0 && m->ApproximateMemoryUsage() > limit) n_limit = n - 1;
      long i = (kind == 1) ? 3924 - n : n - 1;
      std::string k = (kind == 2) ? num_key(i) : hub_key(i);
      m->Add(n, leveldb::kTypeValue, k, hub_value(i));
      if (n == 1) {
        std::printf("E keys=%s key_size=%zu encoded_len=%zu\n", names[kind],
                    k.size(), walk(m).entry_bytes);
      }
      if (n == 3900 || n == 3924) {
        std::printf("E keys=%s n=%ld usage=%zu blocks=%zu remaining=%zu\n",
                    names[kind], n, m->ApproximateMemoryUsage(),
                    m->arena_.blocks_.size(), m->arena_.alloc_bytes_remaining_);
      }
    }
    if (n_limit == 0 && m->ApproximateMemoryUsage() > limit) n_limit = 3924;
    std::printf("E keys=%s puts_before_switch=%ld\n", names[kind], n_limit);
    m->Unref();
  }
}

static void part_f() {
  MemTable* m = new_mem();
  const std::string value(100, 'v');
  for (long i = 0; i < 1000; i++) {
    m->Add(i + 1, leveldb::kTypeValue, key16(i), value);
  }
  size_t u1 = m->ApproximateMemoryUsage();
  std::printf("F after 1000 puts:    usage=%zu\n", u1);
  for (long i = 0; i < 1000; i++) {
    m->Add(1001 + i, leveldb::kTypeDeletion, key16(i), leveldb::Slice());
  }
  size_t u2 = m->ApproximateMemoryUsage();
  std::printf("F after 1000 deletes: usage=%zu grew=%zu\n", u2, u2 - u1);

  long entries = 0, dels = 0;
  leveldb::Iterator* it = m->NewIterator();
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    entries++;
    leveldb::Slice ik = it->key();
    uint64_t tag = leveldb::DecodeFixed64(ik.data() + ik.size() - 8);
    if ((tag & 0xff) == leveldb::kTypeDeletion) dels++;
  }
  delete it;
  std::printf("F iterator entries=%ld deletions=%ld\n", entries, dels);

  // The deletion of key 0 has sequence 1001; its put has sequence 1.
  for (skip_node* x = m->table_.head_->Next(0); x != nullptr; x = x->Next(0)) {
    uint32_t klen;
    const char* p = leveldb::GetVarint32Ptr(x->key, x->key + 5, &klen);
    uint64_t tag = leveldb::DecodeFixed64(p + klen - 8);
    if ((tag >> 8) == 1001) {
      size_t len = entry_len(x->key);
      std::printf("F deletion entry encoded_len=%zu bytes:", len);
      for (size_t j = 0; j < len; j++) {
        std::printf(" %02x", static_cast<unsigned char>(x->key[j]));
      }
      std::printf("\n");
    }
  }

  const leveldb::SequenceNumber seqs[] = {leveldb::kMaxSequenceNumber, 1000};
  for (leveldb::SequenceNumber seq : seqs) {
    std::string v;
    leveldb::Status s;
    leveldb::LookupKey lk(key16(0), seq);
    bool found = m->Get(lk, &v, &s);
    std::printf("F Get(%s) at sequence %llu: found=%d status=\"%s\" value_size=%zu\n",
                key16(0).c_str(), static_cast<unsigned long long>(seq), found,
                s.ToString().c_str(), v.size());
  }
  m->Unref();
}

int main() {
  part_a();
  part_b();
  part_c();
  part_d();
  part_e();
  part_f();
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  arena_trace.cpp leveldb-1.23/build/libleveldb.a -o arena_trace
./arena_trace | tee trace.txt
# -> A empty: usage=4104 blocks=1 remaining=3992 head=104
# -> B add=1 usage=8235 delta=4131 blocks=2 remaining=3968 node=24
# -> B add=2 usage=12366 delta=4131 blocks=3 remaining=3952 node=16
# -> B add=3 usage=16497 delta=4131 blocks=4 remaining=3936 node=16
# -> B add=4 usage=20628 delta=4131 blocks=5 remaining=3920 node=16
# -> B add=5 usage=24759 delta=4131 blocks=6 remaining=3904 node=16
# -> B add=6 usage=28890 delta=4131 blocks=7 remaining=3888 node=16
# -> B add=7 usage=33021 delta=4131 blocks=8 remaining=3872 node=16
# -> B add=8 usage=37152 delta=4131 blocks=9 remaining=3856 node=16
# -> B add=9 usage=41283 delta=4131 blocks=10 remaining=3832 node=24
# -> B add=10 usage=45414 delta=4131 blocks=11 remaining=3816 node=16
# -> B add=11 usage=49545 delta=4131 blocks=12 remaining=3800 node=16
# -> B add=12 usage=53676 delta=4131 blocks=13 remaining=3784 node=16
# -> B add=13 usage=57807 delta=4131 blocks=14 remaining=3768 node=16
# -> B add=14 usage=61938 delta=4131 blocks=15 remaining=3752 node=16
# -> B add=15 usage=66069 delta=4131 blocks=16 remaining=3728 node=24
# -> B switch before Add #16: usage=66069 > 65536
# -> B entries=15 entry_bytes=61845 node_bytes=368 (head included)
# -> C open:   approximate-memory-usage=4104 mem=4104 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=1  approximate-memory-usage=8235 mem=8235 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=2  approximate-memory-usage=12366 mem=12366 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=3  approximate-memory-usage=16497 mem=16497 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=4  approximate-memory-usage=20628 mem=20628 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=5  approximate-memory-usage=24759 mem=24759 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=6  approximate-memory-usage=28890 mem=28890 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=7  approximate-memory-usage=33021 mem=33021 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=8  approximate-memory-usage=37152 mem=37152 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=9  approximate-memory-usage=41283 mem=41283 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=10 approximate-memory-usage=45414 mem=45414 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=11 approximate-memory-usage=49545 mem=49545 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=12 approximate-memory-usage=53676 mem=53676 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=13 approximate-memory-usage=57807 mem=57807 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=14 approximate-memory-usage=61938 mem=61938 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=15 approximate-memory-usage=66069 mem=66069 imm=0 cache=0 logs=1 ldb=0 jobs=0
# -> C put=16 approximate-memory-usage=74304 mem=8235 imm=66069 cache=0 logs=2 ldb=0 jobs=1
# -> C ran 1 held job(s)
# -> C drain:  approximate-memory-usage=8235 mem=8235 imm=0 cache=0 logs=1 ldb=1 jobs=0
# -> D v=10 n=71119 usage=4198392 blocks=1023 remaining=4040 user=1849094 entry=2560284 node=1328416 other=301508 ratio=2.271
# -> D v=100 n=28221 usage=4198392 blocks=1023 remaining=3952 user=3273636 entry=3555846 node=527848 other=106514 ratio=1.282
# -> D v=990 n=3067 usage=4198392 blocks=1023 remaining=3056 user=3085402 entry=3119139 node=57176 other=1013893 ratio=1.361
# -> D v=1000 n=3981 usage=4195260 blocks=3831 remaining=320 user=4044696 entry=4088487 node=74224 other=1901 ratio=1.037
# -> D v=4096 n=1011 usage=4196961 blocks=1016 remaining=1648 user=4157232 entry=4168353 node=18808 other=1672 ratio=1.010
# -> E keys=hub-forward key_size=31 encoded_len=1042
# -> E keys=hub-forward n=3900 usage=4168458 blocks=3746 remaining=80
# -> E keys=hub-forward n=3924 usage=4194612 blocks=3768 remaining=520
# -> E keys=hub-forward puts_before_switch=3924
# -> E keys=hub-reverse key_size=31 encoded_len=1042
# -> E keys=hub-reverse n=3900 usage=4168458 blocks=3746 remaining=80
# -> E keys=hub-reverse n=3924 usage=4194612 blocks=3768 remaining=520
# -> E keys=hub-reverse puts_before_switch=3924
# -> E keys=numeric key_size=31 encoded_len=1042
# -> E keys=numeric n=3900 usage=4168458 blocks=3746 remaining=80
# -> E keys=numeric n=3924 usage=4194612 blocks=3768 remaining=520
# -> E keys=numeric puts_before_switch=3924
# -> F after 1000 puts:    usage=151848
# -> F after 1000 deletes: usage=201096 grew=49248
# -> F iterator entries=2000 deletions=1000
# -> F deletion entry encoded_len=26 bytes: 18 30 30 30 30 30 30 30 30 30 30 30 30 30 30 30 30 00 e9 03 00 00 00 00 00 00
# -> F Get(0000000000000000) at sequence 72057594037927935: found=1 status="NotFound: " value_size=0
# -> F Get(0000000000000000) at sequence 1000: found=1 status="OK" value_size=100
```

</details>

Đọc output:

- **`A empty: usage=4104 blocks=1 remaining=3992 head=104`:** memtable rỗng đã chiếm một block. Head node 104 byte mở block 4096 byte, nên usage là 4096 + 8 = 4104 và block còn 4096 - 104 = 3992 byte. Đây là số 4104 mà [lsm.md mục 8.2](../../lsm/lsm.md#82-giới-hạn-ram) in cho một memtable rỗng.
- **Phần B, `delta=4131` ở mọi dòng:** entry dài 1 + 24 + 2 + 4096 = 4123 byte, lớn hơn 1024 và lớn hơn phần còn lại, nên có block riêng 4123 byte. Mỗi `Add` vì vậy cộng 4123 + 8 = 4131 vào usage.
- **Phần B, `remaining` giảm đúng cỡ node:** block riêng không thành block hiện tại, nên node lấy từ block đầu, ngay sau head. Ba node cao 2 (`node=24`) ở `add=1`, `add=9`, `add=15` (đếm từ 1, tức chỉ số 0, 8, 14 của dãy chiều cao ở mục 4.2). Không có đệm, vì head và mọi node đều là bội của 8.
- **`B switch before Add #16: usage=66069 > 65536`:** trước `Add` thứ 15, usage là 61938, còn chỗ. Trước `Add` thứ 16, usage là 66069, hết chỗ. Mỗi memtable vì vậy chứa đúng 15 entry 4096 byte, là con số mà [lsm.md mục 3.2](../../lsm/lsm.md#32-chuyển-memtable-và-chặn-ghi) dựa vào.
- **Phần C** cho đúng các số đó trên database thật. Ở `put=16`, `MakeRoomForWrite` chuyển memtable: `imm=66069` là memtable cũ, `mem=8235` là memtable mới với một entry, có thêm một file log, và một job flush được xếp (`jobs=1`). Property cộng block cache, `mem_` và `imm_`. Block cache còn rỗng (`cache=0`), nên property là 66069 + 8235 = 74304. Chạy job xong thì `imm=0`, có một file table, và usage về 8235.
- **Phần E:** entry dài 1 + 39 + 2 + 1000 = 1042 byte. Với 3900 entry usage là 4168458, với 3924 entry là 4194612, vượt 4194304. `Put` thứ 3925 vì vậy chuyển memtable. Đây là hai số của [lsm.md mục 8.2](../../lsm/lsm.md#82-giới-hạn-ram).
- **Ba kiểu key ở phần E cho ba bộ số giống hệt nhau.** Bộ nhớ chỉ phụ thuộc dãy cỡ các lần cấp. Cỡ entry phụ thuộc độ dài key và value, cỡ node phụ thuộc thứ tự chèn (mục 4.2), không phụ thuộc nội dung key.
- **Phần F, usage:** 1000 `Delete` làm usage tăng từ 151848 lên 201096, thêm 49248 byte. Usage chỉ tăng khi arena mở block mới, nên cả ba số là bội của 4104: 151848 = 37 × 4104, 201096 = 49 × 4104, 49248 = 12 × 4104. Mỗi lần xoá lấy từ arena một entry 26 byte, thường thêm 6 byte đệm, và một node $16 + 8(h-1)$ byte. Cộng lại, 1000 lần xoá lấy 50520 byte arena, trung bình 50.52 byte mỗi lần. Usage tính theo block nên không khớp tổng này: các lần xoá đầu dùng phần còn trống của block hiện tại, vốn đã tính vào usage, còn mỗi block mới cộng ngay 4104 byte. Khối tính dưới đây tách 49248 theo bảng `breakdown` ở mục 5.3.
- **Phần F, iterator:** iterator thấy 2000 entry, trong đó 1000 bản xoá. Bản xoá dài 26 byte: `18` là độ dài internal key 24, 16 byte `30` là key, 8 byte tag `00 e9 03 ...` là `(1001 << 8) | 0`, và `00` là độ dài value 0.
- **Hai dòng `Get` cuối của phần F:** đọc ở sequence lớn nhất thì gặp bản xoá trước và nhận `NotFound`. Đọc ở sequence 1000, trước lần xoá, thì vẫn ra value 100 byte cũ. Entry cũ vẫn nằm nguyên trong arena (mục 7.2).

Các phép tính cho mục này và mục 5.4:

```bash
cat > calc.py <<'PY'
def vlen(v):
    n = 1
    while v >= 128:
        v >>= 7
        n += 1
    return n
def enc(k, v):
    return vlen(k + 8) + k + 8 + vlen(v) + v
print("varint bytes: 24->%d 39->%d 0->%d 10->%d 100->%d 990->%d 1000->%d 4096->%d"
      % tuple(vlen(x) for x in (24, 39, 0, 10, 100, 990, 1000, 4096)))
print("head node 16 + 8*11 =", 16 + 8 * 11, "; 4096 - 104 =", 4096 - 104,
      "; 4096 + 8 =", 4096 + 8)
print("B entry 1 + 24 + 2 + 4096 =", enc(16, 4096), "; own block 4123 + 8 =", enc(16, 4096) + 8)
print("B 4104 + 14*4131 =", 4104 + 14 * 4131, "<= 65536:", 4104 + 14 * 4131 <= 65536)
print("B 4104 + 15*4131 =", 4104 + 15 * 4131, "> 65536:", 4104 + 15 * 4131 > 65536)
print("B nodes 104 + 12*16 + 3*24 =", 104 + 12 * 16 + 3 * 24, "; 3992 - 3728 =", 3992 - 3728,
      "; 368 - 104 =", 368 - 104)
print("C 66069 + 8235 =", 66069 + 8235, "; 8235 = 4104 + 4131:", 4104 + 4131 == 8235)
D = [(10, 71119, 4198392, 1849094), (100, 28221, 4198392, 3273636),
     (990, 3067, 4198392, 3085402), (1000, 3981, 4195260, 4044696),
     (4096, 1011, 4196961, 4157232)]
for v, n, u, user in D:
    print("D v=%-4d encoded_len=%-4d n*encoded_len=%-8d n*(16+v)=%-8d usage/user=%.3f"
          % (v, enc(16, v), n * enc(16, v), n * (16 + v), u / user))
print("D 1022 * 4104 =", 1022 * 4104, "<= 4194304; 1023 * 4104 =", 1023 * 4104, "> 4194304")
print("D v=10 node bytes per entry (1328416 - 104) / 71119 = %.3f ; 16 + 8/3 = %.3f"
      % ((1328416 - 104) / 71119, 16 + 8 / 3))
print("D other = slop + dropped:", 283156 + 18352, 55940 + 50574, 21469 + 992424,
      1125 + 776, 0 + 1672)
print("D v=990 4096 - 3*(1017 + 7 + 16) =", 4096 - 3 * (1017 + 7 + 16), "< 1017; 3067 / 1023 = %.3f" % (3067 / 1023))
print("D v=1000 k*4104 + (3831-k)*1035 = 4195260 -> k =", (4195260 - 3831 * 1035) / (4104 - 1035))
print("D v=4096 k*4104 + (1016-k)*4131 = 4196961 -> k =", (4196961 - 1016 * 4131) / (4104 - 4131))
print("E entry 1 + 39 + 2 + 1000 =", enc(31, 1000), "> 1024; own block 1042 + 8 =", enc(31, 1000) + 8)
print("E k*4104 + (3746-k)*1050 = 4168458 -> k =", (4168458 - 3746 * 1050) / (4104 - 1050),
      "; entries in shared blocks 3900 - (3746-77) =", 3900 - (3746 - 77))
print("E 4168458 <= 4194304:", 4168458 <= 4194304, "; 4194612 > 4194304:", 4194612 > 4194304)
print("F put entry 1 + 24 + 1 + 100 =", enc(16, 100), "; deletion entry 1 + 24 + 1 + 0 =", enc(16, 0))
print("F usage 151848 = 37 * 4104:", 37 * 4104 == 151848, "; 201096 = 49 * 4104:", 49 * 4104 == 201096,
      "; 201096 - 151848 =", 201096 - 151848, "= 12 * 4104:", 12 * 4104 == 201096 - 151848)
# breakdown rows "F puts" and "F +deletes" of arena_model.py: entry, node, slop, dropped, 8*blk
fp, fd = (126000, 18616, 1980, 4956, 296), (152000, 37160, 7956, 3588, 392)
d = [b - a for a, b in zip(fp, fd)]
print("F 1000 deletions: entry %d node %d slop %d dropped %d 8*blk %d, sum %d" % (*d, sum(d)))
# column by_nd: 11 -> 15, four deletion nodes opened a block and got no slop
print("F arena bytes taken by 1000 deletions: %d, per deletion %.2f; slop 6 * (1000 - (15 - 11)) =" % (
      d[0] + d[1] + d[2], (d[0] + d[1] + d[2]) / 1000), 6 * (1000 - (15 - 11)))
print("F tag (1001 << 8) | 0 = 0x%x" % ((1001 << 8) | 0), "; 2**56 - 1 =", 2 ** 56 - 1)
for e in (36, 126, 1017, 1027, 1042):
    print("slop after a %d-byte entry: %d" % (e, (8 - e % 8) % 8))
print("D v=10 283156/4 =", 283156 // 4, "; 71119 - 70789 =", 71119 - 70789, "= 331 - 1 head")
print("D v=100 55940/2 =", 55940 // 2, "; 28221 - 27970 =", 28221 - 27970, "= 252 - 1 head")
print("D v=990 21469/7 =", 21469 // 7, "; D v=1000 1125/5 =", 1125 // 5, "= 3981 - 3756 =", 3981 - 3756)
print("E 1386/6 =", 1386 // 6, "= 3900 - 3669 =", 3900 - 3669)
print("breakdown D v=10:", 2560284 + 1328416 + 283156 + 18352 + 8184,
      "; E n=3900:", 4063800 + 72736 + 1386 + 568 + 29968)
PY
python3 -I calc.py
# -> varint bytes: 24->1 39->1 0->1 10->1 100->1 990->2 1000->2 4096->2
# -> head node 16 + 8*11 = 104 ; 4096 - 104 = 3992 ; 4096 + 8 = 4104
# -> B entry 1 + 24 + 2 + 4096 = 4123 ; own block 4123 + 8 = 4131
# -> B 4104 + 14*4131 = 61938 <= 65536: True
# -> B 4104 + 15*4131 = 66069 > 65536: True
# -> B nodes 104 + 12*16 + 3*24 = 368 ; 3992 - 3728 = 264 ; 368 - 104 = 264
# -> C 66069 + 8235 = 74304 ; 8235 = 4104 + 4131: True
# -> D v=10   encoded_len=36   n*encoded_len=2560284  n*(16+v)=1849094  usage/user=2.271
# -> D v=100  encoded_len=126  n*encoded_len=3555846  n*(16+v)=3273636  usage/user=1.282
# -> D v=990  encoded_len=1017 n*encoded_len=3119139  n*(16+v)=3085402  usage/user=1.361
# -> D v=1000 encoded_len=1027 n*encoded_len=4088487  n*(16+v)=4044696  usage/user=1.037
# -> D v=4096 encoded_len=4123 n*encoded_len=4168353  n*(16+v)=4157232  usage/user=1.010
# -> D 1022 * 4104 = 4194288 <= 4194304; 1023 * 4104 = 4198392 > 4194304
# -> D v=10 node bytes per entry (1328416 - 104) / 71119 = 18.677 ; 16 + 8/3 = 18.667
# -> D other = slop + dropped: 301508 106514 1013893 1901 1672
# -> D v=990 4096 - 3*(1017 + 7 + 16) = 976 < 1017; 3067 / 1023 = 2.998
# -> D v=1000 k*4104 + (3831-k)*1035 = 4195260 -> k = 75.0
# -> D v=4096 k*4104 + (1016-k)*4131 = 4196961 -> k = 5.0
# -> E entry 1 + 39 + 2 + 1000 = 1042 > 1024; own block 1042 + 8 = 1050
# -> E k*4104 + (3746-k)*1050 = 4168458 -> k = 77.0 ; entries in shared blocks 3900 - (3746-77) = 231
# -> E 4168458 <= 4194304: True ; 4194612 > 4194304: True
# -> F put entry 1 + 24 + 1 + 100 = 126 ; deletion entry 1 + 24 + 1 + 0 = 26
# -> F usage 151848 = 37 * 4104: True ; 201096 = 49 * 4104: True ; 201096 - 151848 = 49248 = 12 * 4104: True
# -> F 1000 deletions: entry 26000 node 18544 slop 5976 dropped -1368 8*blk 96, sum 49248
# -> F arena bytes taken by 1000 deletions: 50520, per deletion 50.52; slop 6 * (1000 - (15 - 11)) = 5976
# -> F tag (1001 << 8) | 0 = 0x3e900 ; 2**56 - 1 = 72057594037927935
# -> slop after a 36-byte entry: 4
# -> slop after a 126-byte entry: 2
# -> slop after a 1017-byte entry: 7
# -> slop after a 1027-byte entry: 5
# -> slop after a 1042-byte entry: 6
# -> D v=10 283156/4 = 70789 ; 71119 - 70789 = 330 = 331 - 1 head
# -> D v=100 55940/2 = 27970 ; 28221 - 27970 = 251 = 252 - 1 head
# -> D v=990 21469/7 = 3067 ; D v=1000 1125/5 = 225 = 3981 - 3756 = 225
# -> E 1386/6 = 231 = 3900 - 3669 = 231
# -> breakdown D v=10: 4198392 ; E n=3900: 4168458
```

### 5.3. Mô hình tính lại

Các quy tắc ở mục 5.1, cùng dãy chiều cao ở mục 4.2, đủ để tính lại mọi số ở trên mà không cần code LevelDB. Script dưới đây dựng lại từng ca bằng Python, rồi so từng số với file trace mà chương trình ở mục 5.2 ghi ra. Nó coi mọi block bắt đầu ở địa chỉ chia hết cho 16, nên đệm chỉ phụ thuộc vị trí trong block. Nó cũng tách usage thành năm phần: byte entry, byte node kể cả head, đệm, phần block bị bỏ, và 8 byte mỗi block.

Ba lần chạy cuối mỗi lần thay một quy tắc:

- `--own-block-replaces`: block riêng của object lớn hơn 1024 byte trở thành block hiện tại.
- `--no-align`: node cấp không căn lề.
- `--no-ptr-overhead`: mỗi block chỉ cộng đúng cỡ của nó vào usage.

<details>
<summary>Code</summary>

```python
# Independent model of the LevelDB 1.23 memtable arena (no LevelDB code).
# Reads the output of arena_trace (trace.txt) and checks every number.
# Run: python3 -I arena_model.py trace.txt [rule change]
# A rule change replaces one source rule, to show that the trace rejects it:
#   --own-block-replaces  a block for a > 1024-byte object becomes the current block
#   --no-align            nodes use Allocate (no 8-byte alignment)
#   --no-ptr-overhead     a block adds only its size to MemoryUsage()
import re
import sys

RULE = sys.argv[2] if len(sys.argv) > 2 else ""

BLOCK = 4096          # util/arena.cc kBlockSize
PTR = 8               # sizeof(char*), sizeof(std::atomic<Node*>)
NODE = 16             # sizeof(Node): key pointer + next_[1]
MAX_HEIGHT = 12       # db/skiplist.h kMaxHeight

class rng:            # util/random.h
    def __init__(self, s):
        self.seed = s & 0x7fffffff
        if self.seed in (0, 2147483647):
            self.seed = 1

    def next(self):
        m = 2147483647
        product = self.seed * 16807
        self.seed = (product >> 31) + (product & m)
        if self.seed > m:
            self.seed -= m
        return self.seed

class arena:          # util/arena.h, util/arena.cc
    def __init__(self):
        self.off = 0      # alloc_ptr_ as an offset; every block starts at 0 mod 16
        self.rem = 0      # alloc_bytes_remaining_
        self.blocks = 0
        self.own = 0      # blocks made for one > 1024-byte object
        self.node_opened = 0  # 4096-byte blocks opened by a node (head included)
        self.usage = 0
        self.slop = 0
        self.dropped = 0  # tails of blocks left behind by a fallback

    def new_block(self, size):
        self.blocks += 1
        self.usage += size + (0 if RULE == "--no-ptr-overhead" else PTR)

    def fallback(self, n):
        if n > BLOCK // 4:
            self.new_block(n)         # own block, current block kept
            self.own += 1
            if RULE == "--own-block-replaces":
                self.dropped += self.rem
                self.off, self.rem = n, 0
            return
        self.dropped += self.rem      # current block abandoned
        self.new_block(BLOCK)
        self.off, self.rem = n, BLOCK - n

    def allocate(self, n):
        if n <= self.rem:
            self.off += n
            self.rem -= n
        else:
            self.fallback(n)

    def allocate_aligned(self, n):
        slop = 0 if RULE == "--no-align" else (-self.off) % 8
        if n + slop <= self.rem:
            self.slop += slop
            self.off += n + slop
            self.rem -= n + slop
        else:
            self.node_opened += 1
            self.fallback(n)

def varint_len(v):
    n = 1
    while v >= 128:
        v >>= 7
        n += 1
    return n

class mem:
    def __init__(self):
        self.arena = arena()
        self.rnd = rng(0xdeadbeef)
        self.n = 0
        self.entry_bytes = 0
        self.node_bytes = 0
        self.last_node = 0
        self.node(MAX_HEIGHT)         # head_ in the SkipList constructor

    def node(self, h):
        size = NODE + PTR * (h - 1)
        self.arena.allocate_aligned(size)
        self.node_bytes += size
        self.last_node = size

    def height(self):                 # SkipList::RandomHeight
        h = 1
        while h < MAX_HEIGHT and self.rnd.next() % 4 == 0:
            h += 1
        return h

    def add(self, klen, vlen):        # MemTable::Add then SkipList::Insert
        ik = klen + 8
        enc = varint_len(ik) + ik + varint_len(vlen) + vlen
        self.arena.allocate(enc)
        self.entry_bytes += enc
        self.node(self.height())
        self.n += 1

    def parts(self):
        a = self.arena
        p = dict(entry=self.entry_bytes, node=self.node_bytes, slop=a.slop,
                 dropped=a.dropped + a.rem, per_block=PTR * a.blocks)
        assert RULE == "--no-ptr-overhead" or sum(p.values()) == a.usage
        return p

def fill(klen, vlen, n):
    m = mem()
    for _ in range(n):
        m.add(klen, vlen)
    return m

def fill_to(klen, vlen, limit):   # MakeRoomForWrite: room while usage <= limit
    m = mem()
    while m.arena.usage <= limit:
        m.add(klen, vlen)
    return m

def fields(line):
    return dict(re.findall(r"([\w-]+)=(\S+)", line))

lines = open(sys.argv[1]).read().splitlines()
checks = []

def check(name, model, real):
    checks.append(model == real)
    print("%-34s model=%-26s c++=%-26s %s" % (name, model, real,
                                             "match" if model == real else "MISMATCH"))

def show(m):
    a = m.arena
    return "%d/%d/%d" % (a.usage, a.blocks, a.rem)

for line in lines:
    f = fields(line)
    if line.startswith("A empty"):
        check("A usage/blocks/rem", show(mem()),
              "%s/%s/%s" % (f["usage"], f["blocks"], f["remaining"]))
    elif line.startswith("B add="):
        m = fill(16, 4096, int(f["add"]))
        check("B add=%s usage/blocks/rem/node" % f["add"],
              show(m) + "/%d" % m.last_node,
              "%s/%s/%s/%s" % (f["usage"], f["blocks"], f["remaining"], f["node"]))
    elif line.startswith("B switch"):
        m = fill_to(16, 4096, 65536)
        real = re.search(r"#(\d+): usage=(\d+)", line)
        check("B switch before Add #", "%d/%d" % (m.n + 1, m.arena.usage),
              "%s/%s" % real.groups())
    elif line.startswith("C put="):
        n = int(f["put"])
        if n <= 15:
            model = fill(16, 4096, n).arena.usage
        else:
            model = fill(16, 4096, 15).arena.usage + fill(16, 4096, n - 15).arena.usage
        check("C put=%d usage" % n, str(model), f["approximate-memory-usage"])
    elif line.startswith("D v="):
        v = int(f["v"])
        m = fill_to(16, v, 4194304)
        p = m.parts()
        check("D v=%d n/usage/blocks/rem" % v, "%d/%s" % (m.n, show(m)),
              "%s/%s/%s/%s" % (f["n"], f["usage"], f["blocks"], f["remaining"]))
        check("D v=%d entry/node/other" % v,
              "%d/%d/%d" % (p["entry"], p["node"], p["slop"] + p["dropped"]),
              "%s/%s/%s" % (f["entry"], f["node"], f["other"]))
    elif line.startswith("E keys=") and "n" in f:
        m = fill(31, 1000, int(f["n"]))
        check("E %s n=%s" % (f["keys"][:7], f["n"]), show(m),
              "%s/%s/%s" % (f["usage"], f["blocks"], f["remaining"]))
    elif line.startswith("E keys=") and "puts_before_switch" in f:
        check("E %s puts before switch" % f["keys"][:7],
              str(fill_to(31, 1000, 4194304).n), f["puts_before_switch"])
    elif line.startswith("F after 1000 puts"):
        check("F usage after puts", str(fill(16, 100, 1000).arena.usage), f["usage"])
    elif line.startswith("F after 1000 deletes"):
        m = fill(16, 100, 1000)
        for _ in range(1000):
            m.add(16, 0)
        check("F usage after deletes", str(m.arena.usage), f["usage"])

print("%d checks, %d match, %d mismatch" % (len(checks), sum(checks),
                                            len(checks) - sum(checks)))

print("breakdown: usage = entry + node + slop + dropped + 8 per block")
print("%-12s %5s %7s %7s %7s %6s %7s %5s %4s %4s %5s" % (
    "case", "n", "usage", "entry", "node", "slop", "dropped", "8*blk", "4096", "own",
    "by_nd"))
cases = [("B v4096", fill(16, 4096, 15))]
cases += [("D v%d" % v, fill_to(16, v, 4194304)) for v in (10, 100, 990, 1000, 4096)]
cases += [("E n=%d" % n, fill(31, 1000, n)) for n in (3900, 3924)]
f_del = fill(16, 100, 1000)
cases += [("F puts", fill(16, 100, 1000))]
for _ in range(1000):
    f_del.add(16, 0)
cases += [("F +deletes", f_del)]
for name, m in cases:
    p = m.parts()
    a = m.arena
    print("%-12s %5d %7d %7d %7d %6d %7d %5d %4d %4d %5d" % (
        name, m.n, a.usage, p["entry"], p["node"], p["slop"], p["dropped"],
        p["per_block"], a.blocks - a.own, a.own, a.node_opened))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I arena_model.py trace.txt
# -> A usage/blocks/rem                 model=4104/1/3992                c++=4104/1/3992                match
# -> B add=1 usage/blocks/rem/node      model=8235/2/3968/24             c++=8235/2/3968/24             match
# -> B add=2 usage/blocks/rem/node      model=12366/3/3952/16            c++=12366/3/3952/16            match
# -> B add=3 usage/blocks/rem/node      model=16497/4/3936/16            c++=16497/4/3936/16            match
# -> B add=4 usage/blocks/rem/node      model=20628/5/3920/16            c++=20628/5/3920/16            match
# -> B add=5 usage/blocks/rem/node      model=24759/6/3904/16            c++=24759/6/3904/16            match
# -> B add=6 usage/blocks/rem/node      model=28890/7/3888/16            c++=28890/7/3888/16            match
# -> B add=7 usage/blocks/rem/node      model=33021/8/3872/16            c++=33021/8/3872/16            match
# -> B add=8 usage/blocks/rem/node      model=37152/9/3856/16            c++=37152/9/3856/16            match
# -> B add=9 usage/blocks/rem/node      model=41283/10/3832/24           c++=41283/10/3832/24           match
# -> B add=10 usage/blocks/rem/node     model=45414/11/3816/16           c++=45414/11/3816/16           match
# -> B add=11 usage/blocks/rem/node     model=49545/12/3800/16           c++=49545/12/3800/16           match
# -> B add=12 usage/blocks/rem/node     model=53676/13/3784/16           c++=53676/13/3784/16           match
# -> B add=13 usage/blocks/rem/node     model=57807/14/3768/16           c++=57807/14/3768/16           match
# -> B add=14 usage/blocks/rem/node     model=61938/15/3752/16           c++=61938/15/3752/16           match
# -> B add=15 usage/blocks/rem/node     model=66069/16/3728/24           c++=66069/16/3728/24           match
# -> B switch before Add #              model=16/66069                   c++=16/66069                   match
# -> C put=1 usage                      model=8235                       c++=8235                       match
# -> C put=2 usage                      model=12366                      c++=12366                      match
# -> C put=3 usage                      model=16497                      c++=16497                      match
# -> C put=4 usage                      model=20628                      c++=20628                      match
# -> C put=5 usage                      model=24759                      c++=24759                      match
# -> C put=6 usage                      model=28890                      c++=28890                      match
# -> C put=7 usage                      model=33021                      c++=33021                      match
# -> C put=8 usage                      model=37152                      c++=37152                      match
# -> C put=9 usage                      model=41283                      c++=41283                      match
# -> C put=10 usage                     model=45414                      c++=45414                      match
# -> C put=11 usage                     model=49545                      c++=49545                      match
# -> C put=12 usage                     model=53676                      c++=53676                      match
# -> C put=13 usage                     model=57807                      c++=57807                      match
# -> C put=14 usage                     model=61938                      c++=61938                      match
# -> C put=15 usage                     model=66069                      c++=66069                      match
# -> C put=16 usage                     model=74304                      c++=74304                      match
# -> D v=10 n/usage/blocks/rem          model=71119/4198392/1023/4040    c++=71119/4198392/1023/4040    match
# -> D v=10 entry/node/other            model=2560284/1328416/301508     c++=2560284/1328416/301508     match
# -> D v=100 n/usage/blocks/rem         model=28221/4198392/1023/3952    c++=28221/4198392/1023/3952    match
# -> D v=100 entry/node/other           model=3555846/527848/106514      c++=3555846/527848/106514      match
# -> D v=990 n/usage/blocks/rem         model=3067/4198392/1023/3056     c++=3067/4198392/1023/3056     match
# -> D v=990 entry/node/other           model=3119139/57176/1013893      c++=3119139/57176/1013893      match
# -> D v=1000 n/usage/blocks/rem        model=3981/4195260/3831/320      c++=3981/4195260/3831/320      match
# -> D v=1000 entry/node/other          model=4088487/74224/1901         c++=4088487/74224/1901         match
# -> D v=4096 n/usage/blocks/rem        model=1011/4196961/1016/1648     c++=1011/4196961/1016/1648     match
# -> D v=4096 entry/node/other          model=4168353/18808/1672         c++=4168353/18808/1672         match
# -> E hub-for n=3900                   model=4168458/3746/80            c++=4168458/3746/80            match
# -> E hub-for n=3924                   model=4194612/3768/520           c++=4194612/3768/520           match
# -> E hub-for puts before switch       model=3924                       c++=3924                       match
# -> E hub-rev n=3900                   model=4168458/3746/80            c++=4168458/3746/80            match
# -> E hub-rev n=3924                   model=4194612/3768/520           c++=4194612/3768/520           match
# -> E hub-rev puts before switch       model=3924                       c++=3924                       match
# -> E numeric n=3900                   model=4168458/3746/80            c++=4168458/3746/80            match
# -> E numeric n=3924                   model=4194612/3768/520           c++=4194612/3768/520           match
# -> E numeric puts before switch       model=3924                       c++=3924                       match
# -> F usage after puts                 model=151848                     c++=151848                     match
# -> F usage after deletes              model=201096                     c++=201096                     match
# -> 54 checks, 54 match, 0 mismatch
# -> breakdown: usage = entry + node + slop + dropped + 8 per block
# -> case             n   usage   entry    node   slop dropped 8*blk 4096  own by_nd
# -> B v4096         15   66069   61845     368      0    3728   128    1   15     1
# -> D v10        71119 4198392 2560284 1328416 283156   18352  8184 1023    0   331
# -> D v100       28221 4198392 3555846  527848  55940   50574  8184 1023    0   252
# -> D v990        3067 4198392 3119139   57176  21469  992424  8184 1023    0     1
# -> D v1000       3981 4195260 4088487   74224   1125     776 30648   75 3756    75
# -> D v4096       1011 4196961 4168353   18808      0    1672  8128    5 1011     5
# -> E n=3900      3900 4168458 4063800   72736   1386     568 29968   77 3669    77
# -> E n=3924      3924 4194612 4088808   73248   1404    1008 30144   78 3690    78
# -> F puts        1000  151848  126000   18616   1980    4956   296   37    0    11
# -> F +deletes    2000  201096  152000   37160   7956    3588   392   49    0    15
for r in --own-block-replaces --no-align --no-ptr-overhead; do
  echo "== $r"
  python3 -I arena_model.py trace.txt "$r" > m.txt
  grep -m1 MISMATCH m.txt
  grep 'checks,' m.txt
done
# -> == --own-block-replaces
# -> B add=1 usage/blocks/rem/node      model=12339/3/4072/24            c++=8235/2/3968/24             MISMATCH
# -> 54 checks, 9 match, 45 mismatch
# -> == --no-align
# -> D v=10 n/usage/blocks/rem          model=76292/4198392/1023/4044    c++=71119/4198392/1023/4040    MISMATCH
# -> 54 checks, 37 match, 17 mismatch
# -> == --no-ptr-overhead
# -> A usage/blocks/rem                 model=4096/1/3992                c++=4104/1/3992                MISMATCH
# -> 54 checks, 0 match, 54 mismatch
```

</details>

Đọc output:

- **`54 checks, 54 match, 0 mismatch`:** mô hình ra đúng mọi số của sáu phần, kể cả số `Put` trước khi chuyển memtable ở phần E.
- **Bảng `breakdown`:** cột `dropped` là phần block bị bỏ, kể cả phần còn trống của block hiện tại. Mỗi dòng cộng đủ năm phần thì ra đúng usage. Cột `4096` và `own` đếm block 4096 byte và block riêng. Cột `by_nd` đếm block 4096 byte do node mở, kể cả block của head.
- **`--own-block-replaces`** sai ngay ở `B add=1`: 12339 thay vì 8235. Nếu block riêng của entry thành block hiện tại, node kế không vừa phần còn lại và phải mở thêm block 4096 byte.
- **`--no-align`** khớp phần A, B, C, vì ở đó không có đệm. Nó sai ở phần D với value 10 byte: 76292 entry thay vì 71119.
- **`--no-ptr-overhead`** sai ở mọi số, từ 4096 thay vì 4104 ở phần A.

Mỗi quy tắc vì vậy đều cần: bỏ một quy tắc là có số không khớp.

### 5.4. Phần lãng phí theo cỡ value

Phần D chèn key 16 byte với value cố định, cho tới khi lần kiểm "còn chỗ" trước `Add` sai ở giới hạn mặc định 4194304 byte. Byte người dùng là $n \cdot (16 + v)$, với $n$ là số entry và $v$ là cỡ value. Số entry và tỉ lệ usage trên byte người dùng như sau:

<div align="center">

| Value (byte) | Cỡ entry (byte) | Số entry | Usage (byte) | Byte người dùng | Usage / byte người dùng |
|---:|---:|---:|---:|---:|---:|
| 10 | 36 | 71119 | 4198392 | 1849094 | 2.271 |
| 100 | 126 | 28221 | 4198392 | 3273636 | 1.282 |
| 990 | 1017 | 3067 | 4198392 | 3085402 | 1.361 |
| 1000 | 1027 | 3981 | 4195260 | 4044696 | 1.037 |
| 4096 | 4123 | 1011 | 4196961 | 4157232 | 1.010 |

</div>

Usage tách theo bảng `breakdown` của mô hình ở mục 5.3, đơn vị byte:

<div align="center">

| Value (byte) | Entry | Node | Đệm | Phần bỏ | 8 byte mỗi block |
|---:|---:|---:|---:|---:|---:|
| 10 | 2560284 | 1328416 | 283156 | 18352 | 8184 |
| 100 | 3555846 | 527848 | 55940 | 50574 | 8184 |
| 990 | 3119139 | 57176 | 21469 | 992424 | 8184 |
| 1000 | 4088487 | 74224 | 1125 | 776 | 30648 |
| 4096 | 4168353 | 18808 | 0 | 1672 | 8128 |

</div>

Mỗi dòng có một nguồn lãng phí chính:

- **Value 10, 100 và 990:** entry không quá 1024 byte, nên arena chỉ mở block 4096 byte và usage là bội của 4104. 1022 block cho 4194288 byte, vẫn còn chỗ. Lần vượt xảy ra khi một `Add` mở block thứ 1023, nên cả ba dừng ở cùng usage 4198392.
- **Value 10, tỉ lệ 2.271:** mỗi entry có 26 byte người dùng nhưng tốn 36 byte entry và trung bình 18.677 byte node. Entry 36 byte để `alloc_ptr_` lệch 4 so với bội của 8, nên node theo sau mất 4 byte đệm. 70789 trên 71119 node có đệm này, chỉ các node mở block mới là không có.
- **Value 990, tỉ lệ 1.361:** entry 1017 byte. Sau ba entry, ba node cao 1 và ba lần đệm 7 byte, block còn 976 byte, không đủ cho entry thứ tư. Entry thứ tư vì vậy mở block mới và phần đuôi bị bỏ. Phần bỏ trung bình 970.1 byte mỗi block, chiếm 23.6% usage.
- **Value 1000, tỉ lệ 1.037:** entry 1027 byte lớn hơn 1024, nên có block riêng 1027 byte khi không vừa block hiện tại, và usage cộng 1035. Block 4096 byte chỉ do node mở, và 225 entry vừa phần còn lại của các block đó. Phần bỏ chỉ còn 776 byte.
- **Value 4096, tỉ lệ 1.010:** mọi entry có block riêng. Node chỉ chiếm 5 block 4096 byte, kể cả block của head.

> **Thêm 10 byte vào value có thể làm memtable chứa nhiều entry hơn.** Value 990 byte cho 3067 entry, value 1000 byte cho 3981 entry, gấp 1.298 lần. Entry ngay dưới ngưỡng 1024 byte phải chia nhau block 4096 byte và bỏ phí phần đuôi. Entry trên ngưỡng có block riêng vừa khít.

Số ở các ý trên lấy từ khối tính ở mục 5.2 và lệnh dưới đây:

```bash
python3 -c 'print("free after 3 entries:", 4096 - 3 * (1017 + 7 + 16)); print("dropped per block: %.1f" % (992424 / 1023)); print("dropped / usage: %.3f" % (992424 / 4198392)); print("entries v=1000 / v=990: %.3f" % (3981 / 3067))'
# -> free after 3 entries: 976
# -> dropped per block: 970.1
# -> dropped / usage: 0.236
# -> entries v=1000 / v=990: 1.298
```

## 6. Đọc và ghi đồng thời

Comment đầu `db/skiplist.h` đặt quy tắc cho mọi thread dùng skip list ([dòng 8-26](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L8-L26)):

```cpp
// Thread safety
// -------------
//
// Writes require external synchronization, most likely a mutex.
// Reads require a guarantee that the SkipList will not be destroyed
// while the read is in progress.  Apart from that, reads progress
// without any internal locking or synchronization.
//
// Invariants:
//
// (1) Allocated nodes are never deleted until the SkipList is
// destroyed.  This is trivially guaranteed by the code since we
// never delete any skip list nodes.
//
// (2) The contents of a Node except for the next/prev pointers are
// immutable after the Node has been linked into the SkipList.
// Only Insert() modifies the list, and it is careful to initialize
// a node and use release-stores to publish the nodes in one or
// more lists.
```

Ba điều kiện cần giữ:

1. Tại mỗi thời điểm chỉ một thread gọi `Insert`. Người dùng skip list phải tự lo việc này.
2. Skip list không bị huỷ khi còn reader. Memtable lo việc này bằng đếm tham chiếu (mục 8.1).
3. Node được khởi tạo xong trước khi được nối vào list, và được nối bằng store release (bất biến (2) của comment). Bất biến (1) của comment, không bao giờ xoá node, bảo đảm node mà reader đang đứng không bị giải phóng.

Mục 6.1 chỉ ra LevelDB giữ điều kiện 1 thế nào. Mục 6.2 và 6.3 giải thích điều kiện 3, mục 6.4 cho thấy chuyện gì xảy ra khi bỏ điều kiện 1.

### 6.1. Một writer và nhiều reader

`DBImpl::Write` không giữ mutex của database khi chèn memtable. Mỗi lời gọi xếp một `Writer` vào hàng đợi `writers_` khi giữ mutex, rồi chờ tới khi nó đứng đầu hàng ([`db/db_impl.cc` dòng 1206-1213](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1206-L1213)). Writer đứng đầu gom batch của các writer phía sau, thả mutex, ghi log, rồi chèn vào `mem_` ([dòng 1224-1241](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1224-L1241)). Comment ở đó viết: "We can release the lock during this phase since &w is currently responsible for logging and protects against concurrent loggers and concurrent writes into mem_". Các writer khác vẫn nằm trong hàng đợi, chờ trên condition variable, nên chỉ một thread chèn memtable tại mỗi thời điểm. Cơ chế hàng đợi và gom batch viết ở [lsm.md mục 3.1](../../lsm/lsm.md#31-hàng-đợi-writer-và-group-commit).

`DBImpl::Get` cũng không giữ mutex khi đọc memtable ([dòng 1115-1160](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1115-L1160)). Nó giữ mutex chỉ để lấy `mem_`, `imm_`, version hiện tại và gọi `Ref()` trên cả ba (dòng 1127-1132). Sau đó nó thả mutex (dòng 1139) rồi mới gọi `mem->Get` và `imm->Get` (dòng 1142-1144). Phần đọc này chạy song song với writer đứng đầu đang chèn vào cùng `mem_`. Iterator của database cũng vậy: nó giữ tham chiếu tới memtable và đọc không lock (mục 8.1).

Reader vì vậy có thể đi qua entry của batch đang chèn: skip list không biết batch là gì. `Get` và iterator bỏ qua các entry đó nhờ sequence. Writer lấy `LastSequence()` và gán sequence cho batch khi còn giữ mutex ([dòng 1217-1222](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1217-L1222)). `Get` lấy snapshot cũng khi giữ mutex ([dòng 1118-1125](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1118-L1125)), iterator cũng vậy ([dòng 1080-1081](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1080-L1081)). `SetLastSequence` chỉ chạy sau khi `InsertInto` xong ([dòng 1239-1251](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1239-L1251)). Lần đọc bắt đầu trong lúc chèn vì vậy có snapshot nhỏ hơn sequence của mọi entry trong batch. `Get` bỏ qua các entry đó nhờ lookup key (mục 7.1), còn iterator của database bỏ qua entry có sequence lớn hơn snapshot ([`db/db_iter.cc` dòng 183](https://github.com/google/leveldb/blob/1.23/db/db_iter.cc#L183)). Batch chỉ hiện ra, và hiện ra trọn vẹn, với lần đọc bắt đầu sau `SetLastSequence` ([lsm.md mục 3.1](../../lsm/lsm.md#31-hàng-đợi-writer-và-group-commit)). Ca `('b', 1)` của lab mục 7.2 cho thấy lần đọc ở sequence cũ không thấy entry mới hơn.

Arena không có lock nào. Câu hỏi trong comment TODO ở mục 5 có câu trả lời ở đây: `alloc_ptr_`, `alloc_bytes_remaining_` và `blocks_` chỉ được đụng trong `Add`, tức chỉ từ writer đang chèn. Reader chỉ đọc entry và node đã cấp xong, không gọi hàm nào của arena. `rnd_` của skip list cũng vậy: comment ghi "Read/written only by Insert()" ([`db/skiplist.h` dòng 140-141](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L140-L141)).

### 6.2. Công bố node bằng release và acquire

`Node` đọc ghi con trỏ `next_` qua bốn hàm ([`db/skiplist.h` dòng 153-174](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L153-L174)):

```cpp
  Node* Next(int n) {
    assert(n >= 0);
    // Use an 'acquire load' so that we observe a fully initialized
    // version of the returned Node.
    return next_[n].load(std::memory_order_acquire);
  }
  void SetNext(int n, Node* x) {
    assert(n >= 0);
    // Use a 'release store' so that anybody who reads through this
    // pointer observes a fully initialized version of the inserted node.
    next_[n].store(x, std::memory_order_release);
  }

  // No-barrier variants that can be safely used in a few locations.
  Node* NoBarrier_Next(int n) {
    assert(n >= 0);
    return next_[n].load(std::memory_order_relaxed);
  }
  void NoBarrier_SetNext(int n, Node* x) {
    assert(n >= 0);
    next_[n].store(x, std::memory_order_relaxed);
  }
```

Với một `Add` của memtable, writer ghi theo thứ tự sau ([`db/skiplist.h` dòng 361-367](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L361-L367)):

1. `Add` ghi năm trường của entry vào arena (mục 3).
2. `NewNode` cấp node và ghi `key`, tức con trỏ tới entry.
3. Vòng nối của `Insert` chạy `i` từ 0 lên. Vòng `i` ghi `next_[i]` của node mới bằng `NoBarrier_SetNext`, rồi `prev[i]->SetNext(i, x)` nối node vào level `i` bằng store release.
4. Ở vòng `i = 0`, node chưa nối vào đâu. Từ vòng `i = 1`, node đã có mặt ở level 0 tới `i - 1`, nên reader có thể đã tới nó trong lúc writer còn ghi `next_[i]`.

Reader đi qua list bằng `Next`, tức load acquire. Khi load acquire đọc được giá trị do store release ghi, store đó synchronizes-with load. Khi đó mọi lần ghi trước store, kể cả ghi thường, happens-before mọi lần đọc sau load ([cppreference, mục "Release-Acquire ordering"](https://en.cppreference.com/w/cpp/atomic/memory_order#Release-Acquire_ordering)). Reader thấy con trỏ ở level `i` tới node mới thì cũng thấy đủ byte entry, `key` và `next_[0..i]` của node đó, tức `next_` của các level đã nối. Quan hệ happens-before và cặp release/acquire viết ở [memory-order.md mục 3.2](../../../../multithread/memory-order/memory-order.md#32-happens-before), [release.md mục 2](../../../../multithread/memory-order/types/release/release.md#2-bảo-đảm) và [acquire.md mục 2](../../../../multithread/memory-order/types/acquire/acquire.md#2-bảo-đảm).

Lần ghi `next_[i]` bằng store `relaxed` vào node đã hiện ở các level dưới vẫn an toàn nhờ một quy tắc của lần tìm. Reader chỉ đọc `x->next_[j]` khi đang đứng ở `x` trên level `j`. Muốn vậy, nó phải tới `x` qua một con trỏ ở level `j` trở lên: đi ngang ở level `j`, hay đi ngang ở level cao hơn rồi xuống tại `x`. Nối từ level 0 lên thì con trỏ level `i` tới `x` chỉ được store release sau khi `next_[0..i]` của `x` đã ghi. Vì vậy `Insert` phải nối từ level 0 lên. Nối từ trên xuống thì reader có thể tới `x` ở level cao, xuống level dưới tại `x`, và đọc `next_[0]` chưa ghi.

Chương trình dưới đây dựng lại các bước của `Insert` bằng tay, trên list key 10 tới 80 của lab mục 4.4, và dừng sau đúng một vòng nối của node 55 cao 2. Bản `bottom-up` làm vòng `i = 0` như LevelDB, với `next_[1]` của 55 đặt `0x1` cho phần chưa ghi. Bản `top-down` nối level 1 trước, với `next_[0]` của 55 đặt `nullptr` cho phần chưa ghi. Mỗi bản in các level, từng bước của lần tìm 60, và kết quả `Seek` của iterator thật cho 6 key. Chương trình chạy một thread nên không có race: nó chỉ dựng lại trạng thái mà reader có thể gặp giữa hai vòng nối.

<details>
<summary>Code</summary>

```cpp
// What a reader sees halfway through Insert(55) on the list 10, 20, ..., 80
// of insert.cpp, when node 55 (height 2) is linked bottom-up as LevelDB 1.23
// does (db/skiplist.h:361-367) or top-down. One thread, no race: the program
// stops after the first level is linked and searches the list. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include order.cpp leveldb-1.23/build/libleveldb.a -o order && ./order
#include <cstdint>
#include <cstdio>
#include <string>

// Expose SkipList private members (head_, NewNode, FindGreaterOrEqual).
#define private public
#include "db/skiplist.h"
#undef private

struct cmp {
  int operator()(const uint64_t& a, const uint64_t& b) const {
    if (a < b) return -1;
    if (a > b) return +1;
    return 0;
  }
};

using skip_list = leveldb::SkipList<uint64_t, cmp>;
using skip_node = skip_list::Node;

static std::string name(const skip_list& l, skip_node* n) {
  if (n == nullptr) return "null";
  if (n == l.head_) return "head";
  return std::to_string(n->key);
}

static void rows(const skip_list& l) {
  for (int i = l.GetMaxHeight() - 1; i >= 0; i--) {
    printf("  level %d: head", i);
    for (skip_node* x = l.head_->Next(i); x != nullptr; x = x->Next(i)) {
      printf(" -> %lu", (unsigned long)x->key);
    }
    printf(" -> null\n");
  }
}

// The FindGreaterOrEqual loop (db/skiplist.h:261-281), one line per step.
static void trace(const skip_list& l, uint64_t key) {
  printf("-- FindGreaterOrEqual(%lu)\n", (unsigned long)key);
  skip_node* x = l.head_;
  int level = l.GetMaxHeight() - 1;
  while (true) {
    skip_node* next = x->Next(level);
    printf("  level %d: at %s, next %s", level, name(l, x).c_str(),
           name(l, next).c_str());
    if (next != nullptr && next->key < key) {
      printf(" < %lu: move right\n", (unsigned long)key);
      x = next;
      continue;
    }
    if (next != nullptr) printf(" >= %lu", (unsigned long)key);
    printf(": %s\n", level == 0 ? "stop" : "go down");
    if (level == 0) return;
    level--;
  }
}

static void seeks(const skip_list& l) {
  skip_list::Iterator it(&l);
  for (uint64_t k : {10, 50, 55, 60, 70, 80}) {
    it.Seek(k);
    printf("  Seek(%lu) -> %s\n", (unsigned long)k,
           it.Valid() ? std::to_string(it.key()).c_str() : "end");
  }
}

int main() {
  for (int top_down = 0; top_down < 2; top_down++) {
    leveldb::Arena arena;
    skip_list list(cmp(), &arena);
    for (uint64_t k = 10; k <= 80; k += 10) list.Insert(k);
    skip_node* prev[skip_list::kMaxHeight];
    list.FindGreaterOrEqual(55, prev);
    skip_node* x = list.NewNode(55, 2);
    if (!top_down) {
      // Round i = 0 of Insert's loop. next_[1] is not written yet: 0x1 is a
      // poison value, a reader that loads it crashes on the next key read.
      x->NoBarrier_SetNext(1, reinterpret_cast<skip_node*>(0x1));
      x->NoBarrier_SetNext(0, prev[0]->NoBarrier_Next(0));
      prev[0]->SetNext(0, x);
      printf("== bottom-up, level 0 linked, next_[1] of 55 = 0x1 (unwritten)\n");
    } else {
      // First round of the reversed loop. next_[0] is not written yet: null
      // stands for the unwritten value so the run is reproducible.
      x->NoBarrier_SetNext(0, nullptr);
      x->NoBarrier_SetNext(1, prev[1]->NoBarrier_Next(1));
      prev[1]->SetNext(1, x);
      printf("== top-down, level 1 linked, next_[0] of 55 = null (unwritten)\n");
    }
    rows(list);
    trace(list, 60);
    seeks(list);
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include order.cpp leveldb-1.23/build/libleveldb.a -o order && ./order
# -> == bottom-up, level 0 linked, next_[1] of 55 = 0x1 (unwritten)
# ->   level 1: head -> 10 -> null
# ->   level 0: head -> 10 -> 20 -> 30 -> 40 -> 50 -> 55 -> 60 -> 70 -> 80 -> null
# -> -- FindGreaterOrEqual(60)
# ->   level 1: at head, next 10 < 60: move right
# ->   level 1: at 10, next null: go down
# ->   level 0: at 10, next 20 < 60: move right
# ->   level 0: at 20, next 30 < 60: move right
# ->   level 0: at 30, next 40 < 60: move right
# ->   level 0: at 40, next 50 < 60: move right
# ->   level 0: at 50, next 55 < 60: move right
# ->   level 0: at 55, next 60 >= 60: stop
# ->   Seek(10) -> 10
# ->   Seek(50) -> 50
# ->   Seek(55) -> 55
# ->   Seek(60) -> 60
# ->   Seek(70) -> 70
# ->   Seek(80) -> 80
# -> == top-down, level 1 linked, next_[0] of 55 = null (unwritten)
# ->   level 1: head -> 10 -> 55 -> null
# ->   level 0: head -> 10 -> 20 -> 30 -> 40 -> 50 -> 60 -> 70 -> 80 -> null
# -> -- FindGreaterOrEqual(60)
# ->   level 1: at head, next 10 < 60: move right
# ->   level 1: at 10, next 55 < 60: move right
# ->   level 1: at 55, next null: go down
# ->   level 0: at 55, next null: stop
# ->   Seek(10) -> 10
# ->   Seek(50) -> 50
# ->   Seek(55) -> 60
# ->   Seek(60) -> end
# ->   Seek(70) -> end
# ->   Seek(80) -> end
```

</details>

Đọc output:

- **`bottom-up`:** 55 đã có ở level 0 nhưng chưa có ở level 1. Lần tìm 60 xuống level 0 ở node 10, đi qua 55 và dừng ở 60. Mọi `Seek` đều đúng. Chương trình không crash, nên `next_[1] = 0x1` của 55 không bị đọc: reader chỉ tới 55 qua con trỏ level 0.
- **`top-down`:** 55 đã có ở level 1 nhưng chưa có ở level 0. Lần tìm 60 đi ở level 1 qua 10 rồi 55, xuống level 0 ngay tại 55 và đọc `next_[0]` chưa ghi. Null được coi là lớn hơn mọi key, nên lần tìm dừng và trả null: `Seek(60)`, `Seek(70)` và `Seek(80)` ra `end` dù ba key này có trong list từ trước. `Seek(55) -> 60` thì không sai, vì 55 chưa có ở level 0, như chưa được chèn.

`nullptr` ở bản `top-down` chỉ đứng cho giá trị chưa ghi, để output tái hiện được. Trong `Insert` thật, constructor của node chỉ ghi `key`, và block arena cấp bằng `new char[]` không được khởi tạo ([`db/skiplist.h` dòng 182-187](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L182-L187), [`util/arena.cc` dòng 59](https://github.com/google/leveldb/blob/1.23/util/arena.cc#L59)). `next_[0]` chưa ghi vì vậy chứa giá trị bất kỳ còn trong vùng nhớ đó, và reader có thể đi tới một địa chỉ rác rồi crash. Ý này suy ra từ source, lab không chạy ca đó.

Thiếu một nửa của cặp release/acquire thì lần ghi `key` của writer và lần đọc `key` của reader không có happens-before. Đó là data race, và theo C++ chương trình có hành vi không xác định (undefined behavior) ([cppreference, mục "Data races"](https://en.cppreference.com/w/cpp/language/multithread#Data_races), [memory-order.md mục 3.3](../../../../multithread/memory-order/memory-order.md#33-data-race)). Chương trình dưới đây kiểm điều đó bằng ThreadSanitizer (TSan), bộ phát hiện data race bật bằng cờ `-fsanitize=thread` của GCC ([GCC 11.4 manual, mục 3.12](https://gcc.gnu.org/onlinedocs/gcc-11.4.0/gcc/Instrumentation-Options.html)). Một writer chèn 5000 key lẻ theo lô 250 key, trong lúc ba reader quét và tìm không lock. Sau mỗi lô, writer chờ mỗi reader xong thêm một vòng, nên mỗi reader xong ít nhất một vòng sau mỗi lô. Reader đếm số lần kiểm (`checks`) và số lần sai (`bad`): key phải tăng ngặt, `Seek(t)` phải trả key không nhỏ hơn `t`, `Contains` với key chẵn phải ra `false`. Reader còn đếm `partial`, số vòng quét thấy list chưa đủ 5000 node. Có ba bản của `db/skiplist.h`:

- **A:** bản gốc.
- **B:** dòng 163 đổi store release của `SetNext` thành `relaxed`.
- **C:** dòng 157 đổi load acquire của `Next` thành `relaxed`.

Script đầu tạo bản B và C của `db/skiplist.h` bằng `sed` và in diff của mỗi bản với bản gốc. Script chạy lặp chạy mỗi bản 5 lần và tóm tắt từng lần chạy. Script thống kê report đếm chỗ đọc và chỗ ghi trong mọi report của B và C, còn script trích report in report đầu tiên của lần chạy 1. Script tìm report atomic lấy từ lần chạy 1 của B một report có phía đọc là load atomic `next_`. Script đọc cờ TSan in mô tả và giá trị của bốn cờ TSan.

Mọi lần chạy đi qua `setarch -R`, lệnh tắt ASLR cho riêng process được chạy, vì khi ASLR bật TSan của GCC 11.4 dừng ngay với `FATAL: ThreadSanitizer: unexpected memory mapping`. Theo [issue 1716 của google/sanitizers](https://github.com/google/sanitizers/issues/1716#issuecomment-1902785983), lỗi này xảy ra khi kernel đặt số bit ngẫu nhiên của ASLR (`vm.mmap_rnd_bits`) cao hơn mức TSan chịu được. Máy đo không đọc được `vm.mmap_rnd_bits` khi không có root, nên giải thích này theo issue và chỉ được kiểm gián tiếp: `setarch -R` làm lỗi biến mất.

<details>
<summary>Code (race.cpp)</summary>

```cpp
// One writer inserts K keys into a leveldb::SkipList while three readers
// scan and search it without any lock. Readers count their checks and the
// checks that failed. The writer inserts in batches of `batch` keys and then
// waits until every reader finished one more round, so each reader ends a
// round after every batch. The round counters are relaxed atomics: they
// create no happens-before edge between writer and readers.
// Build with ThreadSanitizer (variant B/C: add -I relaxed_store or
// -I relaxed_load first) and run without ASLR:
//   g++ -std=c++17 -O1 -g -fsanitize=thread -pthread -I leveldb-1.23 \
//     -I leveldb-1.23/include -I leveldb-1.23/build/include \
//     ./race.cpp leveldb-1.23/util/arena.cc -o race_a && setarch -R ./race_a
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <random>
#include <thread>
#include <vector>

#include "db/skiplist.h"
#include "util/arena.h"

struct cmp {
  int operator()(const uint64_t& a, const uint64_t& b) const {
    if (a < b) return -1;
    if (a > b) return 1;
    return 0;
  }
};

using skip_list = leveldb::SkipList<uint64_t, cmp>;

constexpr int K = 5000;
constexpr int readers = 3;
constexpr int batch = 250;

std::atomic<bool> done{false};
std::atomic<uint64_t> rounds[readers];

struct stats {
  uint64_t scans = 0;
  uint64_t partial = 0;
  uint64_t checks = 0;
  uint64_t bad = 0;
};

// Only odd keys are inserted, so an even key must never be found.
void reader(const skip_list* list, int id, stats* st) {
  std::mt19937_64 rng(1000 + id);
  uint64_t last_count = 0;
  while (!done.load(std::memory_order_acquire)) {
    skip_list::Iterator it(list);
    uint64_t count = 0;
    uint64_t prev = 0;
    for (it.SeekToFirst(); it.Valid(); it.Next()) {
      uint64_t k = it.key();
      st->checks++;
      if (count > 0 && k <= prev) st->bad++;
      prev = k;
      count++;
    }
    st->checks++;
    if (count < last_count) st->bad++;
    last_count = count;
    st->scans++;
    if (count > 0 && count < K) st->partial++;
    for (int i = 0; i < 100; i++) {
      uint64_t t = rng() % (2 * K + 2);
      it.Seek(t);
      st->checks++;
      if (it.Valid() && it.key() < t) st->bad++;
      st->checks++;
      if (list->Contains(2 * (t / 2))) st->bad++;
    }
    rounds[id].store(st->scans, std::memory_order_relaxed);
  }
}

int main() {
  leveldb::Arena arena;
  skip_list list(cmp(), &arena);

  std::vector<uint64_t> keys(K);
  for (int i = 0; i < K; i++) keys[i] = 2 * i + 1;
  std::shuffle(keys.begin(), keys.end(), std::mt19937_64(301));

  stats st[readers];
  std::vector<std::thread> rs;
  for (int i = 0; i < readers; i++) rs.emplace_back(reader, &list, i, &st[i]);
  std::thread w([&] {
    for (int b = 0; b < K; b += batch) {
      for (int i = b; i < b + batch; i++) list.Insert(keys[i]);
      uint64_t seen[readers];
      for (int r = 0; r < readers; r++)
        seen[r] = rounds[r].load(std::memory_order_relaxed);
      for (int r = 0; r < readers; r++)
        while (rounds[r].load(std::memory_order_relaxed) <= seen[r])
          std::this_thread::yield();
    }
    done.store(true, std::memory_order_release);
  });
  w.join();
  for (auto& t : rs) t.join();

  uint64_t n = 0;
  skip_list::Iterator it(&list);
  for (it.SeekToFirst(); it.Valid(); it.Next()) n++;
  for (int i = 0; i < readers; i++) {
    std::printf("reader %d: scans=%llu partial=%llu checks=%llu bad=%llu\n",
                i, (unsigned long long)st[i].scans,
                (unsigned long long)st[i].partial,
                (unsigned long long)st[i].checks,
                (unsigned long long)st[i].bad);
  }
  std::printf("nodes at level 0: %llu of %d\n", (unsigned long long)n, K);
  return 0;
}
```

</details>

<details>
<summary>Code (mkvar.sh)</summary>

```bash
# mkvar.sh: variants B and C of db/skiplist.h, each with one memory order
# changed to relaxed (B: the store at line 163, C: the load at line 157),
# and the diff of each against the original. Run: bash mkvar.sh
mkdir -p relaxed_store/db relaxed_load/db
sed '163s/memory_order_release/memory_order_relaxed/' leveldb-1.23/db/skiplist.h > relaxed_store/db/skiplist.h
sed '157s/memory_order_acquire/memory_order_relaxed/' leveldb-1.23/db/skiplist.h > relaxed_load/db/skiplist.h
diff -U0 leveldb-1.23/db/skiplist.h relaxed_store/db/skiplist.h | sed -E 's/\t.*//'
diff -U0 leveldb-1.23/db/skiplist.h relaxed_load/db/skiplist.h | sed -E 's/\t.*//'
```

</details>

<details>
<summary>Code (race_runs.sh)</summary>

```bash
# race_runs.sh: run race_a, race_b and race_c 5 times each with ASLR off
# (setarch -R); one line per run with the exit code, the TSan warning count
# and the counters the program prints.
# Run: bash race_runs.sh > race_runs.out 2>&1
for v in a b c; do
  for i in 1 2 3 4 5; do
    TSAN_OPTIONS=history_size=7 setarch -R ./race_$v > run_$v$i.txt 2>&1
    e=$?
    echo "$v run $i: exit=$e warnings=$(grep -c '^WARNING: ThreadSanitizer: data race' run_$v$i.txt)" \
      "[$(grep -o 'reported [0-9]* warnings' run_$v$i.txt)]" \
      "partial=$(grep -o 'partial=[0-9]*' run_$v$i.txt | cut -d= -f2 | paste -sd,)" \
      "checks=$(grep -o 'checks=[0-9]*' run_$v$i.txt | cut -d= -f2 | paste -sd,)" \
      "bad=$(grep -o 'bad=[0-9]*' run_$v$i.txt | cut -d= -f2 | paste -sd,)" \
      "$(grep -o 'nodes at level 0: .*' run_$v$i.txt)"
  done
done
```

</details>

<details>
<summary>Code (race_kinds.sh)</summary>

```bash
# race_kinds.sh: for variants B and C over their 5 runs, count the reports
# by read side (SUMMARY line) and by the first project frame of the
# previous write. Run: bash race_kinds.sh > race_kinds.out 2>&1
for v in b c; do
  echo "variant $v, 5 runs, read side (SUMMARY):"
  grep -h '^SUMMARY' run_$v[1-5].txt | sed -E 's/^SUMMARY: ThreadSanitizer: data race //; s/ in .*//' | sort | uniq -c
  echo "variant $v, 5 runs, previous write side (first frame in project code):"
  awk '/^  Previous write/ {p=1; next} p && (/skiplist.h|arena.cc/ || /failed to restore/) {print; p=0}' run_$v[1-5].txt \
    | sed -E 's/^ +//; s/ \(race_[a-z]\+0x[0-9a-f]+\)//; s/leveldb::SkipList<unsigned long, cmp>/SkipList/g' | sort | uniq -c
done
```

</details>

<details>
<summary>Code (race_first.sh)</summary>

```bash
# race_first.sh: the first report of run 1 of variants B and C, frames #0-#4
# of each side, addresses and pid masked. Run: bash race_first.sh
for v in b c; do
  echo "variant $v, run 1, first report:"
  awk '/^WARNING/ {n++} n==1 && /^  Location/ {exit} n==1' run_${v}1.txt \
    | grep -E '^WARNING|^  [A-Z]|^    #[0-4] ' \
    | sed -E 's/0x[0-9a-f]+/0x?/g; s/pid=[0-9]+/pid=?/; s/ \(race_[a-z]\+0x\?\)//; s/leveldb::SkipList<unsigned long, cmp>/SkipList/g; s/\(unsigned long const&, unsigned long const&\)/(...)/'
done
```

</details>

<details>
<summary>Code (race_atomic.sh)</summary>

```bash
# race_atomic.sh: from run 1 of variant B, the first report whose read side
# is the atomic load at atomic_base.h:820 and whose previous write is
# operator new, frames #0-#5. Run: bash race_atomic.sh
awk 'BEGIN {RS="==================\n"} /SUMMARY.*atomic_base.h:820/ && /Previous write[^\n]*\n[^\n]*operator new/ {print; exit}' run_b1.txt \
  | awk '/^  Location/ {exit} 1' \
  | grep -E '^WARNING|^  [A-Z]|^    #[0-5] ' \
  | sed -E 's/0x[0-9a-f]+/0x?/g; s/pid=[0-9]+/pid=?/; s/ \((race_[a-z]|libtsan\.so\.0)\+0x\?\)//; s/leveldb::SkipList<unsigned long, cmp>/SkipList/g'
```

</details>

<details>
<summary>Code (flags.sh)</summary>

```bash
# flags.sh: help text and current value of four TSan flags, from
# TSAN_OPTIONS=help=1. Run: bash flags.sh
TSAN_OPTIONS=help=1 setarch -R ./race_a 2>&1 | grep -A1 -E '^\s*(suppress_equal_stacks|suppress_equal_addresses|report_atomic_races|exitcode)$' | grep -v '^--' | sed -E 's/^\s+//'
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkvar.sh
# -> --- leveldb-1.23/db/skiplist.h
# -> +++ relaxed_store/db/skiplist.h
# -> @@ -163 +163 @@
# -> -    next_[n].store(x, std::memory_order_release);
# -> +    next_[n].store(x, std::memory_order_relaxed);
# -> --- leveldb-1.23/db/skiplist.h
# -> +++ relaxed_load/db/skiplist.h
# -> @@ -157 +157 @@
# -> -    return next_[n].load(std::memory_order_acquire);
# -> +    return next_[n].load(std::memory_order_relaxed);
B='g++ -std=c++17 -O1 -g -fsanitize=thread -pthread'
I='-I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include'
$B $I ./race.cpp leveldb-1.23/util/arena.cc -o race_a
$B -I relaxed_store $I ./race.cpp leveldb-1.23/util/arena.cc -o race_b
$B -I relaxed_load $I ./race.cpp leveldb-1.23/util/arena.cc -o race_c
bash race_runs.sh > race_runs.out 2>&1
cat race_runs.out
# -> a run 1: exit=0 warnings=0 [] partial=41,28,47 checks=124229,81130,130995 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> a run 2: exit=0 warnings=0 [] partial=49,62,59 checks=128157,174538,166518 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> a run 3: exit=0 warnings=0 [] partial=52,47,87 checks=139598,116529,196503 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> a run 4: exit=0 warnings=0 [] partial=65,77,45 checks=179248,192962,107218 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> a run 5: exit=0 warnings=0 [] partial=34,68,39 checks=86887,158261,99258 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> b run 1: exit=66 warnings=11 [reported 11 warnings] partial=21,19,23 checks=75013,69425,70226 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> b run 2: exit=66 warnings=12 [reported 12 warnings] partial=19,21,21 checks=71578,69272,67424 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> b run 3: exit=66 warnings=12 [reported 12 warnings] partial=24,19,22 checks=82872,68124,67020 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> b run 4: exit=66 warnings=11 [reported 11 warnings] partial=19,24,21 checks=74857,76218,69285 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> b run 5: exit=66 warnings=11 [reported 11 warnings] partial=21,24,19 checks=78838,74239,65006 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> c run 1: exit=66 warnings=11 [reported 11 warnings] partial=21,19,23 checks=77605,68201,71967 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> c run 2: exit=66 warnings=10 [reported 10 warnings] partial=20,23,19 checks=69949,69955,63772 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> c run 3: exit=66 warnings=10 [reported 10 warnings] partial=21,25,20 checks=71436,72810,66486 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> c run 4: exit=66 warnings=10 [reported 10 warnings] partial=21,24,19 checks=75274,75999,67653 bad=0,0,0 nodes at level 0: 5000 of 5000
# -> c run 5: exit=66 warnings=11 [reported 11 warnings] partial=20,21,20 checks=75153,69616,68106 bad=0,0,0 nodes at level 0: 5000 of 5000
bash race_kinds.sh > race_kinds.out 2>&1
cat race_kinds.out
# -> variant b, 5 runs, read side (SUMMARY):
# ->      20 race.cpp:25
# ->      17 race.cpp:56
# ->      20 /usr/include/c++/11/bits/atomic_base.h:820
# -> variant b, 5 runs, previous write side (first frame in project code):
# ->      17 #0 SkipList::Node::Node(unsigned long const&) relaxed_store/db/skiplist.h:147
# ->      35 #1 leveldb::Arena::AllocateNewBlock(unsigned long) leveldb-1.23/util/arena.cc:59
# ->       5 [failed to restore the stack]
# -> variant c, 5 runs, read side (SUMMARY):
# ->      16 race.cpp:25
# ->      15 race.cpp:56
# ->      21 /usr/include/c++/11/bits/atomic_base.h:820
# -> variant c, 5 runs, previous write side (first frame in project code):
# ->      20 #0 SkipList::Node::Node(unsigned long const&) relaxed_load/db/skiplist.h:147
# ->      26 #1 leveldb::Arena::AllocateNewBlock(unsigned long) leveldb-1.23/util/arena.cc:59
# ->       6 [failed to restore the stack]
bash race_first.sh
# -> variant b, run 1, first report:
# -> WARNING: ThreadSanitizer: data race (pid=?)
# ->   Read of size 8 at 0x? by thread T3:
# ->     #0 cmp::operator()(...) const race.cpp:25
# ->     #1 SkipList::KeyIsAfterNode(unsigned long const&, SkipList::Node*) const relaxed_store/db/skiplist.h:257
# ->     #2 SkipList::FindGreaterOrEqual(unsigned long const&, SkipList::Node**) const relaxed_store/db/skiplist.h:268
# ->     #3 SkipList::Iterator::Seek(unsigned long const&) relaxed_store/db/skiplist.h:225
# ->     #4 reader(SkipList const*, int, stats*) race.cpp:69
# ->   Previous write of size 8 at 0x? by thread T4:
# ->     #0 SkipList::Node::Node(unsigned long const&) relaxed_store/db/skiplist.h:147
# ->     #1 SkipList::NewNode(unsigned long const&, int) relaxed_store/db/skiplist.h:186
# ->     #2 SkipList::Insert(unsigned long const&) relaxed_store/db/skiplist.h:361
# ->     #3 operator() race.cpp:92
# ->     #4 __invoke_impl<void, main()::<lambda()> > /usr/include/c++/11/bits/invoke.h:61
# -> variant c, run 1, first report:
# -> WARNING: ThreadSanitizer: data race (pid=?)
# ->   Read of size 8 at 0x? by thread T3:
# ->     #0 cmp::operator()(...) const race.cpp:25
# ->     #1 SkipList::KeyIsAfterNode(unsigned long const&, SkipList::Node*) const relaxed_load/db/skiplist.h:257
# ->     #2 SkipList::FindGreaterOrEqual(unsigned long const&, SkipList::Node**) const relaxed_load/db/skiplist.h:268
# ->     #3 SkipList::Iterator::Seek(unsigned long const&) relaxed_load/db/skiplist.h:225
# ->     #4 reader(SkipList const*, int, stats*) race.cpp:69
# ->   Previous write of size 8 at 0x? by thread T4:
# ->     #0 SkipList::Node::Node(unsigned long const&) relaxed_load/db/skiplist.h:147
# ->     #1 SkipList::NewNode(unsigned long const&, int) relaxed_load/db/skiplist.h:186
# ->     #2 SkipList::Insert(unsigned long const&) relaxed_load/db/skiplist.h:361
# ->     #3 operator() race.cpp:92
# ->     #4 __invoke_impl<void, main()::<lambda()> > /usr/include/c++/11/bits/invoke.h:61
bash race_atomic.sh
# -> WARNING: ThreadSanitizer: data race (pid=?)
# ->   Atomic read of size 8 at 0x? by thread T3:
# ->     #0 __tsan_atomic64_load ../../../../src/libsanitizer/tsan/tsan_interface_atomic.cpp:539
# ->     #1 std::__atomic_base<SkipList::Node*>::load(std::memory_order) const /usr/include/c++/11/bits/atomic_base.h:820
# ->     #2 std::atomic<SkipList::Node*>::load(std::memory_order) const /usr/include/c++/11/atomic:578
# ->     #3 SkipList::Node::Next(int) relaxed_store/db/skiplist.h:157
# ->     #4 SkipList::FindGreaterOrEqual(unsigned long const&, SkipList::Node**) const relaxed_store/db/skiplist.h:267
# ->     #5 SkipList::Iterator::Seek(unsigned long const&) relaxed_store/db/skiplist.h:225
# ->   Previous write of size 8 at 0x? by thread T4:
# ->     #0 operator new[](unsigned long) ../../../../src/libsanitizer/tsan/tsan_new_delete.cpp:70
# ->     #1 leveldb::Arena::AllocateNewBlock(unsigned long) leveldb-1.23/util/arena.cc:59
# ->     #2 leveldb::Arena::AllocateFallback(unsigned long) leveldb-1.23/util/arena.cc:29
# ->     #3 leveldb::Arena::AllocateAligned(unsigned long) leveldb-1.23/util/arena.cc:52
# ->     #4 SkipList::NewNode(unsigned long const&, int) relaxed_store/db/skiplist.h:184
# ->     #5 SkipList::Insert(unsigned long const&) relaxed_store/db/skiplist.h:361
bash flags.sh
# -> suppress_equal_stacks
# -> - Suppress a race report if we've already output another race report with the same stack. (Current Value: true)
# -> suppress_equal_addresses
# -> - Suppress a race report if we've already output another race report on the same address. (Current Value: true)
# -> report_atomic_races
# -> - Report races between atomic and plain memory accesses. (Current Value: true)
# -> exitcode
# -> - Override the program exit status if the tool found an error (Current Value: 66)
```

</details>

Đọc output:

- **Hai lệnh `diff` đầu** cho thấy B và C chỉ khác bản gốc đúng một dòng. Report của B in đường dẫn `relaxed_store/`, của C in `relaxed_load/`, nên chương trình dùng đúng bản đã sửa.
- **A: 0 warning trong 5 lần chạy, mã thoát 0.** Cặp release/acquire tạo happens-before từ writer sang reader, và TSan theo dõi đúng quan hệ đó.
- **B: 11 tới 12 warning mỗi lần. C: 10 tới 11. Mã thoát 66**, là `exitcode` mặc định của TSan khi có lỗi. Ở B, load acquire đọc được store `relaxed`: không có synchronizes-with vì store không phải release. Ở C, load `relaxed` đọc store release: không có synchronizes-with vì load không phải acquire.
- **Report đầu tiên** của B và C có cùng cặp frame. Phía đọc là reader (T3) đọc `key` trong comparator, gọi từ `KeyIsAfterNode`, `FindGreaterOrEqual` và `Seek`. Phía ghi là writer (T4) ghi `key` trong constructor `Node::Node` (dòng 147), gọi từ `NewNode` và `Insert`.
- **Report trên `next_`** (script tìm report atomic): reader load atomic `next_` trong `Node::Next`, còn phía ghi là `operator new[]` khi arena cấp block. TSan coi block vừa cấp như vừa được thread cấp ghi vào. Nó vẫn báo dù `next_` là atomic, vì cờ `report_atomic_races` mặc định bật.
- **Số warning đổi giữa các lần chạy.** TSan bỏ report trùng stack (`suppress_equal_stacks`) hay trùng địa chỉ (`suppress_equal_addresses`) với một report đã in. Cả hai cờ mặc định bật, như script đọc cờ TSan in ra.
- **`bad=0` ở mọi reader của cả 15 lần chạy, và `nodes at level 0: 5000 of 5000`.** Trên x86-64, không reader nào của B hay C thấy key sai. CPU x86-64 không cho hai lần ghi hiện ra khác thứ tự ([memory-order.md mục 2.2](../../../../multithread/memory-order/memory-order.md#22-cpu-và-store-buffer)), và store release với store `relaxed` ra cùng một lệnh `mov` ([release.md mục 3](../../../../multithread/memory-order/types/release/release.md#3-mã-máy)). B và C sai theo mô hình bộ nhớ của C++: compiler được dời lần ghi `key` ra sau store con trỏ, còn ARM64 được cho hai lần ghi hiện ra khác thứ tự ([memory-order.md mục 2.2](../../../../multithread/memory-order/memory-order.md#22-cpu-và-store-buffer)). Lab này không chạy trên ARM64.
- **`partial` từ 19 trở lên ở mọi reader.** Giao thức chờ đủ để ra con số cỡ này: có 20 lô, và sau mỗi lô trong 19 lô đầu, mỗi reader xong thêm ít nhất một vòng trong lúc list chưa đủ 5000 node. Vì vậy `partial` không cho biết vòng đọc nào chạy chồng lên lần chèn nào. TSan cũng không cần hai truy cập chồng nhau về thời gian: nó ghi lại happens-before lúc chạy và báo hai truy cập không có quan hệ đó ([memory-order.md mục 3.2](../../../../multithread/memory-order/memory-order.md#32-happens-before)).

Các phép tính ở trên:

```bash
cat > calc_race.sh <<'EOF'
cat > calc_race.py <<'PY'
import re
runs = {}
for line in open("race_runs.out"):
    m = re.match(r"(\w) run \d+: exit=(\d+) warnings=(\d+) .* partial=([\d,]+) checks=([\d,]+) bad=([\d,]+)", line)
    v = m.group(1)
    runs.setdefault(v, []).append((int(m.group(3)), [int(x) for x in m.group(4).split(",")],
                                   [int(x) for x in m.group(5).split(",")], [int(x) for x in m.group(6).split(",")]))
kinds = {}
v = None
for line in open("race_kinds.out"):
    m = re.match(r"variant (\w), 5 runs, (read|previous)", line)
    if m:
        v, side = m.group(1), m.group(2)
        continue
    kinds.setdefault((v, side), []).append(int(line.split()[0]))
print("batches =", 5000 // 250)
for v in "abc":
    w = [r[0] for r in runs[v]]
    part = [p for r in runs[v] for p in r[1]]
    chk = [c for r in runs[v] for c in r[2]]
    bad = sum(b for r in runs[v] for b in r[3])
    print(v, "warnings per run", w, "sum", sum(w), "| partial min", min(part), "max", max(part),
          "| checks min", min(chk), "max", max(chk), "| bad total", bad)
for v in "bc":
    print(v, "read side sum", sum(kinds[(v, "read")]), "write side sum", sum(kinds[(v, "previous")]))
PY
python3 -I calc_race.py
EOF
bash calc_race.sh
# -> batches = 20
# -> a warnings per run [0, 0, 0, 0, 0] sum 0 | partial min 28 max 87 | checks min 81130 max 196503 | bad total 0
# -> b warnings per run [11, 12, 12, 11, 11] sum 57 | partial min 19 max 24 | checks min 65006 max 82872 | bad total 0
# -> c warnings per run [11, 10, 10, 10, 11] sum 52 | partial min 19 max 25 | checks min 63772 max 77605 | bad total 0
# -> b read side sum 57 write side sum 57
# -> c read side sum 52 write side sum 52
```

### 6.3. Thứ tự bộ nhớ của max_height_

`max_height_` là atomic nhưng cả hai phía đều dùng `relaxed`. Reader đọc nó qua `GetMaxHeight()` ([dòng 104-106](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L104-L106)), và comment ở khai báo nói thẳng: "Read racily by readers, but stale values are ok" ([dòng 136-138](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L136-L138)). `Insert` ghi nó bằng store `relaxed`, với lý do ghi ngay phía trên ([dòng 351-358](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L351-L358)):

```cpp
    // It is ok to mutate max_height_ without any synchronization
    // with concurrent readers.  A concurrent reader that observes
    // the new value of max_height_ will see either the old value of
    // new level pointers from head_ (nullptr), or a new value set in
    // the loop below.  In the former case the reader will
    // immediately drop to the next level since nullptr sorts after all
    // keys.  In the latter case the reader will use the new node.
    max_height_.store(height, std::memory_order_relaxed);
```

Có ba trường hợp, tuỳ reader thấy gì:

- **Reader thấy giá trị cũ.** Nó không dùng các level mới. Mọi node đều có mặt ở level 0, nên kết quả vẫn đúng, chỉ có thể đi nhiều bước hơn.
- **Reader thấy giá trị mới, và `head_->Next(level)` ở level mới vẫn là null.** Constructor đặt mọi con trỏ của head về `nullptr` ([dòng 331-333](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L331-L333)) trước khi có reader nào: reader chỉ lấy được memtable qua mutex của database, sau khi memtable đã dựng xong. Null được coi là lớn hơn mọi key, nên reader xuống level dưới mà không so (mục 4.3).
- **Reader thấy giá trị mới và node mới.** Con trỏ tới node mới do store release ở vòng nối ghi, nên reader đọc nó bằng load acquire và thấy node đã khởi tạo đủ (mục 6.2).

Cả ba trường hợp đều cho kết quả đúng. Không lần ghi nào khác cần được công bố qua `max_height_`, nên không cần release hay acquire. Hai truy cập atomic không bao giờ tạo data race, nên TSan không kiểm được lý luận này. Bản A ở mục 6.2 dùng nguyên store `relaxed` này và cho 0 warning, nhất quán với lý luận nhưng không chứng minh nó.

Lý luận trên chỉ xét reader đồng thời với một writer. `Insert` đọc `max_height_` ba lần: trong `FindGreaterOrEqual` ([dòng 265](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L265)), ở điều kiện `height > GetMaxHeight()` (dòng 347) và ở đầu vòng gán `prev[i] = head_` (dòng 348). Với một writer, chỉ chính nó đổi `max_height_`, nên ba lần đọc ra cùng một giá trị. Mục 6.4 cho thấy hai writer làm hỏng đúng chỗ này.

### 6.4. Chèn từ hai writer không lock

Chương trình dưới đây cho hai thread cùng gọi `Insert` trên một list, mỗi thread 200000 key: một thread key chẵn, một thread key lẻ, theo thứ tự xáo trộn. Đối số `nolock` bỏ mọi lock, `lock` thêm `std::mutex` quanh mỗi lần `Insert`. Sau khi hai thread xong, chương trình đi level 0 và đếm số node, số key tìm thấy (`distinct`), số key mất (`missing`) và số cặp liền nhau sai thứ tự (`bad_order`). Script chạy lặp chạy bản `nolock` và bản `lock`, mỗi bản 5 lần, dưới `timeout 60`. Bản TSan chạy với 20000 key mỗi thread. Một script chạy bản TSan 5 lần và đếm report, một script in từng report của lần chạy 1. Script cuối build bản TSan ở `-O0`, chạy một lần và in các frame đầu của report đầu tiên.

<details>
<summary>Code (writers.cpp)</summary>

```cpp
// Two threads call SkipList::Insert on the same list at the same time. One
// thread inserts even keys, the other odd keys, each in a shuffled order.
// "nolock": no lock at all; "lock": a std::mutex around every Insert.
// After both threads join, walk level 0: count visited nodes, distinct
// inserted keys found, missing keys and order violations.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     writers.cpp leveldb-1.23/build/libleveldb.a -o writers
//   timeout 60 ./writers nolock 200000
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

#include "db/skiplist.h"
#include "util/arena.h"

struct cmp {
  int operator()(const uint64_t& a, const uint64_t& b) const {
    if (a < b) return -1;
    if (a > b) return 1;
    return 0;
  }
};

using skip_list = leveldb::SkipList<uint64_t, cmp>;

int main(int argc, char** argv) {
  bool lock = argc > 1 && std::strcmp(argv[1], "lock") == 0;
  uint64_t n = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 200000;

  leveldb::Arena arena;
  skip_list list(cmp(), &arena);
  std::mutex mu;

  auto writer = [&](uint64_t parity) {
    std::vector<uint64_t> keys(n);
    for (uint64_t i = 0; i < n; i++) keys[i] = 2 * i + parity;
    std::shuffle(keys.begin(), keys.end(), std::mt19937_64(7 + parity));
    for (uint64_t k : keys) {
      if (lock) {
        std::lock_guard<std::mutex> g(mu);
        list.Insert(k);
      } else {
        list.Insert(k);
      }
    }
  };
  std::thread t0(writer, 0);
  std::thread t1(writer, 1);
  t0.join();
  t1.join();

  // Walk level 0 with a step limit, so a cycle cannot hang the walk.
  uint64_t total = 2 * n;
  uint64_t nodes = 0, distinct = 0, bad_order = 0, prev = 0;
  std::vector<bool> found(total, false);
  skip_list::Iterator it(&list);
  for (it.SeekToFirst(); it.Valid() && nodes <= total; it.Next()) {
    uint64_t k = it.key();
    if (nodes > 0 && k <= prev) bad_order++;
    if (k < total && !found[k]) {
      found[k] = true;
      distinct++;
    }
    prev = k;
    nodes++;
  }
  std::printf("mode=%s inserted=%llu nodes=%llu%s distinct=%llu missing=%llu "
              "bad_order=%llu\n",
              lock ? "lock" : "nolock", (unsigned long long)total,
              (unsigned long long)nodes, nodes > total ? "+ (walk stopped)" : "",
              (unsigned long long)distinct,
              (unsigned long long)(total - distinct),
              (unsigned long long)bad_order);
  std::fflush(stdout);
  return 0;
}
```

</details>

<details>
<summary>Code (w_runs.sh)</summary>

```bash
# w_runs.sh: run writers 5 times without the lock and 5 times with it,
# 200000 keys per thread, 60 s timeout; one line per run.
# Run: bash w_runs.sh > w_runs.out 2>&1
for i in 1 2 3 4 5; do
  timeout 60 ./writers nolock 200000 > w_nolock$i.txt 2>&1
  e=$?
  echo "nolock run $i: exit=$e $(tr '\n' ' ' < w_nolock$i.txt)"
done
for i in 1 2 3 4 5; do
  timeout 60 ./writers lock 200000 > w_lock$i.txt 2>&1
  e=$?
  echo "lock run $i: exit=$e $(tr '\n' ' ' < w_lock$i.txt)"
done
```

</details>

<details>
<summary>Code (wt5.sh)</summary>

```bash
# wt5.sh: run the TSan build 5 times (nolock, 20000 keys per thread), one
# line per run, then count the SUMMARY lines of the 5 runs. Run: bash wt5.sh
for i in 1 2 3 4 5; do
  TSAN_OPTIONS=history_size=7 timeout 60 setarch -R ./writers_tsan nolock 20000 > wt_$i.txt 2>&1
  e=$?
  echo "tsan run $i: exit=$e warnings=$(grep -c '^WARNING: ThreadSanitizer' wt_$i.txt) $(grep '^mode=' wt_$i.txt)"
done
echo "5 runs, SUMMARY lines:"
grep -h '^SUMMARY' wt_[1-5].txt | sed -E 's/^SUMMARY: ThreadSanitizer: data race //; s/leveldb::SkipList<unsigned long, cmp>/SkipList/g; s/\(unsigned long const&, unsigned long const&\)/(...)/' | sort | uniq -c | sort -rn
```

</details>

<details>
<summary>Code (wt_detail.sh)</summary>

```bash
# wt_detail.sh: every report of TSan run 1, each access line with its first
# two frames in skiplist.h, arena.cc or writers.cpp, addresses masked.
# Run: bash wt_detail.sh
awk '/^WARNING/ {n++; print "report " n ":"} /^  (Read|Write|Atomic read|Atomic write|Previous read|Previous write|Previous atomic)/ {print; c=0; side=1; next} /^  (Location|Thread|Mutex)/ {side=0} side && /^    #[0-9]+ / && /(skiplist.h|arena.cc|writers.cpp):[0-9]+/ && c<2 {print; c++}' wt_1.txt \
  | sed -E 's/0x[0-9a-f]+/0x?/g; s/ \(writers_tsan\+0x\?\)//; s/leveldb::SkipList<unsigned long, cmp>/SkipList/g; s/\(unsigned long const&, unsigned long const&\)/(...)/; s/main\(int, char\*\*\)::<lambda\(uint64_t\)>/writer lambda/'
```

</details>

<details>
<summary>Code (wt0.sh)</summary>

```bash
# wt0.sh: build the TSan version at -O0, run it once (nolock, 20000 keys per
# thread) and print the first frames of its first report. Run: bash wt0.sh
g++ -std=c++17 -O0 -g -fsanitize=thread -pthread -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include ./writers.cpp leveldb-1.23/util/arena.cc -o writers_tsan0
TSAN_OPTIONS=history_size=7 timeout 120 setarch -R ./writers_tsan0 nolock 20000 > wt0.txt 2>&1
echo "exit=$? warnings=$(grep -c '^WARNING: ThreadSanitizer' wt0.txt) $(grep '^mode=' wt0.txt)"
awk '/^WARNING/ {n++} n==1 && /^  Location/ {exit} n==1' wt0.txt \
  | grep -E '^  (Read|Write|Previous read|Previous write) of size|^    #[0-3] ' \
  | sed -E 's/0x[0-9a-f]+/0x?/g; s/ \(writers_tsan0\+0x\?\)//; s/leveldb::SkipList<unsigned long, cmp>/SkipList/g'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include writers.cpp leveldb-1.23/build/libleveldb.a -o writers
g++ -std=c++17 -O2 -g -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include writers.cpp leveldb-1.23/build/libleveldb.a -o writers_g
g++ -std=c++17 -O1 -g -fsanitize=thread -pthread -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include ./writers.cpp leveldb-1.23/util/arena.cc -o writers_tsan
bash w_runs.sh > w_runs.out 2>&1
cat w_runs.out
# -> w_runs.sh: line 1: 1906591 Aborted                 timeout 60 ./writers nolock 200000 > w_nolock$i.txt 2>&1
# -> nolock run 1: exit=134 malloc(): corrupted top size timeout: the monitored command dumped core
# -> w_runs.sh: line 1: 1906598 Segmentation fault      timeout 60 ./writers nolock 200000 > w_nolock$i.txt 2>&1
# -> nolock run 2: exit=139 timeout: the monitored command dumped core
# -> nolock run 3: exit=124
# -> nolock run 4: exit=124
# -> nolock run 5: exit=124
# -> lock run 1: exit=0 mode=lock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=0
# -> lock run 2: exit=0 mode=lock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=0
# -> lock run 3: exit=0 mode=lock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=0
# -> lock run 4: exit=0 mode=lock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=0
# -> lock run 5: exit=0 mode=lock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=0
bash wt5.sh
# -> tsan run 1: exit=66 warnings=5 mode=nolock inserted=40000 nodes=40000 distinct=40000 missing=0 bad_order=1
# -> tsan run 2: exit=66 warnings=5 mode=nolock inserted=40000 nodes=40000 distinct=40000 missing=0 bad_order=1
# -> tsan run 3: exit=66 warnings=5 mode=nolock inserted=40000 nodes=40000 distinct=40000 missing=0 bad_order=1
# -> tsan run 4: exit=66 warnings=5 mode=nolock inserted=40000 nodes=40000 distinct=40000 missing=0 bad_order=1
# -> tsan run 5: exit=66 warnings=5 mode=nolock inserted=40000 nodes=40000 distinct=40000 missing=0 bad_order=1
# -> 5 runs, SUMMARY lines:
# ->       5 /usr/include/c++/11/bits/atomic_base.h:796 in std::__atomic_base<SkipList::Node*>::store(SkipList::Node*, std::memory_order)
# ->       5 leveldb-1.23/util/arena.cc:46 in leveldb::Arena::AllocateAligned(unsigned long)
# ->       5 leveldb-1.23/util/arena.cc:42 in leveldb::Arena::AllocateAligned(unsigned long)
# ->       5 leveldb-1.23/db/skiplist.h:147 in SkipList::Node::Node(unsigned long const&)
# ->       4 writers.cpp:27 in cmp::operator()(...) const
# ->       1 leveldb-1.23/db/skiplist.h:344 in SkipList::Insert(unsigned long const&)
bash wt_detail.sh
# -> report 1:
# ->   Read of size 4 at 0x? by thread T2:
# ->     #0 cmp::operator()(...) const writers.cpp:27
# ->     #1 SkipList::Equal(...) const leveldb-1.23/db/skiplist.h:110
# ->   Previous write of size 4 at 0x? by thread T1:
# ->     #0 SkipList::Insert(unsigned long const&) leveldb-1.23/db/skiplist.h:344
# ->     #1 operator() writers.cpp:51
# -> report 2:
# ->   Read of size 8 at 0x? by thread T2:
# ->     #0 leveldb::Arena::AllocateAligned(unsigned long) leveldb-1.23/util/arena.cc:42
# ->     #1 SkipList::NewNode(unsigned long const&, int) leveldb-1.23/db/skiplist.h:184
# ->   Previous write of size 8 at 0x? by thread T1:
# ->     #0 leveldb::Arena::AllocateAligned(unsigned long) leveldb-1.23/util/arena.cc:48
# ->     #1 SkipList::NewNode(unsigned long const&, int) leveldb-1.23/db/skiplist.h:184
# -> report 3:
# ->   Read of size 8 at 0x? by thread T2:
# ->     #0 leveldb::Arena::AllocateAligned(unsigned long) leveldb-1.23/util/arena.cc:46
# ->     #1 SkipList::NewNode(unsigned long const&, int) leveldb-1.23/db/skiplist.h:184
# ->   Previous write of size 8 at 0x? by thread T1:
# ->     #0 leveldb::Arena::AllocateAligned(unsigned long) leveldb-1.23/util/arena.cc:49
# ->     #1 SkipList::NewNode(unsigned long const&, int) leveldb-1.23/db/skiplist.h:184
# -> report 4:
# ->   Write of size 8 at 0x? by thread T2:
# ->     #0 SkipList::Node::Node(unsigned long const&) leveldb-1.23/db/skiplist.h:147
# ->     #1 SkipList::NewNode(unsigned long const&, int) leveldb-1.23/db/skiplist.h:186
# ->   Previous write of size 8 at 0x? by thread T1:
# ->     #1 leveldb::Arena::AllocateNewBlock(unsigned long) leveldb-1.23/util/arena.cc:59
# ->     #2 leveldb::Arena::AllocateFallback(unsigned long) leveldb-1.23/util/arena.cc:29
# -> report 5:
# ->   Atomic write of size 8 at 0x? by thread T2:
# ->     #3 SkipList::Node::NoBarrier_SetNext(int, SkipList::Node*) leveldb-1.23/db/skiplist.h:173
# ->     #4 SkipList::Insert(unsigned long const&) leveldb-1.23/db/skiplist.h:365
# ->   Previous write of size 8 at 0x? by thread T1:
# ->     #1 leveldb::Arena::AllocateNewBlock(unsigned long) leveldb-1.23/util/arena.cc:59
# ->     #2 leveldb::Arena::AllocateFallback(unsigned long) leveldb-1.23/util/arena.cc:29
bash wt0.sh
# -> exit=66 warnings=5 mode=nolock inserted=40000 nodes=40000 distinct=40000 missing=0 bad_order=1
# ->   Read of size 4 at 0x? by thread T1:
# ->     #0 leveldb::Random::Next() <null>
# ->     #1 SkipList::RandomHeight() <null>
# ->     #2 SkipList::Insert(unsigned long const&) <null>
# ->     #3 operator() writers.cpp:51
# ->   Previous write of size 4 at 0x? by thread T2:
# ->     #0 leveldb::Random::Next() <null>
# ->     #1 SkipList::RandomHeight() <null>
# ->     #2 SkipList::Insert(unsigned long const&) <null>
# ->     #3 operator() writers.cpp:51
```

</details>

Đọc output:

- **`nolock`: không lần nào chạy xong.** 3 trên 5 lần `exit=124`: `timeout` phải giết chương trình sau 60 giây, vì hai thread không xong trong 60 giây. Lần 1 chết vì SIGABRT (`exit=134`) sau thông báo `malloc(): corrupted top size` của glibc. glibc in thông báo này khi cỡ ghi trong header của top chunk, vùng trống ở cuối heap, lớn hơn tổng bộ nhớ heap đã xin, tức header đó đã bị ghi đè ([`malloc/malloc.c` dòng 4369-4373](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L4369-L4373)). Lần 2 chết vì SIGSEGV (`exit=139`). Dòng `Aborted` và `Segmentation fault` do bash in khi process con chết vì signal, còn dòng `dumped core` do `timeout` in.
- **`lock`: 5 trên 5 lần đủ 400000 node**, không mất key, không sai thứ tự.
- **Bản TSan: 5 warning mỗi lần, cùng năm race.** `Random::Next` đọc ghi `seed_` của `rnd_` từ cả hai thread. Bản `-O0`, build trong script cuối, cần để thấy đúng tên hàm, vì bản `-O1` gán report này cho comparator ở 4 lần và cho `Insert` dòng 344 ở 1 lần. `AllocateAligned` đọc `alloc_ptr_` và `alloc_bytes_remaining_` (`arena.cc:42`, `:46`) trong lúc thread kia ghi chúng (`:48`, `:49`): hai thread có thể nhận cùng một vùng nhớ. Hai report còn lại là ghi `key` và `next_` vào block do thread kia vừa cấp.
- **TSan làm chậm và đổi lịch chạy**, nên bản này chạy xong. Kết quả vẫn sai: `bad_order=1`. Vòng nối đọc `prev[i]->next_[i]` lúc nối chứ không phải lúc tìm. Thread Y tìm xong với `prev[0] = p`, thread X nối x vào sau p, rồi Y nối `p -> y -> x`. Nếu y lớn hơn x thì level 0 sai thứ tự.

Để tách lỗi của arena khỏi lỗi của vòng nối, script đầu chép `util/arena.cc` thành một bản thêm `std::mutex` tĩnh vào `AllocateAligned`, hàm duy nhất `NewNode` dùng, và in diff. Hai writer vẫn gọi `Insert` không lock. Script chạy lặp chạy bản đó 20 lần:

<details>
<summary>Code (mkla.sh)</summary>

```bash
# mkla.sh: copy util/arena.cc to locked_arena/arena.cc with a static mutex
# held in AllocateAligned, and show the diff. Run: bash mkla.sh
mkdir -p locked_arena
sed -e 's|^#include "util/arena.h"$|#include "util/arena.h"\n\n#include <mutex>|' \
    -e 's|^char\* Arena::AllocateAligned(size_t bytes) {$|char* Arena::AllocateAligned(size_t bytes) {\n  static std::mutex mu;\n  std::lock_guard<std::mutex> g(mu);|' \
    leveldb-1.23/util/arena.cc > locked_arena/arena.cc
diff -U0 leveldb-1.23/util/arena.cc locked_arena/arena.cc | sed -E 's/\t.*//'
```

</details>

<details>
<summary>Code (la_runs.sh)</summary>

```bash
# la_runs.sh: run writers_la (locked arena, nolock, 200000 keys per thread)
# 20 times with a 60 s timeout; one line per run.
# Run: bash la_runs.sh > la_runs.out 2>&1
for i in $(seq 1 20); do
  timeout 60 ./writers_la nolock 200000 > la_$i.txt 2>/dev/null
  e=$?
  echo "locked arena run $i: exit=$e $(cat la_$i.txt)"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkla.sh
# -> --- leveldb-1.23/util/arena.cc
# -> +++ locked_arena/arena.cc
# -> @@ -6,0 +7,2 @@
# -> +#include <mutex>
# -> +
# -> @@ -38,0 +41,2 @@
# -> +  static std::mutex mu;
# -> +  std::lock_guard<std::mutex> g(mu);
g++ -std=c++17 -O2 -Wall -Wextra -pthread -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include writers.cpp locked_arena/arena.cc -o writers_la
bash la_runs.sh > la_runs.out 2>&1
cat la_runs.out
# -> locked arena run 1: exit=0 mode=nolock inserted=400000 nodes=399958 distinct=399958 missing=42 bad_order=5
# -> locked arena run 2: exit=0 mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=1
# -> locked arena run 3: exit=0 mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=3
# -> locked arena run 4: exit=0 mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=3
# -> locked arena run 5: exit=0 mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=1
# -> locked arena run 6: exit=0 mode=nolock inserted=400000 nodes=399999 distinct=399999 missing=1 bad_order=4
# -> la_runs.sh: line 1: 1918315 Segmentation fault      timeout 60 ./writers_la nolock 200000 > la_$i.txt 2> /dev/null
# -> locked arena run 7: exit=139
# -> locked arena run 8: exit=0 mode=nolock inserted=400000 nodes=399999 distinct=399999 missing=1 bad_order=1
# -> locked arena run 9: exit=0 mode=nolock inserted=400000 nodes=399999 distinct=399999 missing=1 bad_order=1
# -> locked arena run 10: exit=0 mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=2
# -> locked arena run 11: exit=0 mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=2
# -> locked arena run 12: exit=0 mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=1
# -> locked arena run 13: exit=0 mode=nolock inserted=400000 nodes=399999 distinct=399999 missing=1 bad_order=3
# -> locked arena run 14: exit=0 mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=1
# -> la_runs.sh: line 1: 1918385 Segmentation fault      timeout 60 ./writers_la nolock 200000 > la_$i.txt 2> /dev/null
# -> locked arena run 15: exit=139
# -> locked arena run 16: exit=0 mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=2
# -> locked arena run 17: exit=0 mode=nolock inserted=400000 nodes=399998 distinct=399998 missing=2 bad_order=5
# -> la_runs.sh: line 1: 1918427 Segmentation fault      timeout 60 ./writers_la nolock 200000 > la_$i.txt 2> /dev/null
# -> locked arena run 18: exit=139
# -> locked arena run 19: exit=0 mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=3
# -> locked arena run 20: exit=0 mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=2
```

</details>

Khoá arena thì hết treo: 17 lần chạy xong, 3 lần SIGSEGV (`exit=139`). Lỗi của vòng nối vẫn còn. 6 trên 17 lần chạy xong mất key (42, 1, 1, 1, 1 và 2 key): hai thread cùng đọc `p->next_[0] = q`, rồi lần lượt ghi `p->next_[0]`, và lần ghi sau đè lần trước. Cả 17 lần chạy xong đều có cặp sai thứ tự, từ 1 tới 5 cặp.

Script gdb thứ nhất chạy bản `nolock` 5 lần dưới gdb và dừng chương trình sau 10 giây hay khi crash. Lúc dừng, nó in ba frame skip list trong cùng của mỗi thread, rồi gọi script Python của gdb để đọc thẳng bộ nhớ và đi từng level từ `head_`. Mỗi level kết thúc theo một trong ba cách: tới `nullptr`, quay lại một node đã đi qua (chu trình), hay gặp con trỏ không đọc được. Script gdb cuối chạy bản khoá arena tới 8 lần, và ở lần SIGSEGV đầu tiên in `i`, `height`, `prev` của `Insert` cùng `max_height_`.

<details>
<summary>Code (walk.py)</summary>

```python
# gdb python: walk the skip list of the stopped process at every level and
# report whether the walk ends (nullptr), comes back to a node (cycle) or
# meets a next pointer that is not readable memory. Run:
#   gdb -q -batch -ex run -ex "source walk.py" --args ./writers_g nolock 200000
import gdb
inf = gdb.selected_inferior()
def rd(addr):
    return int.from_bytes(inf.read_memory(addr, 8).tobytes(), "little")
for t in sorted(inf.threads(), key=lambda t: t.num):
    t.switch()
    f = gdb.newest_frame()
    names = []
    while f is not None and len(names) < 3:
        n = (f.name() or "?").replace("leveldb::SkipList<unsigned long, cmp>::", "")
        if "SkipList" in (f.name() or "") or n.startswith("cmp::"):
            names.append(n)
        f = f.older()
    if names:
        print("thread %d: %s" % (t.num, " < ".join(names)))
gdb.execute("thread 2")
f = gdb.newest_frame()
while f is not None and "::Insert" not in (f.name() or ""):
    f = f.older()
f.select()
head = int(gdb.parse_and_eval("this->head_"))
maxh = int(gdb.parse_and_eval("this->max_height_._M_i"))
print("max_height_ =", maxh)
for level in range(maxh):
    seen = {}
    x = rd(head + 8 + 8 * level)
    steps = 0
    prev_key = None
    bad = 0
    try:
        rd(x) if x else None
    except gdb.MemoryError:
        print("level %d: head points to unreadable 0x%x" % (level, x))
        continue
    err = None
    while x != 0 and x not in seen and steps < 1000000:
        seen[x] = steps
        k = rd(x)
        if prev_key is not None and k <= prev_key:
            bad += 1
        prev_key = k
        x = rd(x + 8 + 8 * level)
        steps += 1
        if x != 0:
            try:
                rd(x)
            except gdb.MemoryError:
                err = x
                break
    if err is not None:
        print("level %d: after %d nodes a next pointer holds 0x%x = %d, not an address" % (level, steps, err, err))
    elif x == 0:
        print("level %d: %d nodes, ends at nullptr, order violations %d" % (level, steps, bad))
    elif x in seen:
        if rd(x) <= prev_key:
            bad += 1
        start = seen[x]
        cyc = steps - start
        keys = []
        y = x
        for _ in range(min(cyc, 6)):
            keys.append(rd(y))
            y = rd(y + 8 + 8 * level)
        print("level %d: cycle after %d nodes, cycle length %d, keys in cycle %s, order violations %d" % (level, start, cyc, keys, bad))
    else:
        print("level %d: stopped after %d steps" % (level, steps))
```

</details>

<details>
<summary>Code (gdb_runs.sh)</summary>

```bash
# gdb_runs.sh: 5 runs of writers_g (nolock, 200000 keys per thread) under
# gdb; SIGINT after 10 s or a crash stops it, then walk.py walks the list.
# Run: bash gdb_runs.sh
for i in 1 2 3 4 5; do
  timeout -s INT 10 gdb -q -batch -ex run -ex "source walk.py" --args ./writers_g nolock 200000 > gdb_$i.txt 2>&1
  echo "gdb run $i: $(grep -m1 -o 'received signal [A-Z]*' gdb_$i.txt)"
  grep -E '^(thread [0-9]|max_height_|level)' gdb_$i.txt
done
```

</details>

<details>
<summary>Code (gdb_la3.sh)</summary>

```bash
# gdb_la3.sh: run writers_la_g (locked arena) under gdb up to 8 times; at the
# first SIGSEGV print i, height and prev of Insert and max_height_ and head_
# of the list, then stop. Run: bash gdb_la3.sh
for i in 1 2 3 4 5 6 7 8; do
  timeout -s INT 60 gdb -q -batch -ex run -ex "frame 1" -ex "p i" -ex "p height" -ex "p/x prev" \
    -ex "thread 1" -ex "frame function main" -ex "p list.max_height_._M_i" -ex "p list.head_" \
    --args ./writers_la_g nolock 200000 > gdb_la3.txt 2>&1
  if grep -q 'received signal SIGSEGV' gdb_la3.txt; then
    echo "run $i: SIGSEGV"
    grep -E '^#1 |^\$[0-9]' gdb_la3.txt | sed -E 's/<std::shuffle.*>/<std::shuffle...>/'
    break
  fi
  echo "run $i: $(grep -m1 '^mode=' gdb_la3.txt)"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash gdb_runs.sh
# -> gdb run 1: received signal SIGINT
# -> thread 2: KeyIsAfterNode < FindGreaterOrEqual < Insert
# -> thread 3: cmp::operator() < KeyIsAfterNode < FindGreaterOrEqual
# -> max_height_ = 8
# -> level 0: cycle after 607 nodes, cycle length 696, keys in cycle [14506, 14544, 14570, 14610, 14656, 14664], order violations 1
# -> level 1: cycle after 143 nodes, cycle length 177, keys in cycle [14506, 14738, 14746, 14838, 14850, 14940], order violations 1
# -> level 2: cycle after 33 nodes, cycle length 34, keys in cycle [14506, 15102, 15386, 15560, 15684, 17682], order violations 1
# -> level 3: 260 nodes, ends at nullptr, order violations 0
# -> level 4: 75 nodes, ends at nullptr, order violations 0
# -> level 5: 21 nodes, ends at nullptr, order violations 0
# -> level 6: 8 nodes, ends at nullptr, order violations 0
# -> level 7: 4 nodes, ends at nullptr, order violations 0
# -> gdb run 2: received signal SIGINT
# -> thread 2: cmp::operator() < KeyIsAfterNode < FindGreaterOrEqual
# -> thread 3: cmp::operator() < KeyIsAfterNode < FindGreaterOrEqual
# -> max_height_ = 8
# -> level 0: cycle after 49 nodes, cycle length 3894, keys in cycle [1816, 1895, 1993, 2059, 2075, 2129], order violations 1
# -> level 1: cycle after 15 nodes, cycle length 1003, keys in cycle [1816, 2363, 2461, 2735, 2829, 2843], order violations 1
# -> level 2: cycle after 170 nodes, cycle length 153, keys in cycle [90578, 90899, 91437, 91615, 92001, 92527], order violations 1
# -> level 3: 173 nodes, ends at nullptr, order violations 0
# -> level 4: 56 nodes, ends at nullptr, order violations 0
# -> level 5: 17 nodes, ends at nullptr, order violations 0
# -> level 6: 6 nodes, ends at nullptr, order violations 0
# -> level 7: 3 nodes, ends at nullptr, order violations 0
# -> gdb run 3: received signal SIGINT
# -> thread 2: cmp::operator() < KeyIsAfterNode < FindGreaterOrEqual
# -> thread 3: cmp::operator() < KeyIsAfterNode < FindGreaterOrEqual
# -> max_height_ = 8
# -> level 0: cycle after 50 nodes, cycle length 1502, keys in cycle [113239, 113291, 113321, 113345, 113427, 113471], order violations 1
# -> level 1: cycle after 15 nodes, cycle length 369, keys in cycle [113239, 113291, 113487, 113607, 113789, 114255], order violations 1
# -> level 2: 494 nodes, ends at nullptr, order violations 0
# -> level 3: 173 nodes, ends at nullptr, order violations 0
# -> level 4: 56 nodes, ends at nullptr, order violations 0
# -> level 5: 17 nodes, ends at nullptr, order violations 0
# -> level 6: 6 nodes, ends at nullptr, order violations 0
# -> level 7: 3 nodes, ends at nullptr, order violations 0
# -> gdb run 4: received signal SIGINT
# -> thread 2: cmp::operator() < KeyIsAfterNode < FindGreaterOrEqual
# -> thread 3: cmp::operator() < KeyIsAfterNode < FindGreaterOrEqual
# -> max_height_ = 6
# -> level 0: cycle after 274 nodes, cycle length 359, keys in cycle [251008, 252078, 253422, 253818, 254400, 254426], order violations 1
# -> level 1: cycle after 69 nodes, cycle length 83, keys in cycle [153213, 153800, 157068, 157334, 157815, 157944], order violations 1
# -> level 2: cycle after 15 nodes, cycle length 25, keys in cycle [153213, 157815, 157944, 162680, 168284, 172058], order violations 1
# -> level 3: 10 nodes, ends at nullptr, order violations 0
# -> level 4: 5 nodes, ends at nullptr, order violations 0
# -> level 5: 1 nodes, ends at nullptr, order violations 0
# -> gdb run 5: received signal SIGINT
# -> thread 2: cmp::operator() < KeyIsAfterNode < FindGreaterOrEqual
# -> thread 3: cmp::operator() < KeyIsAfterNode < FindGreaterOrEqual
# -> max_height_ = 6
# -> level 0: cycle after 1 nodes, cycle length 58, keys in cycle [1816, 2745, 14015, 16979, 17549, 27223], order violations 1
# -> level 1: cycle after 0 nodes, cycle length 16, keys in cycle [1816, 30135, 30737, 35685, 41617, 51039], order violations 1
# -> level 2: cycle after 0 nodes, cycle length 4, keys in cycle [1816, 73583, 109443, 135979], order violations 1
# -> level 3: 2 nodes, ends at nullptr, order violations 0
# -> level 4: 1 nodes, ends at nullptr, order violations 0
# -> level 5: 1 nodes, ends at nullptr, order violations 0
g++ -std=c++17 -O2 -g -pthread -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include writers.cpp locked_arena/arena.cc -o writers_la_g
bash gdb_la3.sh
# -> run 1: mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=1
# -> run 2: mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=2
# -> run 3: mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=0
# -> run 4: mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=0
# -> run 5: mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=2
# -> run 6: mode=nolock inserted=400000 nodes=400000 distinct=400000 missing=0 bad_order=3
# -> run 7: SIGSEGV
# -> #1  leveldb::SkipList<unsigned long, cmp>::Insert (this=<optimized out>, key=@0x7ffff6fff428: 288117) at leveldb-1.23/db/skiplist.h:365
# -> $1 = 9
# -> $2 = 10
# -> $3 = {0x7ffff0022808, 0x7ffff0022808, 0x7fffe800d228, 0x7ffff00020e0, 0x7ffff00020e0, 0x7fffe801b498, 0x7ffff0002c10, 0x7ffff0002c10, 0x7fffe803d958, 0x30d40, 0x7ffff6fff428, 0x5555555561e8}
# -> $4 = 10
# -> $5 = (leveldb::SkipList<unsigned long, cmp>::Node * const) 0x55555556beb0
```

</details>

Đọc output:

- **Treo:** cả 5 lần chạy đều bị dừng bằng SIGINT. Cả hai writer đang ở `FindGreaterOrEqual`, và level 0 có chu trình ở cả 5 lần. Level 1 cũng có chu trình ở cả 5 lần, level 2 ở 4 lần. Ví dụ ở lần 1, sau 607 node thì level 0 vào một vòng 696 node. Vòng `while (true)` của `FindGreaterOrEqual` đi tiếp khi key của node kế nhỏ hơn key tìm. Trên một chu trình mà mọi key đều nhỏ hơn key tìm, nó không bao giờ thoát.
- **Chu trình, giải thích khớp với output nhưng không đo trực tiếp:** arena trả trùng vùng nhớ cho hai node. Khi hai node dùng chung một địa chỉ, địa chỉ đó bị nối vào hai chỗ của cùng một level. Lab không in địa chỉ của hai node như vậy. Bản khoá arena ở trên không treo lần nào trong 20 lần, khớp với giải thích này.
- **Crash khi đã khoá arena (script gdb cuối):** 6 lần đầu chạy xong, lần 7 crash. `Insert` crash ở [dòng 365](https://github.com/google/leveldb/blob/1.23/db/skiplist.h#L365) với `i = 9` và `height = 10`. `prev[0..8]` có dạng địa chỉ, còn `prev[9] = 0x30d40 = 200000` thì không. Lúc crash, `max_height_` là 10.

Giải thích sau khớp với output nhưng không được đo trực tiếp. `prev[9]` là giá trị cũ còn trên stack, chưa từng được gán. Lúc tìm, `max_height_` là 9 nên `FindGreaterOrEqual` chỉ gán `prev[0..8]`. Sau đó thread kia nâng `max_height_` lên 10. Có hai cách để `prev[9]` không được gán. Nếu điều kiện `height > GetMaxHeight()` đã đọc 10, điều kiện `10 > 10` sai và vòng gán `prev[i] = head_` không chạy. Nếu điều kiện còn đọc 9 nhưng đầu vòng gán đọc 10, vòng gán bắt đầu từ `i = 10` và bỏ qua `i = 9`. Cả hai cách đều để vòng nối dùng `prev[9]` chưa gán.

Các phép tính ở trên:

```bash
cat > calc_w.sh <<'EOF'
cat > calc_w.py <<'PY'
import re
from collections import Counter
def tally(path, prefix):
    exits = Counter()
    missing = []
    bad = []
    for line in open(path):
        m = re.match(prefix + r" run \d+: exit=(\d+)(.*)", line)
        if not m:
            continue
        exits[int(m.group(1))] += 1
        r = re.search(r"missing=(\d+) bad_order=(\d+)", m.group(2))
        if r:
            missing.append(int(r.group(1)))
            bad.append(int(r.group(2)))
    print(path, prefix, "runs", sum(exits.values()), "exit codes", dict(sorted(exits.items())))
    if missing:
        print("  completed", len(missing), "| runs with missing>0", sum(1 for x in missing if x),
              "missing values", [x for x in missing if x],
              "| runs with bad_order>0", sum(1 for x in bad if x), "bad_order min", min(bad), "max", max(bad))
tally("w_runs.out", "nolock")
tally("w_runs.out", "lock")
tally("la_runs.out", "locked arena")
print("0x30d40 =", 0x30d40)
PY
python3 -I calc_w.py
EOF
bash calc_w.sh
# -> w_runs.out nolock runs 5 exit codes {124: 3, 134: 1, 139: 1}
# -> w_runs.out lock runs 5 exit codes {0: 5}
# ->   completed 5 | runs with missing>0 0 missing values [] | runs with bad_order>0 0 bad_order min 0 max 0
# -> la_runs.out locked arena runs 20 exit codes {0: 17, 139: 3}
# ->   completed 17 | runs with missing>0 6 missing values [42, 1, 1, 1, 1, 2] | runs with bad_order>0 17 bad_order min 1 max 5
# -> 0x30d40 = 200000
```

> **Skip list chỉ an toàn với đúng một writer.** Hai writer không lock làm list có chu trình, treo cả hai thread hay crash. Khoá riêng arena thì hết treo, nhưng vẫn mất key, sai thứ tự và crash. LevelDB tránh mọi lỗi này nhờ hàng đợi writer ở mục 6.1, không nhờ lock nào trong memtable.

## 7. Tra cứu trong memtable

`DBImpl::Get` dựng một `LookupKey` từ user key và sequence của snapshot, rồi hỏi `mem_`, `imm_` và các level theo thứ tự đó ([`db/db_impl.cc` dòng 1140-1149](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1140-L1149), [lsm.md mục 6.1](../../lsm/lsm.md#61-get)). Mỗi memtable trả lời bằng đúng một lần tìm trên skip list và một lần so user key.

### 7.1. LookupKey

`LookupKey` là một mảng byte có cùng dạng với phần đầu của một entry: độ dài internal key, user key, rồi tag ([`db/dbformat.h` dòng 183-216](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L183-L216)):

```cpp
  // We construct a char array of the form:
  //    klength  varint32               <-- start_
  //    userkey  char[klength]          <-- kstart_
  //    tag      uint64
  //                                    <-- end_
  // The array is a suitable MemTable key.
  // The suffix starting with "userkey" can be used as an InternalKey.
  const char* start_;
  const char* kstart_;
  const char* end_;
  char space_[200];  // Avoid allocation for short keys
```

Ba con trỏ cho ba cách nhìn cùng một mảng. `memtable_key()` lấy từ `start_`, có tiền tố độ dài, là dạng mà `KeyComparator` của memtable đọc (mục 2). `internal_key()` lấy từ `kstart_`, dùng cho iterator nội bộ. `user_key()` bỏ 8 byte tag cuối. Constructor ghi mảng này vào `space_` nếu user key đủ ngắn, không thì cấp bằng `new[]` ([`db/dbformat.cc` dòng 117-134](https://github.com/google/leveldb/blob/1.23/db/dbformat.cc#L117-L134)):

```cpp
  size_t usize = user_key.size();
  size_t needed = usize + 13;  // A conservative estimate
  char* dst;
  if (needed <= sizeof(space_)) {
    dst = space_;
  } else {
    dst = new char[needed];
  }
  start_ = dst;
  dst = EncodeVarint32(dst, usize + 8);
  kstart_ = dst;
  std::memcpy(dst, user_key.data(), usize);
  dst += usize;
  EncodeFixed64(dst, PackSequenceAndType(s, kValueTypeForSeek));
  dst += 8;
  end_ = dst;
```

13 byte là cận trên của phần thêm: varint32 dài tối đa 5 byte, cộng 8 byte tag. User key ngắn, với `usize + 13` không quá 200, vì vậy không cần cấp phát.

Tag của lookup key mang type `kValueTypeForSeek`, tức `kTypeValue = 1` ([`db/dbformat.h` dòng 55-61](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L55-L61)). Cùng user key, entry có tag lớn hơn đứng trước ([storage.md mục 4.3](../storage.md#43-thứ-tự-của-internal-key)). `MemTable::Get` gọi `Seek`, tức `FindGreaterOrEqual` (mục 4.3), để tìm cận dưới (lower bound) của lookup key: entry đầu tiên không nhỏ hơn nó. Với cùng user key, lần tìm vì vậy dừng ở entry đầu tiên có tag không lớn hơn tag của lookup key:

$$
(\text{seq}_e \ll 8) \mid \text{type}_e \;\le\; (s \ll 8) \mid 1
$$

Với $\text{type}_e \le 1$, bất đẳng thức đúng khi và chỉ khi $\text{seq}_e \le s$. Lần tìm vì vậy dừng ở entry mới nhất mà snapshot $s$ được thấy. Nếu lookup key mang type 0, entry `Put` có sequence đúng bằng $s$ sẽ có tag lớn hơn, đứng trước lookup key và bị bỏ qua. Lab ở mục 7.2 chạy ca này. Comment trong source nói đúng điều này: "we need to use the highest-numbered ValueType, not the lowest".

### 7.2. Ba kết quả của Get

`MemTable::Get` tìm một lần, rồi chỉ xem entry ở chỗ dừng ([`db/memtable.cc` dòng 101-135](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L101-L135)):

```cpp
bool MemTable::Get(const LookupKey& key, std::string* value, Status* s) {
  Slice memkey = key.memtable_key();
  Table::Iterator iter(&table_);
  iter.Seek(memkey.data());
  if (iter.Valid()) {
    // ... entry format comment ...
    // Check that it belongs to same user key.  We do not check the
    // sequence number since the Seek() call above should have skipped
    // all entries with overly large sequence numbers.
    const char* entry = iter.key();
    uint32_t key_length;
    const char* key_ptr = GetVarint32Ptr(entry, entry + 5, &key_length);
    if (comparator_.comparator.user_comparator()->Compare(
            Slice(key_ptr, key_length - 8), key.user_key()) == 0) {
      // Correct user key
      const uint64_t tag = DecodeFixed64(key_ptr + key_length - 8);
      switch (static_cast<ValueType>(tag & 0xff)) {
        case kTypeValue: {
          Slice v = GetLengthPrefixedSlice(key_ptr + key_length);
          value->assign(v.data(), v.size());
          return true;
        }
        case kTypeDeletion:
          *s = Status::NotFound(Slice());
          return true;
      }
    }
  }
  return false;
}
```

Kết quả có ba dạng:

<div align="center">

| Kết quả | Khi nào | Bước tiếp của `DBImpl::Get` |
|:---|:---|:---|
| `true`, `value` được gán | Entry ở chỗ dừng cùng user key, type `kTypeValue` | Trả value, không đọc thêm gì |
| `true`, `*s` là `NotFound` | Entry ở chỗ dừng cùng user key, type `kTypeDeletion` | Trả `NotFound`, không hỏi `imm_` hay file |
| `false` | Hết list, entry thuộc user key khác, hay type không phải 0 và 1 | Hỏi tiếp `imm_`, rồi các level |

</div>

`true` nghĩa là memtable đã có câu trả lời cho snapshot này. Bản xoá cũng là một câu trả lời: nó che mọi bản cũ hơn nằm ở memtable khác hay trong file. `false` nghĩa là memtable này không biết, chứ không phải key không tồn tại.

Chương trình dưới đây dựng một memtable sáu entry: `a@1 = a1`, `b@2 = b1`, `a@3 = a2`, bản xoá `a@4`, `c@5 = c1`, và `d@6` với type 2. Type 2 chỉ đưa vào được bằng cách gọi thẳng `MemTable::Add`, vì `WriteBatch::Iterate` trả lỗi `"unknown WriteBatch tag"` với tag lạ ([`db/write_batch.cc` dòng 72](https://github.com/google/leveldb/blob/1.23/db/write_batch.cc#L72)). Với chín cặp (user key, sequence), chương trình in byte của `memtable_key()`, entry mà lần tìm dừng ở, và kết quả của `Get`. Nó còn gọi `Seek` của `MemTableIterator` với internal key (`a`, 3) mang type 0 thay vì type 1. Cuối cùng nó duyệt `MemTableIterator` từ đầu các entry của `a`.

<details>
<summary>Code</summary>

```cpp
// Shows the three outcomes of MemTable::Get and where the skip list
// search stops for each lookup. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     get.cpp leveldb-1.23/build/libleveldb.a -o get && ./get
#include <cstdio>
#include <string>

#include "db/dbformat.h"
#include "db/memtable.h"
#include "leveldb/comparator.h"
#include "leveldb/iterator.h"
#include "leveldb/status.h"

static std::string hex(const leveldb::Slice& s) {
  std::string out;
  char b[4];
  for (size_t i = 0; i < s.size(); i++) {
    std::snprintf(b, sizeof(b), "%02x", static_cast<unsigned char>(s[i]));
    if (i > 0) out += ' ';
    out += b;
  }
  return out;
}

static std::string show_ikey(const leveldb::Slice& ikey) {
  leveldb::ParsedInternalKey k("", 0, leveldb::kTypeValue);
  bool ok = leveldb::ParseInternalKey(ikey, &k);
  char b[96];
  std::snprintf(b, sizeof(b), "'%s' seq %llu type %d%s",
                k.user_key.ToString().c_str(),
                static_cast<unsigned long long>(k.sequence), k.type,
                ok ? "" : " (ParseInternalKey false)");
  return b;
}

int main() {
  leveldb::InternalKeyComparator icmp(leveldb::BytewiseComparator());
  leveldb::MemTable* mem = new leveldb::MemTable(icmp);
  mem->Ref();

  mem->Add(1, leveldb::kTypeValue, "a", "a1");
  mem->Add(2, leveldb::kTypeValue, "b", "b1");
  mem->Add(3, leveldb::kTypeValue, "a", "a2");
  mem->Add(4, leveldb::kTypeDeletion, "a", "");
  mem->Add(5, leveldb::kTypeValue, "c", "c1");
  // Type 2 is neither kTypeDeletion nor kTypeValue.
  mem->Add(6, static_cast<leveldb::ValueType>(2), "d", "dx");

  leveldb::Iterator* it = mem->NewIterator();
  std::printf("memtable order:");
  for (it->SeekToFirst(); it->Valid(); it->Next())
    std::printf(" [%s]", show_ikey(it->key()).c_str());
  std::printf("\n\n");

  struct probe { const char* key; uint64_t seq; };
  const probe probes[] = {{"a", 4}, {"a", 3}, {"a", 2}, {"a", 9}, {"b", 1},
                          {"bb", 9}, {"z", 9}, {"d", 9}, {"c", 4}};
  for (const probe& pr : probes) {
    leveldb::LookupKey lkey(pr.key, pr.seq);
    it->Seek(lkey.internal_key());
    std::string stop = it->Valid() ? show_ikey(it->key()) : "none (end)";
    std::string value;
    leveldb::Status s;
    bool found = mem->Get(lkey, &value, &s);
    std::printf("Get('%s', %llu): memtable_key %s\n", pr.key,
                static_cast<unsigned long long>(pr.seq),
                hex(lkey.memtable_key()).c_str());
    std::printf("  seek stops at %s -> returns %s, status %s, value '%s'\n",
                stop.c_str(), found ? "true" : "false",
                s.ToString().c_str(), value.c_str());
  }

  // Same seek as Get('a', 3) but with type 0 in the tag instead of
  // kValueTypeForSeek: the entry with sequence 3 now sorts before the target.
  std::string ikey0;
  leveldb::AppendInternalKey(
      &ikey0, leveldb::ParsedInternalKey("a", 3, leveldb::kTypeDeletion));
  it->Seek(ikey0);
  std::printf("\nseek target %s = [%s]\n", hex(ikey0).c_str(),
              show_ikey(ikey0).c_str());
  std::printf("  stops at %s, value '%s'\n",
              it->Valid() ? show_ikey(it->key()).c_str() : "none (end)",
              it->Valid() ? it->value().ToString().c_str() : "");

  std::printf("\nwalk from Seek('a', kMaxSequenceNumber, kValueTypeForSeek):\n");
  leveldb::LookupKey start("a", leveldb::kMaxSequenceNumber);
  std::printf("  seek target %s\n", hex(start.internal_key()).c_str());
  int n = 0;
  for (it->Seek(start.internal_key()); it->Valid() && n < 4; it->Next(), n++)
    std::printf("  key() %s = [%s], value() '%s'\n", hex(it->key()).c_str(),
                show_ikey(it->key()).c_str(), it->value().ToString().c_str());
  delete it;

  mem->Unref();
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  get.cpp leveldb-1.23/build/libleveldb.a -o get && ./get
# -> memtable order: ['a' seq 4 type 0] ['a' seq 3 type 1] ['a' seq 1 type 1] ['b' seq 2 type 1] ['c' seq 5 type 1] ['d' seq 6 type 2 (ParseInternalKey false)]
# ->
# -> Get('a', 4): memtable_key 09 61 01 04 00 00 00 00 00 00
# ->   seek stops at 'a' seq 4 type 0 -> returns true, status NotFound: , value ''
# -> Get('a', 3): memtable_key 09 61 01 03 00 00 00 00 00 00
# ->   seek stops at 'a' seq 3 type 1 -> returns true, status OK, value 'a2'
# -> Get('a', 2): memtable_key 09 61 01 02 00 00 00 00 00 00
# ->   seek stops at 'a' seq 1 type 1 -> returns true, status OK, value 'a1'
# -> Get('a', 9): memtable_key 09 61 01 09 00 00 00 00 00 00
# ->   seek stops at 'a' seq 4 type 0 -> returns true, status NotFound: , value ''
# -> Get('b', 1): memtable_key 09 62 01 01 00 00 00 00 00 00
# ->   seek stops at 'c' seq 5 type 1 -> returns false, status OK, value ''
# -> Get('bb', 9): memtable_key 0a 62 62 01 09 00 00 00 00 00 00
# ->   seek stops at 'c' seq 5 type 1 -> returns false, status OK, value ''
# -> Get('z', 9): memtable_key 09 7a 01 09 00 00 00 00 00 00
# ->   seek stops at none (end) -> returns false, status OK, value ''
# -> Get('d', 9): memtable_key 09 64 01 09 00 00 00 00 00 00
# ->   seek stops at 'd' seq 6 type 2 (ParseInternalKey false) -> returns false, status OK, value ''
# -> Get('c', 4): memtable_key 09 63 01 04 00 00 00 00 00 00
# ->   seek stops at 'd' seq 6 type 2 (ParseInternalKey false) -> returns false, status OK, value ''
# ->
# -> seek target 61 00 03 00 00 00 00 00 00 = ['a' seq 3 type 0]
# ->   stops at 'a' seq 1 type 1, value 'a1'
# ->
# -> walk from Seek('a', kMaxSequenceNumber, kValueTypeForSeek):
# ->   seek target 61 01 ff ff ff ff ff ff ff
# ->   key() 61 00 04 00 00 00 00 00 00 = ['a' seq 4 type 0], value() ''
# ->   key() 61 01 03 00 00 00 00 00 00 = ['a' seq 3 type 1], value() 'a2'
# ->   key() 61 01 01 00 00 00 00 00 00 = ['a' seq 1 type 1], value() 'a1'
# ->   key() 62 01 02 00 00 00 00 00 00 = ['b' seq 2 type 1], value() 'b1'
```

</details>

Đọc output:

- **`memtable order`:** user key tăng dần, cùng user key thì sequence giảm dần, không theo thứ tự `Add`. `d@6` in kèm `ParseInternalKey false` vì hàm đó chỉ nhận type 0 và 1 ([`db/dbformat.h` dòng 171-181](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L171-L181)).
- **`memtable_key 09 61 01 04 00 00 00 00 00 00`** của `('a', 4)`: `09` là độ dài 1 + 8, `61` là `a`, rồi tag `0x401` little-endian, tức sequence 4 và type 1.
- **`('a', 4)` và `('a', 9)`** dừng ở bản xoá `a@4`, vì tag `0x401` và `0x901` đều không nhỏ hơn `0x400`. Kết quả `true` với `NotFound`. Chuỗi `NotFound: ` có dấu cách cuối, là tiền tố của `Status::ToString()` với thông điệp rỗng.
- **`('a', 3)` ra `a2`, `('a', 2)` ra `a1`:** snapshot 2 bỏ qua `a@4` và `a@3`, dừng ở `a@1`. Đây là đọc theo snapshot ([storage.md mục 4.4](../storage.md#44-sequence-number-và-snapshot)).
- **`('b', 1)`, `('c', 4)` và `('bb', 9)` ra `false`:** lần tìm đi qua bản duy nhất của `b` (sequence 2 > 1) và của `c` (5 > 4), dừng ở entry của user key kế tiếp. `Get` so user key một lần, thấy khác, và trả `false` mà không xem entry nào khác.
- **`('z', 9)`:** `z` lớn hơn mọi user key, lần tìm trả `nullptr` (`none (end)`), nên `Get` không so lần nào.
- **`('d', 9)` ra `false` dù cùng user key:** type 2 không khớp `case` nào, và `switch` không có `default`. Status vẫn `OK`, entry bị bỏ qua mà không có lỗi nào.
- **`seek target 61 00 03 ...`:** internal key (`a`, 3) mang type 0 có tag `0x300`, nhỏ hơn tag `0x301` của `a@3`. `a@3` vì vậy đứng trước target và bị bỏ qua: lần tìm dừng ở `a@1` (value `a1`), không phải `a@3` (value `a2`) như dòng `Get('a', 3)`. Đọc ở snapshot 3 với type 0 mất entry có sequence đúng bằng 3.
- **`walk from Seek(...)`:** target là `a` với tag `0xffffffffffffff01`, lớn nhất có thể, nên đứng trước mọi entry của `a`. Iterator trả cả bản xoá `a@4`, cả `a@3` và `a@1` cũ hơn, rồi sang `b@2`.

Các phép tính ở trên:

```bash
python3 - <<'PY'
# lookup tag = (seq << 8) | kValueTypeForSeek(1); entries of 'a' in order
entries = [(4, 0), (3, 1), (1, 1)]
for seq in (4, 3, 2, 9):
    look = (seq << 8) | 1
    stop = next(((s, t) for s, t in entries if (s << 8) | t <= look), None)
    print("lookup 'a' seq %d: tag 0x%x, first entry with tag <= it: %s" % (seq, look, stop))
look0 = (3 << 8) | 0
stop0 = next(((s, t) for s, t in entries if (s << 8) | t <= look0), None)
print("seek 'a' seq 3 type 0: tag 0x%x, first entry with tag <= it: %s" % (look0, stop0))
print("kMaxSequenceNumber tag: 0x%x" % ((((1 << 56) - 1) << 8) | 1))
PY
# -> lookup 'a' seq 4: tag 0x401, first entry with tag <= it: (4, 0)
# -> lookup 'a' seq 3: tag 0x301, first entry with tag <= it: (3, 1)
# -> lookup 'a' seq 2: tag 0x201, first entry with tag <= it: (1, 1)
# -> lookup 'a' seq 9: tag 0x901, first entry with tag <= it: (4, 0)
# -> seek 'a' seq 3 type 0: tag 0x300, first entry with tag <= it: (1, 1)
# -> kMaxSequenceNumber tag: 0xffffffffffffff01
```

Dòng `walk` cho thấy `MemTableIterator` không ẩn bản nào. `key()` trả internal key và `value()` trả value của từng entry ([`db/memtable.cc` dòng 61-65](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L61-L65)). `Seek` của nó nhận internal key và thêm tiền tố độ dài bằng `EncodeKey` ([dòng 39-44](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L39-L44), [56](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L56)). Việc bỏ bản cũ và bản xoá khi duyệt là của iterator tầng database ([lsm.md mục 6.2](../../lsm/lsm.md#62-iterator)). Lúc flush, `BuildTable` cũng nhận đủ mọi bản qua iterator này (mục 4.5).

### 7.3. Số lần so sánh

Mỗi lần skip list so hai internal key, `InternalKeyComparator::Compare` gọi comparator của user key đúng một lần, rồi so tag nếu user key bằng nhau ([`db/dbformat.cc` dòng 47-63](https://github.com/google/leveldb/blob/1.23/db/dbformat.cc#L47-L63)). Đếm số lần gọi comparator của user key vì vậy đếm được số lần so của skip list. Chương trình dưới đây bọc `BytewiseComparator()` bằng một comparator có biến đếm, rồi đo ba việc:

- `Add` 100000 key 16 ký tự hex, value 100 byte.
- `Seek` và `Get` cho 100000 key có và 100000 key không có.
- Một memtable thứ hai có thêm 10000 phiên bản của key `hot`, xen giữa các key khác. Chương trình tra `hot` ở sequence của từng phiên bản.

Chương trình kế thừa `leveldb::Comparator` nên build thêm `-fno-rtti`. Nó gọi `MemTable::Add` và `MemTable::Get` trong `libleveldb.a`, nên skip list chạy đúng bản Release.

<details>
<summary>Code</summary>

```cpp
// Counts user-key comparisons made by MemTable::Add and MemTable::Get, and
// shows that old versions of a key do not make Get slower. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     get_cost.cpp leveldb-1.23/build/libleveldb.a -o get_cost && ./get_cost
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "db/dbformat.h"
#include "db/memtable.h"
#include "leveldb/comparator.h"
#include "leveldb/iterator.h"
#include "leveldb/status.h"

// Wraps BytewiseComparator and counts every Compare call.
class count_cmp : public leveldb::Comparator {
 public:
  mutable uint64_t n = 0;
  const char* Name() const override { return base_->Name(); }
  int Compare(const leveldb::Slice& a, const leveldb::Slice& b) const override {
    n++;
    return base_->Compare(a, b);
  }
  void FindShortestSeparator(std::string* s,
                             const leveldb::Slice& l) const override {
    base_->FindShortestSeparator(s, l);
  }
  void FindShortSuccessor(std::string* k) const override {
    base_->FindShortSuccessor(k);
  }

 private:
  const leveldb::Comparator* base_ = leveldb::BytewiseComparator();
};

static const int N = 100000;

static std::string make_key(std::mt19937_64& gen) {
  char b[17];
  std::snprintf(b, sizeof(b), "%016llx",
                static_cast<unsigned long long>(gen()));
  return b;
}

int main() {
  std::mt19937_64 gen(20211);
  std::set<std::string> seen;
  std::vector<std::string> present, missing;
  while (present.size() < N) {
    std::string k = make_key(gen);
    if (seen.insert(k).second) present.push_back(k);
  }
  while (missing.size() < N) {
    std::string k = make_key(gen);
    if (seen.insert(k).second) missing.push_back(k);
  }
  std::string max_present;
  for (const std::string& k : present) max_present = std::max(max_present, k);
  int missing_after_max = 0;
  for (const std::string& k : missing) missing_after_max += (k > max_present);
  std::printf("keys: %d present, %d missing, largest present %s, missing keys above it %d\n",
              N, N, max_present.c_str(), missing_after_max);
  const std::string value(100, 'v');

  count_cmp cmp;
  leveldb::InternalKeyComparator icmp(&cmp);

  // Part 1: N distinct keys, sequence 1..N.
  leveldb::MemTable* mem = new leveldb::MemTable(icmp);
  mem->Ref();
  cmp.n = 0;
  uint64_t last_part = 0;
  for (int i = 0; i < N; i++) {
    if (i == N - 10000) last_part = cmp.n;
    mem->Add(i + 1, leveldb::kTypeValue, present[i], value);
  }
  last_part = cmp.n - last_part;
  std::printf("Add: %d keys, %llu user compares, %.3f per Add; last 10000 Adds %llu, %.3f per Add\n",
              N, static_cast<unsigned long long>(cmp.n),
              static_cast<double>(cmp.n) / N,
              static_cast<unsigned long long>(last_part),
              static_cast<double>(last_part) / 10000);

  leveldb::Iterator* it = mem->NewIterator();
  for (int part = 0; part < 2; part++) {
    const std::vector<std::string>& keys = part == 0 ? present : missing;
    uint64_t seek_cmp = 0, get_cmp = 0;
    int found = 0, valid = 0;
    for (const std::string& k : keys) {
      leveldb::LookupKey lkey(k, N);
      cmp.n = 0;
      it->Seek(lkey.internal_key());
      seek_cmp += cmp.n;
      valid += it->Valid();
      std::string v;
      leveldb::Status s;
      cmp.n = 0;
      if (mem->Get(lkey, &v, &s) && s.ok() && v == value) found++;
      get_cmp += cmp.n;
    }
    std::printf("Get %s keys at seq %d: found %d of %d, iterator valid after Seek %d\n",
                part == 0 ? "present" : "missing", N, found, N, valid);
    std::printf("  Seek: %llu compares, %.3f each; Get: %llu compares, %.3f each\n",
                static_cast<unsigned long long>(seek_cmp),
                static_cast<double>(seek_cmp) / N,
                static_cast<unsigned long long>(get_cmp),
                static_cast<double>(get_cmp) / N);
  }
  delete it;
  mem->Unref();

  // Part 2: same N keys plus 10000 versions of "hot", one after every 10 keys.
  mem = new leveldb::MemTable(icmp);
  mem->Ref();
  std::vector<uint64_t> hot_seq;
  uint64_t seq = 0;
  for (int i = 0; i < N; i++) {
    mem->Add(++seq, leveldb::kTypeValue, present[i], value);
    if (i % 10 == 9) {
      char v[32];
      std::snprintf(v, sizeof(v), "hot-v%05zu", hot_seq.size());
      mem->Add(++seq, leveldb::kTypeValue, "hot", v);
      hot_seq.push_back(seq);
    }
  }
  std::printf("\nsecond memtable: %llu entries, %zu versions of 'hot' (seq %llu..%llu)\n",
              static_cast<unsigned long long>(seq), hot_seq.size(),
              static_cast<unsigned long long>(hot_seq.front()),
              static_cast<unsigned long long>(hot_seq.back()));

  uint64_t total = 0;
  for (const std::string& k : present) {
    leveldb::LookupKey lkey(k, seq);
    std::string v;
    leveldb::Status s;
    cmp.n = 0;
    mem->Get(lkey, &v, &s);
    total += cmp.n;
  }
  std::printf("Get of the %d other keys at seq %llu: %.3f compares each\n", N,
              static_cast<unsigned long long>(seq),
              static_cast<double>(total) / N);

  struct probe { const char* what; uint64_t seq; };
  const probe probes[] = {{"latest seq", seq},
                          {"seq of version 0", hot_seq[0]},
                          {"seq of version 5000", hot_seq[5000]}};
  for (const probe& pr : probes) {
    leveldb::LookupKey lkey("hot", pr.seq);
    std::string v;
    leveldb::Status s;
    cmp.n = 0;
    bool r = mem->Get(lkey, &v, &s);
    std::printf("Get('hot', %s = %llu): %llu compares, returns %s, value '%s'\n",
                pr.what, static_cast<unsigned long long>(pr.seq),
                static_cast<unsigned long long>(cmp.n), r ? "true" : "false",
                v.c_str());
  }

  uint64_t sum = 0, lo = UINT64_MAX, hi = 0, bucket = 0;
  int right = 0;
  for (size_t j = 0; j < hot_seq.size(); j++) {
    leveldb::LookupKey lkey("hot", hot_seq[j]);
    std::string v;
    leveldb::Status s;
    cmp.n = 0;
    mem->Get(lkey, &v, &s);
    sum += cmp.n;
    lo = std::min<uint64_t>(lo, cmp.n);
    hi = std::max<uint64_t>(hi, cmp.n);
    bucket += cmp.n;
    char want[32];
    std::snprintf(want, sizeof(want), "hot-v%05zu", j);
    right += (v == want);
    if (j % 1000 == 999) {
      std::printf("  versions %5zu..%5zu (%4zu..%4zu newer versions sort before them): %.3f compares per Get\n",
                  j - 999, j, hot_seq.size() - 1 - (j - 999),
                  hot_seq.size() - 1 - j, static_cast<double>(bucket) / 1000);
      bucket = 0;
    }
  }
  std::printf("Get('hot') at the seq of each of the %zu versions: right version %d, compares avg %.3f min %llu max %llu\n",
              hot_seq.size(), right, static_cast<double>(sum) / hot_seq.size(),
              static_cast<unsigned long long>(lo),
              static_cast<unsigned long long>(hi));
  mem->Unref();
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  get_cost.cpp leveldb-1.23/build/libleveldb.a -o get_cost && ./get_cost
# -> keys: 100000 present, 100000 missing, largest present ffff6433e6d86386, missing keys above it 2
# -> Add: 100000 keys, 2794508 user compares, 27.945 per Add; last 10000 Adds 312992, 31.299 per Add
# -> Get present keys at seq 100000: found 100000 of 100000, iterator valid after Seek 100000
# ->   Seek: 3155353 compares, 31.554 each; Get: 3255353 compares, 32.554 each
# -> Get missing keys at seq 100000: found 0 of 100000, iterator valid after Seek 99998
# ->   Seek: 3153439 compares, 31.534 each; Get: 3253437 compares, 32.534 each
# ->
# -> second memtable: 110000 entries, 10000 versions of 'hot' (seq 11..110000)
# -> Get of the 100000 other keys at seq 110000: 31.197 compares each
# -> Get('hot', latest seq = 110000): 26 compares, returns true, value 'hot-v09999'
# -> Get('hot', seq of version 0 = 11): 22 compares, returns true, value 'hot-v00000'
# -> Get('hot', seq of version 5000 = 55011): 19 compares, returns true, value 'hot-v05000'
# ->   versions     0..  999 (9999..9000 newer versions sort before them): 29.270 compares per Get
# ->   versions  1000.. 1999 (8999..8000 newer versions sort before them): 27.683 compares per Get
# ->   versions  2000.. 2999 (7999..7000 newer versions sort before them): 23.580 compares per Get
# ->   versions  3000.. 3999 (6999..6000 newer versions sort before them): 21.497 compares per Get
# ->   versions  4000.. 4999 (5999..5000 newer versions sort before them): 23.834 compares per Get
# ->   versions  5000.. 5999 (4999..4000 newer versions sort before them): 29.166 compares per Get
# ->   versions  6000.. 6999 (3999..3000 newer versions sort before them): 24.067 compares per Get
# ->   versions  7000.. 7999 (2999..2000 newer versions sort before them): 25.512 compares per Get
# ->   versions  8000.. 8999 (1999..1000 newer versions sort before them): 24.746 compares per Get
# ->   versions  9000.. 9999 ( 999..   0 newer versions sort before them): 31.027 compares per Get
# -> Get('hot') at the seq of each of the 10000 versions: right version 10000, compares avg 26.038 min 10 max 57
```

</details>

Đọc output:

- **`Add`: 27.945 lần so mỗi `Add`, 31.299 ở 10000 `Add` cuối.** `Add` tìm chỗ chèn một lần (mục 4.4). Các `Add` đầu tìm trên memtable còn nhỏ, nên trung bình thấp hơn chi phí tìm trên memtable đầy.
- **`Seek` 31.554 lần so mỗi lần tìm.** Con số này cùng bậc với 30.309 ở mục 4.3, đo trên skip list $10^5$ key 64 bit.
- **`Get` bằng `Seek` cộng 1** với key có: lần so user key ở chỗ dừng. Với 100000 key không có, tổng số lần so của `Get` hơn `Seek` 99998 lần (3253437 - 3153439), không phải 100000. Dòng `keys` cho biết 2 key không có lớn hơn mọi key có, nên lần tìm của chúng hết list và `Get` không so thêm.
- **`Get('hot')` ở phiên bản mới nhất, phiên bản 0 và phiên bản 5000: 26, 22 và 19 lần so**, đều ra đúng phiên bản. Phiên bản 0 đứng sau 9999 phiên bản mới hơn, nhưng lần tìm đi qua chúng ở level cao như qua mọi node khác.
- **Theo nhóm 1000 phiên bản**, mỗi `Get` tốn 21.497 tới 31.027 lần so, không tăng theo số phiên bản mới hơn đứng trước. Trên cả 10000 phiên bản: trung bình 26.038, ít nhất 10, nhiều nhất 57, và lần nào cũng ra đúng phiên bản.

> **Số phiên bản cũ của một key không làm `Get` chậm đi.** `Get` không duyệt các phiên bản: lần tìm cận dưới nhảy thẳng tới phiên bản mà snapshot được thấy. Phiên bản cũ chỉ tốn bộ nhớ, tới khi memtable được flush và compaction bỏ chúng.

Các phép tính ở trên:

```bash
python3 - <<'PY'
import math
print("Add avg", 2794508 / 100000, "last 10000 Adds avg", 312992 / 10000)
print("Get - Seek, present:", 3255353 - 3155353, "missing:", 3253437 - 3153439)
print("per Get, present: %.5f missing: %.5f" % ((3255353 - 3155353) / 1e5, (3253437 - 3153439) / 1e5))
print("Seek present - Add avg: %.3f" % (31.554 - 27.945))
n = 100000
print("log2(n) = %.2f, log4(n) = %.2f, log4(n)/p with p=1/4 = %.1f" % (math.log2(n), math.log(n, 4), 4 * math.log(n, 4)))
b = [29.270, 27.683, 23.580, 21.497, 23.834, 29.166, 24.067, 25.512, 24.746, 31.027]
print("mean of the 10 buckets %.3f, min %.3f, max %.3f" % (sum(b) / 10, min(b), max(b)))
print("hot avg / other keys avg = %.3f" % (26.038 / 31.197))
PY
# -> Add avg 27.94508 last 10000 Adds avg 31.2992
# -> Get - Seek, present: 100000 missing: 99998
# -> per Get, present: 1.00000 missing: 0.99998
# -> Seek present - Add avg: 3.609
# -> log2(n) = 16.61, log4(n) = 8.30, log4(n)/p with p=1/4 = 33.2
# -> mean of the 10 buckets 26.038, min 21.497, max 31.027
# -> hot avg / other keys avg = 0.835
```

## 8. Immutable memtable

Khi `mem_` đầy và `imm_` đang trống, `MakeRoomForWrite` chuyển memtable ([`db/db_impl.cc` dòng 1360-1381](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1360-L1381)). Đoạn liên quan tới memtable là:

```cpp
      imm_ = mem_;
      has_imm_.store(true, std::memory_order_release);
      mem_ = new MemTable(internal_comparator_);
      mem_->Ref();
      force = false;  // Do not force another compaction if have room
      MaybeScheduleCompaction();
```

Từ lúc này memtable cũ là immutable memtable. Không writer nào chèn vào nó nữa, vì `InsertInto` chỉ nhận `mem_` (dòng 1239). Nó chỉ còn được đọc bởi `Get`, bởi iterator, và bởi job nền ghi nó ra một file table ([lsm.md mục 4.1](../../lsm/lsm.md#41-ghi-memtable-thành-table)). Nếu `mem_` mới lại đầy trước khi job đó xong, writer phải chờ, và log ghi dòng `Current memtable full; waiting...` ([dòng 1351-1355](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1351-L1355), [lsm.md mục 3.2](../../lsm/lsm.md#32-chuyển-memtable-và-chặn-ghi)).

`has_imm_` là bản atomic của câu hỏi "có `imm_` không". Compaction giữa các level thả mutex trong lúc gộp file ([dòng 913-914](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L913-L914)), và đọc `has_imm_` trước mỗi key để nhường chỗ cho việc flush `imm_` ([dòng 921-933](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L921-L933)). Writer đang chờ vì `imm_` nhờ vậy không phải chờ hết một compaction dài.

### 8.1. Đếm tham chiếu

`MemTable` đếm tham chiếu bằng một `int` thường ([`db/memtable.h` dòng 22-39](https://github.com/google/leveldb/blob/1.23/db/memtable.h#L22-L39)):

```cpp
  // MemTables are reference counted.  The initial reference count
  // is zero and the caller must call Ref() at least once.
  explicit MemTable(const InternalKeyComparator& comparator);

  MemTable(const MemTable&) = delete;
  MemTable& operator=(const MemTable&) = delete;

  // Increase reference count.
  void Ref() { ++refs_; }

  // Drop reference count.  Delete if no more references exist.
  void Unref() {
    --refs_;
    assert(refs_ >= 0);
    if (refs_ <= 0) {
      delete this;
    }
  }
```

Destructor là private, với comment "Private since only Unref() should be used to delete it" ([dòng 77](https://github.com/google/leveldb/blob/1.23/db/memtable.h#L77)). Memtable vì vậy chỉ bị huỷ khi tham chiếu cuối cùng được trả. Có năm loại chủ giữ tham chiếu. Số dòng trong bảng và đoạn dưới là của `db/db_impl.cc`:

<div align="center">

| Chủ giữ | Lấy tham chiếu | Trả tham chiếu |
|:---|:---|:---|
| `mem_` | `Ref()` ngay sau khi tạo, ở `DB::Open` (dòng 1503-1504) và khi chuyển memtable (dòng 1378-1379) | Khi chuyển, tham chiếu đi theo sang `imm_` (dòng 1376), không `Ref` hay `Unref` |
| `imm_` | Nhận lại tham chiếu của `mem_` | `CompactMemTable`, sau khi table đã ghi xong (dòng 573) |
| Một lần `DBImpl::Get` | Trước khi thả mutex (dòng 1130-1131) | Sau khi đọc xong và khoá lại mutex (dòng 1156-1157) |
| Iterator của database | `NewInternalIterator` (dòng 1086 và 1089) | `CleanupIteratorState`, chạy khi iterator bị xoá (dòng 1065-1073) |
| Memtable dựng lại từ log khi mở database | `RecoverLogFile`, ngay sau khi tạo ([dòng 440-443](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L440-L443)) | Sau khi ghi ra level 0: khi usage vượt `write_buffer_size` ([dòng 455-460](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L455-L460)) hay ở cuối hàm ([dòng 493-500](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L493-L500)). Với `reuse_logs`, tham chiếu đi theo sang `mem_` ([dòng 482-484](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L482-L484)) |

</div>

Destructor của `DBImpl` trả tham chiếu của `mem_` và `imm_` còn lại ([dòng 166-167](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L166-L167)). Đường khôi phục log đã được đo ở [lsm.md mục 4.4](../../lsm/lsm.md#44-flush-khi-mở-database).

`refs_` không phải atomic, nhưng trong `DBImpl` mọi `Ref` và `Unref` đều chạy khi giữ mutex của database, trừ ở destructor. `Get` khoá ở [dòng 1118](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1118) và khoá lại ở dòng 1150. `NewInternalIterator` khoá ở dòng 1080, `CleanupIteratorState` khoá đúng mutex đó qua `state->mu`. `CompactMemTable` và `MakeRoomForWrite` đều `AssertHeld()` ngay đầu hàm. `DB::Open` giữ mutex trong lúc khôi phục, và `RecoverLogFile` cũng `AssertHeld()` ([dòng 401](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L401)). Destructor khoá mutex, chờ hết job nền, thả mutex, rồi mới `Unref` ([dòng 152-167](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L152-L167)). Lúc đó không còn job nền nào, và iterator phải được xoá trước database ([`include/leveldb/db.h` dòng 95](https://github.com/google/leveldb/blob/1.23/include/leveldb/db.h#L95)). Chỉ phần đọc memtable chạy không lock, và lúc đó tham chiếu đang giữ memtable sống. Đây là điều kiện thứ hai của skip list ở mục 6: skip list không bị huỷ khi còn reader.

### 8.2. Vòng đời qua một lần flush

Chương trình dưới đây theo dõi ba memtable M1, M2, M3 qua một lần flush. Nó dùng cùng ca với [lsm.md mục 3.2](../../lsm/lsm.md#32-chuyển-memtable-và-chặn-ghi): key 16 byte, value 4096 byte, `write_buffer_size` 65536, nên mỗi memtable chứa 15 entry (mục 5.2). Một `EnvWrapper` giữ lại job nền, và thread chính tự chạy từng job bằng `run_one()`. Một `operator delete` thay thế báo lúc đối tượng M1 và 16 block arena của nó thật sự bị free. Chương trình đọc `refs_` khi giữ mutex của database, đúng như LevelDB. Nó build thêm `-fno-rtti` vì lớp giữ job kế thừa `EnvWrapper` (mục 5.2), và `-DNDEBUG` vì nó đọc `versions_`, thành viên nằm sau `snapshots_` trong `DBImpl` ([`db/db_impl.h` dòng 189-200](https://github.com/google/leveldb/blob/1.23/db/db_impl.h#L189-L200)). Không có `-DNDEBUG`, `SnapshotImpl` có thêm thành viên `list_` ([`db/snapshot.h` dòng 34-36](https://github.com/google/leveldb/blob/1.23/db/snapshot.h#L34-L36)), và `snapshots_` chứa một `SnapshotImpl` làm head ([dòng 90](https://github.com/google/leveldb/blob/1.23/db/snapshot.h#L90)). Mọi thành viên sau `snapshots_` vì vậy lệch 8 byte so với `libleveldb.a` bản Release. Các bước:

1. Mở database.
2. 15 `Put` lấp đầy M1, `Put` thứ 16 chuyển sang M2.
3. Ghi đè key 1, xoá key 2, rồi đọc key 1, 2, 3 từ `mem_`, `imm_` và từ database.
4. Tạo một iterator.
5. Một thread writer ghi tiếp cho tới khi phải chờ.
6. Chạy job đang giữ: flush M1.
7. Duyệt iterator cũ, rồi đọc key 3 lần nữa.
8. Xoá iterator.
9. Chạy hết job rồi đóng database.

Lần chạy với đối số `noiter` làm như vậy nhưng không có iterator.

<details>
<summary>Code</summary>

```cpp
// imm.cpp: life of an immutable memtable in LevelDB 1.23. Reference counts
// (MemTable::refs_), DB::Get reading mem_ then imm_, an iterator keeping the
// flushed memtable alive, and when the arena memory goes back to malloc.
// Background jobs are held by an EnvWrapper and run by main via run_one().
// Build (one command line) and run, then run again with "noiter":
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DNDEBUG
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include imm.cpp leveldb-1.23/build/libleveldb.a
//     -o imm && ./imm | cat && ./imm noiter | cat
// stdout is a pipe on purpose: the absolute uordblks values depend on it.
// -fno-rtti and -DNDEBUG match the Release libleveldb.a:
// it has no RTTI, and without NDEBUG SnapshotImpl gets an extra list_
// member (db/snapshot.h:34-36), which shifts DBImpl::versions_ by 8 bytes.
#include <dirent.h>
#include <malloc.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "leveldb/cache.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

// Read DBImpl::mem_, imm_, mutex_, writers_ and MemTable::refs_, arena_
// (all private) to print the state LevelDB keeps.
#define private public
#include "db/db_impl.h"
#include "db/memtable.h"
#undef private
#include "db/version_set.h"

using leveldb::MemTable;

// Free watch: replaced global delete reports frees of watched pointers.
// Tag i < 8 is memtable object Mi+1, tag 8 is an arena block of M1.
static std::atomic<void*> watch_ptr[64];
static int watch_tag[64];
static std::atomic<int> watch_n{0};
static std::atomic<int> freed[9];

static void watch(void* p, int tag) {
  int n = watch_n.load(std::memory_order_relaxed);
  watch_ptr[n] = p;
  watch_tag[n] = tag;
  watch_n.store(n + 1, std::memory_order_release);
}

// While counting, every free is tallied by its malloc chunk size.
static std::atomic<bool> counting{false};
static size_t all_frees, all_chunks, max_other;

static void note_free(void* p) {
  if (p == nullptr) return;
  int tag = -1;
  int n = watch_n.load(std::memory_order_acquire);
  for (int i = 0; i < n; i++) {
    void* w = p;
    if (watch_ptr[i].compare_exchange_strong(w, nullptr)) {
      tag = watch_tag[i];
      freed[tag]++;
    }
  }
  if (counting.load(std::memory_order_relaxed)) {
    size_t c = malloc_usable_size(p) + 8;  // chunk size = usable + header
    all_frees++;
    all_chunks += c;
    if (tag != 8 && c > max_other) max_other = c;
  }
}

void* operator new(size_t n) {
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc();
}
void* operator new[](size_t n) {
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc();
}
// noinline: keeps -Wmismatched-new-delete quiet; new and delete both
// use malloc and free here.
__attribute__((noinline)) void operator delete(void* p) noexcept {
  note_free(p);
  std::free(p);
}
__attribute__((noinline)) void operator delete[](void* p) noexcept {
  note_free(p);
  std::free(p);
}
__attribute__((noinline)) void operator delete(void* p, size_t) noexcept {
  note_free(p);
  std::free(p);
}
__attribute__((noinline)) void operator delete[](void* p, size_t) noexcept {
  note_free(p);
  std::free(p);
}

// Env that keeps background jobs in a queue until main runs them.
struct hold_env : leveldb::EnvWrapper {
  hold_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  std::mutex mu;
  std::deque<std::pair<void (*)(void*), void*>> jobs;
  int ran = 0;

  void Schedule(void (*f)(void*), void* a) override {
    std::lock_guard<std::mutex> l(mu);
    jobs.emplace_back(f, a);
  }
  size_t held() {
    std::lock_guard<std::mutex> l(mu);
    return jobs.size();
  }
  bool run_one() {
    std::pair<void (*)(void*), void*> j;
    {
      std::lock_guard<std::mutex> l(mu);
      if (jobs.empty()) return false;
      j = jobs.front();
      jobs.pop_front();
      ran++;
    }
    j.first(j.second);
    return true;
  }
};

// Logger that counts "Current memtable full; waiting" lines.
struct count_logger : leveldb::Logger {
  std::atomic<int> waiting{0};
  void Logv(const char* format, std::va_list ap) override {
    char buf[512];
    std::vsnprintf(buf, sizeof(buf), format, ap);
    if (std::strstr(buf, "Current memtable full; waiting")) waiting++;
  }
};

static leveldb::DB* db;
static leveldb::DBImpl* impl;
static hold_env* env;
static std::vector<MemTable*> tables;  // M1, M2, M3 in order of appearance

static bool alive(int i) { return freed[i].load() == 0; }

static std::string name(MemTable* m) {
  if (m == nullptr) return "none";
  for (size_t i = 0; i < tables.size(); i++) {
    if (tables[i] == m && alive(i)) return "M" + std::to_string(i + 1);
  }
  tables.push_back(m);
  watch(m, tables.size() - 1);
  return "M" + std::to_string(tables.size());
}

static std::string key(int i) {
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016x", i);
  return buf;
}

// Sorted numbers of the .log and .ldb files in db, e.g. "4,6".
static std::string list_files(const char* ext) {
  std::vector<std::string> v;
  DIR* d = opendir("db");
  while (dirent* e = readdir(d)) {
    std::string f = e->d_name;
    if (f.size() > 4 && f.compare(f.size() - 4, 4, ext) == 0) {
      v.push_back(std::to_string(std::stoi(f.substr(0, f.size() - 4))));
    }
  }
  closedir(d);
  std::sort(v.begin(), v.end(), [](const std::string& a, const std::string& b) {
    return std::stoi(a) < std::stoi(b);
  });
  std::string r;
  for (const std::string& x : v) r += (r.empty() ? "" : ",") + x;
  return "[" + r + "]";
}

static void print_state(const char* step) {
  std::string usage;
  db->GetProperty("leveldb.approximate-memory-usage", &usage);
  std::string logs = list_files(".log"), ldbs = list_files(".ldb");
  impl->mutex_.Lock();
  std::string mem = name(impl->mem_), imm = name(impl->imm_);
  std::printf("[%s] mem_=%s imm_=%s", step, mem.c_str(), imm.c_str());
  for (size_t i = 0; i < tables.size(); i++) {
    if (!alive(i)) {
      std::printf(" M%zu=freed", i + 1);
      continue;
    }
    std::printf(" M%zu(refs=%d,usage=%zu)", i + 1, tables[i]->refs_,
                tables[i]->ApproximateMemoryUsage());
  }
  leveldb::VersionSet::LevelSummaryStorage tmp;
  std::printf("\n    approximate-memory-usage=%s cache=%zu last_seq=%llu"
              " log=%s ldb=%s %s jobs=%zu\n",
              usage.c_str(), impl->options_.block_cache->TotalCharge(),
              (unsigned long long)impl->versions_->LastSequence(),
              logs.c_str(), ldbs.c_str(), impl->versions_->LevelSummary(&tmp),
              env->held());
  impl->mutex_.Unlock();
}

static std::string show(bool hit, const leveldb::Status& s,
                        const std::string& v) {
  std::string r = hit ? "true \"" : "false \"";
  r += s.ToString() + "\"";
  if (hit && s.ok()) r += " " + v.substr(0, 1);
  return r;
}

static std::string show_db(const leveldb::Status& s, const std::string& v) {
  return s.ok() ? "\"OK\" " + v.substr(0, 1) : "\"" + s.ToString() + "\"";
}

static void read_layers(int i, const char* mem, const char* imm) {
  leveldb::LookupKey lk(key(i), impl->versions_->LastSequence());
  std::string v1, v2, v3;
  leveldb::Status s1, s2;
  bool h1 = impl->mem_->Get(lk, &v1, &s1);
  bool h2 = impl->imm_->Get(lk, &v2, &s2);
  leveldb::Status s3 = db->Get(leveldb::ReadOptions(), key(i), &v3);
  std::printf("    key %d: mem_(%s)->Get=%s | imm_(%s)->Get=%s | db->Get=%s\n", i,
              mem, show(h1, s1, v1).c_str(), imm, show(h2, s2, v2).c_str(),
              show_db(s3, v3).c_str());
}

int main(int argc, char** argv) {
  // "noiter": same steps without the iterator of steps 4, 7 and 8.
  const bool use_iter = !(argc > 1 && std::strcmp(argv[1], "noiter") == 0);
  const std::string val_a(4096, 'a'), val_b(4096, 'b');
  env = new hold_env;
  count_logger* logger = new count_logger;
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.write_buffer_size = 65536;
  opt.compression = leveldb::kNoCompression;
  opt.info_log = logger;
  opt.env = env;
  leveldb::DestroyDB("db", opt);
  leveldb::WriteOptions wo;

  // 1. Open.
  leveldb::Status s = leveldb::DB::Open(opt, "db", &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  impl = static_cast<leveldb::DBImpl*>(db);
  std::printf("mode=%s key 1=\"%s\" value=4096 bytes\n",
              use_iter ? "iterator" : "noiter", key(1).c_str());
  print_state("1 open");

  // 2. 15 Puts fill M1, Put 16 switches to M2.
  for (int i = 1; i <= 15; i++) db->Put(wo, key(i), val_a);
  print_state("2 after 15 Puts");
  db->Put(wo, key(16), val_a);
  print_state("2 after Put 16");

  // 3. Overwrite key 1, delete key 2 (both into M2), then read each layer.
  db->Put(wo, key(1), val_b);
  db->Delete(wo, key(2));
  print_state("3 after overwrite+delete");
  for (int i = 1; i <= 3; i++) read_layers(i, "M2", "M1");

  // 4. An iterator takes a reference on mem_ and imm_.
  leveldb::Iterator* it = nullptr;
  if (use_iter) {
    it = db->NewIterator(leveldb::ReadOptions());
    print_state("4 after NewIterator");
  }

  // Watch the arena blocks of M1 from now on.
  MemTable* m1 = tables[0];
  const size_t m1_usage = m1->ApproximateMemoryUsage();
  const size_t nblocks = m1->arena_.blocks_.size();
  size_t usable = 0;
  for (char* b : m1->arena_.blocks_) {
    usable += malloc_usable_size(b);
    watch(b, 8);
  }

  // 5. Writer fills M2; the next Put waits because M1 is not flushed.
  std::atomic<int> done{0};
  std::atomic<bool> stop{false};
  std::thread writer([&] {
    for (int i = 17; !stop.load(); i++) {
      db->Put(wo, key(i), val_a);
      done++;
    }
  });
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (logger->waiting.load() == 0 &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  impl->mutex_.Lock();
  size_t queued = impl->writers_.size();
  impl->mutex_.Unlock();
  std::printf("[5 writer] waiting lines=%d, Puts done=%d, writers_ queued=%zu\n",
              logger->waiting.load(), done.load(), queued);
  print_state("5 writer waiting");

  // 6. Run the held job: flush M1. The writer then switches M2 -> imm_.
  stop = true;
  env->run_one();
  writer.join();
  std::printf("[6 writer] Puts done=%d, waiting lines=%d\n", done.load(),
              logger->waiting.load());
  std::printf("    M1 object freed=%d, M1 arena blocks freed=%d of %zu\n",
              freed[0].load(), freed[8].load(), nblocks);
  print_state("6 after flush of M1");

  // 7. The old iterator still reads M1 from memory; a new read uses the file.
  if (use_iter) {
    int n = 0;
    std::string seen;
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      n++;
      int k = std::stoi(it->key().ToString(), nullptr, 16);
      seen += " " + std::to_string(k) + ":" + it->value().ToString().substr(0, 1);
    }
    std::printf("[7 iterator] %d entries:%s\n", n, seen.c_str());
    it->Seek(key(3));
    std::printf("    Seek(key 3) -> key %d value %s status \"%s\"\n",
                std::stoi(it->key().ToString(), nullptr, 16),
                it->value().ToString().substr(0, 1).c_str(),
                it->status().ToString().c_str());
  }
  std::printf("[7 new read]\n");
  read_layers(3, "M3", "M2");

  // 8. Delete the iterator: last reference to M1 goes, arena blocks freed.
  if (use_iter) {
    std::printf("[8 before] M1 refs=%d usage=%zu blocks=%zu usable=%zu "
                "chunks=%zu\n",
                m1->refs_, m1_usage, nblocks, usable, usable + 8 * nblocks);
    struct mallinfo2 before = mallinfo2();
    counting = true;
    delete it;
    counting = false;
    struct mallinfo2 after = mallinfo2();
    std::printf("[8 delete it] uordblks %zu -> %zu, drop=%zd\n",
                before.uordblks, after.uordblks,
                (ssize_t)(before.uordblks - after.uordblks));
    std::printf("    M1 object freed=%d, M1 arena blocks freed=%d of %zu\n",
                freed[0].load(), freed[8].load(), nblocks);
    std::printf("    all frees in delete it: %zu chunks, %zu bytes; "
                "other chunks: %zu, %zu bytes, largest %zu\n",
                all_frees, all_chunks, all_frees - nblocks,
                all_chunks - (usable + 8 * nblocks), max_other);
    print_state("8 after delete it");
  }

  // 9. Run every held job (a job may schedule another), then close.
  while (env->run_one()) {
  }
  print_state("9 jobs drained");
  std::printf("[9] jobs run in total=%d\n", env->ran);
  delete db;
  delete logger;
  delete env;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DNDEBUG -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include imm.cpp leveldb-1.23/build/libleveldb.a -o imm && ./imm | cat && ./imm noiter | cat
# -> mode=iterator key 1="0000000000000001" value=4096 bytes
# -> [1 open] mem_=M1 imm_=none M1(refs=1,usage=4104)
# ->     approximate-memory-usage=4104 cache=0 last_seq=0 log=[3] ldb=[] files[ 0 0 0 0 0 0 0 ] jobs=0
# -> [2 after 15 Puts] mem_=M1 imm_=none M1(refs=1,usage=66069)
# ->     approximate-memory-usage=66069 cache=0 last_seq=15 log=[3] ldb=[] files[ 0 0 0 0 0 0 0 ] jobs=0
# -> [2 after Put 16] mem_=M2 imm_=M1 M1(refs=1,usage=66069) M2(refs=1,usage=8235)
# ->     approximate-memory-usage=74304 cache=0 last_seq=16 log=[3,4] ldb=[] files[ 0 0 0 0 0 0 0 ] jobs=1
# -> [3 after overwrite+delete] mem_=M2 imm_=M1 M1(refs=1,usage=66069) M2(refs=1,usage=12366)
# ->     approximate-memory-usage=78435 cache=0 last_seq=18 log=[3,4] ldb=[] files[ 0 0 0 0 0 0 0 ] jobs=1
# ->     key 1: mem_(M2)->Get=true "OK" b | imm_(M1)->Get=true "OK" a | db->Get="OK" b
# ->     key 2: mem_(M2)->Get=true "NotFound: " | imm_(M1)->Get=true "OK" a | db->Get="NotFound: "
# ->     key 3: mem_(M2)->Get=false "OK" | imm_(M1)->Get=true "OK" a | db->Get="OK" a
# -> [4 after NewIterator] mem_=M2 imm_=M1 M1(refs=2,usage=66069) M2(refs=2,usage=12366)
# ->     approximate-memory-usage=78435 cache=0 last_seq=18 log=[3,4] ldb=[] files[ 0 0 0 0 0 0 0 ] jobs=1
# -> [5 writer] waiting lines=1, Puts done=13, writers_ queued=1
# -> [5 writer waiting] mem_=M2 imm_=M1 M1(refs=2,usage=66069) M2(refs=2,usage=66069)
# ->     approximate-memory-usage=132138 cache=0 last_seq=31 log=[3,4] ldb=[] files[ 0 0 0 0 0 0 0 ] jobs=1
# -> [6 writer] Puts done=14, waiting lines=1
# ->     M1 object freed=0, M1 arena blocks freed=0 of 16
# -> [6 after flush of M1] mem_=M3 imm_=M2 M1(refs=1,usage=66069) M2(refs=2,usage=66069) M3(refs=1,usage=8235)
# ->     approximate-memory-usage=74304 cache=0 last_seq=32 log=[4,6] ldb=[5] files[ 0 0 1 0 0 0 0 ] jobs=1
# -> [7 iterator] 15 entries: 1:b 3:a 4:a 5:a 6:a 7:a 8:a 9:a 10:a 11:a 12:a 13:a 14:a 15:a 16:a
# ->     Seek(key 3) -> key 3 value a status "OK"
# -> [7 new read]
# ->     key 3: mem_(M3)->Get=false "OK" | imm_(M2)->Get=false "OK" | db->Get="OK" a
# -> [8 before] M1 refs=1 usage=66069 blocks=16 usable=66144 chunks=66272
# -> [8 delete it] uordblks 379248 -> 312976, drop=66272
# ->     M1 object freed=1, M1 arena blocks freed=16 of 16
# ->     all frees in delete it: 28 chunks, 67520 bytes; other chunks: 12, 1248 bytes, largest 240
# -> [8 after delete it] mem_=M3 imm_=M2 M1=freed M2(refs=1,usage=66069) M3(refs=1,usage=8235)
# ->     approximate-memory-usage=74304 cache=0 last_seq=32 log=[4,6] ldb=[5] files[ 0 0 1 0 0 0 0 ] jobs=1
# -> [9 jobs drained] mem_=M3 imm_=none M1=freed M2=freed M3(refs=1,usage=8235)
# ->     approximate-memory-usage=8235 cache=0 last_seq=32 log=[6] ldb=[5,7] files[ 0 1 1 0 0 0 0 ] jobs=0
# -> [9] jobs run in total=2
# -> mode=noiter key 1="0000000000000001" value=4096 bytes
# -> [1 open] mem_=M1 imm_=none M1(refs=1,usage=4104)
# ->     approximate-memory-usage=4104 cache=0 last_seq=0 log=[3] ldb=[] files[ 0 0 0 0 0 0 0 ] jobs=0
# -> [2 after 15 Puts] mem_=M1 imm_=none M1(refs=1,usage=66069)
# ->     approximate-memory-usage=66069 cache=0 last_seq=15 log=[3] ldb=[] files[ 0 0 0 0 0 0 0 ] jobs=0
# -> [2 after Put 16] mem_=M2 imm_=M1 M1(refs=1,usage=66069) M2(refs=1,usage=8235)
# ->     approximate-memory-usage=74304 cache=0 last_seq=16 log=[3,4] ldb=[] files[ 0 0 0 0 0 0 0 ] jobs=1
# -> [3 after overwrite+delete] mem_=M2 imm_=M1 M1(refs=1,usage=66069) M2(refs=1,usage=12366)
# ->     approximate-memory-usage=78435 cache=0 last_seq=18 log=[3,4] ldb=[] files[ 0 0 0 0 0 0 0 ] jobs=1
# ->     key 1: mem_(M2)->Get=true "OK" b | imm_(M1)->Get=true "OK" a | db->Get="OK" b
# ->     key 2: mem_(M2)->Get=true "NotFound: " | imm_(M1)->Get=true "OK" a | db->Get="NotFound: "
# ->     key 3: mem_(M2)->Get=false "OK" | imm_(M1)->Get=true "OK" a | db->Get="OK" a
# -> [5 writer] waiting lines=1, Puts done=13, writers_ queued=1
# -> [5 writer waiting] mem_=M2 imm_=M1 M1(refs=1,usage=66069) M2(refs=1,usage=66069)
# ->     approximate-memory-usage=132138 cache=0 last_seq=31 log=[3,4] ldb=[] files[ 0 0 0 0 0 0 0 ] jobs=1
# -> [6 writer] Puts done=14, waiting lines=1
# ->     M1 object freed=1, M1 arena blocks freed=16 of 16
# -> [6 after flush of M1] mem_=M3 imm_=M2 M1=freed M2(refs=1,usage=66069) M3(refs=1,usage=8235)
# ->     approximate-memory-usage=74304 cache=0 last_seq=32 log=[4,6] ldb=[5] files[ 0 0 1 0 0 0 0 ] jobs=1
# -> [7 new read]
# ->     key 3: mem_(M3)->Get=false "OK" | imm_(M2)->Get=false "OK" | db->Get="OK" a
# -> [9 jobs drained] mem_=M3 imm_=none M1=freed M2=freed M3(refs=1,usage=8235)
# ->     approximate-memory-usage=8235 cache=0 last_seq=32 log=[6] ldb=[5,7] files[ 0 1 1 0 0 0 0 ] jobs=0
# -> [9] jobs run in total=2
```

</details>

Output lấy khi stdout là pipe (`| cat`). Giá trị tuyệt đối của `uordblks` đổi theo đích stdout, còn mức giảm 66272 ở bước 8 thì không.

Đọc output theo từng bước:

- **Bước 1:** M1 có `refs=1` vì `DB::Open` gọi `Ref()` một lần. `usage=4104` là block của head node (mục 5.2).
- **Bước 2:** `Put` 16 chuyển memtable: `mem_=M2 imm_=M1`, thêm log 4, và một job flush được xếp. M1 vẫn `refs=1`, vì tham chiếu của `mem_` chỉ chuyển sang `imm_`.
- **Bước 3, key 1:** M2 trả `b`, nên `DBImpl::Get` dừng ở `mem_` dù M1 còn `a`.
- **Bước 3, key 2:** M2 trả `true` với `NotFound` vì có bản xoá. M1 vẫn có `a`, nhưng database trả `NotFound`: bản xoá trong memtable mới che value trong memtable cũ (mục 7.2).
- **Bước 3, key 3:** M2 trả `false`, nên `DBImpl::Get` hỏi tiếp `imm_` và M1 trả `a`.
- **Bước 4:** iterator lấy một tham chiếu trên mỗi memtable: M1 và M2 cùng `refs=2`.
- **Bước 5:** writer ghi 13 `Put` thì M2 đầy. `Put` thứ 14 phải chờ vì M1 chưa flush: `waiting lines=1` đếm đúng một dòng `Current memtable full; waiting...`. Lúc này hai memtable đầy chiếm 132138 byte, gần hai lần `write_buffer_size`.
- **Bước 6:** job ghi M1 ra file 5, rồi `CompactMemTable` trả tham chiếu của `imm_`. M1 từ `refs=2` xuống 1, không về 0, nên `M1 object freed=0` và chưa block nào bị free. Writer thức dậy và chuyển memtable lần nữa: `imm_=M2`, `mem_=M3`, và `Put` thứ 14 vào M3. File 5 nằm ở level 2 chứ không phải level 0, lý do ở [lsm.md mục 4.2](../../lsm/lsm.md#42-chọn-level-cho-file-mới).
- **Bước 6, property 74304:** property cộng block cache với `mem_` và `imm_` ([dòng 1431-1438](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1431-L1438)). Block cache còn rỗng (`cache=0`), nên 74304 là M2 cộng M3. 66069 byte của M1, memtable chỉ do iterator giữ, vẫn nằm trong heap mà không được đếm.
- **Bước 7:** iterator cũ thấy 15 entry. Key 3 tới 15 có value `a` từ M1, vì version mà iterator giữ chưa có file nào. Iterator tạo ở bước 4, sau 16 `Put`, một lần ghi đè và một lần xoá, nên snapshot của nó là sequence 18 (dòng `last_seq=18`). Các `Put` của writer ở bước 5 (key 17 trở đi) có sequence từ 19, nên iterator không thấy. Lần đọc mới của key 3 thì không thấy trong M3 và M2, và lấy `a` từ file 5.
- **Bước 8:** xoá iterator chạy `CleanupIteratorState`. M1 từ 1 về 0, `Unref` gọi `delete this`, và cả 16 block arena bị free trong cùng lời gọi.
- **Bước 9:** job thứ hai flush M2 ra file 7 và M2 bị huỷ. Chỉ còn M3 với 8235 byte.
- **`noiter`:** không có iterator, M1 bị huỷ ngay trong bước 6, lúc `CompactMemTable` trả tham chiếu cuối.

Các phép tính ở trên, kèm cỡ chunk `malloc` dùng ở mục 8.3:

```bash
cat > calc.py <<'PY'
# Recompute arena and malloc sizes without LevelDB code.
def varint_len(n):
    k = 1
    while n >= 128:
        n >>= 7
        k += 1
    return k

key, val = 16, 4096
ikey = key + 8
entry = varint_len(ikey) + ikey + varint_len(val) + val
dele = varint_len(ikey) + ikey + varint_len(0)
head = 4096
print("entry bytes (Put)", entry, "> 1024:", entry > 4096 // 4)
print("entry bytes (Delete)", dele, "> 1024:", dele > 4096 // 4)
usage = lambda big: (head + 8) + big * (entry + 8)
print("usage with 0/1/2/14/15 big entries:",
      [usage(b) for b in (0, 1, 2, 14, 15)], "limit 65536")
print("step 3 total M1+M2:", usage(15) + usage(2))
print("step 5 total M1+M2:", usage(15) + usage(15))
print("step 6 total M2+M3:", usage(15) + usage(1))
print("writer Puts into M2 before full:", 15 - 2)
raw = head + 15 * entry
print("M1 raw block bytes:", raw, "ApproximateMemoryUsage:", usage(15),
      "diff:", usage(15) - raw)

def chunk(n):  # glibc x86-64: request + 8, round up to 16, min 32
    return max(32, (n + 8 + 15) & ~15)

print("chunk(4096)", chunk(head), "chunk(4123)", chunk(entry))
chunks = chunk(head) + 15 * chunk(entry)
usable = sum(chunk(n) - 8 for n in [head] + [entry] * 15)
print("usable sum", usable, "chunk sum", chunks)
drop = 66272
print("drop - raw", drop - raw, "drop - usage", drop - usage(15))
print("malloc overhead per block", [(chunk(n) - n) for n in (head, entry)])
PY
python3 -I calc.py
# -> entry bytes (Put) 4123 > 1024: True
# -> entry bytes (Delete) 26 > 1024: False
# -> usage with 0/1/2/14/15 big entries: [4104, 8235, 12366, 61938, 66069] limit 65536
# -> step 3 total M1+M2: 78435
# -> step 5 total M1+M2: 132138
# -> step 6 total M2+M3: 74304
# -> writer Puts into M2 before full: 13
# -> M1 raw block bytes: 65941 ApproximateMemoryUsage: 66069 diff: 128
# -> chunk(4096) 4112 chunk(4123) 4144
# -> usable sum 66144 chunk sum 66272
# -> drop - raw 331 drop - usage 203
# -> malloc overhead per block [16, 21]
```

> **Iterator giữ memtable đã flush sống trong RAM.** Ở bước 6 và 7, heap có ba memtable: M1 chỉ do iterator giữ, M2 là `imm_`, M3 là `mem_`. Comment của `write_buffer_size` viết "Up to two write buffers may be held in memory at the same time" ([`include/leveldb/options.h` dòng 74-82](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L74-L82)). Iterator sống lâu giữ thêm memtable ngoài hai memtable đó, và property `leveldb.approximate-memory-usage` không thấy phần này.

### 8.3. Thời điểm trả bộ nhớ

Bộ nhớ của memtable trả về đúng lúc `Unref` cuối cùng chạy. `delete this` gọi destructor của `MemTable`, rồi destructor của `Arena` gọi `delete[]` cho từng block ([`util/arena.cc` dòng 14-18](https://github.com/google/leveldb/blob/1.23/util/arena.cc#L14-L18)). Trước lúc đó không byte nào của memtable được trả, kể cả khi nó đã được flush ra file.

Ở bước 8, chương trình đo `uordblks` của `mallinfo2()`, tổng byte mà `malloc` đang cho dùng. Nó giảm đúng 66272 byte. Đó là tổng cỡ chunk `malloc` của 16 block: block đầu 4096 byte nằm trong chunk 4112 byte, mỗi block entry 4123 byte nằm trong chunk 4144 byte. Ba con số cho cùng 16 block khác nhau một chút:

<div align="center">

| Đại lượng | Byte | Cách tính |
|:---|---:|:---|
| Byte của các block | 65941 | 4096 + 15 × 4123 |
| `ApproximateMemoryUsage()` | 66069 | Cộng thêm 8 byte mỗi block (mục 5.1) |
| Chunk `malloc` | 66272 | Cộng header 8 byte, làm tròn lên bội của 16 ([`request2size`](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L1331-L1334)) |

</div>

Lần xoá iterator ở bước 8 còn free thêm 12 chunk nhỏ, trong đó có đối tượng `MemTable` của M1, nhưng `uordblks` không giảm vì chúng. Chunk nhỏ được free vào tcache, bộ đệm chunk riêng của từng thread trong glibc, mà `mallinfo2` vẫn tính là đang dùng: `int_mallinfo` chỉ coi chunk ở top, fastbin và các bin thường là trống ([`malloc/malloc.c` dòng 5162-5200](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c#L5162-L5200)). Mặc định tcache nhận request tới 1032 byte và giữ tối đa 7 chunk mỗi cỡ (tunable `glibc.malloc.tcache_max` và `glibc.malloc.tcache_count`, [glibc 2.35 manual, mục 38.2](https://sourceware.org/glibc/manual/2.35/html_node/Memory-Allocation-Tunables.html)). Request 4096 và 4123 byte của block arena lớn hơn 1032, nên block không vào tcache và hiện ra trọn vẹn trong `uordblks`. Cơ chế tcache sẽ viết ở `memory/malloc/`.

Lab chỉ đo phía `malloc`. Chunk đã free có được trả về hệ điều hành hay không là việc của glibc, nằm ngoài note này.

## 9. Sai lầm thường gặp

- **Nghĩ `write_buffer_size` đếm byte key và value.** Nó so với bộ nhớ arena, gồm cả node skip list, đệm và phần block bị bỏ. Với key 16 byte và value 10 byte, memtable 4 MiB chỉ chứa 1849094 byte người dùng (mục 5.4).
- **Chọn value để entry nằm ngay dưới 1024 byte.** Mỗi block 4096 byte chỉ chứa ba entry như vậy, và gần 1000 byte cuối block bị bỏ. Value 990 byte cho 3067 entry, value 1000 byte cho 3981 entry (mục 5.4).
- **Nghĩ `Delete` làm memtable nhỏ đi.** `Delete` thêm một entry mới cùng một node. Với key 16 byte, 1000 lần `Delete` lấy thêm 50520 byte arena và làm usage tăng 12 block, tức 49248 byte. Bản cũ vẫn nằm nguyên trong arena (mục 4.5, 5.2).
- **Duyệt ngược memtable bằng `Prev` như duyệt xuôi.** Node không có con trỏ ngược, nên mỗi `Prev` là một lần tìm mới từ head: 30.318 lần so mỗi bước, trong khi `Next` không so lần nào (mục 4.3).
- **Gọi `SkipList::Insert` từ hai thread không lock.** List có chu trình, cả hai thread treo hay crash. Khoá riêng arena vẫn để lại mất key, sai thứ tự và crash (mục 6.4). LevelDB chỉ an toàn nhờ hàng đợi writer (mục 6.1).
- **Công bố node bằng store `relaxed` vì trên x86 vẫn chạy đúng.** Theo C++ đó là data race: ThreadSanitizer báo 10 tới 12 warning mỗi lần chạy, và compiler hay CPU ARM64 được phép làm reader thấy node chưa khởi tạo xong (mục 6.2).
- **Giữ iterator lâu sau khi memtable đã flush.** Iterator giữ tham chiếu, nên memtable cũ không được giải phóng. Ở lab mục 8.2, 66069 byte của memtable đã flush vẫn nằm trong heap tới khi iterator bị xoá.
- **Tin `leveldb.approximate-memory-usage` là toàn bộ RAM của memtable.** Property cộng block cache với `mem_` và `imm_`, không thấy memtable do iterator giữ (mục 8.2). Nó cũng không tính phần làm tròn của `malloc`: 16 block 66069 byte chiếm 66272 byte chunk (mục 8.3).
- **Nghĩ nhiều phiên bản của một key làm `Get` chậm đi.** Lần tìm nhảy thẳng tới phiên bản mà snapshot thấy. Với 10000 phiên bản của cùng key, `Get` tốn trung bình 26.038 lần so (mục 7.3).
- **Gọi `MemTable::Add` trực tiếp với type khác 0 và 1.** `Get` gặp entry đó thì trả `false` với status `OK`, không báo lỗi gì, và `DBImpl::Get` đi tiếp xuống các level (mục 7.2). Đường ghi qua `WriteBatch` chặn được ca này.

## 10. Tóm tắt nhanh (cheat sheet)

- **Entry**: `varint32(klen + 8) | user key | tag 8 byte | varint32(vlen) | value`, với tag là `(sequence << 8) | type`. `Delete` là entry type 0, value rỗng. Memtable không kiểm entry của chính nó.
- **Skip list**: `kMaxHeight = 12`. Chiều cao tăng thêm 1 với xác suất 1/4, từ `Random` có seed cố định `0xdeadbeef`, nên chỉ phụ thuộc thứ tự chèn. Node cao $h$ chiếm $16 + 8(h-1)$ byte, head 104 byte. Không có hàm xoá, không có con trỏ ngược.
- **Tìm**: `FindGreaterOrEqual` đi từ head ở level cao nhất. Null coi như lớn hơn mọi key và không tốn lần so. Một lần tìm tốn khoảng $1.7$ tới $1.8 \log_2 n$ lần so, dưới cận số lần so $L(n)/p + 1/(1-p) + 1$ của Pugh. `Next` không so lần nào, `Prev` là một lần tìm mới.
- **Chèn**: một lần tìm điền `prev[]`. Node mới cao hơn `max_height_` thì `prev` của level mới là head. Nối từ level 0 lên: `next_[i]` của node mới trước, rồi store release vào `prev[i]`.
- **Arena**: block 4096 byte. Entry cấp không căn lề, node căn 8. Object lớn hơn 1024 byte không vừa block hiện tại thì có block riêng, block hiện tại giữ nguyên. Object nhỏ hơn thì mở block 4096 byte mới, phần còn lại bị bỏ. Mỗi block cộng cỡ của nó và 8 byte vào `MemoryUsage()`. Memtable rỗng là 4104 byte.
- **Cỡ memtable**: `write_buffer_size` mặc định 4 MiB, kẹp trong 64 KiB tới 1 GiB. `MakeRoomForWrite` kiểm usage không quá giới hạn trước mỗi nhóm ghi. Key 16 byte và value 4096 byte cho đúng 15 entry ở giới hạn 65536.
- **Đồng thời**: chỉ writer đứng đầu hàng đợi chèn memtable, sau khi đã thả mutex. Reader lấy tham chiếu và snapshot dưới mutex rồi đọc không lock, nên bỏ qua entry của batch đang chèn. `next_` dùng store release và load acquire, `max_height_` dùng relaxed, arena chỉ writer đụng tới.
- **Get**: `LookupKey` là varint, user key và tag mang type 1. Lần tìm dừng ở entry mới nhất có sequence không quá snapshot. Cùng user key và type 1 thì trả value, type 0 thì trả `NotFound`, còn lại trả `false` để hỏi tiếp `imm_` và các level.
- **Vòng đời**: `refs_` bắt đầu từ 0. `mem_`, mỗi lần `Get` và mỗi iterator giữ một tham chiếu. Tham chiếu của `mem_` chuyển sang `imm_`, và `CompactMemTable` trả nó sau khi flush. Trong `DBImpl`, mọi `Ref` và `Unref` chạy dưới mutex, trừ ở destructor của `DBImpl`, sau khi job nền đã xong. Bộ nhớ chỉ trả về ở `Unref` cuối, cả arena một lần.

## 11. Nguồn tham khảo

- W. Pugh, *Skip Lists: A Probabilistic Alternative to Balanced Trees*, Communications of the ACM 33(6), 1990, trang 668-676. Dùng các đoạn "Insertion and Deletion Algorithms", "Determining MaxLevel", "Analysis of expected search cost", "Number of comparisons" và "Constant factors". [doi.org](https://doi.org/10.1145/78973.78977)
- P. O'Neil, E. Cheng, D. Gawlick, E. O'Neil, *The Log-Structured Merge-Tree (LSM-Tree)*, Acta Informatica 33(4), 1996, mục 2 và 2.1 về thành phần C0 trong bộ nhớ. [doi.org](https://doi.org/10.1007/s002360050048)
- F. Chang, J. Dean, S. Ghemawat và cộng sự, *Bigtable: A Distributed Storage System for Structured Data*, OSDI 2006, mục 5.3 về memtable. [usenix.org](https://www.usenix.org/conference/osdi-06/bigtable-distributed-storage-system-structured-data)
- Google, *LevelDB*, mã nguồn tag `1.23` (commit `99b3c03b`), 2021. Dùng nhiều nhất: `db/memtable.h`, `db/memtable.cc`, `db/skiplist.h`, `util/arena.h`, `util/arena.cc`, `util/random.h`, `db/dbformat.h`, `db/dbformat.cc`, `db/write_batch.cc`, `include/leveldb/options.h`, và `db/db_impl.cc` về đường ghi, `Get`, chuyển memtable, iterator và flush. [github.com](https://github.com/google/leveldb/tree/1.23)
- J. Dean, S. Ghemawat, *leveldb* (`doc/impl.md`), bản ở tag `1.23`, 2021, mục "Log files" và "Level 0". [impl.md](https://github.com/google/leveldb/blob/1.23/doc/impl.md)
- cppreference.com, *std::memory_order*, mục "Release-Acquire ordering", và *Multi-threaded executions and data races*, mục "Data races", truy cập 2026-12-16. [memory_order](https://en.cppreference.com/w/cpp/atomic/memory_order), [multithread](https://en.cppreference.com/w/cpp/language/multithread)
- Free Software Foundation, *Using the GNU Compiler Collection*, bản 11.4.0, 2023, mục 3.12 "Program Instrumentation Options" về `-fsanitize=thread`. [gcc.gnu.org](https://gcc.gnu.org/onlinedocs/gcc-11.4.0/gcc/Instrumentation-Options.html)
- Dự án google/sanitizers, issue 1716 *Thread Sanitizer FATAL error on kernel version 6.6.6-x*, 2023-2024, comment của thurstond về số bit ngẫu nhiên của ASLR mà TSan chịu được. [github.com](https://github.com/google/sanitizers/issues/1716)
- Free Software Foundation, *The GNU C Library Reference Manual*, bản 2.35, 2022, mục 3.2.3.6 "Allocating Aligned Memory Blocks" và mục 38.2 "Memory Allocation Tunables" (`glibc.malloc.tcache_max`, `glibc.malloc.tcache_count`). [Aligned-Memory-Blocks](https://sourceware.org/glibc/manual/2.35/html_node/Aligned-Memory-Blocks.html), [Memory-Allocation-Tunables](https://sourceware.org/glibc/manual/2.35/html_node/Memory-Allocation-Tunables.html)
- GNU C Library, mã nguồn tag `glibc-2.35`, 2022, `malloc/malloc.c`: macro `request2size` và hàm `int_mallinfo`. [github.com](https://github.com/bminor/glibc/blob/glibc-2.35/malloc/malloc.c)
