# Process

> Note nền tảng của nhóm `multithread/`, không cần đọc note nào trước; đọc tiếp [thread.md](../thread/thread.md). [capabilities.md](../../os/linux/capabilities/capabilities.md) và [cgroup.md](../../os/linux/cgroup/cgroup.md) đều giả định bạn đã đọc note này. Điều đáng ngạc nhiên nhất: `fork()` trong một chương trình nhiều thread chỉ mang theo **một** thread, nhưng mang theo cả mutex mà các thread kia đang giữ (mục 3.3).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), `ulimit -s` = 8192. Chương trình đo nằm trong [`code/`](code/).

## 1. Ý chính cần nắm

**Process** là một chương trình đang chạy, được hệ điều hành cấp không gian địa chỉ (address space) và tài nguyên riêng.

> Process là cái "hộp" chứa tài nguyên. Thread là dòng lệnh đang chạy bên trong cái hộp đó ([thread.md](../thread/thread.md)).

Ba điều quan trọng nhất:

- **Là gì**: một instance của chương trình đang chạy, gồm không gian địa chỉ riêng, bảng file descriptor (file descriptor table), quyền hạn (credentials), và ít nhất một thread.
- **Để làm gì**: **cô lập**. Process này không đọc ghi được bộ nhớ của process khác bằng con trỏ, crash thì không kéo process khác theo, và mỗi process có thể chạy với quyền khác nhau.
- **Vì sao tốn hơn thread**: mỗi process cần page table và cấu trúc quản lý riêng, và muốn trao đổi dữ liệu với process khác thì phải qua IPC.

Một chương trình khi chạy luôn có ít nhất một process. Bên trong process đó luôn có ít nhất một thread, thường gọi là **main thread**. Nếu chương trình tạo thêm thread, các thread mới nằm cùng process với main thread:

```mermaid
flowchart LR
    F["File thực thi app trên đĩa"] -->|chạy| P["Process P"]
    P --> M["Main thread: luôn có"]
    P -.->|tạo thêm khi cần| W1["Worker thread 1"]
    P -.-> W2["Worker thread 2"]
```

## 2. Định nghĩa

**Process** là một instance của chương trình đang được hệ điều hành nạp vào bộ nhớ để thực thi.

Khi bạn biên dịch một file C++ thành file thực thi, file đó vẫn chỉ là chương trình nằm trên ổ đĩa. Khi bạn chạy file đó, hệ điều hành tạo ra một process.

Ví dụ:

```bash
g++ main.cpp -o app
./app
```

Khi `./app` chạy, hệ điều hành tạo một process mới cho chương trình `app`.

Một process thường có:

- PID, tức process ID.
- Không gian địa chỉ ảo riêng.
- Code segment.
- Data segment.
- Heap.
- Stack của từng thread, ít nhất là stack của main thread.
- Bảng file descriptor hoặc handle.
- Quyền hạn: user, group, capability. Trên Linux, kernel thật ra lưu phần này theo từng thread (xem mục 2 của [thread.md](../thread/thread.md)).
- Cách xử lý signal (signal disposition), thư mục làm việc hiện tại, biến môi trường.

Trạng thái CPU, gồm các thanh ghi (register) và program counter, không thuộc về process mà thuộc về **từng thread**. Với process chỉ có một thread thì hai thứ trùng nhau, nên hay bị nói gộp thành "trạng thái của process".

Điểm quan trọng nhất: **mỗi process có không gian bộ nhớ riêng**.

Nếu có hai process cùng chạy từ một chương trình, chúng vẫn là hai thực thể riêng, mỗi bên một không gian địa chỉ.

Process A không thể dùng con trỏ để đọc hay ghi bộ nhớ của process B: con trỏ của A luôn được dịch qua page table của chính A, nên cùng một địa chỉ ảo ở hai process là hai ánh xạ (mapping) độc lập. Hai process vẫn có thể dùng chung một page vật lý khi không bên nào ghi vào đó, ví dụ code của cùng một chương trình hay thư viện, hoặc các page ngay sau `fork()` nhờ copy-on-write. Nhưng kernel bảo đảm một bên ghi thì bên kia không thấy (mục 3 có đo thật). Muốn chạm vào bộ nhớ của process khác thì phải nhờ kernel, qua shared memory, `ptrace` hoặc `process_vm_writev`, và phải có quyền. Debugger như `gdb` làm đúng như vậy.

## 3. Khởi tạo process

Khi bạn chạy một chương trình, hệ điều hành không chỉ "nhảy vào main" ngay lập tức. Nó phải chuẩn bị môi trường chạy cho process.

Trên Linux/Unix, "chạy một file thực thi" gồm hai việc tách rời:

- `fork()` tạo process mới, là bản sao của process đang gọi.
- `execve()` nạp một chương trình khác vào process đó, thay toàn bộ bộ nhớ cũ.

Shell chạy `./app` bằng đúng hai bước này. Windows gộp cả hai vào một lời gọi `CreateProcess()`.

Luồng khởi tạo khi gõ `./app` trong shell:

| Bước | Ai làm | Việc |
|---:|---|---|
| 1 | Shell (process cha) | Gọi `fork()`. Kernel tạo một task mới (trên Linux là `task_struct`, đóng vai process control block, PCB), copy page table theo kiểu copy-on-write, copy bảng file descriptor, rồi đưa process con vào hàng đợi chạy (run queue). |
| 2 | Process con | Gọi `execve("./app", argv, envp)`. |
| 3 | Kernel | Đọc header ELF của `app`, bỏ toàn bộ không gian địa chỉ cũ, tạo không gian địa chỉ mới. |
| 4 | Kernel | Map code và data của file vào bộ nhớ, dành vùng BSS (điền sẵn 0), đặt heap phía sau BSS. Lúc này điểm cuối heap (program break) trùng điểm đầu nên heap còn rỗng; `malloc`/`new` sẽ dời nó lên khi cần. |
| 5 | Kernel | Tạo stack cho main thread, đặt `argc`, `argv` và biến môi trường lên đó. |
| 6 | Kernel | Nếu `app` link động: map thêm dynamic loader (`ld-linux-x86-64.so.2`) và cho CPU bắt đầu chạy ở đó. Nếu link tĩnh: chạy thẳng `_start` của `app`. |
| 7 | Dynamic loader | Map các thư viện `.so` (`libc.so.6`, `libstdc++.so.6`), nối địa chỉ các hàm thư viện, rồi nhảy vào `_start` của `app`. |
| 8 | C runtime | `_start` gọi `__libc_start_main`: chạy constructor của biến global, gọi `main()`, rồi lấy giá trị `main()` trả về để gọi `exit()`. |

Ví dụ `fork()` trong C++:

```cpp
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>

int counter = 0;

int main() {
    pid_t pid = fork();

    if (pid == -1) {
        std::cerr << "fork failed\n";
        return 1;
    }

    if (pid == 0) {
        ++counter;
        std::cout << "Child  counter = " << counter << ", &counter = " << &counter << '\n';
    } else {
        wait(nullptr);
        std::cout << "Parent counter = " << counter << ", &counter = " << &counter << '\n';
    }

    return 0;
}
```

Lưu đoạn trên thành `fork_demo.cpp` rồi chạy. Thứ tự in luôn như vậy vì cha `wait` con xong mới in; địa chỉ đổi mỗi lần chạy do ASLR:

```bash
g++ -std=c++17 fork_demo.cpp -o fork_demo && ./fork_demo
# -> Child  counter = 1, &counter = 0x5e88628c2274
# -> Parent counter = 0, &counter = 0x5e88628c2274
```

Lý do:

- `fork()` tạo process con từ process cha.
- Sau `fork()`, process cha và process con có hai không gian địa chỉ riêng.
- `&counter` ở hai bên in ra **cùng một địa chỉ ảo**. Sau khi con ghi, địa chỉ đó ở hai process trỏ tới hai page vật lý khác nhau (mục 3.1), nên con sửa thì cha không thấy.

### 3.1. Copy-on-write khi `fork()`

Trên nhiều hệ điều hành hiện đại, `fork()` không copy toàn bộ bộ nhớ ngay lập tức. Nó thường dùng kỹ thuật **copy-on-write**.

Ý tưởng:

- Ban đầu process cha và process con cùng trỏ đến các page bộ nhớ giống nhau.
- Kernel đánh dấu các page ghi được thành read-only ở cả hai bên.
- Bên nào ghi trước sẽ gây page fault. Kernel copy page đó thành bản riêng cho bên ghi rồi cho ghi tiếp; bên kia giữ page cũ.
- Nhờ vậy `fork()` nhanh hơn nhiều so với việc copy toàn bộ bộ nhớ ngay từ đầu. Nhưng `fork()` vẫn phải copy page table, nên process đang dùng càng nhiều bộ nhớ thì `fork()` càng chậm.

Với ví dụ `counter` ở trên:

| Thời điểm | Parent thấy `counter` ở | Child thấy `counter` ở |
|---|---|---|
| Ngay sau `fork()` | Page X (read-only, dùng chung) | Page X (read-only, dùng chung) |
| Child chạy `++counter` | Page X | Page X', bản copy riêng của child |

Nhìn từ chương trình, mỗi process vẫn có bộ nhớ riêng. Copy-on-write chỉ là tối ưu bên dưới của hệ điều hành.

### 3.2. Thuộc tính sau `fork()` và `execve()`

| Thuộc tính | Sau `fork()`, ở process con | Sau `execve()` |
|---|---|---|
| Bộ nhớ: code, data, heap, stack | Copy (copy-on-write) | Bỏ hết, nạp chương trình mới |
| Thread | Chỉ có **một** thread: bản sao của thread đã gọi `fork()` | Các thread khác bị hủy, chỉ còn thread gọi `execve()` |
| PID | PID mới | Giữ nguyên PID |
| File descriptor | Copy bảng fd; cha và con dùng chung offset của file đang mở | Giữ nguyên, trừ fd có cờ close-on-exec (`O_CLOEXEC`) |
| Signal handler | Copy | Handler tự viết bị đặt lại về mặc định; signal đang bị bỏ qua thì vẫn bỏ qua |
| Signal mask | Copy từ thread gọi `fork()` | Giữ nguyên |
| Biến môi trường | Copy | Lấy từ tham số `envp` của `execve()` |
| User, group, capability | Copy y nguyên | Tính lại theo setuid bit và file capability (mục 6 của [capabilities.md](../../os/linux/capabilities/capabilities.md)) |

### 3.3. Gọi `fork()` trong chương trình nhiều thread

Process con chỉ có một thread, dù process cha có bao nhiêu thread. Đo bằng [`code/fork_threads.cpp`](code/fork_threads.cpp):

```bash
g++ -std=c++17 -O0 -pthread code/fork_threads.cpp -o /tmp/fork_threads && /tmp/fork_threads
# -> parent threads before fork: 3
# -> child threads after fork:   1
```

Các thread kia biến mất, nhưng bộ nhớ của chúng vẫn được copy sang, kể cả trạng thái của mutex. Nếu lúc `fork()` có thread khác đang giữ một mutex, mutex đó sang process con ở trạng thái "đang khóa" mà không còn ai để mở; con khóa nó là treo vĩnh viễn.

> Trong process con của một chương trình nhiều thread, cho tới khi gọi `exec`, chỉ được gọi các hàm async-signal-safe. POSIX quy định như vậy; danh sách nằm trong `signal-safety(7)`, và `printf`, `malloc` không có trong đó.

## 4. Bộ nhớ của process

Mỗi process có address space riêng. Từ địa chỉ thấp lên cao, trong đó có code và biến global của chương trình (text, rodata, data, BSS), heap, vùng mmap chứa thư viện `.so` và stack của các thread khác, rồi stack của main thread.

Mỗi vùng chứa gì, từ đâu ra, vì sao địa chỉ đổi sau mỗi lần chạy, và cách đọc `/proc/<PID>/maps` nằm ở [virtual_memory.md](../../memory/virtual_memory/virtual_memory.md).

## 5. Vấn đề bộ nhớ khi dùng process

Vì mỗi process có không gian địa chỉ riêng, vấn đề bộ nhớ của process thường xoay quanh việc tách biệt và nhân bản dữ liệu.

### 5.1. Biến cùng tên ở hai process

Nếu hai process cùng có biến global `counter`, đó là hai biến khác nhau, kể cả khi địa chỉ ảo in ra giống hệt nhau như ví dụ `fork()` ở mục 3.

```cpp
int counter = 0;
```

Process A sửa `counter` không làm `counter` của process B thay đổi.

Điều này giúp process an toàn hơn về mặt bộ nhớ: process này khó làm hỏng trực tiếp bộ nhớ của process khác, và một process bị segfault cũng không kéo process khác chết theo. Ví dụ: MDD chạy OESIS SDK và phần điều phối quét (duyệt file, gửi file sang MD Core) trong một process riêng là `mdproxy`, nói chuyện với MDD core qua ba pipe stdin, stdout, stderr. Nhờ vậy `mdproxy` có segfault thì MDD core không chết theo.

### 5.2. Chi phí bộ nhớ khi tạo process

Vì mỗi process có không gian địa chỉ riêng, việc tạo nhiều process thường tốn tài nguyên hơn tạo nhiều thread.

Ngay cả khi có copy-on-write, process vẫn cần metadata riêng, page table riêng và nhiều cấu trúc quản lý riêng.

### 5.3. Chia sẻ dữ liệu giữa các process

Nếu bạn viết:

```cpp
int value = 10;
```

Rồi tạo process con bằng `fork()`, process cha và process con không còn dùng chung `value` theo nghĩa sửa trực tiếp một bên thì bên kia thấy ngay.

Muốn chia sẻ dữ liệu thật sự giữa process thì cần cơ chế riêng: shared memory (`shm_open`, hoặc `mmap` với `MAP_SHARED`, xem [shared_memory.md](ipc/shared_memory/shared_memory.md)), pipe, socket ([ipc.md](ipc/ipc.md)). Phần này chỉ cần nhớ rằng biến thường không tự động được dùng chung giữa các process.

## 6. Sai lầm thường gặp

- **Nghĩ `fork()` là chạy chương trình mới.** `fork()` chỉ nhân bản process đang chạy; nạp chương trình khác là việc của `execve()` (mục 3).
- **Coi trạng thái CPU là của process.** Thanh ghi và program counter là của từng thread (mục 2).
- **Nghĩ cùng địa chỉ ảo ở hai process luôn là hai vùng nhớ vật lý khác nhau.** Ngay sau `fork()` chúng dùng chung page vật lý; cái tách hai process ra là page table riêng cộng copy-on-write (mục 2, mục 3.1).
- **Nghĩ `fork()` copy toàn bộ bộ nhớ ngay.** Nó chỉ copy page table; page chỉ bị copy khi có một bên ghi (mục 3.1).
- **Gọi `printf` hay `malloc` trong process con sau `fork()` của chương trình nhiều thread.** Mutex mà thread khác đang giữ sang con ở trạng thái khóa, và con có thể treo vĩnh viễn (mục 3.3).
- **Nghĩ sau `fork()` cha và con vẫn dùng chung được biến thường.** Mỗi bên một bản; muốn dùng chung phải qua shared memory, pipe hay socket (mục 5.3).

## 7. Tóm tắt nhanh (cheat sheet)

- **Process = chương trình đang chạy + không gian địa chỉ riêng + ít nhất một thread.**
- **Process có**: PID, không gian địa chỉ, bảng fd, quyền hạn, cách xử lý signal, thư mục làm việc, biến môi trường. Thanh ghi và program counter thì là của từng thread.
- **Cô lập**: con trỏ của mỗi process được dịch qua page table của chính nó; một process segfault không kéo process khác chết theo.
- **Chạy chương trình mới trên Linux = `fork()` rồi `execve()`.** Windows gộp làm một: `CreateProcess()`.
- **`fork()` dùng copy-on-write**: chỉ copy page table, page bị copy khi có bên ghi.
- **`fork()` copy, `execve()` tính lại**: bảng ở mục 3.2. Credential được tính lại lúc `execve()`.
- **`fork()` trong chương trình nhiều thread chỉ mang theo thread gọi nó.** Trước khi `exec`, process con chỉ được gọi hàm async-signal-safe.
- **Bố cục bộ nhớ** (text, data, BSS, heap, vùng mmap, stack): xem [virtual_memory.md](../../memory/virtual_memory/virtual_memory.md).
- **Chia sẻ dữ liệu giữa process**: shared memory, pipe, socket. Biến thường không dùng chung được.

## 8. Nguồn tham khảo

- Linux man-pages: [`fork(2)`](https://man7.org/linux/man-pages/man2/fork.2.html), [`execve(2)`](https://man7.org/linux/man-pages/man2/execve.2.html): cái gì được copy, giữ lại, hay tính lại khi tạo process và khi nạp chương trình mới.
- Linux man-pages: [`signal-safety(7)`](https://man7.org/linux/man-pages/man7/signal-safety.7.html): danh sách hàm async-signal-safe.
- POSIX: [`fork()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/fork.html): quy định process con của chương trình nhiều thread chỉ được gọi hàm async-signal-safe cho tới khi `exec`.
