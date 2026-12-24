# Pipe

> Note này đọc sau [ipc.md](../ipc.md), bảng tổng quan các kênh IPC. Điều đáng ngạc nhiên nhất: pipe chỉ chứa được 64 KiB. Process ghi vào pipe mà phía bên kia không đọc sẽ bị chặn mãi, nên chương trình chạy đúng với dữ liệu nhỏ có thể treo khi dữ liệu vượt 64 KiB (mục 4).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64). Chương trình đo nằm trong [`code/`](code/).

## 1. Ý chính cần nắm

**Pipe** là một bộ đệm có giới hạn trong kernel, nối một đầu ghi với một đầu đọc. Byte ghi vào đầu này được đọc ra ở đầu kia, đúng thứ tự.

> Pipe là bài toán producer-consumer mà kernel giải sẵn: đầy thì bên ghi chờ, rỗng thì bên đọc chờ, không cần mutex hay condition variable ở user space.

Ba điều quan trọng nhất:

- **Là gì**: một cặp file descriptor, `fd[1]` để ghi và `fd[0]` để đọc, cùng trỏ vào một bộ đệm 64 KiB trong kernel. Dữ liệu là dòng byte một chiều.
- **Để làm gì**: nối output của process này vào input của process kia. Shell nối `ls | grep` bằng pipe, và backend MDD nói chuyện với mdproxy qua ba pipe nối vào stdin, stdout và stderr của mdproxy (mục 4 của [anonymous_pipe.md](types/anonymous_pipe/anonymous_pipe.md)).
- **Vì sao phải hiểu kỹ**: bộ đệm nhỏ nên hai bên dễ chặn nhau. Bên đọc chỉ thấy EOF khi mọi đầu ghi đã đóng, còn bên ghi bị `SIGPIPE` giết khi không còn ai đọc (mục 4).

## 2. Cơ chế

### 2.1. Bộ đệm trong kernel

Kernel giữ bộ đệm ở giữa, còn hai process chỉ cầm hai file descriptor:

<p align="center">
  <img src="images/pipe.svg" alt="Bộ đệm pipe trong kernel nối process ghi với process đọc">
</p>

Đọc ghi pipe dùng đúng `read()` và `write()` như file thường, nên code đọc file chạy được trên pipe. Có ba chỗ khác file. Pipe không có `lseek()`. Byte đã đọc thì mất khỏi pipe. Và đọc pipe rỗng thì chờ bên ghi, thay vì trả EOF như khi đọc tới cuối file.

Bộ đệm mặc định gồm 16 ô, mỗi ô một page 4 KiB. Kernel gộp các lần ghi nhỏ vào cùng một page, nên 65536 lần ghi 1 byte vẫn vừa một pipe (mục 5).

### 2.2. Đường đi của dữ liệu

Pipe chạy được vì kernel thấy được cả hai process, còn hai process thì không thấy nhau. Address space của mỗi process chia làm hai nửa: nửa user ở địa chỉ thấp và nửa kernel ở địa chỉ cao (mục 2 của [virtual_memory.md](../../../../memory/virtual_memory/virtual_memory.md)). Mỗi process có page table riêng (mục 2 của [paging.md](../../../../memory/paging/paging.md)). Nửa user trong page table trỏ tới RAM riêng của từng process. Nửa kernel thì giống nhau ở mọi process, vì mỗi page table mới đều chép phần kernel từ page table gốc `swapper_pg_dir` ([`pgd_ctor()`](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/mm/pgtable.c#L126)). Nhờ vậy, dù đang chạy system call cho process nào, kernel cũng thấy cùng một bộ đệm pipe. Code ở user mode thì không đọc được nửa kernel, vì page của kernel không bật quyền cho user mode (mục 3.3 của [paging.md](../../../../memory/paging/paging.md)).

Một lần ghi rồi đọc đi qua bộ đệm như sau:

<p align="center">
  <img src="images/data_path.svg" alt="Đường đi của dữ liệu qua pipe: chép từ buf của A vào bộ đệm trong kernel, rồi chép ra buf của B">
</p>

1. **A gọi `write()`.** CPU vào kernel mode nhưng vẫn dùng page table của A, nên kernel chép được từ `buf` của A vào một page của pipe ([`pipe_write()`](https://elixir.bootlin.com/linux/v6.8/source/fs/pipe.c#L550)).
2. **B gọi `read()`.** Lúc này page table là của B, và kernel chép từ page của pipe ra `buf` của B ([`pipe_read()`](https://elixir.bootlin.com/linux/v6.8/source/fs/pipe.c#L337)).

Kernel không chép thẳng từ A sang B. Lúc A gọi `write()`, CPU chỉ dùng page table của A, nên vùng user của B không nằm trong đó, và có khi B còn chưa gọi `read()`. Bộ đệm ở giữa cho phép A ghi xong rồi làm việc khác mà không phải chờ B. Cái giá là hai lần chép: pipe chuyển được 2-3 GiB/s, còn shared memory ánh xạ cùng một page RAM vào cả hai process nên đạt 14.5 GiB/s (mục 3 của [ipc.md](../ipc.md)).

> Bản vá Meltdown (KPTI) gỡ phần lớn nửa kernel khỏi page table trong lúc chạy ở user mode. Khi vào kernel mode, nửa kernel vẫn đầy đủ và giống nhau ở mọi process, nên cơ chế trên không đổi.

## 3. Các loại pipe

Pipe có hai loại. Bên trong kernel chúng là cùng một bộ đệm, chỉ khác ở cách hai process tìm thấy nhau. Mỗi loại có note riêng:

<div align="center">

| Loại | Tạo bằng | Hai bên gặp nhau qua | Dùng giữa | Bản tương ứng trên Windows |
|:---|:---|:---|:---|:---|
| [Pipe ẩn danh](types/anonymous_pipe/anonymous_pipe.md) (anonymous pipe) | `pipe()`, `pipe2()` | File descriptor thừa hưởng qua `fork()` | Process cha và con | `CreatePipe()` |
| [Pipe có tên](types/named_pipe/named_pipe.md) (named pipe, FIFO) | `mkfifo()`, rồi `open()` | Đường dẫn trong filesystem | Mọi process có quyền mở file đó | `CreateNamedPipe()`, nhưng mạnh hơn hẳn: hai chiều, nhiều client, qua được mạng |

</div>

Chọn loại nào phụ thuộc vào một câu hỏi: hai process có phải cha con không. Cha tự tạo con thì dùng pipe ẩn danh. Không có tên nên không process lạ nào mở được nó. Hai process chạy độc lập thì cần một cái tên, tức FIFO. Cần hai chiều hay nhiều client thì chuyển sang Unix domain socket (mục 4 của [ipc.md](../ipc.md)).

`O_NONBLOCK` hay packet mode không phải loại pipe riêng. Đó là chế độ đặt lên một pipe bất kỳ (mục 5).

## 4. Tính chất chung

[`code/pipe_facts.cpp`](code/pipe_facts.cpp) đo các tính chất mà mọi code dùng pipe phải biết:

```bash
g++ -std=c++17 -O2 -Wall -Wextra code/pipe_facts.cpp -o /tmp/pipe_facts && /tmp/pipe_facts
# -> capacity (F_GETPIPE_SZ): 65536 bytes
# -> PIPE_BUF: 4096 bytes
# -> non-blocking write of 100000 bytes into an empty pipe: 65536
# -> next write when full: -1 (Resource temporarily unavailable)
# -> reader got 65536 bytes, then read() = 0 (EOF)
# -> write with no reader, SIGPIPE ignored: -1 (Broken pipe)
# -> write with no reader, default SIGPIPE: child killed by signal 13 (Broken pipe)
# -> two writers, record of   4096 bytes: 0 torn of 4000
# -> two writers, record of 131072 bytes: 3588 torn of 4000
```

- **Bộ đệm 64 KiB.** Đầy thì `write()` chặn, rỗng thì `read()` chặn. Process ghi mà phía kia không đọc sẽ dừng ở `write()` ngay khi đủ 65536 byte. Cha chờ con thoát trước khi đọc output của con là rơi đúng vào trường hợp này ([anonymous_pipe.md](types/anonymous_pipe/anonymous_pipe.md), mục 2.3).
- **EOF.** `read()` trả 0 khi mọi đầu ghi đã đóng và bộ đệm đã rỗng. Chỉ cần một đầu ghi còn mở ở bất kỳ process nào, kể cả ở chính bên đọc, thì bên đọc chờ mãi.
- **Không còn ai đọc.** `write()` gây `SIGPIPE`, mặc định giết process ghi. Bỏ qua signal này thì `write()` trả lỗi `EPIPE`. Process ghi vào pipe nên bỏ qua `SIGPIPE` và xử lý `EPIPE` tại chỗ gọi `write()`.
- **`PIPE_BUF`.** Mỗi lần ghi tối đa 4096 byte thì nguyên khối, nên hai process cùng ghi không làm xen dữ liệu (0 trên 4000 bản ghi). Ghi 131072 byte một lần thì 3588 tới 3886 trên 4000 bản ghi bị xen, qua sáu lần chạy.
- **Dòng byte, không có ranh giới message.** Ghi hai lần, bên kia có thể đọc một lần ra cả hai. Giao thức phải tự đánh dấu chỗ hết message, bằng độ dài đặt trước hoặc một chuỗi phân cách, hoặc dùng packet mode (mục 5). MDD kết thúc mỗi request và response gửi qua pipe tới mdproxy bằng chuỗi `"\t\n\t\n"`.

> Gặp pipe bị treo, câu hỏi đầu tiên là: phía bên kia có đang đọc không, và còn ai giữ đầu ghi không.

## 5. Chế độ của pipe

Ba chế độ đặt được trên một pipe bất kỳ. [`code/pipe_modes.cpp`](code/pipe_modes.cpp) đo hai chế độ ít quen thuộc hơn:

```bash
g++ -std=c++17 -O2 -Wall -Wextra code/pipe_modes.cpp -o /tmp/pipe_modes && /tmp/pipe_modes
# -> stream: writes of 100, 200, 300 bytes; reads of up to 4096 return 600
# -> packet: writes of 100, 200, 300 bytes; reads of up to 4096 return 100 200 300
# -> 1-byte writes that fit: stream 65536, packet 16
# -> packet: one write of 5000 bytes; reads of up to 8192 return 4096 904
# -> packet: write 300 bytes, read 100 -> 100, read again -> -1 (Resource temporarily unavailable)
# -> packet set by fcntl() on an existing pipe: reads return 100 200 300
# -> packet on a FIFO: open() with O_DIRECT -> -1 (Invalid argument)
# -> packet on a FIFO: fcntl() on the write end after open(), reads return 100 200 300
# -> size: default 65536, /proc/sys/fs/pipe-max-size 1048576
# -> size: set 1 byte -> 4096
# -> size: set 1 MiB -> 1048576
# -> size: set 1 MiB + 1 byte as a normal user -> -1 (Operation not permitted)
# -> size: shrink a full 64 KiB pipe to 4096 -> -1 (Device or resource busy)
```

- **Không chặn (`O_NONBLOCK`).** Đặt bằng `pipe2(fd, O_NONBLOCK)` hoặc `fcntl()`. `read()` trên pipe rỗng và `write()` trên pipe đầy trả `EAGAIN` thay vì chờ. Chế độ này dùng cùng `poll()` hay `epoll` khi một thread phải lo nhiều pipe.
- **Packet mode (`O_DIRECT`)**, có từ Linux 3.4. Bật bằng `pipe2(fd, O_DIRECT)`, hoặc bằng `fcntl()` trên đầu ghi của một pipe đã có, kể cả FIFO. Riêng `open()` một FIFO kèm `O_DIRECT` thì nhận `EINVAL`. Mỗi lần `write()` là một gói, mỗi lần `read()` lấy đúng một gói, nên pipe giữ được ranh giới message. Đổi lại có ba giới hạn. Gói lớn hơn `PIPE_BUF` bị cắt, như 5000 byte thành 4096 và 904. Đọc bằng bộ đệm nhỏ hơn gói thì phần dư bị bỏ. Và mỗi gói chiếm riêng một trong 16 ô, nên pipe chỉ chứa 16 gói dù mỗi gói 1 byte.
- **Đổi kích thước (`F_SETPIPE_SZ`).** Kích thước được làm tròn lên theo page, xin 1 byte được 4096. User thường xin được tối đa `/proc/sys/fs/pipe-max-size`, mặc định 1 MiB, xin hơn thì nhận `EPERM`. Không thu nhỏ được dưới lượng dữ liệu đang nằm trong pipe (`EBUSY`). Nới pipe lên 1 MiB giúp chuyển dữ liệu lớn nhanh hơn (mục 3 của [ipc.md](../ipc.md)).

## 6. Phạm vi áp dụng

<div align="center">

| Nhu cầu | Pipe |
|:---|:---|
| Nối output của một chương trình vào input của chương trình khác | Rất hợp, đây là việc pipe sinh ra để làm |
| Cha gửi lệnh cho con và đọc kết quả | Hợp, dùng hai pipe và đọc ghi trong cùng một vòng `poll()` hoặc trên hai thread |
| Nhiều process không họ hàng gửi log về một chỗ | Hợp với FIFO, nếu mỗi bản ghi không quá 4096 byte |
| Hai chiều, nhiều client, hỏi đáp | Không hợp, dùng Unix domain socket |
| Chuyển dữ liệu lớn liên tục | Được, nhưng shared memory hay Unix socket nhanh hơn |
| Hai process trên hai máy | Không được trên Linux. Named pipe của Windows thì đi được qua mạng |

</div>

## 7. Sai lầm thường gặp

- **Quên đóng đầu pipe không dùng sau `fork()`.** Bên đọc không bao giờ thấy EOF, bên ghi không bao giờ nhận `EPIPE` ([anonymous_pipe.md](types/anonymous_pipe/anonymous_pipe.md), mục 2.2).
- **Chờ process con thoát rồi mới đọc output.** Con ghi đủ 64 KiB thì bị chặn, cha thì chờ con mãi. Đọc tới EOF trước, rồi mới `waitpid()`.
- **Không xử lý `SIGPIPE`.** Bên đọc chết là process ghi chết theo, không để lại log nào.
- **Coi pipe là kênh message.** Một lần `read()` có thể trả nửa message, hoặc hai message dính nhau.
- **Nhiều process cùng ghi vào một pipe, mỗi lần quá 4096 byte.** Dữ liệu của các bên xen vào nhau.
- **Quên rằng mở FIFO thì `open()` chặn.** Bên đọc mở FIFO sẽ chờ tới khi có bên ghi, và ngược lại ([named_pipe.md](types/named_pipe/named_pipe.md), mục 2.3).

## 8. Tóm tắt nhanh (cheat sheet)

- **Pipe**: bộ đệm 64 KiB trong kernel, một chiều, dòng byte. `fd[1]` để ghi, `fd[0]` để đọc.
- **Đường đi**: nửa kernel giống nhau ở mọi process, nên kernel thấy cả hai bên. Dữ liệu được chép hai lần: từ `buf` của bên ghi vào bộ đệm, rồi ra `buf` của bên đọc.
- **Hai loại**: ẩn danh (`pipe()`, giữa cha và con) và có tên (`mkfifo()`, giữa mọi process). Bên dưới là cùng một bộ đệm.
- **Chờ**: đầy thì `write()` chặn, rỗng thì `read()` chặn.
- **Kết thúc**: EOF khi mọi đầu ghi đã đóng. `SIGPIPE` hoặc `EPIPE` khi mọi đầu đọc đã đóng.
- **Nguyên khối**: mỗi lần ghi tối đa 4096 byte (`PIPE_BUF`) thì không bị xen.
- **Chế độ**: `O_NONBLOCK` để không chặn, `O_DIRECT` để giữ ranh giới message, `F_SETPIPE_SZ` để nới bộ đệm tới 1 MiB.

## 9. Nguồn tham khảo

- Linux man-pages: [`pipe(7)`](https://man7.org/linux/man-pages/man7/pipe.7.html) (dung lượng, `PIPE_BUF`, EOF, `SIGPIPE`, `/proc/sys/fs/pipe-max-size`), [`pipe(2)`](https://man7.org/linux/man-pages/man2/pipe.2.html) (`pipe2()`, `O_DIRECT`), [`fcntl(2)`](https://man7.org/linux/man-pages/man2/fcntl.2.html) (`F_SETPIPE_SZ`, `F_GETPIPE_SZ`), [`fifo(7)`](https://man7.org/linux/man-pages/man7/fifo.7.html).
- POSIX: [`write()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/write.html) (ghi tối đa `PIPE_BUF` byte vào pipe thì nguyên khối).
- Linux 6.8: [`fs/pipe.c`](https://elixir.bootlin.com/linux/v6.8/source/fs/pipe.c) (gộp các lần ghi nhỏ, packet mode, `pipe_set_size()`), [`include/linux/pipe_fs_i.h`](https://elixir.bootlin.com/linux/v6.8/source/include/linux/pipe_fs_i.h) (`PIPE_DEF_BUFFERS` = 16), [`arch/x86/mm/pgtable.c`](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/mm/pgtable.c#L126) (`pgd_ctor()` chép nửa kernel vào page table mới).
- Kernel docs: [x86_64 memory map](https://docs.kernel.org/arch/x86/x86_64/mm.html) (nửa user và nửa kernel của address space), [Page Table Isolation](https://docs.kernel.org/arch/x86/pti.html) (KPTI).
