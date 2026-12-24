# Công cụ debug process và thread trên Linux

## 1. Phạm vi và mục tiêu

Bài này gom các công cụ thường dùng để quan sát và debug **process**, **thread**, **LWP/TID** và các lỗi liên quan tới **multithreading** trên Linux.

Mục tiêu không phải là học thuộc từng option, mà là biết khi gặp một triệu chứng thì nên dùng tool nào để trả lời câu hỏi nào.

Ví dụ:

- Process nào đang chạy?
- Process có bao nhiêu thread?
- Thread nào đang ăn CPU?
- Thread nào đang bị block?
- Thread đang kẹt ở syscall nào?
- Thread đang kẹt ở stack frame nào?
- Có bị deadlock, data race, FD leak, zombie process hay memory growth không?

## 2. Các ID của process và thread

Trên Linux, nếu không phân biệt rõ các ID này thì rất dễ đọc sai output của `ps`, `top`, `gdb` hoặc `/proc`.

| Tên | Ý nghĩa |
|---|---|
| PID | Process ID nhìn từ user space; với process nhiều thread, đây thường là TGID |
| PPID | PID của parent process |
| TGID | Thread group ID; trên Linux thường trùng với PID của process |
| TID | Thread ID của một kernel task cụ thể, lấy bằng `gettid()` |
| LWP | Trong nhiều tool Linux, thường là TID của thread/kernel task |
| NLWP | Number of LWPs, tức số thread trong process theo cách `ps` hiển thị |
| `pthread_t` | ID ở tầng POSIX pthread API, không nhất thiết bằng TID |

Ví dụ một process có 3 thread:

```text
PID/TGID = 1000

Thread main:   TID/LWP = 1000
Thread worker: TID/LWP = 1001
Thread io:     TID/LWP = 1002
```

Khi dùng `ps -L`, có thể thấy:

```text
PID     LWP CMD
1000    1000 app
1000    1001 app
1000    1002 app
```

Điểm nhớ nhanh:

> `PID` là process/thread group. `LWP` trong tool Linux thường là thread cụ thể, tức TID.

## 3. Cheat sheet theo triệu chứng

| Triệu chứng | Tool nên dùng trước | Mục tiêu |
|---|---|---|
| Muốn tìm PID của chương trình | `pgrep`, `pidof`, `ps` | Xác định process cần debug |
| Muốn xem cây process | `pstree`, `ps --forest` | Xem parent/child process |
| Muốn xem process có bao nhiêu thread | `ps -L`, `/proc/<PID>/task` | Liệt kê TID/LWP |
| CPU cao | `top -H`, `ps -L`, `perf` | Tìm thread nóng và hàm nóng |
| Process bị hang | `gdb`, `pstack`, `strace`, `/proc/<PID>/task/<TID>/wchan` | Tìm thread đang kẹt ở đâu |
| Nghi deadlock | `gdb thread apply all bt`, `pstack`, ThreadSanitizer | Xem stack các thread và lock wait |
| Nghi data race | ThreadSanitizer, Valgrind Helgrind/DRD | Bắt truy cập memory không đồng bộ |
| Nghi kẹt syscall/I/O | `strace`, `lsof`, `wchan` | Xem syscall/file/socket đang chờ |
| Nghi FD leak | `lsof`, `/proc/<PID>/fd` | Đếm và xem file descriptors |
| Nghi memory tăng | `pmap`, `/proc/<PID>/smaps`, `top`, `ps` | Xem virtual/resident memory |
| Có crash | `coredumpctl`, `gdb core`, sanitizer | Postmortem debugging |
| Có zombie process | `ps`, `pstree` | Tìm parent chưa `wait()` child |

## 4. Tìm process cần debug

### `pgrep`

`pgrep` tìm PID theo tên process hoặc command line.

```bash
pgrep app
pgrep -a app
pgrep -af "./app --config"
```

Ý nghĩa:

| Lệnh | Ý nghĩa |
|---|---|
| `pgrep app` | In PID của process có tên match `app` |
| `pgrep -a app` | In PID kèm command line |
| `pgrep -af pattern` | Match theo full command line |

### `pidof`

`pidof` phù hợp khi biết đúng tên executable:

```bash
pidof app
```

### `ps`

Một cách phổ biến:

```bash
ps aux | grep app
```

Nhưng khi muốn tránh match chính lệnh `grep`, có thể dùng:

```bash
pgrep -af app
```

## 5. Quan sát process bằng `ps`

`ps` cho snapshot tại một thời điểm. Nó không update liên tục như `top`.

Xem tất cả process:

```bash
ps -ef
ps aux
```

Xem một PID cụ thể:

```bash
ps -p <PID>
```

Format hữu ích khi debug:

```bash
ps -p <PID> -o pid,ppid,stat,pcpu,pmem,etime,comm,args
```

Ý nghĩa vài cột quan trọng:

| Cột | Ý nghĩa |
|---|---|
| `PID` | Process ID |
| `PPID` | Parent process ID |
| `STAT` | Trạng thái process/thread |
| `%CPU` | CPU usage |
| `%MEM` | Tỉ lệ RAM đang dùng |
| `ETIME` | Thời gian đã chạy |
| `COMM` | Tên command ngắn |
| `ARGS` | Full command line |

### Đọc trạng thái `STAT`

Một số state hay gặp:

| State | Ý nghĩa |
|---|---|
| `R` | Running hoặc runnable |
| `S` | Interruptible sleep, đang chờ event |
| `D` | Uninterruptible sleep, thường liên quan I/O/kernel wait |
| `T` | Stopped bởi signal/job control |
| `t` | Stopped bởi debugger/tracer |
| `Z` | Zombie, process đã exit nhưng parent chưa reap |

Ký tự phụ hay gặp:

| Ký tự | Ý nghĩa |
|---|---|
| `l` | Multi-threaded, dùng `CLONE_THREAD` như pthread/NPTL |
| `+` | Thuộc foreground process group |
| `<` | Priority cao |
| `N` | Nice thấp hơn, priority thấp hơn |

Ví dụ nếu thấy `Sl`, process đang sleep nhưng là process multi-threaded.

## 6. Xem thread/LWP bằng `ps -L`

Để xem từng thread của một process:

```bash
ps -L -p <PID>
```

Format rõ hơn:

```bash
ps -L -p <PID> -o pid,lwp,tid,nlwp,psr,stat,pcpu,comm,wchan
```

Ý nghĩa:

| Cột | Ý nghĩa |
|---|---|
| `PID` | PID/TGID chung của process |
| `LWP` | TID của thread/kernel task |
| `TID` | Thường cùng giá trị với `LWP` |
| `NLWP` | Tổng số thread của process |
| `PSR` | CPU core gần nhất thread chạy trên đó |
| `STAT` | State của thread |
| `%CPU` | CPU usage của thread |
| `WCHAN` | Kernel wait channel nếu thread đang sleep |

Ví dụ process single-thread:

```text
PID     LWP CMD
13978   13978 zsh
```

Ở đây `PID == LWP` vì thread duy nhất cũng là thread group leader.

Ví dụ process multi-thread:

```text
PID     LWP STAT %CPU CMD
1000    1000 Sl    0.0 app
1000    1001 Rl   98.0 app
1000    1002 Sl    0.1 app
```

Thread `LWP=1001` đang chạy nhiều CPU nhất.

## 7. Quan sát realtime bằng `top` và `htop`

### `top`

Xem toàn hệ thống:

```bash
top
```

Xem một process:

```bash
top -p <PID>
```

Xem từng thread của process:

```bash
top -H -p <PID>
```

Trong `top -H`, cột `PID` thường hiển thị TID/LWP của từng thread, không phải chỉ PID chung của process.

Quy trình tìm thread ăn CPU:

```text
1. top -H -p <PID>
2. Tìm dòng có %CPU cao
3. Ghi lại TID/LWP ở cột PID
4. Dùng gdb hoặc perf để xem thread đó đang chạy code nào
```

### `htop`

Nếu có `htop`, có thể bật/tắt hiển thị thread trong setup của `htop`.

Các thao tác hữu ích:

| Thao tác | Ý nghĩa |
|---|---|
| `F5` | Tree view |
| `F6` | Sort theo cột |
| Filter/search | Tìm process theo tên |
| Show custom thread names | Hữu ích nếu chương trình đặt tên thread |

`htop` tiện để quan sát, nhưng khi cần output chính xác để ghi log hoặc copy, `ps` thường ổn định hơn.

## 8. Quan sát process tree

### `pstree`

Xem cây process:

```bash
pstree -p
pstree -ap <PID>
```

Hiển thị thread nếu tool hỗ trợ:

```bash
pstree -pT <PID>
```

Tùy bản `pstree`, option `-T` có thể có nghĩa là hide threads. Nếu thấy output không như mong muốn, kiểm tra:

```bash
pstree --help
```

### `ps --forest`

Một cách khác:

```bash
ps -ef --forest
```

Hoặc chỉ quanh process cần debug:

```bash
ps -eo pid,ppid,stat,cmd --forest | grep -A20 -B5 <PID>
```

Cây process hữu ích khi debug:

- Parent tạo quá nhiều child.
- Child bị zombie.
- Process bị restart bởi supervisor.
- Shell script spawn nhiều process phụ.

## 9. Xem dữ liệu kernel qua `/proc`

`ps`, `top` và nhiều tool Linux đọc dữ liệu từ `/proc`. Khi cần thông tin chi tiết, có thể đọc trực tiếp.

### Process-level

```bash
cat /proc/<PID>/status
cat /proc/<PID>/cmdline
cat /proc/<PID>/limits
cat /proc/<PID>/stat
cat /proc/<PID>/sched
```

Một số đường dẫn hữu ích:

| Path | Ý nghĩa |
|---|---|
| `/proc/<PID>/status` | State, PID, PPID, Threads, signal mask, memory summary |
| `/proc/<PID>/cmdline` | Command line gốc, phân tách bằng null byte |
| `/proc/<PID>/limits` | Resource limits như open files, stack size |
| `/proc/<PID>/fd` | File descriptors đang mở |
| `/proc/<PID>/maps` | Memory mappings |
| `/proc/<PID>/smaps` | Memory mappings chi tiết hơn |
| `/proc/<PID>/sched` | Scheduler statistics |
| `/proc/<PID>/cgroup` | Cgroup của process |

Đọc `cmdline` cho dễ nhìn:

```bash
tr '\0' ' ' < /proc/<PID>/cmdline
```

Đếm file descriptors:

```bash
ls /proc/<PID>/fd | wc -l
```

### Thread-level

Mỗi thread nằm trong:

```bash
/proc/<PID>/task/<TID>
```

Liệt kê tất cả TID của process:

```bash
ls /proc/<PID>/task
```

Xem thread cụ thể:

```bash
cat /proc/<PID>/task/<TID>/status
cat /proc/<PID>/task/<TID>/comm
cat /proc/<PID>/task/<TID>/wchan
cat /proc/<PID>/task/<TID>/sched
```

Ý nghĩa:

| File | Ý nghĩa |
|---|---|
| `status` | State, TID, context switches và thông tin riêng của thread |
| `comm` | Tên thread nếu chương trình đặt tên thread |
| `wchan` | Kernel function mà thread đang sleep/block |
| `sched` | Thống kê scheduler của thread |

Nếu có quyền phù hợp:

```bash
cat /proc/<PID>/task/<TID>/stack
```

`stack` hữu ích khi thread bị kẹt trong kernel path, ví dụ I/O, futex, filesystem, network.

## 10. Xem file descriptor bằng `lsof` và `/proc/<PID>/fd`

### `lsof`

Xem tất cả file/socket process đang mở:

```bash
lsof -p <PID>
```

Chỉ xem network:

```bash
lsof -Pan -p <PID> -i
```

Ý nghĩa option hay dùng:

| Option | Ý nghĩa |
|---|---|
| `-p <PID>` | Chỉ xem process cụ thể |
| `-P` | Không resolve port name, hiển thị số port |
| `-n` | Không resolve DNS |
| `-i` | Chỉ network files/sockets |

### `/proc/<PID>/fd`

Xem link tới FD:

```bash
ls -l /proc/<PID>/fd
```

Đếm FD:

```bash
ls /proc/<PID>/fd | wc -l
```

Debug FD leak:

```text
1. Đếm FD ban đầu
2. Chạy workload
3. Đếm lại FD
4. Nếu tăng mãi, dùng lsof để xem loại FD nào tăng
```

FD leak thường gây lỗi như:

```text
EMFILE: Too many open files
```

Khi đó kiểm tra thêm:

```bash
cat /proc/<PID>/limits | grep -i files
```

## 11. Xem memory bằng `pmap`, `ps`, `top` và `/proc`

### `ps`

```bash
ps -p <PID> -o pid,vsz,rss,%mem,comm,args
```

| Cột | Ý nghĩa |
|---|---|
| `VSZ` | Virtual memory size |
| `RSS` | Resident Set Size, lượng RAM resident |
| `%MEM` | Tỉ lệ RAM physical đang dùng |

### `pmap`

```bash
pmap <PID>
pmap -x <PID>
```

`pmap -x` giúp xem mapping nào chiếm nhiều memory.

### `/proc/<PID>/smaps`

Chi tiết hơn:

```bash
cat /proc/<PID>/smaps
```

Thông tin hữu ích trong `smaps`:

- `Rss`
- `Pss`
- `Private_Clean`
- `Private_Dirty`
- `Shared_Clean`
- `Shared_Dirty`

Nếu chỉ muốn summary và kernel hỗ trợ:

```bash
cat /proc/<PID>/smaps_rollup
```

Memory growth trong multithreaded program có thể đến từ:

- Leak heap thật.
- Thread tạo quá nhiều stack.
- Thread pool tăng không kiểm soát.
- Cache không được giải phóng.
- Allocator giữ arena theo thread.
- Memory mapping chưa unmap.

## 12. Trace syscall bằng `strace`

`strace` quan sát syscall và signal ở ranh giới user space/kernel space. Nó rất hữu ích khi chương trình bị kẹt ở I/O, lock kernel-side, socket, file, process creation hoặc signal.

### Chạy chương trình dưới `strace`

```bash
strace ./app
```

### Attach vào process đang chạy

```bash
strace -p <PID>
```

### Follow thread/process con

```bash
strace -f -p <PID>
```

Với process multi-thread, `strace -f -p <PID>` attach vào tất cả thread của process đó.

### Ghi log tách theo từng thread/process

```bash
strace -ff -tt -T -p <PID> -o trace
```

Ý nghĩa:

| Option | Ý nghĩa |
|---|---|
| `-f` | Follow fork/vfork/clone, gồm thread |
| `-ff` | Ghi output mỗi tracee ra file riêng |
| `-tt` | Timestamp chi tiết |
| `-T` | Thời gian mỗi syscall |
| `-p <PID>` | Attach vào process đang chạy |
| `-o trace` | Ghi log ra file |

### Filter syscall

Chỉ trace file-related syscall:

```bash
strace -f -e trace=%file -p <PID>
```

Chỉ trace network:

```bash
strace -f -e trace=%network -p <PID>
```

Chỉ trace process lifecycle:

```bash
strace -f -e trace=%process -p <PID>
```

Chỉ trace futex:

```bash
strace -f -e trace=futex -p <PID>
```

`futex()` thường xuất hiện khi pthread mutex, condition variable hoặc thread join đang chờ ở kernel.

### Phạm vi áp dụng

Dùng `strace` khi muốn biết chương trình đang làm gì với kernel:

- Đang chờ `read()` hay `recvfrom()`?
- Đang block ở `poll()` hay `epoll_wait()`?
- Đang chờ `futex()`?
- Đang mở file nào?
- Đang fail syscall nào với errno gì?
- Có bị signal interrupt không?

Lưu ý: attach `strace` có thể làm chương trình chậm đi và đôi khi ảnh hưởng timing của race condition.

## 13. Debug stack bằng `gdb`, `pstack`, `gstack`, `eu-stack`

### `gdb` attach

```bash
gdb -p <PID>
```

Trong `gdb`:

```gdb
info threads
thread apply all bt
thread <number>
bt
```

Ý nghĩa:

| Lệnh | Ý nghĩa |
|---|---|
| `info threads` | Liệt kê thread mà gdb thấy |
| `thread apply all bt` | In backtrace của tất cả thread |
| `thread <number>` | Chuyển sang thread cụ thể trong gdb |
| `bt` | Backtrace của thread hiện tại |

`gdb` thường hiển thị LWP/TID như sau:

```text
Thread 3 (Thread 0x7f... (LWP 1002))
```

`LWP 1002` có thể đối chiếu với:

```bash
ps -L -p <PID>
ls /proc/<PID>/task
top -H -p <PID>
```

### Process bị hang

Quy trình nhanh:

```text
1. ps -L -p <PID> -o pid,lwp,stat,wchan,comm
2. gdb -p <PID>
3. info threads
4. thread apply all bt
5. Tìm thread đang chờ mutex, condvar, join, read, poll, epoll_wait, futex...
```

Nếu thấy nhiều thread kẹt ở:

```text
pthread_mutex_lock
pthread_cond_wait
pthread_join
futex
```

thì khả năng cao vấn đề liên quan tới đồng bộ thread.

### Tool lấy stack nhanh

Nếu hệ có sẵn:

```bash
pstack <PID>
gstack <PID>
eu-stack -p <PID>
```

Các tool này tiện để lấy snapshot nhanh của toàn bộ thread. Nếu không có, dùng `gdb -p <PID>` là cách phổ biến hơn.

## 14. Profile CPU bằng `perf`

`perf` dùng để biết CPU đang tốn ở hàm nào. Nó phù hợp khi process hoặc một thread ăn CPU cao.

### Xem realtime

```bash
perf top -p <PID>
```

Profile một thread cụ thể:

```bash
perf top -t <TID>
```

### Record rồi report

```bash
perf record -g -p <PID> -- sleep 10
perf report
```

Profile một TID cụ thể:

```bash
perf record -g -t <TID> -- sleep 10
perf report
```

Ý nghĩa:

| Lệnh | Dùng khi nào? |
|---|---|
| `perf top` | Muốn xem live hàm nào nóng |
| `perf record -g` | Muốn ghi profile có call graph |
| `perf report` | Xem lại profile đã record |

Nếu call stack bị thiếu symbol:

- Build chương trình với debug symbols.
- Không strip binary, hoặc giữ separate debug symbols.
- Cân nhắc build với frame pointer nếu cần call graph rõ hơn.

## 15. Debug signal và vòng đời process

### `kill`

`kill` không chỉ dùng để kill process. Nó gửi signal.

Kiểm tra process còn tồn tại không:

```bash
kill -0 <PID>
```

Dừng tạm process:

```bash
kill -STOP <PID>
```

Cho chạy tiếp:

```bash
kill -CONT <PID>
```

Yêu cầu terminate mềm:

```bash
kill -TERM <PID>
```

Kill mạnh:

```bash
kill -KILL <PID>
```

Lưu ý:

| Signal | Ý nghĩa |
|---|---|
| `SIGTERM` | Yêu cầu process tự kết thúc, có thể cleanup |
| `SIGKILL` | Kernel giết ngay, process không cleanup được |
| `SIGSTOP` | Stop process, không bắt được |
| `SIGCONT` | Resume process |
| `SIGQUIT` | Nhiều chương trình dùng để dump stack/core, tùy runtime |

### Zombie process

Nếu thấy state `Z`:

```bash
ps -eo pid,ppid,stat,cmd | grep ' Z'
```

Zombie là child đã exit nhưng parent chưa `wait()`.

Debug:

```bash
ps -o pid,ppid,stat,cmd -p <ZOMBIE_PID>
ps -p <PPID> -o pid,stat,cmd
pstree -ap <PPID>
```

Không kill được zombie trực tiếp vì nó đã chết. Cần parent reap nó, hoặc xử lý parent.

## 16. Core dump và postmortem debugging

Khi process crash, core dump giúp debug sau khi chương trình đã chết.

Kiểm tra core size limit:

```bash
ulimit -c
```

Bật core dump trong shell hiện tại:

```bash
ulimit -c unlimited
```

Nếu hệ dùng systemd-coredump:

```bash
coredumpctl list
coredumpctl info <PID>
coredumpctl gdb <PID>
```

Nếu có file core:

```bash
gdb ./app core
```

Trong `gdb`:

```gdb
bt
info threads
thread apply all bt
```

Để core dump hữu ích hơn:

- Build với `-g`.
- Giữ binary đúng version đã crash.
- Giữ debug symbols.
- Log PID, TID, version, build hash nếu có.

## 17. Bắt data race và lỗi đồng bộ

Các lỗi như data race, use-after-free giữa thread, double lock, unlock sai mutex thường không dễ thấy bằng `ps` hoặc `top`. Cần tool kiểm tra runtime.

### ThreadSanitizer

Với C/C++ dùng GCC hoặc Clang:

```bash
g++ -g -O1 -fsanitize=thread -fno-omit-frame-pointer main.cpp -pthread -o app_tsan
./app_tsan
```

ThreadSanitizer phù hợp để bắt:

- Data race.
- Lock order inversion trong một số trường hợp.
- Truy cập shared memory không được bảo vệ.

Lưu ý:

- Chạy chậm hơn bình thường.
- Không nên dùng binary TSAN cho production.
- Một số thư viện hoặc custom synchronization cần annotation riêng.

### Valgrind Helgrind và DRD

Nếu có Valgrind:

```bash
valgrind --tool=helgrind ./app
valgrind --tool=drd ./app
```

Hai tool này có thể giúp phát hiện lỗi đồng bộ pthread, nhưng thường chậm hơn rất nhiều.

### AddressSanitizer

Không phải lỗi nào trong multithreading cũng là data race. Nhiều crash đến từ memory bug.

```bash
g++ -g -O1 -fsanitize=address -fno-omit-frame-pointer main.cpp -pthread -o app_asan
./app_asan
```

ASAN hữu ích cho:

- Use-after-free.
- Heap buffer overflow.
- Stack buffer overflow.
- Double free.

## 18. Workflow theo vấn đề thường gặp

### CPU cao

```text
1. Tìm PID
   pgrep -af app

2. Xem thread nào ăn CPU
   top -H -p <PID>
   ps -L -p <PID> -o pid,lwp,psr,stat,pcpu,comm,wchan

3. Ghi lại TID/LWP nóng

4. Profile
   perf top -t <TID>
   perf record -g -t <TID> -- sleep 10
   perf report

5. Nếu cần stack tại thời điểm đó
   gdb -p <PID>
   info threads
   thread apply all bt
```

### Process bị hang hoặc không phản hồi

```text
1. Xem state process/thread
   ps -L -p <PID> -o pid,lwp,stat,wchan,comm

2. Xem syscall đang chờ
   strace -ff -tt -T -p <PID> -o trace

3. Lấy stack tất cả thread
   gdb -p <PID>
   thread apply all bt

4. Nếu thread ở kernel sleep
   cat /proc/<PID>/task/<TID>/wchan
   cat /proc/<PID>/task/<TID>/stack
```

### Deadlock

```text
1. Lấy stack tất cả thread
   gdb -p <PID>
   thread apply all bt

2. Tìm các frame như:
   pthread_mutex_lock
   pthread_cond_wait
   pthread_rwlock_wrlock
   futex

3. Đối chiếu thread nào giữ lock và thread nào chờ lock

4. Nếu tái hiện được trong môi trường test
   build với ThreadSanitizer hoặc chạy Helgrind/DRD
```

### Data race

```text
1. Tạo workload tái hiện lỗi
2. Build với ThreadSanitizer
3. Chạy workload
4. Đọc report: variable nào race, thread nào đọc/ghi, stack trace ở đâu
5. Sửa bằng mutex, atomic, condition variable hoặc thiết kế ownership rõ hơn
```

### Kẹt I/O hoặc socket

```text
1. Xem syscall
   strace -f -e trace=%file,%network -p <PID>

2. Xem FD/socket đang mở
   lsof -Pan -p <PID>

3. Xem thread nào đang block
   ps -L -p <PID> -o pid,lwp,stat,wchan,comm

4. Nếu cần stack
   gdb -p <PID>
   thread apply all bt
```

### Quá nhiều thread

```text
1. Xem số thread
   ps -p <PID> -o pid,nlwp,comm,args
   ls /proc/<PID>/task | wc -l

2. Xem từng thread
   ps -L -p <PID> -o pid,lwp,stat,pcpu,comm,wchan

3. Kiểm tra stack size limit
   cat /proc/<PID>/limits | grep -i stack

4. Lấy stack để biết thread được tạo bởi luồng logic nào
   gdb -p <PID>
   thread apply all bt
```

### FD leak

```text
1. Đếm FD
   ls /proc/<PID>/fd | wc -l

2. Xem limit
   cat /proc/<PID>/limits | grep -i files

3. Xem loại FD
   lsof -p <PID>

4. Chạy workload và quan sát FD có tăng mãi không
```

### Memory tăng

```text
1. Xem RSS/VSZ
   ps -p <PID> -o pid,vsz,rss,%mem,comm

2. Xem mapping
   pmap -x <PID>

3. Xem smaps nếu cần chi tiết
   cat /proc/<PID>/smaps_rollup
   cat /proc/<PID>/smaps

4. Nếu nghi memory bug
   build với AddressSanitizer
```

### Crash

```text
1. Bật core dump trước khi chạy nếu cần
   ulimit -c unlimited

2. Nếu systemd quản lý core
   coredumpctl list
   coredumpctl gdb <PID>

3. Trong gdb
   bt
   info threads
   thread apply all bt

4. Nếu tái hiện được
   chạy lại với ASAN/TSAN tùy loại lỗi
```

## 19. Thói quen hỗ trợ debug thread

Một số việc nên làm trong code hoặc build để tool phát huy tác dụng:

- Đặt tên thread bằng `pthread_setname_np()` hoặc API tương đương.
- Log cả PID và TID trong log.
- Build debug với `-g`.
- Khi profile stack, cân nhắc `-fno-omit-frame-pointer`.
- Dùng `-pthread` khi build chương trình pthread.
- Giữ debug symbols tương ứng với binary chạy thật.
- Dùng thread pool có giới hạn thay vì tạo thread không kiểm soát.
- Với shared state, ghi rõ ownership và lock bảo vệ dữ liệu nào.
- Khi có condition variable, luôn kiểm tra điều kiện trong vòng lặp.
- Với atomic, ghi rõ memory ordering nếu không dùng default sequential consistency.

Ví dụ log hữu ích:

```text
[pid=1000 tid=1002 worker-3] start job id=42
```

Khi thấy `tid=1002`, có thể đối chiếu ngay với:

```bash
ps -L -p 1000
top -H -p 1000
/proc/1000/task/1002
gdb thread có LWP 1002
```

## 20. Bảng tóm tắt tool

| Tool | Dùng để làm gì? | Câu hỏi nó trả lời tốt |
|---|---|---|
| `pgrep`, `pidof` | Tìm PID | Process ở đâu? |
| `ps` | Snapshot process/thread | State, PID, LWP, CPU, memory là gì? |
| `top`, `htop` | Quan sát realtime | Ai đang ăn CPU ngay lúc này? |
| `pstree` | Xem cây process | Ai là parent/child? |
| `/proc` | Xem dữ liệu kernel expose | Process/thread có thông tin chi tiết gì? |
| `lsof` | Xem file/socket mở | Có FD leak hay kẹt file/socket nào không? |
| `pmap` | Xem memory mapping | Memory nằm ở mapping nào? |
| `strace` | Trace syscall/signal | Process đang gọi syscall gì? |
| `gdb` | Debug stack/state | Thread đang đứng ở dòng/hàm nào? |
| `pstack`, `gstack`, `eu-stack` | Lấy stack nhanh | Các thread đang ở stack nào? |
| `perf` | Profile CPU | Hàm nào tốn CPU? |
| ThreadSanitizer | Detect data race | Shared memory có race không? |
| Helgrind/DRD | Detect lỗi pthread sync | Có lock misuse/race không? |
| AddressSanitizer | Detect memory bug | Có use-after-free/overflow không? |
| `coredumpctl` | Debug crash sau khi chết | Core dump và backtrace là gì? |

## 21. Nguồn tham khảo

- Linux man-pages, `ps(1)`: thread display, `LWP`, `TID`, `NLWP`, `STAT`, `WCHAN`.
- Linux man-pages, `proc_pid_task(5)`: `/proc/<PID>/task/<TID>` chứa thông tin từng thread.
- Linux man-pages, `strace(1)`: trace syscall/signal, `-f`, `-ff`, `-p`, `-tt`, `-T`.
- Linux man-pages, `perf(1)`: bộ công cụ performance analysis trên Linux.
- GDB documentation: `info threads`, `thread apply all bt`, attach process.
- GCC/Clang documentation: ThreadSanitizer và AddressSanitizer.
- Valgrind documentation: Helgrind và DRD.