# IPC (Inter-Process Communication)

> Note này đọc sau [process.md](../process.md): mỗi process có address space riêng, nên biến thường không dùng chung được. Điều đáng ngạc nhiên nhất: chọn kênh IPC hiếm khi là chuyện tốc độ. Pipe, Unix socket và shared memory đều mất khoảng 5 µs cho một lượt hỏi đáp, còn TCP qua localhost chậm gấp khoảng 3 lần (mục 3). Thứ quyết định là hai bên tìm thấy nhau thế nào, dữ liệu có dạng gì, và chuyện gì xảy ra khi một bên chết.
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), 22 CPU. Chương trình đo nằm trong [`code/`](code/).

## 1. Ý chính cần nắm

**IPC** (inter-process communication) là các cách để process gửi dữ liệu, báo sự kiện và đồng bộ với nhau. Note này so sánh các kênh và cách chọn, không đi sâu vào từng kênh.

> Hai process không đọc được bộ nhớ của nhau. Mọi kênh IPC đều đi qua kernel: kernel chép dữ liệu hộ (pipe, socket), hoặc cho hai bên cùng map một vùng nhớ (shared memory).

Ba điều quan trọng nhất:

- **Là gì**: pipe, FIFO, Unix domain socket, TCP qua localhost, shared memory, message queue, signal, file kèm khóa. Mỗi loại là một cách kernel làm trung gian.
- **Để làm gì**: tách một chương trình thành nhiều process để cô lập lỗi, chạy với quyền khác nhau hay viết bằng ngôn ngữ khác nhau, rồi nối chúng lại. MDD là ví dụ: backend, mdproxy, MD Core và UI là các process riêng (mục 5).
- **Vì sao phải chọn kỹ**: các kênh khác nhau ở năm điểm. Hai bên tìm thấy nhau thế nào, một chiều hay hai chiều, dòng byte hay message, ai lo phần chờ, và một bên chết thì sao (mục 2).

## 2. Các kênh IPC

<div align="center">

| Kênh | Hai bên gặp nhau qua | Chiều | Dữ liệu | Một bên chết thì sao |
|:---|:---|:---|:---|:---|
| [Pipe](pipe/pipe.md) (`pipe()`) | File descriptor thừa hưởng qua `fork()` | Một chiều | Dòng byte | Bên đọc nhận EOF, bên ghi nhận `SIGPIPE` |
| [FIFO](pipe/types/named_pipe/named_pipe.md) (`mkfifo`) | Đường dẫn trong filesystem | Một chiều | Dòng byte | Như pipe |
| [Unix domain socket](socket/socket.md) (`AF_UNIX`) | `socketpair()`, đường dẫn, hoặc tên trừu tượng | Hai chiều | Dòng byte, hoặc message (`SOCK_SEQPACKET`) | Bên kia nhận EOF hoặc `EPIPE` |
| TCP qua `127.0.0.1` | Số port | Hai chiều | Dòng byte | Như Unix socket |
| [Shared memory](shared_memory/shared_memory.md) (`mmap`, `shm_open`) | Thừa hưởng, hoặc tên | Hai chiều | Vùng nhớ, tự định dạng | Không ai được báo, trừ khi dùng robust mutex |
| Message queue (`mq_open`) | Tên | Hai chiều | Message có độ ưu tiên | Message còn nằm lại trong queue |
| Signal (`kill()`) | PID | Một chiều | Chỉ một con số | Không áp dụng |
| File kèm `flock()` | Đường dẫn | Hai chiều | Nội dung file | Kernel tự unlock |

</div>

Cách gặp nhau là điểm khác lớn nhất. Kênh thừa hưởng qua `fork()` chỉ dùng được giữa cha và con, nhưng không có tên nên không process nào khác chen vào được. Kênh có tên dùng được giữa các process không họ hàng (unrelated processes), đổi lại phải lo quyền truy cập, tên còn sót và bên nào tạo trước (mục 3.4, 4.1, 4.2 và 4.3 của [named_mutex.md](../../mutex/types/named_mutex/named_mutex.md)).

Dạng dữ liệu quyết định ai phải đóng khung message. Pipe, FIFO và TCP chỉ là dòng byte: ghi hai lần 100 byte, bên kia có thể đọc một lần ra 200 byte. Giao thức phải tự đánh dấu chỗ hết message, bằng độ dài đặt trước hoặc một chuỗi phân cách.

Kênh đi qua kernel còn lo phần chờ và báo khi bên kia chết. Bộ đệm đầy thì bên ghi bị chặn, rỗng thì bên đọc bị chặn, đúng bài toán [producer-consumer](../../producer-consumer/producer-consumer.md) mà kernel giải sẵn. Một bên đóng kênh thì bên kia nhận EOF hoặc `SIGPIPE`. Shared memory không qua kernel ở mỗi lần đọc ghi, nên không có hai thứ đó. Hai bên phải tự đồng bộ bằng semaphore hoặc mutex dùng chung giữa process ([process_shared_mutex.md](../../mutex/types/process_shared_mutex/process_shared_mutex.md)). Muốn biết bên kia chết thì dùng robust mutex ([robust.md](../../mutex/types/robust/robust.md)).

## 3. So sánh hiệu năng

[`code/ipc_bench.cpp`](code/ipc_bench.cpp) đo giữa process cha và con: 100000 lượt hỏi đáp 64 byte, rồi chuyển 1 GiB theo khối 64 KiB.

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/ipc_bench.cpp -o /tmp/ipc_bench && /tmp/ipc_bench
# -> pipe    round trip   5.57 us, throughput   2.05 GiB/s
# -> pipe_1m round trip   4.66 us, throughput   5.29 GiB/s
# -> unix    round trip   5.86 us, throughput   8.55 GiB/s
# -> tcp     round trip  13.71 us, throughput   5.67 GiB/s
# -> shm     round trip   4.79 us, throughput  14.46 GiB/s
```

Khoảng giá trị qua ba lần chạy:

<div align="center">

| Kênh | Hỏi đáp 64 byte (µs) | Băng thông (GiB/s) |
|:---|---:|---:|
| Pipe, bộ đệm mặc định 64 KiB | 4.91 - 5.57 | 2.05 - 3.00 |
| Pipe nới lên 1 MiB (`F_SETPIPE_SZ`) | 4.66 - 5.67 | 2.91 - 5.29 |
| Unix domain socket (`socketpair`) | 5.72 - 5.96 | 8.55 - 9.40 |
| TCP qua `127.0.0.1` | 13.71 - 16.28 | 5.67 - 5.86 |
| Shared memory + semaphore | 4.23 - 5.29 | 14.46 - 14.71 |

</div>

- **Hỏi đáp nhỏ: gần như ngang nhau, trừ TCP.** Mỗi lượt phải đánh thức thread ở process kia hai lần, và chi phí đó lớn hơn hẳn việc chép 64 byte. Shared memory không nhanh hơn ở đây vì vẫn chờ bằng semaphore.
- **Dữ liệu lớn: shared memory nhanh nhất, rồi tới Unix socket.** Pipe chậm nhất vì bộ đệm chỉ 64 KiB: mỗi khối 64 KiB làm đầy pipe, bên ghi phải ngủ chờ bên đọc. Nới pipe lên 1 MiB giúp được, nhưng kết quả dao động nhiều.
- **TCP qua localhost** chậm gấp khoảng 3 lần ở hỏi đáp nhỏ, vì gói tin đi qua cả stack TCP/IP dù không ra khỏi máy.

> Với MDD, vài micro giây cho một lượt hỏi đáp không đáng kể so với một file mất cả giây trên MD Core. Hãy chọn kênh theo các tiêu chí ở mục 2, không theo bảng này.

## 4. Chọn kênh IPC

<div align="center">

| Nhu cầu | Chọn |
|:---|:---|
| Process cha gửi lệnh cho process con và đọc kết quả | Pipe nối vào stdin và stdout của con |
| Nhiều client nói chuyện với một daemon trên cùng máy | Unix domain socket |
| Client ở máy khác, hoặc cần nói HTTP | TCP |
| Dữ liệu lớn, đọc ghi thường xuyên, các process tin nhau | Shared memory kèm mutex hoặc semaphore dùng chung |
| Chỉ cần báo "dừng lại" hay "đã xong" | Signal |
| Loại trừ lẫn nhau giữa các script | `flock()` trên một file |

</div>

## 5. IPC trong MDD

Các process chính của MDD và kênh giữa chúng:

<p align="center">
  <img src="images/mdd_ipc.svg" alt="Các process của MDD và kênh IPC giữa chúng">
</p>

<div align="center">

| Hai bên | Kênh | Chở gì |
|:---|:---|:---|
| Backend và mdproxy | Ba pipe ẩn danh nối vào stdin, stdout, stderr của mdproxy | Request, response JSON và sự kiện bất đồng bộ |
| Backend, UI Electron, LCD daemon | WebSocket trên TCP port 8081, backend làm server | Mọi lệnh và thông báo của UI và màn hình LCD |
| mdproxy và MD Core | HTTP: `POST /file` tới port 8008, webhook về port 11818 | File cần quét và kết quả quét |
| Backend và MD Core | HTTP tới port 8008 | Đăng nhập, cấu hình, tiến độ từng file |
| Kernel và backend | Netlink socket (`NETLINK_KOBJECT_UEVENT`) | Sự kiện cắm, rút ổ USB |
| Backend và các script | `popen()`, pipe, `kill(-pgid, SIGTERM)` | Chạy script, đọc output, dừng cả nhóm process |

</div>

MDD không dùng shared memory hay message queue. Unix socket có ở hai chỗ, phân tích ở mục 11 của [socket.md](socket/socket.md#11-ứng-dụng-trên-linux). `FileMover` của SMC nói chuyện với một helper chạy root qua `socketpair()`. `mdd-power-key` báo sẵn sàng cho systemd bằng một datagram, và nhận fd của inhibitor từ logind qua D-Bus. Các kênh còn lại là pipe, TCP qua localhost, signal, netlink hoặc file. Kênh giữa backend và mdproxy được phân tích ở mục 4 của [anonymous_pipe.md](pipe/types/anonymous_pipe/anonymous_pipe.md).

## 6. Kênh tương ứng trên Windows

<div align="center">

| Linux | Windows |
|:---|:---|
| `pipe()` | `CreatePipe()` |
| FIFO, Unix domain socket | Named pipe (`CreateNamedPipe`, tên `\\.\pipe\<tên>`). Windows 10 từ bản 1803 cũng có `AF_UNIX` |
| `shm_open()` + `mmap()` | `CreateFileMapping()` + `MapViewOfFile()` |
| Signal | Không có bản tương đương đầy đủ. Thường dùng event có tên, hoặc `TerminateProcess()` |

</div>

## 7. Sai lầm thường gặp

- **Chọn kênh theo bảng tốc độ.** Trừ TCP, các kênh đều mất khoảng 5 µs cho một lượt hỏi đáp nhỏ (mục 3). Cách hai bên gặp nhau và cách xử lý khi một bên chết quan trọng hơn (mục 2).
- **Coi dòng byte là message.** Pipe, TCP và Unix socket kiểu `SOCK_STREAM` không giữ ranh giới message. Bên đọc nhận nửa message, hoặc hai message dính nhau.
- **Không tính trường hợp bên kia chết.** Ghi vào pipe hay socket không còn ai đọc gây `SIGPIPE`, mặc định giết process ghi. Với shared memory thì không ai được báo.
- **Dùng shared memory mà không đồng bộ.** Kernel không lo phần chờ cho vùng nhớ dùng chung, nên hai bên đọc ghi chồng lên nhau.
- **Mở kênh có tên mà không kiểm soát ai được dùng.** Port TCP trên localhost, file socket hay tên shared memory đều để process khác trên máy kết nối tới.

## 8. Tóm tắt nhanh (cheat sheet)

- **IPC luôn đi qua kernel**: kernel chép dữ liệu hộ, hoặc cho hai bên cùng map một vùng nhớ.
- **Gặp nhau**: thừa hưởng qua `fork()` (pipe, `socketpair`), hoặc qua tên (FIFO, Unix socket, port, `shm_open`).
- **Dạng dữ liệu**: dòng byte (pipe, FIFO, TCP), message (`SOCK_SEQPACKET`, message queue), vùng nhớ (shared memory), một con số (signal).
- **Một bên chết**: pipe và socket báo bằng EOF hoặc `SIGPIPE`. Shared memory thì không báo.
- **Tốc độ hỏi đáp nhỏ**: khoảng 5 µs cho pipe, Unix socket và shared memory, khoảng 14 µs cho TCP. Hiếm khi là lý do để chọn.
- **Dữ liệu lớn**: shared memory nhanh nhất, rồi tới Unix socket. Pipe chậm nhất với bộ đệm mặc định.

## 9. Nguồn tham khảo

- Linux man-pages: [`pipe(7)`](https://man7.org/linux/man-pages/man7/pipe.7.html) (EOF, `SIGPIPE`), [`fifo(7)`](https://man7.org/linux/man-pages/man7/fifo.7.html), [`unix(7)`](https://man7.org/linux/man-pages/man7/unix.7.html) (abstract namespace), [`socketpair(2)`](https://man7.org/linux/man-pages/man2/socketpair.2.html), [`netlink(7)`](https://man7.org/linux/man-pages/man7/netlink.7.html), [`shm_overview(7)`](https://man7.org/linux/man-pages/man7/shm_overview.7.html), [`sem_overview(7)`](https://man7.org/linux/man-pages/man7/sem_overview.7.html), [`mq_overview(7)`](https://man7.org/linux/man-pages/man7/mq_overview.7.html), [`signal(7)`](https://man7.org/linux/man-pages/man7/signal.7.html), [`flock(2)`](https://man7.org/linux/man-pages/man2/flock.2.html), [`fcntl(2)`](https://man7.org/linux/man-pages/man2/fcntl.2.html) (`F_SETPIPE_SZ`).
- Microsoft: [Interprocess Communications](https://learn.microsoft.com/en-us/windows/win32/ipc/interprocess-communications), [Pipes](https://learn.microsoft.com/en-us/windows/win32/ipc/pipes), [AF_UNIX comes to Windows](https://devblogs.microsoft.com/commandline/af_unix-comes-to-windows/).
- MDD, submodule `xplat` commit `1443e573`: `utils/os_spec/OsUtils_unix.cpp`, `client/Mdproxy_proxy.cpp`, `client/Mdproxy.h`, `client/mdproxy.cpp`, `client/infection/FileResultQuery.h`.
- MDD, submodule `mdd-drive-backend` commit `8ed6f87f`: `MsgServer.h`, `GenSupportPackage.h`, `MdCoreSppRunner.h`, `DiskMonitor.cpp`; `mdd-drive-lcd` commit `1bcaa74`: `MsgClient.h`.
