# NTFS (New Technology File System)

> Đọc sau [filesystem.md](filesystem.md). Note này liên tục đối chiếu NTFS với mô hình inode/ext4 đã học để bạn thấy "cùng một bài toán, hai cách giải".

## 1. Ý chính cần nắm

**NTFS (New Technology File System)** là filesystem mặc định của Windows hiện đại. Nó giải cùng bài toán như mọi filesystem (tổ chức byte thô thành file, thư mục, metadata), nhưng bằng một triết lý thiết kế riêng:

> Trong NTFS, **mọi thứ đều là file, và mọi file đều là một tập hợp các attribute**. Ngay cả bảng quản lý của filesystem cũng được lưu dưới dạng file.

Trái tim của NTFS là **MFT (Master File Table)** — một bảng mà **mỗi file/thư mục tương ứng với ít nhất một bản ghi (record)**. MFT record của NTFS đóng vai trò tương đương **inode** bên Unix.

Hai điểm khác biệt tư duy lớn nhất so với ext4:

- Bên ext4: inode là cấu trúc cố định gồm các trường định sẵn (quyền, size, con trỏ...). Bên NTFS: file record là **một danh sách các attribute** linh hoạt; tên file, dữ liệu, quyền... đều là attribute.
- Bên ext4: dữ liệu file luôn nằm ở data block riêng. Bên NTFS: nếu file **đủ nhỏ**, toàn bộ nội dung nằm **luôn trong MFT record** (resident), không tốn cluster nào.

```text
ext4:   inode (cố định) ──> data block riêng
NTFS:   MFT record (1 KB) = [attribute][attribute][$DATA...]
            └─ file nhỏ: $DATA nằm luôn trong đây
            └─ file lớn: $DATA trỏ ra cluster ngoài
```

## 2. NTFS so với FAT

Windows từng dùng **FAT/FAT32** — đơn giản, tương thích rộng, nhưng thiếu phân quyền, journaling, và bị giới hạn file tối đa 4 GB. NTFS ra đời (từ Windows NT) để khắc phục, thêm:

- Phân quyền chi tiết (ACL).
- Journaling để phục hồi sau sự cố.
- Hỗ trợ volume và file rất lớn.
- Nén, mã hóa, hạn ngạch đĩa, nhiều tính năng nâng cao.

Theo Microsoft, NTFS là "default file system for modern Windows" với "security descriptors, encryption, disk quotas, and support for rich metadata".

## 3. Cluster

Giống khái niệm **block** bên Linux, NTFS gọi đơn vị cấp phát nhỏ nhất là **cluster** (gom từ nhiều sector).

- Cluster mặc định: **4 KB**.
- Cluster size quyết định dung lượng volume tối đa (xem mục 11).

Một file dù 1 byte vẫn chiếm tối thiểu một cluster — internal fragmentation y như bên ext4. (Trừ trường hợp file siêu nhỏ resident trong MFT, xem mục 6.)

## 4. MFT (Master File Table)

Theo Microsoft: NTFS chứa một file tên là MFT, "**có ít nhất một entry trong MFT cho mỗi file trên volume, kể cả chính MFT**". Mọi thông tin về file — size, thời gian, quyền, và cả nội dung — đều được lưu **trong MFT entry, hoặc trong vùng ngoài MFT mà MFT entry mô tả**.

Đặc điểm:

- Mỗi **file record (MFT entry)** mặc định lớn **1 KB (1024 byte)**.
- File được tạo thêm → MFT lớn dần. File bị xóa → entry đánh dấu trống và tái sử dụng, nhưng kích thước MFT không tự co lại.
- NTFS dành riêng một vùng đĩa gọi là **MFT zone** để MFT lớn lên mà vẫn liền mạch, ít phân mảnh.

```text
MFT
├── record 0  : $MFT       (chính bảng MFT cũng là 1 file!)
├── record 1  : $MFTMirr
├── ...        (record 0-15 dành cho metadata hệ thống)
├── record 24 : a.txt      <- file người dùng bắt đầu từ đây
├── record 25 : notes.md
└── ...
```

Đối chiếu thẳng: **1 MFT record ≈ 1 inode**. Cũng chứa metadata + cách tìm dữ liệu. Khác ở chỗ MFT record là tập attribute, và bản thân MFT là một file (`$MFT`).

## 5. Attribute

NTFS coi mỗi file là **một tập các attribute**. Một file record là phần header + một dãy attribute nối tiếp. Các attribute quan trọng:

| Attribute | Type ID | Vai trò |
|---|---|---|
| **$STANDARD_INFORMATION** | 0x10 | Metadata cơ bản: thời gian (tạo/sửa/truy cập), quyền cơ bản, cờ. Luôn resident. |
| **$FILE_NAME** | 0x30 | Tên file (Unicode) + tham chiếu thư mục cha + bộ thời gian. Có thể có nhiều (vd tên dài + tên 8.3). |
| **$DATA** | 0x80 | **Nội dung thật của file.** Có thể resident hoặc non-resident. |
| **$INDEX_ROOT / $INDEX_ALLOCATION** | 0x90/0xA0 | Dùng cho thư mục: chỉ mục các file con (B-tree). |
| **$ATTRIBUTE_LIST** | 0x20 | Khi attribute nhiều quá 1 record, cái này trỏ tới các record phụ. |

Điểm thú vị để đối chiếu với ext4:

- Bên ext4, **tên file nằm ở directory entry**, tách hẳn khỏi inode. Bên NTFS, tên file là attribute **`$FILE_NAME` nằm ngay trong file record**. Nhưng để tìm file trong thư mục, NTFS vẫn dùng index riêng (`$INDEX_*`) — vai trò giống directory entry.
- Bên ext4, nội dung luôn ở data block. Bên NTFS, nội dung là attribute `$DATA` và có thể nằm luôn trong record.

## 6. Resident vs non-resident

Cơ chế resident/non-resident là ý tưởng hay nhất của NTFS. Đây là chỗ NTFS khác inode rõ nhất, và rất đáng nhớ.

Một attribute (đặc biệt là `$DATA`) có hai trạng thái:

### Resident

Nếu nội dung **đủ nhỏ để nhét vừa trong file record 1 KB** (thực tế khoảng dưới ~700 byte sau khi trừ các attribute khác), thì `$DATA` chứa **luôn nội dung file ngay trong MFT**.

```text
MFT record của file nhỏ "hello.txt" (nội dung 20 byte):
[$STANDARD_INFORMATION][$FILE_NAME][$DATA = "Xin chao NTFS..." ]
                                              ▲
                                  nội dung file NẰM LUÔN ở đây
```

→ File siêu nhỏ **không tốn cluster nào cả**, và đọc nó chỉ cần đọc đúng MFT record — cực nhanh. Bên ext4 không làm được điều này (file 1 byte vẫn chiếm trọn 1 block riêng).

### Non-resident

Nếu nội dung quá lớn, `$DATA` không chứa dữ liệu nữa mà chứa **danh sách vị trí các cluster** ngoài MFT đang giữ dữ liệu — gọi là **data runs / runlist**.

```text
MFT record của file lớn "video.mp4":
[$STANDARD_INFORMATION][$FILE_NAME][$DATA = data runs -> cluster ngoài]
                                              │
                                              ▼
            cluster 48..52, cluster 80..81, ...  (nội dung thật)
```

So sánh: ý "resident → non-resident khi vượt ngưỡng" của NTFS tương tự ý "direct pointer → indirect pointer khi file lớn" của ext2/4: **tối ưu cho file nhỏ, vẫn xử lý được file lớn**.

## 7. Data runs

Data run là họ hàng của extent bên ext4. Khi `$DATA` non-resident, NTFS không lưu con-trỏ-từng-cluster (tốn kém) mà lưu **data run**: mỗi run mô tả "bắt đầu từ cluster X, lấy liền N cluster".

```text
File chiếm cluster 48,49,50,51,52 rồi 80,81:
run 1: start = 48, length = 5
run 2: start = 80, length = 2
```

Đây **chính là ý tưởng extent** của ext4 (mục 7.1 trong [inode.md](inode/inode.md)): mô tả gọn một dãy cluster liền kề thay vì liệt kê từng cái. NTFS dùng cách này ngay từ đầu cho attribute non-resident.

## 8. Các metadata file

NTFS lưu chính bộ máy quản lý của nó dưới dạng **file ẩn**, nằm ở **16 record đầu tiên** của MFT (record 0–15 được dành riêng; thực tế khoảng 24 record đầu reserved):

| Record | Tên file | Vai trò |
|---|---|---|
| 0 | **$MFT** | Bản thân bảng MFT |
| 1 | **$MFTMirr** | Bản sao dự phòng vài record đầu của MFT (cứu hộ khi $MFT hỏng) |
| 2 | **$LogFile** | Nhật ký giao dịch để phục hồi (journaling) |
| 3 | **$Volume** | Thông tin volume: nhãn, phiên bản NTFS |
| 4 | **$AttrDef** | Định nghĩa các loại attribute |
| 5 | **. (root)** | Thư mục gốc của volume |
| 6 | **$Bitmap** | Bitmap cấp phát cluster (cluster nào trống/đã dùng) |
| 7 | **$Boot** | Boot sector |
| 8 | **$BadClus** | Danh sách cluster hỏng |
| 9 | **$Secure** | Kho security descriptor (ACL dùng chung) |
| 10 | **$UpCase** | Bảng chuyển chữ hoa (so tên không phân biệt hoa/thường) |
| 11 | **$Extend** | Thư mục chứa phần mở rộng: $Quota, $ObjId, $Reparse, $UsnJrnl |

Ý cần nhớ: NTFS "tự mô tả chính mình" — `$Bitmap` ở đây giống block bitmap bên ext4, `$LogFile` giống journal, `$Volume` giống superblock. Cùng khái niệm, chỉ là NTFS gói tất cả thành file.

## 9. Journaling với $LogFile

Theo Microsoft, NTFS "maintains a transaction-based log file and checkpoint information"; sau sự cố, NTFS "uses this log to automatically restore file system consistency during the next startup".

Cơ chế giống journaling đã học (mục 8 trong [filesystem.md](filesystem.md)):

```text
1. Ghi ý định vào $LogFile trước.
2. Áp dụng thay đổi metadata thật.
3. Nếu mất điện giữa chừng -> khởi động lại đọc $LogFile, replay hoặc rollback
   -> filesystem trở về trạng thái nhất quán.
```

Lưu ý: journaling của NTFS chủ yếu bảo vệ **metadata** (cấu trúc filesystem), không đảm bảo nội dung file luôn nguyên vẹn. NTFS còn có **self-healing** (tự sửa lỗi nhỏ ở chế độ nền) và `chkdsk` để sửa lỗi lớn.

## 10. Các tính năng đặc trưng của NTFS

### ACL (Access Control List)

Mỗi file/thư mục gắn một **security descriptor**: ai được đọc/ghi/sửa, ở mức từng user/group. Chi tiết hơn nhiều so với mô hình owner/group/other rwx của Unix. Các descriptor dùng chung được gom ở `$Secure`.

### Alternate Data Streams (ADS)

Vì nội dung là attribute `$DATA`, một file NTFS có thể có **nhiều stream dữ liệu**: một stream chính (không tên) và các stream phụ có tên.

```text
file.txt              -> stream chính
file.txt:hidden       -> stream phụ tên "hidden" (cùng 1 file!)
```

Windows dùng ADS cho **Zone.Identifier** (mark-of-the-web — đánh dấu file tải từ Internet). ADS cũng hay bị lạm dụng để giấu dữ liệu, nên đáng để ý về mặt bảo mật/forensics. Bên ext4 không có khái niệm này.

### Nén và mã hóa

- **Compression**: nén trong suốt ở mức từng file/thư mục (lệnh `compact`).
- **EFS (Encrypting File System)**: mã hóa ở mức file, gắn với chứng chỉ của user.
- **BitLocker**: mã hóa cả volume (mức dưới NTFS), thường dùng TPM. Microsoft nhấn mạnh NTFS "works seamlessly with BitLocker".

### Hard link, symlink, junction

- **Hard link**: nhiều tên cùng trỏ một file (giống Unix) — nhiều `$FILE_NAME` / nhiều entry index trỏ về một MFT record.
- **Symbolic link**: link mềm tới file hoặc thư mục.
- **Junction point**: link tới thư mục (kiểu reparse point), thường dùng thay symlink thư mục.

→ Tạo bằng lệnh `mklink`.

### Sparse file

File "thưa": vùng toàn số 0 không tốn cluster thật, chỉ ghi nhận "đoạn này rỗng". Hữu ích cho file lớn nhưng ít dữ liệu thật.

### Disk quota & USN Journal

- **Disk quota**: giới hạn dung lượng theo từng user.
- **USN Journal** (`$UsnJrnl`): nhật ký ghi lại **mọi thay đổi** trên file/thư mục. Khác $LogFile (phục hồi sau crash), USN Journal cho ứng dụng (backup, indexing, antivirus) biết "có gì thay đổi từ lần trước".

## 11. Giới hạn dung lượng

Dung lượng tối đa phụ thuộc cluster size và số cluster tối đa NTFS hỗ trợ (tới 2³² − 1 cluster). Windows Server 2019+ / Windows 10 1709+ hỗ trợ volume tới **8 PB**.

| Cluster size | Volume & file lớn nhất |
|---|---|
| 4 KB (mặc định) | 16 TB |
| 64 KB | 256 TB |
| 2048 KB (tối đa) | 8 PB |

Ngoài ra:
- Tên file: hỗ trợ tên dài Unicode, kèm alias 8.3 để tương thích ngược.
- Đường dẫn: API Unicode cho phép đường dẫn mở rộng tới ~32.767 ký tự (vượt giới hạn MAX_PATH 260 ký tự cũ).

## 12. So sánh NTFS với ext4

Bảng này gói lại toàn bộ các phép đối chiếu ở trên:

| Khái niệm | ext4 (Linux) | NTFS (Windows) |
|---|---|---|
| "Danh tính" của file | inode (cấu trúc cố định) | MFT record (tập attribute, 1 KB) |
| Nơi lưu tên file | directory entry (tách khỏi inode) | attribute $FILE_NAME (trong record) + index thư mục |
| Nội dung file nhỏ | luôn ở data block riêng | có thể resident — nằm luôn trong MFT |
| Mô tả vị trí dữ liệu lớn | extent / con trỏ trực tiếp & gián tiếp | data runs (runlist) |
| Bitmap cấp phát | block/inode bitmap | $Bitmap |
| Journaling | journal (vd JBD2) | $LogFile |
| Thông tin toàn FS | superblock | $Volume + boot |
| Phân quyền | owner/group/other rwx | ACL chi tiết ($Secure) |
| Nhiều stream / file | không | Alternate Data Streams |
| Đơn vị cấp phát | block | cluster |

Điểm rút ra: hai filesystem giải **cùng những bài toán** (đặt tên, cấp phát, metadata, phục hồi), chỉ khác cách đóng gói. Hiểu một bên giúp đọc bên kia rất nhanh.

## 13. Một vài lệnh thực hành (Windows)

```powershell
# Thông tin NTFS của ổ C:
fsutil fsinfo ntfsinfo C:

# Xem alternate data streams của file
dir /r file.txt                       # cmd
Get-Item -Path file.txt -Stream *     # PowerShell

# Tạo link
mklink /H hardlink.txt file.txt       # hard link
mklink softlink.txt file.txt          # symbolic link
mklink /J junction C:\target          # junction (thư mục)

# Nén / mã hóa
compact /C file.txt                   # bật nén
cipher /E file.txt                    # mã hóa EFS

# Xem MFT / volume data
fsutil fsinfo statistics C:
```

## 14. Tóm tắt nhanh (cheat sheet)

- NTFS là filesystem mặc định của Windows; triết lý cốt lõi: **mọi thứ là file, mọi file là một tập attribute**.
- **MFT (Master File Table)** là trái tim: mỗi file có ít nhất một **file record 1 KB**, đóng vai trò như **inode**. Bản thân MFT cũng là file (`$MFT`).
- File là tập attribute: `$STANDARD_INFORMATION` (metadata), `$FILE_NAME` (tên), `$DATA` (nội dung), `$INDEX_*` (thư mục)...
- **Resident**: file nhỏ chứa nội dung luôn trong MFT (không tốn cluster). **Non-resident**: file lớn dùng **data runs** trỏ ra cluster ngoài — họ hàng với extent của ext4.
- NTFS tự mô tả mình bằng các metadata file ở 16 record đầu: `$LogFile` (journaling), `$Bitmap` (cấp phát), `$Volume`, `$Secure` (ACL)...
- Tính năng nổi bật: ACL, Alternate Data Streams, nén, EFS/BitLocker, hard/symlink/junction, sparse file, disk quota, USN Journal.
- Đối chiếu với ext4: cùng bài toán, khác cách đóng gói — inode↔MFT record, directory entry↔$FILE_NAME, extent↔data runs, journal↔$LogFile, superblock↔$Volume.

Một câu tóm gọn:

> Nếu ext4 tách file thành "inode + data block + directory entry" ở ba nơi, thì NTFS gói gần như tất cả vào một MFT record dạng danh sách attribute — file nhỏ thì nằm gọn ngay trong đó, file lớn thì record chỉ giữ data runs trỏ ra ngoài.

## Nguồn tham khảo

- [NTFS overview — Microsoft Learn](https://learn.microsoft.com/en-us/windows-server/storage/file-server/ntfs-overview)
- [Master File Table — Microsoft Learn](https://learn.microsoft.com/en-us/windows/win32/fileio/master-file-table)
- [Introduction to NTFS — UMass CompSci 365/590F Digital Forensics](https://people.cs.umass.edu/~liberato/courses/2017-spring-compsci365/lecture-notes/13-introduction-to-ntfs/)
- [NTFS Attributes — SANS DFIR](https://www.sans.org/blog/ntfs-attributes-part-one)
- [NTFS File Types — NTFS.com](http://ntfs.com/ntfs-files-types.htm)
