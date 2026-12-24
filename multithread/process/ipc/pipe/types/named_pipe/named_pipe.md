# Pipe có tên (named pipe)

> Note này đọc sau [pipe.md](../../pipe.md) và [anonymous_pipe.md](../anonymous_pipe/anonymous_pipe.md). Điều đáng ngạc nhiên nhất: cùng tên "named pipe" nhưng là hai thứ khác hẳn nhau. Trên Linux, đó là FIFO: một pipe thường có thêm đường dẫn để hai bên tìm nhau, và dữ liệu không bao giờ xuống đĩa. Trên Windows, đó là một kênh hai chiều, nhiều client, đi được qua mạng, gần với Unix domain socket hơn là với FIFO.
>
> Số đo trên Linux là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64). Phần Windows dựa trên tài liệu Microsoft và code thật của Chromium, không đo trên máy Linux. Chương trình đo nằm trong [`code/`](code/).

## 1. Ý chính cần nắm

**Pipe có tên** (named pipe) là pipe mà các process không họ hàng tìm thấy nhau bằng một cái tên. Linux và POSIX gọi nó là FIFO (first in, first out).

> Trên Linux, cái tên chỉ dùng lúc `open()`. Mở xong thì FIFO là một pipe thường, với đúng các tính chất ở [pipe.md](../../pipe.md).

Ba điều quan trọng nhất:

- **Là gì**: trên Linux, một file đặc biệt loại `p`, tạo bằng `mkfifo()`. Process nào có quyền thì `open()` nó để đọc hoặc ghi. Trên Windows, `CreateNamedPipeW()` tạo một pipe tên `\\.\pipe\<tên>`, và server chờ client nối vào.
- **Để làm gì**: nối các process không trao được fd hay handle cho nhau. Ví dụ: cho `adb push` một đường dẫn để đổ dữ liệu thẳng vào process giải nén (mục 4.1), chia slot chạy song song cho cả cây process của make (mục 4.2), hay nối Chrome với process chạy quyền admin (mục 5.2).
- **Vì sao phải hiểu kỹ**: `open()` một FIFO chặn tới khi có bên kia (mục 2.3). Bên đọc nhận EOF mỗi khi bên ghi cuối cùng rời đi, và vòng lặp đọc không xử lý chuyện này sẽ quay liên tục (mục 2.4). Trên Windows, tên pipe là mục tiêu tấn công quen thuộc (mục 3.3).

## 2. FIFO trên Linux

### 2.1. `mkfifo()`

`mkfifo(path, 0600)`, hoặc lệnh `mkfifo`, chỉ tạo một inode loại FIFO trong filesystem thật, như ext4 hay tmpfs, tại đường dẫn đó. Quyền của nó là `mode` trừ đi `umask`, và `open()` kiểm quyền như với file thường. Lúc này chưa có bộ đệm, chưa có đầu đọc hay đầu ghi nào.

Bộ đệm chỉ được tạo khi process đầu tiên `open()` FIFO, và bị bỏ khi process cuối cùng đóng nó, kèm cả dữ liệu chưa ai đọc ([`fifo_open()`](https://elixir.bootlin.com/linux/v6.8/source/fs/pipe.c#L1114)). So với `pipe()` ([anonymous_pipe.md](../anonymous_pipe/anonymous_pipe.md), mục 2.1):

<div align="center">

| Đặc điểm | `pipe()` | `mkfifo()` rồi `open()` |
|:---|:---|:---|
| Inode | Trong pipefs, không có tên | Trong filesystem thật, có đường dẫn |
| Bộ đệm | Tạo ngay lúc gọi | Tạo ở lần `open()` đầu tiên |
| Hai đầu | Tạo cùng lúc, trong một process | Mỗi bên tự `open()` đầu của mình |
| Khi mọi bên đã đóng | Pipe mất hẳn | Bộ đệm mất, file vẫn nằm lại |

</div>

Hai process tìm nhau qua đường dẫn, còn dữ liệu đi qua bộ đệm trong kernel:

<p align="center">
  <img src="images/fifo.svg" alt="Pipe có tên: hai process mở cùng một đường dẫn, dữ liệu nằm trong bộ đệm của kernel">
</p>

[`code/fifo_facts.cpp`](code/fifo_facts.cpp) đo các tính chất riêng của FIFO:

```bash
g++ -std=c++17 -O2 -Wall -Wextra code/fifo_facts.cpp -o /tmp/fifo_facts && /tmp/fifo_facts
# -> mkfifo: file type FIFO, mode 600
# -> open(O_RDONLY): returned after 300 ms, when the writer opened
# -> open(O_WRONLY | O_NONBLOCK) with no reader: -1 (No such device or address)
# -> open(O_RDONLY | O_NONBLOCK) with no writer: ok after 0 ms, read() = 0
# -> open(O_RDWR): ok after 0 ms
# -> wrote 65536 bytes, nobody read them yet: st_size of the FIFO file = 0
# -> last writer closed: poll() woke the reader 285527 times in 100 ms, read() = 0 each time
# -> reader holds its own write end: 1 wakeup in 100 ms (the data), no EOF after the writer left
# -> 4 bytes nobody read, then every process closed it: after reopening, read() = 0
# -> after every process closed it: FIFO file still exists
```

- **Dữ liệu không xuống đĩa.** Ghi 65536 byte mà chưa ai đọc, `st_size` của file FIFO vẫn là 0. Byte nằm trong bộ đệm của kernel, giống pipe ẩn danh.
- **Dữ liệu chưa đọc mất khi mọi bên đóng.** Ghi 4 byte, đóng hết, mở lại thì `read()` trả 0: bộ đệm cũ đã bị bỏ.
- **File còn lại sau khi mọi process đóng.** Process tạo FIFO phải tự `unlink()`. Process chết giữa chừng để lại file, nên lần chạy sau phải chịu được việc `mkfifo()` trả `EEXIST`.
- **Đặt FIFO trong thư mục riêng.** Dùng thư mục chỉ user đó ghi được, như thư mục tạo bằng `mkdtemp()` hay `$XDG_RUNTIME_DIR`. Tên đoán được trong `/tmp` cho process khác cơ hội tạo trước file đó và chen vào giữa.

### 2.2. Từ đường dẫn tới bộ đệm

Hai process không họ hàng gặp được nhau vì kernel giữ đúng một `struct inode` trong RAM cho mỗi file, dù có bao nhiêu process mở nó:

<p align="center">
  <img src="images/fifo_inode.svg" alt="Hai process mở cùng đường dẫn, mỗi bên có struct file riêng, cùng trỏ vào một struct inode trong RAM, và inode trỏ tới bộ đệm pipe">
</p>

1. **Inode lên RAM.** Lần đầu đường dẫn được dùng tới, ext4 đọc inode từ đĩa lên RAM. Thấy loại FIFO, ext4 gọi `init_special_inode()` để gắn bảng hàm của pipe vào inode, `i_fop = &pipefifo_fops` ([`fs/inode.c`, dòng 2307-2318](https://elixir.bootlin.com/linux/v6.8/source/fs/inode.c#L2307)). Từ đây, đọc ghi trên inode này không đi xuống ext4 nữa.
2. **Process đầu tiên mở.** `open()` gọi `fifo_open()` ([`fs/pipe.c`, dòng 1114](https://elixir.bootlin.com/linux/v6.8/source/fs/pipe.c#L1114)). Inode chưa có bộ đệm, nên hàm cấp một `pipe_inode_info` rồi gắn vào trường `i_pipe` của inode.
3. **Process sau mở.** Tra đường dẫn cũng ra đúng inode đó trong RAM. `fifo_open()` thấy `i_pipe` đã có thì dùng chung, chỉ tăng bộ đếm. Mỗi process có `struct file` riêng, nhưng cùng trỏ vào một bộ đệm.
4. **Process cuối cùng đóng.** `put_pipe_info()` gỡ `i_pipe` và giải phóng bộ đệm ([`fs/pipe.c`, dòng 717](https://elixir.bootlin.com/linux/v6.8/source/fs/pipe.c#L717)). Vì vậy dữ liệu chưa đọc mất khi mọi bên đã đóng (mục 2.1).

Pipe ẩn danh chỉ khác ở cách một process có được `struct file`. `pipe()` tạo luôn hai `struct file` mà không qua `fifo_open()` ([`create_pipe_files()`](https://elixir.bootlin.com/linux/v6.8/source/fs/pipe.c#L929)), và process con chỉ có chúng nhờ `fork()` chép bảng fd của cha (mục 2.2 của [anonymous_pipe.md](../anonymous_pipe/anonymous_pipe.md)). FIFO có tên, nên process nào có quyền cũng tự `open()` ra `struct file` của mình, và kernel kiểm quyền ở bước này như với file thường. Sau đó hai loại dùng chung bảng hàm `pipefifo_fops`, tức chung `pipe_read()`, `pipe_write()` và cùng một kiểu bộ đệm.

### 2.3. Mở FIFO

`open()` một FIFO chờ bên kia. Mở để đọc thì chờ tới khi có bên ghi, mở để ghi thì chờ tới khi có bên đọc. Chương trình đo mở để đọc, và `open()` trả về sau đúng 300 ms, lúc process ghi mở FIFO.

<div align="center">

| Cách mở | Chưa có bên kia thì sao |
|:---|:---|
| `O_RDONLY` | Chặn tới khi có bên ghi |
| `O_WRONLY` | Chặn tới khi có bên đọc |
| `O_RDONLY \| O_NONBLOCK` | Trả về ngay. `read()` trả 0 khi chưa có bên ghi |
| `O_WRONLY \| O_NONBLOCK` | Lỗi `ENXIO` |
| `O_RDWR` | Trả về ngay trên Linux. POSIX không định nghĩa trường hợp này |

</div>

Hai cách mở thường dùng trong thực tế:

- **Daemon đọc** mở bằng `O_RDONLY | O_NONBLOCK` để không bị treo lúc khởi động khi chưa có client nào.
- **Client ghi** mở bằng `O_WRONLY | O_NONBLOCK`. `ENXIO` khi đó có nghĩa là daemon chưa chạy, nên client báo lỗi ngay thay vì treo.

### 2.4. EOF khi bên ghi cuối cùng rời đi

Khi bên ghi cuối cùng đóng FIFO, bên đọc nhận EOF. Daemon đọc FIFO thường chờ bằng `poll()`. Sau EOF, `poll()` báo sẵn sàng liên tục và `read()` trả 0 mỗi lần. Chương trình đo đếm được 245898 tới 285527 lần thức dậy trong 100 ms qua bốn lần chạy, tức daemon đốt trọn một CPU.

Có hai cách sửa:

- **Bên đọc tự giữ một đầu ghi.** Sau khi mở để đọc, daemon mở thêm FIFO để ghi, hoặc mở bằng `O_RDWR`. Vẫn còn một đầu ghi nên bên đọc không bao giờ thấy EOF, dù các client đến rồi đi. Đo được: chỉ một lần thức dậy trong 100 ms, đúng lúc có dữ liệu. Đổi lại, daemon không còn biết lúc nào mọi client đã rời đi.
- **Đóng rồi mở lại khi gặp EOF.** `open()` ở chế độ chặn sẽ chờ client kế tiếp. Cách này đơn giản nhưng có một khoảng hở: lúc daemon vừa đóng mà chưa mở lại, client mở bằng `O_NONBLOCK` nhận `ENXIO` như thể daemon chưa chạy.

### 2.5. Nhiều bên ghi và nhiều bên đọc

- **Nhiều bên ghi** dùng chung một bộ đệm. Mỗi lần `write()` tối đa 4096 byte (`PIPE_BUF`) thì không bị xen, nên mẫu thường gặp là mỗi bản ghi một lần `write()`, không quá 4096 byte. Ghi lớn hơn thì dữ liệu của các bên xen nhau (mục 4 của [pipe.md](../../pipe.md)).
- **Nhiều bên đọc** không nhận cùng một dữ liệu. Mỗi byte chỉ tới một bên, bên nào đọc trước thì lấy. FIFO không phát cho nhiều bên. Cần phát cho nhiều bên thì dùng socket, mỗi client một kết nối.
- **Bên đọc rời đi** thì bên ghi nhận `SIGPIPE` hoặc `EPIPE` ở lần ghi kế tiếp, như pipe ẩn danh.

## 3. Named pipe trên Windows

### 3.1. `CreateNamedPipeW()` và `ConnectNamedPipe()`

Mỗi lần gọi `CreateNamedPipeW()` tạo thêm một instance của pipe có tên đó, và trả về handle phía server. Mỗi instance là kênh riêng cho một client, có bộ đệm riêng. Tên nằm trong không gian tên `\\.\pipe\` của máy, không nằm trong filesystem trên đĩa.

Kernel chuyển mọi tên dạng `\\.\pipe\...` cho driver Named Pipe File System, nơi giữ các pipe theo tên trong RAM. `CreateFileW()` của client tìm pipe theo tên, kiểm security descriptor của pipe, rồi nối client vào một instance đang chờ. Hai bên có handle riêng tới cùng một instance, với bộ đệm cấp từ nonpaged pool của kernel ([`CreateNamedPipeW`](https://learn.microsoft.com/en-us/windows/win32/api/namedpipeapi/nf-namedpipeapi-createnamedpipew)).

```cpp
HANDLE pipe = CreateNamedPipeW(L"\\\\.\\pipe\\demo",
    PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
    PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
    PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, &security_attributes);
ConnectNamedPipe(pipe, nullptr);  // blocks until a client calls CreateFileW on the name
```

Server và client đi qua các bước sau:

<div align="center">

| Bước | Server | Client |
|:---|:---|:---|
| 1 | `CreateNamedPipeW()` tạo một instance | |
| 2 | `ConnectNamedPipe()` chờ client | `CreateFileW()` mở pipe theo tên. Mọi instance đang bận thì nhận `ERROR_PIPE_BUSY` và chờ bằng `WaitNamedPipeW()` |
| 3 | `ReadFile()`, `WriteFile()` | `ReadFile()`, `WriteFile()` |
| 4 | `DisconnectNamedPipe()` để dùng lại instance cho client khác | `CloseHandle()` |

</div>

Client có thể nối vào ngay sau `CreateNamedPipeW()`, trước cả khi server gọi `ConnectNamedPipe()`. Khi đó `ConnectNamedPipe()` trả `FALSE` với `ERROR_PIPE_CONNECTED`, nhưng kết nối vẫn tốt. Server muốn phục vụ nhiều client cùng lúc thì gọi `CreateNamedPipeW()` cùng tên nhiều lần, mỗi instance cho một client.

### 3.2. So sánh với FIFO

Named pipe của Windows làm được nhiều hơn FIFO trên Linux:

<div align="center">

| Đặc điểm | FIFO trên Linux | Named pipe trên Windows |
|:---|:---|:---|
| Tên | Đường dẫn trong filesystem | `\\.\pipe\<tên>`, một không gian tên riêng |
| Chiều | Một chiều | Một chiều hoặc hai chiều (`PIPE_ACCESS_DUPLEX`) |
| Nhiều client | Mọi bên ghi dùng chung một bộ đệm | Mỗi client một instance riêng |
| Ranh giới message | Không, trừ packet mode | Có, với `PIPE_TYPE_MESSAGE` |
| Qua mạng | Không | Có, qua SMB với tên `\\<máy>\pipe\<tên>` |
| Biết client là ai | Không | Có: `GetNamedPipeClientProcessId()`, `ImpersonateNamedPipeClient()` |
| Khi mọi bên đã đóng | File còn lại, phải `unlink()` | Pipe biến mất cùng handle cuối cùng |

</div>

### 3.3. Bảo mật

Tên pipe dùng chung cho cả máy, và server có quyền hành động thay client. Ba rủi ro đi kèm:

- **Chiếm tên trước** (name squatting). Process khác tạo pipe cùng tên trước server thật, và client nối nhầm vào nó. Server thật nên tạo instance đầu tiên với `FILE_FLAG_FIRST_PIPE_INSTANCE`: tên đã có người tạo thì `CreateNamedPipeW()` thất bại, thay vì âm thầm thành instance thứ hai.
- **Mạo danh client** (impersonation). Server gọi `ImpersonateNamedPipeClient()` để chạy với quyền của client. Một service quyền cao bị lừa nối vào pipe của kẻ tấn công sẽ cho kẻ đó quyền của service. Công cụ PrintSpoofer làm đúng như vậy với dịch vụ Print Spooler, vốn chạy với quyền SYSTEM ([bài viết của tác giả](https://itm4n.github.io/printspoofer-abusing-impersonate-privileges/)). Client nên mở pipe với `SECURITY_SQOS_PRESENT` kèm `SECURITY_IDENTIFICATION` hoặc `SECURITY_ANONYMOUS`, để server không mạo danh được.
- **Truy cập từ máy khác và quyền mặc định.** Khi dịch vụ Server của Windows đang chạy, mọi named pipe đều nhận được client qua mạng. Không đặt security descriptor thì Everyone và tài khoản anonymous có quyền đọc. Pipe chỉ dùng trong máy nên đặt `PIPE_REJECT_REMOTE_CLIENTS` và một DACL riêng.

## 4. Ứng dụng trên Linux

Trên Linux, các kênh chính của Chromium không cần FIFO: Mojo dùng [`socketpair()`](../../../socket/socket.md#24-socket-không-tên-và-autobind), còn Native Messaging dùng `pipe()` (mục 5.1). FIFO đáng dùng khi bên kia chỉ nhận một đường dẫn, hoặc khi các process không thừa hưởng được fd của nhau. Hai ứng dụng dưới đây rơi vào đúng hai trường hợp đó.

### 4.1. Đẩy file lên Android qua FIFO

**Bài toán.** Bộ test Android của Chromium chạy trên máy Android, thật hoặc giả lập. Trước mỗi lần chạy, các file thay đổi phải được đẩy lên máy, và `adb push` từng file thì chậm.

**Cách làm.** Thư viện `devil` của Chromium nén các file thành một archive zstd, rồi đẩy và giải nén cùng lúc qua một FIFO trên máy Android ([`device_utils.py`, dòng 2801-2834](https://chromium.googlesource.com/catapult/+/471aa8aec31a4de79a96b72815180bc9dc71c420/devil/devil/android/device_utils.py#2801)):

<p align="center">
  <img src="images/devil_push.svg" alt="devil đẩy archive vào một FIFO trên máy Android, devil_util đọc FIFO và giải nén cùng lúc">
</p>

1. Trên máy Android, `devil_util pipe <path>` tạo FIFO bằng `mkfifo(path, 0777)` ([`main.cc`, dòng 233-248](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/tools/android/devil_util/main.cc#233)).
2. Host chạy song song hai thread. Một thread `adb push` archive vào đường dẫn của FIFO, thread kia chạy `devil_util extract` trên máy với cùng đường dẫn.
3. `devil_util extract` mở đường dẫn như mở file thường, đọc từng đoạn, giải nén và bung file ngay khi dữ liệu tới ([`main.cc`, dòng 184-231](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/tools/android/devil_util/main.cc#184)).

`adb push` chỉ biết ghi vào một đường dẫn trên máy, không nối được vào stdin của một process. FIFO cho luồng dữ liệu đó một đường dẫn mà không tạo file nào trên bộ nhớ của máy, vì byte chỉ đi qua bộ đệm của kernel (mục 2.1). Truyền và giải nén chạy chồng lên nhau thay vì nối tiếp.

Ba chi tiết của lời giải đến từ tính chất của FIFO:

- **Hai bên phải chạy song song.** Mở FIFO để ghi thì chặn tới khi có bên đọc (mục 2.3). Push xong rồi mới extract thì `adb push` nằm chờ mãi ở bước mở file.
- **EOF báo dữ liệu thiếu.** Push hỏng giữa chừng thì bên ghi đóng FIFO, và `devil_util` gặp EOF trước khi archive kết thúc. Nó báo dữ liệu bị cắt cụt thay vì coi như đã xong ([`main.cc`, dòng 218-223](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/tools/android/devil_util/main.cc#218)).
- **Cần root và SELinux ở chế độ permissive.** Chế độ enforcing chặn cách dùng named pipe này, nên devil tạm chuyển SELinux sang permissive trong lúc đẩy. Không có root thì devil quay về đẩy từng file.

### 4.2. Chia slot chạy song song (GNU make jobserver)

**Bài toán.** `make -j8` chạy cả make con (recursive make) lẫn các tool tự chạy song song như ninja hay cargo. Mỗi process tự chạy 8 job thì cả cây thành vài chục job. Cần một bể slot chung cho mọi process trong cây, kể cả process không do make trực tiếp tạo ra.

**Cách làm.** Từ make 4.4, bể slot là một FIFO ([POSIX Jobserver](https://www.gnu.org/software/make/manual/html_node/POSIX-Jobserver.html)):

<p align="center">
  <img src="images/jobserver.svg" alt="Jobserver của GNU make: FIFO chứa token, job lấy một token để chạy và trả lại khi xong, job chết khi giữ token làm mất token">
</p>

1. `make -jN` tạo FIFO `$TMPDIR/GMfifo<pid>` quyền 0600 rồi ghi N-1 byte vào đó ([`posixos.c`](https://git.savannah.gnu.org/cgit/make.git/tree/src/posixos.c?h=4.4#n143), [`main.c`](https://git.savannah.gnu.org/cgit/make.git/tree/src/main.c?h=4.4.1#n2217)). Slot thứ N là của chính make.
2. Make ghi `--jobserver-auth=fifo:<path>` vào biến môi trường `MAKEFLAGS`, nên mọi process con, cháu đều thấy đường dẫn.
3. Muốn chạy thêm một job, process `read()` một byte. FIFO rỗng thì `read()` chặn, tức là chờ slot. Xong job thì `write()` trả đúng byte đó.

Kiểu cũ dùng pipe ẩn danh và ghi số fd vào `MAKEFLAGS` (`--jobserver-auth=R,W`). Cách đó vỡ khi một process ở giữa đóng mất fd, hoặc mở một file trùng đúng số fd ấy, vì make con sẽ tưởng file đó là jobserver ([commit](https://git.savannah.gnu.org/cgit/make.git/commit/?id=7ad2593b2d2bb5b9332f4444d8bf93ac6f958bc6)). Đường dẫn thì không phụ thuộc vào việc fd có được thừa hưởng hay không.

[`code/jobserver.cpp`](code/jobserver.cpp) dựng một jobserver 3 token, rồi giết một job đang giữ token:

```bash
g++ -std=c++17 -O2 -Wall -Wextra code/jobserver.cpp -o /tmp/jobserver && /tmp/jobserver
# -> 3 tokens in the FIFO, 9 jobs of 100 ms each: done in 301 ms
# -> a job took a token and was killed by SIGKILL before giving it back
# -> 9 jobs again: done in 501 ms
# -> tokens left in the FIFO: 2 of 3
```

- **Ba token, ba job một lúc.** 9 job, mỗi job 100 ms, xong trong 301 ms, đúng ba lượt.
- **Token mất khi process chết.** Byte đã đọc ra khỏi pipe thuộc về process đã đọc nó, nên process bị `SIGKILL` mang byte đó theo. Lần chạy sau chỉ còn 2 slot và mất 501 ms. Manual của make yêu cầu tool trả token kể cả khi lỗi hay khi nhận signal, và cảnh báo slot trả thiếu sẽ mất tới hết lần build ([Job Slots](https://www.gnu.org/software/make/manual/html_node/Job-Slots.html)).

Bản Windows của make dùng named semaphore và cũng mất slot như vậy, vì kernel không trả lại số đếm của semaphore khi process chết. Cách chịu được crash là dùng instance của named pipe (mục 5.4).

## 5. Ứng dụng trên Windows

Kênh IPC chính của Chromium (Mojo) trên Windows là named pipe, nhưng cái tên ở đó chỉ tồn tại trong chốc lát. Browser tạo pipe với tên ngẫu nhiên, tự mở luôn đầu client, rồi trao đầu đó cho process con qua thừa hưởng ([`platform_channel.cc`, dòng 56-118](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/public/cpp/platform/platform_channel.cc#56)). Mojo chọn named pipe chỉ vì cần kênh hai chiều có overlapped I/O, thứ pipe ẩn danh không có. Bốn ứng dụng dưới đây thì cần chính cái tên.

### 5.1. Native Messaging

**Bài toán.** Extension của Chrome cần nói chuyện với một chương trình cài trên máy, ví dụ app quản lý mật khẩu. Chrome chạy chương trình đó (native messaging host) làm process con, rồi gửi nhận JSON qua stdin và stdout của nó. Mỗi message gồm 4 byte độ dài theo thứ tự byte của máy, rồi tới JSON, và host gửi lên tối đa 1 MB ([`native_message_process_host.cc`, dòng 45-48](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/browser/extensions/api/messaging/native_message_process_host.cc#45)). Biết trước độ dài nên bên đọc không phải dò dấu phân cách như mdd (mục 4.3 của [anonymous_pipe.md](../anonymous_pipe/anonymous_pipe.md)).

**Cách làm.** Trên Linux và macOS, Chrome tạo hai pipe ẩn danh bằng `pipe()` và nối vào fd 0, 1 của host ([`launch_context_posix.cc`, dòng 65-83](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/browser/extensions/api/messaging/launch_context_posix.cc#65)). Trên Windows, Chrome tạo hai named pipe ([`launch_context_win.cc`, dòng 229-257](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/browser/extensions/api/messaging/launch_context_win.cc#229)):

<p align="center">
  <img src="images/native_messaging.svg" alt="Native Messaging trên Windows: Chrome tạo hai named pipe, host .exe nhận handle qua thừa hưởng, host .bat được cmd.exe nối vào pipe theo tên">
</p>

- **Tên ngẫu nhiên.** Hai pipe tên `\\.\pipe\chrome.nativeMessaging.in.<token>` và `.out.<token>`, với token 64 bit ngẫu nhiên. Mỗi pipe một instance, tạo với `FILE_FLAG_FIRST_PIPE_INSTANCE` để không ai chiếm tên trước (mục 3.3).
- **Host là file `.exe`.** Chrome tự mở đầu client của hai pipe, cho thừa hưởng, và trao làm stdin, stdout của host ([dòng 96-146](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/browser/extensions/api/messaging/launch_context_win.cc#96)).
- **Host là file `.bat` hay loại khác.** Chrome chạy `cmd.exe /d /s /c "<host>" < \\.\pipe\...in > \\.\pipe\...out` ([dòng 151-177](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/browser/extensions/api/messaging/launch_context_win.cc#151)). `cmd.exe` mở hai pipe theo tên, như mở file để chuyển hướng.
- **Chờ host nối vào.** Chrome gọi `ConnectNamedPipe()` bất đồng bộ và theo dõi process host. Host thoát trước khi nối vào thì Chrome báo lỗi khởi động ([dòng 297-335](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/browser/extensions/api/messaging/launch_context_win.cc#297)).

Windows cần named pipe ở đây vì hai lý do. Chrome đọc ghi pipe bất đồng bộ trên thread nền, mà pipe ẩn danh không có overlapped I/O (mục 3.1 của [anonymous_pipe.md](../anonymous_pipe/anonymous_pipe.md)). Và đường đi qua `cmd.exe` chỉ truyền được đường dẫn, không truyền được handle.

### 5.2. Host chạy quyền admin (Chrome Remote Desktop)

**Bài toán.** Native messaging host của Chrome Remote Desktop cần quyền admin cho vài thao tác lên dịch vụ host, như đổi cấu hình, dừng dịch vụ hay xóa máy đã ghép đôi. Khi cần, nó chạy thêm một bản của chính nó với quyền admin, qua hộp thoại UAC ([`me2me_native_messaging_host.cc`, dòng 565-591](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/remoting/host/setup/me2me_native_messaging_host.cc#565)). Process này được tạo bằng `ShellExecuteEx` với verb `runas`, nên không thừa hưởng handle nào và không nhận được pipe ẩn danh.

**Cách làm** ([`launch_native_messaging_host_process_win.cc`, dòng 85-198](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/remoting/host/launch_native_messaging_host_process_win.cc#85)):

1. Tạo hai named pipe tên `\\.\pipe\chrome_remote_desktop.<pid>.<số thứ tự>.<số ngẫu nhiên>`, chế độ message, một instance, kèm `PIPE_REJECT_REMOTE_CLIENTS` ([dòng 35-79](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/remoting/host/launch_native_messaging_host_process_win.cc#35)).
2. Gắn security descriptor `O:<user>G:<user>D:(A;;GA;;;<user>)(A;;GA;;;BA)`, tức chỉ user hiện tại và nhóm Administrators được mở pipe. Cần cả Administrators vì process quyền admin có thể chạy dưới một tài khoản admin khác ([dòng 103-115](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/remoting/host/launch_native_messaging_host_process_win.cc#103)).
3. Ghi tên hai pipe vào dòng lệnh của process mới, rồi gọi `ShellExecuteEx`. Người dùng từ chối UAC thì nhận `ERROR_CANCELLED` ([dòng 134-177](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/remoting/host/launch_native_messaging_host_process_win.cc#134)).
4. `ConnectNamedPipe()` chờ process quyền admin mở hai pipe theo tên, và coi `ERROR_PIPE_CONNECTED` là thành công (mục 3.1).

Tên pipe là thứ duy nhất đi qua được ranh giới UAC. Phần còn lại của lời giải là chặn người lạ dùng cái tên đó. Tên có số ngẫu nhiên nên không đoán trước được, DACL chỉ cho user hiện tại và Administrators, và pipe không nhận client từ máy khác.

### 5.3. Báo crash (Crashpad)

**Bài toán.** Process đang crash không tin được bộ nhớ của chính nó, nên không tự ghi dump được. Chromium để một process riêng, `crashpad_handler`, ghi dump giúp. Mọi process của Chrome, kể cả renderer trong sandbox, phải tìm được handler đó và đăng ký trước khi crash.

**Cách làm.** Tên pipe là điểm hẹn giữa handler và mọi process khác:

<p align="center">
  <img src="images/crashpad.svg" alt="Crashpad: process con đăng ký với handler qua named pipe lúc khởi động, lúc crash chỉ gọi SetEvent để handler ghi dump">
</p>

1. Browser tạo pipe `\\.\pipe\crashpad_<pid>_<chuỗi ngẫu nhiên>` và khởi động handler ([`crashpad_client_win.cc`, dòng 298-330](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/crashpad/crashpad/client/crashpad_client_win.cc#298)). Tên đi sang mọi process con qua biến môi trường `CHROME_CRASHPAD_PIPE_NAME` ([`crashpad_win.cc`, dòng 172-178](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/crash/core/app/crashpad_win.cc#172)).
2. Lúc khởi động, process con mở pipe theo tên và gửi yêu cầu đăng ký bằng `TransactNamedPipe()`, tức ghi một message rồi đọc message trả lời trong cùng một lời gọi ([`registration_protocol_win.cc`, dòng 79-146](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/crashpad/crashpad/util/win/registration_protocol_win.cc#79)). Pipe ở chế độ message nên không cần đóng khung. Mọi instance đang bận thì client chờ bằng `WaitNamedPipe()` rồi thử lại.
3. Handler mở process client, tạo ba event và nhân bản chúng vào process đó, rồi trả giá trị các handle trong message trả lời ([`exception_handler_server.cc`, dòng 444-516](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/crashpad/crashpad/util/win/exception_handler_server.cc#444)).
4. Khi crash, process con chỉ ghi con trỏ exception vào một biến toàn cục rồi gọi `SetEvent()` ([`crashpad_client_win.cc`, dòng 132-178](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/crashpad/crashpad/client/crashpad_client_win.cc#132)). Handler đang chờ event đó đọc bộ nhớ của process con và ghi dump.

Lúc crash, process con không dùng tới pipe. Mở pipe và chờ trả lời là quá nhiều việc với một process mà heap có thể đã hỏng, còn `SetEvent()` chỉ là một system call. Pipe đăng ký thì mang ba chi tiết bảo mật:

- **Sandbox vẫn nối được.** Instance đầu tiên mang nhãn integrity "untrusted", mức thấp nhất, nên renderer trong sandbox vẫn mở được pipe ([`registration_protocol_win.cc`, dòng 148-174](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/crashpad/crashpad/util/win/registration_protocol_win.cc#148)).
- **Không mạo danh được client.** Client mở pipe với `SECURITY_IDENTIFICATION`, nên handler biết client là ai nhưng không chạy được với quyền của nó (mục 3.3).
- **Không khai man pid được.** Process con có thể ghi pid của process khác vào message. Handler đối chiếu với `GetNamedPipeClientProcessId()`, tức pid mà kernel biết cho đầu kia của pipe, và từ chối nếu lệch.

Handler phục vụ nhiều instance của cùng một tên, mỗi instance một thread lặp `ConnectNamedPipe()`, xử lý, `DisconnectNamedPipe()` ([dòng 519-532](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/crashpad/crashpad/util/win/exception_handler_server.cc#519)), đúng các bước ở mục 3.1.

### 5.4. Semaphore chịu được crash (link_limiter)

**Bài toán.** Link một binary lớn như Chromium tốn nhiều RAM, nên khi build song song cần giới hạn số `link.exe` chạy cùng lúc trên cả máy. Đây là bài toán của jobserver ở mục 4.2, với thêm một đòi hỏi: slot không được mất khi một lần link crash.

**Cách làm.** Công cụ cũ `link_limiter` bọc ngoài `link.exe` ([`limiter.cc`, dòng 177-251](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/tools/win/link_limiter/limiter.cc#177)). Nó tạo một named pipe với số instance tối đa bằng số lần link cho phép. Process nào tạo được một instance thì được link, và giữ handle của instance tới khi xong. Hết instance thì `CreateNamedPipe()` trả `ERROR_PIPE_BUSY`, và process chờ một event có tên rồi thử lại. Comment trong code nói rõ lý do: process crash thì kernel đóng handle và instance tự biến mất, còn semaphore thật thì không được trả lại.

Build GN hiện tại không dùng công cụ này nữa mà giới hạn số lần link bằng pool `concurrent_links` của ninja ([`concurrent_links.gni`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/build/toolchain/concurrent_links.gni#145)).

## 6. Phạm vi áp dụng

<div align="center">

| Nhu cầu | Pipe có tên |
|:---|:---|
| Nhiều script hay process gửi bản ghi một chiều về một daemon trên Linux | Hợp, nếu mỗi bản ghi không quá 4096 byte |
| Một chương trình có sẵn chỉ biết đọc, ghi file | Hợp: đưa đường dẫn FIFO cho nó thay cho file thật (mục 4.1) |
| Bể slot chung cho nhiều process | Hợp, nhưng token mất khi process giữ nó chết (mục 4.2) |
| Hỏi đáp hai chiều với nhiều client trên Linux | Không hợp, dùng [Unix domain socket](../../../socket/socket.md) |
| Process không thừa hưởng được handle, như process mở qua UAC | Hợp trên Windows: truyền tên thay cho handle (mục 5.2) |
| Nhiều process không họ hàng tìm một dịch vụ chung | Hợp trên Windows, kèm DACL và nhãn integrity (mục 5.3) |
| Phát cùng một dữ liệu cho nhiều bên đọc | Không hợp, mỗi byte chỉ tới một bên |

</div>

## 7. Sai lầm thường gặp

- **Mở FIFO ở chế độ chặn trong luồng chính.** Chưa có bên kia thì chương trình treo ngay ở `open()` (mục 2.3).
- **Chạy tuần tự hai đầu của một FIFO.** Bên mở trước chờ bên kia ở `open()`, nên hai bên phải khởi động song song (mục 4.1).
- **Daemon đọc không xử lý EOF.** Bên ghi cuối cùng rời đi là vòng `poll()` quay liên tục, đốt trọn một CPU (mục 2.4).
- **Coi FIFO là nơi lưu dữ liệu.** Mọi bên đóng là dữ liệu chưa đọc mất hết (mục 2.1).
- **Quên `unlink()` hoặc không chịu được `EEXIST`.** FIFO còn sót từ lần chạy trước làm `mkfifo()` thất bại (mục 2.1).
- **Đặt FIFO trong `/tmp` với tên đoán được.** Process khác tạo trước file đó và chen vào giữa (mục 2.1).
- **Dùng một FIFO cho nhiều bên đọc.** Mỗi bên chỉ nhận một phần dữ liệu (mục 2.5).
- **Lấy token của jobserver mà không trả khi lỗi hay khi nhận signal.** Slot mất cho tới hết lần build (mục 4.2).
- **Trên Windows, coi `ERROR_PIPE_CONNECTED` là lỗi.** Client nối vào trước khi server gọi `ConnectNamedPipe()`, và server đóng một kết nối tốt (mục 3.1).
- **Trên Windows, tạo pipe không có `FILE_FLAG_FIRST_PIPE_INSTANCE` và DACL riêng.** Kẻ tấn công chiếm tên trước, hoặc nối vào từ máy khác (mục 3.3).
- **Trên Windows, định trao handle cho process mở qua UAC.** Process đó không thừa hưởng gì. Truyền tên pipe, và khóa pipe bằng DACL (mục 5.2).
- **Trên Windows, tin pid mà client tự khai.** Kiểm bằng `GetNamedPipeClientProcessId()` (mục 5.3).

## 8. Tóm tắt nhanh (cheat sheet)

- **Linux, tạo**: `mkfifo(path, 0600)` chỉ tạo tên. Bộ đệm sinh ra ở lần `open()` đầu tiên và mất khi mọi bên đóng.
- **Linux, gặp nhau**: mọi process mở cùng đường dẫn tới cùng một `struct inode` trong RAM, và inode trỏ tới bộ đệm qua `i_pipe`.
- **Linux, mở**: chặn tới khi có bên kia. `O_NONBLOCK` để đọc thì trả về ngay, để ghi thì `ENXIO` khi chưa có bên đọc.
- **Linux, EOF**: bên ghi cuối cùng rời đi là bên đọc nhận EOF liên tục. Daemon tự giữ một đầu ghi hoặc mở lại FIFO.
- **Linux, dữ liệu**: không xuống đĩa, `st_size` luôn là 0. File FIFO thì nằm lại tới khi `unlink()`.
- **Linux, ứng dụng**: cho một luồng dữ liệu một đường dẫn (devil), hoặc làm bể token chung (make jobserver). Token mất khi process giữ nó chết.
- **Windows, tạo**: `CreateNamedPipeW()` tạo một instance cho mỗi client, server chờ bằng `ConnectNamedPipe()`, client mở bằng `CreateFileW()`.
- **Windows, khả năng**: hai chiều, chế độ message, đi được qua mạng.
- **Windows, bảo mật**: `FILE_FLAG_FIRST_PIPE_INSTANCE`, `PIPE_REJECT_REMOTE_CLIENTS`, DACL riêng, và client mở với `SECURITY_IDENTIFICATION` hoặc `SECURITY_ANONYMOUS`.
- **Windows, ứng dụng**: cần tên khi bên kia chỉ nhận đường dẫn (`cmd.exe`), không thừa hưởng được handle (UAC), hoặc không họ hàng (Crashpad). Instance của pipe được kernel thu hồi khi process chết (`link_limiter`).

## 9. Nguồn tham khảo

- Linux man-pages: [`fifo(7)`](https://man7.org/linux/man-pages/man7/fifo.7.html), [`mkfifo(3)`](https://man7.org/linux/man-pages/man3/mkfifo.3.html), [`open(2)`](https://man7.org/linux/man-pages/man2/open.2.html) (`ENXIO` khi mở FIFO), [`pipe(7)`](https://man7.org/linux/man-pages/man7/pipe.7.html).
- POSIX: [`open()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/open.html) (cách mở FIFO, `O_RDWR` không được định nghĩa).
- Linux 6.8: [`fs/pipe.c`](https://elixir.bootlin.com/linux/v6.8/source/fs/pipe.c#L1114) (`fifo_open()`, `put_pipe_info()`).
- Microsoft: [Named Pipes](https://learn.microsoft.com/en-us/windows/win32/ipc/named-pipes), [Named Pipe Type, Read, and Wait Modes](https://learn.microsoft.com/en-us/windows/win32/ipc/named-pipe-type-read-and-wait-modes), [`CreateNamedPipeW`](https://learn.microsoft.com/en-us/windows/win32/api/namedpipeapi/nf-namedpipeapi-createnamedpipew), [`ConnectNamedPipe`](https://learn.microsoft.com/en-us/windows/win32/api/namedpipeapi/nf-namedpipeapi-connectnamedpipe) (`ERROR_PIPE_CONNECTED`, `DisconnectNamedPipe`), [`TransactNamedPipe`](https://learn.microsoft.com/en-us/windows/win32/api/namedpipeapi/nf-namedpipeapi-transactnamedpipe), [`GetNamedPipeClientProcessId`](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-getnamedpipeclientprocessid), [`ShellExecuteExW`](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shellexecuteexw), [Named Pipe Security and Access Rights](https://learn.microsoft.com/en-us/windows/win32/ipc/named-pipe-security-and-access-rights), [`ImpersonateNamedPipeClient`](https://learn.microsoft.com/en-us/windows/win32/api/namedpipeapi/nf-namedpipeapi-impersonatenamedpipeclient), [Impersonating a Named Pipe Client](https://learn.microsoft.com/en-us/windows/win32/ipc/impersonating-a-named-pipe-client), [Impersonate a client after authentication](https://learn.microsoft.com/en-us/previous-versions/windows/it-pro/windows-10/security/threat-protection/security-policy-settings/impersonate-a-client-after-authentication), [MS00-053](https://learn.microsoft.com/en-us/security-updates/securitybulletins/2000/ms00-053) (tên pipe đoán được bị chiếm trước).
- James Forshaw, [Named Pipe Secure Prefixes](https://www.tiraniddo.dev/2017/11/named-pipe-secure-prefixes.html) (`FILE_FLAG_FIRST_PIPE_INSTANCE` chống chiếm tên trước).
- GNU make: manual [Job Slots](https://www.gnu.org/software/make/manual/html_node/Job-Slots.html) (trả thiếu token thì slot mất tới hết lần build), [POSIX Jobserver](https://www.gnu.org/software/make/manual/html_node/POSIX-Jobserver.html), [Windows Jobserver](https://www.gnu.org/software/make/manual/html_node/Windows-Jobserver.html) (named semaphore). Code: [`NEWS`](https://git.savannah.gnu.org/cgit/make.git/tree/NEWS?h=4.4#n131), [`src/posixos.c`](https://git.savannah.gnu.org/cgit/make.git/tree/src/posixos.c?h=4.4#n143), [`src/main.c`](https://git.savannah.gnu.org/cgit/make.git/tree/src/main.c?h=4.4.1#n2217) (N-1 token), [commit đổi sang FIFO](https://git.savannah.gnu.org/cgit/make.git/commit/?id=7ad2593b2d2bb5b9332f4444d8bf93ac6f958bc6).
- Chromium `155.0.8059.39`:
  - Native Messaging: [`launch_context_win.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/browser/extensions/api/messaging/launch_context_win.cc#229), [`launch_context_posix.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/browser/extensions/api/messaging/launch_context_posix.cc#65), [`native_message_process_host.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/chrome/browser/extensions/api/messaging/native_message_process_host.cc#45).
  - Chrome Remote Desktop: [`launch_native_messaging_host_process_win.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/remoting/host/launch_native_messaging_host_process_win.cc#85), [`me2me_native_messaging_host.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/remoting/host/setup/me2me_native_messaging_host.cc#565).
  - Crashpad: [`crashpad_client_win.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/crashpad/crashpad/client/crashpad_client_win.cc#298), [`registration_protocol_win.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/crashpad/crashpad/util/win/registration_protocol_win.cc#79), [`exception_handler_server.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/crashpad/crashpad/util/win/exception_handler_server.cc#444), [`components/crash/core/app/crashpad_win.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/crash/core/app/crashpad_win.cc#172).
  - Mojo: [`platform_channel.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/public/cpp/platform/platform_channel.cc#56) (Windows: named pipe; Linux: `socketpair()` ở dòng 154).
  - Build: [`tools/win/link_limiter/limiter.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/tools/win/link_limiter/limiter.cc#177), [`build/toolchain/concurrent_links.gni`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/build/toolchain/concurrent_links.gni#145).
  - Android: [`tools/android/devil_util/main.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/tools/android/devil_util/main.cc#233).
- catapult, revision `471aa8ae` mà DEPS của Chromium `155.0.8059.39` ghim: [`devil/devil/android/device_utils.py`](https://chromium.googlesource.com/catapult/+/471aa8aec31a4de79a96b72815180bc9dc71c420/devil/devil/android/device_utils.py#2801), [`devil/devil/android/devil_util.py`](https://chromium.googlesource.com/catapult/+/471aa8aec31a4de79a96b72815180bc9dc71c420/devil/devil/android/devil_util.py#289).
- PrintSpoofer: [bài viết của tác giả](https://itm4n.github.io/printspoofer-abusing-impersonate-privileges/), [mã nguồn](https://github.com/itm4n/PrintSpoofer/blob/b764d7b0117cf559e2eaa7337fc4aaadd428c7b7/PrintSpoofer/PrintSpoofer.cpp#L313).
