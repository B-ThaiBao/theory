# VDBE (Virtual Database Engine)

> Note này đọc sau [btree.md](../btree/btree.md), phần tìm kiếm qua cursor. Điều đáng ngạc nhiên nhất: SQLite không thông dịch câu SQL. Nó biên dịch mọi câu, kể cả một `INSERT` một row, thành một chương trình cho máy ảo riêng rồi mới chạy. Câu `INSERT` 8 cột của MDD thành 24 lệnh. Tìm một row qua index chạy 15 lệnh, còn tìm cùng row đó khi không có index chạy 300009 lệnh.
>
> Số đo là output thật của [`script/run_vdbe.sh`](script/run_vdbe.sh), chạy chương trình [`code/vdbe_cost.c`](code/vdbe_cost.c) build với SQLite 3.53.4 trên Ubuntu 22.04.5 (x86-64). Output `EXPLAIN` lấy từ `sqlite3` 3.53.4. Source trích từ SQLite 3.53.4. Code MDD là bản chép nguyên văn trong [`../storage/code/mdd/`](../storage/code/mdd/).

## 1. Ý chính cần nắm

**VDBE** là máy ảo bên trong SQLite. Mỗi câu SQL được biên dịch thành một chương trình bytecode, và VDBE chạy chương trình đó để đọc, ghi B-tree qua cursor.

> Theo [tài liệu](https://www.sqlite.org/opcode.html), `sqlite3_prepare_v2()` là trình biên dịch dịch SQL thành bytecode, còn `sqlite3_step()` là máy ảo chạy bytecode đó. Một prepared statement chủ yếu chính là chương trình bytecode của câu SQL.

Ba điều quan trọng nhất:

- **Là gì**: một máy thanh ghi (register machine) có một mảng lệnh, một bộ đếm chương trình (program counter), các thanh ghi và các cursor trỏ vào B-tree.
- **Để làm gì**: tách việc hiểu câu SQL, làm một lần lúc prepare, khỏi việc chạy câu SQL, làm ở mỗi lần step.
- **Vì sao quan trọng**: prepare có giá. Dùng lại statement đã prepare bỏ được phần đó. Còn số lệnh chạy được quyết định bởi chương trình mà planner chọn, và có thể chênh nhau hàng chục nghìn lần cho cùng một kết quả.

## 2. Từ SQL tới bytecode

Hình dưới cho thấy một câu SQL đi qua các tầng nào, và phần nào chạy một lần, phần nào chạy ở mỗi lần gọi:

<p align="center">
  <img src="images/pipeline.svg" alt="Câu SQL đi qua tokenizer, parser, code generator để thành chương trình bytecode lúc prepare. Lúc step, VDBE chạy bytecode và gọi B-tree, pager">
</p>

Tokenizer tách câu SQL thành token. Parser, sinh từ grammar `parse.y` bằng trình sinh parser Lemon của chính SQLite, dựng cây cú pháp. Code generator biến cây đó thành mảng lệnh. Bước này cũng là chỗ query planner chọn cách truy cập dữ liệu ([query_planner.md](../query_planner/query_planner.md)).

Kết quả của `sqlite3_prepare_v2()` ([`prepare.c`, dòng 836](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/prepare.c#L836)) là một `sqlite3_stmt`, thực chất là chương trình bytecode cộng chỗ để bind tham số. `sqlite3_step()` ([`vdbeapi.c`, dòng 919](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeapi.c#L919)) chạy chương trình cho tới khi có một row để trả về hoặc chương trình kết thúc.

## 3. Đọc EXPLAIN

Thêm `EXPLAIN` trước câu SQL thì SQLite trả về chương trình thay vì chạy nó:

```bash
sqlite3 :memory: "CREATE TABLE t(a INTEGER, b TEXT);" "EXPLAIN INSERT INTO t VALUES(1, 'hello');"
```

<div align="center">

| Địa chỉ | Lệnh | P1 | P2 | P3 | P4 | Ý nghĩa |
|---:|:---|---:|---:|---:|:---|:---|
| 0 | `Init` | 0 | 8 | 0 | | Nhảy tới địa chỉ 8 |
| 1 | `OpenWrite` | 0 | 2 | 0 | 2 | Mở cursor 0 để ghi B-tree có root page 2, tức bảng `t` |
| 2 | `Integer` | 1 | 2 | 0 | | `r[2] = 1` |
| 3 | `String8` | 0 | 3 | 0 | `hello` | `r[3] = 'hello'` |
| 4 | `NewRowid` | 0 | 1 | 0 | | `r[1]` = rowid mới cho cursor 0 |
| 5 | `MakeRecord` | 2 | 2 | 4 | `DB` | `r[4]` = record từ `r[2..3]` |
| 6 | `Insert` | 0 | 4 | 1 | `t` | Chèn record `r[4]` với khoá `r[1]` qua cursor 0 |
| 7 | `Halt` | 0 | 0 | 0 | | Kết thúc |
| 8 | `Transaction` | 0 | 1 | 1 | 0 | Mở transaction ghi |
| 9 | `Goto` | 0 | 1 | 0 | | Quay lại địa chỉ 1 |

</div>

Mỗi lệnh có một opcode và năm toán hạng P1 tới P5. Với lệnh làm việc trên cursor, P1 thường là số cursor. Với lệnh nhảy, P2 thường là địa chỉ đích. P1, P2, P3 thường chỉ thanh ghi.

Mười lệnh này là toàn bộ câu `INSERT`. `MakeRecord` dựng đúng record format ở [storage.md](../storage/storage.md) mục 6, còn `Insert` gọi `sqlite3BtreeInsert()` ở [btree.md](../btree/btree.md) mục 6. Cặp `Init` và `Goto` là một mẫu chung: chương trình nhảy xuống cuối để mở transaction, rồi quay lại thân chính.

## 4. Máy thanh ghi

VDBE có một mảng thanh ghi `r[N]`, mỗi thanh ghi chứa một giá trị bất kỳ: số, text, blob hay `NULL`. Cursor là con trỏ vào một B-tree. Vòng thông dịch đọc lệnh tại bộ đếm chương trình, rẽ nhánh theo opcode trong một lệnh `switch` lớn, rồi chuyển sang lệnh kế tiếp ([`vdbe.c`, dòng 931-1014](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c#L931-L1014)). Theo [tài liệu](https://www.sqlite.org/opcode.html), chương trình chạy tới khi gặp `Halt`, khi bộ đếm vượt qua lệnh cuối, hoặc khi có lỗi.

Câu `SELECT` có vòng lặp. Hình dưới là chương trình của `SELECT a FROM t WHERE b = 'x'` khi có index trên cột `b`:

<p align="center">
  <img src="images/select_loop.svg" alt="Bytecode của SELECT qua index: mở hai cursor, SeekGE tới khoá đầu tiên, rồi vòng lặp IdxGT, DeferredSeek, Column, ResultRow, Next. Thoát vòng thì tới Halt">
</p>

`ResultRow` là chỗ `sqlite3_step()` dừng và trả `SQLITE_ROW`. Lần gọi `sqlite3_step()` tiếp theo chạy tiếp từ lệnh sau nó. Nhờ vậy ứng dụng lấy từng row một mà SQLite không phải dựng cả tập kết quả trong bộ nhớ.

## 5. Số lệnh đã chạy

`sqlite3_stmt_status()` với `SQLITE_STMTSTATUS_VM_STEP` đếm số lệnh VDBE một statement đã chạy ([tài liệu](https://www.sqlite.org/c3ref/stmt_status.html)). Đo trên bảng 100000 row, cùng tìm một row:

<div align="center">

| Câu truy vấn | Cách truy cập | Lệnh đã chạy |
|:---|:---|---:|
| `WHERE id = 50000` | Rowid | 9 |
| `WHERE a = 50000` | Index trên `a` | 15 |
| `WHERE b = 50000` | Không có index, quét cả bảng | 300009 |

</div>

Không có index, chương trình là một vòng lặp chạy khoảng 3 lệnh cho mỗi row trong bảng. Có index, nó tìm thẳng tới row cần. Kết quả giống nhau, khối lượng công việc chênh nhau 20000 lần. Chọn chương trình nào là việc của query planner.

## 6. Prepare và dùng lại statement

Vòng đời của một statement là prepare, bind tham số, step cho tới khi xong, reset để chạy lại, và cuối cùng finalize. Prepare tốn thời gian thật, nhiều hay ít tuỳ độ phức tạp của câu. Đo thời gian prepare rồi finalize, trung vị của 5 lần, mỗi lần 20000 statement:

<div align="center">

| Câu lệnh | µs mỗi lần prepare | Số lệnh bytecode |
|:---|---:|---:|
| `INSERT INTO t VALUES(?1)` | 0.41 | 9 |
| `INSERT` 8 cột vào bảng `files` của MDD | 1.29 | 24 |
| `SELECT` 4 `json_extract` từ bảng `files` của MDD | 4.04 | 30 |

</div>

Đo việc chèn 20000 row vào bảng `files` của MDD, có unique index, trong một transaction, trung vị của 5 lần:

<div align="center">

| Cách làm | µs mỗi row |
|:---|---:|
| Prepare lại cho mỗi row | 9.42 |
| Prepare một lần, mỗi row chỉ bind và step | 6.94 |

</div>

Dùng lại statement bỏ được khoảng 2.5 µs mỗi row, tức khoảng 26% thời gian chèn. Phần tiết kiệm lớn hơn với câu phức tạp hơn, như câu `SELECT` có `json_extract` ở trên.

SQLite không tự cache statement. Ứng dụng phải tự giữ `sqlite3_stmt` và gọi `sqlite3_reset()` giữa hai lần chạy. Chromium làm việc này bằng `GetCachedStatement()`, MDD làm bằng `CachedStatement` (mục 8).

## 7. Statement và schema

Chương trình bytecode được biên dịch theo schema tại thời điểm prepare. Nếu schema đổi, chương trình đó có thể sai. SQLite nhận ra điều này qua schema cookie, số ở offset 40 của file header ([storage.md](../storage/storage.md) mục 3), tăng mỗi lần schema đổi.

Theo [tài liệu](https://www.sqlite.org/c3ref/prepare.html), với `sqlite3_prepare_v2()`, khi schema đổi, `sqlite3_step()` tự biên dịch lại statement rồi chạy tiếp, thay vì trả `SQLITE_SCHEMA` như `sqlite3_prepare()` cũ. Đo bằng `SQLITE_STMTSTATUS_REPREPARE`:

<div align="center">

| Thời điểm | Schema cookie | Số lần biên dịch lại |
|:---|---:|---:|
| Sau lần chạy đầu | 1 | 0 |
| Sau `CREATE INDEX t_a ON t(a)` và chạy lại | 2 | 1 |

</div>

Biên dịch lại cũng là lúc statement được hưởng index mới. Đổi schema thường xuyên khi ứng dụng đang chạy nghĩa là mọi statement đã cache phải biên dịch lại.

## 8. Ứng dụng trong MDD

**Bài toán.** Pipeline scan của MDD ghi kết quả của từng file ngay khi file quét xong, mỗi lần một row. Trong code cũ, mỗi lần gọi tạo một `SQLite::Statement` mới, tức prepare lại cùng một câu `INSERT` cho mỗi file quét ([`database.h`, dòng 142-159](../storage/code/mdd/database.h#L142-L159)).

**Cách làm.** `CachedStatement` giữ một `sqlite3_stmt` đã prepare cho mỗi câu `INSERT` trên đường ghi theo file, và dùng lại nó ([`database.h`, dòng 160-232](../storage/code/mdd/database.h#L160-L232)). Mục 6 đo đúng câu `INSERT` này: bỏ prepare tiết kiệm khoảng 2.5 µs mỗi row. Ba chi tiết trong cách làm khớp với những gì đã đo ở trên:

- **Reset ngay khi dùng xong.** `Scope` gọi `tryReset()` khi ra khỏi phạm vi, kể cả khi có exception, để statement không giữ blob đã bind hay lock nào giữa hai lần dùng ([`database.h`, dòng 164-190](../storage/code/mdd/database.h#L164-L190)). Cái giá của việc quên reset đo được: một `SELECT` đã step một lần mà chưa reset vẫn giữ read lock, và `INSERT` của connection khác thất bại sau 501.5 ms. Reset xong thì `INSERT` đó chạy trong 6.2 ms.
- **Prepare lại khi connection đổi.** Statement gắn với connection đã prepare nó. `Acquire()` so connection hiện tại với connection lúc prepare, khác thì finalize và prepare lại ([`database.h`, dòng 204-220](../storage/code/mdd/database.h#L204-L220)).
- **Finalize trước khi đóng connection.** Thư viện MDD dùng `sqlite3_close()`. Gọi nó khi còn statement sống thì nhận `SQLITE_BUSY` với thông báo *"unable to close due to unfinalized statements"*, và connection không được đóng. `sqlite3_close_v2()` thì trả OK và để connection ở trạng thái zombie cho tới khi statement cuối cùng được finalize ([tài liệu](https://www.sqlite.org/c3ref/close.html)). Vì vậy `ReleaseCachedStatements()` phải chạy trước mỗi chỗ xoá connection ([`database.h`, dòng 254-257](../storage/code/mdd/database.h#L254-L257)).

## 9. Sai lầm thường gặp

- **Prepare trong vòng lặp.** Với `INSERT` 8 cột, prepare chiếm khoảng 26% thời gian chèn. Prepare một lần, mỗi vòng chỉ bind, step và reset (mục 6).
- **Quên reset statement đọc dở.** Statement vẫn giữ read transaction, và ở rollback journal mode điều đó chặn commit của connection khác (mục 8).
- **Đóng connection khi còn statement chưa finalize.** `sqlite3_close()` trả `SQLITE_BUSY` và không đóng gì cả (mục 8).
- **Nối giá trị vào chuỗi SQL thay vì bind.** Mỗi giá trị khác nhau là một câu SQL khác, phải prepare lại, và mở đường cho SQL injection.
- **Tưởng câu nhanh chỉ vì nó ngắn.** Số lệnh chạy phụ thuộc vào chương trình planner chọn. Cùng một câu `WHERE` chạy 15 hay 300009 lệnh tuỳ có index hay không (mục 5).

## 10. Tóm tắt nhanh (cheat sheet)

- **Prepare** biên dịch SQL thành chương trình bytecode. **Step** chạy chương trình, dừng ở mỗi `ResultRow`.
- **`EXPLAIN`** in chương trình: địa chỉ, opcode, P1 tới P5, chú thích.
- **Máy thanh ghi**: mảng thanh ghi `r[N]`, cursor trỏ vào B-tree, một vòng `switch` lớn trong `sqlite3VdbeExec()`.
- **`INSERT` một row**: `OpenWrite`, nạp giá trị, `NewRowid`, `MakeRecord`, `Insert`, `Halt`.
- **Số lệnh đã chạy** đo bằng `SQLITE_STMTSTATUS_VM_STEP`: 15 lệnh qua index so với 300009 lệnh khi quét 100000 row.
- **Prepare tốn** 0.4 tới 4 µs tuỳ câu. Dùng lại statement tiết kiệm khoảng 26% thời gian chèn với `INSERT` 8 cột.
- **Schema đổi** thì `prepare_v2` tự biên dịch lại, dựa vào schema cookie ở offset 40 của file.
- **Reset** statement ngay khi dùng xong. **Finalize** trước `sqlite3_close()`, hoặc dùng `sqlite3_close_v2()`.

## 11. Nguồn tham khảo

- Graefe - [*Volcano: an extensible and parallel query evaluation system*](https://doi.org/10.1109/69.273032), IEEE Transactions on Knowledge and Data Engineering (1994). Mô hình iterator mà phần lớn DBMS khác dùng, để đối chiếu với cách biên dịch thành bytecode của SQLite.
- SQLite - [*The SQLite Bytecode Engine*](https://www.sqlite.org/opcode.html) - prepare là trình biên dịch, step là máy ảo, định dạng lệnh và danh sách opcode.
- SQLite - [*Architecture of SQLite*](https://www.sqlite.org/arch.html) - tokenizer, parser, code generator, VDBE, B-tree, pager.
- SQLite - [*Compiling An SQL Statement*](https://www.sqlite.org/c3ref/prepare.html) - `prepare_v2` tự biên dịch lại khi schema đổi.
- SQLite - [*Prepared Statement Status*](https://www.sqlite.org/c3ref/stmt_status.html) - `SQLITE_STMTSTATUS_VM_STEP`, `SQLITE_STMTSTATUS_REPREPARE`.
- SQLite - [*Closing A Database Connection*](https://www.sqlite.org/c3ref/close.html) - `sqlite3_close()` so với `sqlite3_close_v2()`.
- SQLite - [*The bytecode() And tables_used() Table-Valued Functions*](https://www.sqlite.org/bytecodevtab.html) - đọc chương trình của một câu SQL bằng SQL, dùng để đếm số lệnh ở mục 6.
- SQLite - [`vdbe.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbe.c), [`vdbeapi.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeapi.c) và [`prepare.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/prepare.c), bản 3.53.4 - vòng thông dịch, `sqlite3_step()`, `sqlite3_prepare_v2()`.
- MDD, submodule `mdd-drive-backend` commit `870dd727`: `database/database.h`. Bản chép nguyên văn nằm trong [`../storage/code/mdd/`](../storage/code/mdd/).
