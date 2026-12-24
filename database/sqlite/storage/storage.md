# Storage layer (SQLite)

> Note này đọc sau phần sector và block của [filesystem.md](../../../filesystem/filesystem.md#3-sector-và-block), và là note đầu tiên về SQLite. Điều đáng ngạc nhiên nhất: cùng 1000 row 1.6 KB, bảng `WITHOUT ROWID` chiếm dung lượng gấp 2.3 lần bảng có rowid, vì B-tree kiểu index chỉ cho mỗi cell giữ khoảng một phần tư page.
>
> Hexdump và số đo là output thật, chạy bằng `sqlite3` 3.37.2 trên Ubuntu 22.04.5 (x86-64), page 4096 byte. Source trích từ SQLite 3.53.4. Mọi bản SQLite từ 3.0.0 dùng chung file format này, nên CLI cũ hơn vẫn ghi đúng từng byte như đặc tả. Lệnh tái hiện nằm trong [`script/`](script/). Code MDD được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/), giữ đúng số dòng của bản gốc.

## 1. Ý chính cần nắm

**Storage layer** là tầng biến một row thành chuỗi byte trên đĩa, và đọc ngược lại. Mọi tầng phía trên, từ B-tree, transaction tới query, đều dựng trên nó.

> File SQLite là một mảng page cùng kích thước. Mỗi page là một node B-tree và chứa các cell. Mỗi cell giữ một row đã mã hoá thành record. Row không vừa phần dành cho nó trong page thì phần dư tràn sang overflow page.

Ba điều quan trọng nhất:

- **Là gì**: bốn lớp lồng nhau. Page chứa cell, cell chứa record, record chứa giá trị kèm mã kiểu (serial type).
- **Để làm gì**: quyết định một row tốn bao nhiêu byte và một lần đọc chạm bao nhiêu page. Hai con số đó là chi phí I/O của mọi câu lệnh.
- **Vì sao phải hiểu**: lựa chọn ở tầng này khoá lựa chọn phía trên. Row của SQLite không mang thông tin transaction, nên SQLite không có MVCC ở mức row (mục 11).

Bốn câu hỏi mà storage layer nào cũng phải trả lời:

<div align="center">

| Câu hỏi | Tên gọi chung | Cách SQLite trả lời | Mục |
|:---|:---|:---|---:|
| Đơn vị đọc ghi là gì? | Page, block | Page luỹ thừa 2, từ 512 tới 65536 byte | 2 |
| Row xếp thế nào trong page? | Page layout | Slotted page | 4 |
| Row mã hoá ra byte thế nào? | Record format | Mã kiểu ở đầu, giá trị ở cuối | 6 |
| Row quá lớn thì sao? | Overflow | Chuỗi overflow page | 8 |

</div>

## 2. File và page

File database là một mảng page cùng kích thước $P$:

$$P = 2^{k}, \qquad 512 \le P \le 65536$$

Page đánh số từ 1. Số 0 nghĩa là không có page, và là giá trị rỗng của mọi con trỏ page trong file. Từ SQLite 3.12.0, page mặc định là 4096 byte.

Page size được chốt lúc tạo file. Trên file đã có dữ liệu, `PRAGMA page_size` chỉ ghi nhớ giá trị mới. Giá trị đó có hiệu lực ở lần `VACUUM` kế tiếp ngoài WAL mode (mục 13).

Mọi số nguyên nhiều byte trong file đều là big-endian. Nhờ vậy cùng một file dùng được trên mọi kiến trúc. Cái giá là máy little-endian phải đảo byte mỗi lần đọc một số.

## 3. File header

Page 1 chứa file header ở 100 byte đầu. Phần còn lại của page 1 là root của bảng `sqlite_schema`, nơi lưu câu `CREATE` của mọi bảng và index.

```bash
# create a one-row database, then dump its first 100 bytes
sqlite3 demo.db "PRAGMA page_size=4096; CREATE TABLE t(a INTEGER, b TEXT); INSERT INTO t VALUES(1,'hello');"
xxd -l 100 demo.db
```

Output giải mã theo đặc tả ([`btreeInt.h`, dòng 57-82](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h#L57-L82)):

<div align="center">

| Offset | Byte | Giá trị | Nghĩa |
|---:|:---|---:|:---|
| 0 | `5351 4c69 ...` | `SQLite format 3\0` | Magic string, 16 byte |
| 16 | `1000` | 4096 | Page size |
| 18 | `01` | 1 | Write version, 1 là rollback journal, 2 là WAL |
| 19 | `01` | 1 | Read version, cùng quy ước |
| 20 | `00` | 0 | Số byte dự trữ ở cuối mỗi page |
| 21 | `40` | 64 | Max embedded payload fraction |
| 22 | `20` | 32 | Min embedded payload fraction |
| 23 | `20` | 32 | Leaf payload fraction |
| 24 | `0000 0002` | 2 | File change counter |
| 28 | `0000 0002` | 2 | Kích thước database, tính bằng page |
| 32 | `0000 0000` | 0 | Freelist trunk page đầu tiên, 0 là không có |
| 36 | `0000 0000` | 0 | Tổng số freelist page |
| 40 | `0000 0001` | 1 | Schema cookie |
| 44 | `0000 0004` | 4 | Schema format |
| 56 | `0000 0001` | 1 | Encoding, 1 là UTF-8 |
| 92 | `0000 0002` | 2 | Version-valid-for |
| 96 | `002e 574a` | 3037002 | `SQLITE_VERSION_NUMBER`, tức 3.37.2 |

</div>

**Ba byte ở offset 21-23** là $64/255 \approx 25\%$ và $32/255 \approx 12.5\%$, tham số của công thức overflow ở mục 8. Theo [đặc tả](https://www.sqlite.org/fileformat2.html), chúng từng được định làm tham số chỉnh được. SQLite chưa bao giờ hỗ trợ việc chỉnh, nên giá trị bắt buộc là 64, 32 và 32.

**File change counter ở offset 24** tăng mỗi khi file được unlock sau khi bị sửa. Ở rollback journal mode, process khác so counter này để biết cache của mình đã cũ. WAL mode phát hiện thay đổi qua wal-index, nên không cần counter này.

## 4. Slotted page

Trong slotted page, mảng con trỏ mọc từ đầu page xuống, nội dung cell mọc từ cuối page lên, và chỗ trống dồn vào giữa. Postgres dùng cùng ý tưởng, với mảng line pointer ở đầu page.

Hình dưới cho thấy năm vùng của một page và chiều mọc của hai vùng ở hai đầu:

<p align="center">
  <img src="images/slotted_page.svg" alt="Năm vùng của một page SQLite: file header, page header, mảng con trỏ cell mọc xuống, khoảng trống ở giữa, vùng nội dung cell mọc lên">
</p>

Thiết kế này có ba lợi ích:

- Chỗ trống luôn liền khối, nên thêm cell chỉ cần ghi vào hai đầu.
- **Con trỏ có thứ tự, nội dung thì không.** Chèn một row vào giữa dãy khoá chỉ dịch vài byte trong mảng con trỏ, không dời byte nội dung nào. Đây là lý do chính của thiết kế.
- Xoá cell chỉ cần xoá con trỏ. Nội dung để lại thành lỗ trống, dọn sau (mục 9).

Page header của page 2 trong file demo:

```bash
xxd -s 4096 -l 10 demo.db
# -> 0d00 0000 010f f600 0ff6
```

<div align="center">

| Offset | Byte | Giá trị | Nghĩa |
|---:|:---|---:|:---|
| 0 | `0d` | 13 | Flags, xem bảng dưới |
| 1 | `0000` | 0 | Freeblock đầu tiên, 0 là không có |
| 3 | `0001` | 1 | Số cell trên page |
| 5 | `0ff6` | 4086 | Offset bắt đầu vùng nội dung |
| 7 | `00` | 0 | Số byte phân mảnh (fragment) |
| 8 | `0ff6` | 4086 | Mảng con trỏ, cell duy nhất ở offset 4086 |

</div>

Byte flags là tổ hợp của bốn bit ([`btreeInt.h`, dòng 128-140](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h#L128-L140)):

<div align="center">

| Bit | Tên | Nghĩa |
|---:|:---|:---|
| 1 | `intkey` | Khoá là số nguyên, cất ngay trong cell header |
| 2 | `zerodata` | Chỉ mang khoá, không mang dữ liệu riêng |
| 4 | `leafdata` | Dữ liệu chỉ nằm ở node lá |
| 8 | `leaf` | Node lá, không có con |

</div>

Chỉ bốn tổ hợp hợp lệ: 13 là table lá, 5 là table nhánh, 10 là index lá, 2 là index nhánh. Page 2 có $13 = 1 + 4 + 8$ nên là node lá của một table B-tree.

Table B-tree bật `intkey` và `leafdata`: khoá là rowid, và dữ liệu chỉ nằm ở node lá. Index B-tree bật `zerodata`: cả record là khoá, và khoá xuất hiện cả ở node nhánh. Mục 8.1 cho thấy cái giá của khác biệt này.

## 5. Cell

Mỗi row nằm trên đĩa dưới dạng một cell. Cell của node lá trong table B-tree có cấu trúc ([`btreeInt.h`, dòng 189-196](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h#L189-L196)):

$$
\begin{aligned}
\texttt{TableLeafCell} ::= \ \ & \\
& \texttt{varint} & &\texttt{payload size}, \\
& \texttt{varint} & &\texttt{rowid}, \\
& \texttt{byte[]} & &\texttt{payload}, \\
& \texttt{uint32} & &\texttt{first overflow page (optional)} \\
\end{aligned}
$$

Bốn byte cuối chỉ có khi payload tràn. Cell không tràn thì không tốn 4 byte đó.

Cell của row `(1, 'hello')`, tại file offset 8182:

```bash
xxd -s 8182 -l 10 demo.db
# -> 0801 0309 1768 656c 6c6f
```

<div align="center">

| Byte | Nghĩa |
|:---|:---|
| `08` | Payload dài 8 byte |
| `01` | Rowid là 1 |
| `03` | Record header dài 3 byte, tính cả byte này |
| `09` | Serial type 9, số nguyên hằng 1, chiếm 0 byte dữ liệu |
| `17` | Serial type 23, text dài $(23-13)/2 = 5$ byte |
| `68 65 6c 6c 6f` | `hello` |

</div>

Cả row `(1, 'hello')` tốn 8 byte payload. Cột `a = 1` tốn 0 byte, vì giá trị nằm trọn trong mã kiểu.

## 6. Record format và serial type

Payload không phải các cột nối đuôi nhau. Nó có hai phần:

$$
\begin{aligned}
\texttt{Record} ::= \ \ & \\
& \texttt{varint} & &\texttt{header size}, \\
& \texttt{varint[]} & &\texttt{serial types}, \\
& \texttt{byte[]} & &\texttt{values} \\
\end{aligned}
$$

Mọi mã kiểu dồn về đầu, mọi giá trị dồn về cuối. Muốn đọc cột thứ $k$ chỉ cần quét phần header để tính offset, không phải đọc qua các giá trị đứng trước.

Bảng serial type ([`vdbeaux.c`, dòng 3872-3886](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/vdbeaux.c#L3872-L3886)):

<div align="center">

| Serial type | Byte dữ liệu | Kiểu |
|---:|---:|:---|
| 0 | 0 | `NULL` |
| 1, 2, 3, 4 | 1, 2, 3, 4 | Số nguyên có dấu |
| 5 | 6 | Số nguyên có dấu |
| 6 | 8 | Số nguyên có dấu |
| 7 | 8 | Float IEEE 754 |
| 8 | 0 | Hằng số 0 |
| 9 | 0 | Hằng số 1 |
| 10, 11 | - | Dành riêng |
| $N \ge 12$, chẵn | $(N-12)/2$ | `BLOB` |
| $N \ge 13$, lẻ | $(N-13)/2$ | `TEXT` |

</div>

Ba điểm thiết kế đáng học:

**Kiểu gắn với giá trị, không gắn với cột.** Một cột khai báo `INTEGER` có thể chứa row này 1 byte, row kia 8 byte, row khác là text. Đây là [dynamic typing](https://www.sqlite.org/datatype3.html) của SQLite, hệ quả trực tiếp của format này. Muốn SQLite kiểm kiểu khi ghi như Postgres thì khai bảng [`STRICT`](https://www.sqlite.org/stricttables.html), có từ 3.37.0:

```bash
sqlite3 :memory: "CREATE TABLE f(a INTEGER); INSERT INTO f VALUES('abc'); SELECT typeof(a) FROM f;"
# -> text
sqlite3 :memory: "CREATE TABLE s(a INTEGER) STRICT; INSERT INTO s VALUES('abc');"
# -> Error: stepping, cannot store TEXT value in INTEGER column s.a (19)
```

**Số 0 và 1 tốn 0 byte.** Cột boolean, cột cờ và cột đếm chiếm phần lớn schema thực tế, và gần như không tốn chỗ.

**Không có NULL bitmap.** `NULL` là serial type 0 với 0 byte dữ liệu. Postgres phải mang thêm một bitmap riêng trong tuple header.

## 7. Varint (variable-length integer)

Varint dài từ 1 tới 9 byte ([`btreeInt.h`, dòng 170-187](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h#L170-L187)). Mỗi byte dùng 7 bit thấp làm dữ liệu. Bit cao bật nghĩa là còn byte nữa. Byte đầu là phần có trọng số cao nhất, và byte thứ 9 dùng cả 8 bit để đủ 64 bit.

Với $k \le 8$ byte:

$$v = \sum_{i=0}^{k-1} \left( B_i \wedge \texttt{0x7F} \right) \cdot 2^{\,7(k-1-i)}$$

<div align="center">

| Byte | Giá trị |
|:---|---:|
| `00` | 0 |
| `7f` | 127 |
| `81 00` | 128 |
| `81 91 d1 ac 78` | `0x12345678` |

</div>

Rowid tới $2^{21} - 1 = 2\,097\,151$ chỉ tốn 3 byte thay vì 8. Bảng 2 triệu row vì thế tiết kiệm khoảng 10 MB riêng ở rowid trong node lá.

Kiểm trên cell của mục 8.3, hai byte đầu là `a7 0c`. Byte `0xa7` có bit cao bật nên còn byte nữa:

$$(\texttt{0xa7} \wedge \texttt{0x7f}) \cdot 128 + \texttt{0x0c} = 39 \cdot 128 + 12 = 5004$$

## 8. Overflow

Payload vượt ngưỡng của page thì chỉ một phần nằm trong cell, phần còn lại tràn sang chuỗi overflow page. Phần này quyết định dung lượng file và số page một lần đọc phải chạm.

### 8.1. Ngưỡng

Ngưỡng tính theo $U$, số byte dùng được của page, bằng page size trừ số byte dự trữ ([`btree.c`, dòng 3441-3444](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L3441-L3444)):

$$
\begin{aligned}
\texttt{maxLocal} &= \left\lfloor \frac{(U-12) \cdot 64}{255} \right\rfloor - 23 \\
\texttt{minLocal} &= \left\lfloor \frac{(U-12) \cdot 32}{255} \right\rfloor - 23 \\
\texttt{maxLeaf}  &= U - 35
\end{aligned}
$$

`maxLeaf` áp cho node lá của table B-tree. `maxLocal` áp cho mọi page của index B-tree, và bảng `WITHOUT ROWID` cũng là một index B-tree.

Chênh lệch đến từ bit `leafdata` ở mục 4 ([`btreeInt.h`, dòng 90-104](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h#L90-L104)). Table B-tree chỉ để dữ liệu ở node lá, nên một cell lá được chiếm gần hết page. Index B-tree để cả record ở node nhánh, nên mỗi cell bị giới hạn khoảng một phần tư page để page nhánh luôn chứa ít nhất 4 cell.

<div align="center">

| Page size | Table lá (`maxLeaf`) | Index (`maxLocal`) | `minLocal` |
|---:|---:|---:|---:|
| 512 | 477 | 102 | 39 |
| 1024 | 989 | 230 | 103 |
| 4096 | 4061 | 1002 | 489 |
| 8192 | 8157 | 2030 | 1003 |
| 16384 | 16349 | 4086 | 2031 |
| 65536 | 65501 | 16422 | 8199 |

</div>

> **Chênh lệch 4 lần giữa hai cột giữa là điểm mấu chốt.** Một row 3 KB nằm gọn trong node lá của bảng có rowid ở page 4096. Cùng row đó trong bảng `WITHOUT ROWID` thì tràn, vì cap chỉ còn 1002 byte.

Bảng trên tính lại được bằng:

```bash
for p in 512 1024 4096 8192 16384 65536; do
  echo "page=$p max_leaf=$((p-35)) max_local=$(((p-12)*64/255-23)) min_local=$(((p-12)*32/255-23))"
done
```

### 8.2. Kích thước phần local

Payload không vượt `maxLocal` thì nằm trọn trong cell. Vượt thì chỉ một phần ở lại ([`btree.c`, dòng 1213-1226](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L1213-L1226)):

```c
static int btreePayloadToLocal(MemPage *pPage, i64 nPayload){
  int maxLocal;  /* Maximum amount of payload held locally */
  maxLocal = pPage->maxLocal;
  assert( nPayload>=0 );
  if( nPayload<=maxLocal ){
    return (int)nPayload;
  }else{
    int minLocal;  /* Minimum amount of payload held locally */
    int surplus;   /* Overflow payload available for local storage */
    minLocal = pPage->minLocal;
    surplus = (int)(minLocal +(nPayload - minLocal)%(pPage->pBt->usableSize-4));
    return (surplus <= maxLocal) ? surplus : minLocal;
  }
}
```

Ở node lá của table B-tree, `pPage->maxLocal` mang giá trị `maxLeaf` ([`btree.c`, dòng 2038-2044](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L2038-L2044)). Viết lại thành công thức, với $n$ là kích thước payload:

$$s = \texttt{minLocal} + (n - \texttt{minLocal}) \bmod (U - 4)$$

$$
\texttt{local} =
\begin{cases}
n & \text{if } n \le \texttt{maxLocal} \\
s & \text{if } s \le \texttt{maxLocal} \\
\texttt{minLocal} & \text{otherwise}
\end{cases}
$$

Ở nhánh giữa, phần tràn $n - s$ là bội của $U - 4$, đúng sức chứa dữ liệu của một overflow page. Mọi overflow page vì thế đầy kín.

Ở nhánh cuối, phần dư $s$ quá lớn để giữ lại trong cell. Cell chỉ giữ `minLocal` byte, và overflow page cuối không đầy (mục 8.4).

### 8.3. Kiểm chứng bằng hexdump

Row có cột text 5000 ký tự, page 4096:

```bash
sqlite3 large.db "PRAGMA page_size=4096; CREATE TABLE t(a INTEGER, b TEXT); INSERT INTO t VALUES(1, hex(randomblob(2500)));"
sqlite3 large.db "PRAGMA page_count;"
# -> 3
xxd -s 4096 -l 10 large.db
# -> 0d00 0000 010c 6900 0c69
xxd -s 7273 -l 7 large.db   # head of the cell, at page offset 3177
# -> a70c 0104 09ce 1d
```

Con trỏ cell là `0x0c69`, tức 3177, nên cell dài $4096 - 3177 = 919$ byte. Đầu cell là varint `a7 0c`, bằng 5004 (mục 7), rồi rowid `01`. Record header `04 09 ce 1d` gồm serial type 9 cho số 1 và serial type 10013 cho text $(10013 - 13)/2 = 5000$ byte. Payload 5004 byte rơi vào nhánh giữa:

$$
\begin{aligned}
n &= 5004 \\
s &= 489 + (5004 - 489) \bmod 4092 = 489 + 423 = 912 \\
\texttt{overflow} &= 5004 - 912 = 4092 = U - 4
\end{aligned}
$$

Đúng một overflow page, đầy kín. Cell 919 byte khớp từng phần:

$$919 = \underbrace{2}_{\texttt{varint}(n)} + \underbrace{1}_{\texttt{varint(rowid)}} + \underbrace{912}_{\texttt{local}} + \underbrace{4}_{\texttt{ovfl ptr}}$$

Bốn byte cuối của cell trỏ tới page 3, và bốn byte đầu của page 3 bằng 0, tức chuỗi kết thúc ở đó:

```bash
xxd -s 8188 -l 4 large.db   # last 4 bytes of the cell
# -> 0000 0003
xxd -s 8192 -l 4 large.db   # first 4 bytes of page 3
# -> 0000 0000
```

Hình dưới ghép các phần trên thành một chuỗi:

<p align="center">
  <img src="images/overflow_chain.svg" alt="Cell trong page 2 giữ 912 byte payload và con trỏ tới page 3. Page 3 là overflow page chứa 4092 byte còn lại">
</p>

Mọi dump ở mục 3, 4, 5 và mục này chạy lại được bằng [`script/dump_layout.sh`](script/dump_layout.sh).

### 8.4. Cái giá của overflow

Mỗi overflow page là thêm một lần đọc page, và 4 byte đầu của nó dành cho con trỏ. Bảng dưới đo bằng [`script/measure_overflow.sh`](script/measure_overflow.sh): 1000 row, page 4096, cùng dữ liệu cho bảng có rowid và bảng `WITHOUT ROWID`.

<div align="center">

| Row (byte) | Kiểu bảng | Page lá | Page nhánh | Overflow page | Dung lượng (byte) | Overflow page đầy |
|---:|:---|---:|---:|---:|---:|---:|
| 1600 | rowid | 500 | 1 | 0 | 2052096 | - |
| 1600 | `WITHOUT ROWID` | 125 | 19 | 1000 | 4685824 | 27.4% |
| 3000 | rowid | 1000 | 3 | 0 | 4108288 | - |
| 3000 | `WITHOUT ROWID` | 125 | 19 | 1000 | 4685824 | 61.5% |

</div>

Ba điều đọc được từ bảng:

- Với row 1.6 KB, bảng `WITHOUT ROWID` lớn gấp 2.3 lần. Mỗi row có một overflow page riêng, và mỗi lần đọc một row phải chạm thêm page đó.
- Cả hai cỡ row đều rơi vào nhánh cuối của công thức ở mục 8.2. Cell chỉ giữ 489 byte, nên overflow page chỉ đầy 27.4% và 61.5%.
- Bảng có rowid không có overflow page nào. Đổi lại, row 3000 byte chiếm trọn một page lá, vì hai row như vậy không vừa một page 4096.

## 9. Quản lý chỗ trống trong page

Xoá cell để lại lỗ trống trong vùng nội dung. SQLite theo dõi chúng bằng hai cơ chế ([`btreeInt.h`, dòng 152-163](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h#L152-L163)):

<div align="center">

| Cơ chế | Kích thước | Cách theo dõi |
|:---|:---|:---|
| Freeblock | Từ 4 byte | Danh sách liên kết theo offset tăng dần, đầu danh sách ở page header offset 1 |
| Fragment | Tới 3 byte | Chỉ cộng tổng số byte vào page header offset 7 |

</div>

Mỗi freeblock tự mô tả bằng 4 byte: 2 byte offset của freeblock kế tiếp và 2 byte kích thước. Lỗ dưới 4 byte không đủ chỗ cho chính metadata đó, nên thành fragment.

Khi cần chèn cell mà không freeblock nào đủ lớn và khoảng trống ở giữa cũng không đủ, SQLite gọi `defragmentPage()` ([`btree.c`, dòng 1878-1888](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c#L1878-L1888)). Hàm này dồn mọi cell về cuối page để gom chỗ trống thành một khối.

## 10. Bốn loại page

<div align="center">

| Loại | Vai trò |
|:---|:---|
| B-tree page | Chứa cell. Chia tiếp thành bốn kiểu qua byte flags ở mục 4 |
| Overflow page | 4 byte con trỏ tới page kế tiếp, phần còn lại là dữ liệu |
| Freelist page | Page đã giải phóng, chờ tái sử dụng. Gồm trunk page chứa danh sách và leaf page |
| Pointer-map page | Chỉ có khi bật `auto_vacuum` hoặc `incremental_vacuum`. Map ngược từ page về page cha để dời page khi thu gọn file |

</div>

Freelist giải thích một hành vi hay gây ngạc nhiên: `DELETE` không làm file nhỏ đi. Page trống chỉ chuyển vào freelist để dùng lại. Đo trên 1000 row 3000 byte:

```bash
sqlite3 vac.db "CREATE TABLE t(v BLOB); WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1000) INSERT INTO t SELECT randomblob(3000) FROM n;"
sqlite3 vac.db "DELETE FROM t;"
sqlite3 vac.db "VACUUM;"
# after each step: stat -c %s vac.db; sqlite3 vac.db "PRAGMA freelist_count;"
```

<div align="center">

| Bước | Kích thước file (byte) | `freelist_count` |
|:---|---:|---:|
| Sau `INSERT` | 4112384 | 0 |
| Sau `DELETE FROM t` | 4112384 | 1002 |
| Sau `VACUUM` | 8192 | 0 |

</div>

> Muốn trả dung lượng cho hệ điều hành thì phải chạy [`VACUUM`](https://www.sqlite.org/lang_vacuum.html). `VACUUM` chép toàn bộ database sang file tạm rồi ghi đè file gốc, nên cần chỗ trống trên đĩa tới gấp đôi kích thước file.

## 11. So sánh với DBMS khác

<div align="center">

| Khái niệm | Có ở DBMS khác | Ghi chú |
|:---|:---:|:---|
| File là mảng page cùng kích thước | Có | Mọi DBMS lưu trên đĩa |
| Slotted page | Có | Postgres có mảng line pointer ở đầu page |
| Overflow cho giá trị lớn | Có | Postgres gọi là TOAST, InnoDB gọi là off-page |
| Dữ liệu bảng nằm trong B-tree | Một phần | InnoDB cũng vậy. Postgres để bảng trong heap file, index nằm riêng |
| Kiểu gắn với giá trị | Không | Postgres và InnoDB gắn kiểu với cột |
| Varint cho số nguyên | Không | Postgres và InnoDB lưu `INT` với kích thước cố định |
| Row không mang thông tin transaction | Không | Postgres có `t_xmin`, `t_xmax` trong mỗi tuple. InnoDB có `DB_TRX_ID` và `DB_ROLL_PTR` |

</div>

Dòng cuối là khác biệt lớn nhất, và nó quay lại ở tầng concurrency ([concurrency.md](../concurrency/concurrency.md)).

> Row của SQLite **không có chỗ chứa nhiều phiên bản**, nên SQLite không có MVCC ở mức row như Postgres hay InnoDB. Hai transaction không thể cùng ghi, kể cả khi sửa hai row khác nhau, nên SQLite chỉ cho một writer tại một thời điểm. [WAL mode](https://www.sqlite.org/wal.html) giữ phiên bản cũ ở mức page để reader không chặn writer, nhưng vẫn chỉ có một writer.

## 12. Ứng dụng trong MDD

**Bài toán.** MDD giữ một hash cache cho mỗi workflow. Khoá là digest SHA-256 của file, giá trị là kết quả scan cũ, để file đã quét không phải quét lại. Mỗi kết quả là JSON khoảng 1.6 KB, và cache lớn dần theo số file đã quét. Schema cũ để cả JSON trong bảng `hashes` khai `WITHOUT ROWID`, khoá là digest.

Ở page 4096, cap của bảng đó là 1002 byte (mục 8.1). Mỗi kết quả 1.6 KB vì thế có một overflow page riêng, đúng tình huống đo ở mục 8.4: file phình to, và mỗi lần tra trúng phải đọc thêm một page.

**Cách làm.** Tách payload khỏi khoá ([`database.cpp`, dòng 3743-3748](code/mdd/database.cpp#L3743-L3748)):

- `hash_values` là bảng có rowid, giữ JSON. Cap của node lá là 4061 byte ở page 4096, nên kết quả 1.6 KB không tràn.
- `hashes` vẫn là `WITHOUT ROWID`, nhưng chỉ còn digest 32 byte, `value_id` và timestamp ([`database.cpp`, dòng 3763-3764](code/mdd/database.cpp#L3763-L3764)). Row còn khoảng 48 byte, nhỏ hơn nhiều so với cap 1002 byte, nên không tràn.

Cái giá là tra một digest tốn hai lần tìm: digest ra `value_id` trong `hashes`, rồi `value_id` ra JSON qua rowid của `hash_values` ([`database.cpp`, dòng 4001-4004](code/mdd/database.cpp#L4001-L4004)). Cả hai lần đều không chạm overflow page.

MDD dùng page 16384 byte ([`database.h`, dòng 513](code/mdd/database.h#L513)). `PRAGMA page_size` được đặt ngay sau khi mở file, trước journal mode và trước bảng đầu tiên ([`database.cpp`, dòng 3821-3822](code/mdd/database.cpp#L3821-L3822)). Đặt muộn hơn thì giá trị không có hiệu lực (mục 2).

## 13. Sai lầm thường gặp

- **Đổi `PRAGMA page_size` trên file đã có dữ liệu.** Lệnh không báo lỗi, nhưng page size không đổi cho tới lần `VACUUM` kế tiếp ngoài WAL mode. Đọc lại bằng `PRAGMA page_size` sau khi đặt (mục 2).
- **Dùng `WITHOUT ROWID` cho bảng có row vài trăm byte trở lên.** Cap của index B-tree chỉ khoảng một phần tư page. Row 1.6 KB ở page 4096 làm file lớn gấp 2.3 lần và thêm một lần đọc page cho mỗi row (mục 8.4).
- **Tưởng cột `INTEGER` chỉ chứa số nguyên.** Bảng không khai `STRICT` nhận `'abc'` vào cột `INTEGER` và lưu thành text (mục 6).
- **Ước lượng dung lượng bằng kích thước khai báo của cột.** Số 0 và 1 tốn 0 byte, số nhỏ tốn 1 byte, `NULL` tốn 0 byte (mục 6). Muốn biết dung lượng thật thì đo bằng bảng ảo `dbstat`, như `script/measure_overflow.sh`.
- **Tưởng `DELETE` làm file nhỏ lại.** Page trống chỉ vào freelist. Phải `VACUUM` mới trả dung lượng cho hệ điều hành (mục 10).

## 14. Tóm tắt nhanh (cheat sheet)

- **File** là mảng page cùng kích thước, luỹ thừa 2 từ 512 tới 65536 byte, mặc định 4096. Page đánh số từ 1.
- **Page size** chốt lúc tạo file. Đổi sau đó phải chạy `VACUUM` ngoài WAL mode.
- **File header** chiếm 100 byte đầu của page 1. Mọi số nguyên nhiều byte là big-endian.
- **Slotted page**: con trỏ cell mọc xuống, nội dung mọc lên, chỗ trống ở giữa. Con trỏ có thứ tự theo khoá, nội dung thì không.
- **Flags** của page: 13 table lá, 5 table nhánh, 10 index lá, 2 index nhánh.
- **Record** gồm header mã kiểu và body giá trị. Kiểu gắn với giá trị. Số 0, 1 và `NULL` tốn 0 byte.
- **Varint** dài 1 tới 9 byte, 7 bit dữ liệu mỗi byte.
- **Ngưỡng overflow ở page 4096**: 4061 byte cho node lá của table, 1002 byte cho index và `WITHOUT ROWID`.
- **Overflow page** mang 4 byte con trỏ và $U - 4$ byte dữ liệu. Mọi page trừ page cuối của chuỗi đều đầy.
- **`WITHOUT ROWID`** chỉ hợp với row nhỏ. Row 1.6 KB làm file lớn gấp 2.3 lần ở page 4096.
- **`DELETE`** không thu nhỏ file. Page trống vào freelist, `VACUUM` mới trả dung lượng.
- **Row không mang thông tin transaction**, nên SQLite không có MVCC ở mức row và chỉ có một writer tại một thời điểm.

## 15. Nguồn tham khảo

- SQLite - [*Database File Format*](https://www.sqlite.org/fileformat2.html) - đặc tả chính thức của file header, page, cell, record và freelist.
- SQLite - [`btreeInt.h`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btreeInt.h), bản 3.53.4 - header comment mô tả toàn bộ format B-tree.
- SQLite - [`btree.c`](https://github.com/sqlite/sqlite/blob/version-3.53.4/src/btree.c), bản 3.53.4 - ngưỡng overflow, `btreePayloadToLocal`, `defragmentPage`.
- SQLite - [*Datatypes In SQLite*](https://www.sqlite.org/datatype3.html) và [*STRICT Tables*](https://www.sqlite.org/stricttables.html) - dynamic typing và cách bật kiểm kiểu.
- SQLite - [*Clustered Indexes and the WITHOUT ROWID Optimization*](https://www.sqlite.org/withoutrowid.html) - khi nào nên dùng `WITHOUT ROWID`.
- SQLite - [*Pragma statements*](https://www.sqlite.org/pragma.html) và [*VACUUM*](https://www.sqlite.org/lang_vacuum.html) - `page_size`, `freelist_count`, thu gọn file.
- SQLite - [*Write-Ahead Logging*](https://www.sqlite.org/wal.html) - reader không chặn writer, nhưng chỉ có một writer.
- Bayer, McCreight - [*Organization and maintenance of large ordered indexes*](https://doi.org/10.1007/BF00288683), Acta Informatica (1972). Bài báo gốc về B-tree.
- PostgreSQL - [*Database Page Layout*](https://www.postgresql.org/docs/current/storage-page-layout.html) và [*TOAST*](https://www.postgresql.org/docs/current/storage-toast.html) - slotted page, `t_xmin`, `t_xmax`, lưu giá trị lớn.
- MySQL - [*InnoDB Multi-Versioning*](https://dev.mysql.com/doc/refman/8.4/en/innodb-multi-versioning.html) và [*InnoDB Row Formats*](https://dev.mysql.com/doc/refman/8.4/en/innodb-row-format.html) - `DB_TRX_ID`, `DB_ROLL_PTR`, lưu off-page.
- MDD, submodule `mdd-drive-backend` commit `870dd727`: `database/database.h`, `database/database.cpp`. Bản chép nguyên văn, cả file và đúng từng byte, nằm trong [`code/mdd/`](code/mdd/).
