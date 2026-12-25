# LSM-tree (LevelDB)

> Note này đọc sau [storage.md](../storage/storage.md), note về cách LevelDB đặt dữ liệu lên đĩa, và sau [btree.md](../../sqlite/btree/btree.md), note về B-tree của SQLite. Mục 2.1 so cách LSM-tree ghi nối đuôi với cách B-tree sửa page tại chỗ. Ở đây là cấu trúc LSM-tree của LevelDB 1.23 và các thuật toán chạy trên nó: hàng đợi ghi và chuyển memtable, flush, level và version, đường đọc, compaction. Cấu trúc bên trong memtable viết ở [memtable.md](../storage/memtable/memtable.md), bố cục một file table ở [sstable.md](../storage/sstable/sstable.md). Mục 8 là cách Chromium dùng LevelDB cho Local Storage.
>
> Điều đáng ngạc nhiên nhất: xoá hết key của một dải rồi chạy compaction, table không còn byte nào của các key đó, nhưng MANIFEST và `LOG` vẫn còn key. Ở mục 8.3, batch xoá mọi key của một origin nằm một mình trong memtable. Sau `CompactRange(nullptr, nullptr)`, không table nào còn tên origin đó, nhưng MANIFEST còn 3 lần và `LOG` còn 2 lần. Mở lại với MANIFEST mới, tên đó vẫn còn 1 lần, trong compact pointer. Khi batch xoá nằm chung memtable với key khác, không file nào còn tên đó.
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, x86-64, g++ 11.4, cmake 3.25.2 và Python 3.10. CPU là Intel Core Ultra 7 165H. CPU 0 tới 11 thuộc 6 P-core, mỗi core hai luồng, và `lscpu -e` xếp chúng thành các cặp 0/5, 1/2, 3/4, 6/7, 8/9, 10/11. Lab đo thời gian ghim process lên P-core bằng `taskset`. Thư mục lab nằm trên ZFS (OpenZFS 2.2.2) trên NVMe. Máy dùng chung với việc khác nên không rảnh lúc đo: lab đo thời gian in tải trung bình, và ghi trung vị, min-max của ít nhất 5 lần chạy. LevelDB là source ở tag `1.23`, build bằng cmake bản Release, tắt test và benchmark, không có snappy và thư viện crc32c. Chương trình tạo table đặt `compression = kNoCompression`, nên cỡ file không phụ thuộc snappy. Chương trình kế thừa lớp của LevelDB build thêm `-fno-rtti` ([storage.md mục 8](../storage/storage.md#8-sai-lầm-thường-gặp)). Chromium đọc ở tag `155.0.8059.39`.

## 1. Ý chính cần nắm

> LevelDB không sửa dữ liệu tại chỗ. Mỗi lần ghi nối một record vào cuối log, rồi chèn vào memtable trong RAM. Memtable đầy thì được ghi ra một file table đã sắp theo key, và file đó không bao giờ bị sửa. Thread nền gộp các file xuống level sâu hơn và bỏ bản cũ, bản xoá (tombstone). Mỗi lần flush hay compaction tạo một version mới, tức một tập file mới của bảy level. `Get` đi từ dữ liệu mới nhất tới cũ nhất và dừng ở bản đầu tiên gặp, kể cả khi đó là bản xoá.

- **Là gì**: cấu trúc mà LevelDB dùng để tổ chức dữ liệu trong RAM và trên đĩa, cùng các thuật toán chạy trên nó. Note đi qua LSM-tree và cái giá của nó (mục 2), đường ghi (mục 3), flush (mục 4), level và version (mục 5), đường đọc (mục 6) và compaction (mục 7). Định dạng từng file ở [storage.md](../storage/storage.md).
- **Để làm gì**: ghi nhanh cả khi key ngẫu nhiên, vì mọi lần ghi xuống đĩa đều tuần tự: nối vào cuối log, hay viết trọn một file table. Cái giá là ba loại khuếch đại (mục 2.3). Ở mục 7.4, ghi 64 MiB key ngẫu nhiên làm LevelDB ghi ra table tổng cộng 3.135 lần cỡ dữ liệu, còn key tăng dần chỉ 1.010 lần.
- **Vì sao dễ dùng sai**: nhiều thao tác không làm điều mà tên của nó gợi ý. `Delete` thêm một bản xoá chứ không trả lại chỗ trên đĩa (mục 7.2). Huỷ iterator (`delete it`) cũng chưa trả lại chỗ. File cũ còn trên đĩa tới lần `RemoveObsoleteFiles` kế tiếp (mục 5.2). `Get` và iterator cũng sinh compaction, không cần lần ghi nào (mục 6.3). Xoá dữ liệu rồi compaction vẫn có thể để key lại trong MANIFEST và `LOG` (mục 8.3).

## 2. LSM-tree

LevelDB là một cài đặt của LSM-tree (log-structured merge-tree). Các thành phần của nó, gồm memtable, log, table, MANIFEST và thread nền, được điểm ở [storage.md mục 2](../storage/storage.md#2-các-thành-phần-của-leveldb). Mục 2.1 nói vì sao LSM-tree không sửa dữ liệu tại chỗ, mục 2.2 là thread nền chạy flush và compaction, mục 2.3 định nghĩa ba cái giá phải trả cho cách làm đó.

### 2.1. Sửa tại chỗ và ghi nối đuôi

B-tree giữ mỗi key ở đúng một chỗ, trong page lá chứa key đó. Chèn hay sửa một key là sửa page lá ấy tại chỗ, và page đầy thì bị tách ([btree.md mục 6](../../sqlite/btree/btree.md#6-chèn-và-cân-bằng)). Với key ngẫu nhiên, các page lá bị sửa nằm rải khắp file.

O'Neil và cộng sự tính cái giá đó cho một index có tốc độ insert cao ([O'Neil 1996](https://doi.org/10.1007/s002360050048), mục 1, Example 1.2). Key ngẫu nhiên nên mỗi insert cần ít nhất một lần đọc page của index, và ở trạng thái ổn định thêm một lần ghi page. Page hiếm khi được dùng lại trong bộ nhớ, nên mọi lần I/O đó đi xuống đĩa ở vị trí ngẫu nhiên. Trong ví dụ của bài báo, riêng index này làm số đĩa cần mua tăng gấp đôi.

LSM-tree bỏ việc sửa tại chỗ. Thay đổi được giữ và sắp trong bộ nhớ, rồi ghi xuống đĩa thành từng lô lớn, tuần tự. Các phần trên đĩa sau đó được gộp với nhau như các lượt của merge sort. Abstract của bài báo gọi đây là thuật toán "defers and batches index changes".

Bigtable ([Chang 2006](https://www.usenix.org/conference/osdi-06/bigtable-distributed-storage-system-structured-data)) đặt tên cho các phần mà LevelDB dùng lại:

- **Commit log**: mỗi cập nhật được ghi vào log redo trước, rồi mới được chèn vào memtable (Bigtable mục 5.3).
- **Memtable**: bộ đệm đã sắp trong bộ nhớ, giữ các cập nhật mới commit (Bigtable mục 5.3).
- **SSTable**: "a persistent, ordered immutable map from keys to values" (Bigtable mục 4). File đã sắp theo key, không bao giờ bị sửa.
- **Compaction**: memtable đầy thì bị đóng băng và ghi ra thành một SSTable (minor compaction). Vài SSTable được gộp thành SSTable mới (merging compaction), và bản xoá chỉ biến mất khi gộp hết (major compaction) (Bigtable mục 5.4).

Tài liệu cài đặt của LevelDB nói nó giống "a single Bigtable tablet" ([`doc/impl.md` dòng 3-4](https://github.com/google/leveldb/blob/1.23/doc/impl.md?plain=1#L3-L4)). Bảng dưới so cùng một thao tác ở hai cách tổ chức.

<div align="center">

| Thao tác | B-tree của SQLite | LSM-tree của LevelDB |
|:---|:---|:---|
| Ghi một key | Sửa page lá chứa key, tại chỗ | Nối một record vào cuối log, rồi chèn vào memtable ([storage.md mục 5.2](../storage/storage.md#52-ghi-log-và-chèn-memtable)) |
| Xoá một key | Gỡ cell khỏi page lá | Ghi thêm một bản xoá, dữ liệu cũ vẫn nằm trong file ([storage.md mục 4.2](../storage/storage.md#42-internal-key)) |
| Số bản của một key | Một | Mỗi lần ghi thêm một bản, ở memtable hay ở nhiều file ([storage.md mục 4.3](../storage/storage.md#43-thứ-tự-của-internal-key)) |
| File trên đĩa | Một file, page bị ghi đè | Nhiều file, mỗi file viết một lần, xoá cả file khi hết dùng ([storage.md mục 3](../storage/storage.md#3-các-file-trong-thư-mục-database)) |
| Đọc một key | Một đường từ gốc tới lá | Memtable rồi các file từ mới tới cũ, dừng ở bản đầu tiên gặp (mục 6) |
| Dọn bản cũ | Không cần | Compaction gộp file và bỏ bản bị che (mục 7) |

</div>

Ghi rẻ vì ba việc đắt bị dời ra sau: đọc page trước khi sửa, ghi vào vị trí ngẫu nhiên, và dọn bản cũ. Cái giá là ba loại khuếch đại ở mục 2.3. Dữ liệu bị ghi lại nhiều lần khi compaction, một lần đọc có thể phải xem nhiều file, và bản cũ chiếm chỗ trên đĩa tới khi được dọn.

### 2.2. Thread nền

Mọi việc đưa dữ liệu xuống đĩa chạy trên một thread nền duy nhất. `PosixEnv::Schedule` tạo thread này ở lần gọi đầu, rồi chỉ xếp việc vào hàng đợi của nó ([`util/env_posix.cc` dòng 781-800](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L781-L800)). `Env::Default()` trả về một đối tượng tĩnh ([dòng 888-891](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L888-L891)), nên mọi database mở với `Env` mặc định trong cùng process dùng chung thread đó. Bốn quy tắc của thread nền:

- **Có việc mới xếp lịch.** `MaybeScheduleCompaction` chỉ xếp việc khi có immutable memtable, có compaction thủ công, hay `NeedsCompaction()` báo có level cần compaction ([`db/db_impl.cc` dòng 662-677](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L662-L677), [`db/version_set.h` dòng 252-255](https://github.com/google/leveldb/blob/1.23/db/version_set.h#L252-L255)).
- **Flush trước compaction.** `BackgroundCompaction` thấy còn immutable memtable thì chỉ flush rồi trả về ([`db/db_impl.cc` dòng 702-708](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L702-L708)).
- **Compaction nhường cho flush.** Trong vòng lặp gộp, trước mỗi key, `DoCompactionWork` kiểm `has_imm_`. Có immutable memtable thì nó gọi `CompactMemTable` để flush, rồi báo `background_work_finished_signal_` cho các writer đang chờ (mục 3.2). Sau đó compaction gộp tiếp từ key đang dừng ([`db/db_impl.cc` dòng 922-933](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L922-L933)).
- **Chạy tới khi hết việc.** Xong một việc, `BackgroundCall` gọi lại `MaybeScheduleCompaction` và đánh thức các writer đang chờ ([dòng 683-700](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L683-L700)).

### 2.3. Ba loại khuếch đại

Ghi tuần tự không miễn phí. Cái giá được đo bằng ba tỉ số, gọi là khuếch đại (amplification). Note này dùng định nghĩa sau:

$$\text{WA} = \frac{W_\text{disk}}{W_\text{user}}, \qquad \text{RA} = \frac{R_\text{disk}}{R_\text{user}}, \qquad \text{SA} = \frac{S_\text{disk}}{S_\text{live}}$$

- **Write amplification (WA)**: $W_\text{disk}$ là số byte ghi xuống đĩa, $W_\text{user}$ là số byte key và value mà ứng dụng ghi. LSM-tree ghi mỗi byte một lần vào log, một lần khi flush, rồi thêm một lần mỗi khi compaction gộp nó xuống level dưới.
- **Read amplification (RA)**: $R_\text{disk}$ là số lần đọc từ đĩa, $R_\text{user}$ là số lần đọc của ứng dụng. Một `Get` có thể phải xem nhiều file, và một iterator có thể phải đi qua nhiều entry đã chết.
- **Space amplification (SA)**: $S_\text{disk}$ là số byte các file chiếm trên đĩa, $S_\text{live}$ là số byte dữ liệu còn sống, mỗi key một bản. Bản cũ và bản xoá chiếm chỗ tới khi compaction dọn chúng.

Ba định nghĩa này là của note. Dong và cộng sự dùng ba thuật ngữ mà không định nghĩa. Họ dẫn lại kết quả của Athanassoulis và cộng sự về quan hệ giữa chúng ([Dong 2017](http://cidrdb.org/cidr2017/papers/p82-dong-cidr17.pdf), trang 4, mục 4): "one can optimize for any two of space, read, and write amplification, but at the cost of the third". Ví dụ của bài báo là giảm số level, chẳng hạn bằng cách tăng hệ số giữa các level, thì giảm space và read amplification nhưng tăng write amplification.

Các lab ở mục 5, 6 và 7 đo được những con số sau. Cách đo và lý do của từng con số nằm ở mục ghi trong cột cuối.

<div align="center">

| Loại | Cách đo | Giá trị | Mục |
|:---|:---|:---|:---|
| Write | Byte `.ldb` chia byte người dùng, 64 MiB key ngẫu nhiên | 3.135, hay 4.158 khi tính cả log và MANIFEST | 7.4 |
| Write | Như trên, key tăng dần | 1.010, hay 2.033 | 7.4 |
| Read | Data block một `Get` đọc cho key không có, với 3 file L0, 1 file L1 và 1 file L2 | 5, còn 1 sau compaction toàn bộ | 6.1 |
| Read | Entry iterator đi qua trước key còn sống đầu tiên, sau khi xoá 99000 key | 198000, còn 0 sau compaction toàn bộ | 6.2 |
| Space | Byte file chia byte dữ liệu sống, sau 8 lượt ghi đè 10000 key | 2.255, còn 1.010 sau compaction toàn bộ | 7.4 |
| Space | Số file `.ldb` khi một iterator mở từ trước còn chưa bị xoá | 58 thay vì 30 | 5.2 |

</div>

Write amplification phụ thuộc mạnh vào thứ tự key: key tăng dần gần như không bị ghi lại. Space amplification đo được cũng vượt xa cận lý thuyết của Dong và cộng sự. Mục 7.4 giải thích cả hai.

## 3. Đường ghi

`Put` và `Delete` chỉ là `WriteBatch` có một thao tác ([`db/db_impl.cc` dòng 1469-1479](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1469-L1479)). Mọi lần ghi đi qua `DBImpl::Write`. Writer xếp hàng. Writer đầu hàng gọi `MakeRoomForWrite` để chắc memtable còn chỗ, gom batch của các writer sau nó, ghi một record vào log, rồi chèn vào memtable. Định dạng batch và record log, cùng cách chèn batch vào memtable, ở [storage.md mục 5](../storage/storage.md#5-writebatch-và-log). Mục 3.1 là hàng đợi, group commit và giá của sync, mục 3.2 là lúc memtable đầy.

### 3.1. Hàng đợi writer và group commit

Nhiều thread có thể gọi `Write` cùng lúc, nhưng tại một thời điểm chỉ một thread ghi log. `DBImpl` giữ một hàng đợi `writers_`. Writer đầu hàng (leader) gom batch của các writer xếp sau nó thành một nhóm, ghi cả nhóm bằng một record log, rồi trả kết quả cho cả nhóm. Kỹ thuật này gọi là group commit. Các bước trong `DBImpl::Write` ([`db/db_impl.cc` dòng 1200-1271](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1200-L1271)):

1. Đẩy writer vào cuối `writers_`, rồi chờ trên condition variable của chính nó tới khi xong hay lên đầu hàng ([dòng 1206-1210](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1206-L1210)). Lúc chờ thì `mutex_` được thả.
2. Nếu leader khác đã ghi giúp thì trả kết quả leader đó đặt ([dòng 1211-1213](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1211-L1213)).
3. Lên đầu hàng thì gọi `MakeRoomForWrite` để memtable có chỗ (mục 3.2).
4. `BuildBatchGroup` gom nhóm. Batch của nhóm nhận sequence đầu `last_sequence + 1` ([dòng 1216-1222](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1216-L1222)).
5. Thả `mutex_`, ghi một record log, sync nếu `sync` của leader bật, chèn batch vào memtable, rồi lấy lại `mutex_` ([dòng 1228-1241](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1228-L1241)). Bước này viết kỹ ở [storage.md mục 5.2](../storage/storage.md#52-ghi-log-và-chèn-memtable).
6. `SetLastSequence`. Từ lúc này `Get` mới thấy dữ liệu của nhóm ([dòng 1251](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1251)).
7. Lấy các writer của nhóm ra khỏi hàng, đặt `done` và kết quả, đánh thức từng writer, rồi đánh thức writer đầu hàng mới ([dòng 1254-1268](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1254-L1268)).

Bước 5 thả `mutex_`, nên trong lúc leader ghi log và sync, thread khác vẫn đọc được và vẫn xếp hàng được. Leader vẫn nằm đầu `writers_` suốt bước 5, nên không thread nào khác ghi log hay chèn memtable cùng lúc (comment ở [dòng 1224-1227](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1224-L1227)).

`BuildBatchGroup` ([dòng 1275-1321](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1275-L1321)) duyệt hàng đợi từ sau leader, và dừng ở writer đầu tiên vi phạm một trong hai quy tắc:

- **Sync.** Leader `sync=false` thì không gom writer `sync=true` ([dòng 1297-1300](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1297-L1300)). Leader `sync=true` thì gom cả writer `sync=false`.
- **Cỡ.** Gọi $b_0$ là `ByteSize` của batch leader. Tổng `ByteSize` của nhóm bị giới hạn ở ([dòng 1282-1290](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1282-L1290)):

$$\text{max\_size} = \begin{cases} b_0 + 128\ \text{KiB} & \text{if } b_0 \le 128\ \text{KiB} \\ 1\ \text{MiB} & \text{otherwise} \end{cases}$$

Writer làm tổng vượt giới hạn (`size > max_size`) thì vòng lặp dừng trước nó. Tổng bằng đúng giới hạn vẫn được gom ([dòng 1302-1307](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1302-L1307)). Comment ở [dòng 1284-1286](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1284-L1286) nói lý do của giới hạn nhỏ: không làm chậm một lần ghi nhỏ quá nhiều. Nhóm từ hai batch trở lên được chép vào `tmp_batch_`. `WriteBatchInternal::Append` cộng count và chỉ chép phần sau header, nên nhóm có một header 12 byte ([`db/write_batch.cc` dòng 144-148](https://github.com/google/leveldb/blob/1.23/db/write_batch.cc#L144-L148)).

Ba lab dưới đây đọc lại file log bằng một script Python, không dùng code LevelDB. Leader ghi cả nhóm thành một record log: header 7 byte gồm CRC32C có mask, độ dài và type, rồi tới payload là nguyên `rep_` của batch nhóm. Định dạng record log, code của script và phần so script với `leveldbutil dump` nằm ở [storage.md mục 5.2](../storage/storage.md#52-ghi-log-và-chèn-memtable).

Chương trình dưới đây làm cho group commit chạy tất định. Writer W0 ghi một `Put` với `sync=true`, và `Sync()` của file log được bọc để chạy `fdatasync` thật rồi ngủ thêm 100 ms. Trong lúc W0 ở trong `Sync()`, chương trình khởi động W1 tới W7, mỗi writer một `Put` với `sync=true`. Writer sau chỉ được khởi động khi writer trước đã vào `writers_`. Để đọc `writers_`, thành viên private, chương trình include `db/db_impl.h` với `#define private public`. Một thread khác gọi `Get` trong lúc W0 còn trong `Sync()`. Script chạy lặp chạy chương trình 5 lần trên CPU 0-7, và script tóm tắt tính median, min-max thời gian của 5 lần.

<details>
<summary>Code (group.cpp)</summary>

```cpp
// Group commit made deterministic by a slow Sync() on the .log file.
// W0 writes one Put with sync=true; its Sync() runs the real fdatasync and then
// sleeps 100 ms. While W0 is inside Sync(), W1..W7 each write one Put with
// sync=true, one after another; the program waits until each one is queued in
// DBImpl::writers_ before starting the next, so the queue order is fixed.
// A reader calls Get() while W0 is still inside Sync().
// options.compression = kNoCompression so file sizes never depend on snappy
// (no table is written here anyway).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include group.cpp leveldb-1.23/build/libleveldb.a -o group && ./group
//   python3 -I parse_log.py db/*.log
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/write_batch.h"

// Read DBImpl::writers_ and DBImpl::mutex_ (private) to see the queue.
#define private public
#include "db/db_impl.h"
#undef private

using clk = std::chrono::steady_clock;
static clk::time_point t0;
static thread_local const char* who = "main";

static double ms_since(clk::time_point t) {
  return std::chrono::duration<double, std::milli>(clk::now() - t).count();
}

struct sync_event {
  std::string by;
  uint64_t bytes;
  double start_ms, end_ms, real_ms;
};

struct slow_env : leveldb::EnvWrapper {
  explicit slow_env(leveldb::Env* e) : leveldb::EnvWrapper(e) {}
  std::mutex mu;
  std::condition_variable cv;
  bool in_sync = false;
  bool slow = false;
  uint64_t log_bytes = 0;
  uint64_t synced_bytes = 0;
  std::vector<sync_event> syncs;

  leveldb::Status NewWritableFile(const std::string& f,
                                  leveldb::WritableFile** r) override;
};

struct log_file : leveldb::WritableFile {
  log_file(leveldb::WritableFile* b, slow_env* e) : base(b), env(e) {}
  ~log_file() override { delete base; }
  leveldb::WritableFile* base;
  slow_env* env;

  leveldb::Status Append(const leveldb::Slice& d) override {
    {
      std::lock_guard<std::mutex> l(env->mu);
      env->log_bytes += d.size();
    }
    return base->Append(d);
  }
  leveldb::Status Close() override { return base->Close(); }
  leveldb::Status Flush() override { return base->Flush(); }
  leveldb::Status Sync() override {
    sync_event ev{who, 0, ms_since(t0), 0, 0};
    {
      std::lock_guard<std::mutex> l(env->mu);
      env->in_sync = true;
      ev.bytes = env->log_bytes;
    }
    env->cv.notify_all();
    clk::time_point t = clk::now();
    leveldb::Status s = base->Sync();
    ev.real_ms = ms_since(t);
    if (env->slow) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    ev.end_ms = ms_since(t0);
    {
      std::lock_guard<std::mutex> l(env->mu);
      env->in_sync = false;
      env->synced_bytes = ev.bytes;
      env->syncs.push_back(ev);
    }
    return s;
  }
};

leveldb::Status slow_env::NewWritableFile(const std::string& f,
                                          leveldb::WritableFile** r) {
  leveldb::Status s = target()->NewWritableFile(f, r);
  if (s.ok() && f.size() > 4 && f.compare(f.size() - 4, 4, ".log") == 0) {
    *r = new log_file(*r, this);
  }
  return s;
}

static size_t queue_len(leveldb::DBImpl* impl) {
  impl->mutex_.Lock();
  size_t n = impl->writers_.size();
  impl->mutex_.Unlock();
  return n;
}

int main() {
  slow_env env(leveldb::Env::Default());
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  opt.env = &env;
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(opt, "db", &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  auto* impl = static_cast<leveldb::DBImpl*>(db);
  db->Put(leveldb::WriteOptions(), "pre", "v-pre");
  env.slow = true;

  leveldb::WriteOptions wo;
  wo.sync = true;
  const int n = 8;
  std::vector<double> lat(n);
  std::vector<uint64_t> synced_at_return(n);
  std::vector<std::thread> th;
  auto writer = [&](int i) {
    std::string name = "W" + std::to_string(i);
    who = name.c_str();
    clk::time_point t = clk::now();
    leveldb::Status ws = db->Put(wo, "w" + std::to_string(i), "v");
    lat[i] = ms_since(t);
    std::lock_guard<std::mutex> l(env.mu);
    synced_at_return[i] = env.synced_bytes;
    if (!ws.ok()) std::printf("W%d: %s\n", i, ws.ToString().c_str());
  };

  t0 = clk::now();
  th.emplace_back(writer, 0);
  {
    std::unique_lock<std::mutex> l(env.mu);
    env.cv.wait(l, [&] { return env.in_sync; });
  }
  std::printf("W0 entered Sync, queue length %zu\n", queue_len(impl));
  for (int i = 1; i < n; i++) {
    th.emplace_back(writer, i);
    while (queue_len(impl) != size_t(i) + 1) {
      std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
  }
  bool still;
  {
    std::lock_guard<std::mutex> l(env.mu);
    still = env.in_sync;
  }
  std::printf("W1..W7 queued, queue length %zu, W0 still in Sync: %s\n",
              queue_len(impl), still ? "yes" : "no");

  std::string v_pre, v_w0;
  leveldb::Status g1, g2;
  double get_ms = 0, get_at = 0;
  bool get_in_sync = false;
  std::thread reader([&] {
    get_at = ms_since(t0);
    clk::time_point t = clk::now();
    g1 = db->Get(leveldb::ReadOptions(), "pre", &v_pre);
    g2 = db->Get(leveldb::ReadOptions(), "w0", &v_w0);
    get_ms = ms_since(t);
    std::lock_guard<std::mutex> l(env.mu);
    get_in_sync = env.in_sync;
  });
  reader.join();
  for (auto& t : th) t.join();

  std::printf("Get(pre) during W0 Sync: %s value=%s\n", g1.ToString().c_str(),
              v_pre.c_str());
  std::printf("Get(w0) during W0 Sync: %s\n", g2.ToString().c_str());
  std::printf("W0 still in Sync after both Get returned: %s\n",
              get_in_sync ? "yes" : "no");
  std::printf("two Get calls took %.3f ms, started at t=%.1f ms\n", get_ms,
              get_at);
  std::printf("log Sync calls: %zu\n", env.syncs.size());
  for (size_t i = 0; i < env.syncs.size(); i++) {
    const sync_event& e = env.syncs[i];
    std::printf("sync %zu by %s covers log bytes 0..%llu\n", i + 1,
                e.by.c_str(), (unsigned long long)e.bytes);
    std::printf("sync %zu window t=%.1f..%.1f ms, real Sync() %.3f ms\n",
                i + 1, e.start_ms, e.end_ms, e.real_ms);
  }
  for (int i = 0; i < n; i++) {
    std::printf("W%d synced bytes at return %llu\n", i,
                (unsigned long long)synced_at_return[i]);
  }
  for (int i = 0; i < n; i++) {
    std::printf("W%d latency %.1f ms\n", i, lat[i]);
  }
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Code (group5.sh)</summary>

```bash
#!/bin/bash
# group5.sh: five runs of ./group on CPUs 0-7 (four P-cores), loadavg before
# and after. Run: bash group5.sh
cut -d" " -f1-3 /proc/loadavg
for i in 1 2 3 4 5; do
  rm -rf db
  taskset -c 0-7 ./group > group_$i.txt
done
cut -d" " -f1-3 /proc/loadavg
```

</details>

<details>
<summary>Code (group_sum.py)</summary>

```python
# group_sum.py: median and min-max of the times printed by ./group over the
# runs given. Run: python3 -I group_sum.py group_[1-5].txt
import re
import statistics
import sys

vals = {"W0 latency": [], "W1..W7 latency": [], "two Get calls": [],
        "real Sync() 1": [], "real Sync() 2": []}
for path in sys.argv[1:]:
    t = open(path).read()
    vals["two Get calls"].append(float(re.search(r"two Get calls took ([\d.]+) ms", t).group(1)))
    for n, ms in re.findall(r"sync (\d) window .* real Sync\(\) ([\d.]+) ms", t):
        vals[f"real Sync() {n}"].append(float(ms))
    for w, ms in re.findall(r"^W(\d) latency ([\d.]+) ms", t, re.M):
        vals["W0 latency" if w == "0" else "W1..W7 latency"].append(float(ms))
for k, v in vals.items():
    print(f"{k}: n={len(v)} median={statistics.median(v):.3f} "
          f"min={min(v):.3f} max={max(v):.3f} ms")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  group.cpp leveldb-1.23/build/libleveldb.a -o group
bash group5.sh
# -> 2.62 3.06 4.45
# -> 2.62 3.06 4.45
cat group_1.txt
# -> W0 entered Sync, queue length 1
# -> W1..W7 queued, queue length 8, W0 still in Sync: yes
# -> Get(pre) during W0 Sync: OK value=v-pre
# -> Get(w0) during W0 Sync: NotFound: 
# -> W0 still in Sync after both Get returned: yes
# -> two Get calls took 0.037 ms, started at t=1.2 ms
# -> log Sync calls: 2
# -> sync 1 by W0 covers log bytes 0..55
# -> sync 1 window t=0.1..102.1 ms, real Sync() 1.840 ms
# -> sync 2 by W1 covers log bytes 0..116
# -> sync 2 window t=102.3..205.7 ms, real Sync() 3.327 ms
# -> W0 synced bytes at return 55
# -> W1 synced bytes at return 116
# -> W2 synced bytes at return 116
# -> W3 synced bytes at return 116
# -> W4 synced bytes at return 116
# -> W5 synced bytes at return 116
# -> W6 synced bytes at return 116
# -> W7 synced bytes at return 116
# -> W0 latency 102.0 ms
# -> W1 latency 205.5 ms
# -> W2 latency 205.4 ms
# -> W3 latency 205.2 ms
# -> W4 latency 205.2 ms
# -> W5 latency 205.0 ms
# -> W6 latency 204.8 ms
# -> W7 latency 204.7 ms
for i in 1 2 3 4 5; do grep -v ' ms' group_$i.txt | md5sum; done | uniq -c
# ->       5 e3162214b09a6408cf7431a3739e0eeb  -
python3 -I group_sum.py group_[1-5].txt
# -> W0 latency: n=5 median=101.600 min=101.000 max=102.000 ms
# -> W1..W7 latency: n=35 median=204.300 min=203.100 max=205.500 ms
# -> two Get calls: n=5 median=0.038 min=0.037 max=0.047 ms
# -> real Sync() 1: n=5 median=1.450 min=0.903 max=1.840 ms
# -> real Sync() 2: n=5 median=2.887 min=2.717 max=3.327 ms
/bin/ls db | grep log
# -> 000003.log
python3 -I parse_log.py db/*.log
# -> file bytes 116, logical records 3, bad crc 0
# -> rec 0 off=0 end=30 phys=1 len=23 crc=ok seq=1 count=1 keys=pre
# -> rec 1 off=30 end=55 phys=1 len=18 crc=ok seq=2 count=1 keys=w0
# -> rec 2 off=55 end=116 phys=1 len=54 crc=ok seq=3 count=7 keys=w1,w2,w3,w4,w5,w6,w7
mkdir -p glog && cp db/000003.log glog/
```

</details>

Đọc output:

- `queue length 8`: W0 vẫn ở đầu hàng trong lúc sync, bảy writer xếp sau nó.
- `log Sync calls: 2`: W0 sync record của chính nó. Xong, W1 lên đầu hàng, gom W2 tới W7, ghi một record và sync một lần cho cả bảy. W2 tới W7 trả về ở bước 2, không tự ghi hay sync.
- `synced bytes at return`: mỗi writer trả về khi phần đã sync chứa trọn record của nó. W0 cần 55 byte, W1 tới W7 cần 116 byte.
- `Get(pre) during W0 Sync: OK`: hai lần `Get` xong trong chưa tới 0.1 ms, lúc W0 còn ngủ trong `Sync()`. `Get` phải lấy `mutex_` ([dòng 1118](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1118)), nên `mutex_` không bị giữ trong lúc sync.
- `Get(w0) during W0 Sync: NotFound`: batch của W0 đã nằm trong file log nhưng chưa vào memtable, và `LastSequence` chưa tăng.
- Record log: `pre`, rồi `[w0]`, rồi `[w1..w7]` với `count=7`. `len=54` $= 12 + 7 \cdot 6$: một header cho cả nhóm, và 7 entry `wN`/`v`, mỗi entry 6 byte.

Khối Output in đủ lần chạy 1. Mọi dòng không chứa thời gian giống hệt nhau ở cả 5 lần, cùng một md5. Bảng dưới là thời gian của 5 lần, lấy từ output của script tóm tắt:

<div align="center">

| Thời gian | Số giá trị | Median (ms) | Min-max (ms) |
|:---|---:|---:|---:|
| W0 từ lúc gọi `Put` tới lúc trả về | 5 | 101.6 | 101.0-102.0 |
| W1 tới W7, mỗi writer một giá trị | 35 | 204.3 | 203.1-205.5 |
| Hai lần `Get` trong lúc W0 sync | 5 | 0.038 | 0.037-0.047 |
| `Sync()` thật của lần sync 1 (W0) | 5 | 1.450 | 0.903-1.840 |
| `Sync()` thật của lần sync 2 (W1) | 5 | 2.887 | 2.717-3.327 |

</div>

W0 mất median 101.6 ms: 100 ms ngủ cộng sync thật, median 1.45 ms. W1 tới W7 mất median 204.3 ms: chờ W0, rồi chờ lần sync thứ hai. Thời gian này chủ yếu là hai giấc ngủ 100 ms.

Chương trình dưới đây kiểm từng quy tắc của `BuildBatchGroup`. Lần `Flush()` đầu tiên của file log chặn writer đầu tiên tới khi mọi writer khác đã vào hàng theo thứ tự định sẵn. Mỗi writer ghi một `Put` có `ByteSize` đặt chính xác. Script đọc log ở [storage.md mục 5.2](../storage/storage.md#52-ghi-log-và-chèn-memtable), chạy với `--limits`, tính lại giới hạn của từng nhóm từ chính file log.

<details>
<summary>Code</summary>

```cpp
// Which queued writers join a group, one deterministic case per rule.
// The leader's first Flush() of the .log file blocks until every follower is
// queued in DBImpl::writers_ (started one by one, in a fixed order); then the
// gate opens and the queue drains into groups chosen by BuildBatchGroup.
// Every follower writes one Put whose WriteBatch ByteSize is set exactly.
// options.compression = kNoCompression so file sizes never depend on snappy
// (no table is written here anyway).
// Build and run (case = a, b1, b2, c1, c2):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include rules.cpp leveldb-1.23/build/libleveldb.a -o rules
//   ./rules a && python3 -I parse_log.py db_a/*.log --limits
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/write_batch.h"

// Read DBImpl::writers_ and DBImpl::mutex_ (private) to see the queue.
#define private public
#include "db/db_impl.h"
#undef private

static thread_local const char* who = "main";

struct gate_env : leveldb::EnvWrapper {
  explicit gate_env(leveldb::Env* e) : leveldb::EnvWrapper(e) {}
  std::mutex mu;
  std::condition_variable cv;
  bool armed = false, in_gate = false, open = false;
  uint64_t log_bytes = 0, synced_bytes = 0;
  std::vector<std::string> sync_by;

  leveldb::Status NewWritableFile(const std::string& f,
                                  leveldb::WritableFile** r) override;
};

struct log_file : leveldb::WritableFile {
  log_file(leveldb::WritableFile* b, gate_env* e) : base(b), env(e) {}
  ~log_file() override { delete base; }
  leveldb::WritableFile* base;
  gate_env* env;

  leveldb::Status Append(const leveldb::Slice& d) override {
    std::lock_guard<std::mutex> l(env->mu);
    env->log_bytes += d.size();
    return base->Append(d);
  }
  leveldb::Status Close() override { return base->Close(); }
  leveldb::Status Flush() override {
    std::unique_lock<std::mutex> l(env->mu);
    if (env->armed) {
      env->armed = false;
      env->in_gate = true;
      env->cv.notify_all();
      env->cv.wait(l, [&] { return env->open; });
      env->in_gate = false;
    }
    return base->Flush();
  }
  leveldb::Status Sync() override {
    leveldb::Status s = base->Sync();
    std::lock_guard<std::mutex> l(env->mu);
    env->synced_bytes = env->log_bytes;
    env->sync_by.push_back(who);
    return s;
  }
};

leveldb::Status gate_env::NewWritableFile(const std::string& f,
                                          leveldb::WritableFile** r) {
  leveldb::Status s = target()->NewWritableFile(f, r);
  if (s.ok() && f.size() > 4 && f.compare(f.size() - 4, 4, ".log") == 0) {
    *r = new log_file(*r, this);
  }
  return s;
}

struct writer {
  std::string key;
  bool sync;
  size_t bytes;  // target WriteBatch ByteSize
  leveldb::WriteBatch batch;
  uint64_t synced_at_return = 0;
};

// One Put with a value sized so that the batch is exactly `bytes` long.
static void fill(writer& w) {
  for (size_t vlen = w.bytes > 40 ? w.bytes - 40 : 0; vlen <= w.bytes; vlen++) {
    w.batch.Clear();
    w.batch.Put(w.key, std::string(vlen, 'x'));
    if (w.batch.ApproximateSize() == w.bytes) return;
  }
  std::printf("cannot build %zu bytes\n", w.bytes);
}

static size_t queue_len(leveldb::DBImpl* impl) {
  impl->mutex_.Lock();
  size_t n = impl->writers_.size();
  impl->mutex_.Unlock();
  return n;
}

int main(int argc, char** argv) {
  std::string c = argc > 1 ? argv[1] : "a";
  std::vector<writer> ws;
  auto add = [&](std::string key, bool sync, size_t bytes) {
    ws.emplace_back();
    ws.back().key = key;
    ws.back().sync = sync;
    ws.back().bytes = bytes;
  };
  add(c + "-0", false, 20);  // leader that holds the queue at the gate
  if (c == "a") {
    add("a-1", false, 20);
    add("a-2", false, 20);
    add("a-3", true, 20);
    add("a-4", false, 20);
    add("a-5", true, 20);
  } else if (c == "b1" || c == "b2") {
    add(c + "-s", false, 100);
    for (int i = 1; i <= 4; i++)
      add(c + "-f" + std::to_string(i), false, c == "b1" ? 65536 : 65537);
  } else if (c == "c1" || c == "c2") {
    add(c + "-big", false, c == "c1" ? 131072 : 131073);
    for (int i = 1; i <= 14; i++)
      add(c + "-f" + std::to_string(i), false, 65536);
  } else {
    return 2;
  }
  for (auto& w : ws) fill(w);

  gate_env env(leveldb::Env::Default());
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  opt.env = &env;
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(opt, "db_" + c, &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  auto* impl = static_cast<leveldb::DBImpl*>(db);
  {
    std::lock_guard<std::mutex> l(env.mu);
    env.armed = true;
  }

  std::vector<std::thread> th;
  auto run = [&](size_t i) {
    who = ws[i].key.c_str();
    leveldb::WriteOptions wo;
    wo.sync = ws[i].sync;
    leveldb::Status st = db->Write(wo, &ws[i].batch);
    std::lock_guard<std::mutex> l(env.mu);
    ws[i].synced_at_return = env.synced_bytes;
    if (!st.ok()) std::printf("%s: %s\n", who, st.ToString().c_str());
  };
  th.emplace_back(run, 0);
  {
    std::unique_lock<std::mutex> l(env.mu);
    env.cv.wait(l, [&] { return env.in_gate; });
  }
  for (size_t i = 1; i < ws.size(); i++) {
    th.emplace_back(run, i);
    while (queue_len(impl) != i + 1) {
      std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
  }
  std::printf("case %s: %zu writers queued behind the gate\n", c.c_str(),
              ws.size() - 1);
  {
    std::lock_guard<std::mutex> l(env.mu);
    env.open = true;
  }
  env.cv.notify_all();
  for (auto& t : th) t.join();

  for (auto& w : ws) {
    std::printf("%-8s sync=%d batch=%zu synced bytes at return %llu\n",
                w.key.c_str(), w.sync ? 1 : 0, w.bytes,
                (unsigned long long)w.synced_at_return);
  }
  std::printf("log Sync calls: %zu", env.sync_by.size());
  for (auto& b : env.sync_by) std::printf(" by %s", b.c_str());
  std::printf("\n");
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
rm -rf db_a db_b1 db_b2 db_c1 db_c2
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  rules.cpp leveldb-1.23/build/libleveldb.a -o rules
./rules a && python3 -I parse_log.py db_a/*.log
# -> case a: 5 writers queued behind the gate
# -> a-0      sync=0 batch=20 synced bytes at return 0
# -> a-1      sync=0 batch=20 synced bytes at return 0
# -> a-2      sync=0 batch=20 synced bytes at return 0
# -> a-3      sync=1 batch=20 synced bytes at return 105
# -> a-4      sync=0 batch=20 synced bytes at return 105
# -> a-5      sync=1 batch=20 synced bytes at return 105
# -> log Sync calls: 1 by a-3
# -> file bytes 105, logical records 3, bad crc 0
# -> rec 0 off=0 end=27 phys=1 len=20 crc=ok seq=1 count=1 keys=a-0
# -> rec 1 off=27 end=62 phys=1 len=28 crc=ok seq=2 count=2 keys=a-1,a-2
# -> rec 2 off=62 end=105 phys=1 len=36 crc=ok seq=4 count=3 keys=a-3,a-4,a-5
./rules b1 && python3 -I parse_log.py db_b1/*.log --limits
# -> case b1: 5 writers queued behind the gate
# -> b1-0     sync=0 batch=20 synced bytes at return 0
# -> b1-s     sync=0 batch=100 synced bytes at return 0
# -> b1-f1    sync=0 batch=65536 synced bytes at return 0
# -> b1-f2    sync=0 batch=65536 synced bytes at return 0
# -> b1-f3    sync=0 batch=65536 synced bytes at return 0
# -> b1-f4    sync=0 batch=65536 synced bytes at return 0
# -> log Sync calls: 0
# -> file bytes 262305, logical records 3, bad crc 0
# -> rec 0 off=0 end=27 phys=1 len=20 crc=ok seq=1 count=1 keys=b1-0
# -> rec 1 off=27 end=131210 phys=5 len=131148 crc=ok seq=2 count=3 keys=b1-s,b1-f1,b1-f2
# -> rec 2 off=131210 end=262305 phys=5 len=131060 crc=ok seq=5 count=2 keys=b1-f3,b1-f4
# -> rec 1 first=100 max_size=131172 sum=131172 next=65536 sum+next=196708 > max_size
# -> rec 2 first=65536 max_size=196608 sum=131072
./rules b2 && python3 -I parse_log.py db_b2/*.log --limits
# -> case b2: 5 writers queued behind the gate
# -> b2-0     sync=0 batch=20 synced bytes at return 0
# -> b2-s     sync=0 batch=100 synced bytes at return 0
# -> b2-f1    sync=0 batch=65537 synced bytes at return 0
# -> b2-f2    sync=0 batch=65537 synced bytes at return 0
# -> b2-f3    sync=0 batch=65537 synced bytes at return 0
# -> b2-f4    sync=0 batch=65537 synced bytes at return 0
# -> log Sync calls: 0
# -> file bytes 262328, logical records 4, bad crc 0
# -> rec 0 off=0 end=27 phys=1 len=20 crc=ok seq=1 count=1 keys=b2-0
# -> rec 1 off=27 end=65673 phys=3 len=65625 crc=ok seq=2 count=2 keys=b2-s,b2-f1
# -> rec 2 off=65673 end=196770 phys=5 len=131062 crc=ok seq=4 count=2 keys=b2-f2,b2-f3
# -> rec 3 off=196770 end=262328 phys=3 len=65537 crc=ok seq=6 count=1 keys=b2-f4
# -> rec 1 first=100 max_size=131172 sum=65637 next=65537 sum+next=131174 > max_size
# -> rec 2 first=65537 max_size=196609 sum=131074 next=65537 sum+next=196611 > max_size
# -> rec 3 first=65537 max_size=196609 sum=65537
./rules c1 && python3 -I parse_log.py db_c1/*.log --limits
# -> case c1: 15 writers queued behind the gate
# -> c1-0     sync=0 batch=20 synced bytes at return 0
# -> c1-big   sync=0 batch=131072 synced bytes at return 0
# -> c1-f1    sync=0 batch=65536 synced bytes at return 0
# -> c1-f2    sync=0 batch=65536 synced bytes at return 0
# -> c1-f3    sync=0 batch=65536 synced bytes at return 0
# -> c1-f4    sync=0 batch=65536 synced bytes at return 0
# -> c1-f5    sync=0 batch=65536 synced bytes at return 0
# -> c1-f6    sync=0 batch=65536 synced bytes at return 0
# -> c1-f7    sync=0 batch=65536 synced bytes at return 0
# -> c1-f8    sync=0 batch=65536 synced bytes at return 0
# -> c1-f9    sync=0 batch=65536 synced bytes at return 0
# -> c1-f10   sync=0 batch=65536 synced bytes at return 0
# -> c1-f11   sync=0 batch=65536 synced bytes at return 0
# -> c1-f12   sync=0 batch=65536 synced bytes at return 0
# -> c1-f13   sync=0 batch=65536 synced bytes at return 0
# -> c1-f14   sync=0 batch=65536 synced bytes at return 0
# -> log Sync calls: 0
# -> file bytes 1048742, logical records 6, bad crc 0
# -> rec 0 off=0 end=27 phys=1 len=20 crc=ok seq=1 count=1 keys=c1-0
# -> rec 1 off=27 end=262210 phys=9 len=262120 crc=ok seq=2 count=3 keys=c1-big,c1-f1,c1-f2
# -> rec 2 off=262210 end=458843 phys=7 len=196584 crc=ok seq=5 count=3 keys=c1-f3,c1-f4,c1-f5
# -> rec 3 off=458843 end=655476 phys=7 len=196584 crc=ok seq=8 count=3 keys=c1-f6,c1-f7,c1-f8
# -> rec 4 off=655476 end=852109 phys=7 len=196584 crc=ok seq=11 count=3 keys=c1-f9,c1-f10,c1-f11
# -> rec 5 off=852109 end=1048742 phys=7 len=196584 crc=ok seq=14 count=3 keys=c1-f12,c1-f13,c1-f14
# -> rec 1 first=131072 max_size=262144 sum=262144 next=65536 sum+next=327680 > max_size
# -> rec 2 first=65536 max_size=196608 sum=196608 next=65536 sum+next=262144 > max_size
# -> rec 3 first=65536 max_size=196608 sum=196608 next=65536 sum+next=262144 > max_size
# -> rec 4 first=65536 max_size=196608 sum=196608 next=65536 sum+next=262144 > max_size
# -> rec 5 first=65536 max_size=196608 sum=196608
./rules c2 && python3 -I parse_log.py db_c2/*.log --limits
# -> case c2: 15 writers queued behind the gate
# -> c2-0     sync=0 batch=20 synced bytes at return 0
# -> c2-big   sync=0 batch=131073 synced bytes at return 0
# -> c2-f1    sync=0 batch=65536 synced bytes at return 0
# -> c2-f2    sync=0 batch=65536 synced bytes at return 0
# -> c2-f3    sync=0 batch=65536 synced bytes at return 0
# -> c2-f4    sync=0 batch=65536 synced bytes at return 0
# -> c2-f5    sync=0 batch=65536 synced bytes at return 0
# -> c2-f6    sync=0 batch=65536 synced bytes at return 0
# -> c2-f7    sync=0 batch=65536 synced bytes at return 0
# -> c2-f8    sync=0 batch=65536 synced bytes at return 0
# -> c2-f9    sync=0 batch=65536 synced bytes at return 0
# -> c2-f10   sync=0 batch=65536 synced bytes at return 0
# -> c2-f11   sync=0 batch=65536 synced bytes at return 0
# -> c2-f12   sync=0 batch=65536 synced bytes at return 0
# -> c2-f13   sync=0 batch=65536 synced bytes at return 0
# -> c2-f14   sync=0 batch=65536 synced bytes at return 0
# -> log Sync calls: 0
# -> file bytes 1048686, logical records 3, bad crc 0
# -> rec 0 off=0 end=27 phys=1 len=20 crc=ok seq=1 count=1 keys=c2-0
# -> rec 1 off=27 end=983129 phys=31 len=982885 crc=ok seq=2 count=14 keys=c2-big,c2-f1,c2-f2,c2-f3,c2-f4,c2-f5,c2-f6,c2-f7,c2-f8,c2-f9,c2-f10,c2-f11,c2-f12,c2-f13
# -> rec 2 off=983129 end=1048686 phys=3 len=65536 crc=ok seq=16 count=1 keys=c2-f14
# -> rec 1 first=131073 max_size=1048576 sum=983041 next=65536 sum+next=1048577 > max_size
# -> rec 2 first=65536 max_size=196608 sum=65536
```

</details>

Bảng dưới tóm tắt năm ca. F là `sync=false`, T là `sync=true`. Writer `<ca>-0` luôn tự thành một nhóm, vì lúc nó gom thì hàng đợi chưa có ai.

<div align="center">

| Ca | Hàng đợi sau writer đầu | Cỡ các nhóm (writer) | Quy tắc |
|:---|:---|:---|:---|
| `a` | F, F, T, F, T | 2, 3 | Leader F dừng trước writer T. Leader T gom cả F |
| `b1` | 100 B, rồi 4 batch 65536 B | 3, 2 | $100 + 2 \cdot 65536 = 131172$, bằng giới hạn nên vẫn gom |
| `b2` | 100 B, rồi 4 batch 65537 B | 2, 2, 1 | $100 + 2 \cdot 65537 = 131174 > 131172$ |
| `c1` | 131072 B, rồi 14 batch 65536 B | 3, 3, 3, 3, 3 | Batch đầu đúng 128 KiB nên giới hạn là $2 \cdot 131072 = 262144$ |
| `c2` | 131073 B, rồi 14 batch 65536 B | 14, 1 | Batch đầu vượt 128 KiB nên giới hạn là 1 MiB |

</div>

- Ca `a`: `a-4` có `sync=false` nhưng trả về khi cả 105 byte đã được sync, vì đi chung nhóm với leader `a-3` có `sync=true`. Chỉ có một lần `Sync()`. `a-0`, `a-1`, `a-2` trả về khi record của chúng mới nằm trong page cache.
- `b1` so với `b2`: thêm 1 byte vào mỗi batch làm nhóm đầu giảm từ 3 xuống 2 writer. `c1` so với `c2`: thêm 1 byte vào batch đầu làm nhóm đầu tăng từ 3 lên 14 writer, vì giới hạn nhỏ không còn áp dụng.
- `len` nhỏ hơn `sum`: `b1 rec 1` có `len=131148` $= 131172 - 2 \cdot 12$. Giới hạn tính trên tổng `ByteSize` của từng batch, mỗi batch kể cả header 12 byte, còn record ghi ra chỉ giữ một header.

Các phép tính ở trên:

```bash
python3 - <<'EOF'
print(12 + 7 * 6)
print(100 + 2 * 65536, 100 + 2 * 65537, 2 * 131072)
print(131172 - 2 * 12)
EOF
# -> 54
# -> 131172 131174 262144
# -> 131148
```

> **Leader `sync=true` sync luôn batch của các writer `sync=false` đi cùng nhóm, còn leader `sync=false` không bao giờ gom writer `sync=true`.** Vì vậy writer `sync=true` không bao giờ trả về trước khi batch của nó được sync. Writer `sync=false` có thể được sync theo, tuỳ nó xếp sau ai.

Group commit chia giá của một `fdatasync` cho mọi `Put` trong nhóm, nên trước hết phải đo giá đó khi chỉ một thread ghi. Tài liệu LevelDB nói ghi không sync thường nhanh hơn ghi có sync hơn một nghìn lần ([`doc/index.md` dòng 95-129](https://github.com/google/leveldb/blob/1.23/doc/index.md?plain=1#L95-L129)). Chương trình dưới đây đo giá của sync, và đo xem group commit bù lại bao nhiêu khi nhiều thread cùng ghi `sync=true`. Mỗi thread ghi 2000 `Put` (key 12 byte, value 100 byte), mọi thread bắt đầu cùng lúc, và một `EnvWrapper` đếm số lần `Sync()` trên file log. Script chạy lặp chạy mỗi cấu hình 5 lần trên database mới, rồi script tóm tắt tính median và min-max. Chạy một thread thì ghim vào một P-core (`taskset -c 2`). Chạy 1, 2, 4, 8 thread thì ghim vào 8 CPU logic của 4 P-core (`taskset -c 0-7`).

<details>
<summary>Code (bench.cpp)</summary>

```cpp
// Cost of sync=true and how group commit amortizes it.
// N threads each write P Puts (key 12 bytes, value 100 bytes) with the given
// sync flag; all threads start together. An EnvWrapper counts Sync() calls on
// the .log file (each one is one fdatasync, util/env_posix.cc:306-323).
// options.compression = kNoCompression so file sizes never depend on snappy
// (no table is written here: 16000 small Puts stay in the 4 MiB memtable).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include bench.cpp leveldb-1.23/build/libleveldb.a -o bench
//   rm -rf db && taskset -c 0-7 ./bench 8 2000 1
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include "leveldb/db.h"
#include "leveldb/env.h"

struct count_env : leveldb::EnvWrapper {
  explicit count_env(leveldb::Env* e) : leveldb::EnvWrapper(e) {}
  std::atomic<int> log_syncs{0};
  leveldb::Status NewWritableFile(const std::string& f,
                                  leveldb::WritableFile** r) override;
};

struct log_file : leveldb::WritableFile {
  log_file(leveldb::WritableFile* b, count_env* e) : base(b), env(e) {}
  ~log_file() override { delete base; }
  leveldb::WritableFile* base;
  count_env* env;
  leveldb::Status Append(const leveldb::Slice& d) override {
    return base->Append(d);
  }
  leveldb::Status Close() override { return base->Close(); }
  leveldb::Status Flush() override { return base->Flush(); }
  leveldb::Status Sync() override {
    env->log_syncs++;
    return base->Sync();
  }
};

leveldb::Status count_env::NewWritableFile(const std::string& f,
                                           leveldb::WritableFile** r) {
  leveldb::Status s = target()->NewWritableFile(f, r);
  if (s.ok() && f.size() > 4 && f.compare(f.size() - 4, 4, ".log") == 0) {
    *r = new log_file(*r, this);
  }
  return s;
}

int main(int argc, char** argv) {
  if (argc != 4) return 2;
  int n = std::atoi(argv[1]);
  int puts = std::atoi(argv[2]);
  bool sync = std::atoi(argv[3]) != 0;

  count_env env(leveldb::Env::Default());
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  opt.env = &env;
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(opt, "db", &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }

  std::promise<void> go;
  std::shared_future<void> start = go.get_future().share();
  std::atomic<int> errors{0};
  std::vector<std::thread> th;
  for (int t = 0; t < n; t++) {
    th.emplace_back([&, t] {
      leveldb::WriteOptions wo;
      wo.sync = sync;
      std::string value(100, 'v');
      char key[16];
      start.wait();
      for (int i = 0; i < puts; i++) {
        std::snprintf(key, sizeof(key), "t%02d-%08d", t, i);
        if (!db->Put(wo, key, value).ok()) errors++;
      }
    });
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  auto t0 = std::chrono::steady_clock::now();
  go.set_value();
  for (auto& x : th) x.join();
  double sec = std::chrono::duration<double>(
                   std::chrono::steady_clock::now() - t0).count();
  long total = long(n) * puts;
  std::printf(
      "threads=%d puts=%ld sync=%d errors=%d log_syncs=%d time_s=%.3f "
      "us_per_put=%.2f puts_per_s=%.0f\n",
      n, total, sync ? 1 : 0, errors.load(), env.log_syncs.load(), sec,
      sec * 1e6 / total, total / sec);
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Code (bench.sh)</summary>

```bash
# bench.sh: five runs per configuration, fresh database each run.
# Before each series: wait (at most 10 minutes) for 1-minute loadavg <= 4,
# then print the loadavg actually seen. Run: bash bench.sh > bench.txt
wait_load() {
  for i in $(seq 60); do
    awk '{exit !($1 > 4)}' /proc/loadavg || return 0
    sleep 10
  done
}
series() {
  cpus=$1 n=$2 sync=$3
  wait_load
  echo "series cpus=$cpus threads=$n sync=$sync loadavg $(cut -d" " -f1-3 /proc/loadavg)"
  for r in 1 2 3 4 5; do
    rm -rf db
    taskset -c "$cpus" ./bench "$n" 2000 "$sync"
    echo "  log files $(/bin/ls db | grep -c '[.]log$'), $(python3 -I parse_log.py db/*.log --summary)"
  done
}
series 2 1 0
series 2 1 1
for n in 1 2 4 8; do series 0-7 "$n" 1; done
```

</details>

<details>
<summary>Code (summary.py)</summary>

```python
# Median and min-max per series from the output of bench.sh.
# Run: python3 -I summary.py bench.txt
import re
import statistics
import sys

def fmt(v, f):
    return (f + " (" + f + "-" + f + ")") % (statistics.median(v), min(v), max(v))

series = []
for line in open(sys.argv[1]):
    if line.startswith("series"):
        series.append((line.split(" loadavg")[0][7:], []))
    elif line.startswith("threads="):
        kv = dict(x.split("=") for x in line.split())
        series[-1][1].append(kv)
    elif "log records" in line:
        m = re.search(r"log records (\d+),", line)
        series[-1][1][-1]["records"] = int(m.group(1))
for name, runs in series:
    us = [float(r["us_per_put"]) for r in runs]
    ps = [float(r["puts_per_s"]) for r in runs]
    syncs = [int(r["log_syncs"]) for r in runs]
    rec = [r["records"] / int(r["puts"]) for r in runs]
    rate = [int(r["log_syncs"]) / float(r["time_s"]) for r in runs]
    print("%s runs=%d us/put %s put/s %s log_syncs %s records/put %s"
          " log_syncs/s %s"
          % (name, len(runs), fmt(us, "%.2f"), fmt(ps, "%.0f"),
             fmt(syncs, "%d"), fmt(rec, "%.3f"), fmt(rate, "%.0f")))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  bench.cpp leveldb-1.23/build/libleveldb.a -o bench
bash bench.sh > bench.txt; cat bench.txt
# -> series cpus=2 threads=1 sync=0 loadavg 3.59 3.25 3.30
# -> threads=1 puts=2000 sync=0 errors=0 log_syncs=0 time_s=0.013 us_per_put=6.52 puts_per_s=153412
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> threads=1 puts=2000 sync=0 errors=0 log_syncs=0 time_s=0.013 us_per_put=6.39 puts_per_s=156501
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> threads=1 puts=2000 sync=0 errors=0 log_syncs=0 time_s=0.009 us_per_put=4.52 puts_per_s=221263
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> threads=1 puts=2000 sync=0 errors=0 log_syncs=0 time_s=0.014 us_per_put=6.80 puts_per_s=147098
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> threads=1 puts=2000 sync=0 errors=0 log_syncs=0 time_s=0.013 us_per_put=6.40 puts_per_s=156326
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> series cpus=2 threads=1 sync=1 loadavg 3.59 3.25 3.30
# -> threads=1 puts=2000 sync=1 errors=0 log_syncs=2000 time_s=2.178 us_per_put=1088.99 puts_per_s=918
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> threads=1 puts=2000 sync=1 errors=0 log_syncs=2000 time_s=2.162 us_per_put=1081.20 puts_per_s=925
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> threads=1 puts=2000 sync=1 errors=0 log_syncs=2000 time_s=2.151 us_per_put=1075.39 puts_per_s=930
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> threads=1 puts=2000 sync=1 errors=0 log_syncs=2000 time_s=2.176 us_per_put=1088.16 puts_per_s=919
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> threads=1 puts=2000 sync=1 errors=0 log_syncs=2000 time_s=2.237 us_per_put=1118.39 puts_per_s=894
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> series cpus=0-7 threads=1 sync=1 loadavg 3.60 3.27 3.31
# -> threads=1 puts=2000 sync=1 errors=0 log_syncs=2000 time_s=2.171 us_per_put=1085.34 puts_per_s=921
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> threads=1 puts=2000 sync=1 errors=0 log_syncs=2000 time_s=2.196 us_per_put=1098.03 puts_per_s=911
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> threads=1 puts=2000 sync=1 errors=0 log_syncs=2000 time_s=2.247 us_per_put=1123.45 puts_per_s=890
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> threads=1 puts=2000 sync=1 errors=0 log_syncs=2000 time_s=2.162 us_per_put=1080.99 puts_per_s=925
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> threads=1 puts=2000 sync=1 errors=0 log_syncs=2000 time_s=2.147 us_per_put=1073.48 puts_per_s=932
# ->   log files 1, log records 2000, physical 2004, puts 2000, bad crc 0
# -> series cpus=0-7 threads=2 sync=1 loadavg 3.58 3.27 3.31
# -> threads=2 puts=4000 sync=1 errors=0 log_syncs=2687 time_s=3.387 us_per_put=846.67 puts_per_s=1181
# ->   log files 1, log records 2687, physical 2702, puts 4000, bad crc 0
# -> threads=2 puts=4000 sync=1 errors=0 log_syncs=2687 time_s=2.934 us_per_put=733.52 puts_per_s=1363
# ->   log files 1, log records 2687, physical 2701, puts 4000, bad crc 0
# -> threads=2 puts=4000 sync=1 errors=0 log_syncs=2686 time_s=2.919 us_per_put=729.68 puts_per_s=1370
# ->   log files 1, log records 2686, physical 2700, puts 4000, bad crc 0
# -> threads=2 puts=4000 sync=1 errors=0 log_syncs=2678 time_s=2.904 us_per_put=725.91 puts_per_s=1378
# ->   log files 1, log records 2678, physical 2692, puts 4000, bad crc 0
# -> threads=2 puts=4000 sync=1 errors=0 log_syncs=2688 time_s=2.927 us_per_put=731.67 puts_per_s=1367
# ->   log files 1, log records 2688, physical 2703, puts 4000, bad crc 0
# -> series cpus=0-7 threads=4 sync=1 loadavg 3.68 3.31 3.32
# -> threads=4 puts=8000 sync=1 errors=0 log_syncs=3227 time_s=3.522 us_per_put=440.22 puts_per_s=2272
# ->   log files 1, log records 3227, physical 3255, puts 8000, bad crc 0
# -> threads=4 puts=8000 sync=1 errors=0 log_syncs=3222 time_s=3.547 us_per_put=443.43 puts_per_s=2255
# ->   log files 1, log records 3222, physical 3250, puts 8000, bad crc 0
# -> threads=4 puts=8000 sync=1 errors=0 log_syncs=3240 time_s=3.591 us_per_put=448.84 puts_per_s=2228
# ->   log files 1, log records 3240, physical 3269, puts 8000, bad crc 0
# -> threads=4 puts=8000 sync=1 errors=0 log_syncs=3246 time_s=3.641 us_per_put=455.11 puts_per_s=2197
# ->   log files 1, log records 3246, physical 3275, puts 8000, bad crc 0
# -> threads=4 puts=8000 sync=1 errors=0 log_syncs=3237 time_s=3.576 us_per_put=446.94 puts_per_s=2237
# ->   log files 1, log records 3237, physical 3266, puts 8000, bad crc 0
# -> series cpus=0-7 threads=8 sync=1 loadavg 3.93 3.41 3.35
# -> threads=8 puts=16000 sync=1 errors=0 log_syncs=3581 time_s=3.978 us_per_put=248.62 puts_per_s=4022
# ->   log files 1, log records 3581, physical 3639, puts 16000, bad crc 0
# -> threads=8 puts=16000 sync=1 errors=0 log_syncs=3556 time_s=4.016 us_per_put=251.02 puts_per_s=3984
# ->   log files 1, log records 3556, physical 3613, puts 16000, bad crc 0
# -> threads=8 puts=16000 sync=1 errors=0 log_syncs=3581 time_s=3.953 us_per_put=247.09 puts_per_s=4047
# ->   log files 1, log records 3581, physical 3639, puts 16000, bad crc 0
# -> threads=8 puts=16000 sync=1 errors=0 log_syncs=3592 time_s=3.945 us_per_put=246.58 puts_per_s=4055
# ->   log files 1, log records 3592, physical 3650, puts 16000, bad crc 0
# -> threads=8 puts=16000 sync=1 errors=0 log_syncs=3571 time_s=3.931 us_per_put=245.69 puts_per_s=4070
# ->   log files 1, log records 3571, physical 3629, puts 16000, bad crc 0
python3 -I summary.py bench.txt
# -> cpus=2 threads=1 sync=0 runs=5 us/put 6.40 (4.52-6.80) put/s 156326 (147098-221263) log_syncs 0 (0-0) records/put 1.000 (1.000-1.000) log_syncs/s 0 (0-0)
# -> cpus=2 threads=1 sync=1 runs=5 us/put 1088.16 (1075.39-1118.39) put/s 919 (894-930) log_syncs 2000 (2000-2000) records/put 1.000 (1.000-1.000) log_syncs/s 919 (894-930)
# -> cpus=0-7 threads=1 sync=1 runs=5 us/put 1085.34 (1073.48-1123.45) put/s 921 (890-932) log_syncs 2000 (2000-2000) records/put 1.000 (1.000-1.000) log_syncs/s 921 (890-932)
# -> cpus=0-7 threads=2 sync=1 runs=5 us/put 731.67 (725.91-846.67) put/s 1367 (1181-1378) log_syncs 2687 (2678-2688) records/put 0.672 (0.669-0.672) log_syncs/s 918 (793-922)
# -> cpus=0-7 threads=4 sync=1 runs=5 us/put 446.94 (440.22-455.11) put/s 2237 (2197-2272) log_syncs 3237 (3222-3246) records/put 0.405 (0.403-0.406) log_syncs/s 905 (892-916)
# -> cpus=0-7 threads=8 sync=1 runs=5 us/put 247.09 (245.69-251.02) put/s 4047 (3984-4070) log_syncs 3581 (3556-3592) records/put 0.224 (0.222-0.225) log_syncs/s 906 (885-911)
```

</details>

Bảng dưới lấy từ các dòng của script tóm tắt, median của 5 lần và khoảng min-max. Với nhiều thread, µs mỗi `Put` là thời gian chạy chia tổng số `Put`, không phải độ trễ của một `Put`.

<div align="center">

| Cấu hình | CPU | µs mỗi `Put` | `Put`/s | Record log mỗi `Put` | `Sync()` mỗi giây |
|:---|:---|---:|---:|---:|---:|
| 1 thread, `sync=false` | 2 | 6.40 (4.52-6.80) | 156326 | 1.000 | 0 |
| 1 thread, `sync=true` | 2 | 1088 (1075-1118) | 919 | 1.000 | 919 |
| 1 thread, `sync=true` | 0-7 | 1085 (1073-1123) | 921 | 1.000 | 921 |
| 2 thread, `sync=true` | 0-7 | 732 (726-847) | 1367 | 0.672 | 918 |
| 4 thread, `sync=true` | 0-7 | 447 (440-455) | 2237 | 0.405 | 905 |
| 8 thread, `sync=true` | 0-7 | 247 (246-251) | 4047 | 0.224 | 906 |

</div>

- Trên máy đo, `sync=true` chậm hơn $1088 / 6.40 \approx 170$ lần, không phải hơn 1000 lần. Một `fdatasync` trên ZFS trên NVMe mất khoảng 1.08 ms.
- Số `Sync()` mỗi giây gần như không đổi, 905-921. Throughput tăng chỉ nhờ mỗi record chở nhiều `Put` hơn: $906 / 0.224 \approx 4045$ `Put`/s, khớp 4047 đo được.
- Record mỗi `Put` không phải $1/N$ mà gần $2/(N + 1)$, tức 0.667, 0.400, 0.222 với $N$ = 2, 4, 8. Vì vậy 8 thread chỉ nhanh gấp $4047 / 921 \approx 4.4$ lần một thread chạy trên cùng CPU 0-7.

Các phép tính ở trên:

```bash
python3 - <<'EOF'
print(round(1088 / 6.40), round((1088 - 6.40) / 1000, 2))
print(round(906 / 0.224), round(4047 / 921, 1))
print([round(2 / (n + 1), 3) for n in (2, 4, 8)])
EOF
# -> 170 1.08
# -> 4045 4.4
# -> [0.667, 0.4, 0.222]
```

Script dưới đây chạy lại chương trình đo giá của sync 5 lần cho mỗi số thread. Với từng record log, nó đếm cỡ nhóm, tức số `Put` trong record, rồi đếm các cặp record liền nhau.

<details>
<summary>Code</summary>

```bash
# hist.sh: group size histogram, "size:records" pairs, where size = Puts in
# one log record. Five runs per thread count, sync=true, 2000 Puts per thread.
# Before each series: wait (at most 10 minutes) for 1-minute loadavg <= 4.
# Run: bash hist.sh
wait_load() {
  for i in $(seq 60); do
    awk '{exit !($1 > 4)}' /proc/loadavg || return 0
    sleep 10
  done
}
for n in 2 4 8; do
  wait_load
  echo "threads=$n loadavg $(cut -d" " -f1-3 /proc/loadavg)"
  for r in 1 2 3 4 5; do
    rm -rf db
    taskset -c 0-7 ./bench "$n" 2000 1 > /dev/null
    python3 -I parse_log.py db/*.log | grep -o 'count=[0-9]*' | cut -d= -f2 > sizes.txt
    sort -n sizes.txt | uniq -c | awk '{printf " %s:%s", $2, $1} END {print ""}'
    # Adjacent records: how often a group of n is followed by 1, and 1 by n.
    awk -v n="$n" 'NR > 1 { if (p == n && $1 == 1) a++; if (p == 1 && $1 == n) b++ }
      { p = $1 } END { printf "   pairs %d->1: %d, 1->%d: %d, of %d\n", n, a, n, b, NR - 1 }' sizes.txt
  done
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash hist.sh
# -> threads=2 loadavg 3.32 3.53 3.44
# ->  1:1402 2:1299
# ->    pairs 2->1: 1299, 1->2: 1299, of 2700
# ->  1:1354 2:1323
# ->    pairs 2->1: 1322, 1->2: 1323, of 2676
# ->  1:1400 2:1300
# ->    pairs 2->1: 1300, 1->2: 1300, of 2699
# ->  1:1462 2:1269
# ->    pairs 2->1: 1269, 1->2: 1269, of 2730
# ->  1:1382 2:1309
# ->    pairs 2->1: 1309, 1->2: 1309, of 2690
# -> threads=4 loadavg 3.84 3.64 3.48
# ->  1:1479 2:110 3:211 4:1417
# ->    pairs 4->1: 1417, 1->4: 1356, of 3216
# ->  1:1545 2:51 3:139 4:1484
# ->    pairs 4->1: 1484, 1->4: 1446, of 3218
# ->  1:1583 2:27 3:73 4:1536
# ->    pairs 4->1: 1536, 1->4: 1505, of 3218
# ->  1:1504 2:67 3:154 4:1475
# ->    pairs 4->1: 1475, 1->4: 1425, of 3199
# ->  1:1523 2:52 3:135 4:1492
# ->    pairs 4->1: 1492, 1->4: 1441, of 3201
# -> threads=8 loadavg 3.95 3.68 3.49
# ->  1:1646 2:34 3:34 4:42 5:30 6:55 7:120 8:1587
# ->    pairs 8->1: 1587, 1->8: 1555, of 3547
# ->  1:1678 2:33 3:22 4:26 5:30 6:33 7:86 8:1642
# ->    pairs 8->1: 1642, 1->8: 1617, of 3549
# ->  1:1642 2:37 3:37 4:41 5:42 6:68 7:97 8:1589
# ->    pairs 8->1: 1589, 1->8: 1567, of 3552
# ->  1:1623 2:41 3:41 4:40 5:42 6:47 7:104 8:1599
# ->    pairs 8->1: 1599, 1->8: 1567, of 3536
# ->  1:1644 2:33 3:44 4:32 5:49 6:33 7:101 8:1610
# ->    pairs 8->1: 1610, 1->8: 1578, of 3545
```

</details>

- Hầu hết record có 1 hay $N$ `Put`. Lần đầu với 8 thread có 1646 record cỡ 1 và 1587 record cỡ 8, trên tổng 3548 record.
- `pairs 8->1: 1587` bằng đúng số record cỡ 8: sau mỗi nhóm cỡ $N$ là một nhóm cỡ 1. Nhóm cỡ $N$ chứa mọi thread, nên khi nhóm đó xong, hàng đợi rỗng.
- `1->8: 1555`: sau 1555 trên 1646 nhóm cỡ 1 ở lần chạy đầu với 8 thread là một nhóm đủ $N$.
- Lab chỉ đếm cỡ nhóm, không trace thứ tự các thread. Hai số đếm trên khớp với cách giải thích sau. Leader vừa xong đang chạy, còn $N - 1$ thread kia phải chờ được đánh thức, nên leader gọi `Put` kế tiếp trước, thấy hàng rỗng, và đi một mình. Trong lúc nhóm cỡ 1 sync, $N - 1$ thread kia thức dậy và xếp hàng. Leader của nhóm cỡ 1 xong thì cũng quay lại xếp hàng trước khi leader mới kịp gom, nên nhóm kế tiếp thường đủ $N$.
- Luân phiên đúng 1 và $N$ thì cứ hai record chở $N + 1$ `Put`, tức $2/(N + 1)$ record mỗi `Put`. Một nửa số `fdatasync` chỉ phục vụ một `Put`.

### 3.2. Chuyển memtable và chặn ghi

Leader gọi `MakeRoomForWrite` trước khi gom nhóm ([`db/db_impl.cc` dòng 1216](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1216)). Hàm lặp qua các nhánh dưới đây theo đúng thứ tự, tới khi có chỗ hay gặp lỗi ([dòng 1325-1385](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1325-L1385)):

<div align="center">

| Nhánh | Điều kiện | Việc làm |
|:---|:---|:---|
| Lỗi nền | `bg_error_` khác OK | Trả lỗi đó |
| Làm chậm | L0 có từ 8 file, lần ghi này chưa ngủ | Thả mutex, ngủ 1 ms, kiểm lại từ đầu |
| Còn chỗ | Memtable dùng không quá `write_buffer_size` | Thoát vòng lặp, ghi tiếp |
| Memtable đầy | Immutable memtable chưa flush xong | Ghi `Current memtable full; waiting...` vào `LOG`, chờ thread nền |
| L0 dừng | L0 có từ 12 file | Ghi `Too many L0 files; waiting...` vào `LOG`, chờ thread nền |
| Chuyển memtable | Các trường hợp còn lại | Tạo log mới, memtable hiện tại thành immutable, tạo memtable mới, lên lịch flush |

</div>

Ngưỡng 8 và 12 là `kL0_SlowdownWritesTrigger` và `kL0_StopWritesTrigger` ([`db/dbformat.h` dòng 30-34](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L30-L34)). `write_buffer_size` mặc định 4 MiB ([`include/leveldb/options.h` dòng 74-82](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L74-L82)). Thứ tự các nhánh có ba hệ quả:

- **Khi L0 có từ 8 file, mọi lần ghi đều ngủ 1 ms**, kể cả khi memtable còn chỗ, vì nhánh làm chậm đứng trước nhánh còn chỗ. Mỗi lần ghi ngủ nhiều nhất một lần (`allow_delay = false`). Comment ở [dòng 1337-1342](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1337-L1342) nói lý do: thay vì một lần ghi chờ vài giây ở ngưỡng cứng, mỗi lần ghi chờ 1 ms để độ trễ ít dao động, và nhường CPU cho thread compaction.
- **L0 có 12 file vẫn ghi được tới khi memtable đầy**, vì nhánh dừng đứng sau nhánh còn chỗ.
- **Hai nhánh chờ dùng chung condition variable** `background_work_finished_signal_`. Thread nền báo nó mỗi khi xong một việc ([dòng 699](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L699)) và mỗi khi flush xong giữa một compaction ([dòng 923-930](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L923-L930)). Writer thức dậy thì kiểm lại từ đầu vòng lặp.

`Write` với batch rỗng là một ca riêng. `TEST_CompactMemTable` và `CompactRange` gọi `Write(nullptr)` ([dòng 640](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L640)), và `Write` truyền `force = true` cho `MakeRoomForWrite` ([dòng 1216](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1216)). `force` tắt nhánh làm chậm (`allow_delay = !force`, [dòng 1328](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1328)) và nhánh còn chỗ ([dòng 1347-1348](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1347-L1348)). Vì vậy memtable luôn được chuyển, kể cả khi còn rỗng, và mỗi lời gọi tốn một số file cho log mới và một số cho table (mục 4.1). Sau lần chuyển, `force` về false, và vòng lặp thoát ở nhánh còn chỗ ([dòng 1380](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1380)).

Nhánh chuyển memtable lấy số file mới cho log ([storage.md mục 3.1](../storage/storage.md#31-tên-file-và-số-file)), đóng log cũ, cho `imm_` trỏ tới memtable hiện tại, tạo memtable mới, và gọi `MaybeScheduleCompaction` để thread nền flush `imm_` (mục 4) ([dòng 1360-1381](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1360-L1381)). Log cũ được đóng mà không sync. Mỗi lúc chỉ có một immutable memtable, nên RAM cho memtable tối đa khoảng hai lần `write_buffer_size`, như comment ở `options.h` nói.

Chương trình dưới đây cho một thread ghi liên tục key ngẫu nhiên, để đi qua đủ bốn nhánh làm chậm, memtable đầy, L0 dừng và chuyển memtable. Tham số là `write_buffer_size` 65536 byte, mức nhỏ nhất `SanitizeOptions` cho phép ([dòng 102](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L102)), value 4096 byte, key 16 ký tự, tổng 160 MiB, tức 40960 lần `Put`. Một `EnvWrapper` đếm lời gọi `SleepForMicroseconds(1000)`, chỉ có ở nhánh làm chậm, và đếm file `.log` mới, tức số lần chuyển memtable. Một `Logger` đếm các dòng chờ. Cả process ghim vào CPU 4 và 5, hai CPU logic thuộc hai P-core khác nhau (`taskset -c 4,5`). Lúc đo, một chương trình khác ghim CPU 8-9 cũng ghi vào cùng filesystem. Mỗi cấu hình chạy 5 lần bằng script chạy lặp ở cuối mục, và khối Output dưới là lần chạy 3 trong 5 lần với key ngẫu nhiên. Trước 5 lần đó, script chạy lặp ghi tải trung bình 3.76 3.59 4.17. Muốn chạy lại thì build chương trình này rồi chạy script chạy lặp.

<details>
<summary>Code</summary>

```cpp
// Drive one writer thread through every branch of DBImpl::MakeRoomForWrite
// and count each branch from the outside:
//   - slowdown: EnvWrapper::SleepForMicroseconds calls with 1000 us
//   - memtable switch: ".log" files opened by NewWritableFile, minus the
//     first one made by DB::Open
//   - waits: "Current memtable full; waiting..." and
//     "Too many L0 files; waiting..." lines seen by a custom info_log
//   - latency of every Put, grouped by the branches that Put went through
//   - leveldb.num-files-at-level0 read after every Put
// Tables are written with options.compression = kNoCompression so file
// sizes do not depend on whether the build has snappy.
// Usage: ./stall <rand|seq> <write_buffer_size> <value_size> <total_mib> <seed>
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include stall.cpp leveldb-1.23/build/libleveldb.a
//     -o stall
//   rm -rf db && taskset -c 4,5 ./stall rand 65536 4096 160 1

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <vector>

#include "leveldb/db.h"
#include "leveldb/env.h"

using clk = std::chrono::steady_clock;
static const clk::time_point t_start = clk::now();

static double ms_since(clk::time_point t) {
  return std::chrono::duration<double, std::milli>(clk::now() - t).count();
}

// Per-thread counters: only the writer thread's copy is used to tell
// which branches a given Put went through.
thread_local long tl_sleep = 0, tl_full = 0, tl_stop = 0, tl_log = 0;

struct count_env : public leveldb::EnvWrapper {
  std::atomic<long> sleep_1000{0}, sleep_other{0}, log_files{0};
  count_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  void SleepForMicroseconds(int micros) override {
    if (micros == 1000) {
      sleep_1000++;
      tl_sleep++;
    } else {
      sleep_other++;
    }
    target()->SleepForMicroseconds(micros);
  }
  leveldb::Status NewWritableFile(const std::string& f,
                                  leveldb::WritableFile** r) override {
    if (f.size() > 4 && f.compare(f.size() - 4, 4, ".log") == 0) {
      log_files++;
      tl_log++;
    }
    return target()->NewWritableFile(f, r);
  }
};

struct count_logger : public leveldb::Logger {
  std::mutex mu;
  FILE* out;
  long full = 0, stop = 0, moved = 0, flushes = 0, compacting = 0;
  clk::time_point comp_start;
  int comp_level = -1;
  std::vector<double> comp_ms[7];
  std::vector<std::pair<double, std::string>> lines;
  explicit count_logger(const char* path) : out(std::fopen(path, "w")) {}
  ~count_logger() override { std::fclose(out); }
  void Logv(const char* format, std::va_list ap) override {
    char buf[1024];
    std::vsnprintf(buf, sizeof(buf), format, ap);
    size_t n = std::strlen(buf);
    if (n > 0 && buf[n - 1] == '\n') buf[n - 1] = '\0';
    std::lock_guard<std::mutex> l(mu);
    const double now = ms_since(t_start);
    std::fprintf(out, "%10.3f ms %s\n", now, buf);
    lines.emplace_back(now, buf);
    if (std::strstr(buf, "Current memtable full; waiting...")) {
      full++;
      tl_full++;
    } else if (std::strstr(buf, "Too many L0 files; waiting...")) {
      stop++;
      tl_stop++;
    } else if (std::strncmp(buf, "Moved #", 7) == 0) {
      moved++;
    } else if (std::strncmp(buf, "Level-0 table #", 15) == 0 &&
               std::strstr(buf, "started")) {
      flushes++;
    } else if (std::strncmp(buf, "Compacting ", 11) == 0) {
      int a, b, c, d;
      if (std::sscanf(buf, "Compacting %d@%d + %d@%d", &a, &b, &c, &d) == 4) {
        compacting++;
        comp_level = b;
        comp_start = clk::now();
      }
    } else if (std::strncmp(buf, "Compacted ", 10) == 0 && comp_level >= 0) {
      comp_ms[comp_level].push_back(ms_since(comp_start));
      comp_level = -1;
    }
  }
};

struct stat_line {
  std::vector<double> v;
  void print(const char* name) {
    if (v.empty()) {
      std::printf("  %-22s n=0\n", name);
      return;
    }
    std::sort(v.begin(), v.end());
    std::printf("  %-22s n=%zu median=%.3f max=%.3f ms\n", name, v.size(),
                v[v.size() / 2], v.back());
  }
};

int main(int argc, char** argv) {
  if (argc != 6) {
    std::fprintf(stderr, "usage: %s rand|seq wbs value_size total_mib seed\n",
                 argv[0]);
    return 2;
  }
  const bool rnd = std::strcmp(argv[1], "rand") == 0;
  const size_t wbs = std::strtoul(argv[2], nullptr, 10);
  const size_t vsize = std::strtoul(argv[3], nullptr, 10);
  const long total_mib = std::strtol(argv[4], nullptr, 10);
  const unsigned long seed = std::strtoul(argv[5], nullptr, 10);
  const long puts = total_mib * 1048576L / static_cast<long>(vsize);

  count_env env;
  count_logger logger("info.log");
  leveldb::Options options;
  options.create_if_missing = true;
  options.compression = leveldb::kNoCompression;
  options.write_buffer_size = wbs;
  options.env = &env;
  options.info_log = &logger;
  leveldb::DB* db;
  leveldb::Status s = leveldb::DB::Open(options, "db", &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  const long log_after_open = env.log_files.load();

  std::mt19937_64 rng(seed);
  std::string value(vsize, 'v');
  char key[17];
  long ge1 = 0, ge10 = 0, l0_max = 0, slow_puts = 0, full_puts = 0,
       stop_puts = 0, switch_puts = 0;
  double lat_max = 0, lat_sum = 0, worst_start = 0;
  stat_line lat_plain, lat_slow, lat_full, lat_stop;
  std::string prop;
  const clk::time_point run_start = clk::now();
  for (long i = 0; i < puts; i++) {
    unsigned long long k = rnd ? rng() : static_cast<unsigned long long>(i);
    std::snprintf(key, sizeof(key), "%016llx", k);
    const long s0 = tl_sleep, f0 = tl_full, p0 = tl_stop, g0 = tl_log;
    const clk::time_point t = clk::now();
    s = db->Put(leveldb::WriteOptions(), key, value);
    const double lat = ms_since(t);
    if (!s.ok()) {
      std::printf("put: %s\n", s.ToString().c_str());
      return 1;
    }
    lat_sum += lat;
    if (lat > lat_max) {
      lat_max = lat;
      worst_start = std::chrono::duration<double, std::milli>(t - t_start).count();
    }
    if (lat >= 1.0) ge1++;
    if (lat >= 10.0) ge10++;
    if (tl_log != g0) switch_puts++;
    if (tl_stop != p0) {
      stop_puts++;
      lat_stop.v.push_back(lat);
    } else if (tl_full != f0) {
      full_puts++;
      lat_full.v.push_back(lat);
    } else if (tl_sleep != s0) {
      slow_puts++;
      lat_slow.v.push_back(lat);
    } else {
      lat_plain.v.push_back(lat);
    }
    db->GetProperty("leveldb.num-files-at-level0", &prop);
    l0_max = std::max(l0_max, std::strtol(prop.c_str(), nullptr, 10));
  }
  const double run_ms = ms_since(run_start);

  std::printf("mode=%s write_buffer_size=%zu value_size=%zu puts=%ld\n",
              rnd ? "rand" : "seq", wbs, vsize, puts);
  std::printf("slowdown: SleepForMicroseconds(1000)=%ld other=%ld\n",
              env.sleep_1000.load(), env.sleep_other.load());
  std::printf("switch: .log after open=%ld total=%ld switches=%ld\n",
              log_after_open, env.log_files.load(),
              env.log_files.load() - log_after_open);
  {
    std::lock_guard<std::mutex> l(logger.mu);
    std::printf("log lines: memtable-full=%ld too-many-L0=%ld moved=%ld "
                "flush-started=%ld compacting=%ld\n",
                logger.full, logger.stop, logger.moved, logger.flushes,
                logger.compacting);
  }
  std::printf("puts by branch: slowdown-only=%ld memtable-full=%ld "
              "L0-stop=%ld switched=%ld\n",
              slow_puts, full_puts, stop_puts, switch_puts);
  std::printf("latency: >=1ms=%ld >=10ms=%ld max=%.3f ms sum=%.1f ms\n", ge1,
              ge10, lat_max, lat_sum);
  lat_plain.print("no wait, no sleep");
  lat_slow.print("slowdown only");
  lat_full.print("memtable-full wait");
  lat_stop.print("L0-stop wait");
  std::printf("L0 files: max seen=%ld\n", l0_max);
  std::printf("elapsed: %.1f ms\n", run_ms);
  std::printf("files per level after last Put:");
  for (int lv = 0; lv < 4; lv++) {
    db->GetProperty("leveldb.num-files-at-level" + std::to_string(lv), &prop);
    std::printf(" L%d=%s", lv, prop.c_str());
  }
  std::printf("\n");
  delete db;
  std::lock_guard<std::mutex> l(logger.mu);
  // info_log lines while the slowest Put was blocked, starting with the
  // compaction that was running when it began. Delete/Generated lines are
  // only counted: their order follows readdir and output file boundaries.
  const double worst_end = worst_start + lat_max;
  size_t first = 0;
  for (size_t i = 0; i < logger.lines.size(); i++) {
    if (logger.lines[i].first >= worst_start) break;
    if (logger.lines[i].second.compare(0, 11, "Compacting ") == 0) first = i;
    if (logger.lines[i].second.compare(0, 10, "Compacted ") == 0) first = i + 1;
  }
  std::printf("slowest Put: %.3f .. %.3f ms\n", worst_start, worst_end);
  long skipped = 0;
  for (size_t i = first; i < logger.lines.size(); i++) {
    const auto& ln = logger.lines[i];
    if (ln.first < worst_start &&
        ln.second.compare(0, 11, "Compacting ") != 0)
      continue;
    if (ln.first > worst_end) break;
    if (ln.second.compare(0, 12, "Delete type=") == 0 ||
        ln.second.compare(0, 16, "Generated table ") == 0) {
      skipped++;
      continue;
    }
    std::printf("  %10.3f %s\n", ln.first, ln.second.c_str());
  }
  std::printf("  (%ld Delete/Generated lines not shown)\n", skipped);
  for (int lv = 0; lv < 7; lv++) {
    if (logger.comp_ms[lv].empty()) continue;
    stat_line c;
    c.v = logger.comp_ms[lv];
    char name[32];
    std::snprintf(name, sizeof(name), "compaction L%d->L%d", lv, lv + 1);
    c.print(name);
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  stall.cpp leveldb-1.23/build/libleveldb.a -o stall
cat out-rand-3.txt
# -> mode=rand write_buffer_size=65536 value_size=4096 puts=40960
# -> slowdown: SleepForMicroseconds(1000)=19075 other=0
# -> switch: .log after open=1 total=2731 switches=2730
# -> log lines: memtable-full=1644 too-many-L0=163 moved=28 flush-started=2730 compacting=460
# -> puts by branch: slowdown-only=18588 memtable-full=1433 L0-stop=121 switched=2730
# -> latency: >=1ms=20142 >=10ms=92 max=123.387 ms sum=29671.0 ms
# ->   no wait, no sleep      n=20818 median=0.014 max=0.552 ms
# ->   slowdown only          n=18588 median=1.078 max=4.875 ms
# ->   memtable-full wait     n=1433 median=2.683 max=7.574 ms
# ->   L0-stop wait           n=121 median=27.271 max=123.387 ms
# -> L0 files: max seen=12
# -> elapsed: 29710.0 ms
# -> files per level after last Put: L0=11 L1=8 L2=51 L3=27
# -> slowest Put: 15153.731 .. 15277.117 ms
# ->    15077.994 Compacting 1@1 + 10@2 files
# ->    15154.787 Too many L0 files; waiting...
# ->    15231.686 Compacted 1@1 + 10@2 files => 22196836 bytes
# ->    15232.811 compacted to: files[ 12 6 42 0 0 0 0 ]
# ->    15235.160 Compacting 12@0 + 6@1 files
# ->    15235.179 Too many L0 files; waiting...
# ->    15274.626 Compacted 12@0 + 6@1 files => 10461912 bytes
# ->    15275.800 compacted to: files[ 0 7 42 0 0 0 0 ]
# ->    15277.097 Level-0 table #4562: started
# ->   (41 Delete/Generated lines not shown)
# ->   compaction L0->L1      n=381 median=55.160 max=92.568 ms
# ->   compaction L1->L2      n=77 median=89.305 max=153.690 ms
# ->   compaction L2->L3      n=1 median=43.210 max=43.210 ms
```

</details>

Đọc output:

- `switches=2730`: mỗi memtable chứa đúng 15 entry 4096 byte trước khi vượt 65536 byte (cách tính bộ nhớ ở [memtable.md mục 5](../storage/memtable/memtable.md#5-arena)), nên `Put` số 16, 31, 46, ... chuyển memtable. $15 \cdot 2730 + 1 = 40951 \le 40960$.
- `SleepForMicroseconds(1000)=19075`: 19075 trên 40960 `Put`, tức 0.47, chạy khi L0 có từ 8 file.
- `puts by branch`: 18588 `Put` chỉ ngủ, 1433 `Put` chờ memtable, 121 `Put` chờ ở nhánh dừng. `>=1ms=20142` bằng đúng tổng ba số đó. `Put` không ngủ không chờ nào chạm 1 ms.
- `slowdown only ... median=1.078`: một lần ngủ `sleep_for(1000us)` thật ra tốn khoảng 1.055 ms (chương trình đo `sleep_for` ở dưới). Phần còn lại, 0.023 ms, gồm việc lấy lại `mutex_` sau khi ngủ và phần ghi. Một `Put` không ngủ không chờ tốn median 0.014 ms.
- Số dòng `LOG` lớn hơn số `Put` chờ: một `Put` chờ có thể ghi dòng chờ nhiều lần. Mỗi lần thread nền xong một việc, writer thức dậy, thấy điều kiện vẫn chưa đổi, ghi lại dòng đó và chờ tiếp.
- `L0 files: max seen=12`: L0 không bao giờ vượt 12. Nhánh chuyển memtable chỉ chạy khi L0 dưới 12, và mỗi lần chuyển sinh đúng một file L0.

Các phép tính ở trên:

```bash
python3 - <<'EOF'
print(160 * 2**20 // 4096, 15 * 2730 + 1)
print(18588 + 1433 + 121, round(1.078 - 1.055, 3))
print(round(19075 / 40960, 2))
EOF
# -> 40960 40951
# -> 20142 0.023
# -> 0.47
```

Phần đọc output dưới đây cần hai điều của mục 5.1 và 7.1. Từ L1, mỗi level có giới hạn byte: 10 MiB ở L1, gấp 10 ở mỗi level sau. Compaction L0 lấy mọi file L0 chồng dải với nhau, cùng mọi file L1 chồng dải đó. Dòng `Compacting 12@0 + 6@1 files` là một compaction lấy 12 file L0 và 6 file L1 (ký hiệu ở [storage.md mục 3.5](../storage/storage.md#35-lỗi-khi-mở-database)).

Khối `slowest Put` cho thấy một lần dừng kéo dài bao lâu. `Put` bắt đầu ở 15153.731 ms, ngủ 1 ms, rồi ghi `Too many L0 files` ở 15154.787. Lúc đó thread nền đang chạy một compaction L1 sang L2 bắt đầu từ 15077.994. L0 chỉ giảm khi một compaction L0 cài kết quả, nên writer phải chờ compaction L1 sang L2 xong (15231.686), rồi chờ thêm cả compaction `12@0 + 6@1` (15235.160 tới 15274.626). Tổng là 123.387 ms.

> **Thời gian dừng ở 12 file L0 bằng phần còn lại của compaction đang chạy, cộng một compaction L0 trọn vẹn.** LevelDB chỉ có một thread nền (mục 2.2). Compaction L1 sang L2 đang chạy thì không compaction L0 nào chạy được, chỉ flush được chen vào.

Script dưới đây đếm từ `LOG` của lần chạy trên, bản chép mà script chạy lặp lưu: mỗi compaction L0 lấy bao nhiêu file L0, bỏ ra bao nhiêu file L1, và việc nền ngay trước mỗi compaction lấy đủ 12 file L0 là gì.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# l0pick.sh: for every L0->L1 compaction in an info.log written by ./stall:
# how many L0 files it took, and how many L1 files it left out (L1 count comes
# from the last "files[ ... ]" summary line before it), and which level the
# compaction just before each 12@0 compaction worked on.
# Run: bash l0pick.sh info-rand-3.log
python3 -I - "$1" <<'PY'
import collections, re, sys
l1 = None
took = collections.Counter()
left = collections.Counter()
before12 = collections.Counter()
prev = None
for line in open(sys.argv[1]):
    m = re.search(r"files\[ (\d+) (\d+) ", line)
    if m:
        l1 = int(m.group(2))
    m = re.search(r"Compacting (\d+)@(\d+) \+ (\d+)@", line)
    if m and m.group(2) == "0":
        took[int(m.group(1))] += 1
        if l1 is not None:
            left[l1 - int(m.group(3))] += 1
        if m.group(1) == "12":
            before12[prev] += 1
    if m:
        prev = "L" + m.group(2)
print("L0 files taken:", " ".join(f"{k}@0x{v}" for k, v in sorted(took.items())))
print("L1 files left out:", " ".join(f"{k}x{v}" for k, v in sorted(left.items())))
print("compaction before 12@0:", " ".join(f"{k}x{v}" for k, v in sorted(before12.items())))
PY
```

</details>

<details>
<summary>Output</summary>

```bash
bash l0pick.sh info-rand-3.log
# -> L0 files taken: 4@0x66 5@0x64 6@0x52 7@0x55 8@0x67 9@0x1 10@0x9 11@0x7 12@0x61
# -> L1 files left out: 0x333 1x42 2x5 3x1
# -> compaction before 12@0: L1x61
```

</details>

- `L0 files taken`: phần lớn compaction L0 lấy 4-8 file. Compaction L0 bắt đầu ngay khi L0 có 4 file (`kL0_CompactionTrigger`, mục 7.1), và trong lúc nó chạy, khoảng 55 ms, file mới tích thêm.
- `compaction before 12@0: L1x61`: cả 61 compaction lấy đủ 12 file đều chạy ngay sau một compaction L1 sang L2. L0 chỉ lên tới 12 khi thread nền bận một compaction dài hơn.
- `L1 files left out: 0x333`: 333 trên 381 compaction L0 lấy toàn bộ file L1. Với key ngẫu nhiên, mỗi file L0 phủ gần hết dải key, nên mỗi compaction L0 ghi lại gần cả L1. Compaction L0 sang L1 vì thế mất median 55 ms, còn một flush chỉ mất median 1.3 ms (khối dưới).

Script dưới đây đo thời gian mỗi flush trong `LOG` của cả 5 lần chạy, từ dòng `Level-0 table #N: started` tới dòng `bytes OK` của cùng số N.

<details>
<summary>Code</summary>

```python
# flush_ms.py: duration of every memtable flush in info-<mode>-<i>.log, from
# "Level-0 table #N: started" to "Level-0 table #N: <bytes> bytes OK"
# (BuildTable), per run and as median and min-max over the five run medians.
# Run: python3 -I flush_ms.py rand seq
import re
import statistics
import sys

for mode in sys.argv[1:]:
    meds = []
    for i in range(1, 6):
        start, d = {}, []
        for line in open(f"info-{mode}-{i}.log"):
            m = re.match(r"\s*([0-9.]+) ms Level-0 table #(\d+): (started|\d+ bytes OK)", line)
            if not m:
                continue
            t, n = float(m.group(1)), m.group(2)
            if m.group(3) == "started":
                start[n] = t
            elif n in start:
                d.append(t - start.pop(n))
        meds.append(statistics.median(d))
        print(f"{mode} run {i}: flushes={len(d)} median={meds[-1]:.3f} max={max(d):.3f} ms")
    print(f"{mode}: n=5 median={statistics.median(meds):.3f} "
          f"min={min(meds):.3f} max={max(meds):.3f} ms")
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I flush_ms.py rand seq
# -> rand run 1: flushes=2730 median=1.352 max=53.699 ms
# -> rand run 2: flushes=2730 median=1.338 max=3.193 ms
# -> rand run 3: flushes=2730 median=1.341 max=4.950 ms
# -> rand run 4: flushes=2730 median=1.334 max=6.707 ms
# -> rand run 5: flushes=2730 median=1.358 max=44.480 ms
# -> rand: n=5 median=1.341 min=1.334 max=1.358 ms
# -> seq run 1: flushes=2730 median=1.579 max=7.373 ms
# -> seq run 2: flushes=2730 median=1.567 max=5.762 ms
# -> seq run 3: flushes=2730 median=1.580 max=31.313 ms
# -> seq run 4: flushes=2729 median=1.566 max=5.760 ms
# -> seq run 5: flushes=2730 median=1.577 max=4.544 ms
# -> seq: n=5 median=1.577 min=1.566 max=1.580 ms
```

</details>

Median của một flush là 1.341 ms với key ngẫu nhiên, khoảng 1.33-1.36 ms qua 5 lần. Flush chỉ ghi một memtable 64 KiB, còn compaction L0 ghi lại gần cả L1.

Đối chứng: chạy lại chương trình trên với key tăng dần, mọi tham số khác giữ nguyên. Khối dưới là lần chạy 5 trong 5 lần với key tăng dần của script chạy lặp. Trước 5 lần đó, tải trung bình là 4.70 4.13 4.28.

<details>
<summary>Output</summary>

```bash
cat out-seq-5.txt
# -> mode=seq write_buffer_size=65536 value_size=4096 puts=40960
# -> slowdown: SleepForMicroseconds(1000)=0 other=0
# -> switch: .log after open=1 total=2731 switches=2730
# -> log lines: memtable-full=3783 too-many-L0=0 moved=1055 flush-started=2729 compacting=0
# -> puts by branch: slowdown-only=0 memtable-full=2729 L0-stop=0 switched=2730
# -> latency: >=1ms=2729 >=10ms=1 max=11.903 ms sum=12422.4 ms
# ->   no wait, no sleep      n=38231 median=0.013 max=0.512 ms
# ->   slowdown only          n=0
# ->   memtable-full wait     n=2729 median=3.445 max=11.903 ms
# ->   L0-stop wait           n=0
# -> L0 files: max seen=0
# -> elapsed: 12445.7 ms
# -> files per level after last Put: L0=0 L1=0 L2=1673 L3=1056
# -> slowest Put: 10144.586 .. 10156.489 ms
# ->    10144.587 Current memtable full; waiting...
# ->    10151.930 Moved #1419 to level-3 62645 bytes OK: files[ 0 0 1673 708 0 0 0 ]
# ->    10151.978 Level-0 table #4767: started
# ->    10151.986 Current memtable full; waiting...
# ->    10153.692 Level-0 table #4767: 62645 bytes OK
# ->   (1 Delete/Generated lines not shown)
```

</details>

- `SleepForMicroseconds(1000)=0`, `L0 files: max seen=0`: không lần ngủ nào, không lần dừng nào. Key mới lớn hơn mọi key cũ, nên file flush không chồng file nào và đi thẳng xuống L2 (mục 4.2). L0 luôn rỗng.
- `moved=1055`: L2 vượt giới hạn 100 MiB thì từng file được chuyển nguyên xuống L3, không đọc và ghi lại (trivial move, mục 7.1). `compacting=0`.
- `memtable-full=2729`: mọi lần chuyển trừ lần đầu đều phải chờ flush trước. Với key ngẫu nhiên, các lần ngủ 1 ms ở nhánh làm chậm cho thread nền thêm thời gian flush, nên chỉ 1433 lần phải chờ. Key tăng dần không có lần ngủ nào, nên writer làm đầy memtable mới trước khi flush memtable cũ xong.
- Tổng thời gian `Put` là 12422.4 ms, so với 29671.0 ms của key ngẫu nhiên.

Chương trình dưới đây đo riêng một lần `sleep_for(1000us)`, đúng lời gọi `PosixEnv::SleepForMicroseconds` dùng ([`util/env_posix.cc` dòng 715-717](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L715-L717)). Script chạy lặp chạy nó 5 lần trên CPU 4 và 5, in loadavg trước và sau.

<details>
<summary>Code (sleep1.cpp)</summary>

```cpp
// Time std::this_thread::sleep_for(1000us), the call PosixEnv uses for
// SleepForMicroseconds (util/env_posix.cc:715-717), 2000 times.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread sleep1.cpp -o sleep1
//   taskset -c 4,5 ./sleep1
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

int main() {
  using clk = std::chrono::steady_clock;
  std::vector<double> v;
  for (int i = 0; i < 2000; i++) {
    auto t = clk::now();
    std::this_thread::sleep_for(std::chrono::microseconds(1000));
    v.push_back(std::chrono::duration<double, std::milli>(clk::now() - t).count());
  }
  std::sort(v.begin(), v.end());
  std::printf("sleep_for(1000us) x%zu: min=%.3f median=%.3f p99=%.3f max=%.3f ms\n",
              v.size(), v.front(), v[v.size() / 2], v[v.size() * 99 / 100],
              v.back());
  FILE* f = std::fopen("/proc/self/timerslack_ns", "r");
  long slack = 0;
  if (f && std::fscanf(f, "%ld", &slack) == 1) std::printf("timerslack_ns=%ld\n", slack);
  if (f) std::fclose(f);
}
```

</details>

<details>
<summary>Code (sleep5.sh)</summary>

```bash
#!/bin/bash
# sleep5.sh: five runs of ./sleep1 pinned to CPUs 4,5, loadavg before and
# after. Run: bash sleep5.sh
cut -d" " -f1-3 /proc/loadavg
for i in 1 2 3 4 5; do
  taskset -c 4,5 ./sleep1
done
cut -d" " -f1-3 /proc/loadavg
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread sleep1.cpp -o sleep1
bash sleep5.sh
# -> 2.82 3.10 4.08
# -> sleep_for(1000us) x2000: min=1.005 median=1.055 p99=1.070 max=4.146 ms
# -> timerslack_ns=50000
# -> sleep_for(1000us) x2000: min=1.007 median=1.055 p99=1.130 max=1.686 ms
# -> timerslack_ns=50000
# -> sleep_for(1000us) x2000: min=1.006 median=1.055 p99=1.152 max=3.386 ms
# -> timerslack_ns=50000
# -> sleep_for(1000us) x2000: min=1.006 median=1.054 p99=1.067 max=1.513 ms
# -> timerslack_ns=50000
# -> sleep_for(1000us) x2000: min=1.008 median=1.054 p99=1.065 max=1.558 ms
# -> timerslack_ns=50000
# -> 2.85 3.10 4.07
strace -o trace_sleep.txt -e trace=clock_nanosleep ./sleep1 > /dev/null
grep -c '^clock_nanosleep(CLOCK_REALTIME, 0, {tv_sec=0, tv_nsec=1000000}' trace_sleep.txt
# -> 2000
```

</details>

Median của từng lần nằm trong 1.054-1.055 ms, và median của 5 số đó là 1.055 ms. Giấc ngủ dài hơn 1 ms chủ yếu vì timer slack. Dòng `strace` cho thấy mỗi `sleep_for` là một lời gọi `clock_nanosleep` với `CLOCK_REALTIME` và 1000000 ns. Với `CLOCK_REALTIME`, kernel chuyển lời gọi này tới `common_nsleep` ([`kernel/time/posix-timers.c` dòng 1435](https://github.com/torvalds/linux/blob/v6.8/kernel/time/posix-timers.c#L1435)), rồi tới `hrtimer_nanosleep` ([dòng 1345-1352](https://github.com/torvalds/linux/blob/v6.8/kernel/time/posix-timers.c#L1345-L1352)). Hàm đó cho timer một khoảng hạn: hạn mềm là lúc xin thức dậy, hạn cứng là hạn mềm cộng `timer_slack_ns` của thread ([`kernel/time/hrtimer.c` dòng 2095-2100](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L2095-L2100), [`include/linux/hrtimer.h` dòng 214-218](https://github.com/torvalds/linux/blob/v6.8/include/linux/hrtimer.h#L214-L218)). Chương trình đọc `/proc/self/timerslack_ns` và in ra 50000, đúng giá trị khởi tạo của `init_task` ([`init/init_task.c` dòng 129](https://github.com/torvalds/linux/blob/v6.8/init/init_task.c#L129)). Ngắt timer được hẹn theo hạn cứng ([`kernel/time/hrtimer.c` dòng 526](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L526)). Timer chỉ chạy sớm hơn khi có một ngắt timer khác tới sau hạn mềm của nó, nhờ vậy nhiều timer dùng chung một lần đánh thức ([dòng 1739-1751](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L1739-L1751)). Không có ngắt nào như vậy thì thread thức dậy sau khoảng 1.050 ms, cộng vài µs để chạy lại.

Các phép tính ở trên:

```bash
python3 -c 'import statistics as s; v = [1.055, 1.055, 1.055, 1.054, 1.054]; print(s.median(v), min(v), max(v), 1 + 50000 / 1e6)'
# -> 1.055 1.054 1.055 1.05
```

Hai cấu hình trên mỗi cấu hình chạy 5 lần bằng script chạy lặp dưới đây.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# runs.sh: five runs per configuration, same seed, CPU 4,5 (two different
# P-cores). Run: bash runs.sh
cd "$(dirname "$0")"
for mode in rand seq; do
  echo "== $mode loadavg: $(cut -d" " -f1-3 /proc/loadavg)"
  for i in 1 2 3 4 5; do
    rm -rf db
    taskset -c 4,5 ./stall $mode 65536 4096 160 1 > out-$mode-$i.txt
    cp info.log info-$mode-$i.log
    echo "run $i done: $(grep elapsed out-$mode-$i.txt)"
  done
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash runs.sh
# -> == rand loadavg: 3.76 3.59 4.17
# -> run 1 done: elapsed: 42468.3 ms
# -> run 2 done: elapsed: 29267.2 ms
# -> run 3 done: elapsed: 29710.0 ms
# -> run 4 done: elapsed: 29341.9 ms
# -> run 5 done: elapsed: 47199.5 ms
# -> == seq loadavg: 4.70 4.13 4.28
# -> run 1 done: elapsed: 12413.0 ms
# -> run 2 done: elapsed: 12461.2 ms
# -> run 3 done: elapsed: 14580.4 ms
# -> run 4 done: elapsed: 12393.2 ms
# -> run 5 done: elapsed: 12445.7 ms
```

</details>

Script tóm tắt dưới đây tính median và min-max của mọi số trong output.

<details>
<summary>Code</summary>

```python
# Median and min-max of every number in out-<mode>-<i>.txt over the runs.
# Run: python3 -I summary.py rand seq
import re, statistics, sys
for mode in sys.argv[1:]:
    rows = {}
    for i in range(1, 6):
        try:
            text = open(f"out-{mode}-{i}.txt").read()
        except FileNotFoundError:
            continue
        text = text.split("slowest Put:")[0] + "\n".join(
            l for l in text.splitlines() if l.startswith("  compaction"))
        for line in text.splitlines():
            head = line.split(":")[0].strip() if ":" in line else line[:24].strip()
            for j, m in enumerate(re.finditer(r"(>=\d+ms|[A-Za-z0-9_.-]+)=([0-9.]+)", line)):
                key = f"{head} | {m.group(1)}"
                rows.setdefault(key, []).append(float(m.group(2)))
    print(f"== {mode}")
    for k, v in rows.items():
        fmt = (lambda x: f"{x:.0f}") if all(x == int(x) for x in v) else (lambda x: f"{x:.3f}")
        print(f"{k:60s} n={len(v)} median={fmt(statistics.median(v))} "
              f"min={fmt(min(v))} max={fmt(max(v))}")
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I summary.py rand seq | grep -E '^== |switches|by branch . (memtable-full|L0-stop)|only . median|full wait . median|L0-stop wait . median|latency . (sum|max)|L0->L1 . (median|max)|L1->L2 . (median|max)|L0 files'
# -> == rand
# -> switch | switches                                            n=5 median=2730 min=2730 max=2730
# -> puts by branch | memtable-full                               n=5 median=1460 min=1433 max=1537
# -> puts by branch | L0-stop                                     n=5 median=121 min=101 max=131
# -> latency | max                                                n=5 median=123.387 min=99.135 max=938.571
# -> latency | sum                                                n=5 median=29671.000 min=29224.400 max=47160.500
# -> slowdown only | median                                       n=5 median=1.078 min=1.077 max=1.078
# -> memtable-full wait | median                                  n=5 median=2.703 min=2.650 max=2.866
# -> L0-stop wait | median                                        n=5 median=42.447 min=27.271 max=57.513
# -> L0 files | seen                                              n=5 median=12 min=12 max=12
# -> compaction L0->L1 | median                                   n=5 median=54.734 min=54.570 max=55.160
# -> compaction L0->L1 | max                                      n=5 median=92.568 min=84.999 max=716.460
# -> compaction L1->L2 | median                                   n=5 median=92.567 min=89.305 max=94.365
# -> compaction L1->L2 | max                                      n=5 median=153.690 min=134.972 max=951.956
# -> == seq
# -> switch | switches                                            n=5 median=2730 min=2730 max=2730
# -> puts by branch | memtable-full                               n=5 median=2729 min=2729 max=2729
# -> puts by branch | L0-stop                                     n=5 median=0 min=0 max=0
# -> latency | max                                                n=5 median=11.496 min=10.415 max=100.845
# -> latency | sum                                                n=5 median=12422.400 min=12368.900 max=14556.800
# -> memtable-full wait | median                                  n=5 median=3.409 min=3.366 max=3.476
# -> L0 files | seen                                              n=5 median=0 min=0 max=0
grep -H 'SleepForMicroseconds' out-rand-*.txt out-seq-*.txt
# -> out-rand-1.txt:slowdown: SleepForMicroseconds(1000)=18854 other=0
# -> out-rand-2.txt:slowdown: SleepForMicroseconds(1000)=18745 other=0
# -> out-rand-3.txt:slowdown: SleepForMicroseconds(1000)=19075 other=0
# -> out-rand-4.txt:slowdown: SleepForMicroseconds(1000)=18789 other=0
# -> out-rand-5.txt:slowdown: SleepForMicroseconds(1000)=18980 other=0
# -> out-seq-1.txt:slowdown: SleepForMicroseconds(1000)=0 other=0
# -> out-seq-2.txt:slowdown: SleepForMicroseconds(1000)=0 other=0
# -> out-seq-3.txt:slowdown: SleepForMicroseconds(1000)=0 other=0
# -> out-seq-4.txt:slowdown: SleepForMicroseconds(1000)=0 other=0
# -> out-seq-5.txt:slowdown: SleepForMicroseconds(1000)=0 other=0
sed -n '/slowest Put/,/not shown/p' out-rand-1.txt
# -> slowest Put: 15692.319 .. 16630.890 ms
# ->    15351.267 Compacting 2@1 + 10@2 files
# ->    15693.375 Current memtable full; waiting...
# ->    15696.234 Level-0 table #4584: 62544 bytes OK
# ->    15726.309 Too many L0 files; waiting...
# ->    16303.226 Compacted 2@1 + 10@2 files => 23784655 bytes
# ->    16327.341 compacted to: files[ 12 6 41 0 0 0 0 ]
# ->    16332.294 Compacting 12@0 + 6@1 files
# ->    16332.324 Too many L0 files; waiting...
# ->    16626.018 Compacted 12@0 + 6@1 files => 11116065 bytes
# ->    16627.875 compacted to: files[ 0 7 41 0 0 0 0 ]
# ->    16630.664 Compacting 1@1 + 5@2 files
# ->   (50 Delete/Generated lines not shown)
```

</details>

<div align="center">

| Số đo qua 5 lần, median (min-max) | Key ngẫu nhiên | Key tăng dần |
|:---|---:|---:|
| Lần ngủ 1 ms | 18854 (18745-19075) | 0 |
| Lần chuyển memtable | 2730 | 2730 |
| `Put` chờ memtable | 1460 (1433-1537) | 2729 |
| `Put` chờ ở nhánh dừng | 121 (101-131) | 0 |
| Median `Put` chỉ ngủ (ms) | 1.078 (1.077-1.078) | không có |
| Median `Put` chờ memtable (ms) | 2.703 (2.650-2.866) | 3.409 (3.366-3.476) |
| Median `Put` dừng (ms) | 42.4 (27.3-57.5) | không có |
| `Put` lâu nhất (ms) | 123 (99-939) | 11.5 (10.4-100.8) |
| Tổng thời gian `Put` (ms) | 29671 (29224-47161) | 12422 (12369-14557) |

</div>

Lần 1 và lần 5 với key ngẫu nhiên chậm hẳn: dòng `elapsed` ghi 42.5 s và 47.2 s, so với 29.3-29.7 s của ba lần kia. Hai lần đó có compaction kéo dài bất thường: compaction L1 sang L2 lâu nhất là 952 ms, trong khi median của nó là 92.6 ms. `Put` lâu nhất của lần 1, 939 ms, nằm trọn trong một compaction như vậy (`Compacting 2@1 + 10@2`, từ 15351.267 tới 16303.226) cộng compaction `12@0 + 6@1` ngay sau. Quy tắc ở trên vẫn đúng, chỉ compaction chậm đi. Nguyên nhân compaction chậm không được đo. Số đếm nhánh của hai lần này nằm trong khoảng của ba lần kia, nên không lần nào bị bỏ.

Phép tính ở trên:

```bash
python3 -c 'print([round(ms / 1000, 1) for ms in (42468.3, 47199.5, 29267.2, 29341.9, 29710.0)], round(951.956), round(92.567, 1))'
# -> [42.5, 47.2, 29.3, 29.3, 29.7] 952 92.6
```

## 4. Flush memtable xuống đĩa

Flush ghi immutable memtable thành một SSTable. Việc này do thread nền làm, và luôn được làm trước mọi compaction: `BackgroundCompaction` thấy `imm_` khác null thì chỉ flush rồi trả về ([`db/db_impl.cc` dòng 702-708](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L702-L708)). Mục 4.1 là các bước ghi file, mục 4.2 là cách chọn level cho file mới, mục 4.3 là lúc log cũ bị xoá, mục 4.4 là flush khi mở database.

Các chương trình ở mục này bọc `Env` để chờ thread nền xong hẳn việc của nó. `TEST_CompactMemTable` chỉ chờ `imm_` về null, mà lúc đó `RemoveObsoleteFiles` có thể chưa xoá xong file thừa. Thứ tự các dòng `Delete type=` liên tiếp trong `LOG` theo thứ tự `readdir`, đổi giữa các lần chạy, nên chương trình sắp lại chúng và đánh dấu `(sorted)`.

### 4.1. Ghi memtable thành table

Flush đi qua ba hàm:

1. `CompactMemTable` ([`db/db_impl.cc` dòng 549-580](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L549-L580)) giữ `Version` hiện tại, gọi `WriteLevel0Table`, rồi ghi vào MANIFEST một `VersionEdit` gồm file mới và `LogNumber` mới (mục 4.3). Thành công thì bỏ `imm_` và gọi `RemoveObsoleteFiles`. Lỗi thì gọi `RecordBackgroundError`.
2. `WriteLevel0Table` ([dòng 505-547](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L505-L547)) lấy số file mới, thả mutex trong lúc gọi `BuildTable`, rồi chọn level cho file bằng `PickLevelForMemTableOutput` (mục 4.2).
3. `BuildTable` ([`db/builder.cc` dòng 17-80](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L17-L80)) duyệt memtable theo thứ tự internal key và đưa từng entry vào `TableBuilder`. Xong thì `Sync`, `Close`, rồi mở lại file qua table cache để kiểm file đọc được. Định dạng file ở [sstable.md mục 2](../storage/sstable/sstable.md#2-bố-cục-file).

Vòng lặp của `BuildTable` không so key và không bỏ entry nào ([dòng 34-37](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L34-L37)). Bản cũ và bản xoá đều được ghi ra table. Smallest và largest của file là internal key của entry đầu và entry cuối. Chương trình dưới đây ghi `k=1`, `k=2` rồi xoá `k` trong cùng một memtable, ép flush, rồi in danh sách table, kết quả `Get(k)` và nội dung file `.ldb`.

<details>
<summary>Code</summary>

```cpp
// Flush keeps every version: put k=1, put k=2, delete k in one memtable,
// force a flush, then dump the new table with leveldbutil.
// options.compression = kNoCompression so file sizes do not depend on snappy.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include keep_all.cpp
//     leveldb-1.23/build/libleveldb.a -o keep_all
//   rm -rf db && ./keep_all && leveldb-1.23/build/leveldbutil dump db/*.ldb
// (-fno-rtti: libleveldb.a is built without RTTI, so a class derived from
// leveldb::EnvWrapper needs it too, see CMakeLists.txt:75-76)
#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

namespace fs = std::filesystem;

// Env that knows when every scheduled background job has returned, so the
// program reads the directory only after RemoveObsoleteFiles finished.
class idle_env : public leveldb::EnvWrapper {
 public:
  idle_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  struct job {
    idle_env* env;
    void (*fn)(void*);
    void* arg;
  };
  void Schedule(void (*fn)(void*), void* arg) override {
    {
      std::lock_guard<std::mutex> l(mu_);
      pending_++;
    }
    target()->Schedule(&run, new job{this, fn, arg});
  }
  void wait_idle() {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait(l, [this] { return pending_ == 0; });
  }

 private:
  static void run(void* p) {
    job* j = static_cast<job*>(p);
    j->fn(j->arg);
    {
      std::lock_guard<std::mutex> l(j->env->mu_);
      j->env->pending_--;
    }
    j->env->cv_.notify_all();
    delete j;
  }
  std::mutex mu_;
  std::condition_variable cv_;
  int pending_ = 0;
};

// leveldb.sstables without the empty "--- level N ---" headers.
void print_sst(leveldb::DB* db) {
  std::string s, line;
  db->GetProperty("leveldb.sstables", &s);
  std::istringstream in(s);
  std::string head;
  while (std::getline(in, line)) {
    if (line.rfind("--- level ", 0) == 0) {
      head = line;
    } else {
      if (!head.empty()) std::printf("  %s\n", head.c_str());
      head.clear();
      std::printf("  %s\n", line.c_str());
    }
  }
}

// New lines of db/LOG since *off, without the "date-time thread_id " header.
// A run of "Delete type=" lines follows readdir order (GetChildren), which
// changes between runs, so each run is printed sorted.
void print_log(const std::string& path, long* off) {
  std::ifstream in(path);
  in.seekg(*off);
  std::string line;
  std::vector<std::string> run;
  auto flush_run = [&] {
    std::sort(run.begin(), run.end());
    for (auto& r : run) std::printf("  LOG: %s (sorted)\n", r.c_str());
    run.clear();
  };
  while (std::getline(in, line)) {
    size_t p = line.find(' ');
    std::string msg = line.substr(line.find(' ', p + 1) + 1);
    if (msg.rfind("Delete type=", 0) == 0) {
      run.push_back(msg);
      continue;
    }
    flush_run();
    std::printf("  LOG: %s\n", msg.c_str());
  }
  flush_run();
  in.clear();
  in.seekg(0, std::ios::end);
  *off = in.tellg();
}

void print_logs(const std::string& dir) {
  std::set<std::string> names;
  for (auto& e : fs::directory_iterator(dir)) {
    if (e.path().extension() == ".log") names.insert(e.path().filename());
  }
  std::printf("  .log files:");
  for (auto& n : names) {
    std::printf(" %s(%lu)", n.c_str(),
                (unsigned long)fs::file_size(dir + "/" + n));
  }
  std::printf("\n");
}

int main() {
  idle_env env;
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  opt.env = &env;
  leveldb::DB* db;
  leveldb::Status s = leveldb::DB::Open(opt, "db", &db);
  env.wait_idle();
  long off = 0;
  print_log("db/LOG", &off);

  leveldb::WriteOptions wo;
  db->Put(wo, "k", "1");
  db->Put(wo, "k", "2");
  db->Delete(wo, "k");
  std::printf("put k=1, put k=2, delete k\n");
  print_logs("db");

  s = static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
  env.wait_idle();
  std::printf("TEST_CompactMemTable: %s\n", s.ToString().c_str());
  print_sst(db);
  print_log("db/LOG", &off);
  print_logs("db");

  std::string v;
  s = db->Get(leveldb::ReadOptions(), "k", &v);
  std::printf("Get(k): \"%s\" IsNotFound=%d\n", s.ToString().c_str(),
              s.IsNotFound());
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  keep_all.cpp leveldb-1.23/build/libleveldb.a -o keep_all
rm -rf db && ./keep_all && leveldb-1.23/build/leveldbutil dump db/*.ldb
# ->   LOG: Creating DB db since it was missing.
# ->   LOG: Delete type=3 #1 (sorted)
# -> put k=1, put k=2, delete k
# ->   .log files: 000003.log(70)
# -> TEST_CompactMemTable: OK
# ->   --- level 2 ---
# ->    5:136['k' @ 3 : 0 .. 'k' @ 1 : 1]
# ->   LOG: Level-0 table #5: started
# ->   LOG: Level-0 table #5: 136 bytes OK
# ->   LOG: Delete type=0 #3 (sorted)
# ->   .log files: 000004.log(0)
# -> Get(k): "NotFound: " IsNotFound=1
# -> 'k' @ 3 : del => ''
# -> 'k' @ 2 : val => '2'
# -> 'k' @ 1 : val => '1'
```

</details>

- Dump có ba entry của `k`, sequence giảm dần: bản xoá `@ 3`, rồi `'2' @ 2`, rồi `'1' @ 1`. Flush không gộp phiên bản. Bỏ bản cũ và bản xoá là việc của compaction (mục 7.2).
- `5:136['k' @ 3 : 0 .. 'k' @ 1 : 1]`: smallest là bản xoá, largest là bản cũ nhất, theo thứ tự của [storage.md mục 4.3](../storage/storage.md#43-thứ-tự-của-internal-key).
- `Get(k)` trả NotFound: entry mới nhất là bản xoá, dù hai value cũ vẫn nằm trong file.
- `000003.log(70)`: hai record `Put` mỗi record $7 + 17 = 24$ byte, và một record `Delete` $7 + 15 = 22$ byte.
- LOG ghi `Level-0 table #5` dù file nằm ở L2: dòng này được ghi trước khi chọn level ([`db/db_impl.cc` dòng 513-514](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L513-L514)). Level thật chỉ thấy trong `leveldb.sstables` hay MANIFEST.
- File nằm ở L2 vì database chưa có file nào: file flush không chồng file nào thì được đẩy xuống sâu nhất tới L2 (mục 4.2).

Phép tính ở trên:

```bash
python3 -c 'print(7 + 17, 7 + 15, 2 * (7 + 17) + (7 + 15))'
# -> 24 22 70
```

Memtable rỗng vẫn đi qua đủ ba hàm, vì `Write(nullptr)` luôn chuyển memtable (mục 3.2). `BuildTable` chỉ tạo file khi iterator có ít nhất một entry ([`db/builder.cc` dòng 24-26](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L24-L26)). Không có entry thì `file_size` giữ 0, và cuối hàm gọi `RemoveFile` trên một tên chưa từng được tạo ([dòng 74-78](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L74-L78)). `WriteLevel0Table` chỉ `AddFile` khi `file_size > 0` ([`db/db_impl.cc` dòng 529-540](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L529-L540)). Vì vậy `LOG` ghi `Level-0 table #N: 0 bytes OK`, số N đã bị tiêu, nhưng không có file `#N`. Khối dưới chạy lại ca a của chương trình ở [storage.md mục 3.5](../storage/storage.md#35-lỗi-khi-mở-database) dưới `strace`, và chỉ giữ các lời gọi trên file `.ldb`.

<details>
<summary>Output</summary>

```bash
rm -rf db && strace -f -o c2.raw -e trace=openat,unlink ./errs a > /dev/null
grep -E '\.ldb"' c2.raw | sed -E 's/^[0-9]+ +//'
# -> openat(AT_FDCWD, "db/000005.ldb", O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0644) = 5
# -> openat(AT_FDCWD, "db/000005.ldb", O_RDONLY|O_CLOEXEC) = 5
# -> unlink("db/000008.ldb")         = -1 ENOENT (No such file or directory)
# -> openat(AT_FDCWD, "db/000009.ldb", O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0644) = 5
# -> openat(AT_FDCWD, "db/000009.ldb", O_RDONLY|O_CLOEXEC) = 5
# -> unlink("db/000005.ldb")         = 0
```

</details>

- `unlink("db/000008.ldb") = -1 ENOENT`: số 8 là table của lần flush memtable rỗng. Không có lời gọi `openat` nào tạo file đó.
- `000005.ldb` được ghi lúc mở database, khi replay log 3. `000009.ldb` là output của compaction thủ công, rồi `000005.ldb` bị xoá ([storage.md mục 3.5](../storage/storage.md#35-lỗi-khi-mở-database)).

### 4.2. Chọn level cho file mới

File flush không phải luôn vào L0. `PickLevelForMemTableOutput` ([`db/version_set.cc` dòng 470-495](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L470-L495)) đẩy file xuống sâu nhất có thể, tối đa tới L2:

1. Dải user key của file chồng một file L0 nào đó thì file ở L0.
2. Không chồng thì bắt đầu với level 0 và lặp khi level còn nhỏ hơn `kMaxMemCompactLevel` = 2. Dải chồng level kế tiếp thì dừng.
3. Tổng byte của các file chồng dải ở level sau nữa (grandparent) vượt `MaxGrandParentOverlapBytes` thì cũng dừng. Không thì tăng level lên 1 và lặp lại.

Chồng nghĩa là hai dải user key có điểm chung, tính cả hai đầu (`SomeFileOverlapsRange`, [dòng 121-156](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L121-L156)). `MaxGrandParentOverlapBytes` bằng 10 lần `max_file_size` ([dòng 24-32](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L24-L32)), tức $10 \cdot 2\ \text{MiB} = 20971520$ byte với giá trị mặc định. Comment của `kMaxMemCompactLevel` nói lý do ([`db/dbformat.h` dòng 36-42](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L36-L42)). Đẩy tới L2 tránh compaction L0 sang L1, vốn tương đối đắt, và tránh vài thao tác MANIFEST đắt. Không đẩy tới level sâu nhất vì nếu cùng dải key bị ghi đè nhiều lần thì sẽ phí nhiều chỗ trên đĩa.

Chương trình dưới đây flush năm memtable hai key lên cùng một database, mỗi lần đổi dải key. Trước mỗi lần flush, nó tự chạy quy tắc trên với danh sách file đọc từ `leveldb.sstables`, in từng phép kiểm (dòng `rule:`), rồi so level dự đoán với level thật.

<details>
<summary>Code</summary>

```cpp
// Which level does a flushed memtable land in? Runs the rule of
// Version::PickLevelForMemTableOutput (db/version_set.cc) on one database,
// step by step, and compares a prediction made from leveldb.sstables with
// the level the flush really picked.
// options.compression = kNoCompression so file sizes do not depend on snappy.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include pick_level.cpp
//     leveldb-1.23/build/libleveldb.a -o pick_level
// (-fno-rtti: libleveldb.a is built without RTTI, so a class derived from
// leveldb::EnvWrapper needs it too, see CMakeLists.txt:75-76)
//   rm -rf db && ./pick_level
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

namespace fs = std::filesystem;

// Env that knows when every scheduled background job has returned, so the
// program reads the directory only after RemoveObsoleteFiles finished.
class idle_env : public leveldb::EnvWrapper {
 public:
  idle_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  struct job {
    idle_env* env;
    void (*fn)(void*);
    void* arg;
  };
  void Schedule(void (*fn)(void*), void* arg) override {
    {
      std::lock_guard<std::mutex> l(mu_);
      pending_++;
    }
    target()->Schedule(&run, new job{this, fn, arg});
  }
  void wait_idle() {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait(l, [this] { return pending_ == 0; });
  }

 private:
  static void run(void* p) {
    job* j = static_cast<job*>(p);
    j->fn(j->arg);
    {
      std::lock_guard<std::mutex> l(j->env->mu_);
      j->env->pending_--;
    }
    j->env->cv_.notify_all();
    delete j;
  }
  std::mutex mu_;
  std::condition_variable cv_;
  int pending_ = 0;
};

struct file_info {
  int level;
  unsigned long number;
  unsigned long size;
  std::string lo, hi;
};

// Parse leveldb.sstables: " 5:123['c00' @ 1 : 1 .. 'c09' @ 10 : 1]"
std::vector<file_info> parse_sst(const std::string& s) {
  std::vector<file_info> out;
  std::istringstream in(s);
  std::string line;
  int level = -1;
  while (std::getline(in, line)) {
    if (line.rfind("--- level ", 0) == 0) {
      level = std::stoi(line.substr(10));
      continue;
    }
    file_info f;
    f.level = level;
    std::sscanf(line.c_str(), " %lu:%lu[", &f.number, &f.size);
    size_t a = line.find("['") + 2;
    f.lo = line.substr(a, line.find("' @", a) - a);
    size_t b = line.find(".. '") + 4;
    f.hi = line.substr(b, line.find("' @", b) - b);
    out.push_back(f);
  }
  return out;
}

std::string sstables(leveldb::DB* db) {
  std::string s;
  db->GetProperty("leveldb.sstables", &s);
  return s;
}

// leveldb.sstables, one line per file; empty levels are not printed.
void print_sst(leveldb::DB* db) {
  for (auto& f : parse_sst(sstables(db))) {
    std::printf("  sst L%d #%lu %lu bytes [%s .. %s]\n", f.level, f.number,
                f.size, f.lo.c_str(), f.hi.c_str());
  }
}

// New lines of db/LOG since *off, without the "date-time thread_id " header.
void print_log(const std::string& path, long* off) {
  std::ifstream in(path);
  in.seekg(*off);
  std::string line;
  while (std::getline(in, line)) {
    size_t p = line.find(' ');
    p = line.find(' ', p + 1);
    std::printf("  LOG: %s\n", line.substr(p + 1).c_str());
  }
  in.clear();
  in.seekg(0, std::ios::end);
  *off = in.tellg();
}

void print_logs(const std::string& dir) {
  std::set<std::string> names;
  for (auto& e : fs::directory_iterator(dir)) {
    if (e.path().extension() == ".log") names.insert(e.path().filename());
  }
  std::printf("  .log files:");
  for (auto& n : names) {
    std::printf(" %s(%lu)", n.c_str(),
                (unsigned long)fs::file_size(dir + "/" + n));
  }
  std::printf("\n");
}

bool overlap(const file_info& f, const std::string& lo, const std::string& hi) {
  return !(f.hi < lo || f.lo > hi);
}

const long max_gp = 10L * 2 * 1048576;  // MaxGrandParentOverlapBytes

// Same steps as Version::PickLevelForMemTableOutput, on parsed files.
int predict(const std::vector<file_info>& files, const std::string& lo,
            const std::string& hi) {
  auto any_overlap = [&](int lv) {
    for (auto& f : files)
      if (f.level == lv && overlap(f, lo, hi)) return true;
    return false;
  };
  auto bytes = [&](int lv) {
    long sum = 0;
    for (auto& f : files)
      if (f.level == lv && overlap(f, lo, hi)) sum += f.size;
    return sum;
  };
  if (any_overlap(0)) {
    std::printf("  rule: overlaps L0 -> level 0\n");
    return 0;
  }
  std::printf("  rule: no overlap in L0\n");
  int level = 0;
  while (level < 2) {
    if (any_overlap(level + 1)) {
      std::printf("  rule: overlaps L%d -> stop at level %d\n", level + 1,
                  level);
      return level;
    }
    long sum = bytes(level + 2);
    std::printf("  rule: no overlap in L%d; L%d overlap bytes %ld %s %ld\n",
                level + 1, level + 2, sum, sum > max_gp ? ">" : "<=", max_gp);
    if (sum > max_gp) {
      std::printf("  rule: grandparent limit -> stop at level %d\n", level);
      return level;
    }
    level++;
  }
  std::printf("  rule: reached kMaxMemCompactLevel -> level 2\n");
  return level;
}

void step(leveldb::DB* db, idle_env* env, long* off, const char* name,
          const std::vector<std::string>& keys) {
  std::printf("step %s: put", name);
  for (auto& k : keys) std::printf(" %s", k.c_str());
  std::printf("\n");
  std::vector<file_info> before = parse_sst(sstables(db));
  for (auto& k : keys) db->Put(leveldb::WriteOptions(), k, "v");
  std::string lo = keys.front(), hi = keys.back();
  print_logs("db");
  int want = predict(before, lo, hi);
  leveldb::Status s =
      static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
  env->wait_idle();
  std::printf("  TEST_CompactMemTable: %s\n", s.ToString().c_str());
  std::set<unsigned long> old;
  for (auto& f : before) old.insert(f.number);
  for (auto& f : parse_sst(sstables(db))) {
    if (!old.count(f.number)) {
      std::printf("  new file #%lu [%s .. %s] %lu bytes: level %d, predicted %d\n",
                  f.number, f.lo.c_str(), f.hi.c_str(), f.size, f.level, want);
    }
  }
  print_sst(db);
  print_log("db/LOG", off);
  print_logs("db");
}

int main() {
  idle_env env;
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  opt.env = &env;
  leveldb::DB* db;
  leveldb::Status s = leveldb::DB::Open(opt, "db", &db);
  std::printf("open: %s\n", s.ToString().c_str());
  env.wait_idle();
  long off = 0;
  print_log("db/LOG", &off);
  print_logs("db");

  step(db, &env, &off, "a (empty db)", {"c00", "c09"});
  step(db, &env, &off, "b (overlaps L2 only)", {"c05", "c15"});
  step(db, &env, &off, "c (overlaps L1)", {"c12", "c20"});
  step(db, &env, &off, "d (overlaps L0 only)", {"c18", "c25"});
  step(db, &env, &off, "f (disjoint, db not empty)", {"e00", "e05"});
  std::printf("raw leveldb.sstables:\n%s", sstables(db).c_str());

  delete db;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  pick_level.cpp leveldb-1.23/build/libleveldb.a -o pick_level
rm -rf db && ./pick_level
# -> open: OK
# ->   LOG: Creating DB db since it was missing.
# ->   LOG: Delete type=3 #1
# ->   .log files: 000003.log(0)
# -> step a (empty db): put c00 c09
# ->   .log files: 000003.log(52)
# ->   rule: no overlap in L0
# ->   rule: no overlap in L1; L2 overlap bytes 0 <= 20971520
# ->   rule: no overlap in L2; L3 overlap bytes 0 <= 20971520
# ->   rule: reached kMaxMemCompactLevel -> level 2
# ->   TEST_CompactMemTable: OK
# ->   new file #5 [c00 .. c09] 129 bytes: level 2, predicted 2
# ->   sst L2 #5 129 bytes [c00 .. c09]
# ->   LOG: Level-0 table #5: started
# ->   LOG: Level-0 table #5: 129 bytes OK
# ->   LOG: Delete type=0 #3
# ->   .log files: 000004.log(0)
# -> step b (overlaps L2 only): put c05 c15
# ->   .log files: 000004.log(52)
# ->   rule: no overlap in L0
# ->   rule: no overlap in L1; L2 overlap bytes 129 <= 20971520
# ->   rule: overlaps L2 -> stop at level 1
# ->   TEST_CompactMemTable: OK
# ->   new file #7 [c05 .. c15] 130 bytes: level 1, predicted 1
# ->   sst L1 #7 130 bytes [c05 .. c15]
# ->   sst L2 #5 129 bytes [c00 .. c09]
# ->   LOG: Level-0 table #7: started
# ->   LOG: Level-0 table #7: 130 bytes OK
# ->   LOG: Delete type=0 #4
# ->   .log files: 000006.log(0)
# -> step c (overlaps L1): put c12 c20
# ->   .log files: 000006.log(52)
# ->   rule: no overlap in L0
# ->   rule: overlaps L1 -> stop at level 0
# ->   TEST_CompactMemTable: OK
# ->   new file #9 [c12 .. c20] 130 bytes: level 0, predicted 0
# ->   sst L0 #9 130 bytes [c12 .. c20]
# ->   sst L1 #7 130 bytes [c05 .. c15]
# ->   sst L2 #5 129 bytes [c00 .. c09]
# ->   LOG: Level-0 table #9: started
# ->   LOG: Level-0 table #9: 130 bytes OK
# ->   LOG: Delete type=0 #6
# ->   .log files: 000008.log(0)
# -> step d (overlaps L0 only): put c18 c25
# ->   .log files: 000008.log(52)
# ->   rule: overlaps L0 -> level 0
# ->   TEST_CompactMemTable: OK
# ->   new file #11 [c18 .. c25] 130 bytes: level 0, predicted 0
# ->   sst L0 #9 130 bytes [c12 .. c20]
# ->   sst L0 #11 130 bytes [c18 .. c25]
# ->   sst L1 #7 130 bytes [c05 .. c15]
# ->   sst L2 #5 129 bytes [c00 .. c09]
# ->   LOG: Level-0 table #11: started
# ->   LOG: Level-0 table #11: 130 bytes OK
# ->   LOG: Delete type=0 #8
# ->   .log files: 000010.log(0)
# -> step f (disjoint, db not empty): put e00 e05
# ->   .log files: 000010.log(52)
# ->   rule: no overlap in L0
# ->   rule: no overlap in L1; L2 overlap bytes 0 <= 20971520
# ->   rule: no overlap in L2; L3 overlap bytes 0 <= 20971520
# ->   rule: reached kMaxMemCompactLevel -> level 2
# ->   TEST_CompactMemTable: OK
# ->   new file #13 [e00 .. e05] 129 bytes: level 2, predicted 2
# ->   sst L0 #9 130 bytes [c12 .. c20]
# ->   sst L0 #11 130 bytes [c18 .. c25]
# ->   sst L1 #7 130 bytes [c05 .. c15]
# ->   sst L2 #5 129 bytes [c00 .. c09]
# ->   sst L2 #13 129 bytes [e00 .. e05]
# ->   LOG: Level-0 table #13: started
# ->   LOG: Level-0 table #13: 129 bytes OK
# ->   LOG: Delete type=0 #10
# ->   .log files: 000012.log(0)
# -> raw leveldb.sstables:
# -> --- level 0 ---
# ->  9:130['c12' @ 5 : 1 .. 'c20' @ 6 : 1]
# ->  11:130['c18' @ 7 : 1 .. 'c25' @ 8 : 1]
# -> --- level 1 ---
# ->  7:130['c05' @ 3 : 1 .. 'c15' @ 4 : 1]
# -> --- level 2 ---
# ->  5:129['c00' @ 1 : 1 .. 'c09' @ 2 : 1]
# ->  13:129['e00' @ 9 : 1 .. 'e05' @ 10 : 1]
# -> --- level 3 ---
# -> --- level 4 ---
# -> --- level 5 ---
# -> --- level 6 ---
```

</details>

<div align="center">

| Bước | Dải key | Phép kiểm quyết định | Level |
|:---|:---|:---|---:|
| a | `c00..c09`, database rỗng | Không chồng gì, hết vòng lặp ở level 2 | 2 |
| b | `c05..c15` | Chồng `#5` ở L2 khi xét level kế của level 1 | 1 |
| c | `c12..c20` | Chồng `#7` ở L1 khi xét level kế của level 0 | 0 |
| d | `c18..c25` | Chồng `#9` ở L0 | 0 |
| f | `e00..e05` | Database có file ở L0, L1, L2 nhưng không file nào chồng dải này | 2 |

</div>

- Bước c không chồng L2 (`c00..c09`). File dừng ở L0 chỉ vì chồng L1.
- Mỗi flush tốn hai số file: một cho log mới lúc chuyển memtable, một cho table. Table nhận 5, 7, 9, 11, 13, log nhận 4, 6, 8, 10, 12.
- `129 bytes` và `130 bytes`: cùng hai entry, khác nhau một byte vì nén prefix trong data block. `c00` và `c09` chung 2 byte đầu, `c05` và `c15` chỉ chung 1 byte ([sstable.md mục 4.1](../storage/sstable/sstable.md#41-entry-và-prefix-compression)).

Phép kiểm grandparent chỉ hiện ra khi level kế tiếp rỗng mà level sau nữa có nhiều byte. Chương trình dưới đây dựng 21 file L2, mỗi file 1992570 byte: 11 file dải `g`, 10 file dải `h`. Sau đó nó flush hai memtable: một memtable phủ cả 11 file `g`, một memtable phủ cả 10 file `h`.

<details>
<summary>Code</summary>

```cpp
// Grandparent limit of Version::PickLevelForMemTableOutput: with L0 and L1
// empty, a flushed memtable whose key range covers more than
// MaxGrandParentOverlapBytes (10 * max_file_size = 20971520) of L2 files
// stays in L0; covering less, it goes to L1.
// options.compression = kNoCompression so file sizes do not depend on snappy.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include grandparent.cpp
//     leveldb-1.23/build/libleveldb.a -o grandparent
//   rm -rf db && ./grandparent
// (-fno-rtti: libleveldb.a is built without RTTI, so a class derived from
// leveldb::EnvWrapper needs it too, see CMakeLists.txt:75-76)
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

namespace fs = std::filesystem;

// Env that knows when every scheduled background job has returned, so the
// program reads the directory only after RemoveObsoleteFiles finished.
class idle_env : public leveldb::EnvWrapper {
 public:
  idle_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  struct job {
    idle_env* env;
    void (*fn)(void*);
    void* arg;
  };
  void Schedule(void (*fn)(void*), void* arg) override {
    {
      std::lock_guard<std::mutex> l(mu_);
      pending_++;
    }
    target()->Schedule(&run, new job{this, fn, arg});
  }
  void wait_idle() {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait(l, [this] { return pending_ == 0; });
  }

 private:
  static void run(void* p) {
    job* j = static_cast<job*>(p);
    j->fn(j->arg);
    {
      std::lock_guard<std::mutex> l(j->env->mu_);
      j->env->pending_--;
    }
    j->env->cv_.notify_all();
    delete j;
  }
  std::mutex mu_;
  std::condition_variable cv_;
  int pending_ = 0;
};

struct file_info {
  int level;
  unsigned long number;
  unsigned long size;
  std::string lo, hi;
};

// Parse leveldb.sstables: " 5:123['c00' @ 1 : 1 .. 'c09' @ 10 : 1]"
std::vector<file_info> parse_sst(const std::string& s) {
  std::vector<file_info> out;
  std::istringstream in(s);
  std::string line;
  int level = -1;
  while (std::getline(in, line)) {
    if (line.rfind("--- level ", 0) == 0) {
      level = std::stoi(line.substr(10));
      continue;
    }
    file_info f;
    f.level = level;
    std::sscanf(line.c_str(), " %lu:%lu[", &f.number, &f.size);
    size_t a = line.find("['") + 2;
    f.lo = line.substr(a, line.find("' @", a) - a);
    size_t b = line.find(".. '") + 4;
    f.hi = line.substr(b, line.find("' @", b) - b);
    out.push_back(f);
  }
  return out;
}

std::string sstables(leveldb::DB* db) {
  std::string s;
  db->GetProperty("leveldb.sstables", &s);
  return s;
}

// leveldb.sstables, one line per file; empty levels are not printed.
void print_sst(leveldb::DB* db) {
  for (auto& f : parse_sst(sstables(db))) {
    std::printf("  sst L%d #%lu %lu bytes [%s .. %s]\n", f.level, f.number,
                f.size, f.lo.c_str(), f.hi.c_str());
  }
}

// New lines of db/LOG since *off, without the "date-time thread_id " header.
void print_log(const std::string& path, long* off) {
  std::ifstream in(path);
  in.seekg(*off);
  std::string line;
  while (std::getline(in, line)) {
    size_t p = line.find(' ');
    p = line.find(' ', p + 1);
    std::printf("  LOG: %s\n", line.substr(p + 1).c_str());
  }
  in.clear();
  in.seekg(0, std::ios::end);
  *off = in.tellg();
}

void print_logs(const std::string& dir) {
  std::set<std::string> names;
  for (auto& e : fs::directory_iterator(dir)) {
    if (e.path().extension() == ".log") names.insert(e.path().filename());
  }
  std::printf("  .log files:");
  for (auto& n : names) {
    std::printf(" %s(%lu)", n.c_str(),
                (unsigned long)fs::file_size(dir + "/" + n));
  }
  std::printf("\n");
}

bool overlap(const file_info& f, const std::string& lo, const std::string& hi) {
  return !(f.hi < lo || f.lo > hi);
}

const long max_gp = 10L * 2 * 1048576;  // MaxGrandParentOverlapBytes

// Same steps as Version::PickLevelForMemTableOutput, on parsed files.
int predict(const std::vector<file_info>& files, const std::string& lo,
            const std::string& hi) {
  auto any_overlap = [&](int lv) {
    for (auto& f : files)
      if (f.level == lv && overlap(f, lo, hi)) return true;
    return false;
  };
  auto bytes = [&](int lv) {
    long sum = 0;
    for (auto& f : files)
      if (f.level == lv && overlap(f, lo, hi)) sum += f.size;
    return sum;
  };
  if (any_overlap(0)) {
    std::printf("  rule: overlaps L0 -> level 0\n");
    return 0;
  }
  std::printf("  rule: no overlap in L0\n");
  int level = 0;
  while (level < 2) {
    if (any_overlap(level + 1)) {
      std::printf("  rule: overlaps L%d -> stop at level %d\n", level + 1,
                  level);
      return level;
    }
    long sum = bytes(level + 2);
    std::printf("  rule: no overlap in L%d; L%d overlap bytes %ld %s %ld\n",
                level + 1, level + 2, sum, sum > max_gp ? ">" : "<=", max_gp);
    if (sum > max_gp) {
      std::printf("  rule: grandparent limit -> stop at level %d\n", level);
      return level;
    }
    level++;
  }
  std::printf("  rule: reached kMaxMemCompactLevel -> level 2\n");
  return level;
}

void step(leveldb::DB* db, idle_env* env, long* off, const char* name,
          const std::vector<std::string>& keys, bool show_sst) {
  std::printf("step %s: put", name);
  for (auto& k : keys) std::printf(" %s", k.c_str());
  std::printf("\n");
  std::vector<file_info> before = parse_sst(sstables(db));
  for (auto& k : keys) db->Put(leveldb::WriteOptions(), k, "v");
  std::string lo = keys.front(), hi = keys.back();
  print_logs("db");
  int want = predict(before, lo, hi);
  leveldb::Status s =
      static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
  env->wait_idle();
  std::printf("  TEST_CompactMemTable: %s\n", s.ToString().c_str());
  std::set<unsigned long> old;
  for (auto& f : before) old.insert(f.number);
  for (auto& f : parse_sst(sstables(db))) {
    if (!old.count(f.number)) {
      std::printf("  new file #%lu [%s .. %s] %lu bytes: level %d, predicted %d\n",
                  f.number, f.lo.c_str(), f.hi.c_str(), f.size, f.level, want);
    }
  }
  if (show_sst) print_sst(db);
  print_log("db/LOG", off);
  print_logs("db");
}

// One memtable of n keys prefix%05d starting at first, value 1000 bytes,
// flushed; prints where the file landed.
void bulk(leveldb::DB* db, idle_env* env, long* off, char prefix, int first,
          int n) {
  std::set<unsigned long> old;
  for (auto& f : parse_sst(sstables(db))) old.insert(f.number);
  char key[16];
  std::string val(1000, 'x');
  for (int i = first; i < first + n; i++) {
    std::snprintf(key, sizeof(key), "%c%05d", prefix, i);
    db->Put(leveldb::WriteOptions(), key, val);
  }
  static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
  env->wait_idle();
  for (auto& f : parse_sst(sstables(db))) {
    if (!old.count(f.number)) {
      std::printf("bulk #%lu [%s .. %s] %lu bytes: level %d\n", f.number,
                  f.lo.c_str(), f.hi.c_str(), f.size, f.level);
    }
  }
  std::ifstream in("db/LOG");
  in.seekg(0, std::ios::end);
  *off = in.tellg();
}

int main() {
  idle_env env;
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  opt.env = &env;
  leveldb::DB* db;
  leveldb::Status s = leveldb::DB::Open(opt, "db", &db);
  std::printf("open: %s\n", s.ToString().c_str());
  env.wait_idle();
  long off = 0;
  print_log("db/LOG", &off);

  const int per = 1950;
  for (int i = 0; i < 11; i++) bulk(db, &env, &off, 'g', i * per, per);
  for (int i = 0; i < 10; i++) bulk(db, &env, &off, 'h', i * per, per);
  std::printf("after bulk load:\n");
  print_sst(db);
  print_logs("db");

  step(db, &env, &off, "e1 (covers all 11 g files)", {"g00000", "g21449"},
       false);
  step(db, &env, &off, "e2 (covers all 10 h files)", {"h00000", "h19499"},
       true);
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  grandparent.cpp leveldb-1.23/build/libleveldb.a -o grandparent
rm -rf db && ./grandparent
# -> open: OK
# ->   LOG: Creating DB db since it was missing.
# ->   LOG: Delete type=3 #1
# -> bulk #5 [g00000 .. g01949] 1992570 bytes: level 2
# -> bulk #7 [g01950 .. g03899] 1992570 bytes: level 2
# -> bulk #9 [g03900 .. g05849] 1992570 bytes: level 2
# -> bulk #11 [g05850 .. g07799] 1992570 bytes: level 2
# -> bulk #13 [g07800 .. g09749] 1992570 bytes: level 2
# -> bulk #15 [g09750 .. g11699] 1992570 bytes: level 2
# -> bulk #17 [g11700 .. g13649] 1992570 bytes: level 2
# -> bulk #19 [g13650 .. g15599] 1992570 bytes: level 2
# -> bulk #21 [g15600 .. g17549] 1992570 bytes: level 2
# -> bulk #23 [g17550 .. g19499] 1992570 bytes: level 2
# -> bulk #25 [g19500 .. g21449] 1992570 bytes: level 2
# -> bulk #27 [h00000 .. h01949] 1992570 bytes: level 2
# -> bulk #29 [h01950 .. h03899] 1992570 bytes: level 2
# -> bulk #31 [h03900 .. h05849] 1992570 bytes: level 2
# -> bulk #33 [h05850 .. h07799] 1992570 bytes: level 2
# -> bulk #35 [h07800 .. h09749] 1992570 bytes: level 2
# -> bulk #37 [h09750 .. h11699] 1992570 bytes: level 2
# -> bulk #39 [h11700 .. h13649] 1992570 bytes: level 2
# -> bulk #41 [h13650 .. h15599] 1992570 bytes: level 2
# -> bulk #43 [h15600 .. h17549] 1992570 bytes: level 2
# -> bulk #45 [h17550 .. h19499] 1992570 bytes: level 2
# -> after bulk load:
# ->   sst L2 #5 1992570 bytes [g00000 .. g01949]
# ->   sst L2 #7 1992570 bytes [g01950 .. g03899]
# ->   sst L2 #9 1992570 bytes [g03900 .. g05849]
# ->   sst L2 #11 1992570 bytes [g05850 .. g07799]
# ->   sst L2 #13 1992570 bytes [g07800 .. g09749]
# ->   sst L2 #15 1992570 bytes [g09750 .. g11699]
# ->   sst L2 #17 1992570 bytes [g11700 .. g13649]
# ->   sst L2 #19 1992570 bytes [g13650 .. g15599]
# ->   sst L2 #21 1992570 bytes [g15600 .. g17549]
# ->   sst L2 #23 1992570 bytes [g17550 .. g19499]
# ->   sst L2 #25 1992570 bytes [g19500 .. g21449]
# ->   sst L2 #27 1992570 bytes [h00000 .. h01949]
# ->   sst L2 #29 1992570 bytes [h01950 .. h03899]
# ->   sst L2 #31 1992570 bytes [h03900 .. h05849]
# ->   sst L2 #33 1992570 bytes [h05850 .. h07799]
# ->   sst L2 #35 1992570 bytes [h07800 .. h09749]
# ->   sst L2 #37 1992570 bytes [h09750 .. h11699]
# ->   sst L2 #39 1992570 bytes [h11700 .. h13649]
# ->   sst L2 #41 1992570 bytes [h13650 .. h15599]
# ->   sst L2 #43 1992570 bytes [h15600 .. h17549]
# ->   sst L2 #45 1992570 bytes [h17550 .. h19499]
# ->   .log files: 000044.log(0)
# -> step e1 (covers all 11 g files): put g00000 g21449
# ->   .log files: 000044.log(58)
# ->   rule: no overlap in L0
# ->   rule: no overlap in L1; L2 overlap bytes 21918270 > 20971520
# ->   rule: grandparent limit -> stop at level 0
# ->   TEST_CompactMemTable: OK
# ->   new file #47 [g00000 .. g21449] 136 bytes: level 0, predicted 0
# ->   LOG: Level-0 table #47: started
# ->   LOG: Level-0 table #47: 136 bytes OK
# ->   LOG: Delete type=0 #44
# ->   .log files: 000046.log(0)
# -> step e2 (covers all 10 h files): put h00000 h19499
# ->   .log files: 000046.log(58)
# ->   rule: no overlap in L0
# ->   rule: no overlap in L1; L2 overlap bytes 19925700 <= 20971520
# ->   rule: overlaps L2 -> stop at level 1
# ->   TEST_CompactMemTable: OK
# ->   new file #49 [h00000 .. h19499] 136 bytes: level 1, predicted 1
# ->   sst L0 #47 136 bytes [g00000 .. g21449]
# ->   sst L1 #49 136 bytes [h00000 .. h19499]
# ->   sst L2 #5 1992570 bytes [g00000 .. g01949]
# ->   sst L2 #7 1992570 bytes [g01950 .. g03899]
# ->   sst L2 #9 1992570 bytes [g03900 .. g05849]
# ->   sst L2 #11 1992570 bytes [g05850 .. g07799]
# ->   sst L2 #13 1992570 bytes [g07800 .. g09749]
# ->   sst L2 #15 1992570 bytes [g09750 .. g11699]
# ->   sst L2 #17 1992570 bytes [g11700 .. g13649]
# ->   sst L2 #19 1992570 bytes [g13650 .. g15599]
# ->   sst L2 #21 1992570 bytes [g15600 .. g17549]
# ->   sst L2 #23 1992570 bytes [g17550 .. g19499]
# ->   sst L2 #25 1992570 bytes [g19500 .. g21449]
# ->   sst L2 #27 1992570 bytes [h00000 .. h01949]
# ->   sst L2 #29 1992570 bytes [h01950 .. h03899]
# ->   sst L2 #31 1992570 bytes [h03900 .. h05849]
# ->   sst L2 #33 1992570 bytes [h05850 .. h07799]
# ->   sst L2 #35 1992570 bytes [h07800 .. h09749]
# ->   sst L2 #37 1992570 bytes [h09750 .. h11699]
# ->   sst L2 #39 1992570 bytes [h11700 .. h13649]
# ->   sst L2 #41 1992570 bytes [h13650 .. h15599]
# ->   sst L2 #43 1992570 bytes [h15600 .. h17549]
# ->   sst L2 #45 1992570 bytes [h17550 .. h19499]
# ->   LOG: Level-0 table #49: started
# ->   LOG: Level-0 table #49: 136 bytes OK
# ->   LOG: Delete type=0 #46
# ->   .log files: 000048.log(0)
```

</details>

- Bước e1: L0 và L1 rỗng, nhưng phần chồng ở L2 là $11 \cdot 1992570 = 21918270 > 20971520$, nên file `#47` dừng ở L0.
- Bước e2: phần chồng là $10 \cdot 1992570 = 19925700 \le 20971520$, nên level lên 1. Vòng sau thấy dải chồng L2, nên file `#49` dừng ở L1.
- Một file L2 nữa đủ đổi kết quả, vì ngưỡng 20971520 nằm giữa 10 và 11 lần 1992570.

Các phép tính ở trên:

```bash
python3 - <<'EOF'
limit = 10 * 2 * 2**20
print(limit, 11 * 1992570, 10 * 1992570)
print(10 * 1992570 <= limit < 11 * 1992570)
EOF
# -> 20971520 21918270 19925700
# -> True
```

Hằng số này vốn dùng cho compaction: comment ở [`db/version_set.cc` dòng 28-29](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L28-L29) nói nó là số byte chồng tối đa ở grandparent trước khi compaction ngừng ghi vào một file output (mục 7.3). Lý do dùng lại ở đây là suy luận, source không ghi. File nhỏ đặt ở L1 mà chồng hơn 20 MiB ở L2 thì lần compaction L1 sang L2 sau đó phải đọc và ghi lại hơn 20 MiB chỉ vì một file nhỏ.

### 4.3. Xoá log cũ

Log cũ chỉ được xoá sau khi table đã ghi xong và MANIFEST đã ghi `LogNumber` mới. `CompactMemTable` đặt `LogNumber` bằng số của log hiện tại, tức log được tạo lúc chuyển memtable, và đặt `PrevLogNumber` về 0 ([`db/db_impl.cc` dòng 565-569](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L565-L569)). Hai trường này và file mới nằm trong cùng một `VersionEdit`, ghi bằng một lần `LogAndApply`. Sau đó `RemoveObsoleteFiles` xoá log có số nhỏ hơn `LogNumber` và khác `PrevLogNumber` ([dòng 247-249](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L247-L249)).

Chương trình dưới đây ghi hai key vào `db1` rồi ép flush. Nó in các file `.log` và MANIFEST trước flush, ngay khi thread nền tạo file `.ldb`, và sau flush. `db2` làm giống hệt, nhưng `Env` trả lỗi khi `BuildTable` tạo file `.ldb`. Sau đó `db2` được mở lại bằng `Env` thường.

<details>
<summary>Code</summary>

```cpp
// When is the old .log deleted? Lists .log files before the flush, at the
// moment BuildTable creates the .ldb (Env hook), and after the flush; shows
// the "Delete type=0" line of db/LOG and LogNumber in the MANIFEST. db2
// repeats this with the .ldb creation failing.
// options.compression = kNoCompression so file sizes do not depend on snappy.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include log_delete.cpp
//     leveldb-1.23/build/libleveldb.a -o log_delete
//   rm -rf db1 db2 && ./log_delete
// (-fno-rtti: libleveldb.a is built without RTTI, so a class derived from
// leveldb::EnvWrapper needs it too, see CMakeLists.txt:75-76)
#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

namespace fs = std::filesystem;

// Env that knows when every scheduled background job has returned, so the
// program reads the directory only after RemoveObsoleteFiles finished.
class idle_env : public leveldb::EnvWrapper {
 public:
  idle_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  struct job {
    idle_env* env;
    void (*fn)(void*);
    void* arg;
  };
  void Schedule(void (*fn)(void*), void* arg) override {
    {
      std::lock_guard<std::mutex> l(mu_);
      pending_++;
    }
    target()->Schedule(&run, new job{this, fn, arg});
  }
  void wait_idle() {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait(l, [this] { return pending_ == 0; });
  }

 private:
  static void run(void* p) {
    job* j = static_cast<job*>(p);
    j->fn(j->arg);
    {
      std::lock_guard<std::mutex> l(j->env->mu_);
      j->env->pending_--;
    }
    j->env->cv_.notify_all();
    delete j;
  }
  std::mutex mu_;
  std::condition_variable cv_;
  int pending_ = 0;
};

// leveldb.sstables without the empty "--- level N ---" headers.
void print_sst(leveldb::DB* db) {
  std::string s, line;
  db->GetProperty("leveldb.sstables", &s);
  std::istringstream in(s);
  std::string head;
  while (std::getline(in, line)) {
    if (line.rfind("--- level ", 0) == 0) {
      head = line;
    } else {
      if (!head.empty()) std::printf("  %s\n", head.c_str());
      head.clear();
      std::printf("  %s\n", line.c_str());
    }
  }
}

// New lines of db/LOG since *off, without the "date-time thread_id " header.
// A run of "Delete type=" lines follows readdir order (GetChildren), which
// changes between runs, so each run is printed sorted.
void print_log(const std::string& path, long* off) {
  std::ifstream in(path);
  in.seekg(*off);
  std::string line;
  std::vector<std::string> run;
  auto flush_run = [&] {
    std::sort(run.begin(), run.end());
    for (auto& r : run) std::printf("  LOG: %s (sorted)\n", r.c_str());
    run.clear();
  };
  while (std::getline(in, line)) {
    size_t p = line.find(' ');
    std::string msg = line.substr(line.find(' ', p + 1) + 1);
    if (msg.rfind("Delete type=", 0) == 0) {
      run.push_back(msg);
      continue;
    }
    flush_run();
    std::printf("  LOG: %s\n", msg.c_str());
  }
  flush_run();
  in.clear();
  in.seekg(0, std::ios::end);
  *off = in.tellg();
}

void print_logs(const std::string& dir) {
  std::set<std::string> names;
  for (auto& e : fs::directory_iterator(dir)) {
    if (e.path().extension() == ".log") names.insert(e.path().filename());
  }
  std::printf("  .log files:");
  for (auto& n : names) {
    std::printf(" %s(%lu)", n.c_str(),
                (unsigned long)fs::file_size(dir + "/" + n));
  }
  std::printf("\n");
}

// Env hook on table creation: print the .log files at the moment BuildTable
// opens the new .ldb, and optionally fail that open.
class probe_env : public idle_env {
 public:
  std::string dir;
  bool fail_ldb = false;
  leveldb::Status NewWritableFile(const std::string& f,
                                  leveldb::WritableFile** r) override {
    if (f.size() > 4 && f.compare(f.size() - 4, 4, ".ldb") == 0) {
      std::printf("  [bg] NewWritableFile %s\n", f.c_str());
      print_logs(dir);
      if (fail_ldb) return leveldb::Status::IOError(f, "injected");
    }
    return idle_env::NewWritableFile(f, r);
  }
};

// leveldbutil dump of the MANIFEST named in CURRENT.
void dump_manifest(const std::string& dir) {
  std::ifstream in(dir + "/CURRENT");
  std::string name;
  std::getline(in, name);
  std::printf("  CURRENT -> %s\n", name.c_str());
  std::fflush(stdout);
  std::string cmd = "leveldb-1.23/build/leveldbutil dump " + dir + "/" + name +
                    " | sed 's/^/  /'";
  if (std::system(cmd.c_str()) != 0) std::printf("  dump failed\n");
}

void run(const std::string& dir, bool fail) {
  probe_env env;
  env.dir = dir;
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  opt.env = &env;
  leveldb::DB* db;
  leveldb::Status s = leveldb::DB::Open(opt, dir, &db);
  env.wait_idle();
  long off = 0;
  print_log(dir + "/LOG", &off);
  db->Put(leveldb::WriteOptions(), "a", "1");
  db->Put(leveldb::WriteOptions(), "b", "2");
  std::printf("before flush:\n");
  print_logs(dir);
  dump_manifest(dir);

  env.fail_ldb = fail;
  s = static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
  env.wait_idle();
  std::printf("TEST_CompactMemTable: %s\n", s.ToString().c_str());
  std::printf("after flush:\n");
  print_sst(db);
  print_log(dir + "/LOG", &off);
  print_logs(dir);
  dump_manifest(dir);
  if (fail) {
    s = db->Put(leveldb::WriteOptions(), "c", "3");
    std::printf("Put(c) after failed flush: %s\n", s.ToString().c_str());
  }
  delete db;
  if (!fail) return;

  std::printf("reopen %s with a normal Env:\n", dir.c_str());
  idle_env env2;
  opt.env = &env2;
  s = leveldb::DB::Open(opt, dir, &db);
  env2.wait_idle();
  std::printf("  open: %s\n", s.ToString().c_str());
  off = 0;
  print_log(dir + "/LOG", &off);
  print_sst(db);
  print_logs(dir);
  dump_manifest(dir);
  std::string v;
  s = db->Get(leveldb::ReadOptions(), "a", &v);
  std::printf("  Get(a): %s %s\n", s.ToString().c_str(), v.c_str());
  delete db;
}

int main() {
  std::printf("== db1: flush succeeds\n");
  run("db1", false);
  std::printf("== db2: creating the .ldb fails\n");
  run("db2", true);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  log_delete.cpp leveldb-1.23/build/libleveldb.a -o log_delete
rm -rf db1 db2 && ./log_delete
# -> == db1: flush succeeds
# ->   LOG: Creating DB db1 since it was missing.
# ->   LOG: Delete type=3 #1 (sorted)
# -> before flush:
# ->   .log files: 000003.log(48)
# ->   CURRENT -> MANIFEST-000002
# ->   --- offset 0; VersionEdit {
# ->     Comparator: leveldb.BytewiseComparator
# ->   }
# ->   --- offset 35; VersionEdit {
# ->     LogNumber: 3
# ->     PrevLogNumber: 0
# ->     NextFile: 4
# ->     LastSeq: 0
# ->   }
# ->   [bg] NewWritableFile db1/000005.ldb
# ->   .log files: 000003.log(48) 000004.log(0)
# -> TEST_CompactMemTable: OK
# -> after flush:
# ->   --- level 2 ---
# ->    5:127['a' @ 1 : 1 .. 'b' @ 2 : 1]
# ->   LOG: Level-0 table #5: started
# ->   LOG: Level-0 table #5: 127 bytes OK
# ->   LOG: Delete type=0 #3 (sorted)
# ->   .log files: 000004.log(0)
# ->   CURRENT -> MANIFEST-000002
# ->   --- offset 0; VersionEdit {
# ->     Comparator: leveldb.BytewiseComparator
# ->   }
# ->   --- offset 35; VersionEdit {
# ->     LogNumber: 3
# ->     PrevLogNumber: 0
# ->     NextFile: 4
# ->     LastSeq: 0
# ->   }
# ->   --- offset 50; VersionEdit {
# ->     LogNumber: 4
# ->     PrevLogNumber: 0
# ->     NextFile: 6
# ->     LastSeq: 2
# ->     AddFile: 2 5 127 'a' @ 1 : 1 .. 'b' @ 2 : 1
# ->   }
# -> == db2: creating the .ldb fails
# ->   LOG: Creating DB db2 since it was missing.
# ->   LOG: Delete type=3 #1 (sorted)
# -> before flush:
# ->   .log files: 000003.log(48)
# ->   CURRENT -> MANIFEST-000002
# ->   --- offset 0; VersionEdit {
# ->     Comparator: leveldb.BytewiseComparator
# ->   }
# ->   --- offset 35; VersionEdit {
# ->     LogNumber: 3
# ->     PrevLogNumber: 0
# ->     NextFile: 4
# ->     LastSeq: 0
# ->   }
# ->   [bg] NewWritableFile db2/000005.ldb
# ->   .log files: 000003.log(48) 000004.log(0)
# -> TEST_CompactMemTable: IO error: db2/000005.ldb: injected
# -> after flush:
# ->   LOG: Level-0 table #5: started
# ->   LOG: Level-0 table #5: 0 bytes IO error: db2/000005.ldb: injected
# ->   .log files: 000003.log(48) 000004.log(0)
# ->   CURRENT -> MANIFEST-000002
# ->   --- offset 0; VersionEdit {
# ->     Comparator: leveldb.BytewiseComparator
# ->   }
# ->   --- offset 35; VersionEdit {
# ->     LogNumber: 3
# ->     PrevLogNumber: 0
# ->     NextFile: 4
# ->     LastSeq: 0
# ->   }
# -> Put(c) after failed flush: IO error: db2/000005.ldb: injected
# -> reopen db2 with a normal Env:
# ->   open: OK
# ->   LOG: Recovering log #3
# ->   LOG: Level-0 table #5: started
# ->   LOG: Level-0 table #5: 127 bytes OK
# ->   LOG: Recovering log #4
# ->   LOG: Delete type=0 #3 (sorted)
# ->   LOG: Delete type=0 #4 (sorted)
# ->   LOG: Delete type=3 #2 (sorted)
# ->   --- level 0 ---
# ->    5:127['a' @ 1 : 1 .. 'b' @ 2 : 1]
# ->   .log files: 000006.log(0)
# ->   CURRENT -> MANIFEST-000004
# ->   --- offset 0; VersionEdit {
# ->     Comparator: leveldb.BytewiseComparator
# ->   }
# ->   --- offset 35; VersionEdit {
# ->     LogNumber: 6
# ->     PrevLogNumber: 0
# ->     NextFile: 7
# ->     LastSeq: 2
# ->     AddFile: 0 5 127 'a' @ 1 : 1 .. 'b' @ 2 : 1
# ->   }
# ->   Get(a): OK 1
```

</details>

<div align="center">

| Thời điểm trong `db1` | File `.log` | MANIFEST |
|:---|:---|:---|
| Sau hai `Put` | `000003.log(48)` | `LogNumber: 3` |
| Thread nền tạo `000005.ldb` | `000003.log(48)`, `000004.log(0)` | Chưa đổi |
| Sau flush | `000004.log(0)` | Thêm `LogNumber: 4`, `AddFile: 2 5 127 ...` trong cùng một edit |

</div>

- Trong lúc flush, log cũ và log mới cùng nằm trên đĩa. Log 3 vẫn chứa dữ liệu của memtable đang được flush.
- Không có lúc nào MANIFEST đã bỏ log 3 mà chưa có file 5, vì cả hai thay đổi ghi trong một record.
- `NextFile: 6`: số 4 đã dùng cho log mới, số 5 cho table.

Ca lỗi `db2`:

- `IO error: db2/000005.ldb: injected`: `BuildTable` trả lỗi ngay khi tạo file thất bại ([`db/builder.cc` dòng 26-29](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L26-L29)). `CompactMemTable` không ghi MANIFEST và gọi `RecordBackgroundError`.
- Không có dòng `Delete`, log 3 còn nguyên. `RemoveObsoleteFiles` tự trả về khi có lỗi nền ([`db/db_impl.cc` dòng 228-232](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L228-L232)).
- `Put(c) after failed flush: IO error`: từ lúc đó mọi lần ghi trả về lỗi nền, ở nhánh đầu của `MakeRoomForWrite` (mục 3.2).
- Mở lại với `Env` thường: log 3 được replay và flush thành `#5`, `Get(a)` trả `1`. Dữ liệu không mất vì log cũ không bị xoá. File `#5` lần này ở L0, lý do ở mục 4.4.

> **Flush lỗi làm database ngừng nhận ghi tới khi mở lại.** Lỗi được giữ trong `bg_error_`. Biến này chỉ được gán trong `RecordBackgroundError` ([`db/db_impl.cc` dòng 654-660](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L654-L660)), và không chỗ nào trong bản 1.23 đặt nó về OK. Thread nền cũng ngừng lên lịch việc mới khi có lỗi này ([dòng 668](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L668)).

### 4.4. Flush khi mở database

Khi mở database, `RecoverLogFile` replay log vào một memtable riêng. Memtable vượt `write_buffer_size` thì flush ngay ([`db/db_impl.cc` dòng 455-466](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L455-L466)), và phần còn lại được flush ở cuối log ([dòng 493-500](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L493-L500)). Cả hai chỗ gọi `WriteLevel0Table(mem, edit, nullptr)`. Với `base` null, `WriteLevel0Table` không gọi `PickLevelForMemTableOutput` và giữ level 0 ([dòng 531-537](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L531-L537)). Ngoại lệ là `reuse_logs = true`: log cuối chưa phải flush giữa chừng thì được dùng tiếp, memtable replay thành memtable hiện tại, và không có flush nào ([dòng 471-491](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L471-L491)).

Chương trình dưới đây ghi cùng mười key vào bốn database. `db0` là đối chứng, flush lúc đang mở. `dba` đóng rồi mở lại với options mặc định, `dbb` mở lại với `reuse_logs = true`. `dbc` ghi 120 key value 1000 byte, rồi mở lại với `write_buffer_size` 64 KiB để replay phải flush nhiều lần.

<details>
<summary>Code</summary>

```cpp
// Does the flush done while replaying a .log at DB::Open always go to L0?
// RecoverLogFile calls WriteLevel0Table(mem, edit, nullptr): no base
// version, so PickLevelForMemTableOutput is never called. Control: the same
// keys flushed with TEST_CompactMemTable go to L2.
// options.compression = kNoCompression so file sizes do not depend on snappy.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include recover_l0.cpp
//     leveldb-1.23/build/libleveldb.a -o recover_l0
//   rm -rf db0 dba dbb dbc && ./recover_l0
// (-fno-rtti: libleveldb.a is built without RTTI, so a class derived from
// leveldb::EnvWrapper needs it too, see CMakeLists.txt:75-76)
#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

namespace fs = std::filesystem;

// Env that knows when every scheduled background job has returned, so the
// program reads the directory only after RemoveObsoleteFiles finished.
class idle_env : public leveldb::EnvWrapper {
 public:
  idle_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  struct job {
    idle_env* env;
    void (*fn)(void*);
    void* arg;
  };
  void Schedule(void (*fn)(void*), void* arg) override {
    {
      std::lock_guard<std::mutex> l(mu_);
      pending_++;
    }
    target()->Schedule(&run, new job{this, fn, arg});
  }
  void wait_idle() {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait(l, [this] { return pending_ == 0; });
  }

 private:
  static void run(void* p) {
    job* j = static_cast<job*>(p);
    j->fn(j->arg);
    {
      std::lock_guard<std::mutex> l(j->env->mu_);
      j->env->pending_--;
    }
    j->env->cv_.notify_all();
    delete j;
  }
  std::mutex mu_;
  std::condition_variable cv_;
  int pending_ = 0;
};

// leveldb.sstables without the empty "--- level N ---" headers.
void print_sst(leveldb::DB* db) {
  std::string s, line;
  db->GetProperty("leveldb.sstables", &s);
  std::istringstream in(s);
  std::string head;
  while (std::getline(in, line)) {
    if (line.rfind("--- level ", 0) == 0) {
      head = line;
    } else {
      if (!head.empty()) std::printf("  %s\n", head.c_str());
      head.clear();
      std::printf("  %s\n", line.c_str());
    }
  }
}

// New lines of db/LOG since *off, without the "date-time thread_id " header.
// A run of "Delete type=" lines follows readdir order (GetChildren), which
// changes between runs, so each run is printed sorted.
void print_log(const std::string& path, long* off) {
  std::ifstream in(path);
  in.seekg(*off);
  std::string line;
  std::vector<std::string> run;
  auto flush_run = [&] {
    std::sort(run.begin(), run.end());
    for (auto& r : run) std::printf("  LOG: %s (sorted)\n", r.c_str());
    run.clear();
  };
  while (std::getline(in, line)) {
    size_t p = line.find(' ');
    std::string msg = line.substr(line.find(' ', p + 1) + 1);
    if (msg.rfind("Delete type=", 0) == 0) {
      run.push_back(msg);
      continue;
    }
    flush_run();
    std::printf("  LOG: %s\n", msg.c_str());
  }
  flush_run();
  in.clear();
  in.seekg(0, std::ios::end);
  *off = in.tellg();
}

void print_logs(const std::string& dir) {
  std::set<std::string> names;
  for (auto& e : fs::directory_iterator(dir)) {
    if (e.path().extension() == ".log") names.insert(e.path().filename());
  }
  std::printf("  .log files:");
  for (auto& n : names) {
    std::printf(" %s(%lu)", n.c_str(),
                (unsigned long)fs::file_size(dir + "/" + n));
  }
  std::printf("\n");
}

leveldb::DB* open_db(const std::string& dir, idle_env* env, size_t wbuf,
                     bool reuse) {
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  opt.env = env;
  opt.write_buffer_size = wbuf;
  opt.reuse_logs = reuse;
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(opt, dir, &db);
  env->wait_idle();
  std::printf("  open: %s\n", s.ToString().c_str());
  return db;
}

// Write n keys "r000".., value of vlen bytes, into a fresh database and
// close it without a flush: the data lives only in the .log file.
// With watch > 0, also print after which Put the memtable usage first
// exceeds watch bytes (the replay flushes at the same point).
void fill(const std::string& dir, idle_env* env, int n, size_t vlen,
          size_t watch) {
  leveldb::DB* db = open_db(dir, env, 4 << 20, false);
  char key[16];
  bool seen = false;
  for (int i = 0; i < n; i++) {
    std::snprintf(key, sizeof(key), "r%03d", i);
    db->Put(leveldb::WriteOptions(), key, std::string(vlen, 'x'));
    std::string u;
    db->GetProperty("leveldb.approximate-memory-usage", &u);
    if (watch > 0 && !seen && std::stoul(u) > watch) {
      std::printf("  memtable usage %s > %zu first after Put #%d\n",
                  u.c_str(), watch, i + 1);
      seen = true;
    }
  }
  print_sst(db);
  print_logs(dir);
  delete db;
}

void reopen(const std::string& dir, idle_env* env, size_t wbuf, bool reuse) {
  std::printf("reopen %s write_buffer_size=%zu reuse_logs=%d\n", dir.c_str(),
              wbuf, reuse);
  leveldb::DB* db = open_db(dir, env, wbuf, reuse);
  long off = 0;
  print_log(dir + "/LOG", &off);
  print_sst(db);
  print_logs(dir);
  std::string v;
  leveldb::Status s = db->Get(leveldb::ReadOptions(), "r000", &v);
  std::printf("  Get(r000): %s, %zu bytes\n", s.ToString().c_str(), v.size());
  delete db;
}

int main() {
  idle_env env;

  std::printf("== control: same 10 keys, TEST_CompactMemTable while open\n");
  leveldb::DB* db = open_db("db0", &env, 4 << 20, false);
  char key[16];
  for (int i = 0; i < 10; i++) {
    std::snprintf(key, sizeof(key), "r%03d", i);
    db->Put(leveldb::WriteOptions(), key, std::string(100, 'x'));
  }
  leveldb::Status s = static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
  env.wait_idle();
  std::printf("  TEST_CompactMemTable: %s\n", s.ToString().c_str());
  print_sst(db);
  delete db;

  std::printf("== A: 10 keys, close, reopen with defaults\n");
  fill("dba", &env, 10, 100, 0);
  reopen("dba", &env, 4 << 20, false);

  std::printf("== B: 10 keys, close, reopen with reuse_logs=true\n");
  fill("dbb", &env, 10, 100, 0);
  reopen("dbb", &env, 4 << 20, true);

  std::printf("== C: 120 keys of 1000 bytes, close, reopen with a 64 KiB "
              "write buffer\n");
  fill("dbc", &env, 120, 1000, 64 << 10);
  reopen("dbc", &env, 64 << 10, false);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  recover_l0.cpp leveldb-1.23/build/libleveldb.a -o recover_l0
rm -rf db0 dba dbb dbc && ./recover_l0
# -> == control: same 10 keys, TEST_CompactMemTable while open
# ->   open: OK
# ->   TEST_CompactMemTable: OK
# ->   --- level 2 ---
# ->    5:1225['r000' @ 1 : 1 .. 'r009' @ 10 : 1]
# -> == A: 10 keys, close, reopen with defaults
# ->   open: OK
# ->   .log files: 000003.log(1260)
# -> reopen dba write_buffer_size=4194304 reuse_logs=0
# ->   open: OK
# ->   LOG: Recovering log #3
# ->   LOG: Level-0 table #5: started
# ->   LOG: Level-0 table #5: 1225 bytes OK
# ->   LOG: Delete type=0 #3 (sorted)
# ->   LOG: Delete type=3 #2 (sorted)
# ->   --- level 0 ---
# ->    5:1225['r000' @ 1 : 1 .. 'r009' @ 10 : 1]
# ->   .log files: 000006.log(0)
# ->   Get(r000): OK, 100 bytes
# -> == B: 10 keys, close, reopen with reuse_logs=true
# ->   open: OK
# ->   .log files: 000003.log(1260)
# -> reopen dbb write_buffer_size=4194304 reuse_logs=1
# ->   open: OK
# ->   LOG: Reusing MANIFEST dbb/MANIFEST-000002
# ->   LOG: Recovering log #3
# ->   LOG: Reusing old log dbb/000003.log 
# ->   .log files: 000003.log(1260)
# ->   Get(r000): OK, 100 bytes
# -> == C: 120 keys of 1000 bytes, close, reopen with a 64 KiB write buffer
# ->   open: OK
# ->   memtable usage 65664 > 65536 first after Put #46
# ->   .log files: 000003.log(123261)
# -> reopen dbc write_buffer_size=65536 reuse_logs=0
# ->   open: OK
# ->   LOG: Recovering log #3
# ->   LOG: Level-0 table #5: started
# ->   LOG: Level-0 table #5: 47060 bytes OK
# ->   LOG: Level-0 table #6: started
# ->   LOG: Level-0 table #6: 47065 bytes OK
# ->   LOG: Level-0 table #7: started
# ->   LOG: Level-0 table #7: 28669 bytes OK
# ->   LOG: Delete type=0 #3 (sorted)
# ->   LOG: Delete type=3 #2 (sorted)
# ->   --- level 0 ---
# ->    5:47060['r000' @ 1 : 1 .. 'r045' @ 46 : 1]
# ->    6:47065['r046' @ 47 : 1 .. 'r091' @ 92 : 1]
# ->    7:28669['r092' @ 93 : 1 .. 'r119' @ 120 : 1]
# ->   .log files: 000008.log(0)
# ->   Get(r000): OK, 1000 bytes
```

</details>

- Đối chứng `db0`: file `#5` ở L2, theo quy tắc của mục 4.2.
- `dba`: cùng mười key, cùng 1225 byte, nhưng file ở L0. Đóng database không flush ([storage.md mục 3.2](../storage/storage.md#32-vòng-đời-các-file)), nên dữ liệu chỉ nằm trong `000003.log` và được flush lúc replay.
- `dbb`: không có dòng `Level-0 table`, log 3 được dùng tiếp (`Reusing old log`), MANIFEST cũng được dùng tiếp.
- `dbc`: replay flush ba lần, sau key thứ 46 và thứ 92, rồi ở cuối log. Ba file có dải key rời nhau, vẫn cả ba ở L0. Nếu đi qua `PickLevelForMemTableOutput`, file đầu đã vào L2.
- `memtable usage 65664 > 65536 first after Put #46`: chương trình đo trên database đang mở với cùng thứ tự `Put`, và replay flush đúng sau 46 key.

## 5. Level và version

Các file `.ldb` của database chia thành bảy level. Tập file ở một thời điểm, cùng level của từng file, là một `Version`. Mỗi lần flush hay compaction tạo một version mới, và phần thay đổi được ghi vào MANIFEST thành một `VersionEdit`. Mục 5.1 là cách chia level, mục 5.2 là version và lý do file cũ còn nằm trên đĩa. Định dạng MANIFEST ở [storage.md mục 6](../storage/storage.md#6-manifest-và-versionedit).

### 5.1. Cấu trúc level

LevelDB có `config::kNumLevels` = 7 level, từ L0 tới L6 ([`db/dbformat.h` dòng 25](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L25)). Theo `doc/impl.md`, các file ở L0 có thể chồng dải key nhau, còn các file trong cùng một level từ L1 trở xuống có dải key rời nhau ([dòng 35-42](https://github.com/google/leveldb/blob/1.23/doc/impl.md?plain=1#L35-L42)). L0 khác các level còn lại ở mọi mặt:

<div align="center">

| Đặc điểm | L0 | L1 tới L6 |
|:---|:---|:---|
| File đến từ | Flush memtable (mục 4) | Compaction từ level trên. L1 và L2 còn nhận file flush không chồng key (mục 4.2) |
| Dải key giữa các file | Có thể chồng nhau | Rời nhau, file xếp theo key |
| Giới hạn | Số file: compaction từ 4 file, ghi chậm từ 8, dừng ghi từ 12 | Tổng byte: 10 MiB ở L1, gấp 10 mỗi level. L6 không có giới hạn |
| Cỡ file | Cỡ một memtable, gần `write_buffer_size` = 4 MiB | Compaction cắt file khi vượt `max_file_size` = 2 MiB |

</div>

Ba ngưỡng của L0 nằm ở [`db/dbformat.h` dòng 27-34](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L27-L34). Giới hạn byte từ L1 trở xuống là `MaxBytesForLevel` ([`db/version_set.cc` dòng 41-52](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L41-L52)):

$$\text{MaxBytesForLevel}(L) = 10 \cdot 10^{L-1}\ \text{MiB}, \qquad L \ge 1$$

L6 là level cuối, không còn level nào để đẩy dữ liệu xuống, và `Finalize` chỉ tính điểm compaction cho L0 tới L5 ([dòng 1037](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1037)). Vì vậy giới hạn của L6 không được dùng. Cách tính điểm và chọn level để compaction ở mục 7.1.

L0 đếm file thay vì đếm byte. Comment trong `Finalize` nêu hai lý do ([dòng 1040-1050](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1040-L1050)). Với `write_buffer_size` lớn, giới hạn theo byte sẽ gây quá nhiều compaction L0. Và mọi file L0 đều bị gộp ở mỗi lần đọc, nên cần ít file kể cả khi từng file nhỏ (mục 6.1).

Chương trình dưới đây dựng một database có ba level. Nó ghi key ngẫu nhiên 16 chữ số, value 1000 byte, với options mặc định trừ `compression`. Cứ sau 1000 `Put` nó kiểm số file. Khi L0 có 1 tới 3 file, L1 ít nhất 3 file và L2 ít nhất 5 file, nó chờ thread nền yên 2 giây rồi kiểm lại. Đạt thì nó in `leveldb.sstables` và ghi một file CSV, mỗi file table một dòng.

<details>
<summary>Code</summary>

```cpp
// Build a multi-level LevelDB 1.23 database for the level figure.
// Random 16-byte decimal keys (mt19937_64, seed 1), 1000-byte random values,
// default options except compression = kNoCompression (so file sizes do not
// depend on whether the build has snappy). Writes in chunks of 1000 Puts
// until, after background compaction is quiet for 2 s, L0 has 1-3 files,
// L1 at least 3 and L2 at least 5. Prints the level layout and writes
// sstables.txt (raw leveldb.sstables) and levels.csv (one row per file).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     build.cpp leveldb-1.23/build/libleveldb.a -o build
//   rm -rf db && ./build
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <thread>

#include "leveldb/db.h"

static std::string prop(leveldb::DB* db, const std::string& name) {
  std::string v;
  db->GetProperty(name, &v);
  return v;
}

static int files_at(leveldb::DB* db, int level) {
  return std::stoi(prop(db, "leveldb.num-files-at-level" +
                                std::to_string(level)));
}

// Poll leveldb.stats every 100 ms until it has not changed for 2 s.
static int wait_quiet(leveldb::DB* db) {
  std::string last = prop(db, "leveldb.stats");
  int same = 0, polls = 0;
  while (same < 20) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::string now = prop(db, "leveldb.stats");
    polls++;
    if (now == last) {
      same++;
    } else {
      same = 0;
      last = now;
    }
  }
  return polls;
}

static bool target(leveldb::DB* db) {
  int l0 = files_at(db, 0);
  return l0 >= 1 && l0 <= 3 && files_at(db, 1) >= 3 && files_at(db, 2) >= 5;
}

int main() {
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(opt, "db", &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }

  std::mt19937_64 rng(1);
  std::string val(1000, '\0');
  char key[32];
  uint64_t puts = 0;
  int quiet_checks = 0;
  for (;;) {
    for (int i = 0; i < 1000; i++) {
      std::snprintf(key, sizeof(key), "%016llu",
                    static_cast<unsigned long long>(
                        rng() % 10000000000000000ULL));
      for (auto& c : val) c = static_cast<char>(rng() & 0xff);
      s = db->Put(leveldb::WriteOptions(), key, val);
      if (!s.ok()) {
        std::printf("put: %s\n", s.ToString().c_str());
        return 1;
      }
      puts++;
    }
    if (!target(db)) continue;
    wait_quiet(db);
    quiet_checks++;
    if (target(db)) break;
  }

  std::printf("puts: %" PRIu64 ", quiet checks: %d\n", puts, quiet_checks);
  std::string sst = prop(db, "leveldb.sstables");
  std::ofstream("sstables.txt") << sst;
  std::printf("leveldb.sstables:\n%s", sst.c_str());
  for (int l = 0; l < 7; l++) {
    std::printf("leveldb.num-files-at-level%d = %d\n", l, files_at(db, l));
  }

  // One CSV row per file, parsed from leveldb.sstables.
  std::ofstream csv("levels.csv");
  csv << "level,file,bytes,smallest_key,largest_key,smallest_key_seq,"
         "largest_key_seq\n";
  std::istringstream in(sst);
  std::string line;
  int level = -1;
  uint64_t lvl_files[7] = {}, lvl_bytes[7] = {};
  while (std::getline(in, line)) {
    if (std::sscanf(line.c_str(), "--- level %d ---", &level) == 1) continue;
    unsigned long long num, size, sseq, lseq;
    int st, lt;
    char sk[17], lk[17];
    if (std::sscanf(line.c_str(),
                    " %llu:%llu['%16[0-9]' @ %llu : %d .. '%16[0-9]' @ %llu "
                    ": %d]",
                    &num, &size, sk, &sseq, &st, lk, &lseq, &lt) == 8) {
      csv << level << ',' << num << ',' << size << ',' << sk << ',' << lk
          << ',' << sseq << ',' << lseq << '\n';
      lvl_files[level]++;
      lvl_bytes[level] += size;
    }
  }
  for (int l = 0; l < 7; l++) {
    if (lvl_files[l] == 0) continue;
    std::printf("level %d: %" PRIu64 " files, %" PRIu64 " bytes\n", l,
                lvl_files[l], lvl_bytes[l]);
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
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  build.cpp leveldb-1.23/build/libleveldb.a -o build
rm -rf db && ./build
# -> puts: 58000, quiet checks: 1
# -> leveldb.sstables:
# -> --- level 0 ---
# ->  60:4127544['0000576510588378' @ 54859 : 1 .. '9993714773972325' @ 53546 : 1]
# ->  55:4127286['0000914902757144' @ 49066 : 1 .. '9997849049656722' @ 49505 : 1]
# -> --- level 1 ---
# ->  61:2113889['5954114366911337' @ 28058 : 1 .. '6803651579340783' @ 26094 : 1]
# ->  62:2114119['6804036231036757' @ 24976 : 1 .. '7654930472945077' @ 38284 : 1]
# ->  63:2113898['7655275221456300' @ 30534 : 1 .. '8520909173543855' @ 32519 : 1]
# ->  64:71602['8521198915347468' @ 31855 : 1 .. '8548433465193106' @ 40760 : 1]
# ->  65:2114082['8548797701692677' @ 28054 : 1 .. '9405338058708563' @ 46137 : 1]
# -> --- level 2 ---
# ->  69:2113373['0000195708138829' @ 28208 : 1 .. '0425134174701699' @ 2940 : 1]
# ->  70:2113378['0425218762892547' @ 3460 : 1 .. '0847451647207806' @ 25354 : 1]
# ->  72:2113342['0847489666305422' @ 27553 : 1 .. '1277281322403080' @ 19182 : 1]
# ->  73:2113383['1277474993713864' @ 41282 : 1 .. '1711688238544359' @ 37015 : 1]
# ->  75:2113519['1711737986545188' @ 46568 : 1 .. '2147788511089898' @ 35780 : 1]
# ->  76:2113545['2148092328703474' @ 14837 : 1 .. '2566101854236919' @ 43670 : 1]
# ->  78:2113343['2566289062051374' @ 13965 : 1 .. '2986158976572748' @ 17074 : 1]
# ->  79:2113235['2986386253706415' @ 3521 : 1 .. '3402323407521456' @ 8418 : 1]
# ->  81:2113498['3402880002024350' @ 23534 : 1 .. '3833805819717715' @ 33879 : 1]
# ->  82:2113557['3833939608445575' @ 11795 : 1 .. '4249784959773939' @ 19000 : 1]
# ->  84:2113476['4249916596673809' @ 7371 : 1 .. '4678853419420794' @ 37664 : 1]
# ->  85:2113661['4678867149650266' @ 40135 : 1 .. '5099204112103616' @ 21068 : 1]
# ->  87:2113371['5099406724226286' @ 5432 : 1 .. '5528613355972209' @ 15702 : 1]
# ->  88:2113569['5528873393591466' @ 18793 : 1 .. '5951386181960264' @ 29963 : 1]
# ->  89:2114132['5951554677457744' @ 24755 : 1 .. '6806741301927535' @ 13300 : 1]
# ->  44:2114087['6806747406748746' @ 12045 : 1 .. '7716724778652116' @ 13727 : 1]
# ->  45:2114072['7717962344861605' @ 6281 : 1 .. '8548676193098035' @ 8515 : 1]
# ->  46:2114094['8549164918599315' @ 17785 : 1 .. '9403117625491931' @ 13444 : 1]
# ->  67:2113540['9403582280962772' @ 19621 : 1 .. '9830950871930130' @ 45656 : 1]
# ->  68:811095['9831080620832224' @ 4838 : 1 .. '9999996912958867' @ 41709 : 1]
# -> --- level 3 ---
# -> --- level 4 ---
# -> --- level 5 ---
# -> --- level 6 ---
# -> leveldb.num-files-at-level0 = 2
# -> leveldb.num-files-at-level1 = 5
# -> leveldb.num-files-at-level2 = 20
# -> leveldb.num-files-at-level3 = 0
# -> leveldb.num-files-at-level4 = 0
# -> leveldb.num-files-at-level5 = 0
# -> leveldb.num-files-at-level6 = 0
# -> level 0: 2 files, 8254830 bytes
# -> level 1: 5 files, 8527590 bytes
# -> level 2: 20 files, 40969270 bytes
cat levels.csv
# -> level,file,bytes,smallest_key,largest_key,smallest_key_seq,largest_key_seq
# -> 0,60,4127544,0000576510588378,9993714773972325,54859,53546
# -> 0,55,4127286,0000914902757144,9997849049656722,49066,49505
# -> 1,61,2113889,5954114366911337,6803651579340783,28058,26094
# -> 1,62,2114119,6804036231036757,7654930472945077,24976,38284
# -> 1,63,2113898,7655275221456300,8520909173543855,30534,32519
# -> 1,64,71602,8521198915347468,8548433465193106,31855,40760
# -> 1,65,2114082,8548797701692677,9405338058708563,28054,46137
# -> 2,69,2113373,0000195708138829,0425134174701699,28208,2940
# -> 2,70,2113378,0425218762892547,0847451647207806,3460,25354
# -> 2,72,2113342,0847489666305422,1277281322403080,27553,19182
# -> 2,73,2113383,1277474993713864,1711688238544359,41282,37015
# -> 2,75,2113519,1711737986545188,2147788511089898,46568,35780
# -> 2,76,2113545,2148092328703474,2566101854236919,14837,43670
# -> 2,78,2113343,2566289062051374,2986158976572748,13965,17074
# -> 2,79,2113235,2986386253706415,3402323407521456,3521,8418
# -> 2,81,2113498,3402880002024350,3833805819717715,23534,33879
# -> 2,82,2113557,3833939608445575,4249784959773939,11795,19000
# -> 2,84,2113476,4249916596673809,4678853419420794,7371,37664
# -> 2,85,2113661,4678867149650266,5099204112103616,40135,21068
# -> 2,87,2113371,5099406724226286,5528613355972209,5432,15702
# -> 2,88,2113569,5528873393591466,5951386181960264,18793,29963
# -> 2,89,2114132,5951554677457744,6806741301927535,24755,13300
# -> 2,44,2114087,6806747406748746,7716724778652116,12045,13727
# -> 2,45,2114072,7717962344861605,8548676193098035,6281,8515
# -> 2,46,2114094,8549164918599315,9403117625491931,17785,13444
# -> 2,67,2113540,9403582280962772,9830950871930130,19621,45656
# -> 2,68,811095,9831080620832224,9999996912958867,4838,41709
```

</details>

- Mỗi dòng file có dạng `số:cỡ[smallest .. largest]`, do `Version::DebugString` in ([`db/version_set.cc` dòng 540-564](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L540-L564)). Hai biên là internal key ([storage.md mục 4.2](../storage/storage.md#42-internal-key)). `'0000576510588378' @ 54859 : 1` là user key, sequence 54859 và type 1 (value).
- L0 có hai file, 4127544 và 4127286 byte. Cả hai trải từ `0000...` tới `999...`, tức gần hết không gian key, nên chồng nhau. Mỗi file là một memtable được flush. File nhỏ hơn `write_buffer_size` = 4194304 byte vì memtable tính cả bộ nhớ của node skip list ([memtable.md mục 5](../storage/memtable/memtable.md#5-arena)).
- File trong mỗi level, kể cả L0, xếp theo smallest key, hoà thì theo số file (`BySmallestKey`, [dòng 572-584](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L572-L584)). `#60` đứng trước `#55` dù mới hơn. Thứ tự mới trước cũ của L0 chỉ được dựng lúc đọc (mục 6.1).
- Phần lớn file L1, L2 dài 2113xxx byte, hơn `max_file_size` chừng 16 KiB: $2113889 - 2097152 = 16737$. Compaction đóng file khi `FileSize()` từ 2097152 trở lên ([`db/db_impl.cc` dòng 1003-1010](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1003-L1010)). `FileSize()` là số byte đã ghi ra file ([`table/table_builder.cc` dòng 263](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L263)), nên block đang dựng, index block và footer chưa được tính ([sstable.md mục 2](../storage/sstable/sstable.md#2-bố-cục-file)).
- `#68` (811095 byte) là file cuối của một compaction. `#64` (71602 byte) thì không phải file cuối: record `#18` của MANIFEST (Output ở [storage.md mục 6](../storage/storage.md#6-manifest-và-versionedit)) cho thấy `#61` tới `#66` cùng sinh ra từ một compaction L0 sang L1. File này nhỏ hơn 2 MiB nên không bị cắt theo cỡ. Lý do còn lại là quy tắc grandparent (mục 7.3). File kế tiếp `#65` bắt đầu ngay sau key lớn nhất của `#45`, file L2 có từ record `#15`, trước compaction đó.
- L1 chỉ phủ dải `5954...` tới `9405...`. Compaction L1 sang L2 lấy lần lượt từng file L1 theo compact pointer của L1. Compact pointer của một level là key lớn nhất của đầu vào ở level đó trong lần compaction trước. Lần sau lấy file đầu tiên có key lớn nhất vượt pointer đó, hết file thì quay lại file đầu (mục 7.1). Sau lần cuối, L1 còn 8527590 byte, điểm $8527590 / 10485760 \approx 0.81 < 1$, nên compaction dừng.
- L2 có 40969270 byte, dưới giới hạn 100 MiB, nên L3 tới L6 trống.

Các phép tính ở trên:

```bash
python3 - <<'EOF'
print(2113889 - 2097152, round((2113889 - 2097152) / 1024, 1))
print(round(8527590 / (10 * 2**20), 2), 40969270 < 100 * 2**20)
EOF
# -> 16737 16.3
# -> 0.81 True
```

Hình dưới vẽ lại file CSV của chương trình trên, mỗi thanh là một file, trải từ key nhỏ nhất tới key lớn nhất của nó. Hai file L0 chồng nhau, và cùng phủ gần hết không gian key. Năm file L1 rời nhau, chỉ phủ dải `5954...` tới `9405...`. Hai mươi file L2 rời nhau và phủ hết không gian key. Dải key của `#64` hẹp tới mức thanh của nó được vẽ rộng 4 px. Nhãn của `#64` và `#68` nằm phía trên thanh.

<p align="center">
  <img src="images/levels.svg" alt="Dải key của 27 file trong database của lab: L0 có hai file cùng phủ gần hết không gian key, L1 có năm file rời nhau ở nửa trên, L2 có hai mươi file rời nhau phủ hết không gian key, L3 tới L6 trống">
</p>

Script chạy lặp dưới đây chạy chương trình trên 10 lần, mỗi lần với một database mới, và giữ database cùng output của mỗi lần. Các lần chạy không ghim CPU, ở loadavg 1 phút từ 2.28 tới 2.45. Script thứ hai in số `Put` và số file mỗi level của từng lần. So nguyên văn `leveldb.sstables` (số file, cỡ và hai key biên), 10 lần cho 8 tập file khác nhau. Bộ số file của L0, L1, L2 thì giống nhau ở cả 10 lần:

<details>
<summary>Code (run10.sh)</summary>

```bash
# run10.sh: run build 10 times, each with a new database, and keep the
# database and its outputs in keep/runN/. Prints the loadavg before each run.
# Run: bash run10.sh > run10.out 2>&1
mkdir -p keep
for i in 1 2 3 4 5 6 7 8 9 10; do
  rm -rf db keep/run$i
  echo "run $i: loadavg $(cut -d" " -f1-3 /proc/loadavg)"
  ./build > out1.txt
  mkdir keep/run$i
  cp -r db keep/run$i/db
  cp out1.txt sstables.txt levels.csv keep/run$i/
done
```

</details>

<details>
<summary>Code (runs.sh)</summary>

```bash
# runs.sh: one line per run (puts, files per level) from keep/runN/out1.txt.
# Run: bash runs.sh
for i in 1 2 3 4 5 6 7 8 9 10; do
  f=keep/run$i/out1.txt
  p=$(sed -n 's/^puts: \([0-9]*\),.*/\1/p' "$f")
  l=$(awk '/^level [0-9]:/ {printf ", L%s %s", substr($2,1,1), $3}' "$f")
  echo "run $i: puts $p$l"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash run10.sh > run10.out 2>&1; cat run10.out
# -> run 1: loadavg 2.30 2.44 2.58
# -> run 2: loadavg 2.28 2.43 2.57
# -> run 3: loadavg 2.33 2.44 2.58
# -> run 4: loadavg 2.33 2.44 2.58
# -> run 5: loadavg 2.31 2.44 2.57
# -> run 6: loadavg 2.31 2.44 2.57
# -> run 7: loadavg 2.44 2.46 2.58
# -> run 8: loadavg 2.41 2.46 2.58
# -> run 9: loadavg 2.41 2.46 2.58
# -> run 10: loadavg 2.45 2.46 2.58
bash runs.sh
# -> run 1: puts 61000, L0 1, L1 5, L2 23
# -> run 2: puts 62000, L0 1, L1 5, L2 23
# -> run 3: puts 62000, L0 1, L1 5, L2 23
# -> run 4: puts 62000, L0 1, L1 5, L2 23
# -> run 5: puts 62000, L0 1, L1 5, L2 23
# -> run 6: puts 62000, L0 1, L1 5, L2 23
# -> run 7: puts 62000, L0 1, L1 5, L2 23
# -> run 8: puts 62000, L0 1, L1 5, L2 23
# -> run 9: puts 62000, L0 1, L1 5, L2 23
# -> run 10: puts 62000, L0 1, L1 5, L2 23
bash runs.sh | cut -d, -f2- | sort | uniq -c | sort -rn
# ->      10  L0 1, L1 5, L2 23
md5sum keep/run*/sstables.txt | cut -d' ' -f1 | sort -u | wc -l
# -> 8
```

</details>

- Key và value như nhau ở mọi lần, vì seed cố định. Thứ thay đổi là lúc thread nền flush và compaction, so với các `Put` của thread ghi. Vì vậy tập file khác nhau: 10 lần cho 8 tập file, dù bộ số file của cả 10 lần đều là L0 1, L1 5, L2 23. Số `Put` tới khi đạt điều kiện là 61000 ở lần 1 và 62000 ở chín lần còn lại.
- Output của chương trình đầu mục không thuộc 10 lần này. Nó là lần chạy 4 của một lần chạy trước của cùng script, với cùng code và cùng seed. Lần đó dừng ở 58000 `Put` với L0 hai file và L2 20 file, một bộ số file không có trong 10 lần ở đây. Lần đó được dùng vì L0 có hai file, thấy được dải key chồng nhau. Database của nó nằm ở `keep/run4/db` của lần chạy script đó, và các lab ở mục 5.2 và [storage.md mục 6](../storage/storage.md#6-manifest-và-versionedit) dùng database này. Chạy lại script thì `keep/run4/db` thường là database khác, vì 10 lần cho 8 tập file. Khi đó số trong các lab dùng nó sẽ khác.

> **Cùng dữ liệu, cùng thứ tự ghi vẫn cho tập file khác nhau.** Flush và compaction chạy trên thread nền, nên tập file ở một thời điểm phụ thuộc lịch chạy của thread đó, không chỉ phụ thuộc dữ liệu. Lab nào đếm file hay đo việc đọc thì nên in kèm `leveldb.sstables` của chính lần chạy đó.

### 5.2. Version và VersionSet

Mỗi file trong một version được mô tả bằng một `FileMetaData` ([`db/version_edit.h` dòng 18-27](https://github.com/google/leveldb/blob/1.23/db/version_edit.h#L18-L27)):

<div align="center">

| Trường | Ý nghĩa |
|:---|:---|
| `number` | Số file, tên file là `<number>.ldb` ([storage.md mục 3.1](../storage/storage.md#31-tên-file-và-số-file)) |
| `file_size` | Cỡ file theo byte |
| `smallest`, `largest` | Internal key nhỏ nhất và lớn nhất trong file |
| `allowed_seeks` | Số lần seek còn được phép trước khi file bị đưa đi compaction (mục 6.3). Khởi tạo bằng `file_size / 16384`, tối thiểu 100 |
| `refs` | Số version đang chứa file |

</div>

Giá trị đầu của `allowed_seeks` được đặt khi file được thêm vào version ([`db/version_set.cc` dòng 663-664](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L663-L664)).

Một `Version` giữ mảng `files_` gồm bảy vector `FileMetaData*`, mỗi level một vector, và bộ đếm `refs_` ([`db/version_set.h` dòng 148-154](https://github.com/google/leveldb/blob/1.23/db/version_set.h#L148-L154)). `VersionSet` giữ mọi version còn sống trong một danh sách liên kết vòng hai chiều, đầu danh sách là `dummy_versions_`. Version mới nhất là `current_` ([dòng 310-311](https://github.com/google/leveldb/blob/1.23/db/version_set.h#L310-L311)). `VersionSet` cũng giữ các bộ đếm (số file kế tiếp, sequence cuối, số log), file MANIFEST đang ghi và compact pointer của từng level ([dòng 296-315](https://github.com/google/leveldb/blob/1.23/db/version_set.h#L296-L315)).

Version mới ra đời trong `LogAndApply` ([`db/version_set.cc` dòng 777-860](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L777-L860)):

1. Điền log number, prev log number, next file number và last sequence vào edit.
2. `Builder` áp edit lên version hiện tại, ra version mới. `Finalize` tính điểm compaction cho version mới.
3. Thả mutex, ghi edit vào MANIFEST rồi sync ([storage.md mục 6](../storage/storage.md#6-manifest-và-versionedit)).
4. Lấy lại mutex. Ghi thành công thì `AppendVersion` đặt version mới làm `current_`, lỗi thì bỏ version mới.

Tập file của một version không đổi sau khi tạo. Ai cần đọc tập file trong một khoảng thời gian thì `Ref` version hiện tại, xong việc thì `Unref`:

<div align="center">

| Người giữ | `Ref` lúc | `Unref` lúc | Source |
|:---|:---|:---|:---|
| `VersionSet` | Version được đặt làm `current_` | Version mới hơn được đặt | [`version_set.cc` dòng 760-768](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L760-L768) |
| `DBImpl::Get` | Trước khi đọc memtable và file | Đọc xong | [`db_impl.cc` dòng 1127-1158](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1127-L1158) |
| Iterator | `NewInternalIterator` | Iterator bị huỷ | [`db_impl.cc` dòng 1065-1097](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1065-L1097) |
| Flush | Trước `WriteLevel0Table` | Ngay sau đó | [`db_impl.cc` dòng 555-558](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L555-L558) |
| Compaction | Chọn file đầu vào | `ReleaseInputs` hay huỷ `Compaction` | [`version_set.cc` dòng 1288-1289](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1288-L1289), [1492-1496](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1492-L1496), [1561-1566](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1561-L1566) |

</div>

`Unref` đưa `refs_` về 0 thì version bị huỷ. `~Version` gỡ nó khỏi danh sách và giảm `refs` của từng file ([dòng 67-85](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L67-L85)), nhưng không xoá file nào trên đĩa. File `.ldb` của version cũ chỉ bị xoá trong `RemoveObsoleteFiles`. Hàm này giữ lại mọi table thuộc **bất kỳ** version nào còn trong danh sách (`AddLiveFiles`, [dòng 1150-1160](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1150-L1160)) và các file đang được ghi (`pending_outputs_`), rồi xoá các table còn lại ([`db/db_impl.cc` dòng 234-258](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L234-L258)).

Từ đây tới hết mục 5.2, các lab dùng database 58000 `Put` ở đầu mục 5.1. Database đó nằm ở `keep/run4/db` của lần chạy script cho ra Output ấy, và được chép về `db`. Các lab ở [storage.md mục 6](../storage/storage.md#6-manifest-và-versionedit) cũng dùng database này. Chương trình dưới đây mở một bản sao của nó, tạo một iterator, rồi gọi `CompactRange(nullptr, nullptr)` để compact toàn bộ. Ở bốn mốc, nó đếm file `.ldb` trên đĩa theo version cũ (lúc tạo iterator) và version hiện tại, và đếm dòng `Delete type=2` (xoá table) trong `LOG`.

<details>
<summary>Code</summary>

```cpp
// A live iterator pins its Version, so compaction inputs stay on disk
// until the iterator is gone AND RemoveObsoleteFiles runs again.
// Works on db3, a copy of the multi-level database
// (compression = kNoCompression).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     pin.cpp leveldb-1.23/build/libleveldb.a -o pin
//   rm -rf db3 && cp -r db db3 && ./pin
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

using files = std::set<unsigned long long>;

// File numbers of the current Version, from leveldb.sstables.
static files live(leveldb::DB* db) {
  std::string v;
  db->GetProperty("leveldb.sstables", &v);
  std::istringstream in(v);
  std::string line;
  files out;
  unsigned long long num, size;
  while (std::getline(in, line)) {
    if (std::sscanf(line.c_str(), " %llu:%llu[", &num, &size) == 2) {
      out.insert(num);
    }
  }
  return out;
}

static files on_disk() {
  std::vector<std::string> kids;
  leveldb::Env::Default()->GetChildren("db3", &kids);
  files out;
  for (const auto& k : kids) {
    unsigned long long num;
    char ext[8];
    if (std::sscanf(k.c_str(), "%llu.%7s", &num, ext) == 2 &&
        std::string(ext) == "ldb") {
      out.insert(num);
    }
  }
  return out;
}

static int log_deletes() {
  std::ifstream in("db3/LOG");
  std::string line;
  int n = 0;
  while (std::getline(in, line)) {
    if (line.find(" Delete type=2 ") != std::string::npos) n++;
  }
  return n;
}

static void phase(const char* name, const files& old_v, const files& cur_v) {
  files disk = on_disk();
  int only_old = 0, only_cur = 0, both = 0, neither = 0;
  for (auto f : disk) {
    bool o = old_v.count(f) > 0, c = cur_v.count(f) > 0;
    if (o && c) both++;
    else if (o) only_old++;
    else if (c) only_cur++;
    else neither++;
  }
  std::printf("%s\n  .ldb on disk %zu: old version only %d, current only %d, "
              "both %d, neither %d; LOG 'Delete type=2' lines so far %d\n",
              name, disk.size(), only_old, only_cur, both, neither,
              log_deletes());
}

int main() {
  leveldb::Options opt;
  opt.compression = leveldb::kNoCompression;
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(opt, "db3", &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  files old_v = live(db);
  leveldb::Iterator* it = db->NewIterator(leveldb::ReadOptions());
  phase("1. iterator created", old_v, old_v);

  db->CompactRange(nullptr, nullptr);
  files cur_v = live(db);
  std::string l2;
  db->GetProperty("leveldb.num-files-at-level2", &l2);
  std::printf("CompactRange done: old version %zu files, current %zu files "
              "(L2 %s)\n", old_v.size(), cur_v.size(), l2.c_str());
  phase("2. after CompactRange, iterator alive", old_v, cur_v);

  long keys = 0;
  for (it->SeekToFirst(); it->Valid(); it->Next()) keys++;
  std::printf("  old iterator still reads %ld keys, status %s\n", keys,
              it->status().ToString().c_str());

  delete it;
  phase("3. after delete iterator", old_v, cur_v);

  db->Put(leveldb::WriteOptions(), "0000000000000000", "x");
  reinterpret_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
  files after = live(db);
  phase("4. after Put + TEST_CompactMemTable", old_v, after);
  std::printf("  new files in current version: %zu\n", after.size() -
              cur_v.size());
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  pin.cpp leveldb-1.23/build/libleveldb.a -o pin
rm -rf db && cp -r keep/run4/db db
rm -rf db3 && cp -r db db3 && ./pin
# -> 1. iterator created
# ->   .ldb on disk 28: old version only 0, current only 0, both 28, neither 0; LOG 'Delete type=2' lines so far 0
# -> CompactRange done: old version 28 files, current 30 files (L2 30)
# -> 2. after CompactRange, iterator alive
# ->   .ldb on disk 58: old version only 28, current only 30, both 0, neither 0; LOG 'Delete type=2' lines so far 17
# ->   old iterator still reads 58000 keys, status OK
# -> 3. after delete iterator
# ->   .ldb on disk 58: old version only 28, current only 30, both 0, neither 0; LOG 'Delete type=2' lines so far 17
# -> 4. after Put + TEST_CompactMemTable
# ->   .ldb on disk 31: old version only 0, current only 31, both 0, neither 0; LOG 'Delete type=2' lines so far 45
# ->   new files in current version: 1
cut -d' ' -f3- db3/LOG | grep -E '^(Manual compaction|Compacting)' | cut -c1-72
# -> Manual compaction at level-0 from (begin) .. (end); will stop at '999797
# -> Compacting 3@0 + 5@1 files
# -> Compacting 1@1 + 5@2 files
# -> Manual compaction at level-0 from '9997979762106380' @ 57305 : 1 .. (end
# -> Compacting 1@1 + 1@2 files
# -> Manual compaction at level-1 from (begin) .. (end); will stop at '201065
# -> Compacting 1@1 + 5@2 files
# -> Compacting 2@1 + 6@2 files
# -> Manual compaction at level-1 from '2010653380830850' @ 54025 : 1 .. (end
# -> Compacting 1@1 + 2@2 files
# -> Manual compaction at level-1 from '7237363359721227' @ 51352 : 1 .. (end
# -> Compacting 1@1 + 2@2 files
# -> Manual compaction at level-1 from '7833582675563299' @ 32115 : 1 .. (end
# -> Compacting 1@1 + 1@2 files
# -> Manual compaction at level-1 from '8434327725864867' @ 45411 : 1 .. (end
# -> Compacting 1@1 + 2@2 files
# -> Manual compaction at level-1 from '9040196644843313' @ 31844 : 1 .. (end
# -> Compacting 1@1 + 3@2 files
# -> Manual compaction at level-1 from '9997979762106380' @ 57305 : 1 .. (end
cut -d' ' -f3- db3/LOG | grep -c '^Generated table'
# -> 47
```

</details>

<div align="center">

| Mốc | File `.ldb` | Chỉ ở version cũ | Chỉ ở version hiện tại | Ở cả hai | Dòng `Delete type=2` |
|:---|---:|---:|---:|---:|---:|
| 1. Tạo iterator | 28 | 0 | 0 | 28 | 0 |
| 2. Sau `CompactRange` | 58 | 28 | 30 | 0 | 17 |
| 3. Sau `delete it` | 58 | 28 | 30 | 0 | 17 |
| 4. Sau `Put` và flush | 31 | 0 | 31 | 0 | 45 |

</div>

- Mốc 1: 28 file gồm 3 file L0, 5 file L1 và 20 file L2. File L0 thứ ba là `#91`, flush từ log khi mở bản sao (mục 4.4). Output của chương trình trên chỉ in tổng. Số file theo level và `#91` nằm ở khối Output của chương trình kiểm `CURRENT` trong [storage.md mục 6](../storage/storage.md#6-manifest-và-versionedit), nơi một bản sao khác của cùng database được mở rồi decode MANIFEST.
- Mốc 2: `CompactRange` ghi 47 table (`Generated table`). 30 file còn trong version hiện tại. 17 file là output trung gian, bị compaction sau đó dùng làm đầu vào. Version chứa chúng không có ai giữ, nên chúng bị xoá ở lần `RemoveObsoleteFiles` ngay sau compaction đó. 28 file của version cũ thì còn, vì iterator giữ version cũ. Iterator đó vẫn đọc đủ 58000 key.
- Mốc 3: huỷ iterator đưa reference count của version cũ về 0, và version đó bị huỷ. Không file nào bị xoá. `Unref` không gọi `RemoveObsoleteFiles`. Trong 1.23, hàm này chỉ được gọi ở ba chỗ: cuối flush ([`db/db_impl.cc` dòng 576](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L576)), sau compaction không phải trivial move ([dòng 756](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L756)), và trong `DB::Open` ([dòng 1513](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1513)).
- Mốc 4: `Put` rồi `TEST_CompactMemTable` ép một lần flush. `RemoveObsoleteFiles` cuối flush không còn thấy 28 file cũ trong version nào, nên xoá chúng. Số dòng `Delete` tăng từ 17 lên 45.

> **Huỷ iterator chưa trả lại chỗ trên đĩa.** File cũ chỉ bị xoá ở lần `RemoveObsoleteFiles` đầu tiên sau khi version cuối cùng chứa chúng bị huỷ. Không có flush hay compaction nào chạy tiếp thì file cũ nằm trên đĩa tới lần `Open` sau. Ở mốc 2 và 3, thư mục có 58 file thay vì 30: iterator sống lâu làm tăng space amplification (mục 2.3).

## 6. Đường đọc

Đọc đi từ dữ liệu mới tới dữ liệu cũ: memtable, immutable memtable, rồi các file theo level. `Get` dừng ở bản ghi đầu tiên của key, kể cả khi đó là bản xoá. Iterator thì gộp mọi nguồn lại và bỏ bản cũ, bản xoá trong lúc đi. Mục 6.1 là `Get`, mục 6.2 là iterator, mục 6.3 là số file một lần đọc phải hỏi và cách LevelDB tự giảm con số đó.

### 6.1. Get

`DBImpl::Get` chạy ba bước ([`db/db_impl.cc` dòng 1115-1160](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1115-L1160)):

1. Giữ mutex: chọn sequence để đọc (của snapshot nếu có, không thì `LastSequence()`), rồi `Ref` memtable, immutable memtable và version hiện tại.
2. Thả mutex. Dựng `LookupKey` từ key và sequence ([storage.md mục 4.3](../storage/storage.md#43-thứ-tự-của-internal-key)). Tìm trong memtable, rồi immutable memtable, rồi `Version::Get`.
3. Lấy lại mutex. Nếu đã phải đọc file thì cập nhật thống kê seek (mục 6.3), rồi `Unref` cả ba.

Memtable trả lời ngay ở entry đầu tiên có cùng user key. Entry đó là bản xoá thì `Get` trả `NotFound` mà không xuống file ([`db/memtable.cc` dòng 101-135](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L101-L135)).

`Version::Get` duyệt file qua `ForEachOverlapping` ([`db/version_set.cc` dòng 281-322](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L281-L322)):

- Ở L0, lấy mọi file có dải user key chứa key, xếp theo số file giảm dần (`NewestFirst`), tức file mới trước.
- Từ L1 trở xuống, tìm nhị phân file đầu tiên có `largest` từ key trở lên (`FindFile`, [dòng 87-105](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L87-L105)). Key nhỏ hơn `smallest` của file đó thì bỏ qua level.
- Với mỗi file, `Table::InternalGet` seek index block, hỏi Bloom filter nếu có, rồi đọc đúng một data block ([`table/table.cc` dòng 214-240](https://github.com/google/leveldb/blob/1.23/table/table.cc#L214-L240)). Entry đầu tiên từ lookup key trở đi được đưa cho `SaveValue`.
- `SaveValue` so user key. Khớp thì trạng thái là tìm thấy hay đã xoá, theo type ([dòng 262-275](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L262-L275)). Hai trạng thái này đều dừng việc tìm. Không khớp thì sang file kế tiếp ([dòng 361-374](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L361-L374)).

Chương trình dưới đây dựng năm file, mỗi file một lần `TEST_CompactMemTable`:

<div align="center">

| File | Level | Key | Ghi chú |
|:---|---:|:---|:---|
| D | 2 | 500 key chẵn `k0000`..`k0998`, value 100 byte | Flush đầu tiên, database rỗng nên xuống L2 |
| X | 1 | `k0001`, `k0301`, `k0999` | Chồng D ở L2 nên dừng ở L1 (mục 4.2) |
| A | 0 | `k0003`, `k0503`, `k0995` | Chồng X nên ở L0 |
| B | 0 | `k0005`, `k0505`, `k0993` | |
| C | 0 | `k0007`, `k0507`, `k0991`, bản xoá `k0100` | File L0 mới nhất |

</div>

Chương trình bọc `Env` để in mọi lần đọc file `.ldb` (offset và độ dài). Env mặc định đọc file `.ldb` qua mmap, tối đa 1000 file cùng lúc trên máy 64 bit ([`util/env_posix.cc` dòng 46](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L46)). Block không nén đọc qua mmap không vào block cache ([sstable.md mục 10.3](../storage/sstable/sstable.md#103-table-cache-và-block-cache)), nên mỗi `Get` đọc lại data block từ file. Chương trình còn tắt `fill_cache`, để điều đó vẫn đúng khi Env đọc bằng `pread`. Nó gọi `Get` với bảy key, trước và sau `CompactRange(nullptr, nullptr)`. Lệnh thứ hai chạy cùng chương trình với Bloom filter 10 bit mỗi key.

<details>
<summary>Code</summary>

```cpp
// Count which table files one DB::Get reads, and in which order.
// State: D at a deep level, X at level 1, A, B, C at level 0 (C newest).
// A wrapping Env logs every RandomAccessFile::Read as (file, offset, length).
// Uncompressed blocks read through mmap never enter the block cache, so each
// Get reads its data blocks from the file. fill_cache = false keeps that true
// when the Env reads with pread.
// Tables are opened (footer + index read) when they are built, so the reads
// listed per Get are data block reads only. Run with "bloom" to add a
// 10 bits/key Bloom filter. Tables use kNoCompression so sizes do not depend
// on snappy. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include
//     get_files.cpp leveldb-1.23/build/libleveldb.a -o get_files
//   rm -rf db && ./get_files | grep -v -- '--- level [3-6]'
//   rm -rf db && ./get_files bloom | grep -v -- '--- level [3-6]'
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/filter_policy.h"

using namespace leveldb;

struct read_rec {
  uint64_t num;
  uint64_t off;
  size_t len;
};

static uint64_t file_num(const std::string& fname) {
  size_t slash = fname.rfind('/');
  return std::strtoull(fname.c_str() + slash + 1, nullptr, 10);
}

static bool is_table(const std::string& fname) {
  return fname.size() > 4 && fname.compare(fname.size() - 4, 4, ".ldb") == 0;
}

class count_env : public EnvWrapper {
 public:
  count_env() : EnvWrapper(Env::Default()) {}
  std::mutex mu;
  std::vector<read_rec> reads;
  std::map<uint64_t, std::string> label;  // table number -> role name
  std::vector<std::string> next_labels;  // names for the next new tables

  class count_file : public RandomAccessFile {
   public:
    count_file(count_env* env, uint64_t num, RandomAccessFile* base)
        : env_(env), num_(num), base_(base) {}
    Status Read(uint64_t off, size_t n, Slice* result,
                char* scratch) const override {
      {
        std::lock_guard<std::mutex> l(env_->mu);
        env_->reads.push_back({num_, off, n});
      }
      return base_->Read(off, n, result, scratch);
    }

   private:
    count_env* env_;
    uint64_t num_;
    std::unique_ptr<RandomAccessFile> base_;
  };

  Status NewRandomAccessFile(const std::string& f,
                             RandomAccessFile** r) override {
    RandomAccessFile* base;
    Status s = target()->NewRandomAccessFile(f, &base);
    if (s.ok()) *r = new count_file(this, file_num(f), base);
    return s;
  }
  Status NewWritableFile(const std::string& f, WritableFile** r) override {
    if (is_table(f)) {
      std::lock_guard<std::mutex> l(mu);
      if (next_labels.empty()) {
        label[file_num(f)] = "?";
      } else {
        label[file_num(f)] = next_labels.front();
        next_labels.erase(next_labels.begin());
      }
    }
    return target()->NewWritableFile(f, r);
  }
  std::string name(uint64_t num) {
    std::lock_guard<std::mutex> l(mu);
    return label[num] + "#" + std::to_string(num);
  }
};

static count_env env;
static DB* db;

static std::string val(const std::string& who, const std::string& key) {
  std::string v = who + ":" + key + ":";
  v.resize(100, 'v');
  return v;
}

static void put(const std::string& who, const std::string& key) {
  db->Put(WriteOptions(), key, val(who, key));
}

static void flush(const std::string& who) {
  env.next_labels = {who};
  reinterpret_cast<DBImpl*>(db)->TEST_CompactMemTable();
}

static void print_sstables() {
  std::string s;
  db->GetProperty("leveldb.sstables", &s);
  size_t p = 0;
  while (p < s.size()) {
    size_t e = s.find('\n', p);
    std::string line = s.substr(p, e - p);
    std::printf("  %s\n", line.c_str());
    p = e + 1;
  }
}

// Print the reads logged so far (table opens, compaction input), then clear.
static void print_and_clear_open_reads() {
  std::map<uint64_t, std::vector<read_rec>> per_file;
  for (const read_rec& r : env.reads) per_file[r.num].push_back(r);
  for (auto& kv : per_file) {
    uint64_t size = 0;
    char fname[32];
    std::snprintf(fname, sizeof(fname), "db/%06llu.ldb",
                  (unsigned long long)kv.first);
    if (!env.GetFileSize(fname, &size).ok()) continue;  // deleted input
    std::printf("  open %s size=%llu reads=%zu:", env.name(kv.first).c_str(),
                (unsigned long long)size, kv.second.size());
    for (const read_rec& r : kv.second)
      std::printf(" [%llu,%zu]", (unsigned long long)r.off, r.len);
    std::printf("\n");
  }
  env.reads.clear();
}

static void get(const std::string& key) {
  ReadOptions ro;
  ro.fill_cache = false;
  std::string v;
  size_t before = env.reads.size();
  Status s = db->Get(ro, key, &v);
  std::string res = s.ok() ? "OK " + v.substr(0, v.find(':', 2)) : s.ToString();
  std::printf("  get %-5s -> %-14s reads=%zu:", key.c_str(), res.c_str(),
              env.reads.size() - before);
  for (size_t i = before; i < env.reads.size(); i++)
    std::printf(" %s[%llu,%zu]", env.name(env.reads[i].num).c_str(),
                (unsigned long long)env.reads[i].off, env.reads[i].len);
  std::printf("\n");
}

static void run_gets() {
  get("k0507");  // in newest L0 file C
  get("k0503");  // only in oldest L0 file A
  get("k0301");  // only in L1 file X
  get("k0500");  // only in deep file D
  get("k0501");  // nowhere, but inside every file's key range
  get("k5000");  // outside every file's key range
  get("k0100");  // value in D, deleted in C
}

int main(int argc, char** argv) {
  bool bloom = argc > 1 && std::strcmp(argv[1], "bloom") == 0;
  std::unique_ptr<const FilterPolicy> policy(
      bloom ? NewBloomFilterPolicy(10) : nullptr);
  Options opt;
  opt.create_if_missing = true;
  opt.compression = kNoCompression;
  opt.env = &env;
  opt.filter_policy = policy.get();
  Status s = DB::Open(opt, "db", &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  std::printf("filter_policy: %s\n", bloom ? policy->Name() : "none");

  char key[16];
  for (int i = 0; i < 1000; i += 2) {
    std::snprintf(key, sizeof(key), "k%04d", i);
    put("D", key);
  }
  env.next_labels = {"D"};
  db->CompactRange(nullptr, nullptr);
  for (const char* k : {"k0001", "k0301", "k0999"}) put("X", k);
  flush("X");
  for (const char* k : {"k0003", "k0503", "k0995"}) put("A", k);
  flush("A");
  for (const char* k : {"k0005", "k0505", "k0993"}) put("B", k);
  flush("B");
  for (const char* k : {"k0007", "k0507", "k0991"}) put("C", k);
  db->Delete(WriteOptions(), "k0100");
  flush("C");

  std::printf("leveldb.sstables before CompactRange:\n");
  print_sstables();
  std::printf("reads while building (table open = footer + index):\n");
  print_and_clear_open_reads();
  std::printf("gets:\n");
  run_gets();

  env.next_labels = {"E", "F"};
  db->CompactRange(nullptr, nullptr);
  std::printf("leveldb.sstables after CompactRange:\n");
  print_sstables();
  std::printf("reads of live tables during compaction:\n");
  print_and_clear_open_reads();
  std::printf("gets:\n");
  run_gets();
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  get_files.cpp leveldb-1.23/build/libleveldb.a -o get_files
rm -rf db && ./get_files | grep -v -- '--- level [3-6]'
# -> filter_policy: none
# -> leveldb.sstables before CompactRange:
# ->   --- level 0 ---
# ->    9:446['k0003' @ 504 : 1 .. 'k0995' @ 506 : 1]
# ->    11:446['k0005' @ 507 : 1 .. 'k0993' @ 509 : 1]
# ->    13:460['k0007' @ 510 : 1 .. 'k0991' @ 512 : 1]
# ->   --- level 1 ---
# ->    7:446['k0001' @ 501 : 1 .. 'k0999' @ 503 : 1]
# ->   --- level 2 ---
# ->    5:56966['k0000' @ 1 : 1 .. 'k0998' @ 500 : 1]
# -> reads while building (table open = footer + index):
# ->   open D#5 size=56966 reads=2: [56918,48] [56568,350]
# ->   open X#7 size=446 reads=2: [398,48] [370,28]
# ->   open A#9 size=446 reads=2: [398,48] [370,28]
# ->   open B#11 size=446 reads=2: [398,48] [370,28]
# ->   open C#13 size=460 reads=2: [412,48] [384,28]
# -> gets:
# ->   get k0507 -> OK C:k0507     reads=1: C#13[0,371]
# ->   get k0503 -> OK A:k0503     reads=3: C#13[0,371] B#11[0,357] A#9[0,357]
# ->   get k0301 -> OK X:k0301     reads=4: C#13[0,371] B#11[0,357] A#9[0,357] X#7[0,357]
# ->   get k0500 -> OK D:k0500     reads=5: C#13[0,371] B#11[0,357] A#9[0,357] X#7[0,357] D#5[25107,4185]
# ->   get k0501 -> NotFound:      reads=5: C#13[0,371] B#11[0,357] A#9[0,357] X#7[0,357] D#5[25107,4185]
# ->   get k5000 -> NotFound:      reads=0:
# ->   get k0100 -> NotFound:      reads=1: C#13[0,371]
# -> leveldb.sstables after CompactRange:
# ->   --- level 0 ---
# ->   --- level 1 ---
# ->   --- level 2 ---
# ->    17:58195['k0000' @ 1 : 1 .. 'k0999' @ 503 : 1]
# -> reads of live tables during compaction:
# ->   open F#17 size=58195 reads=2: [58147,48] [57797,350]
# -> gets:
# ->   get k0507 -> OK C:k0507     reads=1: F#17[29289,4184]
# ->   get k0503 -> OK A:k0503     reads=1: F#17[25106,4183]
# ->   get k0301 -> OK X:k0301     reads=1: F#17[16737,4184]
# ->   get k0500 -> OK D:k0500     reads=1: F#17[25106,4183]
# ->   get k0501 -> NotFound:      reads=1: F#17[25106,4183]
# ->   get k5000 -> NotFound:      reads=0:
# ->   get k0100 -> NotFound:      reads=1: F#17[4183,4186]
rm -rf db && ./get_files bloom | grep -v -- '--- level [3-6]'
# -> filter_policy: leveldb.BuiltinBloomFilter2
# -> leveldb.sstables before CompactRange:
# ->   --- level 0 ---
# ->    9:509['k0003' @ 504 : 1 .. 'k0995' @ 506 : 1]
# ->    11:509['k0005' @ 507 : 1 .. 'k0993' @ 509 : 1]
# ->    13:523['k0007' @ 510 : 1 .. 'k0991' @ 512 : 1]
# ->   --- level 1 ---
# ->    7:509['k0001' @ 501 : 1 .. 'k0999' @ 503 : 1]
# ->   --- level 2 ---
# ->    5:57775['k0000' @ 1 : 1 .. 'k0998' @ 500 : 1]
# -> reads while building (table open = footer + index):
# ->   open D#5 size=57775 reads=4: [57727,48] [57377,350] [57322,55] [56555,767]
# ->   open X#7 size=509 reads=4: [461,48] [433,28] [380,53] [357,23]
# ->   open A#9 size=509 reads=4: [461,48] [433,28] [380,53] [357,23]
# ->   open B#11 size=509 reads=4: [461,48] [433,28] [380,53] [357,23]
# ->   open C#13 size=523 reads=4: [475,48] [447,28] [394,53] [371,23]
# -> gets:
# ->   get k0507 -> OK C:k0507     reads=1: C#13[0,371]
# ->   get k0503 -> OK A:k0503     reads=1: A#9[0,357]
# ->   get k0301 -> OK X:k0301     reads=1: X#7[0,357]
# ->   get k0500 -> OK D:k0500     reads=1: D#5[25107,4185]
# ->   get k0501 -> NotFound:      reads=0:
# ->   get k5000 -> NotFound:      reads=0:
# ->   get k0100 -> NotFound:      reads=1: C#13[0,371]
# -> leveldb.sstables after CompactRange:
# ->   --- level 0 ---
# ->   --- level 1 ---
# ->   --- level 2 ---
# ->    17:59022['k0000' @ 1 : 1 .. 'k0999' @ 503 : 1]
# -> reads of live tables during compaction:
# ->   open F#17 size=59022 reads=4: [58974,48] [58624,350] [58569,55] [57784,785]
# -> gets:
# ->   get k0507 -> OK C:k0507     reads=1: F#17[29289,4184]
# ->   get k0503 -> OK A:k0503     reads=1: F#17[25106,4183]
# ->   get k0301 -> OK X:k0301     reads=1: F#17[16737,4184]
# ->   get k0500 -> OK D:k0500     reads=1: F#17[25106,4183]
# ->   get k0501 -> NotFound:      reads=0:
# ->   get k5000 -> NotFound:      reads=0:
# ->   get k0100 -> NotFound:      reads=0:
```

</details>

Trước `CompactRange`, không có Bloom filter:

<div align="center">

| Key | Nằm ở | File được đọc | Kết quả |
|:---|:---|:---|:---|
| `k0507` | C | C | Tìm thấy |
| `k0503` | A | C, B, A | Tìm thấy |
| `k0301` | X | C, B, A, X | Tìm thấy |
| `k0500` | D | C, B, A, X, D | Tìm thấy |
| `k0501` | Không file nào, nhưng trong dải của cả năm file | C, B, A, X, D | `NotFound` |
| `k5000` | Ngoài dải mọi file | Không file nào | `NotFound` |
| `k0100` | Value ở D, bản xoá ở C | C | `NotFound` |

</div>

- Mỗi table được mở một lần lúc được tạo, khi `BuildTable` kiểm file vừa ghi (mục 4.1). Mở là đọc footer 48 byte ở cuối file rồi đọc index block: với D là `[56918,48]` và `[56568,350]`. Từ đó table nằm trong table cache, nên mọi lần đọc sau dòng `gets:` đều là data block.
- Thứ tự luôn là C, B, A (L0, số file 13, 11, 9), rồi X ở L1, rồi D ở L2. Mỗi file tốn đúng một lần đọc.
- `k0100`: bản xoá ở C che value ở D. `Get` dừng ở C và không đọc D.
- Sau `CompactRange` chỉ còn một file F ở L2, nên mỗi `Get` có key trong dải đọc đúng một block, kể cả `k0501`. `k0100` lúc này không còn trong F: compaction đã bỏ cả bản xoá lẫn value cũ (mục 7.2).
- Có Bloom filter: mở table đọc thêm metaindex và filter block. Lúc `Get`, filter trong bộ nhớ trả lời "không có" cho các file không chứa key, nên `k0503`, `k0301`, `k0500` chỉ còn một lần đọc, và `k0501` không đọc gì. Filter được hỏi bên trong `InternalGet`, nên các file vẫn được hỏi theo thứ tự C, B, A, X, D. Chỉ phần đọc data block biến mất (mục 6.3 có thêm bằng chứng).

Các phép tính ở trên:

```bash
python3 -c 'print(56966 - 48, 56568 + 350)'
# -> 56918 56918
```

Footer nằm ở cỡ file trừ 48, và index block kết thúc đúng chỗ footer bắt đầu.

> **Key không tồn tại là ca `Get` đắt nhất.** `Get(k0501)` đọc năm data block rồi mới trả `NotFound`, vì key nằm trong dải của cả năm file. Bloom filter đưa con số đó về 0, nhưng LevelDB không bật nó mặc định: `filter_policy` mặc định là `nullptr` ([`include/leveldb/options.h` dòng 142](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L142)).

### 6.2. Iterator

Iterator gộp mọi nguồn bằng một `MergingIterator` ([`db/db_impl.cc` dòng 1077-1102](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1077-L1102)). Các con của nó là memtable, immutable memtable, mỗi file L0 một iterator, và mỗi level từ L1 một iterator đi nối tiếp qua các file của level, mở file khi cần ([`db/version_set.cc` dòng 229-245](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L229-L245)). Mỗi bước, `MergingIterator` duyệt mọi con và chọn entry nhỏ nhất theo internal key ([`table/merger.cc` dòng 148-161](https://github.com/google/leveldb/blob/1.23/table/merger.cc#L148-L161)). Cùng user key thì bản mới đứng trước ([storage.md mục 4.3](../storage/storage.md#43-thứ-tự-của-internal-key)).

`DBIter` bọc `MergingIterator` và biến chuỗi entry nội bộ thành chuỗi key mà người dùng thấy. `FindNextUserEntry` làm việc này ([`db/db_iter.cc` dòng 177-207](https://github.com/google/leveldb/blob/1.23/db/db_iter.cc#L177-L207)):

- Entry có sequence lớn hơn sequence của iterator thì bỏ qua. Sequence này lấy từ snapshot, hay từ `LastSequence()` lúc tạo iterator ([storage.md mục 4.4](../storage/storage.md#44-sequence-number-và-snapshot)).
- Gặp bản xoá thì nhớ user key của nó, và bỏ mọi entry tiếp theo cùng key.
- Gặp value không bị che thì dừng và trả về. `Next` nhớ key hiện tại để bỏ các bản cũ hơn của chính key đó ([dòng 141-175](https://github.com/google/leveldb/blob/1.23/db/db_iter.cc#L141-L175)).

Không có chỉ mục nào cho phép nhảy qua một dải key đã bị xoá: `FindNextUserEntry` đi qua từng entry. Chương trình dưới đây ghi 100000 key `k000000`..`k099999` (value 100 byte) rồi flush thành một file. Nó xoá 99000 key đầu rồi flush thành file thứ hai. Sau đó nó đo `SeekToFirst` trên 5 iterator mới, trước và sau `CompactRange`. Chương trình chạy ghim trên một P-core bằng `taskset -c 2`.

<details>
<summary>Code</summary>

```cpp
// An iterator skips old values and deletion markers one entry at a time.
// Write 100000 keys, flush, delete the first 99000 in key order, flush.
// No compaction runs: values sit in one table at level 2, the 99000
// deletion markers in one table at level 1. Count the internal entries in
// front of the first live key with TEST_NewInternalIterator, time
// DB::NewIterator()->SeekToFirst(), then CompactRange(nullptr, nullptr)
// and repeat. A wrapping Env counts Env::Schedule calls to show that no
// compaction ran while timing. Tables use kNoCompression so sizes do not
// depend on snappy. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include
//     iter_tomb.cpp leveldb-1.23/build/libleveldb.a -o iter_tomb
//   cut -d" " -f1-3 /proc/loadavg
//   rm -rf db && taskset -c 2 ./iter_tomb
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "db/dbformat.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

using namespace leveldb;

class sched_env : public EnvWrapper {
 public:
  sched_env() : EnvWrapper(Env::Default()) {}
  std::atomic<int> scheduled{0};
  void Schedule(void (*fn)(void*), void* arg) override {
    scheduled++;
    target()->Schedule(fn, arg);
  }
};

// Keeps the compaction result lines of the info log.
class grep_logger : public Logger {
 public:
  std::mutex mu;
  std::vector<std::string> lines;
  void Logv(const char* fmt, std::va_list ap) override {
    char buf[512];
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    std::string s(buf);
    if (!s.empty() && s.back() == '\n') s.pop_back();
    if (s.compare(0, 10, "Compacting") == 0 ||
        s.compare(0, 9, "Generated") == 0) {
      std::lock_guard<std::mutex> l(mu);
      lines.push_back(s);
    }
  }
};

static sched_env env;
static grep_logger logger;
static DB* db;

static void print_files() {
  for (int level = 0; level < 7; level++) {
    std::string n;
    db->GetProperty("leveldb.num-files-at-level" + std::to_string(level), &n);
    if (n != "0") std::printf("  level %d: %s file(s)\n", level, n.c_str());
  }
  std::string s;
  db->GetProperty("leveldb.sstables", &s);
  size_t p = 0;
  while (p < s.size()) {
    size_t e = s.find('\n', p);
    std::string line = s.substr(p, e - p);
    if (line[0] == ' ') std::printf("  %s\n", line.c_str());
    p = e + 1;
  }
}

// Internal entries before the first live user key, split by type.
static void count_internal() {
  Iterator* it = reinterpret_cast<DBImpl*>(db)->TEST_NewInternalIterator();
  Iterator* live = db->NewIterator(ReadOptions());
  live->SeekToFirst();
  std::string first = live->key().ToString();
  delete live;
  long del = 0, val = 0;
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    ParsedInternalKey k;
    if (!ParseInternalKey(it->key(), &k)) break;
    if (k.user_key.compare(first) >= 0) break;
    if (k.type == kTypeDeletion) {
      del++;
    } else {
      val++;
    }
  }
  delete it;
  std::printf("  first live key %s, internal entries before it: %ld "
              "(%ld deletions + %ld values)\n",
              first.c_str(), del + val, del, val);
}

static void time_seek() {
  const int runs = 5;
  std::vector<double> us;
  int before = env.scheduled;
  for (int i = 0; i < runs; i++) {
    Iterator* it = db->NewIterator(ReadOptions());
    auto t0 = std::chrono::steady_clock::now();
    it->SeekToFirst();
    auto t1 = std::chrono::steady_clock::now();
    if (i == 0) std::printf("  SeekToFirst -> %s\n", it->key().ToString().c_str());
    delete it;
    us.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
  }
  std::printf("  SeekToFirst us:");
  for (double u : us) std::printf(" %.1f", u);
  std::sort(us.begin(), us.end());
  std::printf("\n  median %.1f us, min %.1f, max %.1f, scheduled while timing: %d\n",
              us[runs / 2], us[0], us[runs - 1], env.scheduled - before);
}

int main() {
  Options opt;
  opt.create_if_missing = true;
  opt.compression = kNoCompression;
  opt.write_buffer_size = 64 << 20;  // keep every write in one memtable
  opt.env = &env;
  opt.info_log = &logger;
  Status s = DB::Open(opt, "db", &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  DBImpl* impl = reinterpret_cast<DBImpl*>(db);
  char key[16];
  std::string v(100, 'v');
  for (int i = 0; i < 100000; i++) {
    std::snprintf(key, sizeof(key), "k%06d", i);
    db->Put(WriteOptions(), key, v);
  }
  impl->TEST_CompactMemTable();
  for (int i = 0; i < 99000; i++) {
    std::snprintf(key, sizeof(key), "k%06d", i);
    db->Delete(WriteOptions(), key);
  }
  impl->TEST_CompactMemTable();
  std::printf("before CompactRange:\n");
  print_files();
  count_internal();
  time_seek();

  logger.lines.clear();
  db->CompactRange(nullptr, nullptr);
  std::printf("after CompactRange:\n");
  for (const std::string& l : logger.lines) std::printf("  LOG: %s\n", l.c_str());
  print_files();
  count_internal();
  time_seek();
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  iter_tomb.cpp leveldb-1.23/build/libleveldb.a -o iter_tomb
cut -d" " -f1-3 /proc/loadavg
# -> 8.37 6.97 5.72
rm -rf db && taskset -c 2 ./iter_tomb
# -> before CompactRange:
# ->   level 1: 1 file(s)
# ->   level 2: 1 file(s)
# ->    7:1274229['k000000' @ 100001 : 0 .. 'k098999' @ 199000 : 0]
# ->    5:11390855['k000000' @ 1 : 1 .. 'k099999' @ 100000 : 1]
# ->   first live key k099000, internal entries before it: 198000 (99000 deletions + 99000 values)
# ->   SeekToFirst -> k099000
# ->   SeekToFirst us: 8637.2 8568.2 8553.3 8523.4 8465.5
# ->   median 8553.3 us, min 8465.5, max 8637.2, scheduled while timing: 0
# -> after CompactRange:
# ->   LOG: Compacting 1@1 + 1@2 files
# ->   LOG: Generated table #10@1: 1000 keys, 113986 bytes
# ->   level 2: 1 file(s)
# ->    10:113986['k099000' @ 99001 : 1 .. 'k099999' @ 100000 : 1]
# ->   first live key k099000, internal entries before it: 0 (0 deletions + 0 values)
# ->   SeekToFirst -> k099000
# ->   SeekToFirst us: 0.3 0.2 0.2 0.2 0.2
# ->   median 0.2 us, min 0.2, max 0.3, scheduled while timing: 0
```

</details>

Script chạy lặp dưới đây chạy chương trình 5 lần trên CPU 2 và lưu output của mỗi lần vào một file. Script gộp đọc 5 file đó và gộp 25 số đo của mỗi pha. Khối Output đọc lại dòng median của từng file, rồi chạy script gộp:

<details>
<summary>Code (rep3.sh)</summary>

```bash
# rep3.sh: run iter_tomb 5 times on CPU 2, then check and summarize.
# Run: bash rep3.sh
for i in 1 2 3 4 5; do
  cut -d" " -f1-3 /proc/loadavg > out3_$i.txt
  rm -rf db && taskset -c 2 ./iter_tomb >> out3_$i.txt
done
for i in 1 2 3 4 5; do grep -v ' us' out3_$i.txt | tail -n +2 | md5sum; done
for i in 1 2 3 4 5; do head -1 out3_$i.txt; grep 'median' out3_$i.txt; done
```

</details>

<details>
<summary>Code (pool.py)</summary>

```python
# pool.py: pooled median, min, max of the SeekToFirst timings per phase.
# Run: python3 -I pool.py out3_[1-5].txt
import statistics
import sys

before, after = [], []
for path in sys.argv[1:]:
    rows = [line.split(":", 1)[1].split()
            for line in open(path) if "SeekToFirst us:" in line]
    before += [float(x) for x in rows[0]]
    after += [float(x) for x in rows[1]]
for name, v in (("before", before), ("after", after)):
    print(f"{name}: n={len(v)} median {statistics.median(v):.1f} "
          f"min {min(v):.1f} max {max(v):.1f}")
```

</details>

<details>
<summary>Output</summary>

```bash
grep -H 'median' out3_[1-5].txt
# -> out3_1.txt:  median 8553.3 us, min 8465.5, max 8637.2, scheduled while timing: 0
# -> out3_1.txt:  median 0.2 us, min 0.2, max 0.3, scheduled while timing: 0
# -> out3_2.txt:  median 8667.2 us, min 8388.5, max 9140.1, scheduled while timing: 0
# -> out3_2.txt:  median 0.2 us, min 0.2, max 0.2, scheduled while timing: 0
# -> out3_3.txt:  median 8660.6 us, min 8490.5, max 8732.9, scheduled while timing: 0
# -> out3_3.txt:  median 0.4 us, min 0.4, max 0.4, scheduled while timing: 0
# -> out3_4.txt:  median 8613.0 us, min 8548.7, max 8782.2, scheduled while timing: 0
# -> out3_4.txt:  median 0.2 us, min 0.2, max 0.3, scheduled while timing: 0
# -> out3_5.txt:  median 8611.7 us, min 8441.0, max 8794.7, scheduled while timing: 0
# -> out3_5.txt:  median 0.2 us, min 0.2, max 0.3, scheduled while timing: 0
python3 -I pool.py out3_[1-5].txt
# -> before: n=25 median 8613.0 min 8388.5 max 9140.1
# -> after: n=25 median 0.2 min 0.2 max 0.4
```

</details>

<div align="center">

| Pha | Entry nội bộ trước key còn sống đầu tiên | `SeekToFirst`, trung vị (min-max) của 25 lần |
|:---|---:|---:|
| Trước `CompactRange` | 198000 | 8613.0 µs (8388.5-9140.1) |
| Sau `CompactRange` | 0 | 0.2 µs (0.2-0.4) |

</div>

- Bản xoá ở L1 (sequence 100001 trở lên, type 0), value cũ ở L2 (sequence 1 tới 100000). Theo thứ tự internal key, mỗi key bị xoá có bản xoá đứng ngay trước value cũ. 99000 key như vậy cho 198000 entry nằm trước `k099000`, key còn sống đầu tiên.
- Mỗi `SeekToFirst` đi qua đủ 198000 entry đó, trung bình 43.5 ns một entry.
- `CompactRange` gộp file L1 vào file L2. Không có snapshot và không còn level sâu hơn chứa các key này, nên cả bản xoá lẫn value cũ bị bỏ (quy tắc ở mục 7.2). File mới chỉ còn 1000 key, và `SeekToFirst` trả về ở entry đầu tiên.
- Máy đo đang có tải (loadavg 8.37) và độ phân giải của số đo sau compaction chỉ là 0.1 µs, nên chỉ nên đọc chênh lệch giữa hai pha theo bậc độ lớn.

Phép tính thời gian mỗi entry:

```bash
python3 -c 'print(round(8613.0e3 / 198000, 1))'
# -> 43.5
```

> **Xoá một dải key lớn làm iterator chậm đi cho tới khi compaction dọn bản xoá.** Người dùng chỉ thấy 1000 key, nhưng `SeekToFirst` đi qua 198000 entry. Bản xoá chỉ bị bỏ khi compaction đưa nó tới level mà bên dưới không còn file nào chứa key (mục 7.2).

### 6.3. Số file phải đọc

Số data block mà một `Get` đọc nhiều nhất bằng số file L0 có dải chứa key, cộng số level từ L1 trở xuống có một file chứa key trong dải. Ở mục 6.1, `k0501` cần $3 + 1 + 1 = 5$ lần đọc. Mỗi lần đọc là một data block, vì index block đã nằm trong table cache. Compaction giảm con số này. Ở mục 6.1, sau `CompactRange` chỉ còn một file, và mỗi `Get` có key trong dải chỉ đọc một block.

LevelDB còn tự đưa file đi compaction khi file đó làm `Get` tốn đọc. Mỗi file có một ngân sách `allowed_seeks` (mục 5.2). Một `Get` phải hỏi từ hai file trở lên thì file hỏi đầu tiên bị trừ một ([`db/version_set.cc` dòng 344-349](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L344-L349)). Ngân sách về 0 thì file được đánh dấu `file_to_compact_`, và `Get` lên lịch compaction ([dòng 402-413](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L402-L413)). Comment ở [dòng 650-662](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L650-L662) giải thích con số 16384: một seek tốn khoảng 10 ms, ngang compaction 40 KB dữ liệu, và LevelDB chọn bảo thủ là một seek cho mỗi 16 KB.

Chương trình dưới đây dựng ba file: B ở L2 chứa `k0500`, X ở L1 không chứa `k0500` trong dải, A ở L0 có dải chứa `k0500` nhưng không có key đó. Mỗi `Get(k0500)` vì vậy hỏi A rồi B. Chương trình bọc `Env::Schedule` để đếm số lần thread nền được giao việc, và chờ việc nền xong sau mỗi `Get`. Ba database khác nhau ở cỡ của A và ở Bloom filter.

<details>
<summary>Code</summary>

```cpp
// Seek compaction: a Get that consults two files charges one seek to the
// first file; when its allowed_seeks reaches 0 a compaction is scheduled.
// State: B (all even keys k0000..k0998) at level 2, X [k0001..k0201] at
// level 1, A [k0003..k0997] at level 0 without k0500. Get(k0500) consults A,
// skips X (k0500 > k0201), finds the key in B.
// A wrapping Env logs table reads and every Env::Schedule call, and waits
// for scheduled background work to finish after each Get, so the Get number
// that scheduled a compaction is exact. Tables use kNoCompression so sizes
// do not depend on snappy. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include
//     seek_compact.cpp leveldb-1.23/build/libleveldb.a -o seek_compact
//   rm -rf db1 db2 db3 && ./seek_compact
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/filter_policy.h"

using namespace leveldb;

static uint64_t file_num(const std::string& fname) {
  size_t slash = fname.rfind('/');
  return std::strtoull(fname.c_str() + slash + 1, nullptr, 10);
}

static bool is_table(const std::string& fname) {
  return fname.size() > 4 && fname.compare(fname.size() - 4, 4, ".ldb") == 0;
}

class count_env : public EnvWrapper {
 public:
  count_env() : EnvWrapper(Env::Default()) {}
  std::mutex mu;
  std::condition_variable cv;
  int scheduled = 0;
  int done = 0;
  size_t reads = 0;
  std::map<uint64_t, std::string> label;
  std::vector<std::string> next_labels;

  class count_file : public RandomAccessFile {
   public:
    count_file(count_env* env, RandomAccessFile* base)
        : env_(env), base_(base) {}
    Status Read(uint64_t off, size_t n, Slice* result,
                char* scratch) const override {
      {
        std::lock_guard<std::mutex> l(env_->mu);
        env_->reads++;
      }
      return base_->Read(off, n, result, scratch);
    }

   private:
    count_env* env_;
    std::unique_ptr<RandomAccessFile> base_;
  };

  struct job {
    void (*fn)(void*);
    void* arg;
    count_env* env;
  };
  static void run_job(void* p) {
    job* j = static_cast<job*>(p);
    j->fn(j->arg);
    {
      std::lock_guard<std::mutex> l(j->env->mu);
      j->env->done++;
    }
    j->env->cv.notify_all();
    delete j;
  }

  Status NewRandomAccessFile(const std::string& f,
                             RandomAccessFile** r) override {
    RandomAccessFile* base;
    Status s = target()->NewRandomAccessFile(f, &base);
    if (s.ok()) *r = new count_file(this, base);
    return s;
  }
  Status NewWritableFile(const std::string& f, WritableFile** r) override {
    if (is_table(f)) {
      std::lock_guard<std::mutex> l(mu);
      std::string who = "N";  // compaction output
      if (!next_labels.empty()) {
        who = next_labels.front();
        next_labels.erase(next_labels.begin());
      }
      label[file_num(f)] = who;
    }
    return target()->NewWritableFile(f, r);
  }
  void Schedule(void (*fn)(void*), void* arg) override {
    {
      std::lock_guard<std::mutex> l(mu);
      scheduled++;
    }
    target()->Schedule(&run_job, new job{fn, arg, this});
  }
  void wait_idle() {
    std::unique_lock<std::mutex> l(mu);
    cv.wait(l, [this] { return done == scheduled; });
  }
};

// Keeps only the compaction-picking lines of the info log.
class grep_logger : public Logger {
 public:
  std::mutex mu;
  std::vector<std::string> lines;
  void Logv(const char* fmt, std::va_list ap) override {
    char buf[512];
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    std::string s(buf);
    if (s.compare(0, 10, "Compacting") == 0 || s.compare(0, 6, "Moved ") == 0 ||
        s.compare(0, 9, "Expanding") == 0) {
      std::lock_guard<std::mutex> l(mu);
      lines.push_back(s);
    }
  }
};

static std::string val(const std::string& key) {
  std::string v = key + ":";
  v.resize(100, 'v');
  return v;
}

struct scenario {
  count_env env;
  grep_logger log;
  DB* db = nullptr;

  void flush(const std::string& who) {
    env.next_labels = {who};
    reinterpret_cast<DBImpl*>(db)->TEST_CompactMemTable();
  }

  // One line per table: level, role#number, size, key range.
  void print_files() {
    std::string s;
    db->GetProperty("leveldb.sstables", &s);
    int level = 0;
    size_t p = 0;
    while (p < s.size()) {
      size_t e = s.find('\n', p);
      std::string line = s.substr(p, e - p);
      p = e + 1;
      if (line.compare(0, 9, "--- level") == 0) {
        level = std::atoi(line.c_str() + 10);
        continue;
      }
      uint64_t num = std::strtoull(line.c_str() + 1, nullptr, 10);
      unsigned long long size = std::strtoull(
          line.c_str() + line.find(':') + 1, nullptr, 10);
      size_t a = line.find('\'');
      size_t b = line.find('\'', a + 1);
      size_t c = line.find('\'', line.find("..") + 2);
      size_t d = line.find('\'', c + 1);
      std::printf("    L%d %s#%llu %llu bytes [%s..%s]\n", level,
                  env.label[num].c_str(), (unsigned long long)num, size,
                  line.substr(a + 1, b - a - 1).c_str(),
                  line.substr(c + 1, d - c - 1).c_str());
    }
  }

  // Get key once, wait for background work. Returns table reads.
  size_t get(const std::string& key, Status* st) {
    ReadOptions ro;
    ro.fill_cache = false;
    std::string v;
    size_t before = env.reads;
    *st = db->Get(ro, key, &v);
    size_t n = env.reads - before;
    env.wait_idle();
    return n;
  }
};

static void run(const char* dir, bool big_a, bool bloom) {
  scenario sc;
  std::unique_ptr<const FilterPolicy> policy(
      bloom ? NewBloomFilterPolicy(10) : nullptr);
  Options opt;
  opt.create_if_missing = true;
  opt.compression = kNoCompression;
  opt.write_buffer_size = 16 << 20;  // no automatic flush while loading
  opt.env = &sc.env;
  opt.info_log = &sc.log;
  opt.filter_policy = policy.get();
  Status s = DB::Open(opt, dir, &sc.db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return;
  }
  std::printf("== %s: A %s, filter %s\n", dir, big_a ? "big" : "small",
              bloom ? "bloom" : "none");
  char key[32];
  for (int i = 0; i < 1000; i += 2) {
    std::snprintf(key, sizeof(key), "k%04d", i);
    sc.db->Put(WriteOptions(), key, val(key));
  }
  sc.flush("B");
  for (const char* k : {"k0001", "k0201"}) sc.db->Put(WriteOptions(), k, val(k));
  sc.flush("X");
  for (const char* k : {"k0003", "k0997"}) sc.db->Put(WriteOptions(), k, val(k));
  if (big_a) {
    for (int i = 0; i < 20000; i++) {
      std::snprintf(key, sizeof(key), "k0400-%05d", i);
      sc.db->Put(WriteOptions(), key, val(key));
    }
  }
  sc.flush("A");
  sc.env.wait_idle();
  std::printf("  files:\n");
  sc.print_files();
  uint64_t a_size = 0;
  for (auto& kv : sc.env.label) {
    if (kv.second == "A") {
      char fname[64];
      std::snprintf(fname, sizeof(fname), "%s/%06llu.ldb", dir,
                    (unsigned long long)kv.first);
      sc.env.GetFileSize(fname, &a_size);
    }
  }
  long allowed = static_cast<long>(a_size / 16384U);
  std::printf("  A: %llu / 16384 = %ld -> allowed_seeks = %ld\n",
              (unsigned long long)a_size, allowed, allowed < 100 ? 100 : allowed);
  std::printf("  scheduled before gets: %d\n", sc.env.scheduled);

  // Control: k0997 is in A, the first file consulted. One file, no charge.
  Status st;
  size_t n = 0;
  for (int i = 1; i <= 300; i++) n = sc.get("k0997", &st);
  std::printf("  control: 300 x get k0997 -> %s, reads/get=%zu, scheduled=%d\n",
              st.ToString().c_str(), n, sc.env.scheduled);

  int events = 0;
  int last = sc.env.scheduled;
  for (int i = 1; i <= 1000 && events < 2; i++) {
    n = sc.get("k0500", &st);
    if (i == 1) {
      std::printf("  get #%d k0500 -> %s, reads=%zu\n", i, st.ToString().c_str(),
                  n);
    }
    if (sc.env.scheduled != last) {
      events++;
      std::printf("  get #%d k0500 -> %s, reads=%zu, scheduled %d -> %d\n", i,
                  st.ToString().c_str(), n, last, sc.env.scheduled);
      last = sc.env.scheduled;
      for (std::string& l : sc.log.lines) {
        if (!l.empty() && l.back() == '\n') l.pop_back();
        std::printf("    LOG: %s\n", l.c_str());
      }
      sc.log.lines.clear();
      std::printf("  files after:\n");
      sc.print_files();
      n = sc.get("k0500", &st);
      i++;
      std::printf("  get #%d k0500 -> %s, reads=%zu\n", i, st.ToString().c_str(),
                  n);
      if (sc.env.scheduled != last) {
        std::printf("  (scheduled again: %d)\n", sc.env.scheduled);
        last = sc.env.scheduled;
      }
    }
  }
  delete sc.db;
}

int main() {
  run("db1", false, false);
  run("db2", true, false);
  run("db3", false, true);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  seek_compact.cpp leveldb-1.23/build/libleveldb.a -o seek_compact
rm -rf db1 db2 db3 && ./seek_compact
# -> == db1: A small, filter none
# ->   files:
# ->     L0 A#9 332 bytes [k0003..k0997]
# ->     L1 X#7 332 bytes [k0001..k0201]
# ->     L2 B#5 56966 bytes [k0000..k0998]
# ->   A: 332 / 16384 = 0 -> allowed_seeks = 100
# ->   scheduled before gets: 3
# ->   control: 300 x get k0997 -> OK, reads/get=1, scheduled=3
# ->   get #1 k0500 -> OK, reads=2
# ->   get #100 k0500 -> OK, reads=2, scheduled 3 -> 4
# ->     LOG: Compacting 1@0 + 1@1 files
# ->   files after:
# ->     L1 N#10 558 bytes [k0001..k0997]
# ->     L2 B#5 56966 bytes [k0000..k0998]
# ->   get #101 k0500 -> OK, reads=2
# ->   get #200 k0500 -> OK, reads=2, scheduled 4 -> 5
# ->     LOG: Compacting 1@1 + 1@2 files
# ->   files after:
# ->     L2 N#11 57413 bytes [k0000..k0998]
# ->   get #201 k0500 -> OK, reads=1
# -> == db2: A big, filter none
# ->   files:
# ->     L0 A#9 2286710 bytes [k0003..k0997]
# ->     L1 X#7 332 bytes [k0001..k0201]
# ->     L2 B#5 56966 bytes [k0000..k0998]
# ->   A: 2286710 / 16384 = 139 -> allowed_seeks = 139
# ->   scheduled before gets: 3
# ->   control: 300 x get k0997 -> OK, reads/get=1, scheduled=3
# ->   get #1 k0500 -> OK, reads=2
# ->   get #139 k0500 -> OK, reads=2, scheduled 3 -> 4
# ->     LOG: Compacting 1@0 + 1@1 files
# ->   files after:
# ->     L1 N#10 2114945 bytes [k0001..k0400-18496]
# ->     L1 N#11 172006 bytes [k0400-18497..k0997]
# ->     L2 B#5 56966 bytes [k0000..k0998]
# ->   get #140 k0500 -> OK, reads=2
# ->   get #239 k0500 -> OK, reads=2, scheduled 4 -> 5
# ->     LOG: Expanding@1 1+1 (172006+56966 bytes) to 2+1 (2286951+56966 bytes)
# ->     LOG: Compacting 2@1 + 1@2 files
# ->   files after:
# ->     L2 N#12 2114833 bytes [k0000..k0400-18295]
# ->     L2 N#13 229023 bytes [k0400-18296..k0998]
# ->   get #240 k0500 -> OK, reads=1
# -> == db3: A small, filter bloom
# ->   files:
# ->     L0 A#9 395 bytes [k0003..k0997]
# ->     L1 X#7 395 bytes [k0001..k0201]
# ->     L2 B#5 57775 bytes [k0000..k0998]
# ->   A: 395 / 16384 = 0 -> allowed_seeks = 100
# ->   scheduled before gets: 3
# ->   control: 300 x get k0997 -> OK, reads/get=1, scheduled=3
# ->   get #1 k0500 -> OK, reads=1
# ->   get #100 k0500 -> OK, reads=1, scheduled 3 -> 4
# ->     LOG: Compacting 1@0 + 1@1 files
# ->   files after:
# ->     L1 N#10 621 bytes [k0001..k0997]
# ->     L2 B#5 57775 bytes [k0000..k0998]
# ->   get #101 k0500 -> OK, reads=1
# ->   get #200 k0500 -> OK, reads=1, scheduled 4 -> 5
# ->     LOG: Compacting 1@1 + 1@2 files
# ->   files after:
# ->     L2 N#11 58227 bytes [k0000..k0998]
# ->   get #201 k0500 -> OK, reads=1
```

</details>

- Đối chứng: 300 lần `Get(k0997)` không lên lịch gì. `k0997` có trong A, file hỏi đầu tiên, nên mỗi `Get` chỉ hỏi một file và không file nào bị trừ.
- `db1`: A có `allowed_seeks` 100, nên đúng `Get` thứ 100 lên lịch compaction A với X. File mới `#10` ở L1 vẫn có dải chứa `k0500`, nên `Get` vẫn hỏi hai file. Thêm 100 lần nữa thì `#10` bị compaction với B. Từ `Get` thứ 201, chỉ còn một lần đọc.
- `db2`: A lớn hơn, `allowed_seeks` là 139. Compaction đầu chạy ở `Get` thứ 139, compaction thứ hai ở `Get` thứ 239, vì file `#11` chứa dải của `k0500` có ngân sách 100.
- `db3`: có Bloom filter, mỗi `Get` chỉ đọc một block, nhưng compaction vẫn chạy ở `Get` thứ 100. Một "seek" ở đây là một `Get` phải hỏi từ hai file trở lên. Mỗi seek trừ một vào `allowed_seeks` của file được hỏi đầu tiên, dù Bloom filter có làm mất lần đọc đĩa hay không.

Iterator cũng trừ ngân sách này. Cứ đi qua trung bình 1 MiB key và value (`config::kReadBytesPeriod`, [`db/dbformat.h` dòng 45](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L45)), `DBIter::ParseKey` gọi `RecordReadSample` một lần ([`db/db_iter.cc` dòng 104-107](https://github.com/google/leveldb/blob/1.23/db/db_iter.cc#L104-L107), [122-131](https://github.com/google/leveldb/blob/1.23/db/db_iter.cc#L122-L131)). Khoảng cách giữa hai mẫu lấy ngẫu nhiên đều trong $[0, 2\ \text{MiB})$. Key của mẫu nằm trong từ hai file trở lên thì file đầu bị trừ một ([`db/version_set.cc` dòng 415-451](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L415-L451)).

Chương trình dưới đây dựng lại database hai file của mục 6.2, rồi gọi `SeekToFirst` trên iterator mới cho tới khi có compaction được lên lịch. Không có `CompactRange` nào.

<details>
<summary>Code</summary>

```cpp
// Read sampling: DBIter charges a seek every ~1 MiB of entries it walks
// (DBIter::ParseKey -> DBImpl::RecordReadSample). Same state as iter_tomb:
// 99000 deletion markers at level 1 over 100000 values at level 2. Call
// SeekToFirst on fresh iterators until a compaction is scheduled, wait for
// it, and count the internal entries again. A wrapping Env counts
// Env::Schedule calls and waits for background work. Tables use
// kNoCompression so sizes do not depend on snappy. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include
//     read_sample.cpp leveldb-1.23/build/libleveldb.a -o read_sample
//   rm -rf db && ./read_sample
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "db/dbformat.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

using namespace leveldb;

class wait_env : public EnvWrapper {
 public:
  wait_env() : EnvWrapper(Env::Default()) {}
  std::mutex mu;
  std::condition_variable cv;
  int scheduled = 0;
  int done = 0;

  struct job {
    void (*fn)(void*);
    void* arg;
    wait_env* env;
  };
  static void run_job(void* p) {
    job* j = static_cast<job*>(p);
    j->fn(j->arg);
    {
      std::lock_guard<std::mutex> l(j->env->mu);
      j->env->done++;
    }
    j->env->cv.notify_all();
    delete j;
  }
  void Schedule(void (*fn)(void*), void* arg) override {
    {
      std::lock_guard<std::mutex> l(mu);
      scheduled++;
    }
    target()->Schedule(&run_job, new job{fn, arg, this});
  }
  int count() {
    std::lock_guard<std::mutex> l(mu);
    return scheduled;
  }
  void wait_idle() {
    std::unique_lock<std::mutex> l(mu);
    cv.wait(l, [this] { return done == scheduled; });
  }
};

// Keeps the compaction result lines of the info log.
class grep_logger : public Logger {
 public:
  std::mutex mu;
  std::vector<std::string> lines;
  void Logv(const char* fmt, std::va_list ap) override {
    char buf[512];
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    std::string s(buf);
    if (!s.empty() && s.back() == '\n') s.pop_back();
    if (s.compare(0, 10, "Compacting") == 0 ||
        s.compare(0, 9, "Generated") == 0) {
      std::lock_guard<std::mutex> l(mu);
      lines.push_back(s);
    }
  }
};

static wait_env env;
static grep_logger logger;
static DB* db;

static void print_files() {
  for (int level = 0; level < 7; level++) {
    std::string n;
    db->GetProperty("leveldb.num-files-at-level" + std::to_string(level), &n);
    if (n != "0") std::printf("  level %d: %s file(s)\n", level, n.c_str());
  }
  std::string s;
  db->GetProperty("leveldb.sstables", &s);
  size_t p = 0;
  while (p < s.size()) {
    size_t e = s.find('\n', p);
    std::string line = s.substr(p, e - p);
    if (line[0] == ' ') std::printf("  %s\n", line.c_str());
    p = e + 1;
  }
}

// Internal entries before the first live user key, split by type.
static void count_internal() {
  Iterator* it = reinterpret_cast<DBImpl*>(db)->TEST_NewInternalIterator();
  Iterator* live = db->NewIterator(ReadOptions());
  live->SeekToFirst();
  std::string first = live->key().ToString();
  delete live;
  long del = 0, val = 0;
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    ParsedInternalKey k;
    if (!ParseInternalKey(it->key(), &k)) break;
    if (k.user_key.compare(first) >= 0) break;
    if (k.type == kTypeDeletion) {
      del++;
    } else {
      val++;
    }
  }
  delete it;
  std::printf("  first live key %s, internal entries before it: %ld "
              "(%ld deletions + %ld values)\n",
              first.c_str(), del + val, del, val);
}

int main() {
  Options opt;
  opt.create_if_missing = true;
  opt.compression = kNoCompression;
  opt.write_buffer_size = 64 << 20;  // keep every write in one memtable
  opt.env = &env;
  opt.info_log = &logger;
  Status s = DB::Open(opt, "db", &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  DBImpl* impl = reinterpret_cast<DBImpl*>(db);
  char key[16];
  std::string v(100, 'v');
  for (int i = 0; i < 100000; i++) {
    std::snprintf(key, sizeof(key), "k%06d", i);
    db->Put(WriteOptions(), key, v);
  }
  impl->TEST_CompactMemTable();
  for (int i = 0; i < 99000; i++) {
    std::snprintf(key, sizeof(key), "k%06d", i);
    db->Delete(WriteOptions(), key);
  }
  impl->TEST_CompactMemTable();
  env.wait_idle();
  print_files();
  std::string sst;
  db->GetProperty("leveldb.sstables", &sst);
  size_t at = sst.find("--- level 1 ---\n") + 16;
  long size = std::atol(sst.c_str() + sst.find(':', at) + 1);
  long allowed = size / 16384;
  std::printf("  level-1 table: %ld / 16384 = %ld -> allowed_seeks = %ld\n",
              size, allowed, allowed < 100 ? 100 : allowed);
  int base = env.count();
  std::printf("  scheduled after loading: %d\n", base);
  logger.lines.clear();
  for (int i = 1; i <= 100; i++) {
    Iterator* it = db->NewIterator(ReadOptions());
    it->SeekToFirst();
    std::string k = it->key().ToString();
    delete it;
    if (env.count() != base) {
      std::printf("  SeekToFirst #%d -> %s, scheduled %d -> %d\n", i, k.c_str(),
                  base, env.count());
      break;
    }
  }
  env.wait_idle();
  for (const std::string& l : logger.lines) std::printf("  LOG: %s\n", l.c_str());
  print_files();
  count_internal();
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  read_sample.cpp leveldb-1.23/build/libleveldb.a -o read_sample
rm -rf db && ./read_sample
# ->   level 1: 1 file(s)
# ->   level 2: 1 file(s)
# ->    7:1274229['k000000' @ 100001 : 0 .. 'k098999' @ 199000 : 0]
# ->    5:11390855['k000000' @ 1 : 1 .. 'k099999' @ 100000 : 1]
# ->   level-1 table: 1274229 / 16384 = 77 -> allowed_seeks = 100
# ->   scheduled after loading: 2
# ->   SeekToFirst #8 -> k099000, scheduled 2 -> 3
# ->   LOG: Compacting 1@1 + 1@2 files
# ->   LOG: Generated table #8@1: 1000 keys, 113986 bytes
# ->   level 2: 1 file(s)
# ->    8:113986['k099000' @ 99001 : 1 .. 'k099999' @ 100000 : 1]
# ->   first live key k099000, internal entries before it: 0 (0 deletions + 0 values)
```

</details>

Một chương trình Python không dùng code LevelDB tính lại số mẫu của từng iterator. Nó chép bộ sinh số ngẫu nhiên của LevelDB, dùng seed của iterator thứ $i$ là $i$, và cộng dồn cỡ entry theo đúng thứ tự `ParseKey` gặp. Seed lấy từ một bộ đếm chung của `DBImpl`, tăng một mỗi lần `NewInternalIterator` chạy ([`db/db_impl.cc` dòng 1099](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1099)). Hàm này chạy ở mỗi `DB::NewIterator`, và cả ở `TEST_NewInternalIterator` ([dòng 1104-1108](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1104-L1108), [1162-1172](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1162-L1172)).

<details>
<summary>Code</summary>

```python
# Recompute, without LevelDB code, how many read samples each
# DBIter::SeekToFirst takes in read_sample, and on which pass the level-1
# table runs out of allowed_seeks. Random is util/random.h (Park-Miller,
# A = 16807, M = 2^31 - 1); iterator number i gets seed i. Run:
#   python3 -I sample_check.py
M = 2147483647
A = 16807
PERIOD = 2 * 1048576  # Uniform(2 * kReadBytesPeriod)


class rnd:
    def __init__(self, s):
        self.s = s & 0x7fffffff
        if self.s in (0, M):
            self.s = 1

    def uniform(self, n):
        p = self.s * A
        self.s = (p >> 31) + (p & M)
        if self.s > M:
            self.s -= M
        return self.s % n


# Entries walked by SeekToFirst: per deleted key the deletion (15-byte
# internal key, empty value), then the old value (15 + 100 bytes); then the
# first live entry k099000 (115 bytes).
sizes = [15, 115] * 99000 + [115]
allowed = max(100, 1274229 // 16384)
total = 0
for seed in range(1, 11):
    r = rnd(seed)
    until = r.uniform(PERIOD)
    n = 0
    for b in sizes:
        while until < b:
            until += r.uniform(PERIOD)
            n += 1
        until -= b
    total += n
    mark = "  <- reaches allowed_seeks %d" % allowed if total >= allowed else ""
    print("seed %2d: samples %2d, running total %3d%s" % (seed, n, total, mark))
    if total >= allowed:
        break
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I sample_check.py
# -> seed  1: samples 12, running total  12
# -> seed  2: samples 15, running total  27
# -> seed  3: samples 12, running total  39
# -> seed  4: samples 10, running total  49
# -> seed  5: samples 10, running total  59
# -> seed  6: samples 14, running total  73
# -> seed  7: samples 13, running total  86
# -> seed  8: samples 14, running total 100  <- reaches allowed_seeks 100
```

</details>

- File L1 chứa 99000 bản xoá có `allowed_seeks` 100. Mọi key bị xoá đều có ở cả L1 và L2, nên mỗi mẫu trừ một của file L1.
- Python ra cùng dãy với LevelDB: mẫu thứ 100 rơi vào iterator thứ 8, đúng lần `SeekToFirst #8` lên lịch compaction.
- Compaction tự chạy giống hệt `CompactRange` ở mục 6.2: `Compacting 1@1 + 1@2 files`, ra file 1000 key.
- Lab ở mục 6.2 chỉ đo 5 lần mỗi pha vì lý do này. Ở đó, iterator nội bộ dùng để đếm entry lấy seed 1, rồi sáu `DBIter` lấy seed 2 tới 7. Sáu iterator này lấy tổng 74 mẫu, chưa tới 100, nên không có compaction nào giữa lúc đo (`scheduled while timing: 0`).

Phép tính ở trên:

```bash
python3 -c 'print(3 + 1 + 1, 139 + 100, 86 - 12)'
# -> 5 239 74
```

> **Đọc cũng sinh compaction.** Không có lần ghi nào, chỉ `Get` hay iterator, vẫn làm thread nền chạy compaction. Ở lab trên, lần quét thứ 8 tự dọn 198000 entry chết. Chỗ hở được comment tự nhận ([`db/version_set.cc` dòng 442-445](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L442-L445)): nhiều bản ghi đè và bản xoá nằm chung một file thì không mẫu nào thấy key ở hai file, nên file đó không bị đưa đi compaction.

## 7. Compaction

Compaction đọc một số file ở level L và các file chồng dải với chúng ở level L+1, gộp lại theo thứ tự internal key, rồi ghi ra file mới ở level L+1. Trong lúc gộp, nó bỏ các bản cũ không còn ai đọc được và các bản xoá không còn gì để che. Compaction chạy trên thread nền, và flush luôn được ưu tiên. Còn immutable memtable thì thread nền flush nó trước khi chọn compaction. Compaction đang chạy cũng dừng giữa chừng để flush (mục 2.2). Mục 7.1 là cách chọn compaction, mục 7.2 là quy tắc bỏ entry, mục 7.3 là cách cắt file output, mục 7.4 là chi phí đo được.

### 7.1. Chọn compaction

Mỗi version mới được `Finalize` chấm điểm từ L0 tới L5, và giữ level có điểm cao nhất ([`db/version_set.cc` dòng 1032-1068](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1032-L1068)). Với $n_0$ là số file ở L0 và $B_L$ là tổng byte của level $L$:

$$\text{score}(0) = \frac{n_0}{4}, \qquad \text{score}(L) = \frac{B_L}{\text{MaxBytesForLevel}(L)}, \quad 1 \le L \le 5$$

`PickCompaction` dùng điểm đó như sau ([dòng 1253-1305](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1253-L1305)):

1. Điểm cao nhất từ 1 trở lên thì compaction theo cỡ ở level đó. Không thì, nếu có file đã hết `allowed_seeks` (mục 6.3), compaction file đó. Theo cỡ được ưu tiên hơn theo seek ([dòng 1257-1260](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1257-L1260)).
2. Theo cỡ: lấy file đầu tiên của level có key lớn nhất vượt compact pointer của level, hết file thì quay lại file đầu ([dòng 1267-1279](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1267-L1279)). Ở L0, file đó được mở rộng thành mọi file L0 chồng dải với nó ([dòng 1291-1300](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1291-L1300)).
3. `SetupOtherInputs` thêm các file chồng dải ở level kế ([dòng 1393-1394](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1393-L1394)). Khi level kế có file chồng, nó thử lấy thêm mọi file ở level L nằm trong dải key của cả đầu vào. Việc mở rộng chỉ được giữ khi hai điều cùng đúng: số file ở level L+1 không đổi, và tổng đầu vào dưới 25 lần `max_file_size`, tức 50 MiB ([dòng 1400-1430](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1400-L1430)). Rồi nó đặt compact pointer của level bằng key lớn nhất của đầu vào ([dòng 1439-1444](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1439-L1444)).
4. Với compaction tự động, đầu vào chỉ có một file, không file nào chồng ở level kế, và phần chồng ở level sau nữa không quá 20 MiB, thì không gộp gì. File được chuyển xuống level kế bằng một `VersionEdit`, gọi là trivial move ([dòng 1498-1506](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1498-L1506), [`db/db_impl.cc` dòng 732-747](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L732-L747)). Compaction thủ công (`CompactRange`, `TEST_CompactRange`) không bao giờ trivial move. Nó luôn đọc và ghi lại file, kể cả khi đầu vào chỉ có một file ([`db/db_impl.cc` dòng 711](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L711), [732](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L732)).

Lab của mục này và mục 7.3 đọc các database mà chương trình đo write amplification ở mục 7.4 để lại. Code, lệnh chạy và số đo của chương trình đó nằm ở mục 7.4. Script dưới đây không chạy LevelDB. Nó đọc `LOG` và MANIFEST của database `rand`: 66052 `Put` key ngẫu nhiên 16 byte, value 1000 byte, options mặc định trừ `compression`. Trước mỗi dòng `Compacting`, script dựng lại số file, số MiB và điểm của L0 tới L2, rồi so trạng thái sau compaction với dòng `compacted to` mà LevelDB ghi. Kèm theo là chương trình in `leveldb.sstables` của một bản sao database, script đọc footer của vài file, và các dòng `Moved` của database `seq` 128 MiB ở mục 7.4.

<details>
<summary>Code (score.py)</summary>

```python
# Replays the rand run: LOG gives the order of flushes and compactions,
# `leveldbutil dump MANIFEST` gives the level of each flushed file and the
# files each compaction removed and added. Before each "Compacting" line it
# prints the size score of every level as VersionSet::Finalize computes it.
# Run: python3 -I score.py db_rand_66052_1/LOG man_rand_1.txt
import re
import sys

log_path, dump_path = sys.argv[1], sys.argv[2]

edits = []
for block in open(dump_path).read().split("--- offset ")[1:]:
    adds = [(int(l), int(n), (int(s), lo, hi)) for l, n, s, lo, hi in
            re.findall(r"AddFile: (\d+) (\d+) (\d+) '(\d+)' .*? '(\d+)'",
                       block)]
    rems = [(int(l), int(n)) for l, n in
            re.findall(r"RemoveFile: (\d+) (\d+)", block)]
    edits.append((adds, rems, "CompactPointer" in block))
flush_edit = {a[0][1]: a[0] for a, r, cp in edits if a and not r and not cp}
comp_edits = [(a, r) for a, r, cp in edits if cp]

files = [dict() for _ in range(7)]  # level -> {number: (size, lo, hi)}
mib = 1048576.0


def max_bytes(level):  # VersionSet MaxBytesForLevel
    return 10 * mib * 10 ** max(level - 1, 0)


def nbytes(level):
    return sum(f[0] for f in files[level].values())


def scores():
    return [len(files[0]) / 4.0] + [
        nbytes(l) / max_bytes(l) for l in range(1, 6)]


def apply(adds, rems):
    for l, n in rems:
        del files[l][n]
    for l, n, s in adds:
        files[l][n] = s


k = 0
for line in open(log_path):
    m = re.search(r"Level-0 table #(\d+): \d+ bytes OK", line)
    if m:
        l, n, s = flush_edit[int(m.group(1))]
        apply([(l, n, s)], [])
        continue
    m = re.search(r"(Compacting .*files)", line)
    if m:
        sc = scores()
        best = max(range(6), key=lambda l: (sc[l], -l))
        st = " ".join(f"L{l}={len(files[l])}f/{nbytes(l)/mib:.1f}"
                      f"MiB/{sc[l]:.2f}" for l in range(3))
        print(f"{m.group(1)}: {st} -> best L{best} score {sc[best]:.2f}")
        lvl = int(re.search(r"@(\d+) ", m.group(1)).group(1))
        if nbytes(lvl + 2) > 20 * mib:  # MaxGrandParentOverlapBytes
            acc = 0
            for n, (s, lo, hi) in sorted(files[lvl + 2].items(),
                                         key=lambda x: x[1][1]):
                acc += s
                print(f"    grandparent L{lvl + 2} #{n} {s} [{lo}..{hi}] "
                      f"cumulative {acc}")
            for l, n, (s, lo, hi) in comp_edits[k][0]:
                print(f"    output L{l} #{n} {s} [{lo}..{hi}]")
        continue
    m = re.search(r"(compacted to: files\[[ 0-9]+\])", line)
    if m:
        apply(*comp_edits[k])
        k += 1
        mine = " ".join(str(len(f)) for f in files)
        ok = m.group(1) == f"compacted to: files[ {mine} ]"
        print(f"  {m.group(1)} replay match: {ok}")
print(f"compaction edits replayed: {k} of {len(comp_edits)}")
```

</details>

<details>
<summary>Code (sst.cpp)</summary>

```cpp
// Prints leveldb.sstables of an existing database (a copy of the rand run of
// wa, so opening it does not change the original).
// options.compression = kNoCompression so file sizes do not depend on snappy.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     sst.cpp leveldb-1.23/build/libleveldb.a -o sst
//   rm -rf db_sst && cp -r db_rand_66052_1 db_sst && ./sst db_sst
#include <cstdio>
#include <string>

#include "leveldb/db.h"

int main(int, char** argv) {
  leveldb::Options opt;
  opt.compression = leveldb::kNoCompression;
  leveldb::DB* db;
  leveldb::Status s = leveldb::DB::Open(opt, argv[1], &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  std::string v;
  db->GetProperty("leveldb.sstables", &v);
  std::printf("%s", v.c_str());
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Code (footer.py)</summary>

```python
# Where do the data blocks of each table end? Reads the 48-byte footer
# (metaindex handle, index handle, magic) of every .ldb file given. With no
# filter policy the metaindex block follows the last data block, so
# metaindex offset = end of data blocks.
# Usage: python3 -I footer.py <table file> ...
import sys


def varint(b, i):
    r = shift = 0
    while True:
        c = b[i]
        i += 1
        r |= (c & 0x7F) << shift
        shift += 7
        if c < 0x80:
            return r, i


for path in sys.argv[1:]:
    b = open(path, "rb").read()
    f = b[-48:]
    assert int.from_bytes(f[40:], "little") == 0xDB4775248B80FB57
    mo, i = varint(f, 0)
    ms, i = varint(f, i)
    io, i = varint(f, i)
    isz, i = varint(f, i)
    print(f"{path.split('/')[-1]} size={len(b)} data_end={mo} "
          f"data_end-2MiB={mo - 2097152} metaindex={ms} index={isz} bytes")
```

</details>

<details>
<summary>Output</summary>

```bash
./leveldb-1.23/build/leveldbutil dump db_rand_66052_1/MANIFEST-000002 > man_rand_1.txt && python3 -I score.py db_rand_66052_1/LOG man_rand_1.txt
# -> Compacting 4@0 + 1@1 files: L0=4f/15.6MiB/1.00 L1=1f/3.9MiB/0.39 L2=1f/3.9MiB/0.04 -> best L0 score 1.00
# ->   compacted to: files[ 4 10 1 0 0 0 0 ] replay match: True
# -> Compacting 10@1 + 1@2 files: L0=4f/15.6MiB/1.00 L1=10f/19.5MiB/1.95 L2=1f/3.9MiB/0.04 -> best L1 score 1.95
# ->   compacted to: files[ 8 0 12 0 0 0 0 ] replay match: True
# -> Compacting 8@0 + 0@1 files: L0=8f/31.2MiB/2.00 L1=0f/0.0MiB/0.00 L2=12f/23.4MiB/0.23 -> best L0 score 2.00
# ->     grandparent L2 #34 2113711 [0000000000000004..0000000000005861] cumulative 2113711
# ->     grandparent L2 #37 2113695 [0000000000005862..0000000000011450] cumulative 4227406
# ->     grandparent L2 #40 2113692 [0000000000011451..0000000000016997] cumulative 6341098
# ->     grandparent L2 #41 2113695 [0000000000016998..0000000000022686] cumulative 8454793
# ->     grandparent L2 #44 2113702 [0000000000022688..0000000000028525] cumulative 10568495
# ->     grandparent L2 #47 2113725 [0000000000028533..0000000000034419] cumulative 12682220
# ->     grandparent L2 #48 2113689 [0000000000034423..0000000000039915] cumulative 14795909
# ->     grandparent L2 #49 2113678 [0000000000039916..0000000000045506] cumulative 16909587
# ->     grandparent L2 #50 2113704 [0000000000045508..0000000000051199] cumulative 19023291
# ->     grandparent L2 #51 2113697 [0000000000051200..0000000000056949] cumulative 21136988
# ->     grandparent L2 #52 2113720 [0000000000056950..0000000000062736] cumulative 23250708
# ->     grandparent L2 #53 1258028 [0000000000062737..0000000000066051] cumulative 24508736
# ->     output L1 #54 2113568 [0000000000000000..0000000000004181]
# ->     output L1 #55 2113576 [0000000000004182..0000000000008514]
# ->     output L1 #56 2113591 [0000000000008516..0000000000012814]
# ->     output L1 #57 2113564 [0000000000012817..0000000000017065]
# ->     output L1 #58 2113581 [0000000000017066..0000000000021348]
# ->     output L1 #59 2113578 [0000000000021352..0000000000025527]
# ->     output L1 #60 2113578 [0000000000025531..0000000000029719]
# ->     output L1 #61 2113565 [0000000000029720..0000000000033925]
# ->     output L1 #62 2113587 [0000000000033927..0000000000038355]
# ->     output L1 #63 2113600 [0000000000038356..0000000000042720]
# ->     output L1 #64 2113572 [0000000000042722..0000000000047033]
# ->     output L1 #65 2113593 [0000000000047036..0000000000051310]
# ->     output L1 #66 2113581 [0000000000051311..0000000000055620]
# ->     output L1 #67 671052 [0000000000055621..0000000000056948]
# ->     output L1 #68 2113583 [0000000000056954..0000000000061146]
# ->     output L1 #69 2113592 [0000000000061148..0000000000065370]
# ->     output L1 #70 301703 [0000000000065371..0000000000066049]
# ->   compacted to: files[ 0 17 12 0 0 0 0 ] replay match: True
# -> Compacting 1@1 + 1@2 files: L0=0f/0.0MiB/0.00 L1=17f/31.2MiB/3.12 L2=12f/23.4MiB/0.23 -> best L1 score 3.12
# ->   compacted to: files[ 0 16 12 0 0 0 0 ] replay match: True
# -> Compacting 1@1 + 1@2 files: L0=1f/3.9MiB/0.25 L1=16f/30.9MiB/3.09 L2=12f/23.7MiB/0.24 -> best L1 score 3.09
# ->   compacted to: files[ 3 15 13 0 0 0 0 ] replay match: True
# -> Compacting 1@1 + 2@2 files: L0=3f/10.1MiB/0.75 L1=15f/28.9MiB/2.89 L2=13f/25.7MiB/0.26 -> best L1 score 2.89
# ->   compacted to: files[ 3 14 14 0 0 0 0 ] replay match: True
# -> Compacting 1@1 + 2@2 files: L0=3f/10.1MiB/0.75 L1=14f/26.8MiB/2.68 L2=14f/27.7MiB/0.28 -> best L1 score 2.68
# ->   compacted to: files[ 3 13 15 0 0 0 0 ] replay match: True
# -> Compacting 1@1 + 2@2 files: L0=3f/10.1MiB/0.75 L1=13f/24.8MiB/2.48 L2=15f/29.7MiB/0.30 -> best L1 score 2.48
# ->   compacted to: files[ 3 12 16 0 0 0 0 ] replay match: True
# -> Compacting 1@1 + 1@2 files: L0=3f/10.1MiB/0.75 L1=12f/22.8MiB/2.28 L2=16f/31.7MiB/0.32 -> best L1 score 2.28
# ->   compacted to: files[ 3 11 17 0 0 0 0 ] replay match: True
# -> Compacting 1@1 + 2@2 files: L0=3f/10.1MiB/0.75 L1=11f/20.8MiB/2.08 L2=17f/33.7MiB/0.34 -> best L1 score 2.08
# ->   compacted to: files[ 3 10 18 0 0 0 0 ] replay match: True
# -> Compacting 1@1 + 2@2 files: L0=3f/10.1MiB/0.75 L1=10f/18.8MiB/1.88 L2=18f/35.8MiB/0.36 -> best L1 score 1.88
# ->   compacted to: files[ 3 9 19 0 0 0 0 ] replay match: True
# -> Compacting 1@1 + 1@2 files: L0=3f/10.1MiB/0.75 L1=9f/16.8MiB/1.68 L2=19f/37.8MiB/0.38 -> best L1 score 1.68
# ->   compacted to: files[ 3 8 20 0 0 0 0 ] replay match: True
# -> Compacting 1@1 + 2@2 files: L0=3f/10.1MiB/0.75 L1=8f/14.7MiB/1.47 L2=20f/39.8MiB/0.40 -> best L1 score 1.47
# ->   compacted to: files[ 3 7 21 0 0 0 0 ] replay match: True
# -> Compacting 1@1 + 2@2 files: L0=3f/10.1MiB/0.75 L1=7f/12.7MiB/1.27 L2=21f/41.8MiB/0.42 -> best L1 score 1.27
# ->   compacted to: files[ 3 6 22 0 0 0 0 ] replay match: True
# -> Compacting 1@1 + 2@2 files: L0=3f/10.1MiB/0.75 L1=6f/10.7MiB/1.07 L2=22f/43.8MiB/0.44 -> best L1 score 1.07
# ->   compacted to: files[ 3 5 23 0 0 0 0 ] replay match: True
# -> compaction edits replayed: 15 of 15
grep -o "Expanding.*" db_rand_66052_1/LOG
# -> Expanding@1 1+1 (2113812+4087018 bytes) to 10+1 (20424806+4087018 bytes)
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include sst.cpp leveldb-1.23/build/libleveldb.a -o sst
rm -rf db_sst && cp -r db_rand_66052_1 db_sst && ./sst db_sst
# -> --- level 0 ---
# ->  73:4086988['0000000000000003' @ 57207 : 1 .. '0000000000066047' @ 58200 : 1]
# ->  79:2418936['0000000000000036' @ 65594 : 1 .. '0000000000066048' @ 64862 : 1]
# ->  76:4087012['0000000000000046' @ 59827 : 1 .. '0000000000066045' @ 62934 : 1]
# -> --- level 1 ---
# ->  65:2113593['0000000000047036' @ 50904 : 1 .. '0000000000051310' @ 40824 : 1]
# ->  66:2113581['0000000000051311' @ 29634 : 1 .. '0000000000055620' @ 37372 : 1]
# ->  67:671052['0000000000055621' @ 48223 : 1 .. '0000000000056948' @ 33973 : 1]
# ->  68:2113583['0000000000056954' @ 54877 : 1 .. '0000000000061146' @ 26039 : 1]
# ->  69:2113592['0000000000061148' @ 53234 : 1 .. '0000000000065370' @ 42677 : 1]
# -> --- level 2 ---
# ->  74:2113420['0000000000000000' @ 35639 : 1 .. '0000000000002423' @ 41610 : 1]
# ->  80:2113412['0000000000002424' @ 39114 : 1 .. '0000000000004900' @ 12298 : 1]
# ->  81:2113417['0000000000004901' @ 5953 : 1 .. '0000000000007354' @ 30725 : 1]
# ->  83:2113428['0000000000007355' @ 50515 : 1 .. '0000000000009813' @ 30126 : 1]
# ->  84:2113403['0000000000009814' @ 54059 : 1 .. '0000000000012204' @ 26863 : 1]
# ->  86:2113406['0000000000012205' @ 40384 : 1 .. '0000000000014632' @ 18952 : 1]
# ->  87:2113421['0000000000014633' @ 10288 : 1 .. '0000000000017031' @ 45925 : 1]
# ->  89:2113408['0000000000017032' @ 16937 : 1 .. '0000000000019473' @ 22957 : 1]
# ->  91:2113411['0000000000019474' @ 17027 : 1 .. '0000000000021898' @ 4428 : 1]
# ->  92:2113419['0000000000021899' @ 2558 : 1 .. '0000000000024332' @ 3749 : 1]
# ->  94:2113411['0000000000024334' @ 29897 : 1 .. '0000000000026806' @ 39418 : 1]
# ->  95:2113412['0000000000026807' @ 33339 : 1 .. '0000000000029253' @ 29808 : 1]
# ->  97:2113413['0000000000029254' @ 6372 : 1 .. '0000000000031695' @ 37950 : 1]
# ->  99:2113414['0000000000031697' @ 29671 : 1 .. '0000000000034122' @ 49310 : 1]
# ->  100:2113413['0000000000034123' @ 33994 : 1 .. '0000000000036582' @ 53288 : 1]
# ->  102:2113413['0000000000036583' @ 47805 : 1 .. '0000000000039039' @ 3426 : 1]
# ->  103:2113420['0000000000039040' @ 25687 : 1 .. '0000000000041479' @ 2506 : 1]
# ->  105:2113412['0000000000041480' @ 23643 : 1 .. '0000000000043931' @ 2344 : 1]
# ->  106:2113415['0000000000043932' @ 29330 : 1 .. '0000000000046391' @ 32439 : 1]
# ->  107:2113637['0000000000046392' @ 32161 : 1 .. '0000000000051199' @ 21942 : 1]
# ->  51:2113697['0000000000051200' @ 20492 : 1 .. '0000000000056949' @ 12794 : 1]
# ->  52:2113720['0000000000056950' @ 4438 : 1 .. '0000000000062736' @ 22106 : 1]
# ->  71:1559558['0000000000062737' @ 15045 : 1 .. '0000000000066051' @ 3604 : 1]
# -> --- level 3 ---
# -> --- level 4 ---
# -> --- level 5 ---
# -> --- level 6 ---
python3 -I footer.py db_sst/000065.ldb db_sst/000066.ldb db_sst/000067.ldb db_sst/000074.ldb db_sst/000079.ldb
# -> 000065.ldb size=2113593 data_end=2098711 data_end-2MiB=1559 metaindex=8 index=14816 bytes
# -> 000066.ldb size=2113581 data_end=2098699 data_end-2MiB=1547 metaindex=8 index=14816 bytes
# -> 000067.ldb size=671052 data_end=666286 data_end-2MiB=-1430866 metaindex=8 index=4700 bytes
# -> 000074.ldb size=2113420 data_end=2098538 data_end-2MiB=1386 metaindex=8 index=14816 bytes
# -> 000079.ldb size=2418936 data_end=2402014 data_end-2MiB=304862 metaindex=8 index=16856 bytes
grep -o "Moved.*\|Level-0 table #71: .*" db_seq_132104_1/LOG
# -> Moved #5 to level-3 4084196 bytes OK: files[ 0 0 25 1 0 0 0 ]
# -> Moved #7 to level-3 4084638 bytes OK: files[ 0 0 25 2 0 0 0 ]
# -> Moved #9 to level-3 4084639 bytes OK: files[ 0 0 25 3 0 0 0 ]
# -> Moved #11 to level-3 4084638 bytes OK: files[ 0 0 25 4 0 0 0 ]
# -> Moved #13 to level-3 4084638 bytes OK: files[ 0 0 25 5 0 0 0 ]
# -> Moved #15 to level-3 4084196 bytes OK: files[ 0 0 25 6 0 0 0 ]
# -> Moved #17 to level-3 4084638 bytes OK: files[ 0 0 25 7 0 0 0 ]
# -> Moved #19 to level-3 4084639 bytes OK: files[ 0 0 25 8 0 0 0 ]
# -> Level-0 table #71: started
# -> Level-0 table #71: 750043 bytes OK
```

</details>

- Trước compaction đầu tiên: flush 1 vào L2, flush 2 vào L1, từ flush 3 vào L0, theo quy tắc ở mục 4.2. Dòng đầu cho đúng trạng thái đó: L0 4 file, L1 1 file, L2 1 file.
- `Compacting 4@0 + 1@1`: L0 vừa đủ 4 file, điểm 1.00. Key ngẫu nhiên nên file L0 nào cũng chồng nhau, và cả 4 file vào đầu vào. Trong lúc compaction chạy, 4 flush mới vào L0 (`compacted to: files[ 4 10 1 ...]`).
- `Compacting 10@1 + 1@2`: L0 có điểm 1.00 nhưng L1 có 1.95, nên L1 được chọn. Dòng `Expanding@1 1+1 ... to 10+1` là bước 3: L1 lấy thêm 9 file vì vẫn chỉ chồng 1 file L2, và tổng 24511824 byte dưới 52428800.
- `Compacting 8@0 + 0@1`: L0 lên 8 file, điểm 2.00, vì flush vẫn chen vào giữa compaction trước (mục 2.2). L1 vừa rỗng nên không có file ở level kế. Có 8 file đầu vào nên đây không phải trivial move.
- 12 compaction `1@1 + k@2` sau đó lấy lần lượt từng file L1 theo compact pointer. Điểm L1 giảm dần từ 3.12 xuống 1.07. Sau lần cuối, L1 còn 5 file, 9125401 byte, điểm 0.87. L0 có điểm 0.75. Không level nào từ 1, nên compaction dừng.
- `replay match: True` ở cả 15 compaction: trạng thái dựng từ MANIFEST khớp số file mà `LOG` báo.
- Database `seq` có 8 dòng `Moved #N to level-3`. Key tăng dần nên mỗi lần L2 vượt 100 MiB, file L2 được chọn không chồng file nào ở L3, và nó được chuyển xuống mà không đọc hay ghi byte nào. Database `rand` không có trivial move nào: compaction L0 luôn có từ 4 file, và file L1 nào cũng chồng L2.

Các phép tính ở trên:

```bash
python3 - <<'EOF'
print(20424806 + 4087018, 25 * 2 * 2**20)
l1 = [2113593, 2113581, 671052, 2113583, 2113592]
print(sum(l1), round(sum(l1) / 2**20, 2), round(sum(l1) / (10 * 2**20), 2))
EOF
# -> 24511824 52428800
# -> 9125401 8.7 0.87
```

Cùng script chạy trên `LOG` và MANIFEST của cả 5 lần chạy `rand`:

<details>
<summary>Code</summary>

```bash
# score_all.sh: score.py on all 5 rand runs, the number of matches and the
# L0 count at each pick. Run: bash score_all.sh
for i in 1 2 3 4 5; do
  ./leveldb-1.23/build/leveldbutil dump db_rand_66052_$i/MANIFEST-000002 \
    > man_rand_$i.txt
  python3 -I score.py db_rand_66052_$i/LOG man_rand_$i.txt > score_$i.txt
  echo "run $i: $(grep -c "match: True" score_$i.txt) matches," \
    "L0 at picks: $(grep -o "^Compacting.*L0=[0-9]*" score_$i.txt |
    sed 's/.*L0=//' | tr '\n' ' ')"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash score_all.sh
# -> run 1: 15 matches, L0 at picks: 4 4 8 0 1 3 3 3 3 3 3 3 3 3 3 
# -> run 2: 15 matches, L0 at picks: 4 5 8 0 2 3 3 3 3 3 3 3 3 3 3 
# -> run 3: 15 matches, L0 at picks: 4 4 8 0 2 3 3 3 3 3 3 3 3 3 3 
# -> run 4: 15 matches, L0 at picks: 4 4 8 0 1 3 3 3 3 3 3 3 3 3 3 
# -> run 5: 15 matches, L0 at picks: 4 4 8 0 1 3 3 3 3 3 3 3 3 3 3 
```

</details>

Cả 5 lần có cùng 15 compaction. Chỉ số file L0 lúc chọn compaction thứ hai và thứ năm khác nhau, tuỳ một flush xong trước hay sau lúc chọn. L1 vẫn có điểm cao nhất, nên lựa chọn không đổi.

### 7.2. Bỏ bản cũ và bản xoá

`DoCompactionWork` duyệt đầu vào theo thứ tự internal key: mỗi user key đi từ bản mới tới bản cũ. Nó lấy `smallest_snapshot` là sequence của snapshot cũ nhất, không có snapshot thì là `LastSequence()` ([`db/db_impl.cc` dòng 904-908](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L904-L908)). Một entry bị bỏ theo một trong hai quy tắc ([dòng 961-975](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L961-L975)):

- (A) Bản liền trước của cùng user key, tức bản mới hơn, có sequence không quá `smallest_snapshot`. Mọi lần đọc, kể cả ở snapshot cũ nhất, đều gặp bản mới hơn đó trước, nên không ai đọc được entry này.
- (B) Entry là bản xoá, sequence không quá `smallest_snapshot`, và không level nào từ L+2 trở xuống có file chứa user key này (`IsBaseLevelForKey`, [`db/version_set.cc` dòng 1516-1535](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1516-L1535)). Level L+1 không cần xét, vì các file chồng dải ở đó đã nằm trong đầu vào.

Comment ở [dòng 967-973](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L967-L973) giải thích (B) bằng ba ý. Level sâu hơn không còn dữ liệu của key. Dữ liệu ở level nông hơn có sequence lớn hơn. Các bản cũ hơn nằm trong chính compaction này sẽ bị (A) bỏ ở các bước sau.

Chương trình dưới đây ghi `k=v1`, lấy snapshot, ghi `k=v2`, rồi compact theo hai cách. Phần 1 gọi `CompactRange(nullptr, nullptr)`. Phần 2 gọi `TEST_CompactRange` trên đúng level đang chứa file. Mỗi phần chạy một lần có snapshot và một lần không. Sau mỗi bước, chương trình in mọi entry nội bộ, các file và các dòng mới của `LOG`.

<details>
<summary>Code</summary>

```cpp
// A snapshot keeps an old version alive through compaction.
// Part 1 runs the sequence Put k=v1, GetSnapshot, Put k=v2,
// CompactRange(nullptr, nullptr) as is, with and without a snapshot.
// Part 2 makes a real compaction see both versions (DBImpl::TEST_CompactRange
// on the level that holds the file), with and without a snapshot, then
// releases the snapshot and compacts again.
// After each step it prints every internal entry of the database
// (DBImpl::TEST_NewInternalIterator), the files (leveldb.sstables) and the
// new db/LOG lines about flushes and compactions (date and thread id cut).
// options.compression = kNoCompression so file sizes do not depend on snappy.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include snap.cpp leveldb-1.23/build/libleveldb.a
//     -o snap
//   rm -rf db1 db2 db3 db4 && ./snap
// (-fno-rtti: libleveldb.a is built without RTTI, CMakeLists.txt:75-76)
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>

#include "db/db_impl.h"
#include "db/dbformat.h"
#include "db/snapshot.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

// Env that knows when every scheduled background job has returned.
class idle_env : public leveldb::EnvWrapper {
 public:
  idle_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  struct job {
    idle_env* env;
    void (*fn)(void*);
    void* arg;
  };
  void Schedule(void (*fn)(void*), void* arg) override {
    {
      std::lock_guard<std::mutex> l(mu_);
      pending_++;
    }
    target()->Schedule(&run, new job{this, fn, arg});
  }
  void wait_idle() {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait(l, [this] { return pending_ == 0; });
  }

 private:
  static void run(void* p) {
    job* j = static_cast<job*>(p);
    j->fn(j->arg);
    {
      std::lock_guard<std::mutex> l(j->env->mu_);
      j->env->pending_--;
    }
    j->env->cv_.notify_all();
    delete j;
  }
  std::mutex mu_;
  std::condition_variable cv_;
  int pending_ = 0;
};

struct box {
  idle_env* env;
  leveldb::DB* db;
  std::string dir;
  long log_off = 0;
};

leveldb::DBImpl* impl(box& b) { return static_cast<leveldb::DBImpl*>(b.db); }

void dump(box& b, const char* step) {
  b.env->wait_idle();
  std::printf("%s\n", step);
  leveldb::Iterator* it = impl(b)->TEST_NewInternalIterator();
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    leveldb::ParsedInternalKey k("", 0, leveldb::kTypeValue);
    leveldb::ParseInternalKey(it->key(), &k);
    std::printf("  entry '%s' @ %llu : %s = %s\n",
                k.user_key.ToString().c_str(),
                (unsigned long long)k.sequence,
                k.type == leveldb::kTypeValue ? "value" : "deletion",
                it->value().ToString().c_str());
  }
  delete it;
  std::string s;
  b.db->GetProperty("leveldb.sstables", &s);
  std::istringstream in(s);
  std::string line, level;
  while (std::getline(in, line)) {
    if (line.rfind("--- level ", 0) == 0) {
      level = line.substr(10, line.size() - 14);
    } else {
      std::printf("  sst L%s%s\n", level.c_str(), line.c_str());
    }
  }
  std::ifstream log(b.dir + "/LOG");
  log.seekg(b.log_off);
  while (std::getline(log, line)) {
    size_t p = line.find(' ');
    p = line.find(' ', p + 1);
    std::string msg = line.substr(p + 1);
    if (msg.find("Delete type") == std::string::npos &&
        msg.find("Recovering") == std::string::npos &&
        msg.find("Creating DB") == std::string::npos) {
      std::printf("  LOG %s\n", msg.c_str());
    }
  }
  log.clear();
  log.seekg(0, std::ios::end);
  b.log_off = log.tellg();
}

box open_db(idle_env* env, const std::string& dir) {
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  opt.env = env;
  box b{env, nullptr, dir};
  leveldb::Status s = leveldb::DB::Open(opt, dir, &b.db);
  if (!s.ok()) std::printf("open: %s\n", s.ToString().c_str());
  return b;
}

void put(box& b, const char* v) { b.db->Put(leveldb::WriteOptions(), "k", v); }

int main() {
  idle_env env;

  std::printf("== part 1a: with snapshot, CompactRange only (db1)\n");
  box b1 = open_db(&env, "db1");
  put(b1, "v1");
  const leveldb::Snapshot* s1 = b1.db->GetSnapshot();
  std::printf("snapshot sequence = %llu\n",
              (unsigned long long)static_cast<const leveldb::SnapshotImpl*>(
                  s1)->sequence_number());
  put(b1, "v2");
  b1.db->CompactRange(nullptr, nullptr);
  dump(b1, "after CompactRange");
  b1.db->ReleaseSnapshot(s1);
  b1.db->CompactRange(nullptr, nullptr);
  dump(b1, "after ReleaseSnapshot + CompactRange");
  delete b1.db;

  std::printf("== part 1b: no snapshot, CompactRange only (db2)\n");
  box b2 = open_db(&env, "db2");
  put(b2, "v1");
  put(b2, "v2");
  b2.db->CompactRange(nullptr, nullptr);
  dump(b2, "after CompactRange");
  delete b2.db;

  std::printf("== part 2a: with snapshot, real compaction (db3)\n");
  box b3 = open_db(&env, "db3");
  put(b3, "v1");
  const leveldb::Snapshot* s3 = b3.db->GetSnapshot();
  put(b3, "v2");
  impl(b3)->TEST_CompactMemTable();
  dump(b3, "after TEST_CompactMemTable");
  impl(b3)->TEST_CompactRange(2, nullptr, nullptr);
  dump(b3, "after TEST_CompactRange(2) with snapshot");
  b3.db->ReleaseSnapshot(s3);
  impl(b3)->TEST_CompactRange(3, nullptr, nullptr);
  dump(b3, "after ReleaseSnapshot + TEST_CompactRange(3)");
  delete b3.db;

  std::printf("== part 2b: no snapshot, real compaction (db4)\n");
  box b4 = open_db(&env, "db4");
  put(b4, "v1");
  put(b4, "v2");
  impl(b4)->TEST_CompactMemTable();
  dump(b4, "after TEST_CompactMemTable");
  impl(b4)->TEST_CompactRange(2, nullptr, nullptr);
  dump(b4, "after TEST_CompactRange(2) without snapshot");
  delete b4.db;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include snap.cpp leveldb-1.23/build/libleveldb.a -o snap
rm -rf db1 db2 db3 db4 && ./snap
# -> == part 1a: with snapshot, CompactRange only (db1)
# -> snapshot sequence = 1
# -> after CompactRange
# ->   entry 'k' @ 2 : value = v2
# ->   entry 'k' @ 1 : value = v1
# ->   sst L2 5:127['k' @ 2 : 1 .. 'k' @ 1 : 1]
# ->   LOG Level-0 table #5: started
# ->   LOG Level-0 table #5: 127 bytes OK
# ->   LOG Manual compaction at level-0 from (begin) .. (end); will stop at (end)
# -> after ReleaseSnapshot + CompactRange
# ->   entry 'k' @ 2 : value = v2
# ->   entry 'k' @ 1 : value = v1
# ->   sst L2 5:127['k' @ 2 : 1 .. 'k' @ 1 : 1]
# ->   LOG Level-0 table #7: started
# ->   LOG Level-0 table #7: 0 bytes OK
# ->   LOG Manual compaction at level-0 from (begin) .. (end); will stop at (end)
# ->   LOG Manual compaction at level-1 from (begin) .. (end); will stop at (end)
# -> == part 1b: no snapshot, CompactRange only (db2)
# -> after CompactRange
# ->   entry 'k' @ 2 : value = v2
# ->   entry 'k' @ 1 : value = v1
# ->   sst L2 5:127['k' @ 2 : 1 .. 'k' @ 1 : 1]
# ->   LOG Level-0 table #5: started
# ->   LOG Level-0 table #5: 127 bytes OK
# ->   LOG Manual compaction at level-0 from (begin) .. (end); will stop at (end)
# -> == part 2a: with snapshot, real compaction (db3)
# -> after TEST_CompactMemTable
# ->   entry 'k' @ 2 : value = v2
# ->   entry 'k' @ 1 : value = v1
# ->   sst L2 5:127['k' @ 2 : 1 .. 'k' @ 1 : 1]
# ->   LOG Level-0 table #5: started
# ->   LOG Level-0 table #5: 127 bytes OK
# -> after TEST_CompactRange(2) with snapshot
# ->   entry 'k' @ 2 : value = v2
# ->   entry 'k' @ 1 : value = v1
# ->   sst L3 6:127['k' @ 2 : 1 .. 'k' @ 1 : 1]
# ->   LOG Manual compaction at level-2 from (begin) .. (end); will stop at 'k' @ 1 : 1
# ->   LOG Compacting 1@2 + 0@3 files
# ->   LOG Generated table #6@2: 2 keys, 127 bytes
# ->   LOG Compacted 1@2 + 0@3 files => 127 bytes
# ->   LOG compacted to: files[ 0 0 0 1 0 0 0 ]
# ->   LOG Manual compaction at level-2 from 'k' @ 1 : 1 .. (end); will stop at (end)
# -> after ReleaseSnapshot + TEST_CompactRange(3)
# ->   entry 'k' @ 2 : value = v2
# ->   sst L4 7:115['k' @ 2 : 1 .. 'k' @ 2 : 1]
# ->   LOG Manual compaction at level-3 from (begin) .. (end); will stop at 'k' @ 1 : 1
# ->   LOG Compacting 1@3 + 0@4 files
# ->   LOG Generated table #7@3: 1 keys, 115 bytes
# ->   LOG Compacted 1@3 + 0@4 files => 115 bytes
# ->   LOG compacted to: files[ 0 0 0 0 1 0 0 ]
# ->   LOG Manual compaction at level-3 from 'k' @ 1 : 1 .. (end); will stop at (end)
# -> == part 2b: no snapshot, real compaction (db4)
# -> after TEST_CompactMemTable
# ->   entry 'k' @ 2 : value = v2
# ->   entry 'k' @ 1 : value = v1
# ->   sst L2 5:127['k' @ 2 : 1 .. 'k' @ 1 : 1]
# ->   LOG Level-0 table #5: started
# ->   LOG Level-0 table #5: 127 bytes OK
# -> after TEST_CompactRange(2) without snapshot
# ->   entry 'k' @ 2 : value = v2
# ->   sst L3 6:115['k' @ 2 : 1 .. 'k' @ 2 : 1]
# ->   LOG Manual compaction at level-2 from (begin) .. (end); will stop at 'k' @ 1 : 1
# ->   LOG Compacting 1@2 + 0@3 files
# ->   LOG Generated table #6@2: 1 keys, 115 bytes
# ->   LOG Compacted 1@2 + 0@3 files => 115 bytes
# ->   LOG compacted to: files[ 0 0 0 1 0 0 0 ]
# ->   LOG Manual compaction at level-2 from 'k' @ 1 : 1 .. (end); will stop at (end)
```

</details>

- Phần 1: flush ghi cả hai bản vào một file ở L2, vì database rỗng (mục 4.2). `CompactRange` tìm level sâu nhất có file trong dải **trước** khi flush memtable, rồi compaction từng level từ L0 tới ngay trên level đó ([`db/db_impl.cc` dòng 582-597](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L582-L597)). Không level nào từ L1 trở xuống có file thì giá trị đó là 1, và chỉ L0 được xét. Lần gọi đầu của phần 1a và lần gọi ở `db2` rơi vào ca này: mọi dữ liệu còn trong memtable, nên chỉ có dòng `Manual compaction at level-0`. Lần gọi sau `ReleaseSnapshot` thấy file ở L2, nên chạy cả L0 và L1, đều rỗng. File L2 không bị viết lại, nên cả hai bản còn, kể cả ở `db2` không có snapshot.
- Lần gọi sau `ReleaseSnapshot` còn flush một memtable rỗng: `Level-0 table #7: 0 bytes OK`, nhưng không có table `#7` nào (mục 4.1). Việc chuyển memtable lấy số 6 cho log mới, và flush lấy số 7 cho table. Mỗi lần `CompactRange` vì vậy tốn hai số file, kể cả khi memtable rỗng.
- Mỗi level có ít nhất một dòng `Manual compaction`. `TEST_CompactRange` lặp tới khi một vòng không chọn được file nào trong dải ([dòng 622-631](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L622-L631)). Vòng đó ghi dòng kết thúc bằng `will stop at (end)` ([dòng 714-724](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L714-L724)). Level rỗng chỉ có vòng đó. Level có file thì có thêm vòng trước, ghi `will stop at` key lớn nhất của đầu vào, như ở phần 2.
- Phần 2a, snapshot ở sequence 1: `TEST_CompactRange(2)` là compaction thủ công, nên file một mình vẫn được đọc và ghi lại thành `#6` ở L3 (`Compacting 1@2 + 0@3 files`, mục 7.1). Cả hai bản được giữ. Với `v1 @ 1`, bản liền trước có sequence 2, mà 2 lớn hơn 1, nên (A) không bỏ.
- Sau `ReleaseSnapshot`, `smallest_snapshot` thành 2. Compaction kế tiếp bỏ `v1`, và file còn 115 byte thay vì 127.
- Phần 2b, không có snapshot: ngay compaction đầu tiên đã bỏ `v1`. Việc này chỉ xảy ra vì compaction thủ công luôn ghi lại file. Đầu vào một file, L3 và L4 rỗng, đủ điều kiện trivial move nếu là compaction tự động (mục 7.1).

> **`CompactRange(nullptr, nullptr)` không gộp các file của level sâu nhất với nhau.** Hàm chỉ chạy compaction cho các level nằm trên level sâu nhất có file, tính lúc gọi, trước khi flush memtable ([dòng 583-596](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L583-L596)). Bản cũ nằm chung một file ở level đó, như `v1` ở phần 1, vẫn còn sau `CompactRange`.

Chương trình dưới đây kiểm quy tắc (B). Ở ca a, value cũ `k=v1` nằm ở L2, bản xoá ở L1, và L3 tới L6 rỗng. Ở ca b, value cũ nằm ở L3. Cả hai ca đều compact L1 xuống L2, rồi ca b compact tiếp L2 xuống L3. Chương trình in level thật của từng file và mọi entry trong file sau mỗi bước.

<details>
<summary>Code</summary>

```cpp
// When does compaction drop a deletion marker (tombstone)?
// DoCompactionWork drops a tombstone only if Compaction::IsBaseLevelForKey
// says no level deeper than level+1 has a file whose range holds the key.
// Case a: value of k in L2, tombstone in L1, compaction L1 -> L2.
// Case b: value of k in L3, a file [a .. z] in L2, tombstone in L1,
// compaction L1 -> L2, then L2 -> L3.
// Flushes use DBImpl::TEST_CompactMemTable and land where
// PickLevelForMemTableOutput puts them; the program prints the real level
// and the entries of every table file after each step, plus the db/LOG
// lines about flushes and compactions (date and thread id cut).
// options.compression = kNoCompression so file sizes do not depend on snappy.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include tomb.cpp leveldb-1.23/build/libleveldb.a
//     -o tomb
//   rm -rf db5 db6 && ./tomb
// (-fno-rtti: libleveldb.a is built without RTTI, CMakeLists.txt:75-76)
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>

#include "db/db_impl.h"
#include "db/dbformat.h"
#include "db/filename.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/table.h"

// Env that knows when every scheduled background job has returned.
class idle_env : public leveldb::EnvWrapper {
 public:
  idle_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  struct job {
    idle_env* env;
    void (*fn)(void*);
    void* arg;
  };
  void Schedule(void (*fn)(void*), void* arg) override {
    {
      std::lock_guard<std::mutex> l(mu_);
      pending_++;
    }
    target()->Schedule(&run, new job{this, fn, arg});
  }
  void wait_idle() {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait(l, [this] { return pending_ == 0; });
  }

 private:
  static void run(void* p) {
    job* j = static_cast<job*>(p);
    j->fn(j->arg);
    {
      std::lock_guard<std::mutex> l(j->env->mu_);
      j->env->pending_--;
    }
    j->env->cv_.notify_all();
    delete j;
  }
  std::mutex mu_;
  std::condition_variable cv_;
  int pending_ = 0;
};

struct box {
  idle_env* env;
  leveldb::DB* db;
  std::string dir;
  long log_off = 0;
};

leveldb::DBImpl* impl(box& b) { return static_cast<leveldb::DBImpl*>(b.db); }

std::string entry(const leveldb::Slice& ikey) {
  leveldb::ParsedInternalKey k("", 0, leveldb::kTypeValue);
  leveldb::ParseInternalKey(ikey, &k);
  return "'" + k.user_key.ToString() + "'@" + std::to_string(k.sequence) +
         (k.type == leveldb::kTypeValue ? ":value" : ":deletion");
}

// Every entry of one table file, read with the public Table API.
std::string table_entries(box& b, unsigned long number, unsigned long size) {
  leveldb::RandomAccessFile* f;
  b.env->NewRandomAccessFile(leveldb::TableFileName(b.dir, number), &f);
  leveldb::Options opt;
  leveldb::Table* t;
  leveldb::Status s = leveldb::Table::Open(opt, f, size, &t);
  std::string out;
  if (!s.ok()) return s.ToString();
  leveldb::Iterator* it = t->NewIterator(leveldb::ReadOptions());
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    out += " " + entry(it->key());
  }
  delete it;
  delete t;
  delete f;
  return out;
}

void show(box& b, const char* step) {
  b.env->wait_idle();
  std::printf("%s\n", step);
  std::string s;
  b.db->GetProperty("leveldb.sstables", &s);
  std::istringstream in(s);
  std::string line;
  int level = -1;
  while (std::getline(in, line)) {
    if (line.rfind("--- level ", 0) == 0) {
      level = std::stoi(line.substr(10));
      continue;
    }
    unsigned long number, size;
    std::sscanf(line.c_str(), " %lu:%lu[", &number, &size);
    std::printf("  L%d #%lu %lu bytes:%s\n", level, number, size,
                table_entries(b, number, size).c_str());
  }
  std::string all;
  leveldb::Iterator* it = impl(b)->TEST_NewInternalIterator();
  for (it->SeekToFirst(); it->Valid(); it->Next()) all += " " + entry(it->key());
  delete it;
  std::printf("  all internal entries:%s\n", all.empty() ? " (none)" : all.c_str());
  std::ifstream log(b.dir + "/LOG");
  log.seekg(b.log_off);
  while (std::getline(log, line)) {
    size_t p = line.find(' ');
    p = line.find(' ', p + 1);
    std::string msg = line.substr(p + 1);
    if (msg.find("Delete type") == std::string::npos &&
        msg.find("Creating DB") == std::string::npos &&
        msg.find("started") == std::string::npos) {
      std::printf("  LOG %s\n", msg.c_str());
    }
  }
  log.clear();
  log.seekg(0, std::ios::end);
  b.log_off = log.tellg();
}

box open_db(idle_env* env, const std::string& dir) {
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  opt.env = env;
  box b{env, nullptr, dir};
  leveldb::Status s = leveldb::DB::Open(opt, dir, &b.db);
  if (!s.ok()) std::printf("open: %s\n", s.ToString().c_str());
  return b;
}

int main() {
  idle_env env;
  leveldb::WriteOptions w;

  std::printf("== case a: tombstone reaches the base level of k (db5)\n");
  box a = open_db(&env, "db5");
  a.db->Put(w, "k", "v1");
  impl(a)->TEST_CompactMemTable();
  show(a, "a1: Put k=v1, flush");
  a.db->Delete(w, "k");
  impl(a)->TEST_CompactMemTable();
  show(a, "a2: Delete k, flush");
  impl(a)->TEST_CompactRange(1, nullptr, nullptr);
  show(a, "a3: TEST_CompactRange(1)");
  delete a.db;

  std::printf("== case b: an older k sits below level+1 (db6)\n");
  box b = open_db(&env, "db6");
  b.db->Put(w, "k", "v1");
  impl(b)->TEST_CompactMemTable();
  show(b, "b1: Put k=v1, flush");
  impl(b)->TEST_CompactRange(2, nullptr, nullptr);
  show(b, "b2: TEST_CompactRange(2)");
  b.db->Put(w, "a", "x");
  b.db->Put(w, "z", "x");
  impl(b)->TEST_CompactMemTable();
  show(b, "b3: Put a, Put z, flush");
  b.db->Delete(w, "k");
  impl(b)->TEST_CompactMemTable();
  show(b, "b4: Delete k, flush");
  impl(b)->TEST_CompactRange(1, nullptr, nullptr);
  show(b, "b5: TEST_CompactRange(1)");
  impl(b)->TEST_CompactRange(2, nullptr, nullptr);
  show(b, "b6: TEST_CompactRange(2)");
  delete b.db;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include tomb.cpp leveldb-1.23/build/libleveldb.a -o tomb
rm -rf db5 db6 && ./tomb
# -> == case a: tombstone reaches the base level of k (db5)
# -> a1: Put k=v1, flush
# ->   L2 #5 115 bytes: 'k'@1:value
# ->   all internal entries: 'k'@1:value
# ->   LOG Level-0 table #5: 115 bytes OK
# -> a2: Delete k, flush
# ->   L1 #7 113 bytes: 'k'@2:deletion
# ->   L2 #5 115 bytes: 'k'@1:value
# ->   all internal entries: 'k'@2:deletion 'k'@1:value
# ->   LOG Level-0 table #7: 113 bytes OK
# -> a3: TEST_CompactRange(1)
# ->   all internal entries: (none)
# ->   LOG Manual compaction at level-1 from (begin) .. (end); will stop at 'k' @ 2 : 0
# ->   LOG Compacting 1@1 + 1@2 files
# ->   LOG Compacted 1@1 + 1@2 files => 0 bytes
# ->   LOG compacted to: files[ 0 0 0 0 0 0 0 ]
# ->   LOG Manual compaction at level-1 from 'k' @ 2 : 0 .. (end); will stop at (end)
# -> == case b: an older k sits below level+1 (db6)
# -> b1: Put k=v1, flush
# ->   L2 #5 115 bytes: 'k'@1:value
# ->   all internal entries: 'k'@1:value
# ->   LOG Level-0 table #5: 115 bytes OK
# -> b2: TEST_CompactRange(2)
# ->   L3 #6 115 bytes: 'k'@1:value
# ->   all internal entries: 'k'@1:value
# ->   LOG Manual compaction at level-2 from (begin) .. (end); will stop at 'k' @ 1 : 1
# ->   LOG Compacting 1@2 + 0@3 files
# ->   LOG Generated table #6@2: 1 keys, 115 bytes
# ->   LOG Compacted 1@2 + 0@3 files => 115 bytes
# ->   LOG compacted to: files[ 0 0 0 1 0 0 0 ]
# ->   LOG Manual compaction at level-2 from 'k' @ 1 : 1 .. (end); will stop at (end)
# -> b3: Put a, Put z, flush
# ->   L2 #8 127 bytes: 'a'@2:value 'z'@3:value
# ->   L3 #6 115 bytes: 'k'@1:value
# ->   all internal entries: 'a'@2:value 'k'@1:value 'z'@3:value
# ->   LOG Level-0 table #8: 127 bytes OK
# -> b4: Delete k, flush
# ->   L1 #10 113 bytes: 'k'@4:deletion
# ->   L2 #8 127 bytes: 'a'@2:value 'z'@3:value
# ->   L3 #6 115 bytes: 'k'@1:value
# ->   all internal entries: 'a'@2:value 'k'@4:deletion 'k'@1:value 'z'@3:value
# ->   LOG Level-0 table #10: 113 bytes OK
# -> b5: TEST_CompactRange(1)
# ->   L2 #11 139 bytes: 'a'@2:value 'k'@4:deletion 'z'@3:value
# ->   L3 #6 115 bytes: 'k'@1:value
# ->   all internal entries: 'a'@2:value 'k'@4:deletion 'k'@1:value 'z'@3:value
# ->   LOG Manual compaction at level-1 from (begin) .. (end); will stop at 'k' @ 4 : 0
# ->   LOG Compacting 1@1 + 1@2 files
# ->   LOG Generated table #11@1: 3 keys, 139 bytes
# ->   LOG Compacted 1@1 + 1@2 files => 139 bytes
# ->   LOG compacted to: files[ 0 0 1 1 0 0 0 ]
# ->   LOG Manual compaction at level-1 from 'k' @ 4 : 0 .. (end); will stop at (end)
# -> b6: TEST_CompactRange(2)
# ->   L3 #12 127 bytes: 'a'@2:value 'z'@3:value
# ->   all internal entries: 'a'@2:value 'z'@3:value
# ->   LOG Manual compaction at level-2 from (begin) .. (end); will stop at 'z' @ 3 : 1
# ->   LOG Compacting 1@2 + 1@3 files
# ->   LOG Generated table #12@2: 2 keys, 127 bytes
# ->   LOG Compacted 1@2 + 1@3 files => 127 bytes
# ->   LOG compacted to: files[ 0 0 0 1 0 0 0 ]
# ->   LOG Manual compaction at level-2 from 'z' @ 3 : 1 .. (end); will stop at (end)
```

</details>

- a3: L3 tới L6 rỗng, nên (B) bỏ bản xoá `'k'@2`. Value `'k'@1` ngay sau đó bị (A) bỏ. Không còn entry nào, nên không có file output (`=> 0 bytes`).
- b5: L3 có file chứa `k`, nên bản xoá được giữ và ghi xuống L2 cùng `a` và `z`. Bỏ nó ở bước này thì `Get(k)` sẽ đi xuống L3 và đọc lại `v1`.
- b6: compaction L2 xuống L3 có cả bản xoá lẫn `v1` trong đầu vào, và L4 tới L6 rỗng, nên cả hai bị bỏ.

### 7.3. Cắt file output

Compaction đóng file output đang ghi và mở file mới trong hai trường hợp:

- Theo cỡ: `FileSize()` từ `max_file_size` = 2 MiB trở lên ([`db/db_impl.cc` dòng 1003-1010](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1003-L1010)). `FileSize()` chỉ tăng khi một data block khoảng 4 KiB được ghi ra, nên phần data vượt 2 MiB chưa tới một block. Sau đó `Finish` ghi thêm metaindex block, index block và footer.
- Theo grandparent: `ShouldStopBefore` cộng cỡ của mọi file ở level L+2 mà key đầu vào đã vượt qua. Tổng vượt 10 lần `max_file_size`, tức 20 MiB, thì file bị đóng trước key hiện tại và tổng về 0 ([`db/version_set.cc` dòng 1537-1559](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1537-L1559), [`db/db_impl.cc` dòng 936-942](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L936-L942)). Tổng không về 0 khi file bị đóng theo cỡ.

Quy tắc grandparent giới hạn phần chồng của một file với level L+2. Comment của `IsTrivialMove` nói lý do cho trường hợp move: file chồng nhiều dữ liệu ở grandparent sẽ cần một lần gộp rất đắt về sau ([`db/version_set.cc` dòng 1500-1502](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1500-L1502)).

Output của script ở mục 7.1 cho thấy cả hai trường hợp trong compaction `8@0 + 0@1`:

- Output `#54` tới `#66` dài 2113xxx byte, bị cắt theo cỡ. Script đọc footer cho thấy phần data của `#65`, `#66`, `#74` vượt 2 MiB 1559, 1547 và 1386 byte. Cỡ file `#65` là phần data, cộng metaindex block 8 byte với trailer 5 byte, index block 14816 byte với trailer 5 byte, và footer 48 byte.
- Output `#67` chỉ 671052 byte. Sau khi key đầu vào vượt file L2 `#51`, tổng cộng dồn là 21136988 byte, vượt 20971520, nên `#67` bị đóng. Tổng này tính từ đầu compaction, qua cả 13 file đã bị cắt theo cỡ. File `#64` (71602 byte) ở mục 5.1 cũng bị cắt theo quy tắc này. Bằng chứng ở đó là suy luận từ MANIFEST, không có tổng cộng dồn.
- Output `#70` là phần còn lại khi hết đầu vào. File L0 như `#79` (2418936 byte) không bị cắt, vì flush ghi cả memtable vào một file.

Các phép tính ở trên:

```bash
python3 -c 'print(10 * 2 * 2**20, 2098711 + 8 + 5 + 14816 + 5 + 48)'
# -> 20971520 2113593
```

### 7.4. Khuếch đại đo được

Chương trình dưới đây ghi 66052 `Put`, key 16 byte và value 1000 byte, tổng 64 MiB, với options mặc định trừ `compression`. Nó bọc `Env` để đếm byte mọi lần `Append` theo loại file, flush memtable cuối, chờ compaction dừng, rồi chia cho số byte người dùng. Cấu hình `rand` ghi key theo một hoán vị ngẫu nhiên, `seq` ghi key tăng dần, cùng các value. Cấu hình thứ ba là `seq` với gấp đôi dữ liệu. Script chạy lặp chạy mỗi cấu hình 5 lần, process ghim trên hai CPU logic của một P-core (`taskset -c 8,9`), rồi gọi script tóm tắt tính median và min-max của mỗi cấu hình.

<details>
<summary>Code (wa.cpp)</summary>

```cpp
// Write amplification of LevelDB 1.23 with default options.
// Writes n entries (16-byte key, 1000-byte random value, fixed seeds) in
// random or ascending key order, counts every byte Append()ed to .log, .ldb
// and MANIFEST files through an EnvWrapper, flushes the last memtable, waits
// until background compaction stops (leveldb.stats unchanged for 2 s), then
// prints the counters, leveldb.stats, files per level and counts from db/LOG.
// options.compression = kNoCompression so file sizes do not depend on snappy.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include wa.cpp leveldb-1.23/build/libleveldb.a
//     -o wa
//   rm -rf db && taskset -c 8,9 ./wa rand db
// (-fno-rtti: libleveldb.a is built without RTTI, CMakeLists.txt:75-76)
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

enum kind { k_log, k_ldb, k_manifest, k_other, k_count };
const char* kind_name[k_count] = {".log", ".ldb", "MANIFEST", "other"};

kind kind_of(const std::string& f) {
  auto ends = [&](const char* s) {
    size_t n = std::strlen(s);
    return f.size() >= n && f.compare(f.size() - n, n, s) == 0;
  };
  if (ends(".log")) return k_log;
  if (ends(".ldb")) return k_ldb;
  if (f.find("MANIFEST-") != std::string::npos) return k_manifest;
  return k_other;
}

class count_file : public leveldb::WritableFile {
 public:
  count_file(leveldb::WritableFile* f, std::atomic<uint64_t>* n)
      : f_(f), n_(n) {}
  ~count_file() override { delete f_; }
  leveldb::Status Append(const leveldb::Slice& d) override {
    *n_ += d.size();
    return f_->Append(d);
  }
  leveldb::Status Close() override { return f_->Close(); }
  leveldb::Status Flush() override { return f_->Flush(); }
  leveldb::Status Sync() override { return f_->Sync(); }

 private:
  leveldb::WritableFile* f_;
  std::atomic<uint64_t>* n_;
};

// Counts appended bytes per file kind and background jobs still running.
class count_env : public leveldb::EnvWrapper {
 public:
  count_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  std::atomic<uint64_t> bytes[k_count] = {};
  std::atomic<uint64_t> files[k_count] = {};
  std::atomic<int> pending{0};

  leveldb::Status NewWritableFile(const std::string& f,
                                  leveldb::WritableFile** r) override {
    leveldb::Status s = target()->NewWritableFile(f, r);
    if (s.ok()) {
      kind k = kind_of(f);
      files[k]++;
      *r = new count_file(*r, &bytes[k]);
    }
    return s;
  }
  struct job {
    count_env* env;
    void (*fn)(void*);
    void* arg;
  };
  void Schedule(void (*fn)(void*), void* arg) override {
    pending++;
    target()->Schedule(&run, new job{this, fn, arg});
  }

 private:
  static void run(void* p) {
    job* j = static_cast<job*>(p);
    j->fn(j->arg);
    j->env->pending--;
    delete j;
  }
};

std::string stats(leveldb::DB* db) {
  std::string s;
  db->GetProperty("leveldb.stats", &s);
  return s;
}

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: wa rand|seq dbdir [n]\n");
    return 1;
  }
  bool rnd = std::strcmp(argv[1], "rand") == 0;
  std::string dir = argv[2];
  int n = argc > 3 ? std::atoi(argv[3]) : 66052;
  const int key_len = 16, val_len = 1000;

  std::vector<int> order(n);
  for (int i = 0; i < n; i++) order[i] = i;
  if (rnd) std::shuffle(order.begin(), order.end(), std::mt19937_64(7));

  count_env env;
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  opt.env = &env;
  leveldb::DB* db;
  leveldb::Status s = leveldb::DB::Open(opt, dir, &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }

  std::mt19937_64 rng(42);
  std::string val(val_len, '\0');
  char key[key_len + 1];
  uint64_t user = 0;
  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < n; i++) {
    for (int j = 0; j < val_len; j += 8) {
      uint64_t r = rng();
      std::memcpy(&val[j], &r, std::min(8, val_len - j));
    }
    std::snprintf(key, sizeof(key), "%016d", order[i]);
    s = db->Put(leveldb::WriteOptions(), leveldb::Slice(key, key_len), val);
    if (!s.ok()) {
      std::printf("put: %s\n", s.ToString().c_str());
      return 1;
    }
    user += key_len + val_len;
  }
  auto t1 = std::chrono::steady_clock::now();
  // Flush the last memtable so every user byte reached a table once.
  static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();

  // Idle = leveldb.stats unchanged for 2 s (polled every 100 ms).
  std::string last = stats(db);
  auto same_since = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - same_since <
         std::chrono::seconds(2)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::string cur = stats(db);
    if (cur != last) {
      last = cur;
      same_since = std::chrono::steady_clock::now();
    }
  }
  auto t2 = std::chrono::steady_clock::now();

  std::printf("order=%s entries=%d key=%d value=%d\n", argv[1], n, key_len,
              val_len);
  std::printf("put_sec=%.2f idle_after_sec=%.2f bg_jobs_running=%d\n",
              std::chrono::duration<double>(t1 - t0).count(),
              std::chrono::duration<double>(t2 - t1).count() - 2.0,
              env.pending.load());
  std::printf("user_bytes=%llu\n", (unsigned long long)user);
  for (int k = 0; k < k_count; k++) {
    std::printf("append %-8s files=%llu bytes=%llu\n", kind_name[k],
                (unsigned long long)env.files[k].load(),
                (unsigned long long)env.bytes[k].load());
  }
  std::printf("%s", last.c_str());
  for (int l = 0; l < 7; l++) {
    std::string v;
    db->GetProperty("leveldb.num-files-at-level" + std::to_string(l), &v);
    std::printf("files_at_level%d=%s\n", l, v.c_str());
  }
  delete db;

  // Count LOG lines and add up table bytes that LOG reports.
  std::ifstream in(dir + "/LOG");
  std::string line;
  int moved = 0, compacted = 0, flushes = 0;
  unsigned long long flush_bytes = 0, gen_bytes = 0;
  while (std::getline(in, line)) {
    size_t p;
    unsigned long long a, b, c;
    if (line.find("Moved #") != std::string::npos) moved++;
    if (line.find(" Compacted ") != std::string::npos) compacted++;
    if ((p = line.find("Level-0 table #")) != std::string::npos &&
        std::sscanf(line.c_str() + p, "Level-0 table #%llu: %llu bytes", &a,
                    &b) == 2) {
      flushes++;
      flush_bytes += b;
    }
    if ((p = line.find("Generated table #")) != std::string::npos &&
        std::sscanf(line.c_str() + p, "Generated table #%llu@%*d: %llu keys, "
                    "%llu bytes", &a, &b, &c) == 3) {
      gen_bytes += c;
    }
  }
  std::printf("log_moved=%d log_compacted=%d log_flushes=%d\n", moved,
              compacted, flushes);
  std::printf("log_flush_bytes=%llu log_generated_bytes=%llu sum=%llu\n",
              flush_bytes, gen_bytes, flush_bytes + gen_bytes);
  return 0;
}
```

</details>

<details>
<summary>Code (run_wa.sh)</summary>

```bash
#!/bin/bash
# run_wa.sh: five runs per configuration, writer and compaction thread on
# CPU 8,9, then sum_wa.py over all runs. Run: bash run_wa.sh
set -e
for cfg in "rand 66052" "seq 66052" "seq 132104"; do
  set -- $cfg
  tag=$1_$2
  echo "loadavg before $tag: $(cut -d" " -f1-3 /proc/loadavg)"
  for i in 1 2 3 4 5; do
    rm -rf db_${tag}_$i
    taskset -c 8,9 ./wa $1 db_${tag}_$i $2 > out_${tag}_$i.txt
  done
done
python3 -I sum_wa.py out_rand_66052_*.txt out_seq_66052_*.txt \
  out_seq_132104_*.txt
```

</details>

<details>
<summary>Code (sum_wa.py)</summary>

```python
# Write amplification per run, then median and min-max per configuration.
# Usage: python3 -I sum_wa.py <out files>, as run_wa.sh does at the end.
import re
import statistics
import sys

rows = {}
for path in sys.argv[1:]:
    t = open(path).read()
    tag = path[len("out_"):path.rindex("_")]
    num = lambda k: int(re.search(k + r"=(\d+)", t).group(1))
    app = {m[0]: int(m[1]) for m in
           re.findall(r"append (\S+)\s+files=\d+ bytes=(\d+)", t)}
    user = num("user_bytes")
    ldb, log, man = app[".ldb"], app[".log"], app["MANIFEST"]
    # leveldb.stats rows: level files size time read write (MiB)
    write_mib = sum(int(m) for m in re.findall(
        r"^\s*\d+\s+\d+\s+\d+\s+\d+\s+\d+\s+(\d+)$", t, re.M))
    r = dict(wa_ldb=ldb / user, wa_all=(log + ldb + man) / user,
             moved=num("log_moved"), compacted=num("log_compacted"),
             ldb_mib=ldb / 2**20, stats_write=write_mib,
             log_sum_ok=num("sum") == ldb)
    rows.setdefault(tag, []).append(r)
    print(f"{path}: wa_ldb={r['wa_ldb']:.3f} wa_all={r['wa_all']:.3f} "
          f"moved={r['moved']} compacted={r['compacted']} "
          f"ldb={r['ldb_mib']:.1f}MiB stats_write_sum={write_mib}MiB "
          f"log_bytes==ldb_bytes:{r['log_sum_ok']}")
for tag, rs in rows.items():
    for k in ("wa_ldb", "wa_all", "moved", "compacted"):
        v = [r[k] for r in rs]
        print(f"{tag} n={len(v)} {k}: median={statistics.median(v):.3f} "
              f"min={min(v):.3f} max={max(v):.3f}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include wa.cpp leveldb-1.23/build/libleveldb.a -o wa
bash run_wa.sh
# -> loadavg before rand_66052: 3.69 3.51 4.23
# -> loadavg before seq_66052: 4.13 3.62 4.26
# -> loadavg before seq_132104: 4.10 3.64 4.25
# -> out_rand_66052_1.txt: wa_ldb=3.135 wa_all=4.158 moved=0 compacted=15 ldb=200.6MiB stats_write_sum=201MiB log_bytes==ldb_bytes:True
# -> out_rand_66052_2.txt: wa_ldb=3.135 wa_all=4.158 moved=0 compacted=15 ldb=200.6MiB stats_write_sum=201MiB log_bytes==ldb_bytes:True
# -> out_rand_66052_3.txt: wa_ldb=3.135 wa_all=4.158 moved=0 compacted=15 ldb=200.6MiB stats_write_sum=201MiB log_bytes==ldb_bytes:True
# -> out_rand_66052_4.txt: wa_ldb=3.135 wa_all=4.158 moved=0 compacted=15 ldb=200.6MiB stats_write_sum=201MiB log_bytes==ldb_bytes:True
# -> out_rand_66052_5.txt: wa_ldb=3.135 wa_all=4.158 moved=0 compacted=15 ldb=200.6MiB stats_write_sum=201MiB log_bytes==ldb_bytes:True
# -> out_seq_66052_1.txt: wa_ldb=1.010 wa_all=2.033 moved=0 compacted=0 ldb=64.6MiB stats_write_sum=65MiB log_bytes==ldb_bytes:True
# -> out_seq_66052_2.txt: wa_ldb=1.010 wa_all=2.033 moved=0 compacted=0 ldb=64.6MiB stats_write_sum=65MiB log_bytes==ldb_bytes:True
# -> out_seq_66052_3.txt: wa_ldb=1.010 wa_all=2.033 moved=0 compacted=0 ldb=64.6MiB stats_write_sum=65MiB log_bytes==ldb_bytes:True
# -> out_seq_66052_4.txt: wa_ldb=1.010 wa_all=2.033 moved=0 compacted=0 ldb=64.6MiB stats_write_sum=65MiB log_bytes==ldb_bytes:True
# -> out_seq_66052_5.txt: wa_ldb=1.010 wa_all=2.033 moved=0 compacted=0 ldb=64.6MiB stats_write_sum=65MiB log_bytes==ldb_bytes:True
# -> out_seq_132104_1.txt: wa_ldb=1.010 wa_all=2.033 moved=8 compacted=0 ldb=129.3MiB stats_write_sum=129MiB log_bytes==ldb_bytes:True
# -> out_seq_132104_2.txt: wa_ldb=1.010 wa_all=2.033 moved=8 compacted=0 ldb=129.3MiB stats_write_sum=129MiB log_bytes==ldb_bytes:True
# -> out_seq_132104_3.txt: wa_ldb=1.010 wa_all=2.033 moved=8 compacted=0 ldb=129.3MiB stats_write_sum=129MiB log_bytes==ldb_bytes:True
# -> out_seq_132104_4.txt: wa_ldb=1.010 wa_all=2.033 moved=8 compacted=0 ldb=129.3MiB stats_write_sum=129MiB log_bytes==ldb_bytes:True
# -> out_seq_132104_5.txt: wa_ldb=1.010 wa_all=2.033 moved=8 compacted=0 ldb=129.3MiB stats_write_sum=129MiB log_bytes==ldb_bytes:True
# -> rand_66052 n=5 wa_ldb: median=3.135 min=3.135 max=3.135
# -> rand_66052 n=5 wa_all: median=4.158 min=4.158 max=4.158
# -> rand_66052 n=5 moved: median=0.000 min=0.000 max=0.000
# -> rand_66052 n=5 compacted: median=15.000 min=15.000 max=15.000
# -> seq_66052 n=5 wa_ldb: median=1.010 min=1.010 max=1.010
# -> seq_66052 n=5 wa_all: median=2.033 min=2.033 max=2.033
# -> seq_66052 n=5 moved: median=0.000 min=0.000 max=0.000
# -> seq_66052 n=5 compacted: median=0.000 min=0.000 max=0.000
# -> seq_132104 n=5 wa_ldb: median=1.010 min=1.010 max=1.010
# -> seq_132104 n=5 wa_all: median=2.033 min=2.033 max=2.033
# -> seq_132104 n=5 moved: median=8.000 min=8.000 max=8.000
# -> seq_132104 n=5 compacted: median=0.000 min=0.000 max=0.000
cat out_rand_66052_1.txt
# -> order=rand entries=66052 key=16 value=1000
# -> put_sec=0.61 idle_after_sec=0.31 bg_jobs_running=0
# -> user_bytes=67108832
# -> append .log     files=18 bytes=68642658
# -> append .ldb     files=87 bytes=210384458
# -> append MANIFEST files=2 bytes=6159
# -> append other    files=2 bytes=32
# ->                                Compactions
# -> Level  Files Size(MB) Time(sec) Read(MB) Write(MB)
# -> --------------------------------------------------
# ->   0        3       10         0        0        57
# ->   1        5        9         0       51        55
# ->   2       23       46         0       85        89
# -> files_at_level0=3
# -> files_at_level1=5
# -> files_at_level2=23
# -> files_at_level3=0
# -> files_at_level4=0
# -> files_at_level5=0
# -> files_at_level6=0
# -> log_moved=0 log_compacted=15 log_flushes=17
# -> log_flush_bytes=67810856 log_generated_bytes=142573602 sum=210384458
cat out_seq_66052_1.txt
# -> order=seq entries=66052 key=16 value=1000
# -> put_sec=0.35 idle_after_sec=0.01 bg_jobs_running=0
# -> user_bytes=67108832
# -> append .log     files=18 bytes=68642658
# -> append .ldb     files=17 bytes=67769652
# -> append MANIFEST files=2 bytes=1346
# -> append other    files=2 bytes=32
# ->                                Compactions
# -> Level  Files Size(MB) Time(sec) Read(MB) Write(MB)
# -> --------------------------------------------------
# ->   2       17       65         0        0        65
# -> files_at_level0=0
# -> files_at_level1=0
# -> files_at_level2=17
# -> files_at_level3=0
# -> files_at_level4=0
# -> files_at_level5=0
# -> files_at_level6=0
# -> log_moved=0 log_compacted=0 log_flushes=17
# -> log_flush_bytes=67769652 log_generated_bytes=0 sum=67769652
cat out_seq_132104_1.txt
# -> order=seq entries=132104 key=16 value=1000
# -> put_sec=0.73 idle_after_sec=0.02 bg_jobs_running=0
# -> user_bytes=134217664
# -> append .log     files=35 bytes=137285323
# -> append .ldb     files=34 bytes=135540007
# -> append MANIFEST files=2 bytes=3435
# -> append other    files=2 bytes=32
# ->                                Compactions
# -> Level  Files Size(MB) Time(sec) Read(MB) Write(MB)
# -> --------------------------------------------------
# ->   2       26       98         0        0       129
# ->   3        8       31         0        0         0
# -> files_at_level0=0
# -> files_at_level1=0
# -> files_at_level2=26
# -> files_at_level3=8
# -> files_at_level4=0
# -> files_at_level5=0
# -> files_at_level6=0
# -> log_moved=8 log_compacted=0 log_flushes=34
# -> log_flush_bytes=135540007 log_generated_bytes=0 sum=135540007
```

</details>

<div align="center">

| Cấu hình | Byte `.ldb` / byte người dùng | Tính cả `.log` và MANIFEST | Compaction | Trivial move |
|:---|---:|---:|---:|---:|
| `rand`, 64 MiB | 3.135 | 4.158 | 15 | 0 |
| `seq`, 64 MiB | 1.010 | 2.033 | 0 | 0 |
| `seq`, 128 MiB | 1.010 | 2.033 | 0 | 8 |

</div>

Năm lần chạy của mỗi cấu hình cho cùng số byte, nên trung vị, min và max trùng nhau.

- `rand`: 17 flush ghi 67810856 byte, bằng 1.010 lần dữ liệu. 15 compaction ghi thêm 142573602 byte, bằng 2.125 lần. Cột Write(MB) của `leveldb.stats` cộng lại $57 + 55 + 89 = 201$ MiB. Con số này lệch 0.4 MiB so với 200.6 MiB đếm được, vì mỗi dòng đã được làm tròn.
- `.log` thêm 1.023 lần ở mọi cấu hình. Mỗi `Put` là một record log, gồm header 7 byte ([storage.md mục 5.2](../storage/storage.md#52-ghi-log-và-chèn-memtable)) và batch 1032 byte ([storage.md mục 5.1](../storage/storage.md#51-writebatch)). Batch gồm header 12 byte, 1 byte type, key 16 byte với 1 byte độ dài đứng trước, và value 1000 byte với 2 byte độ dài đứng trước ([storage.md mục 4.1](../storage/storage.md#41-fixed-width-và-varint)). Tỉ lệ $(7 + 1032) / (16 + 1000)$ cũng làm tròn ra 1.023.
- `seq`: mọi flush vào thẳng L2 (mục 4.2) và không có compaction nào. Với 128 MiB, L2 vượt 100 MiB thì có trivial move xuống L3, không ghi thêm byte nào.

> **Key ghi theo thứ tự tăng dần gần như không có write amplification.** Mỗi byte vào file table gần đúng một lần (1.010), so với 3.135 khi key ngẫu nhiên. File flush không chồng file nào nên đi thẳng xuống L2. L2 đầy thì file chỉ được chuyển xuống level dưới, không bị đọc và ghi lại (mục 7.1).

Chương trình thứ hai đo space amplification. Nó ghi đè cùng 10000 key 8 lượt, mỗi lượt theo một hoán vị ngẫu nhiên mới, value 1000 byte. Dữ liệu còn sống là 10160000 byte. Khi compaction nền đã dừng, chương trình cộng cỡ các file `.ldb` và `.log`, đếm entry nội bộ, rồi gọi `CompactRange(nullptr, nullptr)` và đo lại. Script chạy lặp chạy chương trình 20 lần, ghim như trên, rồi tính median và min-max của từng tỉ lệ.

<details>
<summary>Code (space.cpp)</summary>

```cpp
// Space amplification of LevelDB 1.23 with default options.
// Overwrites the same 10000 keys (16-byte key, 1000-byte random value)
// 8 times, each pass in a new random order (fixed seeds). After background
// compaction stops (leveldb.stats unchanged for 2 s) it adds up the sizes of
// the .ldb and .log files on disk and compares them with the live data (one
// newest version per key), then runs CompactRange(nullptr, nullptr) and
// measures again. It also counts the internal entries (all versions) seen
// by DBImpl::TEST_NewInternalIterator.
// options.compression = kNoCompression so file sizes do not depend on snappy.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti
//     -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include
//     -I leveldb-1.23/build/include space.cpp leveldb-1.23/build/libleveldb.a
//     -o space
//   rm -rf db && taskset -c 8,9 ./space db
// (-fno-rtti: libleveldb.a is built without RTTI, CMakeLists.txt:75-76)
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/iterator.h"

// Counts background jobs that are scheduled and not yet finished.
class job_env : public leveldb::EnvWrapper {
 public:
  job_env() : leveldb::EnvWrapper(leveldb::Env::Default()) {}
  std::atomic<int> pending{0};
  struct job {
    job_env* env;
    void (*fn)(void*);
    void* arg;
  };
  void Schedule(void (*fn)(void*), void* arg) override {
    pending++;
    target()->Schedule(&run, new job{this, fn, arg});
  }

 private:
  static void run(void* p) {
    job* j = static_cast<job*>(p);
    j->fn(j->arg);
    j->env->pending--;
    delete j;
  }
};

std::string prop(leveldb::DB* db, const std::string& name) {
  std::string s;
  db->GetProperty(name, &s);
  return s;
}

void wait_stats_idle(leveldb::DB* db) {
  std::string last = prop(db, "leveldb.stats");
  auto same_since = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - same_since <
         std::chrono::seconds(2)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::string cur = prop(db, "leveldb.stats");
    if (cur != last) {
      last = cur;
      same_since = std::chrono::steady_clock::now();
    }
  }
}

void measure(const char* tag, leveldb::DB* db, job_env* env,
             const std::string& dir, uint64_t live) {
  std::vector<std::string> names;
  env->GetChildren(dir, &names);
  uint64_t ldb = 0, log = 0;
  int nldb = 0, nlog = 0;
  for (auto& n : names) {
    uint64_t sz = 0;
    if (n.size() > 4 && n.compare(n.size() - 4, 4, ".ldb") == 0) {
      env->GetFileSize(dir + "/" + n, &sz);
      ldb += sz;
      nldb++;
    } else if (n.size() > 4 && n.compare(n.size() - 4, 4, ".log") == 0) {
      env->GetFileSize(dir + "/" + n, &sz);
      log += sz;
      nlog++;
    }
  }
  leveldb::Iterator* it =
      static_cast<leveldb::DBImpl*>(db)->TEST_NewInternalIterator();
  uint64_t entries = 0;
  for (it->SeekToFirst(); it->Valid(); it->Next()) entries++;
  delete it;
  std::printf("[%s] bg_jobs_running=%d\n", tag, env->pending.load());
  std::printf("[%s] ldb_files=%d ldb_bytes=%llu log_files=%d log_bytes=%llu\n",
              tag, nldb, (unsigned long long)ldb, nlog,
              (unsigned long long)log);
  std::printf("[%s] internal_entries=%llu live_keys=10000\n", tag,
              (unsigned long long)entries);
  std::printf("[%s] (ldb+log)/live=%.3f ldb/live=%.3f\n", tag,
              double(ldb + log) / live, double(ldb) / live);
  std::printf("[%s] files_per_level=", tag);
  for (int l = 0; l < 7; l++) {
    std::printf("%s%s", l ? "," : "",
                prop(db, "leveldb.num-files-at-level" + std::to_string(l))
                    .c_str());
  }
  std::printf("\n");
}

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: space dbdir\n");
    return 1;
  }
  std::string dir = argv[1];
  const int nkeys = 10000, passes = 8, key_len = 16, val_len = 1000;
  job_env env;
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  opt.env = &env;
  leveldb::DB* db;
  leveldb::Status s = leveldb::DB::Open(opt, dir, &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  std::mt19937_64 rng(42);
  std::string val(val_len, '\0');
  char key[key_len + 1];
  std::vector<int> order(nkeys);
  for (int p = 0; p < passes; p++) {
    for (int i = 0; i < nkeys; i++) order[i] = i;
    std::shuffle(order.begin(), order.end(), std::mt19937_64(100 + p));
    for (int i = 0; i < nkeys; i++) {
      for (int j = 0; j < val_len; j += 8) {
        uint64_t r = rng();
        std::memcpy(&val[j], &r, std::min(8, val_len - j));
      }
      std::snprintf(key, sizeof(key), "%016d", order[i]);
      s = db->Put(leveldb::WriteOptions(), leveldb::Slice(key, key_len), val);
      if (!s.ok()) {
        std::printf("put: %s\n", s.ToString().c_str());
        return 1;
      }
    }
  }
  uint64_t live = uint64_t(nkeys) * (key_len + val_len);
  std::printf("written_bytes=%llu live_bytes=%llu\n",
              (unsigned long long)live * passes, (unsigned long long)live);
  wait_stats_idle(db);
  measure("idle", db, &env, dir, live);
  std::printf("%s", prop(db, "leveldb.stats").c_str());
  db->CompactRange(nullptr, nullptr);
  while (env.pending.load() != 0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  measure("after CompactRange", db, &env, dir, live);
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Code (run_space.sh)</summary>

```bash
#!/bin/bash
# run_space.sh: twenty runs of space on CPU 8,9, then median and min-max of
# each ratio and how many runs gave each idle state. Run: bash run_space.sh
set -e
echo "loadavg before space: $(cut -d" " -f1-3 /proc/loadavg)"
for i in $(seq 1 20); do
  rm -rf dbsp_$i
  taskset -c 8,9 ./space dbsp_$i > space_$i.txt
done
python3 -I - $(for i in $(seq 1 20); do echo space_$i.txt; done) <<'PY'
import re
import collections
import statistics
import sys

fields = [("idle", "(ldb+log)/live"), ("idle", "ldb/live"),
          ("idle", "internal_entries"),
          ("after CompactRange", "(ldb+log)/live"),
          ("after CompactRange", "internal_entries")]
vals = {f: [] for f in fields}
states = collections.Counter()
for path in sys.argv[1:]:
    t = open(path).read()
    for tag, name in fields:
        lines = " ".join(l for l in t.splitlines()
                         if l.startswith(f"[{tag}]"))
        v = re.search(r"(?:^| )" + re.escape(name) + r"=([\d.]+)", lines)
        vals[(tag, name)].append(float(v.group(1)))
    states[re.search(r"\[idle\] files_per_level=(\S+)", t).group(1)] += 1
    print(path, " ".join(f"{tag}:{name}={vals[(tag, name)][-1]:g}"
                         for tag, name in fields))
for (tag, name), v in vals.items():
    print(f"[{tag}] {name}: n={len(v)} median={statistics.median(v):g} "
          f"min={min(v):g} max={max(v):g}")
for st, c in sorted(states.items()):
    print(f"[idle] files_per_level={st}: {c} runs")
PY
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include space.cpp leveldb-1.23/build/libleveldb.a -o space
bash run_space.sh
# -> loadavg before space: 2.84 3.62 4.06
# -> space_1.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_2.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_3.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_4.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_5.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_6.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_7.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_8.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_9.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_10.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_11.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_12.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_13.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_14.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_15.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_16.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_17.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_18.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_19.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> space_20.txt idle:(ldb+log)/live=2.255 idle:ldb/live=2.216 idle:internal_entries=22323 after CompactRange:(ldb+log)/live=1.01 after CompactRange:internal_entries=10000
# -> [idle] (ldb+log)/live: n=20 median=2.255 min=2.255 max=2.255
# -> [idle] ldb/live: n=20 median=2.216 min=2.216 max=2.216
# -> [idle] internal_entries: n=20 median=22323 min=22323 max=22323
# -> [after CompactRange] (ldb+log)/live: n=20 median=1.01 min=1.01 max=1.01
# -> [after CompactRange] internal_entries: n=20 median=10000 min=10000 max=10000
# -> [idle] files_per_level=2,5,1,0,0,0,0: 20 runs
cat space_1.txt
# -> written_bytes=81280000 live_bytes=10160000
# -> [idle] bg_jobs_running=0
# -> [idle] ldb_files=8 ldb_bytes=22513458 log_files=1 log_bytes=394904
# -> [idle] internal_entries=22323 live_keys=10000
# -> [idle] (ldb+log)/live=2.255 ldb/live=2.216
# -> [idle] files_per_level=2,5,1,0,0,0,0
# ->                                Compactions
# -> Level  Files Size(MB) Time(sec) Read(MB) Write(MB)
# -> --------------------------------------------------
# ->   0        2        8         0        0        70
# ->   1        5       10         0       96        43
# ->   2        1        4         0        0         4
# -> [after CompactRange] bg_jobs_running=0
# -> [after CompactRange] ldb_files=5 ldb_bytes=10258250 log_files=1 log_bytes=0
# -> [after CompactRange] internal_entries=10000 live_keys=10000
# -> [after CompactRange] (ldb+log)/live=1.010 ldb/live=1.010
# -> [after CompactRange] files_per_level=0,0,5,0,0,0,0
md5sum $(for i in $(seq 1 20); do echo space_$i.txt; done) | cut -c1-32 | sort | uniq -c
# ->      20 8e234f30c2d91567c438865fb363c217
grep -o "Level-0 table #[0-9]*: [0-9]* bytes\|Compacting.*\|compacted to.*" dbsp_1/LOG | tail -14
# -> Level-0 table #44: 4085047 bytes
# -> Level-0 table #47: 4084907 bytes
# -> Level-0 table #50: 4085067 bytes
# -> Level-0 table #52: 4084470 bytes
# -> compacted to: files[ 4 5 1 0 0 0 0 ]
# -> Compacting 4@0 + 5@1 files
# -> Level-0 table #57: 4085080 bytes
# -> Level-0 table #60: 4085062 bytes
# -> compacted to: files[ 2 5 1 0 0 0 0 ]
# -> Level-0 table #65: 390171 bytes
# -> Compacting 3@0 + 5@1 files
# -> compacted to: files[ 0 5 1 0 0 0 0 ]
# -> Compacting 5@1 + 1@2 files
# -> compacted to: files[ 0 0 5 0 0 0 0 ]
```

</details>

Script dưới đây dựng lại số file, số byte và điểm mỗi level từ MANIFEST, dừng ngay trước file do `CompactRange` flush:

<details>
<summary>Code</summary>

```python
# Files and bytes per level just before CompactRange: replays the
# `leveldbutil dump` of MANIFEST and stops at the edit that adds the table
# flushed by CompactRange (file number given as argv[2]).
# Run: python3 -I levels.py mansp_1.txt 65
import re
import sys

files = [dict() for _ in range(7)]
for b in open(sys.argv[1]).read().split("--- offset ")[1:]:
    adds = re.findall(r"AddFile: (\d+) (\d+) (\d+) ", b)
    if any(int(n) == int(sys.argv[2]) for l, n, s in adds):
        break
    for l, n in re.findall(r"RemoveFile: (\d+) (\d+)", b):
        del files[int(l)][int(n)]
    for l, n, s in adds:
        files[int(l)][int(n)] = int(s)
limit = [None, 10485760, 104857600]
for l in range(3):
    n, sz = len(files[l]), sum(files[l].values())
    score = n / 4 if l == 0 else sz / limit[l]
    print(f"L{l} files={n} bytes={sz} score={score:.3f}")
```

</details>

<details>
<summary>Output</summary>

```bash
./leveldb-1.23/build/leveldbutil dump dbsp_1/MANIFEST-000002 > mansp_1.txt && python3 -I levels.py mansp_1.txt 65
# -> L0 files=2 bytes=8170142 score=0.500
# -> L1 files=5 bytes=10258250 score=0.978
# -> L2 files=1 bytes=4085066 score=0.039
```

</details>

- Lúc dừng, file trên đĩa chiếm 2.255 lần dữ liệu còn sống. Có 22323 entry cho 10000 key, tức 12323 bản cũ. Sau `CompactRange`, con số là 1.010 và đúng 10000 entry.
- Bản cũ nằm yên vì không level nào có điểm từ 1: L0 có 2 file (0.500), L1 có điểm 0.978, L2 có 0.039. Chương trình không đọc, nên cũng không có seek compaction.
- 20 lần cho cùng một kết quả: md5 của 20 file output trùng nhau. Khối `grep` cuối của Output là đoạn cuối `LOG` của lần 1. Compaction L0 cuối cùng trước lúc dừng được chọn khi L0 có 4 file (`Compacting 4@0 + 5@1`). Trong lúc nó chạy, hai flush nữa vào L0, nên L0 dừng ở 2 file. Các dòng từ `Level-0 table #65` trở đi là của `CompactRange`.

Dong và cộng sự tính một cận trên cho space amplification của LSM-tree ([Dong 2017](http://cidrdb.org/cidr2017/papers/p82-dong-cidr17.pdf), trang 3). Giả sử level cuối đầy tới cỡ đích và mỗi level gấp 10 level trước. Khi đó mọi level phía trên cộng lại chỉ bằng 11.111...% level cuối, nên trong ca xấu nhất space amplification là 1.111... Con số 2.255 ở trên vượt xa cận đó vì giả thiết không đúng: level cuối có dữ liệu là L2, chỉ có 4085066 byte, nhỏ hơn cả L1. Cận này chỉ có ý nghĩa với database đã lớn tới level cuối.

Các phép tính ở trên, kể cả cận của Dong với L1 tới L5 nằm trên level cuối L6:

```bash
python3 - <<'EOF'
user = 66052 * (16 + 1000)
for b in (67810856, 142573602, 68642658):
    print(user, b, f"{b / user:.3f}")
print(12 + 1 + (1 + 16) + (2 + 1000), f"{(7 + 1032) / (16 + 1000):.3f}")
print(57 + 55 + 89, f"{(67810856 + 142573602) / 2**20:.1f}")
print(10000 * 1016, 22323 - 10000, f"{(22323 - 10000) / 22323:.2f}")
print(round(1 + sum(10**-i for i in range(1, 6)), 5))
EOF
# -> 67108832 67810856 1.010
# -> 67108832 142573602 2.125
# -> 67108832 68642658 1.023
# -> 1032 1.023
# -> 201 200.6
# -> 10160000 12323 0.55
# -> 1.11111
```

> **Space amplification lúc ghi dừng không phải một hằng số.** Compaction chỉ chạy khi một level có điểm từ 1, nên con số phụ thuộc các level đang đứng ở đâu so với ngưỡng đó. Ở lab, 55% số entry trên đĩa là bản cũ, nhưng không compaction nào chạy vì L1 dừng ở điểm 0.978.

## 8. Ứng dụng trong Chromium

Chromium 155.0.8059.39 mang theo LevelDB ghi `Version: 1.23`, nhưng ở commit `7ee830d0`, sau tag `1.23` 91 commit ([README.chromium dòng 4-5](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/README.chromium#4)). Các lab ở mục này chạy LevelDB tag `1.23` với option của Chromium, và mọi link source LevelDB trỏ tới tag đó. Khối dưới so hai bản trên các file mà mục này dựa vào:

<details>
<summary>Output</summary>

```bash
git clone -q https://github.com/google/leveldb leveldb-git && cd leveldb-git
git rev-list --count 1.23..7ee830d0
# -> 91
git diff --stat 1.23 7ee830d0 -- db/db_impl.cc db/version_set.cc db/version_edit.cc \
  db/repair.cc include/leveldb/options.h table/table.cc table/table_builder.cc
# ->  db/db_impl.cc             | 22 +++++++++++++++++++++-
# ->  db/version_edit.cc        |  1 +
# ->  db/version_set.cc         |  7 ++++---
# ->  include/leveldb/options.h |  9 ++++++---
# ->  table/table_builder.cc    | 15 +++++++++++++++
# ->  5 files changed, 47 insertions(+), 7 deletions(-)
git diff -U0 1.23 7ee830d0 -- db/db_impl.cc db/version_set.cc db/version_edit.cc |
  grep '^@@' | sed -E 's/^@@ [^@]* @@ //' | uniq -c
# ->       1 void DBImpl::TEST_CompactRange(int level, const Slice* begin,
# ->       1 Status DBImpl::TEST_CompactMemTable() {
# ->       3 Status DBImpl::MakeRoomForWrite(bool force) {
# ->       1 void VersionEdit::Clear() {
# ->       1 class VersionSet::Builder {
# ->       1 Status VersionSet::LogAndApply(VersionEdit* edit, port::Mutex* mu) {
# ->       1 Compaction* VersionSet::PickCompaction() {
# ->       2 void VersionSet::SetupOtherInputs(Compaction* c) {
```

</details>

- `db/repair.cc` và `table/table.cc` không đổi. `RecoverLogFile` cùng nhánh `reuse_logs`, `SanitizeOptions` và `DestroyDB` không nằm trong hunk nào của `db/db_impl.cc`.
- `MakeRoomForWrite` thêm `Close()` cho log cũ, lỗi thì ghi thành lỗi nền. `TEST_CompactMemTable` thôi chờ khi database đang đóng. `TEST_CompactRange`, hàm mà `CompactRange` gọi cho từng level, chờ thêm tới khi không còn việc nền nào đã lên lịch.
- `SetupOtherInputs` gọi thêm `AddBoundaryInputs` cho đầu vào ở level kế. `LogAndApply` bỏ một lời gọi `SetNextFile` lặp lại, `VersionEdit::Clear` xoá thêm compact pointer, `Builder::Apply` nhận edit `const`. Hunk ghi `PickCompaction` chỉ sửa lỗi chính tả trong comment. `options.h` và `table_builder.cc` thêm nén zstd.
- Các hàm mà mục 8.2 và 8.3 dùng để giải thích kết quả, `RecoverLogFile`, `VersionSet::Recover` và `WriteSnapshot`, không đổi. Từ diff này suy ra kết luận của hai mục vẫn đúng ở `7ee830d0`, nhưng lab chưa chạy lại trên bản đó.

README.chromium khuyên *"Prefer using SQLite when feasible"* ([dòng 15](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/README.chromium#15)). Dù vậy, Local Storage trên đĩa vẫn chạy trên LevelDB. Hai feature chuyển nó sang SQLite đều tắt mặc định, chỉ feature dùng SQLite cho database trong RAM (Incognito) là bật ([features.cc dòng 12-16, 34-47](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/features.cc#12)). Field trial phía server có thể bật SQLite cho một phần người dùng, source không cho biết tỉ lệ.

Mỗi storage partition có một database ở `<partition>/Local Storage/leveldb` ([dom_storage_database.cc dòng 277-285](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/dom_storage_database.cc#277)). Database này chứa `localStorage` của mọi origin. Chromium định danh origin bằng một storage key. Key trong LevelDB có bốn dạng ([local_storage_leveldb.h dòng 23-42](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/local_storage_leveldb.h#23)). Value của hai key metadata là một [protobuf](../../../network/application/rpc/grpc/protobuf/protobuf.md) ([local_storage_database.proto dòng 13-24](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/local_storage_database.proto#13)):

<div align="center">

| Key | Value |
|:---|:---|
| `VERSION` | Phiên bản schema, chỉ chấp nhận 1 |
| `META:<storage key>` | `LocalStorageAreaWriteMetaData`: thời điểm sửa (`last_modified`) và tổng kích thước (`size_bytes`) của origin |
| `METAACCESS:<storage key>` | `LocalStorageAreaAccessMetaData`: thời điểm truy cập (`last_accessed`) của origin |
| `_<storage key>` + byte 0 + key của script | Value mà script truyền cho `setItem` |

</div>

Ba mục con dưới đây là ba yêu cầu mà Chromium đặt ra cho database này. Mỗi mục nêu bài toán, cách Chromium làm, và cơ chế LevelDB mà cách làm đó dựa vào, ở các mục trước hay ở [storage.md](../storage/storage.md). Yêu cầu thứ tư, xử lý database hỏng, ở [storage.md mục 7](../storage/storage.md#7-ứng-dụng-trong-chromium).

### 8.1. Gom thay đổi thành lô

**Bài toán.** Script của trang gọi `setItem` bao nhiêu lần tuỳ ý, có trang gọi liên tục. Mỗi `DB::Write` là một record log và một lần chèn memtable ([storage.md mục 5.1](../storage/storage.md#51-writebatch), [5.2](../storage/storage.md#52-ghi-log-và-chèn-memtable)). Group commit của LevelDB không giúp được ở đây: nó chỉ gộp các writer đang cùng chờ trong `writers_` (mục 3.1), còn các lần gọi của một trang đến lần lượt. Comment của Chromium nêu mục tiêu: *"To avoid excessive IO we apply limits to the amount of data being written and the frequency of writes"* ([local_storage_impl.cc dòng 45-59](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/local_storage_impl.cc#45)).

**Cách làm.** Chromium gom thay đổi ở tầng trên LevelDB, theo bốn quy tắc:

- **Chờ ít nhất 5 giây.** Thay đổi đầu tiên của một storage area, tức dữ liệu của một origin, tạo một `CommitBatch` và hẹn giờ commit ([storage_area_impl.cc dòng 676-700](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/storage_area_impl.cc#676)). Độ trễ là giá trị lớn nhất trong ba số: 5 giây và độ trễ của hai rate limiter, một cho số commit, một cho số byte ([dòng 702-710](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/storage_area_impl.cc#702)). Giới hạn là 60 commit và 10 MiB mỗi giờ ([local_storage_impl.cc dòng 50-59](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/local_storage_impl.cc#50), [dom_storage_constants.h dòng 14](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/dom_storage_constants.h#14)), tính trung bình từ lúc area được tạo ([storage_area_impl.cc dòng 30-46, 74-77](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/storage_area_impl.cc#30)).
- **Một key chỉ ghi giá trị cuối.** Khi area nạp cả key lẫn value vào RAM, batch giữ tập các key đã đổi, và value được đọc từ map trong RAM lúc commit. Khi area chỉ nạp key, điều chỉ xảy ra với chế độ cache `KEYS_ONLY_WHEN_POSSIBLE` của Android và máy low-end, batch giữ value cuối của từng key đã đổi ([storage_area_impl.cc dòng 349-357, 744-775](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/storage_area_impl.cc#349), [local_storage_impl.cc dòng 60-67](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/local_storage_impl.cc#60)). `setItem` cùng một key 100 lần trong 5 giây thành một `Put`. Key không còn trong map thì thành một `Delete`.
- **Mọi area chung một `WriteBatch`.** Khi một area tới giờ commit, `InitiateCommit` lấy batch đang chờ của mọi area ([async_dom_storage_database.cc dòng 221-234](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/async_dom_storage_database.cc#221)). `UpdateMaps` đưa tất cả vào một `WriteBatch`, kèm các key `META:` và `METAACCESS:`, rồi gọi `Write` một lần ([local_storage_leveldb.cc dòng 183-212](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/local_storage_leveldb.cc#183)).
- **Không sync.** Cả hai chỗ ghi đều dùng `leveldb::WriteOptions()` mặc định, tức `sync = false` ([dom_storage_batch_operation_leveldb.cc dòng 93](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/dom_storage_batch_operation_leveldb.cc#93), [dom_storage_database_leveldb.cc dòng 211](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/dom_storage_database_leveldb.cc#211)).

Mỗi quy tắc dựa vào một cơ chế của LevelDB:

<div align="center">

| Quy tắc của Chromium | Cơ chế LevelDB | Hệ quả |
|:---|:---|:---|
| Gom 5 giây, mỗi key một lần | Mỗi `Write` là một record log ([storage.md mục 5.2](../storage/storage.md#52-ghi-log-và-chèn-memtable)) | Nhiều lần `setItem` thành một record log, một lần chiếm hàng đợi writer |
| Một `WriteBatch` cho mọi area | Batch là một record log với một dải sequence ([storage.md mục 4.4](../storage/storage.md#44-sequence-number-và-snapshot), [5.1](../storage/storage.md#51-writebatch)) | Thay đổi của mọi origin trong lần commit cùng có hoặc cùng mất khi mở lại, trừ ca record hỏng mà CRC vẫn đúng ([storage.md mục 5.2](../storage/storage.md#52-ghi-log-và-chèn-memtable)) |
| `sync = false` | Ghi log chỉ là `write()`, không `fdatasync` ([storage.md mục 5.2](../storage/storage.md#52-ghi-log-và-chèn-memtable)) | Trên máy đo, mỗi `Put` tốn 6.40 µs thay vì 1088 µs (mục 3.1). Process chết không mất commit đã trả về, máy sập thì có thể mất các commit cuối |

</div>

Area commit ngay, không chờ hẹn giờ, khi nó không còn kết nối nào (`OnNoBindings`, [local_storage_impl.cc dòng 124-130](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/local_storage_impl.cc#124)). Destructor của area cũng commit phần còn lại ([storage_area_impl.cc dòng 85-105](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/storage_area_impl.cc#85)).

> **Thay đổi còn trong cửa sổ trễ chỉ nằm trong RAM của Chromium, chưa tới LevelDB.** `sync = false` chỉ quyết định phần đã vào log. Phần chưa commit mất theo process, bất kể option của LevelDB.

### 8.2. Giới hạn RAM

**Bài toán.** Comment trong `MakeOnDiskOptions` nêu vấn đề: *"Default write_buffer_size is 4 MB but that might leave a 3.999 memory allocation in RAM from a log file recovery"* ([dom_storage_database_leveldb.cc dòng 58-75](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/dom_storage_database_leveldb.cc#58)). Nguyên nhân là `reuse_logs`. `leveldb_env::Options` bật nó trên mọi nền tảng trừ Chrome OS, và tắt trên máy low-end ([env_chromium.cc dòng 476-501](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/env_chromium.cc#476)). Với `reuse_logs`, log cuối mà replay không phải flush lần nào thì được ghi tiếp, và memtable replay từ nó thành memtable hiện tại (mục 4.4). Memtable đó ở lại trong RAM tới khi đầy `write_buffer_size`.

**Cách làm.** `MakeOnDiskOptions` hạ `write_buffer_size` xuống 64 KiB, mức nhỏ nhất mà `SanitizeOptions` cho phép ([`db/db_impl.cc` dòng 102](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L102)). Chương trình dưới đây đo phần RAM giữ lại sau khi mở lại, với ba database chỉ khác hai option:

- `db_a`: `write_buffer_size` 4 MiB, `reuse_logs = true`, tức `leveldb_env::Options` trên desktop.
- `db_b`: 64 KiB, `reuse_logs = true`, tức Local Storage.
- `db_c`: 4 MiB, `reuse_logs = false`, tức mặc định của LevelDB, cũng là Chromium trên Chrome OS và máy low-end.

Phiên 1 ghi 3900 key 31 byte theo thứ tự tăng dần, value 1000 byte, chờ job nền xong rồi đóng. Phiên 2 mở lại, đo thời gian `DB::Open`, rồi in `leveldb.approximate-memory-usage` và các file. Property này cộng memtable với charge của block cache ([`db/db_impl.cc` dòng 1431-1438](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1431-L1438)). Chương trình truyền một LRU 8 MiB làm block cache để in được charge. Charge bằng 0 ở mọi dòng, nên con số chỉ là memtable. Khối Output là lần chạy 1 trong 9 lần của script chạy lặp ở ngay sau khối đó.

<details>
<summary>Code</summary>

```cpp
// How much memtable memory a LevelDB 1.23 database keeps after close and
// reopen, as a function of write_buffer_size and reuse_logs.
// Three databases, identical except for two options:
//   db_a: write_buffer_size 4 MiB, reuse_logs = true  (Chromium desktop)
//   db_b: write_buffer_size 64 KiB, reuse_logs = true (Local Storage)
//   db_c: write_buffer_size 4 MiB, reuse_logs = false (LevelDB default)
// All use create_if_missing, max_open_files = 0 and compression =
// kNoCompression (so file sizes do not depend on snappy), and an 8 MiB LRU
// block cache passed in explicitly (same as the default one) so that its
// charge can be printed next to the property.
// Session 1 writes n keys "_https://site.example\0item%05d" with 1000-byte
// values, waits until background work is quiet (leveldb.stats and
// approximate-memory-usage unchanged for 1 s; "nowait" skips this), closes;
// session 2 reopens. Lines starting with "open_us" are timings, everything
// else is deterministic when waiting. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     recover_mem.cpp leveldb-1.23/build/libleveldb.a -o recover_mem
//   ./recover_mem [n] [nowait]   (default n = 3900)
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "leveldb/cache.h"
#include "leveldb/db.h"
#include "leveldb/env.h"

struct spec {
  const char* name;
  size_t wbs;
  bool reuse;
};

static const spec specs[] = {
    {"db_a", 4 << 20, true}, {"db_b", 64 << 10, true}, {"db_c", 4 << 20, false}};

static leveldb::Env* env = leveldb::Env::Default();

static leveldb::Options make_options(const spec& s, leveldb::Cache* cache) {
  leveldb::Options o;
  o.create_if_missing = true;
  o.compression = leveldb::kNoCompression;
  o.max_open_files = 0;
  o.write_buffer_size = s.wbs;
  o.reuse_logs = s.reuse;
  o.block_cache = cache;
  return o;
}

static std::string key_of(int i) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "item%05d", i);
  return std::string("_https://site.example") + '\0' + buf;
}

static std::string value_of(int i) {
  std::string v(1000, 'v');
  std::snprintf(&v[0], 16, "value%05d", i);
  v[10] = 'v';
  return v;
}

static std::string prop(leveldb::DB* db, const char* name) {
  std::string v;
  db->GetProperty(name, &v);
  return v;
}

// Poll every 100 ms until nothing changed for 1 s.
static void wait_quiet(leveldb::DB* db) {
  auto snap = [db] {
    return prop(db, "leveldb.stats") + prop(db, "leveldb.approximate-memory-usage");
  };
  std::string last = snap();
  for (int same = 0; same < 10;) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::string now = snap();
    same = (now == last) ? same + 1 : 0;
    last = now;
  }
}

static bool ends_with(const std::string& s, const char* suf) {
  std::string t(suf);
  return s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0;
}

static std::vector<std::string> children(const std::string& dir) {
  std::vector<std::string> v;
  env->GetChildren(dir, &v);
  std::sort(v.begin(), v.end());
  return v;
}

static uint64_t fsize(const std::string& path) {
  uint64_t n = 0;
  env->GetFileSize(path, &n);
  return n;
}

static int count_ldb(const std::string& dir) {
  int n = 0;
  for (auto& f : children(dir)) n += ends_with(f, ".ldb");
  return n;
}

static void print_logs(const std::string& dir) {
  for (auto& f : children(dir)) {
    if (ends_with(f, ".log")) {
      std::printf("  .log %s %llu bytes\n", f.c_str(),
                  (unsigned long long)fsize(dir + "/" + f));
    }
  }
}

// Print LOG lines of interest without the timestamp and thread id.
static void print_info_log(const std::string& dir) {
  std::ifstream in(dir + "/LOG");
  std::string line;
  while (std::getline(in, line)) {
    if (line.find("Reusing old log") == std::string::npos &&
        line.find("Reusing MANIFEST") == std::string::npos &&
        line.find("Level-0 table") == std::string::npos) {
      continue;
    }
    size_t p = line.find(' ');
    p = line.find(' ', p + 1);
    std::printf("  LOG: %s\n", line.substr(p + 1).c_str());
  }
}

int main(int argc, char** argv) {
  int n = argc > 1 ? std::atoi(argv[1]) : 3900;
  bool wait = !(argc > 2 && std::string(argv[2]) == "nowait");
  std::printf("n = %d, key %zu bytes, value %zu bytes\n", n, key_of(0).size(),
              value_of(0).size());

  for (const spec& s : specs) {
    leveldb::Cache* cache = leveldb::NewLRUCache(8 << 20);
    leveldb::Options o = make_options(s, cache);
    leveldb::DestroyDB(s.name, o);

    // Session 1: write n keys, one Put each, default WriteOptions.
    leveldb::DB* db = nullptr;
    leveldb::Status st = leveldb::DB::Open(o, s.name, &db);
    if (!st.ok()) {
      std::printf("open: %s\n", st.ToString().c_str());
      return 1;
    }
    for (int i = 0; i < n; i++) {
      db->Put(leveldb::WriteOptions(), key_of(i), value_of(i));
    }
    if (wait) wait_quiet(db);
    std::printf("%s wbs=%zu reuse_logs=%d\n", s.name, s.wbs, (int)s.reuse);
    std::printf(" session 1: approximate-memory-usage %s, cache charge %zu, "
                ".ldb %d\n",
                prop(db, "leveldb.approximate-memory-usage").c_str(),
                cache->TotalCharge(), count_ldb(s.name));
    print_logs(s.name);
    delete db;

    // Session 2: reopen with the same options.
    auto t0 = std::chrono::steady_clock::now();
    st = leveldb::DB::Open(o, s.name, &db);
    auto t1 = std::chrono::steady_clock::now();
    if (!st.ok()) {
      std::printf("reopen: %s\n", st.ToString().c_str());
      return 1;
    }
    std::string mem = prop(db, "leveldb.approximate-memory-usage");
    size_t charge = cache->TotalCharge();
    std::vector<std::string> files = children(s.name);
    std::printf(" session 2: approximate-memory-usage %s, cache charge %zu, "
                ".ldb %d\n",
                mem.c_str(), charge, count_ldb(s.name));
    print_logs(s.name);
    std::printf("  files per level:");
    for (int l = 0; l < 7; l++) {
      std::string k = "leveldb.num-files-at-level" + std::to_string(l);
      std::printf(" %s", prop(db, k.c_str()).c_str());
    }
    std::printf("\n");
    for (auto& f : files) {
      if (f.rfind("MANIFEST-", 0) == 0) std::printf("  manifest %s\n", f.c_str());
    }
    print_info_log(s.name);
    int ok = 0;
    for (int i = 0; i < n; i++) {
      std::string v;
      ok += db->Get(leveldb::ReadOptions(), key_of(i), &v).ok() && v == value_of(i);
    }
    std::printf("  read back %d/%d\n", ok, n);
    std::printf("open_us %s %lld\n", s.name,
                (long long)std::chrono::duration_cast<std::chrono::microseconds>(
                    t1 - t0).count());
    delete db;
    delete cache;
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include recover_mem.cpp leveldb-1.23/build/libleveldb.a -o recover_mem
cat run1_1.txt
# -> n = 3900, key 31 bytes, value 1000 bytes
# -> db_a wbs=4194304 reuse_logs=1
# ->  session 1: approximate-memory-usage 4168458, cache charge 0, .ldb 0
# ->   .log 000003.log 4111472 bytes
# ->  session 2: approximate-memory-usage 4168458, cache charge 0, .ldb 0
# ->   .log 000003.log 4111472 bytes
# ->   files per level: 0 0 0 0 0 0 0
# ->   manifest MANIFEST-000001
# ->   LOG: Reusing MANIFEST db_a/MANIFEST-000001
# ->   LOG: Reusing old log db_a/000003.log 
# ->   read back 3900/3900
# -> open_us db_a 7757
# -> db_b wbs=65536 reuse_logs=1
# ->  session 1: approximate-memory-usage 61758, cache charge 0, .ldb 63
# ->   .log 000128.log 60085 bytes
# ->  session 2: approximate-memory-usage 61758, cache charge 0, .ldb 63
# ->   .log 000128.log 60085 bytes
# ->   files per level: 0 0 63 0 0 0 0
# ->   manifest MANIFEST-000001
# ->   LOG: Reusing MANIFEST db_b/MANIFEST-000001
# ->   LOG: Reusing old log db_b/000128.log 
# ->   read back 3900/3900
# -> open_us db_b 604
# -> db_c wbs=4194304 reuse_logs=0
# ->  session 1: approximate-memory-usage 4168458, cache charge 0, .ldb 0
# ->   .log 000003.log 4111472 bytes
# ->  session 2: approximate-memory-usage 4104, cache charge 0, .ldb 1
# ->   .log 000006.log 0 bytes
# ->   files per level: 1 0 0 0 0 0 0
# ->   manifest MANIFEST-000004
# ->   LOG: Level-0 table #5: started
# ->   LOG: Level-0 table #5: 4024424 bytes OK
# ->   read back 3900/3900
# -> open_us db_c 28544
```

</details>

Thời gian `DB::Open` lấy từ 9 lần chạy, ghim vào CPU 2 (P-core), loadavg 3.16 trước và 2.94 sau khi đo. File vừa ghi còn trong page cache khi mở lại. Script chạy lặp dưới đây lưu output của mỗi lần và loadavg vào file, và script tóm tắt tính median, min-max từ các file đó. Phần không phải thời gian giống hệt nhau ở cả 9 lần:

<details>
<summary>Code (run1.sh)</summary>

```bash
# run1.sh: 9 runs of recover_mem pinned to CPU 2, loadavg before and after.
# Run: bash run1.sh
cut -d" " -f1-3 /proc/loadavg > run1_load.txt
for i in 1 2 3 4 5 6 7 8 9; do
  taskset -c 2 ./recover_mem > run1_$i.txt
done
cut -d" " -f1-3 /proc/loadavg >> run1_load.txt
```

</details>

<details>
<summary>Code (med.py)</summary>

```python
# med.py: median and min-max of the "open_us <db> <us>" lines of the run files.
# Run: python3 -I med.py run1_[1-9].txt
import statistics
import sys

times = {}
for path in sys.argv[1:]:
    with open(path) as f:
        for line in f:
            if line.startswith("open_us "):
                _, db, us = line.split()
                times.setdefault(db, []).append(int(us))
for db in sorted(times):
    v = times[db]
    print("%s n=%d median %d min %d max %d" % (db, len(v), statistics.median(v), min(v), max(v)))
```

</details>

<details>
<summary>Output</summary>

```bash
cat run1_load.txt
# -> 3.16 3.21 3.25
# -> 2.94 3.15 3.23
for i in 1 2 3 4 5 6 7 8 9; do grep -v '^open_us' run1_$i.txt | md5sum; done | sort | uniq -c
# ->       9 9618479142598070c9f6335b3fd0d8cf  -
python3 -I med.py run1_[1-9].txt
# -> db_a n=9 median 7226 min 6574 max 10902
# -> db_b n=9 median 566 min 534 max 664
# -> db_c n=9 median 27207 min 22465 max 28544
```

</details>

<div align="center">

| Database | RAM sau khi mở lại (byte) | File sau khi mở lại | `DB::Open` (µs) |
|:---|---:|:---|---:|
| `db_a` (4 MiB, reuse) | 4168458 | `000003.log` được ghi tiếp, không có `.ldb` | 7226 (6574-10902) |
| `db_b` (64 KiB, reuse) | 61758 | `000128.log` được ghi tiếp, 63 `.ldb` từ phiên 1 | 566 (534-664) |
| `db_c` (4 MiB, không reuse) | 4104 | Một `.ldb` ở L0 4024424 byte, log mới, MANIFEST mới | 27207 (22465-28544) |

</div>

- **`db_a` giữ 4168458 byte, khoảng 3.98 MiB.** Đó là memtable replay từ `000003.log` 4111472 byte của phiên 1, gần đúng mức "3.999" mà comment của Chromium nói. Memtable replay chưa vượt 4 MiB nên không flush lần nào, và log được ghi tiếp (`Reusing old log`).
- **`db_b` giữ 61758 byte, dưới 64 KiB.** Phiên 1 đã flush 63 lần, mỗi lần memtable vượt 64 KiB. Key tăng dần nên các file vào thẳng L2 (mục 4.2). Lúc đóng, log cuối chỉ có 60085 byte, và replay giữ lại đúng memtable của log đó.
- **`db_c` gần như không giữ gì, nhưng mở chậm gần 4 lần `db_a`.** Không reuse thì memtable replay được ghi thành một table ở L0 ngay trong `Open` (mục 4.4), kèm `Sync` và một MANIFEST mới. 4104 byte còn lại là memtable rỗng. Đây là cái giá mà comment của `leveldb_env::Options` nói: *"The downside here is that databases opens take longer as the open is blocked on compaction"*.

Thêm 24 key thì `reuse_logs` không giữ được log nữa. Script dưới đây chạy chương trình với `n = 3924` 9 lần như script chạy lặp ở trên, và khối Output in đủ lần chạy 1:

<details>
<summary>Code</summary>

```bash
# run3924.sh: 9 runs of recover_mem 3924 pinned to CPU 2, loadavg before and after.
cut -d" " -f1-3 /proc/loadavg > run3924_load.txt
for i in 1 2 3 4 5 6 7 8 9; do
  taskset -c 2 ./recover_mem 3924 > run3924_$i.txt
done
cut -d" " -f1-3 /proc/loadavg >> run3924_load.txt
```

</details>

<details>
<summary>Output</summary>

```bash
bash run3924.sh
cat run3924_load.txt
# -> 2.87 3.09 4.05
# -> 2.88 3.07 4.01
for i in 1 2 3 4 5 6 7 8 9; do grep -v '^open_us' run3924_$i.txt | md5sum; done | sort | uniq -c
# ->       9 df1a7ffb1c4ec7d51e520f7c7a3670bb  -
python3 -I med.py run3924_[1-9].txt
# -> db_a n=9 median 26275 min 19492 max 27668
# -> db_b n=9 median 543 min 499 max 577
# -> db_c n=9 median 26445 min 20286 max 28865
cat run3924_1.txt
# -> n = 3924, key 31 bytes, value 1000 bytes
# -> db_a wbs=4194304 reuse_logs=1
# ->  session 1: approximate-memory-usage 4194612, cache charge 0, .ldb 0
# ->   .log 000003.log 4136775 bytes
# ->  session 2: approximate-memory-usage 4104, cache charge 0, .ldb 1
# ->   .log 000004.log 0 bytes
# ->   files per level: 1 0 0 0 0 0 0
# ->   manifest MANIFEST-000001
# ->   LOG: Reusing MANIFEST db_a/MANIFEST-000001
# ->   LOG: Level-0 table #3: started
# ->   LOG: Level-0 table #3: 4049211 bytes OK
# ->   read back 3924/3924
# -> open_us db_a 27668
# -> db_b wbs=65536 reuse_logs=1
# ->  session 1: approximate-memory-usage 21954, cache charge 0, .ldb 64
# ->   .log 000130.log 21080 bytes
# ->  session 2: approximate-memory-usage 21954, cache charge 0, .ldb 64
# ->   .log 000130.log 21080 bytes
# ->   files per level: 0 0 64 0 0 0 0
# ->   manifest MANIFEST-000001
# ->   LOG: Reusing MANIFEST db_b/MANIFEST-000001
# ->   LOG: Reusing old log db_b/000130.log 
# ->   read back 3924/3924
# -> open_us db_b 513
# -> db_c wbs=4194304 reuse_logs=0
# ->  session 1: approximate-memory-usage 4194612, cache charge 0, .ldb 0
# ->   .log 000003.log 4136775 bytes
# ->  session 2: approximate-memory-usage 4104, cache charge 0, .ldb 1
# ->   .log 000006.log 0 bytes
# ->   files per level: 1 0 0 0 0 0 0
# ->   manifest MANIFEST-000004
# ->   LOG: Level-0 table #5: started
# ->   LOG: Level-0 table #5: 4049211 bytes OK
# ->   read back 3924/3924
# -> open_us db_c 26445
```

</details>

Phiên 1 của `db_a` vẫn chưa flush: lúc ghi, `MakeRoomForWrite` chỉ kiểm memtable trước mỗi lần ghi ([`db/db_impl.cc` dòng 1347-1350](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1347-L1350)), và key cuối đưa memtable lên 4194612 byte khi không còn lần ghi nào sau nó. Replay thì kiểm sau mỗi batch ([dòng 455-466](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L455-L466)), nên flush ở batch cuối. Log chỉ được ghi tiếp khi replay không flush lần nào (`compactions == 0`, [`db/db_impl.cc` dòng 471-491](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L471-L491)). Vì vậy `db_a` ghi table và chỉ giữ 4104 byte. Qua 9 lần, `DB::Open` của `db_a` mất median 26275 µs (19492-27668), ngang `db_c` với 26445 µs (20286-28865). Output còn cho thấy table mang số 3, trùng số với `000003.log` đang được replay. Phiên 1 dùng lại MANIFEST, nên số log 3 chưa từng được ghi vào MANIFEST. `MarkFileNumberUsed(3)` chỉ chạy sau `RecoverLogFile` ([dòng 363-376](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L363-L376)), nên bộ đếm cấp lại số 3 cho table. Hai file khác đuôi nên không đè nhau.

Block cache là phần RAM thứ hai. `Table::BlockReader` tra block cache trước, không có thì đọc block từ file ([`table/table.cc` dòng 153-205](https://github.com/google/leveldb/blob/1.23/table/table.cc#L153-L205)). Block đọc từ file chỉ được chèn vào cache khi `contents.cachable` và `fill_cache` cùng đúng ([dòng 176-184](https://github.com/google/leveldb/blob/1.23/table/table.cc#L176-L184)), tức block không nằm trong vùng mmap và `fill_cache` bật (mặc định). Option `block_cache` để null thì `SanitizeOptions` tạo một LRU 8 MiB riêng cho database ([`include/leveldb/options.h` dòng 92-94](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L92-L94), [`db/db_impl.cc` dòng 115-117](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L115-L117)). `leveldb_env::Options` thay nó bằng một LRU 8 MiB dùng chung giữa các database, 1 MiB trên máy low-end ([leveldb_chrome.cc dòng 58-68, 83-88](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/leveldb_chrome.cc#58)). Local Storage còn bỏ cả cache đó. Nó dùng `NoOpBlockCache`, một cache mà `Insert` trả về null và `Lookup` không bao giờ trúng ([leveldb_chrome.cc dòng 310-329, 346-349](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/leveldb_chrome.cc#310)). Với cache này, block đọc xong bị xoá khi iterator rời block, và lần đọc sau lại đọc từ file. Comment của Chromium giải thích: mỗi lần đọc là một lần đọc lẻ, như lúc mở database, hay một lần quét theo tiền tố. Quét để xoá thì cache vô ích, còn quét để nạp cả area thì kết quả đã được giữ trong RAM ([dom_storage_database_leveldb.cc dòng 66-71](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/dom_storage_database_leveldb.cc#66)). Table cache và block cache nằm ở [sstable.md mục 10.3](../storage/sstable/sstable.md#103-table-cache-và-block-cache).

Các phép tính ở trên:

```bash
python3 - <<'EOF'
print(round(4168458 / 2**20, 2), round(4024424 / 2**20, 2), 61758 < 64 * 1024)
print(4168458 <= 4 * 2**20, 4194612 > 4 * 2**20)
print(round(27207 / 7226, 1))
EOF
# -> 3.98 3.84 True
# -> True True
# -> 3.8
```

> **Với `reuse_logs`, `write_buffer_size` là trần của phần RAM mà một lần mở lại để lại.** Hạ nó xuống 64 KiB thì phần RAM đó không quá 64 KiB và `Open` nhanh hơn. Đổi lại, cứ khoảng 64 KiB ghi vào là một lần flush.

### 8.3. Xoá dữ liệu của một origin

**Bài toán.** Xoá dữ liệu của một origin có hai yêu cầu. Thứ nhất, mọi key của origin phải mất cùng lúc, dù LevelDB 1.23 không có lệnh xoá cả một dải key. Thứ hai, khi được yêu cầu dọn, không để lại dấu vết. Mojom của `CleanUpStorage` ghi *"Ensures that no traces of deleted Local Storage data are left in the backing storage"* ([local_storage_control.mojom dòng 29-32](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/public/mojom/local_storage_control.mojom#29)).

**Cách làm.** Xoá và dọn là hai bước riêng:

- **Xoá bằng `Delete`.** `DeleteStorage` của một origin không có area đang mở gọi `DeleteStorageKeysFromSession` ([local_storage_impl.cc dòng 211-242](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/local_storage_impl.cc#211)). Hàm này dựng một batch: `Delete` hai key metadata, rồi `DeletePrefixed` cho dải dữ liệu, cuối cùng một `Write` ([local_storage_leveldb.cc dòng 303-328](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/local_storage_leveldb.cc#303)). `DeletePrefixed` gọi `Seek` tới tiền tố `_<storage key>` + byte 0, rồi `Next` cho tới key đầu tiên không còn tiền tố đó, mỗi key thêm một `Delete` ([dom_storage_batch_operation_leveldb.cc dòng 40-54](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/dom_storage_batch_operation_leveldb.cc#40), [dom_storage_database_leveldb_utils.h dòng 34-49](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/dom_storage_database_leveldb_utils.h#34)). Key được sắp theo byte ([storage.md mục 4.3](../storage/storage.md#43-thứ-tự-của-internal-key)), nên mọi key của một origin nằm liền nhau. Origin đang có area mở thì đi qua `DeleteAll` của area, và commit kế tiếp cũng gọi `DeletePrefixed` ([dom_storage_batch_operation_leveldb.cc dòng 100-117](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/dom_storage_batch_operation_leveldb.cc#100)).
- **Dọn bằng database mới.** `CleanUpStorage` gọi `Flush()` để commit mọi thay đổi đang chờ, rồi `CleanUpStaleData`, với LevelDB là `RewriteDB` ([local_storage_impl.cc dòng 244-262](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/local_storage_impl.cc#244), [local_storage_leveldb.cc dòng 342-344](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/local_storage_leveldb.cc#342)). `RewriteDB` mở database tạm `<tên>__tmp_for_rebuild`, chép mọi cặp key-value mà iterator còn thấy bằng `Put`, đóng cả hai database, `DestroyDB` database cũ, đổi tên thư mục tạm, rồi mở lại ([env_chromium.cc dòng 1421-1462](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/env_chromium.cc#1421)).

Code Chromium không nói vì sao không dọn bằng `CompactRange`. Chương trình dưới đây cho thấy compaction không đủ. Options như Local Storage: 64 KiB, `reuse_logs = true`, nhưng không nén (`kNoCompression`). Nén chỉ áp vào block của table ([`table/table_builder.cc` dòng 151-171](https://github.com/google/leveldb/blob/1.23/table/table_builder.cc#L151-L171)), còn `VersionEdit` ghi key nguyên dạng ([`db/version_edit.cc` dòng 63-83](https://github.com/google/leveldb/blob/1.23/db/version_edit.cc#L63-L83)), nên kết quả của MANIFEST và `LOG` không phụ thuộc vào nén. Ba origin `alpha`, `beta`, `gamma`, mỗi commit một `WriteBatch` chứa 10 key mới và key `META:` của cả ba, 30 commit. Rồi chương trình xoá `beta` như `DeletePrefixed`, chạy `CompactRange(nullptr, nullptr)`, mở lại với `reuse_logs = true` rồi `false`. Một bản thứ hai của database được dọn bằng `RewriteDB` theo đúng thứ tự của Chromium. Sau mỗi bước, chương trình đếm số lần chuỗi `beta.example` xuất hiện trong byte của từng file.

<details>
<summary>Code</summary>

```cpp
// Where the name of a deleted Local Storage origin survives in a LevelDB
// 1.23 database directory: after DeletePrefixed, after CompactRange, after
// reopening with reuse_logs true/false, and after a Chromium-style
// RewriteDB. Options as Local Storage (create_if_missing, max_open_files 0,
// write_buffer_size 64 KiB, reuse_logs true) except compression =
// kNoCompression (so file sizes do not depend on snappy); default block
// cache. Each commit is one WriteBatch with changes of all three origins
// (default 30 commits, first argument changes it).
// After every step the directory is copied to snap/<step>/ for decoding.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     traces.cpp leveldb-1.23/build/libleveldb.a -o traces
//   rm -rf snap && ./traces [commits]
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/write_batch.h"

namespace fs = std::filesystem;

static const char* origins[] = {"https://alpha.example", "https://beta.example",
                                "https://gamma.example"};
static int commits = 30;
static const int per_commit = 10;  // new keys per origin per commit
static leveldb::Env* env = leveldb::Env::Default();

static leveldb::Options make_options(bool reuse) {
  leveldb::Options o;
  o.create_if_missing = true;
  o.max_open_files = 0;
  o.write_buffer_size = 64 << 10;
  o.reuse_logs = reuse;
  o.compression = leveldb::kNoCompression;
  return o;
}

static std::string prefix_of(const std::string& origin) {
  return "_" + origin + std::string(1, '\0');
}

static std::string value_of(const std::string& origin, int i) {
  std::string v = "value of " + origin + " item" + std::to_string(i) + " ";
  v.resize(1000, 'x');
  return v;
}

static std::vector<std::string> children(const std::string& dir) {
  std::vector<std::string> v;
  env->GetChildren(dir, &v);
  std::sort(v.begin(), v.end());
  return v;
}

static int count_in_file(const std::string& path, const std::string& needle) {
  std::ifstream in(path, std::ios::binary);
  std::string s((std::istreambuf_iterator<char>(in)), {});
  int n = 0;
  for (size_t p = s.find(needle); p != std::string::npos;
       p = s.find(needle, p + needle.size())) {
    n++;
  }
  return n;
}

static std::string dir_state(const std::string& dir) {
  std::string s;
  for (auto& f : children(dir)) {
    uint64_t n = 0;
    env->GetFileSize(dir + "/" + f, &n);
    s += f + ":" + std::to_string(n) + " ";
  }
  return s;
}

// Wait until the directory and leveldb.stats did not change for 1 s.
static void wait_quiet(leveldb::DB* db, const std::string& dir) {
  auto snap = [&] {
    std::string v;
    db->GetProperty("leveldb.stats", &v);
    return v + dir_state(dir);
  };
  std::string last = snap();
  for (int same = 0; same < 10;) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::string now = snap();
    same = (now == last) ? same + 1 : 0;
    last = now;
  }
}

static int count_prefix(leveldb::DB* db, const std::string& prefix) {
  int n = 0;
  leveldb::Iterator* it = db->NewIterator(leveldb::ReadOptions());
  for (it->Seek(prefix); it->Valid() && it->key().starts_with(prefix); it->Next()) {
    n++;
  }
  delete it;
  return n;
}

static void show(const char* step, leveldb::DB* db, const std::string& dir) {
  if (db != nullptr) wait_quiet(db, dir);
  std::printf("[%s] %s\n", step, dir.c_str());
  for (auto& f : children(dir)) {
    if (f == "." || f == "..") continue;
    uint64_t n = 0;
    env->GetFileSize(dir + "/" + f, &n);
    std::printf("  %-16s %8llu  beta %d\n", f.c_str(), (unsigned long long)n,
                count_in_file(dir + "/" + f, "beta.example"));
  }
  if (db != nullptr) {
    std::printf("  keys:");
    for (const char* o : origins) {
      std::string meta;
      bool has_meta = db->Get(leveldb::ReadOptions(), std::string("META:") + o,
                              &meta).ok();
      std::printf(" %s %d+%s", o + 8, count_prefix(db, prefix_of(o)),
                  has_meta ? "META" : "noMETA");
    }
    std::printf("\n  files per level:");
    for (int l = 0; l < 7; l++) {
      std::string v;
      db->GetProperty("leveldb.num-files-at-level" + std::to_string(l), &v);
      std::printf(" %s", v.c_str());
    }
    std::printf("\n");
  }
  fs::copy(dir, std::string("snap/") + step, fs::copy_options::recursive);
}

// Chromium-style commits: VERSION once, then per commit per_commit new keys
// and one META put for each origin.
static void fill(leveldb::DB* db) {
  db->Put(leveldb::WriteOptions(), "VERSION", "1");
  for (int c = 0; c < commits; c++) {
    leveldb::WriteBatch batch;
    for (const char* o : origins) {
      for (int k = 0; k < per_commit; k++) {
        int i = c * per_commit + k;
        char item[16];
        std::snprintf(item, sizeof(item), "item%04d", i);
        batch.Put(prefix_of(o) + item, value_of(o, i));
      }
      batch.Put(std::string("META:") + o,
                "size=" + std::to_string((c + 1) * per_commit * 1000));
    }
    db->Write(leveldb::WriteOptions(), &batch);
  }
}

// DeletePrefixed as in Chromium: one Delete per key, one DB::Write.
static void delete_prefixed(leveldb::DB* db, const std::string& prefix,
                            leveldb::WriteBatch* batch) {
  leveldb::Iterator* it = db->NewIterator(leveldb::ReadOptions());
  for (it->Seek(prefix); it->Valid() && it->key().starts_with(prefix); it->Next()) {
    batch->Delete(it->key());
  }
  delete it;
}

static void delete_beta(leveldb::DB* db) {
  leveldb::WriteBatch batch;
  delete_prefixed(db, prefix_of(origins[1]), &batch);
  batch.Delete(std::string("META:") + origins[1]);
  db->Write(leveldb::WriteOptions(), &batch);
}

static leveldb::DB* open_db(const std::string& name, bool reuse) {
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(make_options(reuse), name, &db);
  if (!s.ok()) {
    std::printf("open %s: %s\n", name.c_str(), s.ToString().c_str());
    std::exit(1);
  }
  return db;
}

// Chromium RewriteDB order (env_chromium.cc), with the same options.
static leveldb::Status rewrite_db(const leveldb::Options& options,
                                  const std::string& name, leveldb::DB** dbptr) {
  std::string tmp = name + "__tmp_for_rebuild";
  leveldb::Status s;
  if (env->FileExists(tmp)) {
    s = leveldb::DestroyDB(tmp, options);
    if (!s.ok()) return s;
  }
  leveldb::DB* tmp_db = nullptr;
  s = leveldb::DB::Open(options, tmp, &tmp_db);
  if (!s.ok()) return s;
  leveldb::Iterator* it = (*dbptr)->NewIterator(leveldb::ReadOptions());
  int n = 0;
  for (it->SeekToFirst(); s.ok() && it->Valid(); it->Next()) {
    s = tmp_db->Put(leveldb::WriteOptions(), it->key(), it->value());
    n++;
  }
  delete it;
  delete tmp_db;
  std::printf("  rewrite copied %d pairs\n", n);
  if (!s.ok()) return s;
  delete *dbptr;
  *dbptr = nullptr;
  s = leveldb::DestroyDB(name, options);
  if (!s.ok()) return s;
  s = env->RenameFile(tmp, name);
  if (!s.ok()) return s;
  return leveldb::DB::Open(options, name, dbptr);
}

int main(int argc, char** argv) {
  if (argc > 1) commits = std::atoi(argv[1]);
  std::printf("commits %d, %d new keys per origin per commit\n", commits,
              per_commit);
  fs::create_directories("snap");
  leveldb::Options opt = make_options(true);
  leveldb::DestroyDB("db", opt);
  leveldb::DestroyDB("db2", opt);
  leveldb::DestroyDB("db2__tmp_for_rebuild", opt);

  leveldb::DB* db = open_db("db", true);
  fill(db);
  show("1-written", db, "db");
  delete_beta(db);
  show("2-deleted", db, "db");
  db->CompactRange(nullptr, nullptr);
  show("3-compacted", db, "db");
  delete db;
  db = open_db("db", true);
  show("4-reopen-reuse", db, "db");
  delete db;
  db = open_db("db", false);
  show("5-reopen-noreuse", db, "db");
  delete db;

  leveldb::DB* db2 = open_db("db2", true);
  fill(db2);
  delete_beta(db2);
  show("6a-db2-deleted", db2, "db2");

  // Failure case: DestroyDB while the database is open in this process.
  std::string before = dir_state("db2");
  leveldb::Status s = leveldb::DestroyDB("db2", opt);
  std::printf("DestroyDB(db2) while open: %s\n", s.ToString().c_str());
  std::printf("  directory unchanged: %s\n",
              before == dir_state("db2") ? "yes" : "no");

  s = rewrite_db(opt, "db2", &db2);
  std::printf("RewriteDB: %s, tmp dir exists after: %s\n", s.ToString().c_str(),
              env->FileExists("db2__tmp_for_rebuild") ? "yes" : "no");
  show("6b-db2-rewritten", db2, "db2");
  delete db2;
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include traces.cpp leveldb-1.23/build/libleveldb.a -o traces
rm -rf snap && ./traces
# -> commits 30, 10 new keys per origin per commit
# -> [1-written] db
# ->   000005.ldb          93279  beta 44
# ->   000017.ldb          93272  beta 44
# ->   000018.ldb         464582  beta 212
# ->   000020.ldb          93269  beta 44
# ->   000021.log          93548  beta 63
# ->   000022.ldb          93269  beta 44
# ->   CURRENT                16  beta 0
# ->   LOCK                    0  beta 0
# ->   LOG                  3264  beta 0
# ->   MANIFEST-000001      1068  beta 0
# ->   keys: alpha.example 300+META beta.example 300+META gamma.example 300+META
# ->   files per level: 3 1 1 0 0 0 0
# -> [2-deleted] db
# ->   000005.ldb          93279  beta 44
# ->   000023.log           9646  beta 301
# ->   000025.ldb         836021  beta 380
# ->   CURRENT                16  beta 0
# ->   LOCK                    0  beta 0
# ->   LOG                  4101  beta 0
# ->   MANIFEST-000001      1319  beta 0
# ->   keys: alpha.example 300+META beta.example 0+noMETA gamma.example 300+META
# ->   files per level: 0 1 1 0 0 0 0
# -> [3-compacted] db
# ->   000026.log              0  beta 0
# ->   000029.ldb         619394  beta 0
# ->   CURRENT                16  beta 0
# ->   LOCK                    0  beta 0
# ->   LOG                  5815  beta 2
# ->   MANIFEST-000001      1702  beta 3
# ->   keys: alpha.example 300+META beta.example 0+noMETA gamma.example 300+META
# ->   files per level: 0 0 1 0 0 0 0
# -> [4-reopen-reuse] db
# ->   000026.log              0  beta 0
# ->   000029.ldb         619394  beta 0
# ->   CURRENT                16  beta 0
# ->   LOCK                    0  beta 0
# ->   LOG                   215  beta 0
# ->   LOG.old              5815  beta 2
# ->   MANIFEST-000001      1702  beta 3
# ->   keys: alpha.example 300+META beta.example 0+noMETA gamma.example 300+META
# ->   files per level: 0 0 1 0 0 0 0
# -> [5-reopen-noreuse] db
# ->   000029.ldb         619394  beta 0
# ->   000031.log              0  beta 0
# ->   CURRENT                16  beta 0
# ->   LOCK                    0  beta 0
# ->   LOG                   183  beta 0
# ->   LOG.old               215  beta 0
# ->   MANIFEST-000030       215  beta 1
# ->   keys: alpha.example 300+META beta.example 0+noMETA gamma.example 300+META
# ->   files per level: 0 0 1 0 0 0 0
# -> [6a-db2-deleted] db2
# ->   000005.ldb          93279  beta 44
# ->   000023.log           9646  beta 301
# ->   000025.ldb         836021  beta 380
# ->   CURRENT                16  beta 0
# ->   LOCK                    0  beta 0
# ->   LOG                  4180  beta 0
# ->   MANIFEST-000001      1319  beta 0
# ->   keys: alpha.example 300+META beta.example 0+noMETA gamma.example 300+META
# ->   files per level: 0 1 1 0 0 0 0
# -> DestroyDB(db2) while open: IO error: lock db2/LOCK: already held by process
# ->   directory unchanged: yes
# ->   rewrite copied 603 pairs
# -> RewriteDB: OK, tmp dir exists after: no
# -> [6b-db2-rewritten] db2
# ->   000005.ldb          63158  beta 0
# ->   000007.ldb          63057  beta 0
# ->   000009.ldb          63056  beta 0
# ->   000011.ldb          63057  beta 0
# ->   000013.ldb          63076  beta 0
# ->   000015.ldb          63050  beta 0
# ->   000017.ldb          63057  beta 0
# ->   000019.ldb          63056  beta 0
# ->   000020.log          53761  beta 0
# ->   000021.ldb          63057  beta 0
# ->   CURRENT                16  beta 0
# ->   LOCK                    0  beta 0
# ->   LOG                   487  beta 0
# ->   LOG.old              2612  beta 0
# ->   MANIFEST-000001       953  beta 0
# ->   keys: alpha.example 300+META beta.example 0+noMETA gamma.example 300+META
# ->   files per level: 1 0 8 0 0 0 0
```

</details>

Chương trình Python dưới đây tìm bản ghi chứa chuỗi đó trong mỗi file, không dùng code LevelDB. Nó đọc framing của log, tag của `VersionEdit` trong MANIFEST, và in dòng `LOG` chứa chuỗi.

<details>
<summary>Code</summary>

```python
# For every file of a database snapshot that contains b"beta.example",
# show which record holds it. Independent of LevelDB code: parses the log
# format (32 KiB blocks, 7-byte headers, FULL/FIRST/MIDDLE/LAST fragments),
# VersionEdit tags (db/version_edit.cc) and WriteBatch records.
# Usage: python3 -I where.py snap/<step> ...
import os
import sys

NEEDLE = b"beta.example"

def varint(b, p):
    r = s = 0
    while True:
        c = b[p]
        p += 1
        r |= (c & 0x7F) << s
        s += 7
        if c < 0x80:
            return r, p

def slice_(b, p):
    n, p = varint(b, p)
    return b[p:p + n], p + n

def records(data):
    out, frag, start, p = [], b"", 0, 0
    while p + 7 <= len(data):
        left = 32768 - p % 32768
        if left < 7:
            p += left
            continue
        ln = data[p + 4] | data[p + 5] << 8
        typ = data[p + 6]
        if typ == 0 and ln == 0:
            break
        body = data[p + 7:p + 7 + ln]
        if typ in (1, 2):
            start = p
        frag = body if typ in (1, 2) else frag + body
        if typ in (1, 4):
            out.append((start, frag))
        p += 7 + ln
    return out

def ikey(k):
    tag = int.from_bytes(k[-8:], "little")
    return "%r @ %d : %d" % (k[:-8].decode("latin-1"), tag >> 8, tag & 0xFF)

def edit(rec):
    p, items = 0, []
    while p < len(rec):
        tag, p = varint(rec, p)
        if tag == 1:
            v, p = slice_(rec, p); items.append("comparator %s" % v.decode())
        elif tag in (2, 3, 4, 9):
            v, p = varint(rec, p)
            items.append({2: "log", 3: "next_file", 4: "last_seq", 9: "prev_log"}[tag] + " %d" % v)
        elif tag == 5:
            lvl, p = varint(rec, p); k, p = slice_(rec, p)
            items.append("tag 5 compact_pointer level %d %s" % (lvl, ikey(k)))
        elif tag == 6:
            lvl, p = varint(rec, p); num, p = varint(rec, p)
            items.append("tag 6 deleted_file level %d #%d" % (lvl, num))
        elif tag == 7:
            lvl, p = varint(rec, p); num, p = varint(rec, p); size, p = varint(rec, p)
            sm, p = slice_(rec, p); lg, p = slice_(rec, p)
            items.append("tag 7 new_file level %d #%d %d bytes %s .. %s" % (lvl, num, size, ikey(sm), ikey(lg)))
        else:
            raise ValueError("unknown tag %d" % tag)
    return items

def batch(rec):
    seq = int.from_bytes(rec[:8], "little")
    cnt = int.from_bytes(rec[8:12], "little")
    p, puts, dels = 12, 0, 0
    for _ in range(cnt):
        t = rec[p]; p += 1
        k, p = slice_(rec, p)
        if t == 1:
            v, p = slice_(rec, p)
            puts += NEEDLE in k
            puts += NEEDLE in v
        else:
            dels += NEEDLE in k
    return seq, cnt, puts, dels

for d in sys.argv[1:]:
    print("==", d)
    for f in sorted(os.listdir(d)):
        data = open(os.path.join(d, f), "rb").read()
        if NEEDLE not in data:
            continue
        if f.startswith("MANIFEST-"):
            for off, rec in records(data):
                for it in edit(rec):
                    if NEEDLE.decode() in it:
                        print("  %s record@%d: %s" % (f, off, it))
        elif f.endswith(".log"):
            for off, rec in records(data):
                seq, cnt, puts, dels = batch(rec)
                if puts or dels:
                    print("  %s record@%d: batch seq %d count %d, beta in put key/value %d, in delete key %d"
                          % (f, off, seq, cnt, puts, dels))
        elif f.startswith("LOG"):
            for line in data.split(b"\n"):
                if NEEDLE in line:
                    print("  %s: %s" % (f, line.split(b" ", 2)[2].decode("latin-1")))
        else:
            print("  %s: %d occurrences (table data)" % (f, data.count(NEEDLE)))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 -I where.py snap/*
# -> == snap/1-written
# ->   000005.ldb: 44 occurrences (table data)
# ->   000017.ldb: 44 occurrences (table data)
# ->   000018.ldb: 212 occurrences (table data)
# ->   000020.ldb: 44 occurrences (table data)
# ->   000021.log record@0: batch seq 893 count 33, beta in put key/value 21, in delete key 0
# ->   000021.log record@31178: batch seq 926 count 33, beta in put key/value 21, in delete key 0
# ->   000021.log record@62363: batch seq 959 count 33, beta in put key/value 21, in delete key 0
# ->   000022.ldb: 44 occurrences (table data)
# -> == snap/2-deleted
# ->   000005.ldb: 44 occurrences (table data)
# ->   000023.log record@0: batch seq 992 count 301, beta in put key/value 0, in delete key 301
# ->   000025.ldb: 380 occurrences (table data)
# -> == snap/3-compacted
# ->   LOG: Manual compaction at level-0 from (begin) .. (end); will stop at '_https://beta.example\x00item0299' @ 1291 : 0
# ->   LOG: Manual compaction at level-0 from '_https://beta.example\x00item0299' @ 1291 : 0 .. (end); will stop at (end)
# ->   MANIFEST-000001 record@1319: tag 7 new_file level 0 #27 4450 bytes 'META:https://beta.example' @ 1292 : 0 .. '_https://beta.example\x00item0299' @ 1291 : 0
# ->   MANIFEST-000001 record@1413: tag 5 compact_pointer level 0 '_https://beta.example\x00item0299' @ 1291 : 0
# -> == snap/4-reopen-reuse
# ->   LOG.old: Manual compaction at level-0 from (begin) .. (end); will stop at '_https://beta.example\x00item0299' @ 1291 : 0
# ->   LOG.old: Manual compaction at level-0 from '_https://beta.example\x00item0299' @ 1291 : 0 .. (end); will stop at (end)
# ->   MANIFEST-000001 record@1319: tag 7 new_file level 0 #27 4450 bytes 'META:https://beta.example' @ 1292 : 0 .. '_https://beta.example\x00item0299' @ 1291 : 0
# ->   MANIFEST-000001 record@1413: tag 5 compact_pointer level 0 '_https://beta.example\x00item0299' @ 1291 : 0
# -> == snap/5-reopen-noreuse
# ->   MANIFEST-000030 record@0: tag 5 compact_pointer level 0 '_https://beta.example\x00item0299' @ 1291 : 0
# -> == snap/6a-db2-deleted
# ->   000005.ldb: 44 occurrences (table data)
# ->   000023.log record@0: batch seq 992 count 301, beta in put key/value 0, in delete key 301
# ->   000025.ldb: 380 occurrences (table data)
# -> == snap/6b-db2-rewritten
leveldb-1.23/build/leveldbutil dump snap/5-reopen-noreuse/MANIFEST-000030
# -> --- offset 0; VersionEdit {
# ->   Comparator: leveldb.BytewiseComparator
# ->   CompactPointer: 0 '_https://beta.example\x00item0299' @ 1291 : 0
# ->   CompactPointer: 1 '_https://gamma.example\x00item0299' @ 990 : 1
# ->   AddFile: 2 29 619394 'META:https://alpha.example' @ 969 : 1 .. '_https://gamma.example\x00item0299' @ 990 : 1
# -> }
# -> --- offset 199; VersionEdit {
# ->   LogNumber: 31
# ->   PrevLogNumber: 0
# ->   NextFile: 32
# ->   LastSeq: 1292
# -> }
```

</details>

<div align="center">

| Bước | `.ldb` | `.log` | MANIFEST | `LOG`, `LOG.old` |
|:---|---:|---:|---:|---:|
| 1. Sau khi ghi | 44 tới 212 mỗi file | 63 | 0 | 0 |
| 2. Sau khi xoá | 44 và 380 | 301 | 0 | 0 |
| 3. Sau `CompactRange` | 0 | 0 | 3 | 2 |
| 4. Mở lại, `reuse_logs = true` | 0 | 0 | 3 | 2 |
| 5. Mở lại, `reuse_logs = false` | 0 | 0 | 1 | 0 |
| 6. `RewriteDB` | 0 | 0 | 0 | 0 |

</div>

- **Bước 2: bản xoá chỉ che, không xoá byte.** Iterator không còn thấy key `beta` nào, nhưng value cũ vẫn nằm trong `000005.ldb` và `000025.ldb`. 301 lần trong `000023.log` là 301 key của batch xoá.
- **Bước 3: table sạch, MANIFEST thì không.** Lúc ghi batch xoá, memtable đã đầy, nên batch xoá nằm một mình trong memtable mới. `CompactRange` flush memtable đó thành `#27`, một table chỉ chứa bản xoá, với cả key nhỏ nhất lẫn key lớn nhất là key của `beta`. Compaction level 0 rồi level 1 bỏ mọi bản `beta` (mục 7.2), và `#29` còn 603 key: 300 của `alpha`, 300 của `gamma`, hai key `META:` và `VERSION`. Nhưng MANIFEST là log các `VersionEdit` ([storage.md mục 6](../storage/storage.md#6-manifest-và-versionedit)). Edit thêm `#27` vẫn ở đó với hai key biên, và edit của compaction ghi compact pointer của level 0 (mục 5.1, 7.1). Pointer này là key lớn nhất của input ([`db/version_set.cc` dòng 1440-1444](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1440-L1444)). `LOG` có hai dòng `Manual compaction` in chính key đó ([`db/db_impl.cc` dòng 712-724](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L712-L724)).
- **Bước 4: `reuse_logs` giữ nguyên MANIFEST.** Cùng `MANIFEST-000001`, cùng 1702 byte. `LOG` được đổi tên thành `LOG.old` ([storage.md mục 3.2](../storage/storage.md#32-vòng-đời-các-file)), nên hai dòng kia còn qua đúng một lần mở.
- **Bước 5: compact pointer sống qua cả MANIFEST mới.** Không reuse thì `Open` viết `MANIFEST-000030`, chỉ gồm snapshot của trạng thái hiện tại. Key biên của `#27` không còn. Nhưng `Recover` nạp compact pointer từ mọi edit cũ ([dòng 629-635](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L629-L635)), và `WriteSnapshot` ghi lại mọi pointer ([dòng 1077-1084](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1077-L1084)). Pointer chỉ đổi ở lần compaction level 0 kế tiếp.
- **Bước 6: database mới chưa từng thấy `beta`.** `RewriteDB` chép 603 cặp, nên mọi file của thư mục, kể cả MANIFEST và `LOG`, không còn chuỗi đó.

Với 29 commit, memtable còn chỗ khi xoá, nên batch xoá nằm chung memtable với `alpha` và `gamma`:

<details>
<summary>Output</summary>

```bash
rm -rf snap && ./traces 29 > /dev/null && python3 -I where.py snap/*
# -> == snap/1-written
# ->   000005.ldb: 44 occurrences (table data)
# ->   000017.ldb: 44 occurrences (table data)
# ->   000018.ldb: 212 occurrences (table data)
# ->   000020.ldb: 44 occurrences (table data)
# ->   000021.log record@0: batch seq 893 count 33, beta in put key/value 21, in delete key 0
# ->   000021.log record@31178: batch seq 926 count 33, beta in put key/value 21, in delete key 0
# ->   000022.ldb: 44 occurrences (table data)
# -> == snap/2-deleted
# ->   000005.ldb: 44 occurrences (table data)
# ->   000017.ldb: 44 occurrences (table data)
# ->   000018.ldb: 212 occurrences (table data)
# ->   000020.ldb: 44 occurrences (table data)
# ->   000021.log record@0: batch seq 893 count 33, beta in put key/value 21, in delete key 0
# ->   000021.log record@31178: batch seq 926 count 33, beta in put key/value 21, in delete key 0
# ->   000021.log record@62363: batch seq 959 count 291, beta in put key/value 0, in delete key 291
# ->   000022.ldb: 44 occurrences (table data)
# -> == snap/3-compacted
# -> == snap/4-reopen-reuse
# -> == snap/5-reopen-noreuse
# -> == snap/6a-db2-deleted
# ->   000005.ldb: 44 occurrences (table data)
# ->   000017.ldb: 44 occurrences (table data)
# ->   000018.ldb: 212 occurrences (table data)
# ->   000020.ldb: 44 occurrences (table data)
# ->   000021.log record@0: batch seq 893 count 33, beta in put key/value 21, in delete key 0
# ->   000021.log record@31178: batch seq 926 count 33, beta in put key/value 21, in delete key 0
# ->   000021.log record@62363: batch seq 959 count 291, beta in put key/value 0, in delete key 291
# ->   000022.ldb: 44 occurrences (table data)
# -> == snap/6b-db2-rewritten
leveldb-1.23/build/leveldbutil dump snap/5-reopen-noreuse/MANIFEST-000027
# -> --- offset 0; VersionEdit {
# ->   Comparator: leveldb.BytewiseComparator
# ->   CompactPointer: 0 '_https://gamma.example\x00item0289' @ 957 : 1
# ->   CompactPointer: 1 '_https://gamma.example\x00item0289' @ 957 : 1
# ->   AddFile: 2 26 598756 'META:https://alpha.example' @ 936 : 1 .. '_https://gamma.example\x00item0289' @ 957 : 1
# -> }
# -> --- offset 200; VersionEdit {
# ->   LogNumber: 28
# ->   PrevLogNumber: 0
# ->   NextFile: 29
# ->   LastSeq: 1249
# -> }
for i in 1 2 3 4 5; do
  rm -rf snap && ./traces 29 > /dev/null
  python3 -I where.py snap/* | md5sum | cut -c1-8
  leveldb-1.23/build/leveldbutil dump snap/5-reopen-noreuse/MANIFEST-000027 | md5sum | cut -c1-8
done | sort | uniq -c
# ->       1 0951bfa1
# ->       2 0ab6396b
# ->       5 35985865
# ->       2 a4b8edd1
```

</details>

Từ bước 3, không file nào còn `beta.example`. Dump MANIFEST ở bước 5 cho thấy key biên của table là key `META:` của `alpha` và key cuối của `gamma`. Compact pointer của cả L0 lẫn L1 cũng là key cuối của `gamma`. Vòng 5 lần chạy cuối cho cùng một MANIFEST ở bước 5. Trong vòng đó, output của chương trình Python tìm chuỗi có ba dạng, chỉ khác ở chỗ `#17` và `#18` đổi số cho nhau ở bước 1, 2 và 6a. Dấu vết còn hay không tuỳ chỗ memtable đầy, thứ mà ứng dụng không điều khiển được.

Chương trình còn chạy một ca lỗi. `DestroyDB("db2")` khi `db2` còn mở trả `IO error: lock db2/LOCK: already held by process`, và danh sách file không đổi. `DestroyDB` lấy lock trước, và chỉ xoá file khi lấy được ([`db/db_impl.cc` dòng 1528-1557](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1528-L1557), lock ở [storage.md mục 3.4](../storage/storage.md#34-file-lock)). Vì vậy `RewriteDB` đóng database cũ trước khi gọi `DestroyDB`. `DeleteDB` của Chromium cũng chỉ xoá thư mục khi `DestroyDB` thành công ([leveldb_chrome.cc dòng 384-400](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/leveldb_chrome.cc#384)).

Phép tính ở trên:

```bash
python3 -c 'print(300 + 300 + 2 + 1)'
# -> 603
```

> **Xoá hết key rồi compaction vẫn có thể để lại key của origin đã xoá trong MANIFEST và `LOG`.** Compact pointer còn sống qua cả MANIFEST mới. Chép dữ liệu còn sống sang một database mới, như `RewriteDB`, thì không file nào của thư mục còn giữ nó.

## 9. Sai lầm thường gặp

- **Nghĩ `Delete` trả lại chỗ trên đĩa.** `Delete` chỉ thêm một bản xoá. Bản cũ còn trong table tới khi compaction đưa bản xoá xuống level mà bên dưới không còn file nào chứa key (mục 7.2). `CompactRange(nullptr, nullptr)` cũng không gộp các file của level sâu nhất với nhau.
- **Xoá một dải lớn rồi quét qua nó.** Iterator đi qua mọi bản xoá. `SeekToFirst` tốn 8613.0 µs khi phải đi qua 198000 entry chết, và 0.2 µs sau compaction (mục 6.2).
- **Giữ iterator hay snapshot lâu.** Iterator giữ version của nó, nên file cũ không bị xoá: 58 file thay vì 30 ở mục 5.2. Snapshot cấm compaction bỏ bản cũ mà nó còn thấy ([storage.md mục 4.4](../storage/storage.md#44-sequence-number-và-snapshot), mục 7.2).
- **Tra nhiều key không có mà không bật Bloom filter.** `filter_policy` mặc định là null. `Get` một key không có đọc một data block ở mỗi file có dải chứa key, 5 block ở mục 6.1.
- **Nghĩ chỉ ghi mới sinh compaction.** `Get` và iterator trừ `allowed_seeks` của file. Ngân sách về 0 thì thread nền chạy compaction, không cần lần ghi nào (mục 6.3).
- **Ghi nhanh hơn compaction mà không đo độ trễ.** Từ 8 file L0, mỗi lần ghi ngủ 1 ms. Từ 12 file, ghi dừng tới khi compaction L0 kế tiếp xong. Ở lab của mục 3.2, `Put` chậm nhất của mỗi lần chạy có median 123 ms, và lâu nhất trong 5 lần là 939 ms.
- **Nghĩ write amplification là một hằng số của LevelDB.** Nó phụ thuộc thứ tự key: 3.135 với key ngẫu nhiên, 1.010 với key tăng dần (mục 7.4). Space amplification lúc compaction dừng cũng không cố định, 2.255 ở lab cùng mục.
- **Dùng compaction để xoá dấu vết của dữ liệu đã xoá.** Key của dữ liệu đó có thể còn trong MANIFEST và `LOG`, và compact pointer sống qua cả MANIFEST mới (mục 8.3). Chép dữ liệu còn sống sang database mới, như `RewriteDB` của Chromium.
- **Bật `reuse_logs` với `write_buffer_size` lớn trên máy ít RAM.** Mỗi lần mở lại có thể giữ gần trọn `write_buffer_size` trong RAM: 4168458 byte với 4 MiB, 61758 byte với 64 KiB (mục 8.2).

## 10. Tóm tắt nhanh (cheat sheet)

- **Thread nền**: một thread cho mọi database mở với `Env` mặc định trong cùng process. Chỉ xếp lịch khi có việc, flush trước compaction, và chạy tới khi hết việc. Compaction đang chạy dừng giữa chừng để flush immutable memtable.
- **Hàng đợi ghi**: leader của hàng đợi `writers_` gom batch của các writer sau nó, tới 1 MiB, hay $b_0 + 128$ KiB khi batch đầu $b_0$ không quá 128 KiB. Leader `sync=false` không gom writer `sync=true`. Cả nhóm thành một record log, rồi chèn vào memtable. Với $N$ thread cùng ghi `sync=true`, nhóm cỡ 1 và nhóm cỡ $N$ xen kẽ nhau, nên mỗi `Put` tốn gần $2/(N + 1)$ record log. Ở lần chạy đầu với 8 thread, 1646 trên 3548 record có cỡ 1 và 1587 có cỡ 8. Throughput 8 thread chỉ gấp 4.4 lần một thread.
- **Memtable**: skip list trong arena, `write_buffer_size` mặc định 4 MiB, tối thiểu 64 KiB. Đầy thì thành immutable, có log mới, thread nền flush nó. Từ 8 file L0, mỗi lần ghi ngủ 1 ms. Từ 12 file L0, ghi dừng.
- **Flush**: file mới chồng dải một file L0 thì vào L0. Không thì nó được đẩy xuống từng level, tối đa tới L2, và dừng khi level kế có file chồng dải hay phần chồng ở level sau nữa vượt 20 MiB. Flush lúc mở database luôn vào L0. `reuse_logs` cho phép ghi tiếp log cuối nếu replay không phải flush lần nào.
- **Level**: 7 level. L0 có dải chồng nhau, L1 tới L6 không chồng và sắp theo key. Giới hạn byte 10 MiB ở L1, gấp 10 mỗi level, L6 không giới hạn. File output của compaction khoảng 2 MiB.
- **Version**: version là tập file của mọi level, có reference count. Iterator giữ version của nó. File cũ chỉ bị xoá ở lần `RemoveObsoleteFiles` đầu tiên sau khi iterator bị huỷ, tức ở lần flush, compaction không phải trivial move, hay `Open` kế tiếp. Mỗi lần flush hay compaction tạo một version mới, và phần thay đổi được ghi vào MANIFEST thành một `VersionEdit`.
- **Get**: memtable, immutable memtable, rồi mọi file L0 có dải chứa key theo thứ tự mới trước, rồi mỗi level một file tìm bằng tìm nhị phân. Dừng ở entry đầu tiên của key, kể cả bản xoá. Key không có là ca đắt nhất khi không có Bloom filter, mà `filter_policy` mặc định là null.
- **Iterator**: `MergingIterator` trộn memtable và các file, `DBIter` bỏ bản cũ và bản xoá theo snapshot. Bản xoá vẫn phải được đi qua tới khi compaction bỏ chúng.
- **Compaction**: điểm của L0 là số file chia 4, của level khác là byte chia giới hạn. Level có điểm cao nhất được chọn nếu điểm đó từ 1, không thì tới file có `allowed_seeks` về 0. `allowed_seeks` khởi tạo bằng cỡ file chia 16 KiB, tối thiểu 100, và bị trừ bởi `Get` và mẫu đọc của iterator. Compaction tự động có một file đầu vào, không file nào chồng ở level kế và chồng không quá 20 MiB ở level sau nữa, thì chỉ chuyển file xuống (trivial move). Compaction thủ công luôn đọc và ghi lại file. Bỏ bản cũ khi snapshot cũ nhất đã thấy bản mới hơn. Bỏ bản xoá khi không level sâu hơn nào còn chứa key. Cắt file output ở 2 MiB, hay khi phần chồng với level sau nữa vượt 20 MiB.
- **Khuếch đại đo được**: write 3.135 với key ngẫu nhiên và 1.010 với key tăng dần, chưa tính log. Read 5 data block cho một `Get` key không có qua 5 file. Space 2.255 lúc compaction dừng, 1.010 sau `CompactRange`.
- **Chromium Local Storage**: một database cho mọi origin, key `_<storage key>` + byte 0 + key của script. Gom thay đổi ít nhất 5 giây, một `WriteBatch` cho mọi origin, `sync = false`. Memtable 64 KiB với `reuse_logs`, block cache không lưu gì. Xoá origin bằng bản xoá, dọn dấu vết bằng chép sang database mới.

## 11. Nguồn tham khảo

- P. O'Neil, E. Cheng, D. Gawlick, E. O'Neil, *The Log-Structured Merge-Tree (LSM-Tree)*, Acta Informatica 33(4), 1996, trang 351-385, abstract và mục 1 (Example 1.2) về giá của B-tree khi insert nhiều. [doi.org](https://doi.org/10.1007/s002360050048), bản preprint của tác giả ở [cs.umb.edu](https://www.cs.umb.edu/~poneil/lsmtree.pdf).
- F. Chang, J. Dean, S. Ghemawat và cộng sự, *Bigtable: A Distributed Storage System for Structured Data*, OSDI 2006, mục 4 về SSTable, mục 5.3 về commit log và memtable, mục 5.4 về compaction. [usenix.org](https://www.usenix.org/conference/osdi-06/bigtable-distributed-storage-system-structured-data)
- S. Dong, M. Callaghan, L. Galanis, D. Borthakur, T. Savor, M. Stumm, *Optimizing Space Amplification in RocksDB*, CIDR 2017, trang 3 về cận trên của space amplification, trang 4 về đánh đổi giữa ba loại khuếch đại. [cidrdb.org](http://cidrdb.org/cidr2017/papers/p82-dong-cidr17.pdf)
- Google, *LevelDB*, mã nguồn tag `1.23` (commit `99b3c03b`), 2021. Dùng nhiều nhất: `db/db_impl.cc` về đường ghi, flush và compaction, `db/version_set.cc` về Version, đường đọc qua các level và chọn compaction, cùng `db/builder.cc`, `db/db_iter.cc`, `db/dbformat.h`, `db/version_set.h`, `table/table.cc`, `table/table_builder.cc`, `table/merger.cc`, `util/env_posix.cc` và `include/leveldb/options.h`. [github.com](https://github.com/google/leveldb/tree/1.23)
- Google, *LevelDB*, commit `7ee830d02b623e8ffe0b95d59a74db1e58da04c5`, 2026, bản mà Chromium 155.0.8059.39 mang theo. Mục 8 so nó với tag `1.23` bằng `git diff`. [github.com](https://github.com/google/leveldb/tree/7ee830d02b623e8ffe0b95d59a74db1e58da04c5)
- J. Dean, S. Ghemawat, *leveldb* (`doc/index.md`) về Synchronous Writes, và `doc/impl.md` về quan hệ với Bigtable và về L0, bản ở tag `1.23`, 2021. [index.md](https://github.com/google/leveldb/blob/1.23/doc/index.md), [impl.md](https://github.com/google/leveldb/blob/1.23/doc/impl.md)
- Linux kernel, mã nguồn tag `v6.8`, 2024. `kernel/time/posix-timers.c`, `kernel/time/hrtimer.c`, `include/linux/hrtimer.h` và `init/init_task.c` về timer slack của `clock_nanosleep`. [github.com](https://github.com/torvalds/linux/tree/v6.8)
- Chromium, mã nguồn tag `155.0.8059.39`, 2026. `third_party/leveldatabase/` (`README.chromium`, `env_chromium.cc`, `leveldb_chrome.cc`) về bản LevelDB đi kèm, option mặc định, block cache dùng chung và `RewriteDB`. `components/services/storage/dom_storage/` (`local_storage_impl.cc`, `storage_area_impl.cc`, `async_dom_storage_database.cc`, `dom_storage_database.cc`, `features.cc`, `dom_storage_constants.h` và thư mục `leveldb/`) về Local Storage. `components/services/storage/public/mojom/local_storage_control.mojom` về `CleanUpStorage`. [chromium.googlesource.com](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/)
