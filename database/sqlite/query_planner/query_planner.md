# Query planner (SQLite)

> Note này đọc sau [vdbe.md](../vdbe/vdbe.md), phần số lệnh đã chạy. Planner là phần chọn chương trình bytecode nào sẽ được sinh ra. Điều đáng ngạc nhiên nhất: cùng một câu SQL và cùng các index, planner có thể chọn đường chậm hơn 230 lần chỉ vì chưa có thống kê. Và có lúc đi theo index lại chậm hơn quét cả bảng.
>
> Số đo là output thật của [`script/measure_planner.sh`](script/measure_planner.sh), chạy bằng `sqlite3` 3.53.4 build từ source trên Ubuntu 22.04.5 (x86-64). Mỗi thời gian là một lần chạy trong `.timer`, nên chỉ chênh lệch theo bậc độ lớn mới có ý nghĩa. Source trích từ SQLite 3.53.4. Code MDD là bản chép nguyên văn trong [`../storage/code/mdd/`](../storage/code/mdd/).

## 1. Ý chính cần nắm

**Query planner** là phần của code generator chọn cách truy cập dữ liệu cho một câu SQL: quét bảng hay đi index nào, join các bảng theo thứ tự nào, có cần sắp xếp hay không.

> Planner không chạy thử. Nó ước lượng chi phí của từng cách bằng thống kê có được, rồi chọn cách rẻ nhất theo ước lượng. Ước lượng đúng thì kết quả tốt. Không có thống kê, SQLite dùng giả định mặc định, và giả định đó có thể sai rất xa.

Ba điều quan trọng nhất:

- **Là gì**: phần quyết định chương trình bytecode nào được sinh ra, phần lớn nằm trong [`where.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/where.c).
- **Để làm gì**: biến câu SQL khai báo "muốn gì" thành chương trình chạy "làm thế nào", và chọn cách tốn ít page và ít lệnh nhất.
- **Vì sao phải hiểu**: cùng một kết quả có thể tốn 15 lệnh hay 300009 lệnh ([vdbe.md](../vdbe/vdbe.md) mục 5). Index đúng, thống kê đúng, và cách viết điều kiện quyết định planner chọn bên nào.

## 2. Đọc EXPLAIN QUERY PLAN

`EXPLAIN QUERY PLAN` in cách planner đã chọn, gọn hơn nhiều so với `EXPLAIN` in cả chương trình ([tài liệu](https://www.sqlite.org/eqp.html)). Các cụm hay gặp, in bởi SQLite 3.53.4:

<div align="center">

| Cụm | Nghĩa |
|:---|:---|
| `SCAN t` | Duyệt toàn bộ bảng `t` |
| `SEARCH t USING INDEX t_a (a=?)` | Tìm trong index `t_a`, rồi đọc row trong bảng |
| `SEARCH t USING COVERING INDEX t_ab (a=?)` | Mọi cột cần đều nằm trong index, không đọc bảng |
| `SEARCH t USING INTEGER PRIMARY KEY (rowid=?)` | Tìm thẳng theo rowid |
| `USE TEMP B-TREE FOR ORDER BY` | Phải sắp xếp kết quả trong một B-tree tạm |
| `SEARCH q USING AUTOMATIC COVERING INDEX (x=?)` | Planner tự tạo một index tạm cho câu này |
| `BLOOM FILTER ON q (x=?)` | Lọc nhanh các khoá chắc chắn không khớp trước khi tìm |

</div>

`SCAN` đọc mọi row. `SEARCH` chỉ đọc phần khớp điều kiện. Phân biệt hai chữ này là đủ để nhận ra phần lớn các câu chậm.

## 3. Index cho điều kiện WHERE

Không có index trên cột trong điều kiện, planner chỉ còn cách quét cả bảng. Đo trên bảng 1 triệu row:

<div align="center">

| Index | Plan | Thời gian |
|:---|:---|---:|
| Không có | `SCAN t` | 50.5 ms |
| `t_a(a)` | `SEARCH t USING INDEX t_a (a=?)` | 0.18 ms |

</div>

Index biến một lần quét 1 triệu row thành hai lần đi cây, qua index rồi qua bảng ([btree.md](../btree/btree.md) mục 5.2), nhanh hơn khoảng 280 lần.

## 4. Covering index

Index thường chỉ chứa cột được index cộng rowid ([btree.md](../btree/btree.md) mục 4). Nếu câu truy vấn cần cột khác, SQLite phải đi tiếp sang B-tree của bảng. Covering index chứa sẵn mọi cột câu truy vấn cần, nên bỏ được lần đi cây thứ hai:

<p align="center">
  <img src="images/covering.svg" alt="Index t_a(a) cần hai lần đi cây: tìm trong index lấy rowid rồi tìm trong bảng lấy b. Covering index t_ab(a, b) chỉ cần một lần vì b nằm sẵn trong index">
</p>

Đo 100000 lần tra `SELECT b FROM t WHERE a = ?`:

<div align="center">

| Index | Plan | Thời gian |
|:---|:---|---:|
| `t_a(a)` | `SEARCH t USING INDEX t_a (a=?)` | 0.372 s |
| `t_ab(a, b)` | `SEARCH t USING COVERING INDEX t_ab (a=?)` | 0.210 s |

</div>

Bỏ được một lần đi cây cho mỗi lần tra giảm thời gian khoảng 44%. Cái giá là index lớn hơn vì chứa thêm cột `b`, và phải cập nhật mỗi khi `b` đổi.

## 5. ORDER BY và LIMIT

Index giữ khoá theo thứ tự, nên planner có thể đọc row đúng thứ tự `ORDER BY` thay vì sắp xếp. Với `LIMIT`, điều đó còn cho phép dừng sớm. Đo `SELECT id FROM t ORDER BY b LIMIT 10` trên 1 triệu row:

<div align="center">

| Index | Plan | Thời gian |
|:---|:---|---:|
| Không có | `SCAN t`, `USE TEMP B-TREE FOR ORDER BY` | 50.0 ms |
| `t_b(b)` | `SCAN t USING COVERING INDEX t_b` | 0.09 ms |

</div>

Không có index, SQLite phải đọc hết 1 triệu row để tìm ra 10 row có `b` nhỏ nhất. Có index, nó đọc 10 entry đầu của index rồi dừng. Plan vẫn ghi `SCAN`, nhưng là một lần quét bị `LIMIT` cắt ngắn.

## 6. Index trên biểu thức

Điều kiện trên một biểu thức, như `json_extract(j, '$.k') = ?`, không dùng được index trên cột `j`. SQLite cho phép tạo index trên chính biểu thức đó ([tài liệu](https://www.sqlite.org/expridx.html)), và planner dùng nó khi điều kiện viết đúng y biểu thức trong index:

```bash
sqlite3 t.db "CREATE INDEX t_jk ON t(json_extract(j, '\$.k'));"
```

<div align="center">

| Index | Plan | Thời gian |
|:---|:---|---:|
| Không có | `SCAN t` | 226.6 ms |
| Trên `json_extract(j, '$.k')` | `SEARCH t USING COVERING INDEX t_jk (<expr>=?)` | 0.20 ms |

</div>

Quét không index ở đây chậm hơn mục 3 nhiều, vì mỗi row phải parse JSON. Index lưu sẵn kết quả của biểu thức, nên tra cứu không parse lại gì.

## 7. Ước lượng chi phí và ANALYZE

Planner so các cách bằng chi phí ước lượng, tính theo đơn vị LogEst ([`sqliteInt.h`, dòng 882-903](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteInt.h#L882-L903)):

$$\texttt{LogEst}(x) = 10 \log_2 x, \qquad \texttt{LogEst}(10) = 33, \qquad \texttt{LogEst}(10^{6}) = 199$$

Dùng logarit thì nhân hai ước lượng chỉ cần cộng hai số nguyên nhỏ.

Khi chưa chạy `ANALYZE`, SQLite không biết dữ liệu phân bố ra sao và dùng hai giả định mặc định:

- Phép `=` trên cột đầu của một index được coi là khớp khoảng 10 row ([`build.c`, dòng 4533-4552](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c#L4533-L4552)).
- Một phép so sánh `<`, `>` được coi là giữ lại 1/4 số row, hai phép giới hạn hai đầu giữ lại 1/64 ([`where.c`, dòng 2087-2090](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/where.c#L2087-L2090)).

Hình dưới cho thấy giả định đó dẫn planner đi sai thế nào, với bảng 1 triệu row, cột `kind` chỉ có 2 giá trị và cột `owner` gần như duy nhất:

<p align="center">
  <img src="images/plan_choice.svg" alt="Trước ANALYZE, planner ước kind = 1 khớp 10 row nên chọn t_kind, thực tế 500000 row, mất 107.6 ms. Sau ANALYZE, nó biết kind = 1 khớp 500000 row nên chọn t_owner, mất 0.47 ms">
</p>

`ANALYZE` đọc dữ liệu thật và ghi kết quả vào bảng `sqlite_stat1` ([tài liệu](https://www.sqlite.org/lang_analyze.html)):

<div align="center">

| Index | `stat` | Nghĩa |
|:---|:---|:---|
| `t_kind` | `1000000 500000` | 1 triệu entry, mỗi giá trị `kind` khớp khoảng 500000 row |
| `t_owner` | `1000000 1` | 1 triệu entry, mỗi giá trị `owner` khớp khoảng 1 row |

</div>

Với thống kê này, planner đổi sang `t_owner` và câu truy vấn nhanh hơn khoảng 230 lần, từ 107.6 ms xuống 0.47 ms. Tài liệu khuyên chạy `PRAGMA optimize` định kỳ, ví dụ trước khi đóng connection, để SQLite tự `ANALYZE` khi cần.

## 8. Khi index không giúp

Index giúp tìm nhanh một phần nhỏ của bảng. Khi điều kiện khớp một phần lớn, đi theo index có thể chậm hơn quét bảng. Đo lệnh `DELETE FROM t WHERE ts < ?` trên 1 triệu row có khoá ngẫu nhiên 32 byte, ba lần mỗi cấu hình:

<div align="center">

| Row bị xoá | Index trên `ts` | Plan | Thời gian (giây) |
|:---|:---|:---|:---|
| 1% (10000) | Không | `SCAN t` | 0.278, 0.236, 0.257 |
| 1% (10000) | Có | `SEARCH t USING INDEX t_ts (ts<?)` | 0.218, 0.285, 0.231 |
| 10% (100000) | Không | `SCAN t` | 0.418, 0.360, 0.462 |
| 10% (100000) | Có | `SEARCH t USING INDEX t_ts (ts<?)` | 1.020, 1.021, 2.003 |

</div>

Ở 1%, hai cách gần như ngang nhau. Ở 10%, index chậm hơn khoảng 2.4 lần. Có hai lý do:

- **Thứ tự truy cập.** Quét bảng đi qua row theo thứ tự khoá, page lá nối tiếp nhau. Index trả row theo thứ tự `ts`, tức thứ tự ngẫu nhiên so với khoá của bảng, nên mỗi lần xoá chạm một page lá ngẫu nhiên và page cache phải làm việc nhiều hơn ([page_cache.md](../page_cache/page_cache.md) mục 6).
- **Thêm một cây phải sửa.** Mỗi row bị xoá còn phải xoá entry của nó trong B-tree của index.

Planner vẫn chọn index ở cả hai trường hợp. Không có thống kê STAT4, nó ước mọi phép `<` chỉ giữ lại 1/4 bảng (mục 7), nên không phân biệt được 1% với 10%.

## 9. Join và automatic index

SQLite thực hiện join bằng các vòng lặp lồng nhau (nested loop): với mỗi row của bảng ngoài, tìm các row khớp ở bảng trong. Nếu bảng trong có index trên cột join, mỗi lần tìm là một lần đi cây. Nếu không, mỗi lần tìm là một lần quét cả bảng trong.

Khi không có index phù hợp, planner có thể tự tạo một index tạm chỉ sống trong câu truy vấn đó (automatic index). Đo join hai bảng 5000 row không có index:

<div align="center">

| `automatic_index` | Plan | Thời gian |
|:---|:---|---:|
| Bật (mặc định) | `SCAN p`, `BLOOM FILTER ON q`, `SEARCH q USING AUTOMATIC COVERING INDEX (x=?)` | 1.2 ms |
| Tắt | `SCAN p`, `SCAN q` | 468 ms |

</div>

Tắt automatic index, SQLite so $5000 \times 5000 = 2.5 \cdot 10^{7}$ cặp row. Bật lên, nó dựng một index tạm trên `q` rồi tìm theo index, nhanh hơn khoảng 400 lần. Automatic index là dấu hiệu nên tạo index thật, vì index tạm phải dựng lại ở mỗi lần chạy.

Với nhiều bảng, số thứ tự join có thể tăng theo giai thừa. Comment trong source ghi rõ *"Query planning is NP-hard"*, nên solver chỉ giữ một số đường đi tốt nhất ở mỗi bước, mặc định 12, hoặc 18 cho star query ([`where.c`, dòng 5588-5599](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/where.c#L5588-L5599)). Thuật toán đầy đủ được mô tả trong [tài liệu Next Generation Query Planner](https://www.sqlite.org/queryplanner-ng.html).

## 10. Ứng dụng trong MDD

**Bài toán.** Hash cache của MDD giữ kết quả của nhiều lần scan. Để dọn cache, MDD cần biết các lần scan mới nhất. Bảng `hashes` có hàng trăm nghìn tới hàng triệu row, nhưng số lần scan chỉ là vài chục.

**Cách làm.** Ngoài `hashes`, MDD giữ một bảng `scans` với một row cho mỗi lần scan ([`database.cpp`, dòng 3765](../storage/code/mdd/database.cpp#L3765)). Comment trong code giải thích: lấy N lần scan mới nhất từ bảng nhỏ này, thay vì `GROUP BY` trên `hashes` ([`database.cpp`, dòng 3754-3755](../storage/code/mdd/database.cpp#L3754-L3755)). Mô hình 1 triệu row từ 10 lần scan:

<div align="center">

| Lấy 5 lần scan mới nhất từ | Plan | Thời gian |
|:---|:---|---:|
| `hashes`, qua index `hashes_timestamp_idx` | `SCAN hashes USING COVERING INDEX hashes_timestamp_idx` | 32.0 ms |
| `scans` | `SCAN scans` | 0.21 ms |

</div>

Ngay cả khi có index trên `timestamp`, câu `SELECT DISTINCT` vẫn phải duyệt index của `hashes`, và mất 32 ms. Bảng `scans` lưu sẵn câu trả lời, nên nhanh hơn khoảng 150 lần. Đây là cách làm chung khi planner không có đường nào rẻ: thêm một bảng nhỏ lưu sẵn kết quả, và cập nhật nó cùng lúc với dữ liệu gốc.

Các truy vấn theo từng file khác cũng đi đúng đường. Câu tra cứu một file trong `files` dùng unique index trên `filename` ([`database.cpp`, dòng 515](../storage/code/mdd/database.cpp#L515)), plan là `SEARCH files USING INDEX files_index (filename=?)`. Các `json_extract` chỉ nằm trong danh sách cột trả về, chỉ chạy trên đúng row tìm được, nên không cần index trên biểu thức.

## 11. Sai lầm thường gặp

- **Không đọc plan.** Một câu chậm thường chỉ khác một câu nhanh ở chữ `SCAN` thay vì `SEARCH`. Chạy `EXPLAIN QUERY PLAN` trước khi đoán (mục 2).
- **Viết điều kiện khác với biểu thức trong index.** Index trên `json_extract(j, '$.k')` chỉ được dùng khi điều kiện viết đúng y biểu thức đó. Viết khác đi dù cùng nghĩa, hoặc bọc nó trong một hàm khác, là planner quay về quét bảng (mục 6).
- **Không bao giờ chạy `ANALYZE`.** Với nhiều index có độ chọn lọc khác nhau, giả định mặc định có thể chọn sai, ở đây chậm 230 lần. Chạy `PRAGMA optimize` định kỳ (mục 7).
- **Tưởng index luôn nhanh hơn.** Khi điều kiện khớp một phần lớn của bảng, đi theo index có thể chậm hơn quét bảng, và SQLite không có STAT4 sẽ không nhận ra (mục 8).
- **Bỏ qua `AUTOMATIC INDEX` trong plan.** Nó cho biết câu truy vấn đang thiếu một index thật và phải dựng index tạm ở mỗi lần chạy (mục 9).
- **Tạo index cho mọi cột.** Mỗi index là một B-tree phải cập nhật ở mỗi lần ghi, và tốn chỗ ([btree.md](../btree/btree.md) mục 4.1).

## 12. Tóm tắt nhanh (cheat sheet)

- **`EXPLAIN QUERY PLAN`**: `SCAN` đọc hết, `SEARCH` chỉ đọc phần khớp, `COVERING INDEX` không cần đọc bảng, `TEMP B-TREE` là phải sắp xếp.
- **Index cho `WHERE`**: 1 triệu row từ 50.5 ms xuống 0.18 ms.
- **Covering index** bỏ lần đi cây thứ hai: 0.372 s xuống 0.210 s cho 100000 lần tra.
- **Index cho `ORDER BY ... LIMIT`** cho phép dừng sớm: 50.0 ms xuống 0.09 ms.
- **Index trên biểu thức** dùng được khi điều kiện viết đúng y biểu thức đó.
- **Chi phí** tính bằng LogEst $= 10 \log_2 x$. Mặc định: `=` khớp 10 row, `<` hay `>` giữ lại 1/4.
- **`ANALYZE`** ghi thống kê vào `sqlite_stat1`. Thiếu nó, planner có thể chọn sai, ở đây chậm 230 lần. Chạy `PRAGMA optimize` định kỳ.
- **Index không giúp** khi điều kiện khớp phần lớn bảng: xoá 10% bảng qua index chậm hơn quét bảng 2.4 lần.
- **Join** là vòng lặp lồng nhau. Thiếu index thì planner tự tạo automatic index, đó là dấu hiệu nên tạo index thật.
- **Không có đường rẻ** thì lưu sẵn kết quả vào một bảng nhỏ, như bảng `scans` của MDD.

## 13. Nguồn tham khảo

- Selinger, Astrahan, Chamberlin, Lorie, Price - [*Access path selection in a relational database management system*](https://doi.org/10.1145/582095.582099), SIGMOD (1979). Bài báo gốc về tối ưu hoá dựa trên chi phí, nền tảng của mọi query planner.
- SQLite - [*Query Planning*](https://www.sqlite.org/queryplanner.html) - index, covering index, sắp xếp bằng index.
- SQLite - [*The SQLite Query Optimizer Overview*](https://www.sqlite.org/optoverview.html) - các tối ưu cụ thể, automatic index, Bloom filter.
- SQLite - [*The Next Generation Query Planner*](https://www.sqlite.org/queryplanner-ng.html) - thuật toán chọn thứ tự join.
- SQLite - [*EXPLAIN QUERY PLAN*](https://www.sqlite.org/eqp.html) - cách đọc output.
- SQLite - [*ANALYZE*](https://www.sqlite.org/lang_analyze.html) - `sqlite_stat1`, `PRAGMA optimize`.
- SQLite - [*Indexes On Expressions*](https://www.sqlite.org/expridx.html) - điều kiện để planner dùng index trên biểu thức.
- SQLite - [`where.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/where.c), [`build.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/build.c) và [`sqliteInt.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/sqliteInt.h), bản 3.53.4 - ước lượng mặc định, LogEst, giới hạn số đường đi của solver.
- MDD, submodule `mdd-drive-backend` commit `870dd727`: `database/database.cpp`. Bản chép nguyên văn nằm trong [`../storage/code/mdd/`](../storage/code/mdd/).
