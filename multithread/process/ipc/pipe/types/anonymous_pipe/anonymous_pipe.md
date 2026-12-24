# Pipe ẩn danh (anonymous pipe)

> Note này đọc sau [pipe.md](../../pipe.md), phần chung của mọi pipe. Điều đáng ngạc nhiên nhất: sau `fork()` mỗi đầu pipe có hai bản, và chỉ cần quên đóng một bản là bên đọc không bao giờ thấy EOF.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64). Phần Windows dựa trên tài liệu Microsoft và code thật của DTK, không đo trên máy Linux. Chương trình đo nằm trong [`code/`](code/). Code MDD và DTK được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/), giữ đúng số dòng của bản gốc.

## 1. Ý chính cần nắm

**Pipe ẩn danh** (anonymous pipe) là pipe không có tên. Process khác chỉ dùng được nó khi thừa hưởng file descriptor (Linux) hoặc handle (Windows) từ process tạo ra nó.

> Không có tên nên không process lạ nào mở được pipe ẩn danh. Đổi lại, chỉ process tạo ra nó và các process con, cháu của nó dùng được.

Ba điều quan trọng nhất:

- **Là gì**: trên Linux, `pipe()` hoặc `pipe2()` trả về hai file descriptor, `fd[0]` để đọc và `fd[1]` để ghi. Trên Windows, `CreatePipe()` trả về hai handle.
- **Để làm gì**: nối process cha với process con: ghi vào stdin của con, đọc stdout của con. Shell dựng `ls | grep` theo cách này. Backend MDD gọi mdproxy (mục 4), DTK đọc output của 7-Zip và PowerShell (mục 5), đều qua pipe ẩn danh.
- **Vì sao phải hiểu kỹ**: mỗi bên phải đóng đầu mình không dùng (mục 2.2). Cha phải đọc output của con song song với việc chờ hay ghi cho con, nếu không hai bên chặn nhau (mục 2.3).

## 2. Pipe ẩn danh trên Linux

### 2.1. `pipe()` và `pipe2()`

`pipe(fd)` là một system call, và chính là `pipe2(fd, 0)`. Kernel làm bốn việc ([`fs/pipe.c`](https://elixir.bootlin.com/linux/v6.8/source/fs/pipe.c#L972)):

1. **Tạo bộ đệm.** Kernel cấp một `pipe_inode_info` gồm 16 ô trống (mục 2.1 của [pipe.md](../../pipe.md)). Page chứa dữ liệu chưa được cấp. Kernel chỉ cấp page khi có lần ghi đầu tiên vào ô đó.
2. **Tạo inode.** Inode nằm trong pipefs, một filesystem ảo không có thư mục nào chứa nó. Vì vậy pipe không có tên để process khác mở.
3. **Tạo hai `struct file`** trỏ vào inode đó: đầu đọc mở `O_RDONLY`, đầu ghi mở `O_WRONLY`.
4. **Cấp hai số fd** nhỏ nhất còn trống trong bảng fd của process, ghi chúng vào `fd[0]` và `fd[1]`, rồi mới gắn hai `struct file` vào bảng. Bước nào lỗi thì kernel hoàn tác cả bốn bước, nên `pipe()` không để lại một fd lẻ.

`pipe2()` đặt thêm cờ vào các bước trên. `O_NONBLOCK` đặt vào cả hai `struct file`. `O_DIRECT` (packet mode, mục 5 của [pipe.md](../../pipe.md)) chỉ đặt vào đầu ghi, vì gói được tạo lúc ghi. `O_CLOEXEC` đặt vào hai ô của bảng fd. Cờ nào khác thì `pipe2()` trả `EINVAL`.

User nào đã dùng quá 16384 page bộ đệm pipe (`pipe-user-pages-soft`) thì pipe mới chỉ có 2 ô thay vì 16 ([`alloc_pipe_info()`](https://elixir.bootlin.com/linux/v6.8/source/fs/pipe.c#L800)).

[`code/pipe_call.cpp`](code/pipe_call.cpp) cho thấy kết quả của các bước đó từ phía user:

```bash
g++ -std=c++17 -O2 -Wall -Wextra code/pipe_call.cpp -o /tmp/pipe_call && /tmp/pipe_call
# -> pipe():  fd[0] = 3 -> pipe:[746052], O_RDONLY
# ->          fd[1] = 4 -> pipe:[746052], O_WRONLY
# -> pipe2(O_CLOEXEC | O_NONBLOCK | O_DIRECT):
# ->          fd[0] = 5 -> pipe:[746055], O_RDONLY | O_NONBLOCK, FD_CLOEXEC
# ->          fd[1] = 6 -> pipe:[746055], O_WRONLY | O_NONBLOCK | O_DIRECT, FD_CLOEXEC
# -> fstat(fd[0]): file type FIFO
# -> after close(3), pipe() returns 3 and 7
# -> child set O_NONBLOCK on fd 3 and FD_CLOEXEC on fd 7; the parent now sees O_NONBLOCK set, FD_CLOEXEC not set
# -> RLIMIT_NOFILE = 16 with fds 0-2 open: 6 pipes, then pipe() = -1 (Too many open files), and open() still gets fd 15
```

- **Hai fd, một inode.** Fd 3 và 4 cùng trỏ vào inode `pipe:[746052]`. `fstat()` báo loại FIFO, vì pipe ẩn danh và pipe có tên dùng cùng một loại inode.
- **Cờ nằm đúng chỗ.** `O_DIRECT` chỉ có ở đầu ghi. `FD_CLOEXEC` có ở cả hai fd.
- **Số fd trống nhỏ nhất.** Đóng fd 3 thì lần `pipe()` sau lấy lại số 3.
- **Thất bại trọn vẹn.** Bảng fd hết chỗ thì `pipe()` trả `EMFILE`, và fd 15 còn trống vẫn còn trống.

### 2.2. Truyền qua `fork()`

Pipe ẩn danh đi từ cha sang con qua ba bước:

<p align="center">
  <img src="images/fork_pipe.svg" alt="Pipe ẩn danh qua fork(): gọi pipe(), gọi fork(), rồi mỗi bên đóng đầu không dùng">
</p>

`fork()` chép bảng fd của cha, chứ không chép pipe. Ba tầng mà `pipe()` tạo ra đi qua `fork()` như sau:

<div align="center">

| Tầng | Nằm ở đâu | `pipe()` tạo ra | `fork()` làm gì |
|:---|:---|:---|:---|
| Bảng fd | Riêng từng process | Hai ô, giữ cờ `FD_CLOEXEC` | Chép cả bảng, tức chép các con trỏ |
| `struct file` | Trong kernel | Hai cái, giữ chế độ đọc hoặc ghi, `O_NONBLOCK`, `O_DIRECT` | Không chép, chỉ tăng số tham chiếu |
| Inode và bộ đệm | Trong kernel | Một inode, một bộ đệm 16 ô | Không đổi |

</div>

Fd 3 của cha và fd 3 của con là hai ô trong hai bảng khác nhau, cùng trỏ vào một `struct file`. Vì vậy con bật `O_NONBLOCK` thì fd của cha cũng đổi theo, còn `FD_CLOEXEC` thì không (output ở mục 2.1). Kernel chỉ coi một đầu là đã đóng khi tham chiếu cuối cùng tới `struct file` của nó mất đi. Do đó mỗi bên phải đóng đầu mình không dùng.

Muốn con đọc từ stdin và ghi ra stdout, cha nối pipe vào fd 0 và 1 của con bằng `dup2()` trước khi `exec`:

```cpp
pid_t pid = fork();
if (pid == 0) {
    dup2(in[0], STDIN_FILENO);
    dup2(out[1], STDOUT_FILENO);
    execvp(argv[0], argv);  // in[*], out[*] carry O_CLOEXEC, exec closes them
    _exit(127);
}
close(in[0]);   // the parent writes to in[1]
close(out[1]);  // the parent reads from out[0]
```

Fd mà `dup2()` tạo ra không mang cờ `FD_CLOEXEC`, nên fd 0 và 1 của con còn mở sau `exec`. Bốn fd gốc thì được `exec` tự đóng nhờ cờ đặt lúc `pipe2()`. Tạo pipe bằng `pipe()` rồi mới gọi `fcntl(FD_CLOEXEC)` thì có một khoảng hở. Một thread khác gọi `fork()` và `exec()` đúng lúc đó sẽ mang fd sang chương trình khác, và chương trình đó giữ pipe mở.

[`code/forgot_close.cpp`](code/forgot_close.cpp) đo chuyện xảy ra khi một bên giữ đầu mình không dùng:

```bash
g++ -std=c++17 -O2 -Wall -Wextra code/forgot_close.cpp -o /tmp/forgot_close && /tmp/forgot_close
# -> reader kept the write end: still blocked in read() after 1000 ms, no EOF
# -> reader closed the write end: saw EOF and exited after 1 ms
# -> writer kept the read end: wrote 65536 bytes, then write() = -1 (Resource temporarily unavailable)
# -> writer closed the read end: wrote 0 bytes, then write() = -1 (Broken pipe)
```

- **Bên đọc giữ đầu ghi**: con đọc chờ EOF, nhưng EOF không bao giờ tới vì chính nó còn giữ một đầu ghi. Cha đã ghi xong và đóng đầu của mình, còn con vẫn chờ trong `read()`.
- **Bên ghi giữ đầu đọc**: con đã thoát, nhưng cha còn giữ đầu đọc nên kernel coi như vẫn có người đọc. Cha ghi được 65536 byte thì pipe đầy, và ở chế độ chặn, lần `write()` kế tiếp sẽ chờ mãi. Đóng đầu đọc thì lần ghi đầu tiên nhận `EPIPE` ngay.

### 2.3. Deadlock giữa cha và con

Bộ đệm 64 KiB làm cha và con dễ chặn nhau khi cha vừa ghi cho con vừa đọc của con. Trường hợp ghi hết input rồi mới đọc output trông như sau:

<p align="center">
  <img src="images/two_pipe_deadlock.svg" alt="Deadlock qua hai pipe: cha chặn khi ghi vào pipe 1, con chặn khi ghi vào pipe 2">
</p>

[`code/pipe_deadlock.cpp`](code/pipe_deadlock.cpp) dựng hai trường hợp hay gặp và cách sửa:

```bash
g++ -std=c++17 -O2 -Wall -Wextra code/pipe_deadlock.cpp -o /tmp/pipe_deadlock && /tmp/pipe_deadlock
# -> wait first: child still running after 1000 ms, 65536 of 102400 bytes waiting in the pipe
# -> wait first, fixed by reading until EOF before waitpid(): got 102400 bytes, child exited
# -> write first: wrote 135168 of 1048576 bytes, then neither side moved for 1000 ms
# -> poll: sent 1048576 bytes and read 1048576 back in 1 ms
```

- **Chờ con thoát rồi mới đọc.** Con ghi 100 KiB ra stdout. Cha gọi `waitpid()` trước khi đọc. Con bị chặn khi pipe chứa đủ 65536 byte, nên không bao giờ thoát, và cha chờ mãi. Cách sửa: đọc tới EOF trước rồi mới `waitpid()`, hoặc đọc trên một thread riêng.
- **Ghi hết rồi mới đọc.** Con đọc 4 KiB từ stdin rồi ghi lại ra stdout. Cha ghi 1 MiB vào stdin của con mà chưa đọc gì. Cha dừng ở 135168 byte, bằng 64 KiB trong mỗi pipe cộng 4 KiB con đang cầm. Cách sửa: đọc và ghi trong cùng một vòng `poll()` với fd không chặn như chương trình đo, hoặc dùng một thread ghi và một thread đọc.

> Chương trình chạy lệnh con và chỉ test với output nhỏ sẽ không thấy lỗi này. Lỗi chỉ xuất hiện khi output vượt 64 KiB.

### 2.4. `popen()`

`popen("cmd", "r")` gói `pipe()`, `fork()` và `exec` của `/bin/sh -c cmd` vào một lời gọi, rồi trả về một `FILE*`. Mode `"r"` đọc stdout của lệnh, `"w"` ghi vào stdin của lệnh, không làm được cả hai. `pclose()` chờ lệnh thoát và trả về exit status của nó. `popen()` không trả pid của lệnh, nên không dừng được lệnh giữa chừng.

> Lệnh của `popen()` chạy qua shell. Ghép chuỗi từ input của người dùng vào lệnh là lỗ hổng command injection.

## 3. Pipe ẩn danh trên Windows

### 3.1. `CreatePipe()`

`CreatePipe()` tạo một pipe một chiều và trả về hai `HANDLE`, một để đọc và một để ghi:

```cpp
SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};       // the handles may be inherited
HANDLE out_read, out_write;
CreatePipe(&out_read, &out_write, &sa, 0);               // 0: default buffer size
SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);  // the child must not get this end
```

- **Cách cài.** Windows cài pipe ẩn danh bằng một named pipe có tên duy nhất do hệ thống đặt. Vì vậy handle của nó dùng được với nhiều hàm dành cho named pipe.
- **Không bất đồng bộ.** Pipe ẩn danh không hỗ trợ đọc ghi overlapped I/O, nên `ReadFile()` trên nó không đặt được timeout. Code cần overlapped I/O thì dùng named pipe (mục 5 của [named_pipe.md](../named_pipe/named_pipe.md)).

### 3.2. Truyền cho process con

Windows không có `fork()`. Con nhận handle qua cơ chế thừa hưởng (handle inheritance), theo các bước trong ví dụ chính thức của Microsoft:

1. Tạo pipe với `bInheritHandle = TRUE`.
2. Gọi `SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0)` trên đầu của cha, để con không nhận đầu này. Đây là bản tương đương của việc đóng đầu không dùng sau `fork()`.
3. Đặt đầu của con vào `STARTUPINFO.hStdInput`, `hStdOutput`, `hStdError`, bật `STARTF_USESTDHANDLES`, rồi gọi `CreateProcess()` với `bInheritHandles = TRUE`. Bật cờ này thì con nhận đúng ba handle trong `STARTUPINFO`, kể cả handle để `NULL`.
4. Cha đóng các handle đã trao cho con. Không đóng thì cha không bao giờ thấy con đã kết thúc.

`bInheritHandles = TRUE` làm con nhận mọi handle được phép thừa hưởng của cha, không chỉ handle của pipe. Trong chương trình nhiều thread, hai lần `CreateProcess()` chạy cùng lúc có thể trao nhầm pipe của nhau. Từ Windows Vista, `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` giới hạn đúng danh sách handle được thừa hưởng, giống vai trò của `O_CLOEXEC`.

### 3.3. EOF và `ERROR_BROKEN_PIPE`

EOF trên Windows hiện ra dưới dạng lỗi. Khi mọi đầu ghi đã đóng, `ReadFile()` trả `FALSE` và `GetLastError()` trả `ERROR_BROKEN_PIPE`. Đó là kết thúc bình thường của pipe, không phải sự cố.

## 4. Ứng dụng trên Linux (mdd và mdproxy)

**Bài toán.** mdproxy là chương trình riêng của MDD, gọi SDK OESIS và gửi file cho MD Core quét. Backend (mdd) chạy nó làm process con và cần hai thứ. Một là gọi nó như gọi hàm: gửi request, chờ response. Hai là nghe sự kiện mdproxy báo bất cứ lúc nào, như ổ vừa cắm.

**Cách làm.** Ba pipe ẩn danh nối vào stdin, stdout và stderr của mdproxy.

### 4.1. Ba pipe một chiều

Mỗi pipe chỉ chở một chiều. mdd cần cả chiều đi lẫn chiều về, nên dùng ba pipe:

<p align="center">
  <img src="images/mdd_mdproxy.svg" alt="Ba pipe giữa mdd và mdproxy: stdin chở request, stdout chở response, stderr chở sự kiện">
</p>

<div align="center">

| Pipe | Chiều | Bên ghi | Bên đọc | Chở gì |
|:---|:---|:---|:---|:---|
| stdin của mdproxy | mdd sang mdproxy | Thread mdd đang gọi `invoke()` | Vòng lặp chính của mdproxy | Request |
| stdout của mdproxy | mdproxy sang mdd | Vòng lặp chính của mdproxy | Chính thread vừa gửi request | Response cho request đó |
| stderr của mdproxy | mdproxy sang mdd | Các thread bất đồng bộ của mdproxy | Một thread riêng của mdd | Sự kiện |

</div>

Sự kiện đi pipe riêng nên stdout chỉ chứa response. Thread vừa gửi request biết chắc message kế tiếp trên stdout là của mình.

stderr ở đây là kênh sự kiện, nên mdproxy ghi log vào file truyền qua tham số `-logfile` ([`mdproxy.cpp`, dòng 279-294](code/mdd/mdproxy.cpp#L279-L294)).

### 4.2. Khởi động mdproxy

mdd gọi `OsUtils::Spawn()` với đường dẫn mdproxy và hai tham số `-logfile`, `-handlerId` ([`Mdproxy_proxy.cpp`, dòng 133-155](code/mdd/Mdproxy_proxy.cpp#L133-L155)). `Spawn()` làm đúng các bước ở mục 2.2 ([`OsUtils_unix.cpp`, dòng 117-196](code/mdd/OsUtils_unix.cpp#L117-L196)):

1. Tạo ba pipe bằng `pipe2(..., O_CLOEXEC)`.
2. `fork()`. Nhánh `childPid == 0` là process con. Nó `dup2()` ba đầu của mình vào fd 0, 1, 2, đóng cả sáu fd gốc, rồi `execvp()` mdproxy.
3. Nhánh `childPid > 0` là process cha. Nó đóng ba đầu của con, rồi bọc ba đầu còn lại thành `FILE*` bằng `fdopen()`: `_childStdin` để ghi, `_childStdout` và `_childStderr` để đọc.

Phép so sánh pid chỉ nằm trong `Spawn()`. Sau `execvp()`, process con là chương trình mdproxy chạy `main()` từ đầu. mdproxy đọc stdin, ghi stdout và stderr như mọi chương trình dòng lệnh, không cần biết đó là pipe.

Request đầu tiên mang cấu hình để mdproxy khởi tạo SDK OESIS và đăng ký sự kiện cắm, rút ổ ([`mdproxy.cpp`, dòng 334-339](code/mdd/mdproxy.cpp#L334-L339)). Sau đó mdd bật thread đọc sự kiện (mục 4.5).

### 4.3. Đóng khung message

Pipe chở một dòng byte và không giữ ranh giới giữa các lần ghi (mục 5 của [pipe.md](../../pipe.md)). Một message có thể tới qua nhiều lần đọc, và một lần đọc có thể chứa nhiều message. Vì vậy hai bên tự đánh dấu chỗ hết message (framing).

Mọi message là JSON gọn do json11 ghi ra, theo sau là chuỗi phân cách `"\t\n\t\n"` ([`Mdproxy.h`, dòng 3-10](code/mdd/Mdproxy.h#L3-L10)). json11 escape mọi tab và xuống dòng nằm trong chuỗi JSON, nên ký tự `\n` thật chỉ xuất hiện trong chuỗi phân cách.

- **Bên ghi** gọi `fputs()` rồi `fflush()`. `fputs()` chỉ chép vào bộ đệm của `FILE*`. `FILE*` nối với pipe được đệm theo khối (fully buffered), không theo dòng như với terminal, nên phải `fflush()` thì dữ liệu mới vào pipe.
- **Bên đọc** gọi `fgets()` trong một vòng lặp, cộng dồn, và dừng khi chuỗi kết thúc bằng chuỗi phân cách ([`ProxyRead()`](code/mdd/Mdproxy_proxy.cpp#L353-L370) ở mdd, [vòng đọc](code/mdd/mdproxy.cpp#L312-L318) ở mdproxy). `fgets()` dừng ngay sau mỗi `\n`, hoặc khi đầy bộ đệm: 1024 byte ở mdd, 256 byte ở mdproxy.

Chỉ cần kiểm đuôi chuỗi. Chuỗi phân cách kết thúc bằng `\n` và `fgets()` dừng sau mỗi `\n`, nên chỗ hết message luôn là cuối một lần `fgets()`. Byte của message sau nằm lại trong bộ đệm của `FILE*` cho lần `fgets()` kế tiếp.

[`code/message_framing.cpp`](code/message_framing.cpp) gửi bốn message theo nhiều kiểu ghi, rồi đọc bằng `read()` và bằng vòng `fgets()` như `ProxyRead()`:

```bash
g++ -std=c++17 -O2 -Wall -Wextra code/message_framing.cpp -o /tmp/message_framing && /tmp/message_framing
# -> read() of up to 1024 bytes returned: 20 20 4 88 1024 980
# -> fgets() into 1024 bytes until the delimiter, like ProxyRead():
# ->   message of 44 bytes, from fgets() pieces of 42 + 2
# ->   message of 34 bytes, from fgets() pieces of 32 + 2
# ->   message of 54 bytes, from fgets() pieces of 52 + 2
# ->   message of 2004 bytes, from fgets() pieces of 1023 + 979 + 2
# -> fputs() without fflush(): the reader saw nothing in 300 ms
# -> after fflush(): read() = 44
```

- **`read()` trả về từng mảnh bên ghi đã ghi.** Message đầu được ghi làm ba lần, nên ba lần `read()` đầu chỉ được 20, 20 rồi 4 byte. Message 2 và 3 ghi chung một lần thì về chung một lần `read()` 88 byte.
- **Vòng `fgets()` ghép lại đủ bốn message.** Message 2004 byte dài hơn bộ đệm, nên tới qua ba lần `fgets()`.

### 4.4. Một lần gọi

Một request đi qua [`invoke()`](code/mdd/Mdproxy_proxy.cpp#L338-L351) và `ProxyRead()` ở phía mdd, [vòng lặp chính](code/mdd/mdproxy.cpp#L306-L350) và [`PutOutput()`](code/mdd/mdproxy.cpp#L48-L53) ở phía mdproxy:

1. Thread của mdd khóa `_invokeMutex`, ghi JSON rồi chuỗi phân cách vào stdin của mdproxy, rồi chặn trong `ProxyRead()` trên stdout. `fflush()` chạy sau mỗi phần, nên request vào pipe qua hai lần `write()`.
2. Vòng lặp chính của mdproxy đọc trọn request, xử lý, rồi ghi response vào stdout.
3. Thread của mdd nhận response và mở `_invokeMutex`.

Request không mang mã nào để ghép với response, vì không cần. `_invokeMutex` giữ mỗi lúc chỉ một request đang chờ, và mdproxy là một server một thread, trả lời theo thứ tự nhận. Response kế tiếp trên stdout vì vậy luôn của request đang chờ.

Lúc rảnh, vòng lặp chính của mdproxy ngủ trong `read()` trên pipe rỗng, và kernel đánh thức nó khi mdd ghi (mục 4 của [pipe.md](../../pipe.md)). Không bên nào phải hỏi vòng.

Request quét (method 180000 tới 180198) chạy lâu, nên đi đường bất đồng bộ ([`InvokeInfection()`](code/mdd/mdproxy.cpp#L158-L208)). mdproxy giao việc cho một thread riêng và trả lời ngay qua stdout một mã việc `async_job_id`, dạng `infection_job_N`. Phía mdd, [`invoke()` của `MdproxyImpl`](code/mdd/MdproxyImpl.h#L103-L130) cất callback vào bảng `_events` theo mã việc đó. Khi xong, thread của mdproxy ghi kết quả ra stderr kèm đúng mã này ([`EventHandlerThread()`](code/mdd/mdproxy.cpp#L124-L132)). [`EventHandler()`](code/mdd/MdproxyImpl.h#L202-L241) tra bảng để gọi đúng callback:

<p align="center">
  <img src="images/invoke_sequence.svg" alt="Trình tự một request bất đồng bộ: response đã nhận về qua stdout, kết quả quét đến sau qua stderr">
</p>

stdout và stderr là hai pipe riêng, không có thứ tự với nhau. Kết quả trên stderr có thể tới trước khi thread gọi kịp cất mã việc vào bảng. Vì vậy `EventHandler()` lặp, nhường CPU bằng `yield()`, cho tới khi mã việc xuất hiện.

mdd ghi xong request mới đọc, mdproxy đọc trọn request mới ghi, nên kênh này không rơi vào deadlock của mục 2.3.

### 4.5. Sự kiện qua stderr

stderr chở ba loại sự kiện: kết quả của request bất đồng bộ, ổ vừa cắm, và ổ vừa rút. Chúng sinh ra từ nhiều thread của mdproxy ([`mdproxy.cpp`, dòng 55-115](code/mdd/mdproxy.cpp#L55-L115)). Mỗi thread khóa `_asyncMutex` rồi mới gọi `PutOutput(stderr)`. JSON và chuỗi phân cách là hai lần ghi riêng, và mutex giữ chúng đi liền nhau, không để sự kiện của thread khác chen vào giữa.

Phía mdd, [`registerCallback()`](code/mdd/Mdproxy_proxy.cpp#L322-L331) dùng [`Timer`](code/mdd/Timer.h) để chạy vòng lặp [`AsyncThread()`](code/mdd/Mdproxy_proxy.cpp#L304-L320) trên một thread riêng:

1. Chặn trong `ProxyRead()` trên stderr cho tới khi có một sự kiện trọn vẹn.
2. Tạo một thread mới chạy `EventHandlerThread()` để giao sự kiện cho backend, rồi quay lại đọc ngay.
3. Khi mdproxy thoát, `fgets()` gặp EOF, `AsyncThread()` trả `false` và vòng lặp dừng.

Chỉ một thread đọc stderr, nên phía mdd không cần mutex cho pipe này. Thread đọc cũng không tự xử lý sự kiện, nên stderr luôn được đọc kịp và các thread của mdproxy không bị chặn khi ghi.

Process con của mdproxy thừa hưởng luôn stderr, tức thừa hưởng kênh sự kiện. mdproxy chạy `ldd` và `which` bằng `popen()` khi quét process. Vì vậy `getExeOutput()` tạm nối fd 2 vào `/dev/null` trong lúc gọi `popen()`, để lỗi của hai lệnh này không lẫn vào luồng sự kiện ([`ProcUtils_linux.cpp`, dòng 53-81](code/mdd/ProcUtils_linux.cpp#L53-L81)).

### 4.6. Dừng mdproxy

[`teardown()`](code/mdd/Mdproxy_proxy.cpp#L372-L433) dừng mdproxy theo ba bước:

1. Chờ các thread xử lý sự kiện kết thúc.
2. `fclose(_childStdin)`. mdproxy đang chặn trong `fgets()` trên stdin nhận EOF, và vòng lặp chính dừng.
3. Một thread nền gọi `waitpid(WNOHANG)`. Nếu mdproxy chưa thoát thì gửi `SIGTERM`.

EOF trên stdin chính là lệnh dừng, nên giao thức không cần request "thoát" riêng. Thread đọc sự kiện cũng tự dừng khi mdproxy thoát và stderr gặp EOF.

## 5. Ứng dụng trên Windows (DTK)

DTK (MetaDefender Drive Toolkit) là ứng dụng Windows để tạo ổ MetaDefender Drive. Nó giao nhiều việc cho 7-Zip, PowerShell và `chkdsk`, rồi đọc output của chúng qua pipe ẩn danh để hiện tiến độ và lấy lý do lỗi.

### 5.1. Hàm chạy lệnh dùng chung

[`Utils::ExecuteCommand()`](code/dtk/utils.cpp#L120-L250) làm đúng các bước ở mục 3.2. Đầu ghi được đặt vào cả `hStdOutput` lẫn `hStdError`, nên stdout và stderr của con đổ chung một pipe. Cha đóng đầu ghi ngay sau `CreateProcess()`, rồi gọi `ReadFile()` tới EOF.

Hàm làm thêm hai việc. Nó cắt output theo `\r` và đưa từng đoạn cho một callback (mục 5.2). Callback trả `true` thì hàm gọi `TerminateProcess()` để dừng lệnh giữa chừng. Việc thứ hai là lý do DTK không dùng `_popen()`: `_popen()` không trả handle của process con, còn `_pclose()` thì chờ lệnh tự kết thúc.

### 5.2. Tiến độ nén support package

**Bài toán.** DTK nén log trên ổ thành `SupportPackage.zip` bằng 7-Zip. Người dùng cần thấy tiến độ, cần hủy được giữa chừng, và cần biết lý do khi 7-Zip lỗi.

**Cách làm.** DTK chạy `7z.exe a -tzip ... -bsp1` qua `ExecuteCommand()` ([`FlashManager.cpp`, dòng 130](code/dtk/FlashManager.cpp#L130)). Cờ `-bsp1` bảo 7-Zip ghi tiến độ ra stdout, còn lỗi vẫn ra stderr. Cả hai vào cùng một pipe:

<p align="center">
  <img src="images/zip_progress.svg" alt="7-Zip ghi tiến độ và lỗi vào một pipe, DTK cắt theo \r, lấy phần trăm và dòng lỗi, và dừng 7-Zip khi người dùng hủy">
</p>

- **Cắt theo `\r`.** Trên Windows, 7-Zip xóa dòng tiến độ cũ bằng `\r`, một dãy dấu cách, rồi `\r` nữa, và không xuống dòng giữa hai lần cập nhật ([`PercentPrinter.cpp`](https://github.com/ip7z/7zip/blob/26.04/CPP/7zip/UI/Console/PercentPrinter.cpp#L36-L41)). Đọc theo dòng như `fgets()` sẽ không nhận được tiến độ nào cho tới khi 7-Zip chạy xong.
- **Tiến độ.** [`CaptureZipOutput()`](code/dtk/FlashManager.cpp#L186-L219) tìm `(\d+)%` trong từng đoạn. Nén chỉ là 70% đầu của cả việc, nên phần trăm của 7-Zip được co vào khoảng 0-70 của thanh tiến độ.
- **Lý do lỗi.** Dòng lỗi của 7-Zip tới cùng callback vì stderr đi chung pipe. [`RememberErrorLine()`](code/dtk/FlashManager.cpp#L146-L165) giữ dòng `ERROR` hay `WARNING` đầu tiên. Nhờ đó UI báo được lỗi như hết chỗ trống trên đĩa, thay vì chỉ có exit code khác 0.
- **Hủy.** Callback trả `cancel || IsDone()`. Người dùng bấm hủy thì callback trả `true` ở đoạn output kế tiếp, và `ExecuteCommand()` dừng 7-Zip bằng `TerminateProcess()`.

### 5.3. Lý do lỗi của `Resize-Partition`

**Bài toán.** DTK nới phân vùng đầu của ổ bằng lệnh PowerShell `Resize-Partition`, chờ tối đa 60 giây. Lệnh từng lỗi trên ổ của khách hàng mà log chỉ có "exit code: 1", vì process con không được trao handle nào để ghi thông báo lỗi.

**Cách làm.** `ExecuteCommand()` không có timeout, nên [`ResizeFirstPartition()`](code/dtk/DDFlash.cpp#L1093-L1228) tự dựng pipe với bốn quyết định:

1. **stdout và stderr vào pipe, stdin là `NUL`.** Bật `STARTF_USESTDHANDLES` thì Windows dùng cả ba handle trong `STARTUPINFO`. `hStdInput` để `NULL` nghĩa là con không có stdin, chứ không phải dùng stdin của cha.
2. **Kiểm các handle được thừa hưởng.** `bInheritHandles = TRUE` trao cho con mọi handle được phép thừa hưởng (mục 3.2). DTK kiểm rằng handle tới ổ đĩa đang nới không nằm trong số đó, vì con giữ nó có thể chặn chính lệnh nới.
3. **Chờ trước, đọc sau.** DTK chờ con tối đa 60 giây, quá hạn thì `TerminateProcess()`, rồi mới đọc pipe tới EOF. Mục 2.3 cảnh báo thứ tự này, nhưng ở đây nó an toàn. Thông báo chỉ một dòng, nằm gọn trong bộ đệm, và chờ xong thì đầu ghi đã đóng nên `ReadFile()` gặp EOF. Đọc trước mới có thể kẹt mãi, vì `ReadFile()` trên pipe ẩn danh không đặt được timeout (mục 3.1).
4. **Giữ nguyên last-error.** Đọc tới EOF để lại `ERROR_BROKEN_PIPE` trong `GetLastError()` (mục 3.3). Code gọi hàm đưa `GetLastError()` vào hộp thoại lỗi, nên người dùng từng thấy "The pipe has been ended." DTK lưu last-error trước khi đọc và khôi phục trước khi trả về, giống [`SimpleSpawn()`](code/dtk/utils.cpp#L38-L62).

### 5.4. `chkdsk` không có stdin

**Bài toán.** Trước khi sao lưu dữ liệu trên ổ, DTK chạy `chkdsk /f /x` để sửa phân vùng NTFS của ổ từng bị rút ra không đúng cách. Lệnh này từng thoát với mã 3 sau chưa tới một giây.

**Cách làm.** `ExecuteCommand()` chỉ đặt `hStdOutput` và `hStdError`, nên `chkdsk` không có stdin (mục 5.3). Câu hỏi xác nhận nào còn sót cũng không đọc được câu trả lời, và `chkdsk` dừng ngay. DTK đổi lệnh thành `cmd.exe /c echo y| chkdsk X: /f /x` ([`MDDrivePhysicalDisk.cpp`, dòng 1153-1175](code/dtk/MDDrivePhysicalDisk.cpp#L1153-L1175)). `cmd.exe` tạo một pipe nối output của `echo y` vào stdin của `chkdsk`, nên câu hỏi nào cũng nhận được `y`.

### 5.5. Bảng mã của output

**Bài toán.** DTK chạy một lệnh PowerShell và cần output của nó dưới dạng chuỗi UTF-8.

**Cách làm.** [`RunCommandCapture()`](code/dtk/metadefenderdrive.cpp#L446-L536) không biết trước output dài bao nhiêu, nên đọc tới EOF rồi mới chờ con thoát, đúng thứ tự an toàn ở mục 2.3. Pipe chỉ chở byte, không mang theo bảng mã. PowerShell có thể ghi ra pipe ở dạng UTF-16 LE kèm BOM `FF FE`. [`CapturedBytesToUtf8()`](code/dtk/metadefenderdrive.cpp#L416-L444) kiểm hai byte đầu, gặp BOM thì đổi sang UTF-8, không thì giữ nguyên.

## 6. Phạm vi áp dụng

<div align="center">

| Nhu cầu | Pipe ẩn danh |
|:---|:---|
| Chạy một lệnh con và lấy output của nó | Hợp, hoặc dùng `popen()` khi chỉ cần một chiều |
| Lấy output kèm tiến độ, hủy được giữa chừng | Hợp, nhưng tự dựng pipe để giữ pid hay handle của con |
| Nối nhiều process thành dây chuyền như shell | Hợp, đây là việc của nó |
| Cha gửi lệnh và đọc kết quả của một con sống lâu | Hợp, dùng hai pipe và tự đóng khung message |
| Hai process không họ hàng | Không dùng được, chuyển sang [pipe có tên](../named_pipe/named_pipe.md) hoặc [Unix domain socket](../../../socket/socket.md) |
| Hỏi đáp hai chiều với một fd trên Linux | Dùng `socketpair()`: hai chiều, và giữ ranh giới message với `SOCK_SEQPACKET` |
| Đọc ghi bất đồng bộ trên Windows | Không dùng được, chuyển sang named pipe |

</div>

## 7. Sai lầm thường gặp

- **Quên đóng đầu không dùng sau `fork()`.** Bên đọc không thấy EOF, bên ghi không nhận `EPIPE` (mục 2.2).
- **Tạo pipe không có `O_CLOEXEC` trong chương trình nhiều thread.** Fd lọt sang chương trình do thread khác `exec` (mục 2.2).
- **Gọi `waitpid()` trước khi đọc hết output của con.** Con dừng ở `write()` khi pipe đầy, cha chờ con mãi (mục 2.3).
- **Ghi hết input cho con rồi mới đọc output.** Cả hai cùng chặn khi hai pipe đầy (mục 2.3).
- **Truyền chuỗi từ người dùng vào `popen()`.** Lệnh chạy qua shell, nên đó là command injection (mục 2.4).
- **Coi mỗi lần `read()` là một message.** Pipe không giữ ranh giới giữa các lần ghi (mục 4.3).
- **Ghi vào `FILE*` nối với pipe mà không `fflush()`.** Bên kia chờ mãi (mục 4.3).
- **Quên rằng lệnh con thừa hưởng cả stderr.** Lỗi của nó lẫn vào pipe mà cha đang dùng cho việc khác (mục 4.5).
- **Đọc theo dòng với chương trình ghi đè dòng bằng `\r`.** Tiến độ chỉ tới khi chương trình chạy xong (mục 5.2).
- **Trên Windows, để đầu pipe của cha được thừa hưởng.** Giống quên đóng đầu không dùng sau `fork()`. Con giữ đầu ghi vào stdin của chính nó thì không bao giờ thấy EOF (mục 3.2).
- **Trên Windows, bật `STARTF_USESTDHANDLES` mà bỏ trống stdin.** Lệnh cần trả lời câu hỏi sẽ thoát ngay (mục 5.4).
- **Trên Windows, gọi `GetLastError()` sau khi đọc pipe tới EOF.** Mã nhận được là `ERROR_BROKEN_PIPE`, không phải lỗi thật (mục 3.3, 5.3).

## 8. Tóm tắt nhanh (cheat sheet)

- **Linux, tạo**: `pipe2(fd, O_CLOEXEC)`. `fd[0]` để đọc, `fd[1]` để ghi.
- **Linux, truyền cho con**: `fork()` chép bảng fd, không chép pipe. `dup2()` sang fd 0 hoặc 1 trước `exec`.
- **Linux, đóng ngay**: cha đóng đầu của con, con đóng đầu của cha.
- **Không chặn nhau**: đọc output tới EOF trước khi chờ con thoát. Ghi và đọc cùng lúc bằng `poll()` hoặc hai thread.
- **Đóng khung message**: ghi message kèm dấu kết thúc rồi `fflush()`, đọc dồn tới dấu kết thúc.
- **MDD**: stdin chở request, stdout chở response, stderr chở sự kiện. Response ghép theo thứ tự, kết quả bất đồng bộ ghép theo `async_job_id`.
- **Windows, tạo**: `CreatePipe()`, không có overlapped I/O.
- **Windows, truyền cho con**: tắt thừa hưởng ở đầu của cha, trao đủ ba handle qua `STARTUPINFO`, đóng đầu của con sau `CreateProcess()`.
- **Windows, EOF**: `ReadFile()` trả `FALSE` với `ERROR_BROKEN_PIPE`.
- **DTK**: gom stdout và stderr vào một pipe, cắt theo `\r`, giữ handle của con để `TerminateProcess()` khi người dùng hủy.

## 9. Nguồn tham khảo

- Linux man-pages: [`pipe(2)`](https://man7.org/linux/man-pages/man2/pipe.2.html), [`pipe(7)`](https://man7.org/linux/man-pages/man7/pipe.7.html) (`pipe-user-pages-soft`), [`fork(2)`](https://man7.org/linux/man-pages/man2/fork.2.html), [`dup2(2)`](https://man7.org/linux/man-pages/man2/dup2.2.html), [`open(2)`](https://man7.org/linux/man-pages/man2/open.2.html) (lý do của `O_CLOEXEC`), [`popen(3)`](https://man7.org/linux/man-pages/man3/popen.3.html), [`poll(2)`](https://man7.org/linux/man-pages/man2/poll.2.html), [`fgets(3)`](https://man7.org/linux/man-pages/man3/fgets.3.html), [`setbuf(3)`](https://man7.org/linux/man-pages/man3/setbuf.3.html) (stream nối với pipe được đệm theo khối).
- Linux 6.8: [`fs/pipe.c`](https://elixir.bootlin.com/linux/v6.8/source/fs/pipe.c#L972) (`__do_pipe_flags()`, `create_pipe_files()`, `alloc_pipe_info()`).
- Microsoft: [Anonymous Pipes](https://learn.microsoft.com/en-us/windows/win32/ipc/anonymous-pipes), [`CreatePipe`](https://learn.microsoft.com/en-us/windows/win32/api/namedpipeapi/nf-namedpipeapi-createpipe), [Creating a Child Process with Redirected Input and Output](https://learn.microsoft.com/en-us/windows/win32/procthread/creating-a-child-process-with-redirected-input-and-output), [`STARTUPINFOW`](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/ns-processthreadsapi-startupinfow) (`hStdInput` khi bật `STARTF_USESTDHANDLES`), [`ReadFile`](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-readfile) (`ERROR_BROKEN_PIPE` khi đầu ghi đã đóng), [`UpdateProcThreadAttribute`](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-updateprocthreadattribute) (`PROC_THREAD_ATTRIBUTE_HANDLE_LIST`), [`_popen`](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/popen-wpopen), [`_pclose`](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/pclose) (chờ lệnh kết thúc).
- Raymond Chen, [Programmatically controlling which handles are inherited by new processes in Win32](https://devblogs.microsoft.com/oldnewthing/20111216-00/?p=8873) (hai thread cùng `CreateProcess()` trao nhầm handle cho nhau).
- MDD, submodule `xplat` commit `d188e4a2`: `utils/os_spec/OsUtils_unix.cpp`, `utils/os_spec/ProcUtils_linux.cpp`, `client/Mdproxy_proxy.cpp`, `client/MdproxyImpl.h`, `client/mdproxy.cpp`, `client/Mdproxy.h`, `utils/Timer.h`, `3rdparty/json11/json11.cpp`. Bản chép nguyên văn, cả file và đúng từng byte, nằm trong [`code/mdd/`](code/mdd/).
- DTK, repo `mdd-drive-toolkit` commit `4dbac5b3`: `NewMetaDefender-Drive-Creator/utils.cpp`, `NewMetaDefender-Drive-Creator/FlashManager.cpp`, `NewMetaDefender-Drive-Creator/DDFlash.cpp`, `NewMetaDefender-Drive-Creator/MDDrivePhysicalDisk.cpp`, `MetadefenderDriveShared/metadefenderdrive.cpp`. Bản chép nguyên văn, cả file, nằm trong [`code/dtk/`](code/dtk/). Riêng giá trị của `OTP_SECRET_KEY` trong `utils.cpp` đã được che.
- 7-Zip 26.04: [`CPP/7zip/UI/Console/PercentPrinter.cpp`](https://github.com/ip7z/7zip/blob/26.04/CPP/7zip/UI/Console/PercentPrinter.cpp#L36-L41) (dòng tiến độ bị xóa bằng `\r` trên Windows).
