# Storage layer (LevelDB)

> Note này đọc sau [note storage của SQLite](../../sqlite/storage/storage.md), note về page, cell, record và varint của SQLite. Mục 4.1 so varint của LevelDB với varint của SQLite. Mục 3.3 và 5.2 cần biết `write()` chỉ chép dữ liệu vào page cache, còn `fsync` mới đưa nó xuống đĩa ([filesystem.md mục 6.2](../../../filesystem/filesystem.md#62-cấp-phát-trễ)). Ở đây là cách LevelDB 1.23 đặt dữ liệu lên đĩa: các file trong thư mục database, cách mã hoá key và số, batch và record log, và MANIFEST. Cấu trúc bên trong memtable viết ở [memtable.md](memtable/memtable.md), bố cục một file table ở [sstable.md](sstable/sstable.md). Cấu trúc LSM-tree chạy trên các file này, gồm hàng đợi ghi, flush, level, đường đọc và compaction, viết ở [lsm.md](../lsm/lsm.md), note đọc sau note này. Mục 7 là cách Chromium xử lý database Local Storage bị hỏng.
>
> Điều đáng ngạc nhiên nhất: mở cùng một database lần thứ hai trong một process thì bị từ chối, nhưng chính lần mở bị từ chối đó làm lần mở thứ nhất mất lock. Process đóng bất kỳ fd nào trỏ tới file `LOCK` thì mất lock `fcntl` trên file đó, và lần mở bị từ chối đóng đúng một fd như vậy (mục 3.4). Ở ca a của mục 3.5, sau lần mở bị từ chối, một process khác mở được database, rồi xoá `000007.log` và `MANIFEST-000004`, hai file mà lần mở thứ nhất đang ghi.
>
> Số đo lấy trên Ubuntu 22.04.5, kernel 6.8, x86-64, g++ 11.4, cmake 3.25.2 và Python 3.10. CPU là Intel Core Ultra 7 165H. Thư mục lab nằm trên ZFS (OpenZFS 2.2.2) trên NVMe. Note này không có lab đo thời gian. Số đo thời gian mà nó dẫn lấy từ lab ở [lsm.md](../lsm/lsm.md). LevelDB là source ở tag `1.23`, build bằng cmake bản Release, tắt test và benchmark, không có snappy và thư viện crc32c. Chương trình tạo table đặt `compression = kNoCompression`, nên cỡ file không phụ thuộc snappy. Chương trình kế thừa lớp của LevelDB build thêm `-fno-rtti` (mục 8). Chromium đọc ở tag `155.0.8059.39`.

## 1. Ý chính cần nắm

> Một database LevelDB là một thư mục, và mỗi file trong đó có một vai trò. Log nhận mọi lần ghi, table giữ dữ liệu đã sắp theo key, MANIFEST ghi tập file đang dùng, `CURRENT` chỉ tên MANIFEST, còn `LOCK` chặn process thứ hai. Mọi file ghi số theo hai cách: fixed-width và varint. Key trong memtable và table là internal key, tức user key nối với 8 byte tag mang sequence number và loại thao tác. Log và MANIFEST dùng chung một định dạng: block 32 KiB, mỗi record có header 7 byte với CRC32C có mask. Payload của record log là một `WriteBatch`, của record MANIFEST là một `VersionEdit`.

- **Là gì**: cách LevelDB đặt dữ liệu lên đĩa. Note đi qua các file trong thư mục database (mục 3), cách mã hoá key và số (mục 4), batch và record log (mục 5), rồi MANIFEST (mục 6). Các thuật toán đọc và ghi những file này, như flush, đường đọc và compaction, viết ở [lsm.md](../lsm/lsm.md).
- **Để làm gì**: dựng lại đúng trạng thái database ở mỗi lần mở. Log giữ các lần ghi chưa flush, và lần mở sau replay nó thành memtable (mục 3.2). MANIFEST giữ tập file và các bộ đếm, và lần mở đọc nó từ đầu, áp lần lượt từng edit (mục 6). `CURRENT` cho biết MANIFEST nào đang dùng (mục 3.3).
- **Vì sao dễ dùng sai**: nhiều thao tác trả `OK` mà không làm điều người gọi nghĩ. Mặc định, `Put` trả `OK` khi record log mới chỉ nằm trong page cache (mục 5.2). Record log hỏng bị bỏ qua và `Open` vẫn trả `OK`, trong khi một byte hỏng trong MANIFEST làm `Open` thất bại (mục 5.2, 6). Mất `CURRENT` rồi mở với `create_if_missing=true` thì `Open` trả `OK`, nhưng table đã flush bị xoá (mục 3.5).

## 2. Các thành phần của LevelDB

LevelDB là một cài đặt của LSM-tree (log-structured merge-tree): dữ liệu không bị sửa tại chỗ, mà được ghi nối đuôi rồi gộp dần trên thread nền. Cấu trúc đó và các thuật toán của nó viết ở [lsm.md](../lsm/lsm.md#2-lsm-tree). Cột cuối của bảng dưới chỉ nơi viết chi tiết của từng thành phần.

Các file table chia thành bảy level, L0 tới L6 ([lsm.md mục 5.1](../lsm/lsm.md#51-cấu-trúc-level)). Flush ghi một memtable thành một file ([lsm.md mục 4](../lsm/lsm.md#4-flush-memtable-xuống-đĩa)). File mới vào L0, hay xuống thẳng L1, L2 khi dải key của nó cho phép ([lsm.md mục 4.2](../lsm/lsm.md#42-chọn-level-cho-file-mới)). Compaction gộp file của một level với các file chồng dải key ở level kế, rồi ghi ra file mới ở level kế ([lsm.md mục 7](../lsm/lsm.md#7-compaction)). Tập file của mọi level ở một thời điểm là một version, và mỗi lần flush hay compaction tạo một version mới ([lsm.md mục 5.2](../lsm/lsm.md#52-version-và-versionset)).

Hình dưới cho thấy các thành phần và đường đi của dữ liệu. Một lần ghi đi qua log rồi vào memtable. Việc đưa dữ liệu xuống các level chạy trên thread nền. Một lần đọc đi theo thứ tự ngược lại, từ dữ liệu mới nhất tới cũ nhất.

<p align="center">
  <img src="images/architecture.svg" alt="Các thành phần của LevelDB: memtable và immutable memtable trong bộ nhớ, log, MANIFEST, CURRENT và bảy level file trên đĩa, cùng đường ghi, đường đọc và việc của thread nền">
</p>

<div align="center">

| Thành phần | Nằm ở | Vai trò | Chi tiết |
|:---|:---|:---|:---|
| Memtable | Bộ nhớ | Nhận mọi lần ghi, giữ entry sắp theo internal key trong một skip list | [memtable.md mục 2](memtable/memtable.md#2-vai-trò-của-memtable) |
| Immutable memtable | Bộ nhớ | Memtable đã đầy, chờ thread nền flush thành file. Mỗi lúc có tối đa một | [lsm.md mục 3.2](../lsm/lsm.md#32-chuyển-memtable-và-chặn-ghi), [4](../lsm/lsm.md#4-flush-memtable-xuống-đĩa) |
| Log `<n>.log` | Đĩa | Mỗi lần ghi nối một record vào cuối. Dùng để dựng lại memtable khi mở lại database | Mục 5.2 |
| Table `<n>.ldb` | Đĩa | SSTable: file sắp theo key, viết một lần, nằm ở một trong bảy level L0-L6 | [sstable.md mục 2](sstable/sstable.md#2-bố-cục-file), [lsm.md mục 5](../lsm/lsm.md#5-level-và-version) |
| `MANIFEST-<n>` | Đĩa | Log các thay đổi của tập file: file nào ở level nào, dải key, các bộ đếm | Mục 6 |
| `CURRENT` | Đĩa | Tên MANIFEST đang dùng | Mục 3.3 |
| Thread nền | Process | Flush immutable memtable, chạy compaction | [lsm.md mục 2.2](../lsm/lsm.md#22-thread-nền) |

</div>

Memtable đầy khi bộ nhớ nó dùng vượt `write_buffer_size`, mặc định 4 MiB ([`include/leveldb/options.h` dòng 82](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L82)).

Note này và [lsm.md](../lsm/lsm.md) cần biết bố cục một table ở mức sau, chi tiết ở [sstable.md mục 2](sstable/sstable.md#2-bố-cục-file). Entry đã sắp theo key được chia thành các data block, mỗi block khoảng 4 KiB dữ liệu chưa nén ([`include/leveldb/options.h` dòng 96-100](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L96-L100)). Sau các data block là index block. Mỗi data block có một entry trong index block, gồm một key không nhỏ hơn key cuối của block và vị trí của block ([`doc/table_format.md` dòng 41-44](https://github.com/google/leveldb/blob/1.23/doc/table_format.md?plain=1#L41-L44)). Footer 48 byte ở cuối file trỏ tới index block ([`table/format.h` dòng 53](https://github.com/google/leveldb/blob/1.23/table/format.h#L53)). Khi bật `filter_policy`, table có thêm một filter block, thường là Bloom filter. Filter cho biết key chắc chắn không có trong một data block mà không phải đọc block đó ([`doc/table_format.md` dòng 55-73](https://github.com/google/leveldb/blob/1.23/doc/table_format.md?plain=1#L55-L73)). Mở một table là đọc footer rồi index block ([`table/table.cc` dòng 38-60](https://github.com/google/leveldb/blob/1.23/table/table.cc#L38-L60)). Table đã mở được giữ trong table cache ([`db/table_cache.cc` dòng 41-76](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L41-L76)), nên lần đọc sau chỉ phải đọc data block.

## 3. Các file trong thư mục database

Một database LevelDB là một thư mục. Trong đó có file dữ liệu (log và table), file ghi danh sách các file dữ liệu (MANIFEST và `CURRENT`), file khoá (`LOCK`), log thông tin (`LOG`, `LOG.old`) và file tạm (`.dbtmp`). Mục 3.1 nói tên và số của từng loại. Mục 3.2 theo các file qua một vòng mở, ghi, đóng. Mục 3.3 là cách `CURRENT` được thay, mục 3.4 là lock, mục 3.5 là các lỗi khi mở.

### 3.1. Tên file và số file

Mỗi loại file có một hàm tạo tên trong [`db/filename.cc`](https://github.com/google/leveldb/blob/1.23/db/filename.cc#L20-L69). File có số dùng định dạng `%06llu`, tức ít nhất sáu chữ số, có số 0 đứng đầu.

<div align="center">

| File | Hàm tạo tên | Nội dung | Bị xoá khi |
|:---|:---|:---|:---|
| `000006.log` | `LogFileName` | Các lần ghi chưa được flush (mục 5.2) | Số nhỏ hơn `LogNumber` của MANIFEST |
| `000005.ldb` | `TableFileName` | Một SSTable ([lsm.md mục 4](../lsm/lsm.md#4-flush-memtable-xuống-đĩa), [5](../lsm/lsm.md#5-level-và-version)) | Không version nào còn dùng ([lsm.md mục 5.2](../lsm/lsm.md#52-version-và-versionset)) |
| `000005.sst` | `SSTTableFileName` | Tên cũ của table. Bản 1.23 không tạo, chỉ thử mở khi mở `.ldb` cùng số thất bại | Như `.ldb` |
| `MANIFEST-000004` | `DescriptorFileName` | Log các thay đổi của tập file (mục 6) | Số nhỏ hơn số của MANIFEST đang dùng |
| `CURRENT` | `CurrentFileName` | Tên MANIFEST đang dùng, kết thúc bằng `\n` | Chỉ `DestroyDB` xoá |
| `LOCK` | `LockFileName` | Rỗng, chỉ để giữ lock (mục 3.4) | Chỉ `DestroyDB` xoá |
| `000004.dbtmp` | `TempFileName` | Nội dung mới của `CURRENT`, trước khi `rename` (mục 3.3) | Đổi tên thành `CURRENT`. Bản còn sót, như sau crash, bị `RemoveObsoleteFiles` xoá |
| `LOG`, `LOG.old` | `InfoLogFileName`, `OldInfoLogFileName` | Dòng log thông tin có timestamp | Mỗi lần mở, `LOG` cũ đè lên `LOG.old` |

</div>

Quy tắc giữ hay xoá nằm trong `RemoveObsoleteFiles` ([`db/db_impl.cc` dòng 245-264](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L245-L264)). Hàm này chỉ xét tên mà `ParseFileName` nhận ra, nên file lạ trong thư mục không bị đụng tới. `CURRENT`, `LOCK` và `LOG` luôn được giữ. Một `.dbtmp` chỉ được giữ khi số của nó nằm trong tập file đang ghi ([dòng 259-268](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L259-L268)). `DestroyDB` xoá mọi file có tên nhận ra được, và xoá `LOCK` sau cùng ([dòng 1543-1553](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1543-L1553)). `.sst` là tên table của bản cũ: `TableCache::FindTable` mở `.ldb` trước, lỗi thì thử tên `.sst` cùng số ([`db/table_cache.cc` dòng 49-57](https://github.com/google/leveldb/blob/1.23/db/table_cache.cc#L49-L57)).

> **Log, table và MANIFEST lấy số từ cùng một bộ đếm.** `NewFileNumber()` trả `next_file_number_++` ([`db/version_set.h` dòng 194](https://github.com/google/leveldb/blob/1.23/db/version_set.h#L194)). Vì vậy file có số lớn hơn thường được tạo sau. Ngoại lệ ở [lsm.md mục 8.2](../lsm/lsm.md#82-giới-hạn-ram): lúc mở lại, một table có thể nhận đúng số của log đang được replay. File `.dbtmp` dùng lại số của MANIFEST mà nó sắp trỏ tới.

Khi xoá file, `LOG` ghi dòng `Delete type=<t> #<n>`. `<t>` là giá trị của `enum FileType` ([`db/filename.h` dòng 21-29](https://github.com/google/leveldb/blob/1.23/db/filename.h#L21-L29)): 0 là log, 1 là `LOCK`, 2 là table, 3 là MANIFEST, 4 là `CURRENT`, 5 là `.dbtmp`, 6 là `LOG`.

### 3.2. Vòng đời các file

Chương trình dưới đây mở một database mới, ghi ba key, đóng, rồi mở lại hai lần. Sau mỗi bước nó in danh sách file kèm cỡ tính bằng byte, `CURRENT` dạng hex, các dòng mới của `LOG` (đã bỏ timestamp và thread id), và `leveldbutil dump` của MANIFEST đang dùng.

<details>
<summary>Code</summary>

```cpp
// Life cycle of the files in a LevelDB 1.23 database directory: open a new
// database, write three keys, close, open again (no writes), close, open a
// third time, close. After each step print the files (name, size), CURRENT
// as hex, the new lines of db/LOG (timestamp and thread id removed) and,
// after each open, "leveldbutil dump" of the MANIFEST that CURRENT names.
// options.compression = kNoCompression so file sizes do not depend on snappy.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     life.cpp leveldb-1.23/build/libleveldb.a -o life
//   rm -rf db && ./life
#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "leveldb/db.h"

static size_t log_seen = 0;  // lines of the current db/LOG already printed

static std::string read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

static void list_files() {
  std::vector<std::string> names;
  DIR* d = opendir("db");
  while (dirent* e = readdir(d)) {
    std::string n = e->d_name;
    if (n != "." && n != "..") names.push_back(n);
  }
  closedir(d);
  std::sort(names.begin(), names.end());
  std::printf("  files:");
  for (const auto& n : names) {
    struct stat st;
    stat(("db/" + n).c_str(), &st);
    std::printf(" %s(%lld)", n.c_str(), static_cast<long long>(st.st_size));
  }
  std::printf("\n");
}

static void show_current() {
  std::string c = read_file("db/CURRENT");
  std::printf("  CURRENT hex:");
  for (unsigned char ch : c) std::printf(" %02x", ch);
  std::printf("\n");
}

static void show_log() {
  std::istringstream in(read_file("db/LOG"));
  std::string line;
  size_t i = 0;
  while (std::getline(in, line)) {
    if (i++ < log_seen) continue;
    // line = "<date-time> <thread id> <message>"
    size_t p = line.find(' ');
    p = line.find(' ', p + 1);
    std::printf("  LOG: %s\n", line.substr(p + 1).c_str());
  }
  log_seen = i;
}

static void dump_manifest() {
  std::string c = read_file("db/CURRENT");
  c.pop_back();  // drop the trailing '\n'
  std::printf("  leveldbutil dump db/%s:\n", c.c_str());
  std::fflush(stdout);
  std::string cmd = "leveldb-1.23/build/leveldbutil dump db/" + c +
                    " | sed 's/^/    /'";
  if (std::system(cmd.c_str()) != 0) std::printf("    dump failed\n");
}

static leveldb::DB* open_db(bool create) {
  leveldb::Options opt;
  opt.create_if_missing = create;
  opt.compression = leveldb::kNoCompression;
  leveldb::DB* db = nullptr;
  log_seen = 0;  // Open renames LOG to LOG.old and starts a new LOG
  leveldb::Status s = leveldb::DB::Open(opt, "db", &db);
  std::printf("  Open: %s\n", s.ToString().c_str());
  if (!s.ok()) std::exit(1);
  return db;
}

int main() {
  std::printf("step 1: open new database (create_if_missing)\n");
  leveldb::DB* db = open_db(true);
  list_files();
  show_current();
  show_log();
  dump_manifest();

  std::printf("step 2: put k1 k2 k3\n");
  leveldb::WriteOptions wo;
  for (int i = 1; i <= 3; i++) {
    std::string k = "k" + std::to_string(i);
    db->Put(wo, k, "value-" + k);
  }
  list_files();
  show_log();

  std::printf("step 3: close\n");
  delete db;
  list_files();
  show_log();

  for (int round = 4; round <= 6; round += 2) {
    std::printf("step %d: open again\n", round);
    db = open_db(false);
    list_files();
    show_current();
    show_log();
    dump_manifest();
    std::string v;
    leveldb::Status s = db->Get(leveldb::ReadOptions(), "k2", &v);
    std::printf("  Get k2: %s %s\n", s.ToString().c_str(), v.c_str());

    std::printf("step %d: close\n", round + 1);
    delete db;
    list_files();
    show_log();
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  life.cpp leveldb-1.23/build/libleveldb.a -o life
rm -rf db && ./life
# -> step 1: open new database (create_if_missing)
# ->   Open: OK
# ->   files: 000003.log(0) CURRENT(16) LOCK(0) LOG(140) MANIFEST-000002(50)
# ->   CURRENT hex: 4d 41 4e 49 46 45 53 54 2d 30 30 30 30 30 32 0a
# ->   LOG: Creating DB db since it was missing.
# ->   LOG: Delete type=3 #1
# ->   leveldbutil dump db/MANIFEST-000002:
# ->     --- offset 0; VersionEdit {
# ->       Comparator: leveldb.BytewiseComparator
# ->     }
# ->     --- offset 35; VersionEdit {
# ->       LogNumber: 3
# ->       PrevLogNumber: 0
# ->       NextFile: 4
# ->       LastSeq: 0
# ->     }
# -> step 2: put k1 k2 k3
# ->   files: 000003.log(96) CURRENT(16) LOCK(0) LOG(140) MANIFEST-000002(50)
# -> step 3: close
# ->   files: 000003.log(96) CURRENT(16) LOCK(0) LOG(140) MANIFEST-000002(50)
# -> step 4: open again
# ->   Open: OK
# ->   files: 000005.ldb(162) 000006.log(0) CURRENT(16) LOCK(0) LOG(324) LOG.old(140) MANIFEST-000004(77)
# ->   CURRENT hex: 4d 41 4e 49 46 45 53 54 2d 30 30 30 30 30 34 0a
# ->   LOG: Recovering log #3
# ->   LOG: Level-0 table #5: started
# ->   LOG: Level-0 table #5: 162 bytes OK
# ->   LOG: Delete type=0 #3
# ->   LOG: Delete type=3 #2
# ->   leveldbutil dump db/MANIFEST-000004:
# ->     --- offset 0; VersionEdit {
# ->       Comparator: leveldb.BytewiseComparator
# ->     }
# ->     --- offset 35; VersionEdit {
# ->       LogNumber: 6
# ->       PrevLogNumber: 0
# ->       NextFile: 7
# ->       LastSeq: 3
# ->       AddFile: 0 5 162 'k1' @ 1 : 1 .. 'k3' @ 3 : 1
# ->     }
# ->   Get k2: OK value-k2
# -> step 5: close
# ->   files: 000005.ldb(162) 000006.log(0) CURRENT(16) LOCK(0) LOG(324) LOG.old(140) MANIFEST-000004(77)
# -> step 6: open again
# ->   Open: OK
# ->   files: 000005.ldb(162) 000008.log(0) CURRENT(16) LOCK(0) LOG(181) LOG.old(324) MANIFEST-000007(77)
# ->   CURRENT hex: 4d 41 4e 49 46 45 53 54 2d 30 30 30 30 30 37 0a
# ->   LOG: Recovering log #6
# ->   LOG: Delete type=0 #6
# ->   LOG: Delete type=3 #4
# ->   leveldbutil dump db/MANIFEST-000007:
# ->     --- offset 0; VersionEdit {
# ->       Comparator: leveldb.BytewiseComparator
# ->       AddFile: 0 5 162 'k1' @ 1 : 1 .. 'k3' @ 3 : 1
# ->     }
# ->     --- offset 62; VersionEdit {
# ->       LogNumber: 8
# ->       PrevLogNumber: 0
# ->       NextFile: 9
# ->       LastSeq: 3
# ->     }
# ->   Get k2: OK value-k2
# -> step 7: close
# ->   files: 000005.ldb(162) 000008.log(0) CURRENT(16) LOCK(0) LOG(181) LOG.old(324) MANIFEST-000007(77)
```

</details>

Mỗi record của MANIFEST là một `VersionEdit`, một thay đổi của tập file. `LogNumber` là số của log đang ghi: log có số nhỏ hơn đã được flush hết. `NextFile` là số file sẽ cấp tiếp theo, `LastSeq` là sequence number cuối cùng đã dùng, `AddFile` ghi một table mới. `PrevLogNumber` luôn là 0 trong note này. Định dạng đầy đủ ở mục 6.

Bảng dưới giải thích các số file trong output, theo thứ tự được cấp.

<div align="center">

| Bước | Số được cấp | Vì sao |
|:---|:---|:---|
| Mở mới | MANIFEST 1 | `NewDB` ghi MANIFEST-000001 với `NextFile 2`, rồi trỏ `CURRENT` tới nó |
| | MANIFEST 2, log 3 | `VersionSet::Recover` đọc lại MANIFEST-000001: số MANIFEST kế là 2, bộ đếm là 3. `DB::Open` lấy số 3 cho log, rồi ghi MANIFEST-000002 với `NextFile 4` |
| | | MANIFEST-000001 bị xoá ngay (`Delete type=3 #1`) vì 1 < 2 |
| Ghi ba key | Không | Log lên 96 byte, tức 3 record, mỗi record 7 byte header (mục 5.2) và 25 byte batch (mục 5.1) |
| Đóng | Không | Đóng không flush memtable. Ba key chỉ nằm trong `000003.log` |
| Mở lại | MANIFEST 4, table 5, log 6 | Log 3 được replay vào memtable rồi flush thành `000005.ldb` ở L0. Log 3 và MANIFEST 2 bị xoá |
| Mở lần ba | MANIFEST 7, log 8 | Log 6 rỗng, không có gì để flush, nhưng vẫn có MANIFEST mới và log mới |

</div>

Ba điều rút ra từ bảng:

- **Mở luôn tạo MANIFEST mới và log mới.** `reuse_logs` mặc định tắt ([`include/leveldb/options.h` dòng 137](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L137)), nên `VersionSet::Recover` không dùng lại MANIFEST cũ ([`db/version_set.cc` dòng 980-985, 995-999](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L980-L999)) và `DB::Open` ghi một MANIFEST mới ([`db/db_impl.cc` dòng 1490-1511](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1490-L1511)). Mỗi lần mở tốn ít nhất hai số.
- **Đóng không flush.** `DBImpl::~DBImpl` chỉ chờ thread nền rồi unlock `LOCK` ([`db/db_impl.cc` dòng 152-179](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L152-L179)). Dữ liệu trong memtable chỉ còn trong log, và lần mở sau phải replay log. Flush lúc replay luôn vào L0 ([lsm.md mục 4.4](../lsm/lsm.md#44-flush-khi-mở-database)).
- **`LOG` được xoay ở mỗi lần mở.** `SanitizeOptions` đổi `LOG` thành `LOG.old` rồi tạo `LOG` mới ([`db/db_impl.cc` dòng 105-109](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L105-L109)). Hàm này chạy trong constructor của `DBImpl`, trước cả lock, nên lần mở thất bại cũng xoay `LOG` (mục 3.5).

Phép tính ở trên. Batch của `Put("k1", "value-k1")` gồm header 12 byte, 1 byte type, rồi key 2 byte và value 8 byte, mỗi chuỗi có 1 byte độ dài đứng trước (mục 5.1):

```bash
python3 -c 'print(12 + 1 + (1 + 2) + (1 + 8))'
# -> 25
python3 -c 'print(3 * (7 + 25))'
# -> 96
```

### 3.3. Cập nhật CURRENT

`CURRENT` là điểm commit của tập file. Mọi file mà database đang dùng được ghi trong một MANIFEST, và database dùng MANIFEST nào là do `CURRENT` quyết định. `SetCurrentFile` ghi tên MANIFEST mới vào file `<n>.dbtmp`, sync, rồi `rename` file đó thành `CURRENT` ([`db/filename.cc` dòng 123-139](https://github.com/google/leveldb/blob/1.23/db/filename.cc#L123-L139)). `rename` thay file đích trong một bước, nên không lúc nào có `CURRENT` viết dở.

Chương trình dưới đây dựng một database có ba key trong log, rồi mở lại nó dưới `strace`. Script Python giữ các lời gọi chạm tới thư mục `db`, bỏ cột PID, và gắn tên file cho mỗi fd theo dòng `openat` đã trả fd đó.

<details>
<summary>Code (reopen.cpp)</summary>

```cpp
// Reopen an existing LevelDB 1.23 database under strace to see how a new
// MANIFEST and CURRENT are written. "prep" creates db with three keys in the
// log; "open" opens it again and closes it.
// options.compression = kNoCompression so file sizes do not depend on snappy.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     reopen.cpp leveldb-1.23/build/libleveldb.a -o reopen
//   rm -rf db && ./reopen prep && strace -f ... ./reopen open
#include <cstdio>
#include <string>

#include "leveldb/db.h"

int main(int argc, char** argv) {
  bool prep = argc > 1 && std::string(argv[1]) == "prep";
  leveldb::Options opt;
  opt.create_if_missing = prep;
  opt.compression = leveldb::kNoCompression;
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(opt, "db", &db);
  std::printf("Open: %s\n", s.ToString().c_str());
  if (!s.ok()) return 1;
  if (prep) {
    for (int i = 1; i <= 3; i++) {
      std::string k = "k" + std::to_string(i);
      db->Put(leveldb::WriteOptions(), k, "value-" + k);
    }
  }
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Code (strace_filter.py)</summary>

```python
# Keep strace lines that touch the db directory, drop the PID column and the
# info-log writes (they carry a timestamp), and tag each fd with the path its
# openat returned.
# Run: python3 -I strace_filter.py < trace.raw
import re, sys
fds = {}
for raw in sys.stdin:
    line = re.sub(r"^\d+ +", "", raw.rstrip("\n"))
    m = re.match(r"(\w+)\((.*)\) += (-?\d+|0x[0-9a-f]+)", line)
    if not m:
        continue
    call, args, ret = m.groups()
    if call == "openat":
        path = re.search(r'"([^"]*)"', args).group(1)
        if path == "db" or path.startswith("db/"):
            fds[int(ret)] = path
            print(f"{line}   [fd {ret} = {path}]")
        continue
    if call in ("rename", "unlink"):
        if '"db/' in args:
            print(line)
        continue
    fd = int(args.split(",")[0])
    path = fds.get(fd)
    if path is None or (path == "db/LOG" and call != "close"):
        continue
    if call == "fcntl" and "F_SETLK" not in args:
        continue
    print(f"{line}   [fd {fd} = {path}]")
    if call == "close":
        del fds[fd]
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  reopen.cpp leveldb-1.23/build/libleveldb.a -o reopen
rm -rf db && ./reopen prep
strace -f -s 40 -o trace.raw -e trace=openat,close,write,fdatasync,fsync,rename,renameat,renameat2,unlink,unlinkat,fcntl ./reopen open
python3 -I strace_filter.py < trace.raw
# -> Open: OK
# -> Open: OK
# -> rename("db/LOG", "db/LOG.old")   = 0
# -> openat(AT_FDCWD, "db/LOG", O_WRONLY|O_CREAT|O_APPEND|O_CLOEXEC, 0644) = 3   [fd 3 = db/LOG]
# -> openat(AT_FDCWD, "db/LOCK", O_RDWR|O_CREAT|O_CLOEXEC, 0644) = 4   [fd 4 = db/LOCK]
# -> fcntl(4, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0   [fd 4 = db/LOCK]
# -> openat(AT_FDCWD, "db/CURRENT", O_RDONLY|O_CLOEXEC) = 5   [fd 5 = db/CURRENT]
# -> close(5)                         = 0   [fd 5 = db/CURRENT]
# -> openat(AT_FDCWD, "db/MANIFEST-000002", O_RDONLY|O_CLOEXEC) = 5   [fd 5 = db/MANIFEST-000002]
# -> close(5)                         = 0   [fd 5 = db/MANIFEST-000002]
# -> openat(AT_FDCWD, "db", O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_DIRECTORY) = 5   [fd 5 = db]
# -> close(5)                         = 0   [fd 5 = db]
# -> openat(AT_FDCWD, "db/000003.log", O_RDONLY|O_CLOEXEC) = 5   [fd 5 = db/000003.log]
# -> close(5)                         = 0   [fd 5 = db/000003.log]
# -> openat(AT_FDCWD, "db/000005.ldb", O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0644) = 5   [fd 5 = db/000005.ldb]
# -> write(5, "\0\n\10k1\1\1\0\0\0\0\0\0value-k1\1\t\0102\1\2\0\0\0\0\0\0value-k"..., 74) = 74   [fd 5 = db/000005.ldb]
# -> write(5, "\0\0\0\0\1\0\0\0\0\300\362\241\260\0\t\2l\1\377\377\377\377\377\377\377\0E\0\0\0\0\1\0\0\0\0\370\206\335\273"..., 88) = 88   [fd 5 = db/000005.ldb]
# -> fdatasync(5)                     = 0   [fd 5 = db/000005.ldb]
# -> close(5)                         = 0   [fd 5 = db/000005.ldb]
# -> openat(AT_FDCWD, "db/000005.ldb", O_RDONLY|O_CLOEXEC) = 5   [fd 5 = db/000005.ldb]
# -> close(5)                         = 0   [fd 5 = db/000005.ldb]
# -> openat(AT_FDCWD, "db/000006.log", O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0644) = 5   [fd 5 = db/000006.log]
# -> openat(AT_FDCWD, "db/MANIFEST-000004", O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0644) = 6   [fd 6 = db/MANIFEST-000004]
# -> write(6, "V\371\270\370\34\0\1\1\32leveldb.BytewiseComparator", 35) = 35   [fd 6 = db/MANIFEST-000004]
# -> write(6, "\274\265\0\333#\0\1\2\6\t\0\3\7\4\3\7\0\5\242\1\nk1\1\1\0\0\0\0\0\0\nk3\1\3\0\0\0\0"..., 42) = 42   [fd 6 = db/MANIFEST-000004]
# -> openat(AT_FDCWD, "db", O_RDONLY|O_CLOEXEC) = 7   [fd 7 = db]
# -> fdatasync(7)                     = 0   [fd 7 = db]
# -> close(7)                         = 0   [fd 7 = db]
# -> fdatasync(6)                     = 0   [fd 6 = db/MANIFEST-000004]
# -> openat(AT_FDCWD, "db/000004.dbtmp", O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0644) = 7   [fd 7 = db/000004.dbtmp]
# -> write(7, "MANIFEST-000004\n", 16) = 16   [fd 7 = db/000004.dbtmp]
# -> fdatasync(7)                     = 0   [fd 7 = db/000004.dbtmp]
# -> close(7)                         = 0   [fd 7 = db/000004.dbtmp]
# -> rename("db/000004.dbtmp", "db/CURRENT") = 0
# -> openat(AT_FDCWD, "db", O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_DIRECTORY) = 7   [fd 7 = db]
# -> close(7)                         = 0   [fd 7 = db]
# -> unlink("db/000003.log")          = 0
# -> unlink("db/MANIFEST-000002")     = 0
# -> fcntl(4, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0   [fd 4 = db/LOCK]
# -> close(4)                         = 0   [fd 4 = db/LOCK]
# -> close(6)                         = 0   [fd 6 = db/MANIFEST-000004]
# -> close(5)                         = 0   [fd 5 = db/000006.log]
# -> close(3)                         = 0   [fd 3 = db/LOG]
```

</details>

Thứ tự các lời gọi, đọc từ output:

1. `rename("db/LOG", "db/LOG.old")` và tạo `LOG` mới: `SanitizeOptions`, chạy trước mọi thứ khác.
2. Mở `LOCK`, rồi `fcntl(F_SETLK, F_WRLCK)` trên cả file (mục 3.4).
3. Đọc `CURRENT`, rồi đọc MANIFEST-000002 mà nó chỉ tới.
4. Replay `000003.log` và ghi `000005.ldb`: hai `write` 74 + 88 = 162 byte, `fdatasync`, rồi mở lại table để kiểm nó đọc được ([`db/builder.cc` dòng 50-65](https://github.com/google/leveldb/blob/1.23/db/builder.cc#L50-L65)).
5. Tạo log mới `000006.log`.
6. Ghi MANIFEST-000004: hai record (35 và 42 byte), mỗi record một `write`.
7. `fdatasync` thư mục `db`, **rồi mới** `fdatasync` MANIFEST.
8. Ghi `000004.dbtmp` với 16 byte `MANIFEST-000004\n`, `fdatasync`, đóng, `rename` thành `CURRENT`.
9. Xoá log 3 và MANIFEST-000002.

Các phép tính ở trên:

```bash
python3 -c 'print(74 + 88, len("MANIFEST-000004\n"))'
# -> 162 16
```

Bước 7 là quy tắc của `PosixWritableFile::Sync`. Với file có tên bắt đầu bằng `MANIFEST`, nó sync thư mục chứa file trước khi sync nội dung ([`util/env_posix.cc` dòng 306-323](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L306-L323)). Comment ở đó nêu lý do: MANIFEST không được trỏ tới một file mà tên chưa bền trên đĩa. Lần sync thư mục này làm bền các tên đã tạo trước nó: `000005.ldb`, `000006.log` và chính `MANIFEST-000004`.

Sau `rename` không có lần sync thư mục nào. Tên `CURRENT` mới chỉ chắc chắn bền ở lần sync thư mục kế tiếp, tức lần ghi MANIFEST sau đó. Mọi lần sync trong output đều là `fdatasync`, vì bản build có `HAVE_FDATASYNC` ([`util/env_posix.cc` dòng 380-384](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L380-L384)). Crash ở giữa các bước này để lại trạng thái nào, và LevelDB khôi phục ra sao, viết ở [recovery.md mục 5.2](../recovery/recovery.md#52-crash-giữa-các-bước-của-open). Sync thư mục và thứ tự ghi metadata của filesystem nằm ở [filesystem.md mục 8](../../../filesystem/filesystem.md#8-journaling).

### 3.4. File LOCK

Mỗi lúc chỉ một process được mở một database ([`doc/index.md` dòng 133-134](https://github.com/google/leveldb/blob/1.23/doc/index.md?plain=1#L133-L134)). `PosixEnv::LockFile` thực hiện điều đó bằng hai lớp ([`util/env_posix.cc` dòng 628-650](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L628-L650)):

- **Giữa các process**: `fcntl(F_SETLK)` đặt write lock lên cả file `LOCK`, không chờ. Process khác đang giữ lock thì kernel trả `EAGAIN`.
- **Trong một process**: `PosixLockTable`, một tập tên file đã lock. Lớp này cần vì lock của `fcntl` không chặn chính process đang giữ nó (comment ở [dòng 464-468](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L464-L468)).

Lock của `fcntl` có một đặc điểm gây ra lỗi ở đây. Process đóng bất kỳ fd nào trỏ tới một file thì mất mọi lock nó đang giữ trên file đó, bất kể lock được đặt qua fd nào ([fcntl(2)](https://manpages.ubuntu.com/manpages/jammy/man2/fcntl.2.html), mục Advisory record locking). `LockFile` mở `LOCK` trước khi tra `PosixLockTable`, và ở nhánh "already held" nó đóng fd vừa mở ([dòng 631-638](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L631-L638)). Vì vậy lần mở thứ hai trong cùng process bị từ chối, nhưng lại làm lần mở thứ nhất mất lock. Ca a ở mục 3.5 chạy đúng tình huống này.

### 3.5. Lỗi khi mở database

`DBImpl::Recover` kiểm theo thứ tự: lấy lock, xem `CURRENT` có không cùng hai option `create_if_missing` và `error_if_exists`, đọc `CURRENT` và MANIFEST, rồi đối chiếu các table mà MANIFEST nhắc tới với thư mục ([`db/db_impl.cc` dòng 292-383](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L292-L383)). Chương trình dưới đây dựng lại database cho mỗi ca, đổi đúng một điều, rồi in nguyên văn `Status::ToString()` và danh sách file trước, sau.

<details>
<summary>Code</summary>

```cpp
// Failure cases of DB::Open in LevelDB 1.23, each printing the exact
// Status::ToString() and the files in db before and after:
//   a  second Open of the same db in the same process, then an Open from
//      another process (fork()+exec()) while the first DB is still open
//   b1 Open in a fork()ed child while the parent holds the db
//   b2 Open in a fork()+exec()ed child while the parent holds the db
//   b3 as b2, after the parent opened and closed one more fd on db/LOCK
//   c  CURRENT removed, create_if_missing=false
//   d1 CURRENT removed, create_if_missing=true; group A in a table
//      (flushed by close + reopen), group B only in the current log
//   d2 same as d1, but A flushed by TEST_CompactMemTable in one session
//   e  CURRENT without the trailing newline
//   f  CURRENT names a MANIFEST that does not exist
//   g  error_if_exists=true on an existing db
// options.compression = kNoCompression so file sizes do not depend on snappy.
// Build and run ("./errs a" runs case a only):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     errs.cpp leveldb-1.23/build/libleveldb.a -o errs
//   rm -rf db && ./errs
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "leveldb/db.h"
#include "util/crc32c.h"

static const char* prog = nullptr;

static std::string read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

static void write_file(const std::string& path, const std::string& data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << data;
}

// List db: name(size), plus the crc32c of the contents when with_crc.
// db/LOCK is never opened here: closing any fd of a file drops the fcntl()
// locks this process holds on it. LOG and LOG.old get no crc: they hold
// timestamps.
static void list_files(const char* tag, bool with_crc = false) {
  std::vector<std::string> names;
  DIR* d = opendir("db");
  while (dirent* e = readdir(d)) {
    std::string n = e->d_name;
    if (n != "." && n != "..") names.push_back(n);
  }
  closedir(d);
  std::sort(names.begin(), names.end());
  std::printf("  files %s:", tag);
  for (const auto& n : names) {
    struct stat st;
    stat(("db/" + n).c_str(), &st);
    std::printf(" %s(%lld", n.c_str(), static_cast<long long>(st.st_size));
    if (with_crc && n != "LOCK" && n.compare(0, 3, "LOG") != 0) {
      std::string data = read_file("db/" + n);
      std::printf(",%08x", leveldb::crc32c::Value(data.data(), data.size()));
    }
    std::printf(")");
  }
  std::printf("\n");
}

// Run this program again as "child": a new process that calls DB::Open.
static void exec_child() {
  std::fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    execl(prog, prog, "child", static_cast<char*>(nullptr));
    _exit(1);
  }
  waitpid(pid, nullptr, 0);
}

// Print db/LOG (or LOG.old) without the timestamp and thread id.
static void show_log(const char* name = "LOG") {
  std::istringstream in(read_file(std::string("db/") + name));
  std::string line;
  while (std::getline(in, line)) {
    size_t p = line.find(' ');
    p = line.find(' ', p + 1);
    std::printf("  %s: %s\n", name, line.substr(p + 1).c_str());
  }
}

static void dump_manifest() {
  std::string c = read_file("db/CURRENT");
  c.pop_back();
  std::printf("  leveldbutil dump db/%s | grep -v Comparator:\n", c.c_str());
  std::fflush(stdout);
  std::string cmd = "leveldb-1.23/build/leveldbutil dump db/" + c +
                    " | grep -v Comparator: | sed 's/^/    /'";
  if (std::system(cmd.c_str()) != 0) std::printf("    dump failed\n");
}

static leveldb::Status open_db(leveldb::DB** db, bool create,
                               bool error_if_exists = false) {
  leveldb::Options opt;
  opt.create_if_missing = create;
  opt.error_if_exists = error_if_exists;
  opt.compression = leveldb::kNoCompression;
  *db = nullptr;
  leveldb::Status s = leveldb::DB::Open(opt, "db", db);
  std::printf("  Open(create_if_missing=%d, error_if_exists=%d): %s\n",
              create, error_if_exists, s.ToString().c_str());
  return s;
}

static void put_group(leveldb::DB* db, char g) {
  for (int i = 1; i <= 3; i++) {
    std::string k = std::string(1, g) + std::to_string(i);
    db->Put(leveldb::WriteOptions(), k, "value-" + k);
  }
}

static void get_groups(leveldb::DB* db) {
  for (char g : {'a', 'b'}) {
    for (int i = 1; i <= 3; i++) {
      std::string k = std::string(1, g) + std::to_string(i), v;
      leveldb::Status s = db->Get(leveldb::ReadOptions(), k, &v);
      std::printf("  Get %s: [%s]%s\n", k.c_str(), s.ToString().c_str(),
                  s.ok() ? (" " + v).c_str() : "");
    }
  }
}

// Fresh db with keys a1..a3 in 000003.log.
static void fresh_db() {
  leveldb::DestroyDB("db", leveldb::Options());
  leveldb::DB* db;
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  leveldb::DB::Open(opt, "db", &db);
  put_group(db, 'a');
  delete db;
}

static void case_a() {
  std::printf("case a: second Open in the same process\n");
  fresh_db();
  leveldb::DB* db1;
  leveldb::DB* db2;
  open_db(&db1, false);
  list_files("before");
  open_db(&db2, false);
  list_files("after");
  // db1 keeps logging into the file it opened, now named LOG.old
  db1->CompactRange(nullptr, nullptr);
  list_files("after CompactRange on db1");
  show_log("LOG");
  show_log("LOG.old");
  std::printf("  another process opens while db1 is open:\n");
  exec_child();
  list_files("after child");
  delete db1;
}

static void case_b() {
  std::printf("case b1: fork() child opens while parent holds the db\n");
  fresh_db();
  leveldb::DB* db;
  open_db(&db, false);
  list_files("before");
  std::fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    leveldb::DB* child;
    std::printf("  child:");
    open_db(&child, false);
    std::fflush(stdout);
    _exit(0);
  }
  waitpid(pid, nullptr, 0);
  list_files("after");

  std::printf("case b2: fork()+exec() child opens while parent holds the db\n");
  exec_child();
  list_files("after");

  std::printf("case b3: parent opens and closes db/LOCK, then b2 again\n");
  read_file("db/LOCK");  // open(O_RDONLY) + close() in the parent
  exec_child();
  list_files("after");
  delete db;
}

static void case_c() {
  std::printf("case c: CURRENT removed, create_if_missing=false\n");
  fresh_db();
  unlink("db/CURRENT");
  list_files("before");
  leveldb::DB* db;
  open_db(&db, false);
  list_files("after");
  show_log();
}

static void case_d(bool compact_in_session) {
  std::printf("case %s: CURRENT removed, create_if_missing=true\n",
              compact_in_session ? "d2" : "d1");
  leveldb::DestroyDB("db", leveldb::Options());
  leveldb::DB* db;
  open_db(&db, true);
  put_group(db, 'a');
  if (compact_in_session) {
    // A goes to a table now, in the same session
    static_cast<leveldb::DBImpl*>(db)->TEST_CompactMemTable();
  } else {
    // A goes to a table when the next Open replays the log
    delete db;
    open_db(&db, false);
  }
  put_group(db, 'b');  // B stays in the current log
  delete db;
  list_files("prepared", true);
  dump_manifest();
  unlink("db/CURRENT");
  list_files("CURRENT removed", true);
  open_db(&db, true);
  list_files("after Open", true);
  show_log();
  dump_manifest();
  get_groups(db);
  delete db;
  if (!compact_in_session) {
    // The old MANIFEST-000004 survived: point CURRENT back at it
    std::string cur = read_file("db/CURRENT");
    write_file("db/CURRENT", "MANIFEST-000004\n");
    std::printf("  CURRENT -> MANIFEST-000004:\n");
    open_db(&db, false);
    write_file("db/CURRENT", cur);
  }
  std::printf("  open once more:\n");
  open_db(&db, false);
  list_files("after second Open", true);
  show_log();
  get_groups(db);
  delete db;
}

static void case_e() {
  std::printf("case e: CURRENT without trailing newline\n");
  fresh_db();
  std::string c = read_file("db/CURRENT");
  c.pop_back();
  write_file("db/CURRENT", c);
  list_files("before");
  leveldb::DB* db;
  open_db(&db, false);
  list_files("after");
  show_log();
}

static void case_f() {
  std::printf("case f: CURRENT names a missing MANIFEST\n");
  fresh_db();
  write_file("db/CURRENT", "MANIFEST-000099\n");
  list_files("before");
  leveldb::DB* db;
  open_db(&db, false);
  list_files("after");
  show_log();
}

static void case_g() {
  std::printf("case g: error_if_exists=true on an existing db\n");
  fresh_db();
  list_files("before");
  leveldb::DB* db;
  open_db(&db, true, true);
  list_files("after");
  show_log();
}

int main(int argc, char** argv) {
  prog = argv[0];
  std::string only = argc > 1 ? argv[1] : "";
  if (only == "child") {
    leveldb::DB* db;
    std::printf("  child:");
    if (open_db(&db, false).ok()) delete db;
    return 0;
  }
  if (only == "a") {  // used by the strace check of case a
    case_a();
    return 0;
  }
  case_a();
  case_b();
  case_c();
  case_d(false);
  case_d(true);
  case_e();
  case_f();
  case_g();
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  errs.cpp leveldb-1.23/build/libleveldb.a -o errs
rm -rf db && ./errs
# -> case a: second Open in the same process
# ->   Open(create_if_missing=0, error_if_exists=0): OK
# ->   files before: 000005.ldb(162) 000006.log(0) CURRENT(16) LOCK(0) LOG(324) LOG.old(140) MANIFEST-000004(77)
# ->   Open(create_if_missing=0, error_if_exists=0): IO error: lock db/LOCK: already held by process
# ->   files after: 000005.ldb(162) 000006.log(0) CURRENT(16) LOCK(0) LOG(0) LOG.old(324) MANIFEST-000004(77)
# ->   files after CompactRange on db1: 000007.log(0) 000009.ldb(162) CURRENT(16) LOCK(0) LOG(0) LOG.old(1140) MANIFEST-000004(150)
# ->   LOG.old: Recovering log #3
# ->   LOG.old: Level-0 table #5: started
# ->   LOG.old: Level-0 table #5: 162 bytes OK
# ->   LOG.old: Delete type=0 #3
# ->   LOG.old: Delete type=3 #2
# ->   LOG.old: Level-0 table #8: started
# ->   LOG.old: Level-0 table #8: 0 bytes OK
# ->   LOG.old: Delete type=0 #6
# ->   LOG.old: Manual compaction at level-0 from (begin) .. (end); will stop at 'a3' @ 3 : 1
# ->   LOG.old: Compacting 1@0 + 0@1 files
# ->   LOG.old: Generated table #9@0: 3 keys, 162 bytes
# ->   LOG.old: Compacted 1@0 + 0@1 files => 162 bytes
# ->   LOG.old: compacted to: files[ 0 1 0 0 0 0 0 ]
# ->   LOG.old: Delete type=2 #5
# ->   LOG.old: Manual compaction at level-0 from 'a3' @ 3 : 1 .. (end); will stop at (end)
# ->   another process opens while db1 is open:
# ->   child:  Open(create_if_missing=0, error_if_exists=0): OK
# ->   files after child: 000009.ldb(162) 000011.log(0) CURRENT(16) LOCK(0) LOG(181) LOG.old(0) MANIFEST-000010(90)
# -> case b1: fork() child opens while parent holds the db
# ->   Open(create_if_missing=0, error_if_exists=0): OK
# ->   files before: 000005.ldb(162) 000006.log(0) CURRENT(16) LOCK(0) LOG(324) LOG.old(140) MANIFEST-000004(77)
# ->   child:  Open(create_if_missing=0, error_if_exists=0): IO error: lock db/LOCK: already held by process
# ->   files after: 000005.ldb(162) 000006.log(0) CURRENT(16) LOCK(0) LOG(0) LOG.old(324) MANIFEST-000004(77)
# -> case b2: fork()+exec() child opens while parent holds the db
# ->   child:  Open(create_if_missing=0, error_if_exists=0): IO error: lock db/LOCK: Resource temporarily unavailable
# ->   files after: 000005.ldb(162) 000006.log(0) CURRENT(16) LOCK(0) LOG(0) LOG.old(0) MANIFEST-000004(77)
# -> case b3: parent opens and closes db/LOCK, then b2 again
# ->   child:  Open(create_if_missing=0, error_if_exists=0): OK
# ->   files after: 000005.ldb(162) 000008.log(0) CURRENT(16) LOCK(0) LOG(181) LOG.old(0) MANIFEST-000007(77)
# -> case c: CURRENT removed, create_if_missing=false
# ->   files before: 000003.log(96) LOCK(0) LOG(140) MANIFEST-000002(50)
# ->   Open(create_if_missing=0, error_if_exists=0): Invalid argument: db: does not exist (create_if_missing is false)
# ->   files after: 000003.log(96) LOCK(0) LOG(0) LOG.old(140) MANIFEST-000002(50)
# -> case d1: CURRENT removed, create_if_missing=true
# ->   Open(create_if_missing=1, error_if_exists=0): OK
# ->   Open(create_if_missing=0, error_if_exists=0): OK
# ->   files prepared: 000005.ldb(162,6e10fe9e) 000006.log(96,62009a6d) CURRENT(16,8ddd42ab) LOCK(0) LOG(324) LOG.old(140) MANIFEST-000004(77,12fa9168)
# ->   leveldbutil dump db/MANIFEST-000004 | grep -v Comparator:
# ->     --- offset 0; VersionEdit {
# ->     }
# ->     --- offset 35; VersionEdit {
# ->       LogNumber: 6
# ->       PrevLogNumber: 0
# ->       NextFile: 7
# ->       LastSeq: 3
# ->       AddFile: 0 5 162 'a1' @ 1 : 1 .. 'a3' @ 3 : 1
# ->     }
# ->   files CURRENT removed: 000005.ldb(162,6e10fe9e) 000006.log(96,62009a6d) LOCK(0) LOG(324) LOG.old(140) MANIFEST-000004(77,12fa9168)
# ->   Open(create_if_missing=1, error_if_exists=0): OK
# ->   files after Open: 000003.ldb(162,68ca28f7) 000007.log(0,00000000) CURRENT(16,e4121399) LOCK(0) LOG(464) LOG.old(324) MANIFEST-000002(77,372c4f49) MANIFEST-000004(77,12fa9168)
# ->   LOG: Creating DB db since it was missing.
# ->   LOG: Recovering log #6
# ->   LOG: Level-0 table #3: started
# ->   LOG: Level-0 table #3: 162 bytes OK
# ->   LOG: Delete type=2 #5
# ->   LOG: Delete type=0 #6
# ->   LOG: Delete type=3 #1
# ->   leveldbutil dump db/MANIFEST-000002 | grep -v Comparator:
# ->     --- offset 0; VersionEdit {
# ->     }
# ->     --- offset 35; VersionEdit {
# ->       LogNumber: 7
# ->       PrevLogNumber: 0
# ->       NextFile: 8
# ->       LastSeq: 6
# ->       AddFile: 0 3 162 'b1' @ 4 : 1 .. 'b3' @ 6 : 1
# ->     }
# ->   Get a1: [NotFound: ]
# ->   Get a2: [NotFound: ]
# ->   Get a3: [NotFound: ]
# ->   Get b1: [OK] value-b1
# ->   Get b2: [OK] value-b2
# ->   Get b3: [OK] value-b3
# ->   CURRENT -> MANIFEST-000004:
# ->   Open(create_if_missing=0, error_if_exists=0): Corruption: 1 missing files; e.g.: db/000005.ldb
# ->   open once more:
# ->   Open(create_if_missing=0, error_if_exists=0): OK
# ->   files after second Open: 000003.ldb(162,68ca28f7) 000009.log(0,00000000) CURRENT(16,5e43e0cf) LOCK(0) LOG(241) LOG.old(0) MANIFEST-000008(77,4adf8623)
# ->   LOG: Recovering log #7
# ->   LOG: Delete type=3 #4
# ->   LOG: Delete type=3 #2
# ->   LOG: Delete type=0 #7
# ->   Get a1: [NotFound: ]
# ->   Get a2: [NotFound: ]
# ->   Get a3: [NotFound: ]
# ->   Get b1: [OK] value-b1
# ->   Get b2: [OK] value-b2
# ->   Get b3: [OK] value-b3
# -> case d2: CURRENT removed, create_if_missing=true
# ->   Open(create_if_missing=1, error_if_exists=0): OK
# ->   files prepared: 000004.log(96,62009a6d) 000005.ldb(162,6e10fe9e) CURRENT(16,e4121399) LOCK(0) LOG(343) MANIFEST-000002(92,0e057623)
# ->   leveldbutil dump db/MANIFEST-000002 | grep -v Comparator:
# ->     --- offset 0; VersionEdit {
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
# ->       LastSeq: 3
# ->       AddFile: 2 5 162 'a1' @ 1 : 1 .. 'a3' @ 3 : 1
# ->     }
# ->   files CURRENT removed: 000004.log(96,62009a6d) 000005.ldb(162,6e10fe9e) LOCK(0) LOG(343) MANIFEST-000002(92,0e057623)
# ->   Open(create_if_missing=1, error_if_exists=0): OK
# ->   files after Open: 000003.ldb(162,68ca28f7) 000005.log(0,00000000) CURRENT(16,e4121399) LOCK(0) LOG(464) LOG.old(343) MANIFEST-000002(77,2f26fb80)
# ->   LOG: Creating DB db since it was missing.
# ->   LOG: Recovering log #4
# ->   LOG: Level-0 table #3: started
# ->   LOG: Level-0 table #3: 162 bytes OK
# ->   LOG: Delete type=3 #1
# ->   LOG: Delete type=0 #4
# ->   LOG: Delete type=2 #5
# ->   leveldbutil dump db/MANIFEST-000002 | grep -v Comparator:
# ->     --- offset 0; VersionEdit {
# ->     }
# ->     --- offset 35; VersionEdit {
# ->       LogNumber: 5
# ->       PrevLogNumber: 0
# ->       NextFile: 6
# ->       LastSeq: 6
# ->       AddFile: 0 3 162 'b1' @ 4 : 1 .. 'b3' @ 6 : 1
# ->     }
# ->   Get a1: [NotFound: ]
# ->   Get a2: [NotFound: ]
# ->   Get a3: [NotFound: ]
# ->   Get b1: [OK] value-b1
# ->   Get b2: [OK] value-b2
# ->   Get b3: [OK] value-b3
# ->   open once more:
# ->   Open(create_if_missing=0, error_if_exists=0): OK
# ->   files after second Open: 000003.ldb(162,68ca28f7) 000007.log(0,00000000) CURRENT(16,aa987245) LOCK(0) LOG(181) LOG.old(464) MANIFEST-000006(77,30c087d3)
# ->   LOG: Recovering log #5
# ->   LOG: Delete type=3 #2
# ->   LOG: Delete type=0 #5
# ->   Get a1: [NotFound: ]
# ->   Get a2: [NotFound: ]
# ->   Get a3: [NotFound: ]
# ->   Get b1: [OK] value-b1
# ->   Get b2: [OK] value-b2
# ->   Get b3: [OK] value-b3
# -> case e: CURRENT without trailing newline
# ->   files before: 000003.log(96) CURRENT(15) LOCK(0) LOG(140) MANIFEST-000002(50)
# ->   Open(create_if_missing=0, error_if_exists=0): Corruption: CURRENT file does not end with newline
# ->   files after: 000003.log(96) CURRENT(15) LOCK(0) LOG(0) LOG.old(140) MANIFEST-000002(50)
# -> case f: CURRENT names a missing MANIFEST
# ->   files before: 000003.log(96) CURRENT(16) LOCK(0) LOG(140) MANIFEST-000002(50)
# ->   Open(create_if_missing=0, error_if_exists=0): Corruption: CURRENT points to a non-existent file: NotFound: db/MANIFEST-000099: No such file or directory
# ->   files after: 000003.log(96) CURRENT(16) LOCK(0) LOG(0) LOG.old(140) MANIFEST-000002(50)
# -> case g: error_if_exists=true on an existing db
# ->   files before: 000003.log(96) CURRENT(16) LOCK(0) LOG(140) MANIFEST-000002(50)
# ->   Open(create_if_missing=1, error_if_exists=1): Invalid argument: db: exists (error_if_exists is true)
# ->   files after: 000003.log(96) CURRENT(16) LOCK(0) LOG(0) LOG.old(140) MANIFEST-000002(50)
```

</details>

<div align="center">

| Ca | Đổi gì | `Open` trả về | Kiểm ở đâu |
|:---|:---|:---|:---|
| a | Mở lần hai trong cùng process | `IO error: lock db/LOCK: already held by process` | `PosixLockTable` |
| b1 | Process con tạo bằng `fork()` mở | `IO error: lock db/LOCK: already held by process` | Con mang bản sao `PosixLockTable` của cha |
| b2 | Process con `fork()` rồi `exec()` mở | `IO error: lock db/LOCK: Resource temporarily unavailable` | `fcntl` trả `EAGAIN` |
| b3 | Cha mở rồi đóng thêm một fd tới `LOCK`, rồi làm như b2 | `OK` | Cha mất lock `fcntl` khi đóng fd (mục 3.4) |
| c | Xoá `CURRENT`, `create_if_missing=false` | `Invalid argument: db: does not exist (create_if_missing is false)` | [`db_impl.cc` dòng 313-316](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L313-L316) |
| d1, d2 | Xoá `CURRENT`, `create_if_missing=true` | `OK`, nhưng mất dữ liệu đã flush | Đoạn dưới |
| e | `CURRENT` thiếu `\n` cuối | `Corruption: CURRENT file does not end with newline` | [`version_set.cc` dòng 876-878](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L876-L878) |
| f | `CURRENT` trỏ tới MANIFEST-000099 không có | `Corruption: CURRENT points to a non-existent file: NotFound: ...` | [`version_set.cc` dòng 883-888](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L883-L888) |
| g | `error_if_exists=true` trên database đã có | `Invalid argument: db: exists (error_if_exists is true)` | [`db_impl.cc` dòng 318-321](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L318-L321) |

</div>

Ở mọi ca lỗi, `LOG` cũ thành `LOG.old` và có một `LOG` rỗng mới (mục 3.2). Ca f có hai nhãn lỗi vì `VersionSet::Recover` gói nguyên `Status` NotFound của lần mở MANIFEST vào sau dấu `:`.

Sau lần mở bị từ chối, ca a gọi `CompactRange(nullptr, nullptr)` trên `db1` để thấy `db1` vẫn ghi file, rồi mới cho process con mở. Các dòng `LOG.old` của ca a đọc như sau:

- **`LOG.old` là log của `db1`.** Lần mở bị từ chối đã đổi tên `LOG` của `db1` thành `LOG.old` ([`db/db_impl.cc` dòng 105-109](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L105-L109)). `db1` vẫn ghi vào fd cũ, nên các dòng mới của nó nằm trong `LOG.old`, và file này lên từ 324 tới 1140 byte. Process con lại đổi tên `LOG` rỗng đè lên `LOG.old`, nên log của `db1` mất khỏi thư mục (`LOG.old(0)`).
- **`Level-0 table #8: 0 bytes OK`.** `CompactRange` luôn chuyển memtable trước, kể cả khi memtable rỗng ([lsm.md mục 3.2](../lsm/lsm.md#32-chuyển-memtable-và-chặn-ghi)). Memtable rỗng không cho ra table nào, nên số 8 bị tiêu mà không có `000008.ldb` ([lsm.md mục 4.1](../lsm/lsm.md#41-ghi-memtable-thành-table)). Log mới là 7, nên log 6 bị xoá (`Delete type=0 #6`).
- **Hai dòng `Manual compaction at level-0`.** Chỉ L0 được compaction, vì `CompactRange` tìm level sâu nhất có file trước khi flush, và lúc đó chỉ L0 có file ([lsm.md mục 7.2](../lsm/lsm.md#72-bỏ-bản-cũ-và-bản-xoá)). Vòng đầu lấy `#5` và in key cuối của nó, `'a3' @ 3 : 1`. Vòng sau bắt đầu từ key đó, không còn file L0 nào trong dải, nên in `will stop at (end)` và dừng.
- **`Compacting 1@0 + 0@1 files`.** Dòng này ghi đầu vào của một compaction: `N@L` là N file ở level L, ở đây 1 file L0 và 0 file L1 ([`db/db_impl.cc` dòng 896-899](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L896-L899)). Compaction thủ công luôn đọc và ghi lại file, nên `#5` thành `#9` ở L1 dù chỉ có một file ([lsm.md mục 7.1](../lsm/lsm.md#71-chọn-compaction)). Số sau `@` trong `Generated table #9@0` cũng là level đầu vào, không phải level của file mới (`compacted to: files[ 0 1 0 0 0 0 0 ]`).

> **Lần mở thứ hai bị từ chối trong ca a vẫn làm `db1` mất lock.** Sau đó chương trình cho một process khác mở cùng database. Process đó mở thành công, rồi xoá `000007.log` và `MANIFEST-000004`, hai file mà `db1` đang ghi.

Strace dưới đây chạy riêng ca a và chỉ giữ các lời gọi trên `LOCK`. P1 là chương trình, P2 là process con sau `exec`.

<details>
<summary>Code</summary>

```python
# From "strace -f -o FILE -e trace=openat,close,fcntl,execve" output, keep the
# calls on db/LOCK fds, and name each PID P1, P2, ... in order of appearance.
# Run: python3 -I lockcheck.py < a.raw
import re, sys
names, fds = {}, {}
def who(pid):
    return names.setdefault(pid, f"P{len(names) + 1}")
for raw in sys.stdin:
    m = re.match(r"(\d+) +(\w+)\((.*)\) += (-?\d+)(.*)", raw.rstrip("\n"))
    if not m:
        continue
    pid, call, args, ret, rest = m.groups()
    if call == "execve":
        print(f"{who(pid)} execve({args.split(',')[0]}, ...) = {ret}")
        continue
    if call == "openat":
        if '"db/LOCK"' in args and int(ret) >= 0:
            fds[(pid, int(ret))] = True
            print(f"{who(pid)} openat(\"db/LOCK\", ...) = {ret}")
        continue
    fd = int(args.split(",")[0])
    if (pid, fd) not in fds:
        continue
    if call == "close":
        del fds[(pid, fd)]
    print(f"{who(pid)} {call}({args}) = {ret}{rest}")
```

</details>

<details>
<summary>Output</summary>

```bash
rm -rf db && strace -f -o a.raw -e trace=openat,close,fcntl,execve ./errs a > /dev/null
python3 -I lockcheck.py < a.raw
# -> P1 execve("./errs", ...) = 0
# -> P1 openat("db/LOCK", ...) = 4
# -> P1 fcntl(4, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> P1 fcntl(4, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> P1 close(4) = 0
# -> P1 openat("db/LOCK", ...) = 4
# -> P1 fcntl(4, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> P1 openat("db/LOCK", ...) = 8
# -> P1 close(8) = 0
# -> P2 execve("./errs", ...) = 0
# -> P2 openat("db/LOCK", ...) = 4
# -> P2 fcntl(4, F_SETLK, {l_type=F_WRLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> P2 fcntl(4, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> P2 close(4) = 0
# -> P1 fcntl(4, F_SETLK, {l_type=F_UNLCK, l_whence=SEEK_SET, l_start=0, l_len=0}) = 0
# -> P1 close(4) = 0
```

</details>

P1 lấy lock cho `db1` (`F_WRLCK`, trả 0). Lần mở thứ hai chỉ `openat` ra fd 8 rồi `close(8)`, không gọi `fcntl`, vì `PosixLockTable` đã chặn nó. `close(8)` làm P1 mất lock (mục 3.4), nên P2 lấy được lock trên cùng file trong khi `db1` vẫn mở. Ca b3 cho thấy không cần lần `Open` thứ hai: cha chỉ mở rồi đóng `LOCK` để đọc nội dung, và process con sau đó vẫn mở được database.

> **Mất `CURRENT` rồi mở với `create_if_missing=true` là mất dữ liệu đã flush, và `Open` vẫn trả `OK`.** Trong ca d1, nhóm key A đã nằm trong `000005.ldb`, nhóm B chỉ nằm trong log `000006.log`. Sau khi mở, `Get` nhóm A trả `NotFound`, nhóm B còn, và `000005.ldb` đã bị xoá khỏi đĩa.

Diễn biến của ca d1, theo source:

1. Không có `CURRENT`, nên `Recover` gọi `NewDB()` như với database mới ([`db/db_impl.cc` dòng 305-312](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L305-L312)). `NewDB` không nhìn các file đang có. Nó ghi MANIFEST-000001 với `LogNumber 0` và trỏ `CURRENT` tới đó ([dòng 181-214](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L181-L214)).
2. Version mới rỗng, nên phép đối chiếu table với thư mục không thấy thiếu gì. Mọi log có số từ `LogNumber` 0 trở lên đều được replay ([dòng 344-361](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L344-L361)), tức mọi `.log` còn trong thư mục. Nhóm B được flush thành `000003.ldb`.
3. `RemoveObsoleteFiles` thấy `000005.ldb` không thuộc version nào, nên xoá nó (`Delete type=2 #5`). MANIFEST-000004 cũ được giữ vì số 4 lớn hơn số MANIFEST mới là 2, nhưng trỏ `CURRENT` về nó thì nhận `Corruption: 1 missing files; e.g.: db/000005.ldb`.

Ca d2 làm A mất cả MANIFEST. Ở d2, A được flush trong lúc database đang mở, nên không có lần mở lại nào cấp MANIFEST mới. MANIFEST đang dùng vẫn là MANIFEST-000002, dài 92 byte, và ghi table A (`AddFile: 2 5 162`). Khi mất `CURRENT`, `NewDB` ghi MANIFEST-000001 với `NextFile 2` ([`db/db_impl.cc` dòng 185](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L185)). `VersionSet::Recover` đọc file đó và cấp số 2 cho MANIFEST mới, trùng tên file cũ ([`db/version_set.cc` dòng 974-975](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L974-L975)). `LogAndApply` mở MANIFEST-000002 bằng `O_TRUNC` ([`util/env_posix.cc` dòng 548](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L548)), nên file cũ bị ghi đè. File mới dài 77 byte và chỉ ghi table của B (`AddFile: 0 3 162`).

## 4. Mã hoá khoá và số

Mọi file của LevelDB ghi số theo hai cách: fixed-width và varint. Key trong memtable và table cũng không phải key người dùng đưa vào, mà là internal key: user key nối với 8 byte tag mang sequence number và loại thao tác. Mục 4.1 là hai cách ghi số. Mục 4.2 là internal key, mục 4.3 là thứ tự của nó, mục 4.4 là sequence number và snapshot.

### 4.1. Fixed-width và varint

Số fixed-width ghi đủ 4 byte (fixed32) hay 8 byte (fixed64), dù giá trị nhỏ. Byte thấp ghi trước (little-endian), theo quy ước ở đầu [`util/coding.h`](https://github.com/google/leveldb/blob/1.23/util/coding.h#L4-L8) và code ở [dòng 54-76](https://github.com/google/leveldb/blob/1.23/util/coding.h#L54-L76) cùng file. LevelDB dùng fixed cho tag của internal key (mục 4.2), cho sequence và số thao tác trong header của `WriteBatch` (mục 5.1), và cho CRC trong header record log (mục 5.2).

Varint ghi 7 bit dữ liệu mỗi byte, nhóm 7 bit thấp nhất trước. Bit cao `0x80` bật nghĩa là còn byte sau ([`util/coding.cc` dòng 21-64](https://github.com/google/leveldb/blob/1.23/util/coding.cc#L21-L64)). Với $B_0$ là byte đầu tiên trên đĩa và $k$ là số byte, giá trị là:

$$v = \sum_{i=0}^{k-1} \left( B_i \wedge \texttt{0x7F} \right) \cdot 2^{\,7i}$$

Số byte là $\lceil b/7 \rceil$, với $b$ là số bit có nghĩa của $v > 0$ (`VarintLength`, [dòng 77-84](https://github.com/google/leveldb/blob/1.23/util/coding.cc#L77-L84)). Varint32 dài tối đa $\lceil 32/7 \rceil = 5$ byte, varint64 tối đa $\lceil 64/7 \rceil = 10$ byte. Chuỗi được ghi bằng varint32 độ dài rồi tới các byte của chuỗi (`PutLengthPrefixedSlice`). LevelDB dùng varint cho độ dài key và value, và cho các số trong MANIFEST (mục 6).

Chương trình dưới đây ghi một loạt giá trị bằng `PutFixed32`, `PutFixed64`, `PutVarint32` và `PutVarint64`, rồi in từng byte. Các giá trị nằm hai bên mỗi ngưỡng $2^{7}$, $2^{14}$, $2^{21}$, $2^{28}$. Một script Python không dùng code LevelDB mã hoá lại cùng giá trị, so từng byte, và in thêm cách SQLite mã hoá giá trị đó.

<details>
<summary>Code (varint.cpp)</summary>

```cpp
// Encode numbers with LevelDB's fixed-width and varint helpers (util/coding.h)
// and print each encoding as hex with its length. check.py re-encodes the same
// numbers without LevelDB code and compares byte by byte.
// No table is created, so options.compression does not apply.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//   -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//   varint.cpp leveldb-1.23/build/libleveldb.a -o varint && ./varint
#include <cinttypes>
#include <cstdio>
#include <string>

#include "util/coding.h"

static std::string to_hex(const std::string& s) {
  std::string out;
  char buf[4];
  for (unsigned char c : s) {
    std::snprintf(buf, sizeof(buf), "%s%02x", out.empty() ? "" : " ", c);
    out += buf;
  }
  return out;
}

static void show(const char* kind, uint64_t v, const std::string& enc,
                 int len) {
  std::printf("%-8s %20" PRIu64 " %#18" PRIx64 " len=%-2d %s\n", kind, v, v,
              len, to_hex(enc).c_str());
}

int main() {
  const uint32_t f32[] = {1, 0x12345678};
  for (uint32_t v : f32) {
    std::string s;
    leveldb::PutFixed32(&s, v);
    show("fixed32", v, s, static_cast<int>(s.size()));
  }
  {
    uint64_t v = 0x0102030405060708ull;
    std::string s;
    leveldb::PutFixed64(&s, v);
    show("fixed64", v, s, static_cast<int>(s.size()));
  }
  const uint32_t v32[] = {0,       1,        127,           128,
                          300,     16383,    16384,         2097151,
                          2097152, (1u << 28) - 1, 1u << 28, 0xffffffffu};
  for (uint32_t v : v32) {
    std::string s;
    leveldb::PutVarint32(&s, v);
    show("varint32", v, s, leveldb::VarintLength(v));
  }
  const uint64_t v64[] = {1ull << 35, (1ull << 56) - 1, ~0ull};
  for (uint64_t v : v64) {
    std::string s;
    leveldb::PutVarint64(&s, v);
    show("varint64", v, s, leveldb::VarintLength(v));
  }
  return 0;
}
```

</details>

<details>
<summary>Code (check.py)</summary>

```python
# Re-encode every number printed by ./varint without LevelDB code, compare
# the bytes and the length, and add the SQLite varint of the same number.
# Run: ./varint > varint.txt && python3 -I check.py varint.txt
import sys


def fixed(v, n):
    # little-endian, n bytes
    return bytes((v >> (8 * i)) & 0xff for i in range(n))


def leveldb_varint(v):
    # 7 bits per byte, low group first, high bit = more bytes follow
    out = bytearray()
    while v >= 0x80:
        out.append((v & 0x7f) | 0x80)
        v >>= 7
    out.append(v)
    return bytes(out)


def sqlite_varint(v):
    # big-endian 7-bit groups, high bit = more bytes follow;
    # the 9th byte (if any) carries a full 8 bits
    if v >> 56:
        out = [v & 0xff]
        v >>= 8
        for _ in range(8):
            out.append((v & 0x7f) | 0x80)
            v >>= 7
        return bytes(reversed(out))
    groups = []
    while True:
        groups.append(v & 0x7f)
        v >>= 7
        if v == 0:
            break
    groups.reverse()
    return bytes([g | 0x80 for g in groups[:-1]] + [groups[-1]])


def hx(b):
    return " ".join("%02x" % x for x in b)


ok = 0
lines = open(sys.argv[1]).read().splitlines()
for line in lines:
    f = line.split()
    kind, v, length = f[0], int(f[1]), int(f[3][4:])
    got = bytes.fromhex("".join(f[4:]))
    if kind == "fixed32":
        mine = fixed(v, 4)
    elif kind == "fixed64":
        mine = fixed(v, 8)
    else:
        mine = leveldb_varint(v)
    same = mine == got and len(got) == length
    ok += same
    sq = hx(sqlite_varint(v)) if kind.startswith("varint") else "-"
    print("%-8s %20d %-8s sqlite=%s" % (kind, v, "match" if same else "MISMATCH", sq))
print("%d/%d match" % (ok, len(lines)))
# 5004 is the payload size "a7 0c" in the SQLite storage note hexdump
print("sqlite 5004 -> %s" % hx(sqlite_varint(5004)))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  varint.cpp leveldb-1.23/build/libleveldb.a -o varint
./varint | tee varint.txt
# -> fixed32                     1                0x1 len=4  01 00 00 00
# -> fixed32             305419896         0x12345678 len=4  78 56 34 12
# -> fixed64     72623859790382856  0x102030405060708 len=8  08 07 06 05 04 03 02 01
# -> varint32                    0                  0 len=1  00
# -> varint32                    1                0x1 len=1  01
# -> varint32                  127               0x7f len=1  7f
# -> varint32                  128               0x80 len=2  80 01
# -> varint32                  300              0x12c len=2  ac 02
# -> varint32                16383             0x3fff len=2  ff 7f
# -> varint32                16384             0x4000 len=3  80 80 01
# -> varint32              2097151           0x1fffff len=3  ff ff 7f
# -> varint32              2097152           0x200000 len=4  80 80 80 01
# -> varint32            268435455          0xfffffff len=4  ff ff ff 7f
# -> varint32            268435456         0x10000000 len=5  80 80 80 80 01
# -> varint32           4294967295         0xffffffff len=5  ff ff ff ff 0f
# -> varint64          34359738368        0x800000000 len=6  80 80 80 80 80 01
# -> varint64    72057594037927935   0xffffffffffffff len=8  ff ff ff ff ff ff ff 7f
# -> varint64 18446744073709551615 0xffffffffffffffff len=10 ff ff ff ff ff ff ff ff ff 01
python3 -I check.py varint.txt
# -> fixed32                     1 match    sqlite=-
# -> fixed32             305419896 match    sqlite=-
# -> fixed64     72623859790382856 match    sqlite=-
# -> varint32                    0 match    sqlite=00
# -> varint32                    1 match    sqlite=01
# -> varint32                  127 match    sqlite=7f
# -> varint32                  128 match    sqlite=81 00
# -> varint32                  300 match    sqlite=82 2c
# -> varint32                16383 match    sqlite=ff 7f
# -> varint32                16384 match    sqlite=81 80 00
# -> varint32              2097151 match    sqlite=ff ff 7f
# -> varint32              2097152 match    sqlite=81 80 80 00
# -> varint32            268435455 match    sqlite=ff ff ff 7f
# -> varint32            268435456 match    sqlite=81 80 80 80 00
# -> varint32           4294967295 match    sqlite=8f ff ff ff 7f
# -> varint64          34359738368 match    sqlite=81 80 80 80 80 00
# -> varint64    72057594037927935 match    sqlite=ff ff ff ff ff ff ff 7f
# -> varint64 18446744073709551615 match    sqlite=ff ff ff ff ff ff ff ff ff
# -> 18/18 match
# -> sqlite 5004 -> a7 0c
```

</details>

Đọc output:

- `18/18 match`: script ra đúng từng byte và đúng độ dài của cả 18 giá trị.
- Fixed ghi đủ byte: `fixed32 1` là `01 00 00 00`, và `0x12345678` là `78 56 34 12`.
- $300 = 2 \cdot 128 + 44$. Byte đầu là $44 + 128 = 172$, tức `ac`, byte sau là `02`. Đọc lại theo công thức: $44 + 2 \cdot 128 = 300$.
- Độ dài tăng đúng ở 128, 16384, 2097152 và $2^{28}$. Giá trị ngay dưới ngưỡng, $2^{7k} - 1$, là toàn bit 1: `7f`, `ff 7f`, `ff ff 7f`.
- $2^{32} - 1$ có byte cuối `0f`, vì sau bốn nhóm 7 bit chỉ còn $32 - 28 = 4$ bit. $2^{64} - 1$ có $64 = 9 \cdot 7 + 1$ bit, nên cần 10 byte, byte cuối là `01`.

Các phép tính ở trên:

```bash
python3 - <<'EOF'
import math
print(math.ceil(32 / 7), math.ceil(64 / 7))
print(2**7, 2**14, 2**21, 2**28)
print(divmod(300, 128), 44 + 128, hex(44 + 128), 44 + 2 * 128)
print(32 - 4 * 7, 9 * 7 + 1)
EOF
# -> 5 10
# -> 128 16384 2097152 268435456
# -> (2, 44) 172 0xac 300
# -> 4 64
```

Varint của SQLite cũng mang 7 bit một byte, nhưng nhóm **cao** đứng trước, và byte thứ 9 mang đủ 8 bit nên dài tối đa 9 byte ([note storage của SQLite, mục 7](../../sqlite/storage/storage.md#7-varint-variable-length-integer)). Bảng dưới lấy từ output.

<div align="center">

| Giá trị | LevelDB | SQLite |
|---:|:---|:---|
| 128 | `80 01` | `81 00` |
| 300 | `ac 02` | `82 2c` |
| $2^{14} - 1$ | `ff 7f` | `ff 7f` |
| $2^{32} - 1$ | `ff ff ff ff 0f` | `8f ff ff ff 7f` |
| $2^{64} - 1$ | 9 byte `ff`, rồi `01` | 9 byte `ff` |

</div>

Với 300, hai bên có cùng hai nhóm 7 bit (`2` và `0x2c`), nhưng thứ tự ngược nhau và cờ `0x80` nằm ở byte khác nhau. Giá trị toàn bit 1 như $2^{14} - 1$ cho cùng chuỗi byte, vì nhóm nào cũng là `7f`.

Bộ đọc varint đọc tới byte có bit cao tắt. Vòng lặp của nó dừng ở một trong ba chỗ: gặp byte kết thúc, hết input, hay đã đọc đủ số byte tối đa. Giới hạn là `shift <= 28` cho 32 bit ([`util/coding.cc` dòng 86-102](https://github.com/google/leveldb/blob/1.23/util/coding.cc#L86-L102)) và `shift <= 63` cho 64 bit ([dòng 116-131](https://github.com/google/leveldb/blob/1.23/util/coding.cc#L116-L131)). Hai trường hợp sau làm `GetVarint32` và `GetVarint64` trả `false`, không ghi kết quả và không dời input ([dòng 104-114](https://github.com/google/leveldb/blob/1.23/util/coding.cc#L104-L114)).

Chương trình dưới đây đưa vào bộ đọc các chuỗi cụt, chuỗi quá dài, chuỗi không tối giản, và chuỗi có byte cuối mang bit vượt 32 hay 64 bit. Biến kết quả được gán `0xdeadbeef` trước, để thấy hàm có ghi vào hay không.

<details>
<summary>Code</summary>

```cpp
// Feed GetVarint32 / GetVarint64 (util/coding.cc) with truncated, overlong and
// out-of-range inputs and print the return value, the decoded number and how
// many input bytes remain.
// No table is created, so options.compression does not apply.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//   -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//   varint_err.cpp leveldb-1.23/build/libleveldb.a -o varint_err && ./varint_err
#include <cinttypes>
#include <cstdio>
#include <string>

#include "util/coding.h"

static std::string from_hex(const char* h) {
  std::string out;
  unsigned b;
  int n;
  while (std::sscanf(h, " %2x%n", &b, &n) == 1) {
    out.push_back(static_cast<char>(b));
    h += n;
  }
  return out;
}

static void try32(const char* h) {
  std::string buf = from_hex(h);
  leveldb::Slice in(buf);
  uint32_t v = 0xdeadbeef;
  bool ok = leveldb::GetVarint32(&in, &v);
  std::printf("GetVarint32 [%s] -> %-5s value=%" PRIu32 " (%#" PRIx32
              ") left=%zu/%zu\n",
              h, ok ? "true" : "false", v, v, in.size(), buf.size());
}

static void try64(const char* h) {
  std::string buf = from_hex(h);
  leveldb::Slice in(buf);
  uint64_t v = 0xdeadbeef;
  bool ok = leveldb::GetVarint64(&in, &v);
  std::printf("GetVarint64 [%s] -> %-5s value=%" PRIu64 " (%#" PRIx64
              ") left=%zu/%zu\n",
              h, ok ? "true" : "false", v, v, in.size(), buf.size());
}

int main() {
  // value left untouched on failure is printed as 0xdeadbeef
  try32("ac 02 ff");
  try32("80");
  try32("ff ff");
  try64("80");
  try64("ff ff");
  try32("ff ff ff ff ff 01");
  try64("ff ff ff ff ff 01");
  try32("80 00");
  try32("ff ff ff ff 0f");
  try32("ff ff ff ff 1f");
  try32("80 80 80 80 10");
  try32("80 80 80 80 7f");
  try64("ff ff ff ff ff ff ff ff ff 01");
  try64("ff ff ff ff ff ff ff ff ff 7f");
  try64("80 80 80 80 80 80 80 80 80 02");
  try64("ff ff ff ff ff ff ff ff ff ff 01");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  varint_err.cpp leveldb-1.23/build/libleveldb.a -o varint_err
./varint_err
# -> GetVarint32 [ac 02 ff] -> true  value=300 (0x12c) left=1/3
# -> GetVarint32 [80] -> false value=3735928559 (0xdeadbeef) left=1/1
# -> GetVarint32 [ff ff] -> false value=3735928559 (0xdeadbeef) left=2/2
# -> GetVarint64 [80] -> false value=3735928559 (0xdeadbeef) left=1/1
# -> GetVarint64 [ff ff] -> false value=3735928559 (0xdeadbeef) left=2/2
# -> GetVarint32 [ff ff ff ff ff 01] -> false value=3735928559 (0xdeadbeef) left=6/6
# -> GetVarint64 [ff ff ff ff ff 01] -> true  value=68719476735 (0xfffffffff) left=0/6
# -> GetVarint32 [80 00] -> true  value=0 (0) left=0/2
# -> GetVarint32 [ff ff ff ff 0f] -> true  value=4294967295 (0xffffffff) left=0/5
# -> GetVarint32 [ff ff ff ff 1f] -> true  value=4294967295 (0xffffffff) left=0/5
# -> GetVarint32 [80 80 80 80 10] -> true  value=0 (0) left=0/5
# -> GetVarint32 [80 80 80 80 7f] -> true  value=4026531840 (0xf0000000) left=0/5
# -> GetVarint64 [ff ff ff ff ff ff ff ff ff 01] -> true  value=18446744073709551615 (0xffffffffffffffff) left=0/10
# -> GetVarint64 [ff ff ff ff ff ff ff ff ff 7f] -> true  value=18446744073709551615 (0xffffffffffffffff) left=0/10
# -> GetVarint64 [80 80 80 80 80 80 80 80 80 02] -> true  value=0 (0) left=0/10
# -> GetVarint64 [ff ff ff ff ff ff ff ff ff ff 01] -> false value=3735928559 (0xdeadbeef) left=11/11
```

</details>

<div align="center">

| Đầu vào | Kết quả | Lý do |
|:---|:---|:---|
| `80`, `ff ff` | `false`, input giữ nguyên | Hết input khi bit cao còn bật |
| `ff ff ff ff ff 01` cho varint32 | `false` | Byte thứ 5 vẫn bật bit cao, varint32 tối đa 5 byte |
| 10 byte `ff` rồi `01` cho varint64 | `false` | Varint64 tối đa 10 byte |
| `80 00` | `true`, giá trị 0 | Không đòi mã hoá tối giản |
| `80 80 80 80 10` | `true`, giá trị 0 | Byte thứ 5 dịch trái 28 bit trên `uint32_t`, bit vượt bit 31 bị bỏ |
| 9 byte `80` rồi `02` cho varint64 | `true`, giá trị 0 | Như trên, ở byte thứ 10 với `shift = 63` |

</div>

> **Bộ đọc varint chỉ bắt chuỗi cụt và chuỗi quá dài.** Chuỗi `80 80 80 80 10` là cách mã hoá $2^{32}$, nhưng được đọc thành 0 mà vẫn trả `true`. Lớp bảo vệ chống byte hỏng là CRC32C: của record log (mục 5.2), và của block trong table khi bật `verify_checksums` (mục 4.3).

### 4.2. Internal key

Memtable và table không lưu user key trần. Mỗi entry mang một internal key: user key nối với 8 byte tag. Tag gói sequence number và loại thao tác vào một số 64 bit, ghi bằng fixed64 ([`db/dbformat.cc` dòng 15-24](https://github.com/google/leveldb/blob/1.23/db/dbformat.cc#L15-L24)):

$$\text{tag} = (\text{sequence} \ll 8) \mid \text{type}$$

- `type` là `kTypeValue` (1) cho `Put` và `kTypeDeletion` (0) cho `Delete` ([`db/dbformat.h` dòng 51-54](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L51-L54)). Comment ở đó cấm đổi hai giá trị này, vì chúng nằm trong dữ liệu trên đĩa.
- `sequence` còn 56 bit, nên lớn nhất là `kMaxSequenceNumber` $= 2^{56} - 1$ ([dòng 65-67](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L65-L67)).
- `Delete` không xoá gì ngay. Nó ghi thêm một internal key type 0, gọi là bản xoá. Bản cũ của key chỉ biến mất khi compaction viết lại file chứa nó ([lsm.md mục 7.2](../lsm/lsm.md#72-bỏ-bản-cũ-và-bản-xoá)).

Chương trình dưới đây dựng ba internal key, in byte của từng key, tách user key và tag. Sau đó nó cho `ParseInternalKey` đọc ba key sai cách: ngắn hơn 8 byte, có byte type bằng 2, và có user key rỗng.

<details>
<summary>Code</summary>

```cpp
// Build internal keys (db/dbformat.h), print Encode() as hex, split it into
// user key and the 8-byte tag, decode the tag as (sequence << 8) | type, then
// feed ParseInternalKey a key shorter than 8 bytes and a key with type 2.
// No table is created, so options.compression does not apply.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//   -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//   ikey.cpp leveldb-1.23/build/libleveldb.a -o ikey && ./ikey
#include <cinttypes>
#include <cstdio>
#include <string>

#include "db/dbformat.h"
#include "util/coding.h"

static std::string to_hex(const leveldb::Slice& s) {
  std::string out;
  char buf[4];
  for (size_t i = 0; i < s.size(); i++) {
    std::snprintf(buf, sizeof(buf), "%s%02x", i ? " " : "",
                  static_cast<unsigned char>(s[i]));
    out += buf;
  }
  return out;
}

static void show(const leveldb::InternalKey& k) {
  leveldb::Slice enc = k.Encode();
  leveldb::Slice user(enc.data(), enc.size() - 8);
  leveldb::Slice tag(enc.data() + enc.size() - 8, 8);
  uint64_t num = leveldb::DecodeFixed64(tag.data());
  std::printf("encode  [%s] (%zu bytes)\n", to_hex(enc).c_str(), enc.size());
  std::printf("  user  [%s] \"%s\"\n", to_hex(user).c_str(),
              user.ToString().c_str());
  std::printf("  tag   [%s] = %#018" PRIx64 " -> seq=%" PRIu64 " type=%u\n",
              to_hex(tag).c_str(), num, num >> 8,
              static_cast<unsigned>(num & 0xff));
  std::printf("  DebugString: %s\n", k.DebugString().c_str());
}

static void parse(const char* label, const std::string& raw) {
  // sentinel values show whether ParseInternalKey wrote the fields
  leveldb::ParsedInternalKey p("?", 999, leveldb::kTypeDeletion);
  bool ok = leveldb::ParseInternalKey(raw, &p);
  std::printf("ParseInternalKey %-19s [%s] -> %s seq=%" PRIu64
              " type=%d user=\"%s\"\n",
              label, to_hex(raw).c_str(), ok ? "true" : "false", p.sequence,
              static_cast<int>(p.type), p.user_key.ToString().c_str());
}

int main() {
  std::printf("kMaxSequenceNumber = %" PRIu64 " = %#" PRIx64 "\n",
              leveldb::kMaxSequenceNumber, leveldb::kMaxSequenceNumber);
  std::printf("kTypeDeletion=%d kTypeValue=%d kValueTypeForSeek=%d\n",
              leveldb::kTypeDeletion, leveldb::kTypeValue,
              leveldb::kValueTypeForSeek);
  show(leveldb::InternalKey("abc", 5, leveldb::kTypeValue));
  show(leveldb::InternalKey("abc", 7, leveldb::kTypeDeletion));
  show(leveldb::InternalKey("abc", leveldb::kMaxSequenceNumber,
                            leveldb::kValueTypeForSeek));

  parse("good (abc,5,1)",
        leveldb::InternalKey("abc", 5, leveldb::kTypeValue).Encode().ToString());
  parse("7 bytes", std::string("\x01\x05\x00\x00\x00\x00\x00", 7));
  std::string bad_type = "abc";
  leveldb::PutFixed64(&bad_type, (5ull << 8) | 2);
  parse("type 2", bad_type);
  std::string empty_user;
  leveldb::PutFixed64(&empty_user, (5ull << 8) | 1);
  parse("8 bytes, empty key", empty_user);
  leveldb::InternalKey bad;
  bad.DecodeFrom(bad_type);
  std::printf("InternalKey::DebugString of type-2 key: %s\n",
              bad.DebugString().c_str());
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  ikey.cpp leveldb-1.23/build/libleveldb.a -o ikey
./ikey
# -> kMaxSequenceNumber = 72057594037927935 = 0xffffffffffffff
# -> kTypeDeletion=0 kTypeValue=1 kValueTypeForSeek=1
# -> encode  [61 62 63 01 05 00 00 00 00 00 00] (11 bytes)
# ->   user  [61 62 63] "abc"
# ->   tag   [01 05 00 00 00 00 00 00] = 0x0000000000000501 -> seq=5 type=1
# ->   DebugString: 'abc' @ 5 : 1
# -> encode  [61 62 63 00 07 00 00 00 00 00 00] (11 bytes)
# ->   user  [61 62 63] "abc"
# ->   tag   [00 07 00 00 00 00 00 00] = 0x0000000000000700 -> seq=7 type=0
# ->   DebugString: 'abc' @ 7 : 0
# -> encode  [61 62 63 01 ff ff ff ff ff ff ff] (11 bytes)
# ->   user  [61 62 63] "abc"
# ->   tag   [01 ff ff ff ff ff ff ff] = 0xffffffffffffff01 -> seq=72057594037927935 type=1
# ->   DebugString: 'abc' @ 72057594037927935 : 1
# -> ParseInternalKey good (abc,5,1)      [61 62 63 01 05 00 00 00 00 00 00] -> true seq=5 type=1 user="abc"
# -> ParseInternalKey 7 bytes             [01 05 00 00 00 00 00] -> false seq=999 type=0 user="?"
# -> ParseInternalKey type 2              [61 62 63 02 05 00 00 00 00 00 00] -> false seq=5 type=2 user="abc"
# -> ParseInternalKey 8 bytes, empty key  [01 05 00 00 00 00 00 00] -> true seq=5 type=1 user=""
# -> InternalKey::DebugString of type-2 key: (bad)abc\x02\x05\x00\x00\x00\x00\x00\x00
```

</details>

Bảng trường của key `'abc' @ 5 : 1`, đọc từ dòng `encode` đầu tiên:

<div align="center">

| Offset | Độ dài (byte) | Byte | Trường | Bên đọc kiểm |
|---:|---:|:---|:---|:---|
| 0 | 3 | `61 62 63` | User key `abc` | Không kiểm. Độ dài bằng độ dài internal key trừ 8 |
| 3 | 1 | `01` | Type, byte thấp nhất của tag | Type không quá 1 |
| 4 | 7 | `05 00 00 00 00 00 00` | Sequence 5, byte thấp trước | Không kiểm |

</div>

Internal key không tự ghi độ dài. Cấu trúc chứa nó ghi độ dài ở trước: entry của memtable ([memtable.md mục 3](memtable/memtable.md#3-định-dạng-entry)) và entry của block ([sstable.md mục 4.1](sstable/sstable.md#41-entry-và-prefix-compression)).

Đọc output:

- Tag little-endian nên byte type đứng ngay sau user key, rồi tới 7 byte sequence. `DecodeFixed64` đọc lại tag thành `0x501`: dịch phải 8 bit ra sequence 5, lấy 8 bit thấp ra type 1.
- Key `'abc' @ 72057594037927935 : 1` có tag `0xffffffffffffff01`, tag lớn nhất có thể với type 1. Mục 4.3 cho thấy key này đứng trước mọi internal key khác của `abc`.
- `ParseInternalKey` chỉ kiểm hai điều: đủ 8 byte, và type không quá `kTypeValue` ([`db/dbformat.h` dòng 171-181](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L171-L181)). Key 7 byte bị từ chối trước khi hàm ghi gì, nên các trường giữ giá trị chương trình đặt sẵn (`seq=999`).
- Key type 2 bị từ chối sau khi các trường đã được ghi. Comment ở [dòng 88-91](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L88-L91) nói kết quả lúc đó không xác định, nên không được dùng.
- User key rỗng là hợp lệ: 8 byte tag là đủ.

### 4.3. Thứ tự của internal key

`InternalKeyComparator` xếp internal key theo user key tăng dần, dùng comparator của người dùng. Cùng user key thì xếp theo tag đọc thành số 64 bit, **giảm dần** ([`db/dbformat.cc` dòng 47-63](https://github.com/google/leveldb/blob/1.23/db/dbformat.cc#L47-L63)). Tag giảm dần nghĩa là sequence giảm dần, nên bản mới nhất của một key luôn đứng đầu nhóm của key đó.

Nhờ thứ tự này, đọc một key ở sequence $s$ chỉ cần một lần tìm cận dưới (lower bound): tìm entry đầu tiên không nhỏ hơn $(\text{key}, s)$. Entry tìm được là bản mới nhất có sequence không quá $s$. Nếu nó thuộc user key khác thì key không có bản nào nhìn thấy được ở sequence $s$.

Key tra cứu do `LookupKey` dựng ([`db/dbformat.cc` dòng 117-134](https://github.com/google/leveldb/blob/1.23/db/dbformat.cc#L117-L134)), với $u$ là độ dài user key:

$$
\begin{aligned}
&\texttt{varint32} && u + 8 \\
&\texttt{char[u]} && \texttt{user key} \\
&\texttt{fixed64} && (s \ll 8) \mid \texttt{kValueTypeForSeek}
\end{aligned}
$$

`memtable_key()` là cả chuỗi, dùng để tìm trong memtable. `internal_key()` bỏ varint đầu, dùng để tìm trong table. Comment layout trong `db/dbformat.h` gọi trường đầu là độ dài user key ([dòng 206-207](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L206-L207)), nhưng code ghi `usize + 8`, tức độ dài internal key ([`db/dbformat.cc` dòng 127](https://github.com/google/leveldb/blob/1.23/db/dbformat.cc#L127)).

Type trong key tra cứu là `kValueTypeForSeek`, bằng `kTypeValue`, type lớn nhất ([`db/dbformat.h` dòng 55-61](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L55-L61)). Cùng sequence $s$, tag của key tra cứu vì thế không nhỏ hơn tag của entry nào. Theo thứ tự giảm dần, key tra cứu đứng trước hay bằng mọi entry ở sequence $s$, nên cận dưới không bỏ sót entry nào ở đúng $s$. Dùng type 0 thì một `Put` ở đúng sequence $s$ có tag lớn hơn, đứng trước key tra cứu, và bị bỏ qua.

Chương trình dưới đây xáo 9 internal key, sắp lại bằng `InternalKeyComparator`, và so với thứ tự byte thường (`memcmp`). Sau đó nó tìm cận dưới của `LookupKey("b", s)` với $s$ lần lượt là 6, 9, 7, 5, 4, 1, và của một key tra cứu dùng type 0.

<details>
<summary>Code</summary>

```cpp
// Sort shuffled internal keys with InternalKeyComparator(BytewiseComparator()),
// then find where LookupKey("b", s) lands with a lower-bound search, and show
// why the lookup tag uses kValueTypeForSeek (type 1) instead of type 0.
// No table is created, so options.compression does not apply.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//   -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//   order.cpp leveldb-1.23/build/libleveldb.a -o order && ./order
#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "db/dbformat.h"
#include "leveldb/comparator.h"
#include "util/coding.h"

using leveldb::kTypeDeletion;
using leveldb::kTypeValue;

static std::string to_hex(const leveldb::Slice& s) {
  std::string out;
  char buf[4];
  for (size_t i = 0; i < s.size(); i++) {
    std::snprintf(buf, sizeof(buf), "%s%02x", i ? " " : "",
                  static_cast<unsigned char>(s[i]));
    out += buf;
  }
  return out;
}

static std::string name(const leveldb::Slice& ikey) {
  leveldb::ParsedInternalKey p("?", 0, kTypeDeletion);
  leveldb::ParseInternalKey(ikey, &p);
  char buf[64];
  std::snprintf(buf, sizeof(buf), "(%s,%" PRIu64 ",%s)",
                p.user_key.ToString().c_str(), p.sequence,
                p.type == kTypeValue ? "val" : "del");
  return buf;
}

int main() {
  const leveldb::InternalKeyComparator icmp(leveldb::BytewiseComparator());
  struct entry {
    const char* user;
    uint64_t seq;
    leveldb::ValueType type;
  };
  const entry in[] = {{"a", 1, kTypeValue},    {"a", 3, kTypeDeletion},
                  {"a", 4, kTypeValue},    {"b", 2, kTypeValue},
                  {"b", 5, kTypeDeletion}, {"b", 6, kTypeValue},
                  {"b", 8, kTypeValue},    {"c", 7, kTypeValue},
                  {"c", 9, kTypeDeletion}};
  std::vector<std::string> keys;
  for (const entry& e : in) {
    keys.push_back(leveldb::InternalKey(e.user, e.seq, e.type).Encode()
                       .ToString());
  }
  // Fisher-Yates with mt19937 (fully specified), seed 42
  std::mt19937 rng(42);
  for (size_t i = keys.size() - 1; i > 0; i--) {
    std::swap(keys[i], keys[rng() % (i + 1)]);
  }
  std::printf("shuffled:");
  for (const std::string& k : keys) std::printf(" %s", name(k).c_str());
  std::printf("\n");

  // for contrast: plain memcmp order of the encoded bytes
  std::vector<std::string> raw = keys;
  std::sort(raw.begin(), raw.end());
  std::printf("bytewise:");
  for (const std::string& k : raw) std::printf(" %s", name(k).c_str());
  std::printf("\n");

  auto less = [&](const std::string& x, const std::string& y) {
    return icmp.Compare(x, y) < 0;
  };
  std::sort(keys.begin(), keys.end(), less);
  std::printf("sorted:\n");
  for (size_t i = 0; i < keys.size(); i++) {
    std::printf("  [%zu] %-12s tag=%#06" PRIx64 "  [%s]\n", i,
                name(keys[i]).c_str(),
                leveldb::DecodeFixed64(keys[i].data() + keys[i].size() - 8),
                to_hex(keys[i]).c_str());
  }

  auto seek = [&](const std::string& target) {
    return std::lower_bound(keys.begin(), keys.end(), target, less) -
           keys.begin();
  };
  auto report = [&](const char* label, const std::string& target) {
    size_t i = seek(target);
    std::printf("%-24s -> [%zu] %s\n", label, i,
                i < keys.size() ? name(keys[i]).c_str() : "end");
  };

  leveldb::LookupKey lk("b", 6);
  std::printf("LookupKey(\"b\", 6).memtable_key() = [%s]\n",
              to_hex(lk.memtable_key()).c_str());
  std::printf("LookupKey(\"b\", 6).internal_key() = [%s]\n",
              to_hex(lk.internal_key()).c_str());
  report("seek LookupKey(b,6)", lk.internal_key().ToString());
  const uint64_t seqs[] = {9, 7, 5, 4, 1};
  for (uint64_t s : seqs) {
    leveldb::LookupKey k("b", s);
    char label[32];
    std::snprintf(label, sizeof(label), "seek LookupKey(b,%" PRIu64 ")", s);
    report(label, k.internal_key().ToString());
  }

  // the same lookup with type 0 in the low byte of the tag
  std::string t0 = "b";
  leveldb::PutFixed64(&t0, (6ull << 8) | 0);
  std::printf("tag (6<<8)|0 key = [%s]\n", to_hex(t0).c_str());
  report("seek (b, 6<<8|0)", t0);
  std::printf("Compare((b,6,val), (b,6<<8|1)) = %d\n",
              icmp.Compare(leveldb::InternalKey("b", 6, kTypeValue).Encode(),
                           lk.internal_key()));
  std::printf("Compare((b,6,val), (b,6<<8|0)) = %d\n",
              icmp.Compare(leveldb::InternalKey("b", 6, kTypeValue).Encode(),
                           t0));
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  order.cpp leveldb-1.23/build/libleveldb.a -o order
./order
# -> shuffled: (a,4,val) (a,1,val) (b,6,val) (c,7,val) (a,3,del) (c,9,del) (b,5,del) (b,2,val) (b,8,val)
# -> bytewise: (a,3,del) (a,1,val) (a,4,val) (b,5,del) (b,2,val) (b,6,val) (b,8,val) (c,9,del) (c,7,val)
# -> sorted:
# ->   [0] (a,4,val)    tag=0x0401  [61 01 04 00 00 00 00 00 00]
# ->   [1] (a,3,del)    tag=0x0300  [61 00 03 00 00 00 00 00 00]
# ->   [2] (a,1,val)    tag=0x0101  [61 01 01 00 00 00 00 00 00]
# ->   [3] (b,8,val)    tag=0x0801  [62 01 08 00 00 00 00 00 00]
# ->   [4] (b,6,val)    tag=0x0601  [62 01 06 00 00 00 00 00 00]
# ->   [5] (b,5,del)    tag=0x0500  [62 00 05 00 00 00 00 00 00]
# ->   [6] (b,2,val)    tag=0x0201  [62 01 02 00 00 00 00 00 00]
# ->   [7] (c,9,del)    tag=0x0900  [63 00 09 00 00 00 00 00 00]
# ->   [8] (c,7,val)    tag=0x0701  [63 01 07 00 00 00 00 00 00]
# -> LookupKey("b", 6).memtable_key() = [09 62 01 06 00 00 00 00 00 00]
# -> LookupKey("b", 6).internal_key() = [62 01 06 00 00 00 00 00 00]
# -> seek LookupKey(b,6)      -> [4] (b,6,val)
# -> seek LookupKey(b,9)      -> [3] (b,8,val)
# -> seek LookupKey(b,7)      -> [4] (b,6,val)
# -> seek LookupKey(b,5)      -> [5] (b,5,del)
# -> seek LookupKey(b,4)      -> [6] (b,2,val)
# -> seek LookupKey(b,1)      -> [7] (c,9,del)
# -> tag (6<<8)|0 key = [62 00 06 00 00 00 00 00 00]
# -> seek (b, 6<<8|0)         -> [5] (b,5,del)
# -> Compare((b,6,val), (b,6<<8|1)) = 0
# -> Compare((b,6,val), (b,6<<8|0)) = -1
```

</details>

Đọc output:

- `sorted`: trong mỗi user key, sequence giảm dần: `(a,4) (a,3) (a,1)`, rồi `(b,8) (b,6) (b,5) (b,2)`.
- `bytewise`: `memcmp` cho `(a,3,del) (a,1,val) (a,4,val)`, sai. Tag little-endian nên byte đầu tiên được so sau user key là type, rồi tới byte thấp của sequence. Vì vậy mọi chỗ so internal key phải qua `InternalKeyComparator`. `db/dbformat.h` bọc internal key trong class `InternalKey` chính là để tránh so nhầm bằng phép so chuỗi ([dòng 131-133](https://github.com/google/leveldb/blob/1.23/db/dbformat.h#L131-L133)).
- `memtable_key() = [09 62 01 06 ...]`: `09` là $1 + 8 = 9$, độ dài internal key của `"b"`.

Các dòng `seek`, kèm kết quả mà `Get` trả về với entry tìm được:

<div align="center">

| Key tra cứu | Cận dưới | Kết quả |
|:---|:---|:---|
| `("b", 6)` | `(b,6,val)` | Bản ghi ở sequence 6 |
| `("b", 9)` | `(b,8,val)` | Bản 8, vì không có bản 9 |
| `("b", 7)` | `(b,6,val)` | Bản 6 |
| `("b", 5)` | `(b,5,del)` | NotFound, dừng tìm |
| `("b", 4)` | `(b,2,val)` | Bản 2 |
| `("b", 1)` | `(c,9,del)` | User key khác: nguồn này không có `b`, tìm tiếp ở nguồn kế tiếp |
| `"b"`, tag `0x600` (type 0) | `(b,5,del)` | Sai: bỏ sót `(b,6,val)` |

</div>

`MemTable::Get` làm đúng các bước trong bảng: tìm cận dưới, so user key, rồi xem type ([`db/memtable.cc` dòng 101-135](https://github.com/google/leveldb/blob/1.23/db/memtable.cc#L101-L135)). Gặp type 0 thì nó trả NotFound và dừng. `Get` đọc lần lượt từng nguồn: memtable, immutable memtable, rồi các file ([lsm.md mục 6.1](../lsm/lsm.md#61-get)). Dừng ở memtable thì bản cũ hơn, immutable memtable và các file không được xét.

`ParseInternalKey` chỉ trả `bool`, nên còn phải xem người dùng nhận được gì khi byte type trong file bị hỏng. Chương trình dưới đây ghi key `abc` vào một table, sửa byte type của key đó trong file `.ldb` từ `01` thành `02`, rồi đọc lại bằng `Get`, bằng iterator, và bằng `Get` có bật `verify_checksums`.

<details>
<summary>Code</summary>

```cpp
// Change the type byte of an internal key inside a table file from 1 to 2 and
// show the Status a reader gets when ParseInternalKey rejects the key.
// Tables are written with options.compression = kNoCompression so the key
// bytes sit unchanged in the .ldb file.
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//   -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//   ikey_disk.cpp leveldb-1.23/build/libleveldb.a -o ikey_disk && ./ikey_disk
#include <cstdio>
#include <string>
#include <vector>

#include "leveldb/db.h"
#include "leveldb/env.h"

int main() {
  leveldb::Env* env = leveldb::Env::Default();
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  leveldb::DestroyDB("db", opt);
  leveldb::DB* db;
  leveldb::DB::Open(opt, "db", &db);
  db->Put(leveldb::WriteOptions(), "abc", "v");
  db->CompactRange(nullptr, nullptr);  // flush the memtable to a table
  delete db;

  std::vector<std::string> names;
  env->GetChildren("db", &names);
  std::string ldb;
  for (const std::string& n : names) {
    if (n.size() > 4 && n.substr(n.size() - 4) == ".ldb") ldb = "db/" + n;
  }
  // data block entry: shared=0, non_shared=11, value_len=1, "abc", tag...
  // so the type byte (low byte of the tag) is at file offset 3 + 3 = 6
  std::FILE* f = std::fopen(ldb.c_str(), "r+b");
  unsigned char head[8];
  if (std::fread(head, 1, 8, f) != 8) return 1;
  std::printf("%s first 8 bytes: %02x %02x %02x %02x %02x %02x %02x %02x\n",
              ldb.c_str(), head[0], head[1], head[2], head[3], head[4],
              head[5], head[6], head[7]);
  std::fseek(f, 6, SEEK_SET);
  std::fputc(0x02, f);
  std::fclose(f);
  std::printf("byte 6: %02x -> 02\n", head[6]);

  leveldb::DB::Open(opt, "db", &db);
  std::string v;
  leveldb::Status s = db->Get(leveldb::ReadOptions(), "abc", &v);
  std::printf("last seq 1, Get(abc): %s\n", s.ToString().c_str());

  db->Put(leveldb::WriteOptions(), "b", "w");  // last sequence becomes 2
  s = db->Get(leveldb::ReadOptions(), "abc", &v);
  std::printf("last seq 2, Get(abc): %s\n", s.ToString().c_str());

  leveldb::Iterator* it = db->NewIterator(leveldb::ReadOptions());
  it->SeekToFirst();
  std::printf("Iterator: valid=%d key=%s status=%s\n", it->Valid(),
              it->Valid() ? it->key().ToString().c_str() : "-",
              it->status().ToString().c_str());
  delete it;

  leveldb::ReadOptions ro;
  ro.verify_checksums = true;
  s = db->Get(ro, "abc", &v);
  std::printf("Get(abc) verify_checksums: %s\n", s.ToString().c_str());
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
  ikey_disk.cpp leveldb-1.23/build/libleveldb.a -o ikey_disk
./ikey_disk
# -> db/000005.ldb first 8 bytes: 00 0b 01 61 62 63 01 01
# -> byte 6: 01 -> 02
# -> last seq 1, Get(abc): NotFound: 
# -> last seq 2, Get(abc): Corruption: corrupted key for : abc
# -> Iterator: valid=1 key=b status=Corruption: corrupted internal key in DBIter
# -> Get(abc) verify_checksums: Corruption: block checksum mismatch
```

</details>

Đọc output:

- `00 0b 01 61 62 63 01 01`: entry đầu của data block, gồm ba varint `shared=0`, `non_shared=11`, `value_len=1`, rồi tới internal key ([sstable.md mục 4.1](sstable/sstable.md#41-entry-và-prefix-compression)). Byte type nằm ở offset $3 + 3 = 6$.
- `last seq 1, Get(abc): NotFound:`: key tra cứu có tag `0x101`. Key hỏng có tag `0x102`, lớn hơn, nên đứng trước key tra cứu và bị cận dưới bỏ qua. Không ai đọc tới key hỏng, nên `Get` trả NotFound mà không báo lỗi.
- `last seq 2, Get(abc): Corruption: corrupted key for : abc`: sau một `Put` khác, tag tra cứu là `0x201`, lớn hơn `0x102`. Cận dưới dừng đúng ở key hỏng, `ParseInternalKey` trả `false`, và `Version::Get` trả Corruption ([`db/version_set.cc` dòng 265-266](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L265-L266), [369-371](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L369-L371)).
- `Iterator: valid=1 key=b status=Corruption: ...`: `DBIter` ghi lỗi vào `status()` ([`db/db_iter.cc` dòng 133-134](https://github.com/google/leveldb/blob/1.23/db/db_iter.cc#L133-L134)), rồi bỏ qua entry hỏng và đi tiếp ([dòng 181-204](https://github.com/google/leveldb/blob/1.23/db/db_iter.cc#L181-L204)). Iterator vẫn hợp lệ ở `b`. Người dùng chỉ thấy lỗi nếu gọi `status()`.
- `verify_checksums: Corruption: block checksum mismatch`: `ReadOptions::verify_checksums` mặc định tắt ([`include/leveldb/options.h` dòng 149-151](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L149-L151)). Bật lên thì CRC32C của block được kiểm trước khi đọc key ([`table/format.cc` dòng 87-95](https://github.com/google/leveldb/blob/1.23/table/format.cc#L87-L95)), và byte bị sửa bị bắt. Lần đọc này đọc lại block từ file. Env POSIX đọc table qua mmap, tối đa 1000 file trên máy 64 bit ([`util/env_posix.cc` dòng 45-46](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L45-L46), [520-533](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L520-L533)). Block không nén đọc qua mmap không vào block cache ([`table/format.cc` dòng 98-106](https://github.com/google/leveldb/blob/1.23/table/format.cc#L98-L106)).

Các phép tính ở trên:

```bash
python3 - <<'EOF'
print(1 + 8, 3 + 3)
print(hex((1 << 8) | 1), hex((1 << 8) | 2), hex((2 << 8) | 1))
EOF
# -> 9 6
# -> 0x101 0x102 0x201
```

> **Byte type hỏng có thể làm key biến mất mà không báo lỗi.** Lỗi chỉ hiện khi tag tra cứu lớn hơn tag hỏng, hay khi bật `verify_checksums`. Iterator gặp key hỏng vẫn chạy tiếp, lỗi chỉ nằm trong `status()`.

### 4.4. Sequence number và snapshot

Mỗi thao tác ghi nhận một sequence number, tăng dần trong cả database. Gọi $s$ là `last_sequence` trước khi ghi. `DBImpl::Write` gán sequence đầu của batch bằng $s + 1$, rồi cộng số thao tác của batch vào `last_sequence` ([`db/db_impl.cc` dòng 1220-1222](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1220-L1222)). Khi chèn vào memtable, `MemTableInserter` tăng sequence sau mỗi thao tác ([`db/write_batch.cc` dòng 116-129](https://github.com/google/leveldb/blob/1.23/db/write_batch.cc#L116-L129)). Một batch $n$ thao tác vì thế nhận dải $s + 1$ tới $s + n$, theo thứ tự thao tác trong batch.

Snapshot chỉ là một sequence number. `GetSnapshot` tạo một `SnapshotImpl` mang `LastSequence()` lúc gọi, rồi nối nó vào một danh sách liên kết đôi ([`db/db_impl.cc` dòng 1181-1184](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1181-L1184), [`db/snapshot.h` dòng 15-16](https://github.com/google/leveldb/blob/1.23/db/snapshot.h#L15-L16)). `Get` dựng `LookupKey` bằng sequence của `ReadOptions::snapshot`, hay bằng `LastSequence()` khi không có snapshot ([`db/db_impl.cc` dòng 1119-1125](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1119-L1125)). Snapshot không chép dữ liệu nào.

Chương trình dưới đây ghi `a=1`, `b=1`, `a=2`, lấy snapshot, xoá `a`, rồi ghi một batch ba thao tác: `Put c=1`, `Delete b`, `Put b=2`. Nó in nội dung batch, mọi internal entry kể cả bản cũ và bản xoá, rồi đọc ba key ở snapshot và ở bản mới nhất.

<details>
<summary>Code</summary>

```cpp
// Write a=1, b=1, a=2, take a snapshot, delete a, then a 3-op WriteBatch.
// Print every internal entry (user key, sequence, type, value) through
// DBImpl::TEST_NewInternalIterator, the snapshot's sequence number, and Get
// at the snapshot and at the latest state, before and after ReleaseSnapshot.
// options.compression = kNoCompression (no table is written here anyway).
// Build and run (one line):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//   -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//   snap.cpp leveldb-1.23/build/libleveldb.a -o snap && ./snap
#include <cinttypes>
#include <cstdio>
#include <string>

#include "db/db_impl.h"
#include "db/dbformat.h"
#include "db/snapshot.h"
#include "db/write_batch_internal.h"
#include "leveldb/db.h"
#include "leveldb/write_batch.h"

static std::string to_hex(const leveldb::Slice& s) {
  std::string out;
  char buf[4];
  for (size_t i = 0; i < s.size(); i++) {
    std::snprintf(buf, sizeof(buf), "%s%02x", i ? " " : "",
                  static_cast<unsigned char>(s[i]));
    out += buf;
  }
  return out;
}

static void dump(leveldb::DB* db) {
  leveldb::Iterator* it =
      static_cast<leveldb::DBImpl*>(db)->TEST_NewInternalIterator();
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    leveldb::ParsedInternalKey p;
    if (!leveldb::ParseInternalKey(it->key(), &p)) {
      std::printf("  bad key\n");
      continue;
    }
    std::printf("  %s @ %" PRIu64 " %s value=\"%s\"\n",
                p.user_key.ToString().c_str(), p.sequence,
                p.type == leveldb::kTypeValue ? "val" : "del",
                it->value().ToString().c_str());
  }
  delete it;
}

static void get(leveldb::DB* db, const char* label, const char* key,
                const leveldb::Snapshot* snap) {
  leveldb::ReadOptions ro;
  ro.snapshot = snap;
  std::string v;
  leveldb::Status s = db->Get(ro, key, &v);
  std::printf("Get(%s) %-8s: %s\n", key, label,
              s.ok() ? ("\"" + v + "\"").c_str() : s.ToString().c_str());
}

static uint64_t last_seq(leveldb::DB* db) {
  const leveldb::Snapshot* s = db->GetSnapshot();
  uint64_t n = static_cast<const leveldb::SnapshotImpl*>(s)->sequence_number();
  db->ReleaseSnapshot(s);
  return n;
}

int main() {
  leveldb::Options opt;
  opt.create_if_missing = true;
  opt.compression = leveldb::kNoCompression;
  leveldb::DestroyDB("db", opt);
  leveldb::DB* db;
  leveldb::Status s = leveldb::DB::Open(opt, "db", &db);
  if (!s.ok()) {
    std::printf("open: %s\n", s.ToString().c_str());
    return 1;
  }
  leveldb::WriteOptions wo;
  db->Put(wo, "a", "1");
  db->Put(wo, "b", "1");
  db->Put(wo, "a", "2");
  const leveldb::Snapshot* snap = db->GetSnapshot();
  db->Delete(wo, "a");

  leveldb::WriteBatch batch;
  batch.Put("c", "1");
  batch.Delete("b");
  batch.Put("b", "2");
  std::printf("batch: Count=%d Sequence before Write=%" PRIu64 "\n",
              leveldb::WriteBatchInternal::Count(&batch),
              leveldb::WriteBatchInternal::Sequence(&batch));
  db->Write(wo, &batch);
  std::printf("batch: Sequence after Write=%" PRIu64 "\n",
              leveldb::WriteBatchInternal::Sequence(&batch));
  std::printf("batch: Contents=[%s]\n",
              to_hex(leveldb::WriteBatchInternal::Contents(&batch)).c_str());

  std::printf("internal entries:\n");
  dump(db);
  std::printf("snapshot sequence = %" PRIu64 "\n",
              static_cast<const leveldb::SnapshotImpl*>(snap)
                  ->sequence_number());
  std::printf("last sequence     = %" PRIu64 "\n", last_seq(db));
  get(db, "snapshot", "a", snap);
  get(db, "latest", "a", nullptr);
  get(db, "snapshot", "b", snap);
  get(db, "latest", "b", nullptr);
  get(db, "snapshot", "c", snap);
  get(db, "latest", "c", nullptr);

  db->ReleaseSnapshot(snap);
  std::printf("after ReleaseSnapshot, internal entries:\n");
  dump(db);
  get(db, "latest", "a", nullptr);
  get(db, "latest", "b", nullptr);
  std::printf("last sequence     = %" PRIu64 "\n", last_seq(db));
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
  snap.cpp leveldb-1.23/build/libleveldb.a -o snap
./snap
# -> batch: Count=3 Sequence before Write=0
# -> batch: Sequence after Write=5
# -> batch: Contents=[05 00 00 00 00 00 00 00 03 00 00 00 01 01 63 01 31 00 01 62 01 01 62 01 32]
# -> internal entries:
# ->   a @ 4 del value=""
# ->   a @ 3 val value="2"
# ->   a @ 1 val value="1"
# ->   b @ 7 val value="2"
# ->   b @ 6 del value=""
# ->   b @ 2 val value="1"
# ->   c @ 5 val value="1"
# -> snapshot sequence = 3
# -> last sequence     = 7
# -> Get(a) snapshot: "2"
# -> Get(a) latest  : NotFound: 
# -> Get(b) snapshot: "1"
# -> Get(b) latest  : "2"
# -> Get(c) snapshot: NotFound: 
# -> Get(c) latest  : "1"
# -> after ReleaseSnapshot, internal entries:
# ->   a @ 4 del value=""
# ->   a @ 3 val value="2"
# ->   a @ 1 val value="1"
# ->   b @ 7 val value="2"
# ->   b @ 6 del value=""
# ->   b @ 2 val value="1"
# ->   c @ 5 val value="1"
# -> Get(a) latest  : NotFound: 
# -> Get(b) latest  : "2"
# -> last sequence     = 7
```

</details>

Đọc output:

- `a=1`, `b=1`, `a=2` và `Delete a` nhận sequence 1, 2, 3, 4. Snapshot lấy sau `a=2` nên mang số 3.
- `Sequence after Write=5`: batch nhận dải 5-7. Header của batch chỉ lưu sequence đầu (8 byte `05 00 ...`) và số thao tác (4 byte `03 00 00 00`), định dạng ở mục 5.1. `c` nhận 5, `Delete b` nhận 6, `b=2` nhận 7.
- `internal entries`: iterator nội bộ chưa qua lớp lọc của `DBIter` ([lsm.md mục 6.2](../lsm/lsm.md#62-iterator)), nên thấy cả bản cũ và bản xoá, theo thứ tự của mục 4.3. Ba sequence 5, 6, 7 của batch nằm ở ba chỗ, vì thứ tự đi theo user key trước.

Bảng dưới đặt kết quả đọc cạnh entry quyết định kết quả đó.

<div align="center">

| Key | Ở snapshot 3 | Ở sequence 7 | Entry quyết định |
|:---|:---|:---|:---|
| `a` | `"2"` | NotFound | `a @ 3`, rồi `a @ 4` là bản xoá |
| `b` | `"1"` | `"2"` | `b @ 2`, rồi `b @ 7` đứng trước `b @ 6` là bản xoá |
| `c` | NotFound | `"1"` | Không có bản nào tới sequence 3, rồi `c @ 5` |

</div>

Sau `ReleaseSnapshot`, cả 7 entry còn nguyên. `ReleaseSnapshot` chỉ gỡ snapshot khỏi danh sách ([`db/db_impl.cc` dòng 1186-1189](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1186-L1189)). Bản cũ chỉ bị bỏ khi compaction viết lại file chứa nó.

> **Snapshot giữ bản cũ bằng cách cấm compaction bỏ chúng, không phải bằng cách chép.** Compaction chỉ bỏ một bản cũ khi snapshot cũ nhất còn mở cũng đã thấy bản mới hơn của key đó ([lsm.md mục 7.2](../lsm/lsm.md#72-bỏ-bản-cũ-và-bản-xoá)).

## 5. WriteBatch và log

`Put` và `Delete` chỉ là `WriteBatch` có một thao tác ([`db/db_impl.cc` dòng 1469-1479](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1469-L1479)). Mọi lần ghi đi qua `DBImpl::Write`, rồi đi qua log và vào memtable. Mục 5.1 là định dạng batch. Mục 5.2 là định dạng record log, cách ghi nó xuống đĩa, và cách chèn batch vào memtable. Hàng đợi writer, group commit cùng giá của sync, và việc chuyển memtable khi đầy thuộc thuật toán của đường ghi, viết ở [lsm.md mục 3](../lsm/lsm.md#3-đường-ghi).

### 5.1. WriteBatch

`WriteBatch` giữ các thao tác trong một chuỗi byte `rep_`. Định dạng ghi ở đầu [`db/write_batch.cc`](https://github.com/google/leveldb/blob/1.23/db/write_batch.cc#L5-L14):

$$
\begin{aligned}
\texttt{rep\_} &:= \texttt{sequence:fixed64} \;\; \texttt{count:fixed32} \;\; \texttt{record[count]} \\
\texttt{record} &:= \texttt{kTypeValue varstring varstring} \;\mid\; \texttt{kTypeDeletion varstring} \\
\texttt{varstring} &:= \texttt{len:varint32} \;\; \texttt{data[len]}
\end{aligned}
$$

- Header dài 12 byte (`kHeader`, [dòng 26-27](https://github.com/google/leveldb/blob/1.23/db/write_batch.cc#L26-L27)). `Put` và `Delete` tăng count rồi nối record vào cuối ([dòng 98-109](https://github.com/google/leveldb/blob/1.23/db/write_batch.cc#L98-L109)).
- Byte type là type của internal key (mục 4.2): 1 cho `Put`, 0 cho `Delete`. `Delete` không có value.
- Sequence là sequence của record đầu, do `DBImpl::Write` ghi vào khi batch được ghi (mục 4.4).

Chương trình dưới đây dựng batch `Put("k1","v1")`, `Delete("k2")`, `Put("key3","value3")`, gán sequence 100, rồi ghi `rep_` ra file. Một script Python đọc lại file theo định dạng trên, không dùng code LevelDB.

<details>
<summary>Code (batch_bytes.cpp)</summary>

```cpp
// Builds a WriteBatch with Put("k1","v1"), Delete("k2"), Put("key3","value3"),
// sets its sequence to 100, prints the rep_ bytes as hex with offsets and
// ByteSize(), and saves the bytes to batch.bin for parse_batch.py.
// No table is created; options.compression would not matter here.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include batch_bytes.cpp leveldb-1.23/build/libleveldb.a -o batch_bytes && ./batch_bytes
#include <cstdio>
#include <fstream>

#include "db/write_batch_internal.h"
#include "leveldb/write_batch.h"

static void hex_dump(const leveldb::Slice& s) {
  for (size_t off = 0; off < s.size(); off += 16) {
    std::printf("%04zx:", off);
    for (size_t i = off; i < off + 16 && i < s.size(); i++) {
      std::printf(" %02x", static_cast<unsigned char>(s[i]));
    }
    std::printf("\n");
  }
}

int main() {
  leveldb::WriteBatch batch;
  batch.Put("k1", "v1");
  batch.Delete("k2");
  batch.Put("key3", "value3");
  leveldb::WriteBatchInternal::SetSequence(&batch, 100);

  leveldb::Slice rep = leveldb::WriteBatchInternal::Contents(&batch);
  std::printf("ByteSize = %zu\n", leveldb::WriteBatchInternal::ByteSize(&batch));
  std::printf("Count = %d, Sequence = %llu\n",
              leveldb::WriteBatchInternal::Count(&batch),
              static_cast<unsigned long long>(
                  leveldb::WriteBatchInternal::Sequence(&batch)));
  hex_dump(rep);

  std::ofstream out("batch.bin", std::ios::binary);
  out.write(rep.data(), rep.size());
  return 0;
}
```

</details>

<details>
<summary>Code (parse_batch.py)</summary>

```python
# Parses WriteBatch::rep_ by the format in db/write_batch.cc (lines 5-14)
# without LevelDB code. Usage: python3 -I parse_batch.py batch.bin
import sys

data = open(sys.argv[1], 'rb').read()
names = {1: 'kTypeValue (Put)', 0: 'kTypeDeletion (Delete)'}

def field(off, n, name, value):
    print(f'off {off:3d} len {n:2d}  {name:<14} {data[off:off+n].hex(" "):<24} = {value}')

def varint32(off):
    result, shift, start = 0, 0, off
    while True:
        b = data[off]
        off += 1
        result |= (b & 0x7f) << shift
        if b < 0x80:
            return result, off - start
        shift += 7

def varstring(off, name):
    n, w = varint32(off)
    field(off, w, name + '.len', n)
    field(off + w, n, name + '.data', repr(data[off + w:off + w + n].decode()))
    return off + w + n

print(f'total {len(data)} bytes')
field(0, 8, 'sequence', int.from_bytes(data[0:8], 'little'))
count = int.from_bytes(data[8:12], 'little')
field(8, 4, 'count', count)
off, i = 12, 0
while off < len(data):
    i += 1
    tag = data[off]
    print(f'record {i}:')
    field(off, 1, 'type', names.get(tag, 'unknown'))
    off = varstring(off + 1, 'key')
    if tag == 1:
        off = varstring(off, 'value')
print(f'records parsed {i}, count field {count}, end offset {off}')
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  batch_bytes.cpp leveldb-1.23/build/libleveldb.a -o batch_bytes && ./batch_bytes
python3 -I parse_batch.py batch.bin
# -> ByteSize = 36
# -> Count = 3, Sequence = 100
# -> 0000: 64 00 00 00 00 00 00 00 03 00 00 00 01 02 6b 31
# -> 0010: 02 76 31 00 02 6b 32 01 04 6b 65 79 33 06 76 61
# -> 0020: 6c 75 65 33
# -> total 36 bytes
# -> off   0 len  8  sequence       64 00 00 00 00 00 00 00  = 100
# -> off   8 len  4  count          03 00 00 00              = 3
# -> record 1:
# -> off  12 len  1  type           01                       = kTypeValue (Put)
# -> off  13 len  1  key.len        02                       = 2
# -> off  14 len  2  key.data       6b 31                    = 'k1'
# -> off  16 len  1  value.len      02                       = 2
# -> off  17 len  2  value.data     76 31                    = 'v1'
# -> record 2:
# -> off  19 len  1  type           00                       = kTypeDeletion (Delete)
# -> off  20 len  1  key.len        02                       = 2
# -> off  21 len  2  key.data       6b 32                    = 'k2'
# -> record 3:
# -> off  23 len  1  type           01                       = kTypeValue (Put)
# -> off  24 len  1  key.len        04                       = 4
# -> off  25 len  4  key.data       6b 65 79 33              = 'key3'
# -> off  29 len  1  value.len      06                       = 6
# -> off  30 len  6  value.data     76 61 6c 75 65 33        = 'value3'
# -> records parsed 3, count field 3, end offset 36
```

</details>

Đọc output:

- $36 = 12 + 7 + 4 + 13$: header 12 byte và ba record. Record `Put k1 v1` dài $1 + (1 + 2) + (1 + 2) = 7$, record `Delete k2` dài $1 + (1 + 2) = 4$. Record `Put key3 value3` dài $1 + (1 + 4) + (1 + 6) = 13$.
- Sequence `64 00 00 00 00 00 00 00` là 100. Khi chèn vào memtable, ba record nhận 100, 101, 102 (mục 4.4).
- Mọi độ dài ở đây dưới 128, nên varint của chúng chỉ một byte.

Các phép tính ở trên:

```bash
python3 - <<'EOF'
put_k1 = 1 + (1 + 2) + (1 + 2)
del_k2 = 1 + (1 + 2)
put_key3 = 1 + (1 + 4) + (1 + 6)
print(put_k1, del_k2, put_key3, 12 + put_k1 + del_k2 + put_key3)
print(int.from_bytes(bytes([0x64, 0, 0, 0, 0, 0, 0, 0]), "little"))
EOF
# -> 7 4 13 36
# -> 100
```

`WriteBatch::Iterate` đọc lại `rep_` và gọi một handler cho từng record ([dòng 42-80](https://github.com/google/leveldb/blob/1.23/db/write_batch.cc#L42-L80)). Chèn memtable, cả lúc ghi lẫn lúc replay log khi mở database, đều dùng hàm này qua `InsertInto` ([dòng 132-137](https://github.com/google/leveldb/blob/1.23/db/write_batch.cc#L132-L137)). Hàm kiểm năm điều:

<div align="center">

| Điều kiện | Thông điệp lỗi | Handler đã chạy cho |
|:---|:---|:---|
| `rep_` có ít nhất 12 byte | `malformed WriteBatch (too small)` | Không record nào |
| Byte type là 0 hay 1 | `unknown WriteBatch tag` | Các record đứng trước |
| Đủ byte cho key và value của `Put` | `bad WriteBatch Put` | Các record đứng trước |
| Đủ byte cho key của `Delete` | `bad WriteBatch Delete` | Các record đứng trước |
| Số record đọc được bằng count | `WriteBatch has wrong count` | Mọi record |

</div>

Chương trình dưới đây sửa 36 byte ở trên theo năm cách, nạp vào batch bằng `WriteBatchInternal::SetContents`, rồi gọi `Iterate` với một handler in từng record. Chương trình kế thừa `WriteBatch::Handler`, nên build thêm `-fno-rtti` như thư viện.

<details>
<summary>Code</summary>

```cpp
// Feeds damaged WriteBatch bytes to WriteBatch::Iterate and prints every
// Handler callback plus the returned Status::ToString(). The bytes start from
// the 36-byte batch of batch_bytes.cpp and are loaded with
// WriteBatchInternal::SetContents. No table is created.
// Build and run (-fno-rtti because libleveldb.a is built without RTTI and
// this program subclasses WriteBatch::Handler):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include batch_errors.cpp leveldb-1.23/build/libleveldb.a -o batch_errors && ./batch_errors
#include <cstdio>
#include <string>

#include "db/write_batch_internal.h"
#include "leveldb/write_batch.h"

class print_handler : public leveldb::WriteBatch::Handler {
 public:
  void Put(const leveldb::Slice& key, const leveldb::Slice& value) override {
    std::printf("  handler Put(%s, %s)\n", key.ToString().c_str(),
                value.ToString().c_str());
  }
  void Delete(const leveldb::Slice& key) override {
    std::printf("  handler Delete(%s)\n", key.ToString().c_str());
  }
};

static void run(const char* name, const std::string& bytes) {
  leveldb::WriteBatch batch;
  leveldb::WriteBatchInternal::SetContents(&batch, bytes);
  print_handler handler;
  std::printf("%s (%zu bytes)\n", name, bytes.size());
  leveldb::Status s = batch.Iterate(&handler);
  std::printf("  Iterate -> %s\n", s.ToString().c_str());
}

int main() {
  leveldb::WriteBatch good;
  good.Put("k1", "v1");
  good.Delete("k2");
  good.Put("key3", "value3");
  leveldb::WriteBatchInternal::SetSequence(&good, 100);
  const std::string rep = leveldb::WriteBatchInternal::Contents(&good).ToString();

  run("intact", rep);

  // 11 bytes: shorter than the 12-byte header (sequence + count).
  run("too short", rep.substr(0, 11));

  // Count field (offset 8) says 4 but only 3 records follow.
  std::string count4 = rep;
  count4[8] = 4;
  run("count 4, 3 records", count4);

  // Type byte of record 3 (offset 23) set to 0x05.
  std::string bad_tag = rep;
  bad_tag[23] = 0x05;
  run("type 0x05 at offset 23", bad_tag);

  // Value of record 3 cut: drop the last 2 of its 6 bytes.
  run("value cut by 2 bytes", rep.substr(0, rep.size() - 2));

  // Delete cut: keep only the type byte and length of record 2's key.
  run("delete key cut", rep.substr(0, 21));
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fno-rtti -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  batch_errors.cpp leveldb-1.23/build/libleveldb.a -o batch_errors && ./batch_errors
# -> intact (36 bytes)
# ->   handler Put(k1, v1)
# ->   handler Delete(k2)
# ->   handler Put(key3, value3)
# ->   Iterate -> OK
# -> too short (11 bytes)
# ->   Iterate -> Corruption: malformed WriteBatch (too small)
# -> count 4, 3 records (36 bytes)
# ->   handler Put(k1, v1)
# ->   handler Delete(k2)
# ->   handler Put(key3, value3)
# ->   Iterate -> Corruption: WriteBatch has wrong count
# -> type 0x05 at offset 23 (36 bytes)
# ->   handler Put(k1, v1)
# ->   handler Delete(k2)
# ->   Iterate -> Corruption: unknown WriteBatch tag
# -> value cut by 2 bytes (34 bytes)
# ->   handler Put(k1, v1)
# ->   handler Delete(k2)
# ->   Iterate -> Corruption: bad WriteBatch Put
# -> delete key cut (21 bytes)
# ->   handler Put(k1, v1)
# ->   Iterate -> Corruption: bad WriteBatch Delete
```

</details>

Ca `too small` nạp được 11 byte vì bản Release tắt `assert` trong `SetContents` ([dòng 139-142](https://github.com/google/leveldb/blob/1.23/db/write_batch.cc#L139-L142)). Khi replay log, record dưới 12 byte bị chặn trước đó, với một thông điệp khác (mục 5.2).

> **`Iterate` không kiểm cả batch rồi mới chạy.** Nó gọi handler cho từng record, và chỉ trả lỗi khi gặp chỗ hỏng. Chèn memtable dùng chính `Iterate`, nên batch hỏng ở giữa để lại các record đứng trước trong memtable. Mục 5.2 chạy đúng ca này khi replay log.

### 5.2. Ghi log và chèn memtable

Mục này viết định dạng log tới mức một record. Phần còn lại của định dạng log nằm ở [recovery.md mục 2](../recovery/recovery.md#2-định-dạng-log), cách khôi phục sau crash ở [mục 3](../recovery/recovery.md#3-khôi-phục-lúc-mở).

Nhiều thread có thể ghi cùng lúc. Writer đầu hàng đợi (leader) gom batch của các writer đang chờ thành một nhóm, rồi ghi cả nhóm thành một record log ([lsm.md mục 3.1](../lsm/lsm.md#31-hàng-đợi-writer-và-group-commit)). Leader ghi bằng `log::Writer::AddRecord` ([`db/log_writer.cc` dòng 34-80](https://github.com/google/leveldb/blob/1.23/db/log_writer.cc#L34-L80)). Payload của record là nguyên `rep_` của batch nhóm (mục 5.1). File log chia thành block 32 KiB ([`db/log_format.h` dòng 27-30](https://github.com/google/leveldb/blob/1.23/db/log_format.h#L27-L30)), và mỗi record vật lý có header 7 byte:

<div align="center">

| Offset | Độ dài (byte) | Trường | Bên đọc kiểm |
|---:|---:|:---|:---|
| 0 | 4 | CRC32C có mask, fixed32 | Tính lại trên byte type và payload, so với giá trị lưu (đoạn dưới) |
| 4 | 2 | Độ dài payload, byte thấp trước | [recovery.md mục 2.2](../recovery/recovery.md#22-quy-tắc-của-bên-đọc) |
| 6 | 1 | Type: 1 `FULL`, 2 `FIRST`, 3 `MIDDLE`, 4 `LAST` | [recovery.md mục 2.2](../recovery/recovery.md#22-quy-tắc-của-bên-đọc) |

</div>

Record vừa phần còn lại của block thì có type `FULL`. Không vừa thì bị cắt thành các mảnh `FIRST`, `MIDDLE`, `LAST`, mỗi mảnh nằm gọn trong một block ([`db/log_writer.cc` dòng 59-72](https://github.com/google/leveldb/blob/1.23/db/log_writer.cc#L59-L72)). Block còn dưới 7 byte thì writer lấp byte 0 rồi sang block mới ([dòng 44-54](https://github.com/google/leveldb/blob/1.23/db/log_writer.cc#L44-L54)). Bên đọc kiểm CRC ở [`db/log_reader.cc` dòng 243-256](https://github.com/google/leveldb/blob/1.23/db/log_reader.cc#L243-L256). Bên đọc làm gì khi độ dài vượt phần còn lại của file, hay khi các mảnh sai thứ tự, viết ở [recovery.md mục 2.2](../recovery/recovery.md#22-quy-tắc-của-bên-đọc) và [mục 2.3](../recovery/recovery.md#23-các-ca-hỏng).

CRC là CRC32C phủ byte type và payload, không phủ độ dài, và được mask trước khi ghi ([`db/log_writer.cc` dòng 93-96](https://github.com/google/leveldb/blob/1.23/db/log_writer.cc#L93-L96), [`util/crc32c.h` dòng 22-32](https://github.com/google/leveldb/blob/1.23/util/crc32c.h#L22-L32)). Với $c$ là CRC32C 32 bit, giá trị lưu là $c$ xoay phải 15 bit, cộng một hằng số, modulo $2^{32}$:

$$\text{masked} = \left( (c \gg 15) \vee (c \ll 17) \right) + \texttt{0xa282ead8}$$

Comment trong `util/crc32c.h` nói lý do: tính CRC của dữ liệu có chứa CRC bên trong thì có vấn đề, nên CRC lưu trong file phải được mask.

Chương trình dưới đây tạo database mới, ghi một `Put("k1","v1")`, rồi in byte của file log. Một script Python tự cài CRC32C bằng bảng 256 phần tử, kiểm bản cài với giá trị chuẩn của chuỗi `"123456789"`, rồi tính lại CRC có mask của từng record.

<details>
<summary>Code (log_bytes.cpp)</summary>

```cpp
// Creates a fresh database "db", writes one Put("k1","v1") with sync=false
// and closes it, so db/000003.log holds exactly one log record.
// options.compression = kNoCompression so file sizes do not depend on snappy
// (no table is written here anyway).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include log_bytes.cpp leveldb-1.23/build/libleveldb.a -o log_bytes && ./log_bytes
#include <cstdio>

#include "leveldb/db.h"

int main() {
  leveldb::Options options;
  options.create_if_missing = true;
  options.compression = leveldb::kNoCompression;
  leveldb::DestroyDB("db", options);

  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(options, "db", &db);
  std::printf("Open -> %s\n", s.ToString().c_str());
  leveldb::WriteOptions wo;
  wo.sync = false;
  s = db->Put(wo, "k1", "v1");
  std::printf("Put(k1, v1) -> %s\n", s.ToString().c_str());
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Code (crc_check.py)</summary>

```python
# Recomputes the masked CRC32C of every physical record in a LevelDB log file
# without LevelDB code. CRC32C (Castagnoli), reflected polynomial 0x82f63b78,
# table-driven; mask as in util/crc32c.h.
# Usage: python3 -I crc_check.py <log file>
import sys

POLY = 0x82f63b78
TABLE = []
for n in range(256):
    c = n
    for _ in range(8):
        c = (c >> 1) ^ POLY if c & 1 else c >> 1
    TABLE.append(c)

def crc32c(data):
    c = 0xffffffff
    for b in data:
        c = TABLE[(c ^ b) & 0xff] ^ (c >> 8)
    return c ^ 0xffffffff

def mask(crc):
    return (((crc >> 15) | (crc << 17)) + 0xa282ead8) & 0xffffffff

print(f'crc32c("123456789") = 0x{crc32c(b"123456789"):08x} (expected 0xe3069283)')

data = open(sys.argv[1], 'rb').read()
print(f'file size {len(data)}')
off = 0
while off + 7 <= len(data):
    stored = int.from_bytes(data[off:off + 4], 'little')
    length = int.from_bytes(data[off + 4:off + 6], 'little')
    rtype = data[off + 6]
    payload = data[off + 7:off + 7 + length]
    raw = crc32c(bytes([rtype]) + payload)
    print(f'record at {off}: stored 0x{stored:08x} length {length} type {rtype}')
    print(f'  crc32c(type + payload) = 0x{raw:08x}, masked = 0x{mask(raw):08x}'
          f' -> {"match" if mask(raw) == stored else "MISMATCH"}')
    print(f'  payload: {payload.hex(" ")}')
    off += 7 + length
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  log_bytes.cpp leveldb-1.23/build/libleveldb.a -o log_bytes && ./log_bytes
ls db | LC_ALL=C sort
xxd -g1 db/000003.log
leveldb-1.23/build/leveldbutil dump db/000003.log
python3 -I crc_check.py db/000003.log
# -> Open -> OK
# -> Put(k1, v1) -> OK
# -> 000003.log
# -> CURRENT
# -> LOCK
# -> LOG
# -> MANIFEST-000002
# -> 00000000: 0f 0a ef 62 13 00 01 01 00 00 00 00 00 00 00 01  ...b............
# -> 00000010: 00 00 00 01 02 6b 31 02 76 31                    .....k1.v1
# -> --- offset 0; sequence 1
# ->   put 'k1' 'v1'
# -> crc32c("123456789") = 0xe3069283 (expected 0xe3069283)
# -> file size 26
# -> record at 0: stored 0x62ef0a0f length 19 type 1
# ->   crc32c(type + payload) = 0x0f9be036, masked = 0x62ef0a0f -> match
# ->   payload: 01 00 00 00 00 00 00 00 01 00 00 00 01 02 6b 31 02 76 31
```

</details>

Đọc output:

- File dài $26 = 7 + 19$. Header `0f 0a ef 62 | 13 00 | 01` là CRC `0x62ef0a0f`, độ dài `0x13` = 19, type 1 (`FULL`).
- 19 byte payload là batch: sequence 1, count 1, rồi `01 02 6b 31 02 76 31`.
- CRC32C của 20 byte (byte type `01` và payload) là `0x0f9be036`. Mask xong ra `0x62ef0a0f`, đúng 4 byte đã lưu.

Phép tính ở trên:

```bash
python3 -c 'print(0x13, 7 + 0x13)'
# -> 19 26
```

Script dưới đây, dùng ở các lab của [lsm.md mục 3.1](../lsm/lsm.md#31-hàng-đợi-writer-và-group-commit), đọc file log mà không dùng code LevelDB. Nó tách block 32 KiB, đọc header 7 byte, kiểm CRC như trên, ghép các mảnh, rồi đọc batch bên trong theo mục 5.1. Khối dưới đây so script với `leveldbutil dump` trên file log của lab group commit ở [lsm.md mục 3.1](../lsm/lsm.md#31-hàng-đợi-writer-và-group-commit), bản chép ở `glog/`, rồi lật một bit để thấy script bắt được CRC sai. File đó dài 116 byte và có 3 record: `Put pre` với sequence 1, `Put w0` với sequence 2, và một batch gom 7 `Put` từ `w1` tới `w7` với sequence 3. Muốn chạy lại khối này thì chạy lab group commit trước.

<details>
<summary>Code</summary>

```python
# Parse a LevelDB 1.23 .log file without LevelDB code: 32 KiB blocks,
# 7-byte physical header (masked CRC32C, length, type), FULL/FIRST/MIDDLE/LAST
# reassembly, then the WriteBatch inside each logical record.
# Run: python3 -I parse_log.py <file.log> [--limits] [--summary]
import struct
import sys

BLOCK = 32768
HEADER = 7
FULL, FIRST, MIDDLE, LAST = 1, 2, 3, 4


def make_table():
    table = []
    for i in range(256):
        c = i
        for _ in range(8):
            c = (c >> 1) ^ 0x82F63B78 if c & 1 else c >> 1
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


def read_records(data):
    records = []
    pos = 0
    start = None
    parts = []
    phys = 0
    bad_crc = 0
    ok = True
    while pos + HEADER <= len(data):
        left = BLOCK - pos % BLOCK
        if left < HEADER:
            pos += left
            continue
        crc, length, kind = struct.unpack_from("<IHB", data, pos)
        payload = data[pos + HEADER:pos + HEADER + length]
        good = mask(crc32c(bytes([kind]) + payload)) == crc
        if not good:
            bad_crc += 1
        end = pos + HEADER + length
        if kind == FULL:
            records.append((pos, end, 1, payload, good))
        elif kind == FIRST:
            start, parts, phys, ok = pos, [payload], 1, good
        elif kind == MIDDLE:
            parts.append(payload)
            phys += 1
            ok = ok and good
        elif kind == LAST:
            parts.append(payload)
            records.append((start, end, phys + 1, b"".join(parts), ok and good))
        pos = end
    return records, bad_crc


def parse_batch(rec):
    seq, count = struct.unpack_from("<QI", rec, 0)
    pos = 12
    entries = []
    while pos < len(rec):
        begin = pos
        tag = rec[pos]
        pos += 1
        klen, pos = varint(rec, pos)
        key = rec[pos:pos + klen].decode()
        pos += klen
        if tag == 1:
            vlen, pos = varint(rec, pos)
            pos += vlen
        entries.append((key, pos - begin))
    assert len(entries) == count
    return seq, entries


def main():
    data = open(sys.argv[1], "rb").read()
    records, bad_crc = read_records(data)
    batches = [parse_batch(r[3]) for r in records]
    if "--summary" in sys.argv:
        total = sum(len(e) for _, e in batches)
        phys = sum(r[2] for r in records)
        print("log records %d, physical %d, puts %d, bad crc %d"
              % (len(records), phys, total, bad_crc))
        return
    print("file bytes %d, logical records %d, bad crc %d" % (len(data), len(records), bad_crc))
    for i, (rec, (seq, entries)) in enumerate(zip(records, batches)):
        off, end, phys, payload, good = rec
        keys = ",".join(k for k, _ in entries)
        print("rec %d off=%d end=%d phys=%d len=%d crc=%s seq=%d count=%d keys=%s"
              % (i, off, end, phys, len(payload), "ok" if good else "BAD",
                 seq, len(entries), keys))
    if "--limits" in sys.argv:
        # Every writer put one entry, so its batch ByteSize is 12 + entry bytes.
        # Record 0 is the gate leader, alone because the queue was empty
        # when it built its group; the limit check starts at record 1.
        sizes = [[12 + n for _, n in e] for _, e in batches]
        for i, group in enumerate(sizes):
            if i == 0:
                continue
            first = group[0]
            cap = first + (128 << 10) if first <= (128 << 10) else 1 << 20
            total = sum(group)
            line = "rec %d first=%d max_size=%d sum=%d" % (i, first, cap, total)
            if i + 1 < len(sizes):
                nxt = sizes[i + 1][0]
                verdict = ">" if total + nxt > cap else "<="
                line += " next=%d sum+next=%d %s max_size" % (nxt, total + nxt, verdict)
            print(line)


main()
```

</details>

<details>
<summary>Output</summary>

```bash
leveldb-1.23/build/leveldbutil dump glog/000003.log
# -> --- offset 0; sequence 1
# ->   put 'pre' 'v-pre'
# -> --- offset 30; sequence 2
# ->   put 'w0' 'v'
# -> --- offset 55; sequence 3
# ->   put 'w1' 'v'
# ->   put 'w2' 'v'
# ->   put 'w3' 'v'
# ->   put 'w4' 'v'
# ->   put 'w5' 'v'
# ->   put 'w6' 'v'
# ->   put 'w7' 'v'
cp glog/000003.log bad.log
python3 -I -c 'b=bytearray(open("bad.log","rb").read()); b[77]^=1; open("bad.log","wb").write(b)'
python3 -I parse_log.py bad.log
# -> file bytes 116, logical records 3, bad crc 1
# -> rec 0 off=0 end=30 phys=1 len=23 crc=ok seq=1 count=1 keys=pre
# -> rec 1 off=30 end=55 phys=1 len=18 crc=ok seq=2 count=1 keys=w0
# -> rec 2 off=55 end=116 phys=1 len=54 crc=BAD seq=3 count=7 keys=w0,w2,w3,w4,w5,w6,w7
```

</details>

- `leveldbutil dump` in ba batch ở offset 0, 30, 55 với sequence 1, 2, 3, trùng `off=` và `seq=` của script đọc log.
- Record thứ ba bắt đầu ở offset 55: header log 7 byte, header batch 12 byte, byte type ở 74, độ dài key ở 75, key `w1` ở 76-77. Lật bit thấp của byte 77 biến `1` thành `0`. Key đọc ra là `w0`, và chỉ record đó báo `crc=BAD`.

Chương trình dưới đây ghi 3 `Put` với `sync=false` rồi 3 `Put` với `sync=true`, và chạy dưới `strace`. Script lọc giữ các lời gọi `write` và `fdatasync` trên file log, cùng các dòng đánh dấu mà chương trình in ra stderr.

<details>
<summary>Code (syscalls.cpp)</summary>

```cpp
// Fresh database "db": 3 Puts with sync=false, then 3 Puts with sync=true.
// Before each Put the program writes a marker line to fd 2 with one write(),
// so the marker shows up in strace output between the log syscalls.
// options.compression = kNoCompression (no table is written here anyway).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include syscalls.cpp leveldb-1.23/build/libleveldb.a -o syscalls && strace -f -o trace.txt -e trace=openat,write,fdatasync,fsync ./syscalls
#include <unistd.h>

#include <cstdio>
#include <string>

#include "leveldb/db.h"

static void marker(const std::string& text) {
  std::string line = text + "\n";
  ssize_t n = ::write(2, line.data(), line.size());
  (void)n;
}

int main() {
  leveldb::Options options;
  options.create_if_missing = true;
  options.compression = leveldb::kNoCompression;
  leveldb::DestroyDB("db", options);

  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(options, "db", &db);
  marker("open " + s.ToString());
  for (int i = 1; i <= 6; i++) {
    leveldb::WriteOptions wo;
    wo.sync = (i > 3);
    std::string key = "k" + std::to_string(i);
    std::string value = "v" + std::to_string(i);
    marker("put " + key + " sync=" + (wo.sync ? "true" : "false"));
    s = db->Put(wo, key, value);
    marker("put " + key + " -> " + s.ToString());
  }
  marker("close");
  delete db;
  return 0;
}
```

</details>

<details>
<summary>Code (log_fd.py)</summary>

```python
# Filters an strace -f -o file: drops the leading PID column, finds the fd of
# db/000003.log from its openat line, and prints the markers (fd 2), the
# writes and syncs on that fd, and every other fsync/fdatasync with the file
# name of the latest openat that returned its fd.
# Usage: python3 -I log_fd.py trace.txt
import re
import sys

name, log_fd = {}, None
for line in open(sys.argv[1]):
    line = re.sub(r'^\d+ +', '', line.rstrip('\n'))
    m = re.match(r'openat\(AT_FDCWD, "([^"]*)".* = (\d+)$', line)
    if m:
        name[m.group(2)] = m.group(1)
        if m.group(1) == 'db/000003.log':
            log_fd = m.group(2)
            print(line)
            print(f'log fd = {log_fd}')
        continue
    if line.startswith('write(2, '):
        print(line)
        continue
    m = re.match(r'(write|fdatasync|fsync)\((\d+)', line)
    if not m:
        continue
    if m.group(2) == log_fd:
        print(line)
    elif m.group(1) != 'write':
        print(f'{line}   <- {name.get(m.group(2))}')
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  syscalls.cpp leveldb-1.23/build/libleveldb.a -o syscalls \
  && strace -f -o trace.txt -e trace=openat,write,fdatasync,fsync ./syscalls 2> /dev/null
python3 -I log_fd.py trace.txt
# -> fdatasync(6)                     = 0   <- db
# -> fdatasync(5)                     = 0   <- db/MANIFEST-000001
# -> fdatasync(5)                     = 0   <- db/000001.dbtmp
# -> openat(AT_FDCWD, "db/000003.log", O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0644) = 5
# -> log fd = 5
# -> fdatasync(7)                     = 0   <- db
# -> fdatasync(6)                     = 0   <- db/MANIFEST-000002
# -> fdatasync(7)                     = 0   <- db/000002.dbtmp
# -> write(2, "open OK\n", 8)         = 8
# -> write(2, "put k1 sync=false\n", 18) = 18
# -> write(5, "\17\n\357b\23\0\1\1\0\0\0\0\0\0\0\1\0\0\0\1\2k1\2v1", 26) = 26
# -> write(2, "put k1 -> OK\n", 13)   = 13
# -> write(2, "put k2 sync=false\n", 18) = 18
# -> write(5, "hK\312\24\23\0\1\2\0\0\0\0\0\0\0\1\0\0\0\1\2k2\2v2", 26) = 26
# -> write(2, "put k2 -> OK\n", 13)   = 13
# -> write(2, "put k3 sync=false\n", 18) = 18
# -> write(5, "\2227\201[\23\0\1\3\0\0\0\0\0\0\0\1\0\0\0\1\2k3\2v3", 26) = 26
# -> write(2, "put k3 -> OK\n", 13)   = 13
# -> write(2, "put k4 sync=true\n", 17) = 17
# -> write(5, "\337~t\236\23\0\1\4\0\0\0\0\0\0\0\1\0\0\0\1\2k4\2v4", 26) = 26
# -> fdatasync(5)                     = 0
# -> write(2, "put k4 -> OK\n", 13)   = 13
# -> write(2, "put k5 sync=true\n", 17) = 17
# -> write(5, "\5\243\313\323\23\0\1\5\0\0\0\0\0\0\0\1\0\0\0\1\2k5\2v5", 26) = 26
# -> fdatasync(5)                     = 0
# -> write(2, "put k5 -> OK\n", 13)   = 13
# -> write(2, "put k6 sync=true\n", 17) = 17
# -> write(5, "b\262\346%\23\0\1\6\0\0\0\0\0\0\0\1\0\0\0\1\2k6\2v6", 26) = 26
# -> fdatasync(5)                     = 0
# -> write(2, "put k6 -> OK\n", 13)   = 13
# -> write(2, "close\n", 6)           = 6
```

</details>

- Mỗi `Put` là đúng một `write(5, ..., 26)`. `PosixWritableFile` có buffer 64 KiB ([`util/env_posix.cc` dòng 58](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L58)), nhưng `EmitPhysicalRecord` gọi `Flush()` sau mỗi record vật lý ([`db/log_writer.cc` dòng 98-105](https://github.com/google/leveldb/blob/1.23/db/log_writer.cc#L98-L105)). Buffer chỉ gộp header và payload của một record vào một lời gọi `write`.
- `sync=true` thêm đúng một `fdatasync(5)` sau `write` ([`db/db_impl.cc` dòng 1232-1233](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1232-L1233), [`util/env_posix.cc` dòng 380-384](https://github.com/google/leveldb/blob/1.23/util/env_posix.cc#L380-L384)). `sync=false` không có sync nào.
- Các `fdatasync` trước dòng `open OK` thuộc `DB::Open`: thư mục, MANIFEST, và file `.dbtmp` của `CURRENT` (mục 3.3).

Comment của `WriteOptions::sync` mô tả ngữ nghĩa khi crash ([`include/leveldb/options.h` dòng 168-182](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L168-L182)). Ghi với `sync=false` giống `write()`: process chết thì không mất gì, máy crash thì có thể mất vài lần ghi gần nhất. Ghi với `sync=true` giống `write()` rồi `fsync()`. Lab không chạy ca máy crash.

Giá của một `fdatasync`, và phần group commit bù lại khi nhiều thread cùng ghi, được đo ở [lsm.md mục 3.1](../lsm/lsm.md#31-hàng-đợi-writer-và-group-commit). Trên máy đo, một thread ghi `sync=true` tốn 1088 µs mỗi `Put`, còn `sync=false` tốn 6.40 µs.

Sync lỗi thì database chuyển sang trạng thái lỗi. `RecordBackgroundError` giữ lỗi đó, và mọi lần ghi sau trả về lỗi này ở nhánh đầu của `MakeRoomForWrite` ([lsm.md mục 3.2](../lsm/lsm.md#32-chuyển-memtable-và-chặn-ghi)). Comment ở [dòng 1242-1247](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1242-L1247) nói lý do: không biết record vừa ghi có còn khi mở lại hay không.

Sau log, `InsertInto` chèn từng thao tác vào memtable với sequence tăng dần (mục 4.4). Leader chèn khi không giữ `mutex_`. Nó là thread duy nhất chèn vào memtable, còn reader đọc skip list mà không cần lock ([memtable.md mục 6](memtable/memtable.md#6-đọc-và-ghi-đồng-thời)).

Khi mở database, LevelDB replay log vào memtable và kiểm CRC của từng record, kể cả khi `paranoid_checks` tắt ([`db/db_impl.cc` dòng 418-422](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L418-L422)). Chương trình dưới đây làm hỏng file log theo ba cách rồi mở lại database, mỗi cách hai lần: `paranoid_checks` tắt (mặc định) rồi bật. Ba cách là lật một bit trong value, thay bằng một record CRC đúng nhưng payload chỉ 5 byte, và thay bằng một record CRC đúng chứa batch có type 5 ở record thứ ba.

<details>
<summary>Code</summary>

```cpp
// Damages db/000003.log and reopens the database with paranoid_checks false
// and true. Prints the Open/Get statuses and the db/LOG lines written by that
// Open, with the timestamp and thread id columns removed.
//   checksum: the log_bytes record with one payload byte flipped.
//   too small: a log record with a valid CRC whose payload is 5 bytes.
//   bad tag: a valid-CRC record holding the 36-byte batch of batch_bytes with
//            the type byte of record 3 set to 0x05.
// options.compression = kNoCompression so table sizes do not depend on snappy.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include log_corrupt.cpp leveldb-1.23/build/libleveldb.a -o log_corrupt && ./log_corrupt
#include <cstdio>
#include <fstream>
#include <algorithm>
#include <string>
#include <vector>

#include "db/db_impl.h"
#include "db/dbformat.h"
#include "db/log_writer.h"
#include "db/write_batch_internal.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/write_batch.h"

static leveldb::Options base_options() {
  leveldb::Options options;
  options.create_if_missing = true;
  options.compression = leveldb::kNoCompression;
  return options;
}

// Fresh database whose 000003.log holds Put("k1","v1") (as in log_bytes).
static void make_db() {
  leveldb::Options options = base_options();
  leveldb::DestroyDB("db", options);
  leveldb::DB* db = nullptr;
  leveldb::DB::Open(options, "db", &db);
  db->Put(leveldb::WriteOptions(), "k1", "v1");
  delete db;
}

// Fresh database, then 000003.log replaced by one record holding payload.
static void make_db_with_record(const std::string& payload) {
  make_db();
  leveldb::WritableFile* file = nullptr;
  leveldb::Env::Default()->NewWritableFile("db/000003.log", &file);
  leveldb::log::Writer writer(file);
  writer.AddRecord(payload);
  file->Close();
  delete file;
}

static void flip_byte(const char* path, long off) {
  std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
  f.seekg(off);
  char c = 0;
  f.get(c);
  f.seekp(off);
  f.put(static_cast<char>(c ^ 0x01));
  std::printf("flip byte %ld of %s: 0x%02x -> 0x%02x\n", off, path,
              static_cast<unsigned char>(c),
              static_cast<unsigned char>(c ^ 0x01));
}

static void print_log() {
  std::ifstream in("db/LOG");
  std::string line;
  while (std::getline(in, line)) {
    size_t p = line.find(' ');
    p = line.find(' ', p + 1);
    if (line.compare(p + 1, 7, "Delete ") == 0) continue;
    std::printf("  LOG: %s\n", line.substr(p + 1).c_str());
  }
}

static void reopen(bool paranoid) {
  leveldb::Options options = base_options();
  options.paranoid_checks = paranoid;
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(options, "db", &db);
  std::printf(" paranoid_checks=%s\n", paranoid ? "true" : "false");
  std::printf("  Open -> %s\n", s.ToString().c_str());
  if (s.ok()) {
    for (const char* key : {"k1", "k2", "key3"}) {
      std::string value;
      s = db->Get(leveldb::ReadOptions(), key, &value);
      std::printf("  Get(%s) -> %s%s%s\n", key, s.ToString().c_str(),
                  s.ok() ? " " : "", s.ok() ? value.c_str() : "");
    }
    std::vector<std::string> files;
    leveldb::Env::Default()->GetChildren("db", &files);
    std::sort(files.begin(), files.end());
    std::printf("  files:");
    for (const std::string& f : files) {
      if (f != "." && f != "..") std::printf(" %s", f.c_str());
    }
    std::printf("\n");
    leveldb::Iterator* it =
        static_cast<leveldb::DBImpl*>(db)->TEST_NewInternalIterator();
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      leveldb::ParsedInternalKey ikey;
      leveldb::ParseInternalKey(it->key(), &ikey);
      std::printf("  internal key %s\n", ikey.DebugString().c_str());
    }
    delete it;
    delete db;
  }
  print_log();
}

int main() {
  std::printf("case checksum\n");
  for (bool paranoid : {false, true}) {
    make_db();
    flip_byte("db/000003.log", 25);
    reopen(paranoid);
  }

  std::printf("case too small\n");
  for (bool paranoid : {false, true}) {
    make_db_with_record("abcde");
    reopen(paranoid);
  }

  leveldb::WriteBatch batch;
  batch.Put("k1", "v1");
  batch.Delete("k2");
  batch.Put("key3", "value3");
  leveldb::WriteBatchInternal::SetSequence(&batch, 100);
  std::string bad = leveldb::WriteBatchInternal::Contents(&batch).ToString();
  bad[23] = 0x05;
  std::printf("case bad tag\n");
  for (bool paranoid : {false, true}) {
    make_db_with_record(bad);
    reopen(paranoid);
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  log_corrupt.cpp leveldb-1.23/build/libleveldb.a -o log_corrupt && ./log_corrupt
# -> case checksum
# -> flip byte 25 of db/000003.log: 0x31 -> 0x30
# ->  paranoid_checks=false
# ->   Open -> OK
# ->   Get(k1) -> NotFound: 
# ->   Get(k2) -> NotFound: 
# ->   Get(key3) -> NotFound: 
# ->   files: 000005.log CURRENT LOCK LOG LOG.old MANIFEST-000004
# ->   LOG: Recovering log #3
# ->   LOG: (ignoring error) db/000003.log: dropping 26 bytes; Corruption: checksum mismatch
# -> flip byte 25 of db/000003.log: 0x31 -> 0x30
# ->  paranoid_checks=true
# ->   Open -> Corruption: checksum mismatch
# ->   LOG: Recovering log #3
# ->   LOG: db/000003.log: dropping 26 bytes; Corruption: checksum mismatch
# -> case too small
# ->  paranoid_checks=false
# ->   Open -> OK
# ->   Get(k1) -> NotFound: 
# ->   Get(k2) -> NotFound: 
# ->   Get(key3) -> NotFound: 
# ->   files: 000005.log CURRENT LOCK LOG LOG.old MANIFEST-000004
# ->   LOG: Recovering log #3
# ->   LOG: (ignoring error) db/000003.log: dropping 5 bytes; Corruption: log record too small
# ->  paranoid_checks=true
# ->   Open -> Corruption: log record too small
# ->   LOG: Recovering log #3
# ->   LOG: db/000003.log: dropping 5 bytes; Corruption: log record too small
# -> case bad tag
# ->  paranoid_checks=false
# ->   Open -> OK
# ->   Get(k1) -> OK v1
# ->   Get(k2) -> NotFound: 
# ->   Get(key3) -> NotFound: 
# ->   files: 000005.ldb 000006.log CURRENT LOCK LOG LOG.old MANIFEST-000004
# ->   internal key 'k1' @ 100 : 1
# ->   internal key 'k2' @ 101 : 0
# ->   LOG: Recovering log #3
# ->   LOG: Ignoring error Corruption: unknown WriteBatch tag
# ->   LOG: Level-0 table #5: started
# ->   LOG: Level-0 table #5: 128 bytes OK
# ->  paranoid_checks=true
# ->   Open -> Corruption: unknown WriteBatch tag
# ->   LOG: Recovering log #3
```

</details>

<div align="center">

| Ca | `paranoid_checks=false` | `paranoid_checks=true` |
|:---|:---|:---|
| Sai CRC | `Open` OK, mất cả record, `LOG` ghi `dropping 26 bytes` | `Corruption: checksum mismatch` |
| Record dưới 12 byte | `Open` OK, `LOG` ghi `log record too small` | `Corruption: log record too small` |
| Type lạ trong batch | `Open` OK, `k1` và bản xoá `k2` được áp dụng, `key3` mất | `Corruption: unknown WriteBatch tag` |

</div>

- Sai CRC: reader bỏ cả phần còn lại của buffer, không chỉ record hỏng, vì trường độ dài cũng có thể đã hỏng (comment ở [`db/log_reader.cc` dòng 248-251](https://github.com/google/leveldb/blob/1.23/db/log_reader.cc#L248-L251)). File chỉ 26 byte nên `dropping 26 bytes`.
- Lỗi không lên tới `Open` vì reporter chỉ giữ con trỏ tới status khi `paranoid_checks` bật ([`db/db_impl.cc` dòng 393-398](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L393-L398), [417](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L417)). Lỗi trong batch thì `MaybeIgnoreError` đổi thành OK và chỉ ghi `LOG` ([dòng 216-223](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L216-L223), gọi ở [dòng 444-445](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L444-L445)).
- Type lạ: CRC đúng nên batch được nạp, và `InsertInto` chèn hai record đầu rồi mới gặp type 5 (mục 5.1). Mặc định, batch bị áp dụng một nửa, trái với tính nguyên tử của batch.

> **Với options mặc định, `Put` đã trả OK vẫn có thể mất khi mở lại, và `Open` không báo lỗi.** Dấu vết duy nhất là một dòng trong `LOG`. Muốn `Open` trả lỗi thay vì bỏ qua thì bật `paranoid_checks`.

## 6. MANIFEST và VersionEdit

Mỗi lần flush hay compaction tạo một version mới (mục 2), và phần thay đổi được ghi vào MANIFEST thành một `VersionEdit`. Level và version viết ở [lsm.md mục 5](../lsm/lsm.md#5-level-và-version). Mục này là định dạng của MANIFEST trên đĩa.

Các lab ở mục này dùng database 58000 `Put` mà chương trình đầu [lsm.md mục 5.1](../lsm/lsm.md#51-cấu-trúc-level) tạo ra: key ngẫu nhiên 16 chữ số, value 1000 byte, L0 2 file, L1 5 file, L2 20 file. Script chạy lặp ở mục đó lưu database này ở `keep/run4/db`, và các lab chép nó về `db`. Muốn chạy lại các lab này thì chạy script đó trước. Khi đó `keep/run4/db` thường là database khác, vì 10 lần chạy cho 8 tập file, nên số trong các lab sẽ khác.

MANIFEST là log của các `VersionEdit`. File dùng đúng định dạng của file `.log`: block 32 KiB, mỗi record có header 7 byte với CRC32C có mask (mục 5.2). Chỗ khác là payload: mỗi record là một edit đã mã hoá, không phải một batch. Theo `doc/impl.md`, MANIFEST liệt kê các table của từng level, dải key của chúng và các metadata khác, và mọi thay đổi trên tập file được nối vào cuối log ([dòng 46-50](https://github.com/google/leveldb/blob/1.23/doc/impl.md?plain=1#L46-L50)).

MANIFEST có hai loại record:

- Record đầu tiên của mỗi MANIFEST là một snapshot. `WriteSnapshot` gom tên comparator, compact pointer của từng level và mọi file của version hiện tại vào một edit ([`db/version_set.cc` dòng 1070-1098](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1070-L1098)). Compact pointer của một level là key lớn nhất của đầu vào ở level đó trong lần compaction trước ([dòng 1439-1444](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1439-L1444)). Lần compaction sau ở level đó lấy file đầu tiên có key lớn nhất vượt pointer ([dòng 1267-1279](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1267-L1279), [lsm.md mục 7.1](../lsm/lsm.md#71-chọn-compaction)).
- Mỗi lần tập file đổi, `LogAndApply` ghi thêm một edit rồi sync file ([dòng 822-828](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L822-L828)). Edit này luôn có log number, prev log number, next file number và last sequence ([dòng 777-790](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L777-L790)). Edit của một lần flush thêm một file ([`db/db_impl.cc` dòng 538-539](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L538-L539)). Edit của một compaction xoá các file đầu vào, thêm các file đầu ra ([dòng 882-887](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L882-L887)), và ghi compact pointer của level đầu vào.

Khi mở database, `VersionSet::Recover` đọc MANIFEST từ đầu và áp lần lượt từng edit ([dòng 903-946](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L903-L946)). Bốn trường số lấy giá trị của edit cuối cùng có trường đó.

`EncodeTo` ghi các trường theo một thứ tự cố định, mỗi trường bắt đầu bằng một tag varint ([`db/version_edit.cc` dòng 41-84](https://github.com/google/leveldb/blob/1.23/db/version_edit.cc#L41-L84)). Comment ghi rõ số tag nằm trên đĩa nên không được đổi ([dòng 12-24](https://github.com/google/leveldb/blob/1.23/db/version_edit.cc#L12-L24)). Bảng dưới lấy byte thật của record `#0` và `#19` trong MANIFEST của lab bên dưới, theo đúng thứ tự trong record:

<div align="center">

| Tag | Hằng | Giá trị sau tag | Byte thật | Đọc ra |
|---:|:---|:---|:---|:---|
| 1 | `kComparator` | Chuỗi có tiền tố độ dài | `01 1a 6c 65 76 ...` | `leveldb.BytewiseComparator`, 26 byte |
| 2 | `kLogNumber` | varint64 | `02 3b` | 59 |
| 9 | `kPrevLogNumber` | varint64 | `09 00` | 0 |
| 3 | `kNextFileNumber` | varint64 | `03 45` | 69 |
| 4 | `kLastSequence` | varint64 | `04 90 c5 03` | 58000 |
| 5 | `kCompactPointer` | Level, internal key có tiền tố độ dài | `05 01 18 39 ... 01 ed a2 00 00 00 00 00` | L1, `'9999996912958867' @ 41709 : 1` |
| 6 | `kDeletedFile` | Level, số file | `06 01 42` | L1, file 66 |
| 7 | `kNewFile` | Level, số file, cỡ, smallest, largest | `07 02 43 84 80 81 01 18 ...` | L2, file 67, 2113540 byte |

</div>

- Số tag 8 bỏ trống. Comment ở [dòng 22](https://github.com/google/leveldb/blob/1.23/db/version_edit.cc#L22) ghi nó từng dùng cho "large value refs".
- `90 c5 03`: bỏ bit cao của từng byte được 16, 69, 3, nên giá trị là $16 + 69 \cdot 128 + 3 \cdot 16384 = 58000$ (công thức ở mục 4.1). Tương tự, `84 80 81 01` là $4 + 0 \cdot 128 + 1 \cdot 16384 + 1 \cdot 2097152 = 2113540$.
- Internal key kết thúc bằng 8 byte tag little-endian (mục 4.2). `01 ed a2 00 00 00 00 00` đọc ra $10677505 = 41709 \cdot 256 + 1$, tức sequence 41709, type 1.

Các phép tính ở trên:

```bash
python3 - <<'EOF'
def varint(bs):
    v = 0
    for i, b in enumerate(bs):
        v |= (b & 0x7F) << (7 * i)
    return v

print(varint([0x90, 0xC5, 0x03]), varint([0x84, 0x80, 0x81, 0x01]))
t = int.from_bytes(bytes([0x01, 0xED, 0xA2, 0, 0, 0, 0, 0]), "little")
print(t, t >> 8, t & 0xFF)
EOF
# -> 58000 2113540
# -> 10677505 41709 1
```

Chương trình Python dưới đây đọc MANIFEST của database ở [lsm.md mục 5.1](../lsm/lsm.md#51-cấu-trúc-level) mà không dùng code LevelDB. Nó kiểm CRC từng record, decode từng edit, áp các edit để dựng tập file cuối, rồi so tập file đó với `leveldb.sstables`. Nó cũng in từng edit theo định dạng của `leveldbutil dump` để so từng dòng.

<details>
<summary>Code</summary>

```python
# Independent MANIFEST decoder for LevelDB 1.23 (no LevelDB code).
# Reads 32 KiB blocks, 7-byte record headers, checks masked CRC32C,
# joins FULL/FIRST/MIDDLE/LAST fragments, decodes VersionEdit tags
# (db/version_edit.cc), applies the edits and prints the final file set.
# Run:
#   python3 -I manifest.py db/MANIFEST-000002 [--sstables F] [--dump F]
#                          [--hex N|mixed]... [--limit K] [--no-edits]
# "--hex mixed" picks the smallest compaction edit that has both deleted
# and new files; "--limit K" prints only the first K fields of a hex dump.
import struct
import sys

BLOCK = 32768
HEADER = 7
TYPES = {0: "ZERO", 1: "FULL", 2: "FIRST", 3: "MIDDLE", 4: "LAST"}
TAGS = {1: "comparator", 2: "log number", 3: "next file number",
        4: "last sequence", 5: "compact pointer", 6: "deleted file",
        7: "new file", 9: "prev log number"}


def make_table():
    table = []
    for i in range(256):
        c = i
        for _ in range(8):
            c = (c >> 1) ^ 0x82F63B78 if c & 1 else c >> 1
        table.append(c)
    return table


CRC_TABLE = make_table()


def crc32c(data):
    c = 0xFFFFFFFF
    for b in data:
        c = CRC_TABLE[(c ^ b) & 0xFF] ^ (c >> 8)
    return c ^ 0xFFFFFFFF


def unmask(m):
    rot = (m - 0xA282EAD8) & 0xFFFFFFFF
    return ((rot >> 17) | (rot << 15)) & 0xFFFFFFFF


def read_records(data):
    """Return (records, stats). Each record: dict(off, frags, payload)."""
    pos = 0
    recs = []
    cur = None
    stats = {"blocks": (len(data) + BLOCK - 1) // BLOCK, "crc_ok": 0,
             "crc_bad": 0, "pad": 0}
    for t in TYPES.values():
        stats[t] = 0
    while pos < len(data):
        left = BLOCK - pos % BLOCK
        if left < HEADER:
            stats["pad"] += left
            pos += left
            continue
        if pos + HEADER > len(data):
            break
        stored, length, typ = struct.unpack_from("<IHB", data, pos)
        payload = data[pos + HEADER:pos + HEADER + length]
        ok = unmask(stored) == crc32c(bytes([typ]) + payload)
        stats["crc_ok" if ok else "crc_bad"] += 1
        if not ok:
            # VersionSet::Recover stops at the first corrupted record
            print("crc mismatch in record header @%d: stored 0x%08x masked "
                  "-> 0x%08x, computed 0x%08x; stop" %
                  (pos, stored, unmask(stored),
                   crc32c(bytes([typ]) + payload)))
            break
        stats[TYPES.get(typ, "ZERO")] += 1
        frag = (pos, length, typ, stored)
        if typ == 1:
            recs.append({"off": pos, "frags": [frag], "payload": payload})
        elif typ == 2:
            cur = {"off": pos, "frags": [frag], "payload": payload}
        elif typ == 3 and cur:
            cur["frags"].append(frag)
            cur["payload"] += payload
        elif typ == 4 and cur:
            cur["frags"].append(frag)
            cur["payload"] += payload
            recs.append(cur)
            cur = None
        pos += HEADER + length
    return recs, stats


def varint(buf, i):
    shift = 0
    v = 0
    while True:
        b = buf[i]
        i += 1
        v |= (b & 0x7F) << shift
        if b < 0x80:
            return v, i
        shift += 7


def decode_edit(buf):
    """Return (edit dict, list of fields (start, end, text))."""
    e = {"cp": [], "del": [], "add": []}
    fields = []
    i = 0

    def take_varint(name):
        nonlocal i
        s = i
        v, i = varint(buf, i)
        fields.append((s, i, "%s %d" % (name, v)))
        return v

    def take_ikey(name):
        nonlocal i
        n = take_varint(name + " length")
        s = i
        user = buf[s:s + n - 8]
        trailer = struct.unpack_from("<Q", buf, s + n - 8)[0]
        fields.append((s, s + n - 8, "%s user key '%s'" %
                       (name, user.decode("latin-1"))))
        fields.append((s + n - 8, s + n, "%s trailer: seq %d type %d" %
                       (name, trailer >> 8, trailer & 0xFF)))
        i = s + n
        return (user, trailer >> 8, trailer & 0xFF)

    while i < len(buf):
        s = i
        tag, i = varint(buf, i)
        fields.append((s, i, "tag %d = %s" % (tag, TAGS.get(tag, "?"))))
        if tag == 1:
            n = take_varint("length")
            e["comparator"] = buf[i:i + n].decode("latin-1")
            fields.append((i, i + n, '"%s"' % e["comparator"]))
            i += n
        elif tag in (2, 3, 4, 9):
            key = {2: "log", 3: "next", 4: "last_seq", 9: "prev_log"}[tag]
            e[key] = take_varint("value")
        elif tag == 5:
            lvl = take_varint("level")
            e["cp"].append((lvl, take_ikey("key")))
        elif tag == 6:
            lvl = take_varint("level")
            e["del"].append((lvl, take_varint("file number")))
        elif tag == 7:
            lvl = take_varint("level")
            num = take_varint("file number")
            size = take_varint("file size")
            small = take_ikey("smallest")
            large = take_ikey("largest")
            e["add"].append((lvl, num, size, small, large))
        else:
            raise ValueError("unknown tag %d at %d" % (tag, s))
    return e, fields


def esc(b):
    out = ""
    for c in b:
        out += chr(c) if 0x20 <= c <= 0x7E else "\\x%02x" % c
    return out


def ikey_str(k):
    return "'%s' @ %d : %d" % (esc(k[0]), k[1], k[2])


def dump_text(off, e):
    """Same text as VersionEdit::DebugString in leveldbutil dump."""
    r = "--- offset %d; VersionEdit {" % off
    if "comparator" in e:
        r += "\n  Comparator: " + e["comparator"]
    for key, label in (("log", "LogNumber"), ("prev_log", "PrevLogNumber"),
                       ("next", "NextFile"), ("last_seq", "LastSeq")):
        if key in e:
            r += "\n  %s: %d" % (label, e[key])
    for lvl, k in e["cp"]:
        r += "\n  CompactPointer: %d %s" % (lvl, ikey_str(k))
    for lvl, num in sorted(set(e["del"])):
        r += "\n  RemoveFile: %d %d" % (lvl, num)
    for lvl, num, size, sm, lg in e["add"]:
        r += "\n  AddFile: %d %d %d %s .. %s" % (lvl, num, size,
                                                 ikey_str(sm), ikey_str(lg))
    return r + "\n}\n"


def group(pairs):
    by = {}
    for lvl, num in pairs:
        by.setdefault(lvl, []).append(num)
    return " ".join("L%d:%s" % (l, ",".join(str(n) for n in sorted(v)))
                    for l, v in sorted(by.items()))


def kind(e):
    dels = {n for _, n in e["del"]}
    adds = {a[1] for a in e["add"]}
    if "comparator" in e:
        return "snapshot" if "log" not in e else "newdb"
    if dels and adds and dels == adds:
        return "move"
    if dels:
        return "compact"
    if adds:
        return "flush"
    return "meta"


def ikey_order(k):
    # user key ascending, then (seq << 8 | type) descending
    return (k[0], -((k[1] << 8) | k[2]))


def apply_edits(edits):
    levels = [dict() for _ in range(7)]
    meta = {}
    for e in edits:
        for lvl, num in e["del"]:
            levels[lvl].pop(num, None)
        for a in e["add"]:
            levels[a[0]][a[1]] = a
        for key in ("comparator", "log", "prev_log", "next", "last_seq"):
            if key in e:
                meta[key] = e[key]
    return levels, meta


def version_text(levels):
    r = ""
    for lvl in range(7):
        r += "--- level %d ---\n" % lvl
        files = sorted(levels[lvl].values(),
                       key=lambda a: (ikey_order(a[3]), a[1]))
        for _, num, size, sm, lg in files:
            r += " %d:%d[%s .. %s]\n" % (num, size, ikey_str(sm), ikey_str(lg))
    return r


def compare(name, mine, theirs):
    a = [l.rstrip() for l in mine.splitlines()]
    b = [l.rstrip() for l in theirs.splitlines()]
    same = sum(1 for x, y in zip(a, b) if x == y)
    print("compare %s: %d lines vs %d lines, match %d, differ %d" %
          (name, len(a), len(b), same, max(len(a), len(b)) - same))
    for x, y in zip(a, b):
        if x != y:
            print("  first diff: mine %r / theirs %r" % (x, y))
            break


def file_off(rec, rel):
    """Map an offset inside the joined payload to a file offset."""
    for pos, length, _, _ in rec["frags"]:
        if rel < length:
            return pos + HEADER + rel
        rel -= length
    return -1


def hexdump(rec, idx, fields, limit):
    print("hex of record #%d at file offset %d (%d fragment(s), "
          "%d payload bytes)" % (idx, rec["off"], len(rec["frags"]),
                                 len(rec["payload"])))
    for pos, length, typ, stored in rec["frags"]:
        print("  hdr  @%-5d %s  crc 0x%08x masked -> 0x%08x, len %d, type %d %s"
              % (pos, " ".join("%02x" % b for b in
                               struct.pack("<IHB", stored, length, typ)),
                 stored, unmask(stored), length, typ, TYPES[typ]))
    buf = rec["payload"]
    for n, (s, e, text) in enumerate(fields):
        if n == limit:
            print("  ... %d more fields" % (len(fields) - limit))
            break
        chunk = buf[s:e]
        for k in range(0, len(chunk), 16):
            hx = " ".join("%02x" % b for b in chunk[k:k + 16])
            label = text if k == 0 else ""
            print("  +%-4d @%-5d %-47s %s" % (s + k, file_off(rec, s + k), hx,
                                             label))


def main():
    args = sys.argv[1:]
    path = args.pop(0)
    opts = {"--sstables": None, "--dump": None, "--limit": "1000"}
    hexes = []
    show_edits = True
    while args:
        a = args.pop(0)
        if a == "--hex":
            hexes.append(args.pop(0))
        elif a == "--no-edits":
            show_edits = False
        else:
            opts[a] = args.pop(0)

    print("crc32c('123456789') = 0x%08x (expect 0xe3069283)" %
          crc32c(b"123456789"))
    data = open(path, "rb").read()
    recs, st = read_records(data)
    print("%s: %d bytes, %d block(s), %d records; fragments FULL %d FIRST %d "
          "MIDDLE %d LAST %d; crc ok %d bad %d; trailer padding %d bytes" %
          (path.split("/")[-1], len(data), st["blocks"], len(recs),
           st["FULL"], st["FIRST"], st["MIDDLE"], st["LAST"], st["crc_ok"],
           st["crc_bad"], st["pad"]))

    for idx, rec in enumerate(recs):
        if len(rec["frags"]) > 1:
            print("record #%d spans %d fragments: %s" % (
                idx, len(rec["frags"]), ", ".join(
                    "%s @%d len %d (block %d)" % (TYPES[t], p, n, p // BLOCK)
                    for p, n, t, _ in rec["frags"])))

    edits = []
    decoded = []
    for idx, rec in enumerate(recs):
        e, fields = decode_edit(rec["payload"])
        edits.append(e)
        decoded.append(fields)
        cut = 0
        frags = rec["frags"]
        for k in range(len(frags) - 1):
            cut += frags[k][1]
            inside = [f for f in fields if f[0] < cut < f[1]]
            where = ("inside field +%d..+%d (%s)" % inside[0] if inside
                     else "between two fields")
            print("record #%d: %s/%s boundary at payload +%d falls %s" %
                  (idx, TYPES[frags[k][2]], TYPES[frags[k + 1][2]], cut, where))
        if not show_edits:
            continue
        parts = []
        if "comparator" in e:
            parts.append("cmp " + e["comparator"])
        for key in ("log", "prev_log", "next", "last_seq"):
            if key in e:
                parts.append("%s %d" % (key, e[key]))
        for lvl, k in e["cp"]:
            parts.append("cp L%d:'%s'@%d" % (lvl, esc(k[0]), k[1]))
        if e["del"]:
            parts.append("del " + group(e["del"]))
        if e["add"]:
            parts.append("add " + group([(a[0], a[1]) for a in e["add"]]))
        print("#%-3d @%-5d len %-4d %-8s %s" % (idx, rec["off"],
                                                len(rec["payload"]), kind(e),
                                                " | ".join(parts)))

    kinds = {}
    for e in edits:
        kinds[kind(e)] = kinds.get(kind(e), 0) + 1
    print("edit kinds: " + ", ".join("%s %d" % kv for kv in sorted(kinds.items())))

    levels, meta = apply_edits(edits)
    print("final: " + ", ".join("%s %s" % kv for kv in sorted(meta.items())))
    for lvl in range(7):
        files = sorted(levels[lvl].values(),
                       key=lambda a: (ikey_order(a[3]), a[1]))
        if not files:
            continue
        over = 0
        for x in range(len(files)):
            for y in range(x + 1, len(files)):
                a, b = files[x], files[y]
                if a[3][0] <= b[4][0] and b[3][0] <= a[4][0]:
                    over += 1
        pairs = len(files) * (len(files) - 1) // 2
        print("final L%d: %d files, %d bytes, overlapping key-range pairs "
              "%d of %d" % (lvl, len(files), sum(f[2] for f in files),
                            over, pairs))

    if opts["--sstables"]:
        compare("with leveldb.sstables", version_text(levels),
                open(opts["--sstables"]).read())
    if opts["--dump"]:
        mine = "".join(dump_text(r["off"], e) for r, e in zip(recs, edits))
        compare("with leveldbutil dump", mine, open(opts["--dump"]).read())

    for h in hexes:
        if h == "mixed":
            mixed = [i for i, e in enumerate(edits)
                     if kind(e) == "compact" and e["add"]]
            idx = min(mixed, key=lambda i: len(recs[i]["payload"]))
        else:
            idx = int(h)
        hexdump(recs[idx], idx, decoded[idx], int(opts["--limit"]))


main()
```

</details>

<details>
<summary>Output</summary>

```bash
cat db/CURRENT
leveldb-1.23/build/leveldbutil dump db/MANIFEST-000002 > dump.txt
python3 -I manifest.py db/MANIFEST-000002 --sstables sstables.txt --dump dump.txt --hex 0 --hex mixed
# -> MANIFEST-000002
# -> crc32c('123456789') = 0xe3069283 (expect 0xe3069283)
# -> MANIFEST-000002: 5003 bytes, 1 block(s), 27 records; fragments FULL 27 FIRST 0 MIDDLE 0 LAST 0; crc ok 27 bad 0; trailer padding 0 bytes
# -> #0   @0     len 28   snapshot cmp leveldb.BytewiseComparator
# -> #1   @35    len 8    meta     log 3 | prev_log 0 | next 4 | last_seq 0
# -> #2   @50    len 66   flush    log 4 | prev_log 0 | next 6 | last_seq 4543 | add L2:5
# -> #3   @123   len 66   flush    log 6 | prev_log 0 | next 8 | last_seq 9807 | add L1:7
# -> #4   @196   len 66   flush    log 8 | prev_log 0 | next 10 | last_seq 13718 | add L0:9
# -> #5   @269   len 67   flush    log 10 | prev_log 0 | next 12 | last_seq 17599 | add L0:11
# -> #6   @343   len 67   flush    log 12 | prev_log 0 | next 14 | last_seq 20491 | add L0:13
# -> #7   @417   len 67   flush    log 14 | prev_log 0 | next 16 | last_seq 25562 | add L0:15
# -> #8   @491   len 67   flush    log 18 | prev_log 0 | next 20 | last_seq 29091 | add L0:19
# -> #9   @565   len 67   flush    log 24 | prev_log 0 | next 26 | last_seq 32870 | add L0:25
# -> #10  @639   len 67   flush    log 30 | prev_log 0 | next 32 | last_seq 36847 | add L0:31
# -> #11  @713   len 621  compact  log 30 | prev_log 0 | next 32 | last_seq 37277 | cp L0:'9998450616455810'@15452 | del L0:9,11,13,15 L1:7 | add L1:16,17,20,21,22,23,26,27,28,29
# -> #12  @1341  len 67   flush    log 36 | prev_log 0 | next 38 | last_seq 40931 | add L0:37
# -> #13  @1415  len 67   flush    log 42 | prev_log 0 | next 44 | last_seq 44787 | add L0:43
# -> #14  @1489  len 67   flush    log 47 | prev_log 0 | next 50 | last_seq 48304 | add L0:49
# -> #15  @1563  len 753  compact  log 47 | prev_log 0 | next 50 | last_seq 49055 | cp L1:'9998450616455810'@15452 | del L1:16,17,20,21,22,23,26,27,28,29 L2:5 | add L2:32,33,34,35,38,39,40,41,44,45,46,48
# -> #16  @2323  len 67   flush    log 54 | prev_log 0 | next 56 | last_seq 52685 | add L0:55
# -> #17  @2397  len 67   flush    log 59 | prev_log 0 | next 61 | last_seq 56950 | add L0:60
# -> #18  @2471  len 794  compact  log 59 | prev_log 0 | next 67 | last_seq 57101 | cp L0:'9999996912958867'@41709 | del L0:19,25,31,37,43,49 | add L1:50,51,52,53,56,57,58,61,62,63,64,65,66
# -> #19  @3272  len 156  compact  log 59 | prev_log 0 | next 69 | last_seq 58000 | cp L1:'9999996912958867'@41709 | del L1:66 L2:48 | add L2:67,68
# -> #20  @3435  len 217  compact  log 59 | prev_log 0 | next 72 | last_seq 58000 | cp L1:'0852916731247714'@34145 | del L1:50 L2:32,33 | add L2:69,70,71
# -> #21  @3659  len 217  compact  log 59 | prev_log 0 | next 75 | last_seq 58000 | cp L1:'1719554514993221'@37274 | del L1:51 L2:34,71 | add L2:72,73,74
# -> #22  @3883  len 217  compact  log 59 | prev_log 0 | next 78 | last_seq 58000 | cp L1:'2577041430138773'@29343 | del L1:52 L2:35,74 | add L2:75,76,77
# -> #23  @4107  len 217  compact  log 59 | prev_log 0 | next 81 | last_seq 58000 | cp L1:'3423162820478325'@23931 | del L1:53 L2:38,77 | add L2:78,79,80
# -> #24  @4331  len 217  compact  log 59 | prev_log 0 | next 84 | last_seq 58000 | cp L1:'4257851664750075'@42982 | del L1:56 L2:39,80 | add L2:81,82,83
# -> #25  @4555  len 217  compact  log 59 | prev_log 0 | next 87 | last_seq 58000 | cp L1:'5099890867610907'@46329 | del L1:57 L2:40,83 | add L2:84,85,86
# -> #26  @4779  len 217  compact  log 59 | prev_log 0 | next 90 | last_seq 58000 | cp L1:'5953978875479590'@31344 | del L1:58 L2:41,86 | add L2:87,88,89
# -> edit kinds: compact 11, flush 14, meta 1, snapshot 1
# -> final: comparator leveldb.BytewiseComparator, last_seq 58000, log 59, next 90, prev_log 0
# -> final L0: 2 files, 8254830 bytes, overlapping key-range pairs 1 of 1
# -> final L1: 5 files, 8527590 bytes, overlapping key-range pairs 0 of 10
# -> final L2: 20 files, 40969270 bytes, overlapping key-range pairs 0 of 190
# -> compare with leveldb.sstables: 34 lines vs 34 lines, match 34, differ 0
# -> compare with leveldbutil dump: 287 lines vs 287 lines, match 287, differ 0
# -> hex of record #0 at file offset 0 (1 fragment(s), 28 payload bytes)
# ->   hdr  @0     56 f9 b8 f8 1c 00 01  crc 0xf8b8f956 masked -> 0x073f2b1b, len 28, type 1 FULL
# ->   +0    @7     01                                              tag 1 = comparator
# ->   +1    @8     1a                                              length 26
# ->   +2    @9     6c 65 76 65 6c 64 62 2e 42 79 74 65 77 69 73 65 "leveldb.BytewiseComparator"
# ->   +18   @25    43 6f 6d 70 61 72 61 74 6f 72                   
# -> hex of record #19 at file offset 3272 (1 fragment(s), 156 payload bytes)
# ->   hdr  @3272  4d 47 f4 4e 9c 00 01  crc 0x4ef4474d masked -> 0xae3ad638, len 156, type 1 FULL
# ->   +0    @3279  02                                              tag 2 = log number
# ->   +1    @3280  3b                                              value 59
# ->   +2    @3281  09                                              tag 9 = prev log number
# ->   +3    @3282  00                                              value 0
# ->   +4    @3283  03                                              tag 3 = next file number
# ->   +5    @3284  45                                              value 69
# ->   +6    @3285  04                                              tag 4 = last sequence
# ->   +7    @3286  90 c5 03                                        value 58000
# ->   +10   @3289  05                                              tag 5 = compact pointer
# ->   +11   @3290  01                                              level 1
# ->   +12   @3291  18                                              key length 24
# ->   +13   @3292  39 39 39 39 39 39 36 39 31 32 39 35 38 38 36 37 key user key '9999996912958867'
# ->   +29   @3308  01 ed a2 00 00 00 00 00                         key trailer: seq 41709 type 1
# ->   +37   @3316  06                                              tag 6 = deleted file
# ->   +38   @3317  01                                              level 1
# ->   +39   @3318  42                                              file number 66
# ->   +40   @3319  06                                              tag 6 = deleted file
# ->   +41   @3320  02                                              level 2
# ->   +42   @3321  30                                              file number 48
# ->   +43   @3322  07                                              tag 7 = new file
# ->   +44   @3323  02                                              level 2
# ->   +45   @3324  43                                              file number 67
# ->   +46   @3325  84 80 81 01                                     file size 2113540
# ->   +50   @3329  18                                              smallest length 24
# ->   +51   @3330  39 34 30 33 35 38 32 32 38 30 39 36 32 37 37 32 smallest user key '9403582280962772'
# ->   +67   @3346  01 a5 4c 00 00 00 00 00                         smallest trailer: seq 19621 type 1
# ->   +75   @3354  18                                              largest length 24
# ->   +76   @3355  39 38 33 30 39 35 30 38 37 31 39 33 30 31 33 30 largest user key '9830950871930130'
# ->   +92   @3371  01 58 b2 00 00 00 00 00                         largest trailer: seq 45656 type 1
# ->   +100  @3379  07                                              tag 7 = new file
# ->   +101  @3380  02                                              level 2
# ->   +102  @3381  44                                              file number 68
# ->   +103  @3382  d7 c0 31                                        file size 811095
# ->   +106  @3385  18                                              smallest length 24
# ->   +107  @3386  39 38 33 31 30 38 30 36 32 30 38 33 32 32 32 34 smallest user key '9831080620832224'
# ->   +123  @3402  01 e6 12 00 00 00 00 00                         smallest trailer: seq 4838 type 1
# ->   +131  @3410  18                                              largest length 24
# ->   +132  @3411  39 39 39 39 39 39 36 39 31 32 39 35 38 38 36 37 largest user key '9999996912958867'
# ->   +148  @3427  01 ed a2 00 00 00 00 00                         largest trailer: seq 41709 type 1
sed -n '/--- offset 0;/,/^}/p; /--- offset 3272;/,/^}/p' dump.txt
# -> --- offset 0; VersionEdit {
# ->   Comparator: leveldb.BytewiseComparator
# -> }
# -> --- offset 3272; VersionEdit {
# ->   LogNumber: 59
# ->   PrevLogNumber: 0
# ->   NextFile: 69
# ->   LastSeq: 58000
# ->   CompactPointer: 1 '9999996912958867' @ 41709 : 1
# ->   RemoveFile: 1 66
# ->   RemoveFile: 2 48
# ->   AddFile: 2 67 2113540 '9403582280962772' @ 19621 : 1 .. '9830950871930130' @ 45656 : 1
# ->   AddFile: 2 68 811095 '9831080620832224' @ 4838 : 1 .. '9999996912958867' @ 41709 : 1
# -> }
```

</details>

- 27 record nằm gọn trong block đầu, vì file chỉ 5003 byte. CRC đúng cả 27.
- `#0` là snapshot nhưng chỉ có comparator, vì MANIFEST-000002 được tạo lúc database còn rỗng (mục 3.2). `#1` là edit của `DB::Open`.
- Edit `flush` thêm một file, edit `compact` xoá và thêm nhiều file. Nhãn do decoder tự gán theo nội dung, trong file không có nhãn. Flush `#2` vào L2, `#3` vào L1, từ `#4` vào L0, theo quy tắc ở [lsm.md mục 4.2](../lsm/lsm.md#42-chọn-level-cho-file-mới).
- Edit `#11` là compaction L0 đầu tiên. Nó xoá đúng bốn file L0 là 9, 11, 13, 15, vì L0 đủ 4 file thì điểm compaction đạt 1 ([lsm.md mục 7.1](../lsm/lsm.md#71-chọn-compaction)). Ba flush `#8` tới `#10` được ghi trước nó vì compaction nhường chỗ cho flush mỗi khi có immutable memtable ([`db/db_impl.cc` dòng 922-933](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L922-L933)).
- Áp 27 edit ra đúng 34 dòng của `leveldb.sstables` (7 dòng tiêu đề level và 27 file). 287 dòng decoder in ra trùng từng dòng với `leveldbutil dump`. Hai đoạn `sed` cuối là record `#0` và `#19` trong output của `leveldbutil`.
- `final: ... log 59, next 90`: mỗi trường lấy từ edit cuối có trường đó, đúng cách `Recover` gom ([`db/version_set.cc` dòng 927-945](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L927-L945)).

Với options mặc định, mỗi lần mở database có một MANIFEST mới. Chương trình dưới đây mở bản sao của database hai lần, lần đầu với `reuse_logs = false`, lần sau với `reuse_logs = true`. Sau mỗi lần nó in `CURRENT`, danh sách file và các dòng mới của `LOG`.

<details>
<summary>Code</summary>

```cpp
// Which MANIFEST does CURRENT name, and does reopening make a new one?
// Works on db2, a copy of the multi-level database (built with
// compression = kNoCompression). Opens it twice: with default options
// (reuse_logs = false) and with reuse_logs = true.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     current.cpp leveldb-1.23/build/libleveldb.a -o current
//   rm -rf db2 && cp -r db db2 && ./current
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "leveldb/db.h"
#include "leveldb/env.h"

static std::string slurp(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

static void show(const char* when) {
  std::string cur = slurp("db2/CURRENT");
  std::string shown;
  for (char c : cur) {
    shown += (c == '\n') ? std::string("\\n") : std::string(1, c);
  }
  std::printf("%s: CURRENT (%zu bytes) = \"%s\"\n", when, cur.size(),
              shown.c_str());
  std::vector<std::string> kids;
  leveldb::Env::Default()->GetChildren("db2", &kids);
  std::sort(kids.begin(), kids.end());
  std::printf("  files:");
  for (const auto& k : kids) {
    if (k.rfind("MANIFEST-", 0) == 0) {
      uint64_t size = 0;
      leveldb::Env::Default()->GetFileSize("db2/" + k, &size);
      std::printf(" %s(%llu)", k.c_str(), static_cast<unsigned long long>(size));
    } else if (k.size() > 4 && k.compare(k.size() - 4, 4, ".log") == 0) {
      std::printf(" %s", k.c_str());
    }
  }
  std::printf("\n");
}

// Print LOG lines about logs, manifests and deletes, without the
// timestamp and thread id that start each line. Delete lines follow the
// directory listing order, which changes between runs, so they are sorted.
static void log_lines() {
  std::istringstream in(slurp("db2/LOG"));
  std::string line;
  std::vector<std::string> dels;
  while (std::getline(in, line)) {
    size_t p = line.find(' ', line.find(' ') + 1);
    std::string msg = line.substr(p + 1);
    if (msg.find("Delete type=0") == 0 || msg.find("Delete type=3") == 0) {
      dels.push_back(msg);
    } else if (msg.find("Recovering log") == 0 || msg.find("Reusing") == 0 ||
               msg.find("Level-0 table") == 0) {
      std::printf("  LOG: %s\n", msg.c_str());
    }
  }
  std::sort(dels.begin(), dels.end());
  for (const auto& d : dels) std::printf("  LOG: %s\n", d.c_str());
}

static void open_close(bool reuse) {
  leveldb::Options opt;
  opt.compression = leveldb::kNoCompression;
  opt.reuse_logs = reuse;
  leveldb::DB* db = nullptr;
  leveldb::Status s = leveldb::DB::Open(opt, "db2", &db);
  std::string l0;
  if (s.ok()) db->GetProperty("leveldb.num-files-at-level0", &l0);
  std::printf("open reuse_logs=%s: %s, L0 files %s\n", reuse ? "true" : "false",
              s.ToString().c_str(), l0.c_str());
  delete db;
  log_lines();
}

int main() {
  show("before");
  open_close(false);
  show("after open 1");
  open_close(true);
  show("after open 2");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  current.cpp leveldb-1.23/build/libleveldb.a -o current
rm -rf db2 && cp -r db db2 && ./current
# -> before: CURRENT (16 bytes) = "MANIFEST-000002\n"
# ->   files: 000059.log MANIFEST-000002(5003)
# -> open reuse_logs=false: OK, L0 files 3
# ->   LOG: Recovering log #59
# ->   LOG: Level-0 table #91: started
# ->   LOG: Level-0 table #91: 2349960 bytes OK
# ->   LOG: Delete type=0 #59
# ->   LOG: Delete type=3 #2
# -> after open 1: CURRENT (16 bytes) = "MANIFEST-000090\n"
# ->   files: 000092.log MANIFEST-000090(1700)
# -> open reuse_logs=true: OK, L0 files 3
# ->   LOG: Reusing MANIFEST db2/MANIFEST-000090
# ->   LOG: Recovering log #92
# ->   LOG: Reusing old log db2/000092.log 
# -> after open 2: CURRENT (16 bytes) = "MANIFEST-000090\n"
# ->   files: 000092.log MANIFEST-000090(1700)
leveldb-1.23/build/leveldbutil dump db2/MANIFEST-000090 > dump2.txt
python3 -I manifest.py db2/MANIFEST-000090 --dump dump2.txt --hex 0 --limit 20
# -> crc32c('123456789') = 0xe3069283 (expect 0xe3069283)
# -> MANIFEST-000090: 1700 bytes, 1 block(s), 2 records; fragments FULL 2 FIRST 0 MIDDLE 0 LAST 0; crc ok 2 bad 0; trailer padding 0 bytes
# -> #0   @0     len 1619 snapshot cmp leveldb.BytewiseComparator | cp L0:'9999996912958867'@41709 | cp L1:'5953978875479590'@31344 | add L0:55,60 L1:61,62,63,64,65 L2:44,45,46,67,68,69,70,72,73,75,76,78,79,81,82,84,85,87,88,89
# -> #1   @1626  len 67   flush    log 92 | prev_log 0 | next 93 | last_seq 58000 | add L0:91
# -> edit kinds: flush 1, snapshot 1
# -> final: comparator leveldb.BytewiseComparator, last_seq 58000, log 92, next 93, prev_log 0
# -> final L0: 3 files, 10604790 bytes, overlapping key-range pairs 3 of 3
# -> final L1: 5 files, 8527590 bytes, overlapping key-range pairs 0 of 10
# -> final L2: 20 files, 40969270 bytes, overlapping key-range pairs 0 of 190
# -> compare with leveldbutil dump: 39 lines vs 39 lines, match 39, differ 0
# -> hex of record #0 at file offset 0 (1 fragment(s), 1619 payload bytes)
# ->   hdr  @0     82 f3 a7 a4 53 06 01  crc 0xa4a7f382 masked -> 0x84550112, len 1619, type 1 FULL
# ->   +0    @7     01                                              tag 1 = comparator
# ->   +1    @8     1a                                              length 26
# ->   +2    @9     6c 65 76 65 6c 64 62 2e 42 79 74 65 77 69 73 65 "leveldb.BytewiseComparator"
# ->   +18   @25    43 6f 6d 70 61 72 61 74 6f 72                   
# ->   +28   @35    05                                              tag 5 = compact pointer
# ->   +29   @36    00                                              level 0
# ->   +30   @37    18                                              key length 24
# ->   +31   @38    39 39 39 39 39 39 36 39 31 32 39 35 38 38 36 37 key user key '9999996912958867'
# ->   +47   @54    01 ed a2 00 00 00 00 00                         key trailer: seq 41709 type 1
# ->   +55   @62    05                                              tag 5 = compact pointer
# ->   +56   @63    01                                              level 1
# ->   +57   @64    18                                              key length 24
# ->   +58   @65    35 39 35 33 39 37 38 38 37 35 34 37 39 35 39 30 key user key '5953978875479590'
# ->   +74   @81    01 70 7a 00 00 00 00 00                         key trailer: seq 31344 type 1
# ->   +82   @89    07                                              tag 7 = new file
# ->   +83   @90    00                                              level 0
# ->   +84   @91    3c                                              file number 60
# ->   +85   @92    b8 f6 fb 01                                     file size 4127544
# ->   +89   @96    18                                              smallest length 24
# ->   +90   @97    30 30 30 30 35 37 36 35 31 30 35 38 38 33 37 38 smallest user key '0000576510588378'
# ->   +106  @113   01 4b d6 00 00 00 00 00                         smallest trailer: seq 54859 type 1
# ->   ... 263 more fields
```

</details>

- Lần mở 1: MANIFEST mới mang số 90, chính là `next` cuối của MANIFEST cũ. `Recover` đặt `manifest_file_number_ = next_file` ([`db/version_set.cc` dòng 974](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L974)). Table `#91` (flush log 59 lúc mở, [lsm.md mục 4.4](../lsm/lsm.md#44-flush-khi-mở-database)) và log mới `#92` lấy các số kế tiếp. MANIFEST-000002 bị xoá (`Delete type=3 #2`).
- MANIFEST mới dài 1700 byte, bản cũ 5003 byte. Record `#0` là snapshot 1619 byte của version vừa dựng, record `#1` là edit của lần mở. Lịch sử 27 edit được gộp thành một snapshot gồm tên comparator (28 byte), hai compact pointer (mỗi cái 27 byte) và 27 file. Mỗi file chiếm 57 byte. Riêng `#64` và `#68` nhỏ hơn $2^{21}$ byte, nên cỡ file chỉ cần varint 3 byte và mỗi file chiếm 56 byte. Cộng lại, $28 + 2 \cdot 27 + 25 \cdot 57 + 2 \cdot 56 = 1619$.
- Lần mở 2 có dòng `Reusing MANIFEST`. `ReuseManifest` chỉ dùng lại MANIFEST cũ khi `reuse_logs` bật và file nhỏ hơn `max_file_size`, mặc định 2 MiB ([dòng 995-1022](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L995-L1022), [`include/leveldb/options.h` dòng 115](https://github.com/google/leveldb/blob/1.23/include/leveldb/options.h#L115)). Không có record mới, `CURRENT` giữ nguyên.
- `doc/impl.md` viết rằng MANIFEST mới được tạo mỗi lần mở lại database ([dòng 47-49](https://github.com/google/leveldb/blob/1.23/doc/impl.md?plain=1#L47-L49)). Câu đó chỉ đúng khi `reuse_logs` tắt, là giá trị mặc định.

Phép tính cỡ snapshot, và kiểm hai file `#64`, `#68` nhỏ hơn $2^{21}$ byte:

```bash
python3 -c 'print(28 + 2 * 27 + 25 * 57 + 2 * 56, 71602 < 2**21, 811095 < 2**21)'
# -> 1619 True True
```

Trong lúc database mở, MANIFEST chỉ dài thêm. `LogAndApply` chỉ tạo file mới khi chưa có file MANIFEST nào đang ghi, và comment ở đó nói việc này chỉ xảy ra ở lần gọi đầu, lúc mở database ([dòng 804-815](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L804-L815)). Lịch sử chỉ được gộp thành snapshot khi mở lại.

Mở database kiểm MANIFEST chặt hơn kiểm log. Script Python dưới đây làm hỏng MANIFEST của một bản sao database, còn lệnh `printf` trong khối Output sửa `CURRENT`. Chương trình C++ mở từng bản sao, mỗi bản hỏng đúng một chỗ, và in kết quả. Ca (a) mở với comparator tên `test.ReverseComparator`. Ca (b) lật bit thấp của một byte trong record `#19`, thử với `paranoid_checks` tắt rồi bật. Ca (c) đổi tag của record `#0` thành 8 và tính lại CRC. Ca (d) để `CURRENT` thiếu `\n`, ca (e) cho `CURRENT` trỏ tới MANIFEST không có.

<details>
<summary>Code (patch.py)</summary>

```python
# Corrupt the MANIFEST named by <db>/CURRENT, for the error cases.
#   python3 -I patch.py flip <db> <offset>  xor one byte with 0x01
#   python3 -I patch.py tag <db>            first record: tag 1 -> 8, and
#                                           rewrite its CRC so it stays valid
import struct
import sys


def crc32c(data):
    c = 0xFFFFFFFF
    for b in data:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ 0x82F63B78 if c & 1 else c >> 1
    return c ^ 0xFFFFFFFF


def mask(c):
    return (((c >> 15) | (c << 17)) + 0xA282EAD8) & 0xFFFFFFFF


mode, db = sys.argv[1], sys.argv[2]
name = open(db + "/CURRENT").read().rstrip("\n")
path = db + "/" + name
data = bytearray(open(path, "rb").read())
if mode == "flip":
    off = int(sys.argv[3])
    old = data[off]
    data[off] ^= 0x01
    print("%s offset %d: %02x -> %02x" % (path, off, old, data[off]))
else:
    stored, length, typ = struct.unpack_from("<IHB", data, 0)
    old = data[7]
    data[7] = 8
    crc = mask(crc32c(bytes([typ]) + bytes(data[7:7 + length])))
    struct.pack_into("<I", data, 0, crc)
    print("%s offset 7: tag %d -> %d, crc %08x -> %08x" %
          (path, old, data[7], stored, crc))
open(path, "wb").write(bytes(data))
```

</details>

<details>
<summary>Code (errors.cpp)</summary>

```cpp
// Error cases when opening a LevelDB 1.23 database: wrong comparator name,
// corrupted MANIFEST, bad CURRENT. Each dbN is a copy of the multi-level
// database (compression = kNoCompression), damaged beforehand by the
// commands shown in the Output block. -fno-rtti matches libleveldb.a,
// which is built without RTTI, so a Comparator subclass links.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX
//     -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include
//     -fno-rtti errors.cpp leveldb-1.23/build/libleveldb.a -o errors
//   ./errors
#include <cstdio>
#include <fstream>
#include <string>

#include "leveldb/comparator.h"
#include "leveldb/db.h"
#include "leveldb/slice.h"

// Reverse bytewise order under a different name.
class reverse_cmp : public leveldb::Comparator {
 public:
  int Compare(const leveldb::Slice& a, const leveldb::Slice& b) const override {
    return b.compare(a);
  }
  const char* Name() const override { return "test.ReverseComparator"; }
  void FindShortestSeparator(std::string*,
                             const leveldb::Slice&) const override {}
  void FindShortSuccessor(std::string*) const override {}
};

// The "Error recovering version set" line of <db>/LOG, without the
// timestamp and thread id.
static void log_line(const std::string& db) {
  std::ifstream in(db + "/LOG");
  std::string line;
  while (std::getline(in, line)) {
    size_t p = line.find("Error recovering");
    if (p != std::string::npos) std::printf("  LOG: %s\n", line.c_str() + p);
  }
}

static void try_open(const char* label, const std::string& db,
                     const leveldb::Options& opt) {
  leveldb::DB* h = nullptr;
  leveldb::Status s = leveldb::DB::Open(opt, db, &h);
  std::printf("%s: %s\n", label, s.ToString().c_str());
  log_line(db);
  delete h;
}

int main() {
  leveldb::Options opt;
  opt.compression = leveldb::kNoCompression;

  reverse_cmp rev;
  leveldb::Options rev_opt = opt;
  rev_opt.comparator = &rev;
  try_open("(a) db4, comparator test.ReverseComparator", "db4", rev_opt);
  try_open("(a) db4, default comparator", "db4", opt);

  try_open("(b) db5, byte flipped, paranoid_checks=false", "db5", opt);
  leveldb::Options paranoid = opt;
  paranoid.paranoid_checks = true;
  try_open("(b) db5, byte flipped, paranoid_checks=true", "db5", paranoid);

  try_open("(c) db7, tag 1 -> 8 with valid CRC", "db7", opt);
  try_open("(d) db8, CURRENT without newline", "db8", opt);
  try_open("(e) db9, CURRENT names a missing MANIFEST", "db9", opt);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DLEVELDB_PLATFORM_POSIX \
  -I leveldb-1.23 -I leveldb-1.23/include -I leveldb-1.23/build/include \
  -fno-rtti errors.cpp leveldb-1.23/build/libleveldb.a -o errors
rm -rf db4 db5 db7 db8 db9 && for d in db4 db5 db7 db8 db9; do cp -r db $d; done
python3 -I patch.py flip db5 3318
# -> db5/MANIFEST-000002 offset 3318: 42 -> 43
python3 -I patch.py tag db7
# -> db7/MANIFEST-000002 offset 7: tag 1 -> 8, crc f8b8f956 -> 4bf83a8e
printf 'MANIFEST-000002' > db8/CURRENT
printf 'MANIFEST-000099\n' > db9/CURRENT
python3 -I manifest.py db5/MANIFEST-000002 --no-edits
# -> crc32c('123456789') = 0xe3069283 (expect 0xe3069283)
# -> crc mismatch in record header @3272: stored 0x4ef4474d masked -> 0xae3ad638, computed 0x3a98d76b; stop
# -> MANIFEST-000002: 5003 bytes, 1 block(s), 19 records; fragments FULL 19 FIRST 0 MIDDLE 0 LAST 0; crc ok 19 bad 1; trailer padding 0 bytes
# -> edit kinds: compact 3, flush 14, meta 1, snapshot 1
# -> final: comparator leveldb.BytewiseComparator, last_seq 57101, log 59, next 67, prev_log 0
# -> final L0: 2 files, 8254830 bytes, overlapping key-range pairs 1 of 1
# -> final L1: 13 files, 24752515 bytes, overlapping key-range pairs 0 of 78
# -> final L2: 12 files, 24753071 bytes, overlapping key-range pairs 0 of 66
./errors
# -> (a) db4, comparator test.ReverseComparator: Invalid argument: leveldb.BytewiseComparator does not match existing comparator : test.ReverseComparator
# ->   LOG: Error recovering version set with 1 records: Invalid argument: leveldb.BytewiseComparator does not match existing comparator : test.ReverseComparator
# -> (a) db4, default comparator: OK
# -> (b) db5, byte flipped, paranoid_checks=false: Corruption: checksum mismatch
# ->   LOG: Error recovering version set with 19 records: Corruption: checksum mismatch
# -> (b) db5, byte flipped, paranoid_checks=true: Corruption: checksum mismatch
# ->   LOG: Error recovering version set with 19 records: Corruption: checksum mismatch
# -> (c) db7, tag 1 -> 8 with valid CRC: Corruption: VersionEdit: unknown tag
# ->   LOG: Error recovering version set with 1 records: Corruption: VersionEdit: unknown tag
# -> (d) db8, CURRENT without newline: Corruption: CURRENT file does not end with newline
# -> (e) db9, CURRENT names a missing MANIFEST: Corruption: CURRENT points to a non-existent file: NotFound: db9/MANIFEST-000099: No such file or directory
```

</details>

<div align="center">

| Ca | `Open` trả về | Chỗ kiểm |
|:---|:---|:---|
| a | `Invalid argument: ... does not match existing comparator ...` | So tên comparator trong edit với `Name()` ([`version_set.cc` dòng 915-920](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L915-L920)) |
| b | `Corruption: checksum mismatch`, với cả hai giá trị của `paranoid_checks` | Reader của MANIFEST luôn kiểm CRC, và lỗi đầu tiên luôn thành lỗi của `Recover` ([dòng 863-868](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L863-L868), [906-907](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L906-L907)) |
| c | `Corruption: VersionEdit: unknown tag` | `DecodeFrom` rơi vào nhánh `default` ([`version_edit.cc` dòng 188-201](https://github.com/google/leveldb/blob/1.23/db/version_edit.cc#L188-L201)) |
| d, e | Giống ca e, f ở mục 3.5 | `Recover` đọc `CURRENT` ([`version_set.cc` dòng 870-889](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L870-L889)) |

</div>

- (a) Chỉ tên được so, thứ tự thì không. Comparator đổi thứ tự mà giữ tên cũ thì `Open` không phát hiện. Mở lại với comparator mặc định thì `OK`, database không hỏng.
- (b) `with 19 records`: 19 record đầu đã được đọc và áp, record `#19` hỏng nên dừng. Decoder Python cũng dừng ở offset 3272, và tập file của nó dừng ở trạng thái sau edit `#18`. Hai giá trị của `paranoid_checks` cho cùng một lỗi: với MANIFEST, option này không đổi gì.
- (c) CRC hợp lệ nên lớp log cho qua, lỗi bị bắt ở lớp edit.

> **Một byte hỏng trong MANIFEST làm database không mở được, kể cả khi `paranoid_checks` tắt.** Log thì bỏ record hỏng rồi mở tiếp (mục 5.2). Lý do của sự khác nhau là suy luận, source không ghi: MANIFEST quyết định file nào thuộc database. Bỏ qua edit `#19` thì version dựng lại vẫn chứa file 66 và 48 đã bị xoá khỏi đĩa, còn file 67 và 68 không thuộc version nào.

`paranoid_checks` có tác dụng ở chỗ khác. Với log, nó quyết định record hỏng làm `Open` lỗi hay bị bỏ qua ([`db/db_impl.cc` dòng 417](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L417)), và lab ở mục 5.2 đã chạy cả hai giá trị. Lỗi khác lúc phát lại log, như không mở được file log, cũng chỉ bị bỏ qua khi option tắt (`MaybeIgnoreError`, [dòng 216-223](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L216-L223)). Các chỗ còn lại chỉ đọc từ source, note không có lab cho chúng. Option bật kiểm checksum cho đầu vào của compaction ([`db/version_set.cc` dòng 1222](https://github.com/google/leveldb/blob/1.23/db/version_set.cc#L1222)) và cho các table mà `RepairDB` quét ([`db/repair.cc` dòng 228-231](https://github.com/google/leveldb/blob/1.23/db/repair.cc#L228-L231)). Khi mở một table, option bật kiểm checksum cho index block, và index block hỏng làm việc mở table thất bại ([`table/table.cc` dòng 55-61](https://github.com/google/leveldb/blob/1.23/table/table.cc#L55-L61)). Metaindex block và filter block cũng được kiểm, nhưng hỏng thì table chỉ chạy không có filter ([dòng 89-97](https://github.com/google/leveldb/blob/1.23/table/table.cc#L89-L97), [dòng 120-127](https://github.com/google/leveldb/blob/1.23/table/table.cc#L120-L127)).

## 7. Ứng dụng trong Chromium

Mục này là cách Chromium xử lý database Local Storage bị hỏng. Chromium lưu Local Storage trên đĩa bằng LevelDB. Mỗi storage partition có một database ở `<partition>/Local Storage/leveldb` ([dom_storage_database.cc dòng 277-285](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/dom_storage_database.cc#277)), chứa `localStorage` của mọi origin. Key `VERSION` của database giữ phiên bản schema ([local_storage_leveldb.h dòng 23-42](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/local_storage_leveldb.h#23)). Chromium mang LevelDB ở commit `7ee830d0`, sau tag `1.23` 91 commit ([README.chromium dòng 4-5](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/README.chromium#4)), nhưng link source LevelDB ở đây trỏ tới tag `1.23`. Các dạng key khác, cách gom thay đổi, giới hạn RAM, xoá dữ liệu của một origin và phần so hai bản LevelDB viết ở [lsm.md mục 8](../lsm/lsm.md#8-ứng-dụng-trong-chromium).

**Bài toán.** Một database chứa `localStorage` của mọi origin. `CURRENT` hay MANIFEST hỏng thì `Open` trả `Corruption` (mục 3.5, 6), và database không dùng được. Trình duyệt vẫn phải chạy tiếp.

**Cách làm.** Chromium không sửa database. Không có lời gọi `RepairDB` nào trong `dom_storage/` hay trong `env_chromium.cc` và `leveldb_chrome.cc`. Nó bỏ database theo ba nấc:

<div align="center">

| Tình huống | Chromium làm gì |
|:---|:---|
| `Open` lỗi, hay `VERSION` không phải số 1 | Huỷ database bằng `DestroyDB` rồi mở lại trên đĩa |
| Mở lại lần đó vẫn lỗi | Mở database trong RAM. Lỗi nữa thì chạy không có database |
| Commit lỗi liên tiếp lần thứ 9 | Huỷ và tạo lại như hàng đầu, chỉ một lần. Sau đó bỏ qua lỗi |

</div>

Code tương ứng: lỗi mở ở [local_storage_impl.cc dòng 487-491](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/local_storage_impl.cc#487), các nấc ở [dòng 540-575](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/local_storage_impl.cc#540), commit lỗi ở [dòng 662-703](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/local_storage_impl.cc#662) với ngưỡng `kCommitErrorThreshold = 8` ([dom_storage_constants.h dòng 25-27](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/dom_storage_constants.h#25)), kiểm `VERSION` ở [dom_storage_database_leveldb.cc dòng 296-325](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/leveldb/dom_storage_database_leveldb.cc#296).

Ba cơ chế của LevelDB quyết định khi nào các nấc này chạy:

- **Log hỏng không tới tay Chromium.** Local Storage giữ `paranoid_checks` mặc định là false. Record log hỏng bị bỏ qua và `Open` vẫn trả OK (mục 5.2), nên các commit trong record đó mất mà Chromium không biết. Chỉ hỏng ở `CURRENT` hay MANIFEST mới làm `Open` lỗi (mục 3.5, 6).
- **Lỗi nền làm mọi commit sau lỗi theo.** Flush hay compaction lỗi thì `RecordBackgroundError` giữ lỗi đầu tiên, và mọi lần ghi sau trả lỗi đó ([`db/db_impl.cc` dòng 654-660](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L654-L660), [1331-1334](https://github.com/google/leveldb/blob/1.23/db/db_impl.cc#L1331-L1334), [lsm.md mục 3.2](../lsm/lsm.md#32-chuyển-memtable-và-chặn-ghi)). Lỗi như vậy không tự hết khi database còn mở, nên bộ đếm commit lỗi của Chromium sẽ chạm ngưỡng.
- **Chromium nhận diện corruption bằng chuỗi thông báo của LevelDB.** `GetCorruptionCode` so `Status` với 31 chuỗi chép từ source LevelDB, như `"CURRENT file does not end with newline"` hay `"checksum mismatch"`, để thống kê loại hỏng ([env_chromium.cc dòng 598-633](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/env_chromium.cc#598)). Hàm làm hỏng database cho test ghi `CURRENT` không có newline ([leveldb_chrome.cc dòng 369-377](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/leveldatabase/leveldb_chrome.cc#369)), đúng ca e của mục 3.5.

> **Với Local Storage, database hỏng nghĩa là mất `localStorage` của mọi origin, không chỉ origin có dữ liệu hỏng.** Ngược lại, record log hỏng chỉ làm mất vài commit gần nhất, và Chromium không biết chuyện đó.

## 8. Sai lầm thường gặp

- **Nghĩ `Put` trả OK là dữ liệu đã an toàn.** Với `sync = false`, record log mới nằm trong page cache, và máy sập có thể mất nó (mục 5.2). Với `paranoid_checks` mặc định, record log hỏng bị bỏ qua khi mở lại, và `Open` vẫn trả OK (mục 5.2).
- **Nghĩ đóng database là flush memtable.** `~DBImpl` chỉ chờ thread nền rồi unlock `LOCK`. Dữ liệu trong memtable chỉ còn trong log, và lần mở sau phải replay nó (mục 3.2). Với `reuse_logs` tắt, `Open` ghi memtable replay thành table L0. Ở lab của [lsm.md mục 8.2](../lsm/lsm.md#82-giới-hạn-ram), cùng 3900 key với `write_buffer_size` 4 MiB, `Open` mất 27207 µs khi `reuse_logs` tắt. Khi `reuse_logs` bật, `Open` dùng lại log cũ và không flush, nên chỉ mất 7226 µs.
- **Mở với `create_if_missing = true` sau khi mất `CURRENT`.** `Open` trả OK, nhưng database mới không biết các table đã flush, và `RemoveObsoleteFiles` xoá chúng (mục 3.5, ca d1 và d2).
- **Mở cùng database hai lần trong một process.** Lần mở thứ hai bị từ chối, nhưng nó đóng một fd của `LOCK`, và lần mở thứ nhất mất lock `fcntl`. Process khác sau đó mở được và xoá file mà lần mở đầu đang ghi (mục 3.4, 3.5).
- **Nghĩ một byte hỏng trong MANIFEST chỉ làm mất một thay đổi.** `Open` thất bại, kể cả khi `paranoid_checks` tắt (mục 6). Log thì ngược lại: record hỏng bị bỏ qua.
- **Kế thừa lớp của LevelDB rồi build có RTTI.** CMake của LevelDB build thư viện với `-fno-rtti` ([`CMakeLists.txt` dòng 74-76](https://github.com/google/leveldb/blob/1.23/CMakeLists.txt#L74-L76)). Chương trình kế thừa `Comparator`, `Env` hay `WriteBatch::Handler` mà build có RTTI thì lỗi link vì thiếu `typeinfo` của lớp cha. Các chương trình như vậy trong note này và trong [lsm.md](../lsm/lsm.md) đều build thêm `-fno-rtti` (mục 5.1).

## 9. Tóm tắt nhanh (cheat sheet)

- **Thư mục**: `CURRENT` chứa tên MANIFEST đang dùng và `\n`, được thay bằng ghi `<n>.dbtmp`, sync, rồi `rename`. `MANIFEST-<n>` là log các `VersionEdit`. `<n>.log` là log ghi trước, `<n>.ldb` là SSTable. `LOCK` giữ lock `fcntl` cộng một bảng tên file trong process. `LOG` đổi tên thành `LOG.old` ở mỗi lần mở. Log, table và MANIFEST lấy số từ cùng một bộ đếm. Đóng database không flush memtable, nên lần mở sau phải replay log.
- **Mã hoá**: fixed32 và fixed64 là little-endian. Varint chứa 7 bit mỗi byte, bit cao bằng 1 nghĩa là còn byte sau. Internal key là user key cộng 8 byte tag `(sequence << 8) | type`, với type 1 cho value và 0 cho bản xoá, sequence tối đa $2^{56} - 1$. Thứ tự: user key tăng dần, rồi tag giảm dần, nên bản mới nhất của một key đứng trước.
- **Snapshot**: chỉ là một sequence number. Đọc ở snapshot bỏ qua mọi entry có sequence lớn hơn. Compaction không bỏ bản cũ mà snapshot cũ nhất còn thấy.
- **WriteBatch và record log**: `WriteBatch` có header 12 byte (sequence fixed64, count fixed32). File log chia thành block 32 KiB, mỗi record có header 7 byte: CRC32C có mask, độ dài, type. `sync=true` thêm một `fdatasync`: 1088 so với 6.40 µs mỗi `Put` trên máy đo. Record hỏng bị bỏ qua khi mở lại, trừ khi bật `paranoid_checks`.
- **MANIFEST**: cùng định dạng record với log, payload là `VersionEdit`. MANIFEST mở đầu bằng một snapshot, rồi tới các edit. Tag 1 comparator, 2 log number, 3 next file, 4 last sequence, 5 compact pointer, 6 file bị xoá, 7 file mới, 9 prev log number. Mỗi lần mở viết MANIFEST mới, trừ khi bật `reuse_logs` và MANIFEST cũ nhỏ hơn `max_file_size` (2 MiB). MANIFEST luôn được kiểm CRC, một byte hỏng là `Open` lỗi.
- **Chromium Local Storage hỏng**: Chromium không sửa database mà huỷ nó bằng `DestroyDB` rồi tạo lại. Mở lại vẫn lỗi thì dùng database trong RAM. Record log hỏng bị bỏ qua mà Chromium không biết.

## 10. Nguồn tham khảo

- Google, *LevelDB*, mã nguồn tag `1.23` (commit `99b3c03b`), 2021. Dùng nhiều nhất: `db/db_impl.cc` về mở database và ghi log, `db/version_set.cc` về đọc và ghi MANIFEST, `util/env_posix.cc` về file, lock và sync, cùng `db/filename.cc`, `db/log_writer.cc`, `db/log_reader.cc`, `db/write_batch.cc`, `db/dbformat.h`, `db/dbformat.cc`, `db/version_edit.cc`, `util/coding.cc`, `table/table.cc` và `include/leveldb/options.h`. `doc/table_format.md` về bố cục table. [github.com](https://github.com/google/leveldb/tree/1.23)
- J. Dean, S. Ghemawat, *leveldb* (`doc/index.md`) về Concurrency, và `doc/impl.md` về MANIFEST, bản ở tag `1.23`, 2021. [index.md](https://github.com/google/leveldb/blob/1.23/doc/index.md), [impl.md](https://github.com/google/leveldb/blob/1.23/doc/impl.md)
- Linux man-pages, *fcntl(2)*, release 5.10 do Ubuntu 22.04 đóng gói, 2020, mục Advisory record locking. [manpages.ubuntu.com](https://manpages.ubuntu.com/manpages/jammy/man2/fcntl.2.html)
- Chromium, mã nguồn tag `155.0.8059.39`, 2026. `components/services/storage/dom_storage/` (`dom_storage_database.cc`, `leveldb/local_storage_leveldb.h`, `local_storage_impl.cc`, `dom_storage_constants.h` và `leveldb/dom_storage_database_leveldb.cc`) về chỗ đặt database, key `VERSION` và cách Local Storage xử lý database hỏng. `third_party/leveldatabase/` (`README.chromium`, `env_chromium.cc`, `leveldb_chrome.cc`) về bản LevelDB đi kèm, cách nhận diện corruption và làm hỏng database cho test. [chromium.googlesource.com](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/services/storage/dom_storage/)
