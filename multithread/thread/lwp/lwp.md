# LWP (Light-Weight Process)

> Note này đọc sau [thread.md](../thread.md) và [posix_thread.md](../posix_thread/posix_thread.md): ở đó thread là gì và được tạo bằng API nào; ở đây là thread được **ánh xạ** (mapping) xuống kernel ra sao, và chữ "LWP" từ đâu mà ra. Điều đáng ngạc nhiên nhất: chính kernel Linux gọi TID của một thread là `Pid`, còn PID của process là `Tgid` (mục 7).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64). Chương trình đo nằm trong [`code/`](code/).

## 1. Ý chính cần nắm

**LWP**, viết tắt của **Light Weight Process**, là thực thể thực thi (execution entity) mà kernel lập lịch (scheduling) được, nhẹ hơn process vì dùng chung tài nguyên của process chứa nó.

> Process là container tài nguyên; user thread là luồng thực thi (thread of execution) do thư viện/runtime thấy; LWP là execution resource mà kernel có thể schedule.

Ba điều quan trọng nhất:

- **Là gì**: thứ mà kernel lập lịch lên CPU, nằm giữa user thread (thứ chương trình thấy) và CPU. Nghĩa chính xác **phụ thuộc hệ điều hành**: ở Solaris cũ nó là một lớp riêng, ở Linux nó chỉ còn là tên gọi khác của một kernel task.
- **Để làm gì**: trong mô hình nhiều user thread trên ít kernel thread (many-to-many), LWP là "chỗ ngồi" mà thư viện thread xếp user thread vào để được chạy trên CPU.
- **Vì sao vẫn gặp trên Linux**: Linux không có lớp LWP riêng (mô hình 1:1), nhưng `ps -L` vẫn gọi cột TID là `LWP`. Biết chữ này từ đâu ra thì không nhầm LWP với process, cũng không nhầm TID với `pthread_t`.

## 2. Định nghĩa

**LWP** là một khái niệm trong hệ điều hành dùng để mô tả một thực thể thực thi nhẹ hơn process truyền thống.

Điểm quan trọng nhất: **ý nghĩa chính xác của LWP phụ thuộc vào hệ điều hành**.

Trong tài liệu Solaris cổ điển, LWP là lớp nằm giữa **user-level thread** và **kernel scheduler**. Kernel không trực tiếp lập lịch các user-level thread không gắn cố định (unbound); kernel lập lịch các LWP. Thư viện thread ở user space sẽ gán user thread lên LWP.

Trong Linux hiện đại, không có lớp LWP tách biệt giống Solaris cũ. Linux dùng mô hình thread 1:1: mỗi POSIX thread được ánh xạ tới một kernel scheduling entity. Vì vậy trong Linux, sách hoặc tool đôi khi dùng chữ LWP để chỉ kernel task tương ứng với một thread, nhưng đó không phải mô hình nhiều user thread multiplex lên một pool LWP như Solaris cũ.

Tóm gọn:

| Ngữ cảnh | LWP nghĩa là gì? |
|---|---|
| Solaris cũ | Execution resource do kernel lập lịch; user thread được thư viện thread gán lên LWP |
| Linux hiện đại | Tên khác của kernel task tương ứng với một thread trong mô hình 1:1 |
| Lý thuyết OS | Lớp trung gian nối user-level thread với kernel scheduling |

## 3. Ý nghĩa tên gọi

Gọi là **light weight process** vì LWP nhẹ hơn process truyền thống ở điểm: các LWP trong cùng một process chia sẻ nhiều tài nguyên cấp process.

Một process truyền thống thường có không gian địa chỉ (address space) riêng. Tạo process mới thì hệ điều hành phải quản lý một thực thể độc lập hơn, với không gian địa chỉ và nhiều tài nguyên riêng.

LWP thì gắn với một process đã tồn tại và chia sẻ tài nguyên của process đó, ví dụ:

- Không gian địa chỉ.
- Code segment.
- Data segment.
- Heap.
- File descriptor hoặc handle cấp process.
- Một số thuộc tính chung của process.

Nhưng LWP vẫn có trạng thái thực thi riêng, ví dụ:

- Program counter riêng.
- Tập thanh ghi (register) riêng.
- Stack riêng.
- Trạng thái lập lịch riêng.

Vì vậy LWP nhẹ hơn process, nhưng vẫn là thứ kernel lập lịch trực tiếp được trong các hệ có khái niệm LWP rõ ràng.

## 4. LWP trong mô hình thread

Mô hình cổ điển, ba tầng:

```mermaid
flowchart TD
    subgraph U["User space"]
        T1["User thread T1"]
        T2["User thread T2"]
        T3["User thread T3"]
        L["Thư viện thread / runtime scheduler"]
    end
    subgraph K["Kernel space"]
        W1["LWP 1"]
        W2["LWP 2"]
        S["Kernel scheduler"]
    end
    C["CPU cores"]
    T1 --> L
    T2 --> L
    T3 --> L
    L -->|"xếp user thread lên LWP"| W1
    L --> W2
    W1 --> S
    W2 --> S
    S -->|"xếp LWP lên CPU"| C
```

Trong mô hình này:

- **User thread** là luồng thực thi nhìn từ chương trình hoặc runtime.
- **Thư viện thread / runtime** quyết định user thread nào chạy trên LWP nào.
- **LWP** là execution resource mà kernel biết và lập lịch.
- **Kernel scheduler** quyết định LWP nào chạy trên CPU nào và chạy lúc nào.

> Mapping giữa user thread và LWP do thư viện thread hoặc runtime quản lý. Kernel lập lịch LWP, không nhất thiết biết từng user-level thread ở phía trên.

## 5. LWP trên Solaris cũ

Trên Solaris cũ, LWP là lớp trung gian rõ ràng giữa user thread và kernel scheduler. Solaris cũ là ví dụ kinh điển để hiểu LWP. Theo *Multithreaded Programming Guide* của Solaris 8: thread mặc định là unbound và được thư viện xếp lên một pool LWP; thread bound thì gắn với một LWP suốt đời. Kernel lập lịch LWP theo scheduling class (mặc định là timesharing), và mọi thread unbound trong một process dùng chung scheduling class và priority.

Ví dụ 5 user thread trên 2 LWP:

```mermaid
flowchart LR
    subgraph P["Process P"]
        T1["T1"]
        T2["T2"]
        T3["T3"]
        T4["T4"]
        T5["T5"]
        L1["LWP1"]
        L2["LWP2"]
    end
    T1 --> L1
    T2 --> L1
    T3 --> L1
    T4 --> L2
    T5 --> L2
    L1 --> CPU["Kernel lập lịch LWP lên CPU"]
    L2 --> CPU
```

Ở đây có hai loại thread quan trọng.

### 5.1. Unbound thread

**Unbound thread** không gắn cố định với một LWP cụ thể.

Thư viện thread có thể:

- Lấy một user thread runnable.
- Gán nó lên một LWP đang rảnh.
- Khi thread block ở synchronization primitive, lưu trạng thái thread trong process memory.
- Cho LWP chạy một user thread khác.

Vì vậy nhiều user thread có thể được multiplex lên một pool LWP.

### 5.2. Bound thread

**Bound thread** được gắn cố định với cùng một LWP từ lúc tạo đến lúc kết thúc.

Bound thread hữu ích khi thread cần điều khiển hoặc quan sát trực tiếp tài nguyên gắn với LWP bên dưới, ví dụ scheduling class hoặc realtime priority.

Tóm lại với Solaris cũ:

| Thành phần | Ai quản lý? |
|---|---|
| User thread | Thư viện thread |
| Mapping user thread -> LWP | Thư viện thread |
| LWP | Kernel |
| Lập lịch LWP -> CPU | Kernel scheduler |

## 6. LWP trên Solaris 9 trở đi

Từ bản 9, Solaris chuyển hẳn sang mô hình 1:1. Solaris 8 đưa thêm một thư viện thread thay thế, đặt ở `/usr/lib/lwp`, theo mô hình 1:1: mỗi thread một LWP. Từ Solaris 9, thư viện này thành thư viện mặc định trong `/usr/lib`; `/usr/lib/lwp` chỉ giữ lại để chương trình viết cho Solaris 8 vẫn chạy.

Nghĩa là Solaris mới hơn bỏ phần multiplex của mô hình cũ: thread T1 chạy trên LWP1, T2 trên LWP2, cứ thế.

Lý do chính là mô hình cũ tuy linh hoạt nhưng phức tạp, nhất là ở signal handling và concurrency. Khi mỗi thread có một LWP, kernel và thư viện thread phối hợp đơn giản hơn.

Điểm cần cẩn thận: điều này không làm mất ý nghĩa lịch sử của LWP trong Solaris cũ. Nó chỉ nói rằng implementation Solaris thay đổi theo thời gian.

## 7. LWP trên Linux hiện đại

Linux hiện đại không dùng mô hình LWP hai tầng giống Solaris cũ.

Trên Linux với glibc, pthread được triển khai bằng **NPTL** (Native POSIX Thread Library). `pthreads(7)` mô tả cả NPTL lẫn LinuxThreads trước nó đều là implementation 1:1: mỗi thread map tới một kernel scheduling entity.

Linux dùng `clone()`/`clone3()` để tạo thực thể mới với mức chia sẻ tài nguyên rất linh hoạt. Với các flag như `CLONE_VM`, `CLONE_SIGHAND`, `CLONE_THREAD`, thực thể mới nằm trong cùng nhóm thread (thread group), chia sẻ không gian địa chỉ và hành xử như thread POSIX (danh sách flag đo thật ở mục 4 của [posix_thread.md](../posix_thread/posix_thread.md)).

Đo bằng [`code/lwp_demo.cpp`](code/lwp_demo.cpp): một process có main thread và hai worker đặt tên `worker-1`, `worker-2`. Chạy nó ở nền (mỗi worker ngủ 60 giây, đủ thời gian gõ các lệnh dưới đây với PID và TID của lần chạy của bạn) rồi nhìn từ bốn phía:

```bash
g++ -std=c++17 -pthread code/lwp_demo.cpp -o /tmp/lwp_demo && /tmp/lwp_demo & sleep 0.5
# -> main:   getpid = 978843, gettid = 978843
# -> worker: getpid = 978843, gettid = 978845
# -> worker: getpid = 978843, gettid = 978846
ps -L -o pid,lwp,nlwp,comm -p 978843
# -> PID     LWP NLWP COMMAND
# -> 978843  978843    3 lwp_demo
# -> 978843  978845    3 worker-1
# -> 978843  978846    3 worker-2
ls /proc/978843/task
# -> 978843
# -> 978845
# -> 978846
grep -E '^(Name|Tgid|Pid)' /proc/978843/task/978845/status
# -> Name:   worker-1
# -> Tgid:   978843
# -> Pid:    978845
```

Đọc kết quả:

- Cả ba thread có chung PID theo `getpid()`, nhưng mỗi thread có TID riêng theo `gettid()`. TID của main thread trùng PID.
- Cột `LWP` của `ps -L` chính là TID; `NLWP` là số thread của process. `man ps` định nghĩa cột này là *"light weight process (thread) ID of the dispatchable entity (alias spid, tid)"*. Chữ LWP ở đây chỉ còn là tên gọi, không phải lớp riêng như Solaris.
- `/proc/<PID>/task/` có một thư mục cho mỗi thread, tên là TID.
- Trong `status`, kernel gọi TID là `Pid` và PID của process là `Tgid` (thread group ID). Đó là vì với kernel, mỗi thread là một task có "pid" riêng; thứ user space gọi là PID thật ra là ID của thread group.

`top -H` cũng hiện mỗi thread một dòng, và cột `PID` khi đó là TID:

```bash
top -H -b -n 1 -p 978843 | tail -n 3 | awk '{print $1, $NF}'
# -> 978843 lwp_demo
# -> 978845 worker-1
# -> 978846 worker-2
```

Thư mục của TID còn có một chỗ lạ: `ls /proc` chỉ liệt kê PID, không liệt kê TID của các thread khác main, nhưng đường dẫn `/proc/<TID>/` vẫn mở trực tiếp được:

```bash
ls /proc | grep -cx 978845
# -> 0
grep -E '^(Tgid|Pid)' /proc/978845/status
# -> Tgid:   978843
# -> Pid:    978845
```

POSIX `pthread_t` lại là một thứ khác nữa: trên Linux/glibc nó là địa chỉ khối quản lý thread (thread control block, TCB), không phải TID (mục 7 của [posix_thread.md](../posix_thread/posix_thread.md)).

Vì vậy khi thấy `ps -L`, `top -H`, hoặc tài liệu debug trên Linux dùng chữ LWP, nó đang nói tới thread mà kernel lập lịch, không phải lớp LWP trung gian kiểu Solaris cũ.

## 8. Các mô hình mapping thread và LWP

Trong lý thuyết hệ điều hành, quan hệ giữa user-level thread và kernel execution resource thường được chia thành ba mô hình.

### 8.1. Many-to-one

Nhiều user thread map vào một kernel thread hoặc một LWP.

```mermaid
flowchart LR
    T1["T1"] --> L1["LWP1"]
    T2["T2"] --> L1
    T3["T3"] --> L1
    T4["T4"] --> L1
```

Ưu điểm:

- Tạo và chuyển đổi thread có thể rất nhanh vì chủ yếu ở user space.
- Kernel ít phải quản lý nhiều execution entity.

Nhược điểm:

- Nếu LWP duy nhất bị block trong kernel, ví dụ ở một system call đọc file, toàn bộ user thread khác cũng đứng theo.
- Không tận dụng được nhiều CPU core cho các user thread đó.

Ví dụ: GNU Pth, các thư viện "green thread" đời đầu.

### 8.2. One-to-one

Mỗi user thread map vào một kernel thread hoặc LWP.

```mermaid
flowchart LR
    T1["T1"] --> L1["LWP1"]
    T2["T2"] --> L2["LWP2"]
    T3["T3"] --> L3["LWP3"]
```

Ưu điểm:

- Kernel lập lịch trực tiếp từng thread.
- Dễ tận dụng nhiều CPU core.
- Mô hình đơn giản hơn cho signal, blocking syscall và debugging.

Nhược điểm:

- Tạo quá nhiều thread có thể tốn tài nguyên kernel.
- Context switch và kernel metadata có chi phí cao hơn user-level thread thuần túy.

Linux NPTL, Solaris từ bản 9, Windows, macOS và FreeBSD đều đi theo hướng này.

### 8.3. Many-to-many

Nhiều user thread map lên nhiều LWP.

```mermaid
flowchart LR
    T1["T1"] --> L1["LWP1"]
    T2["T2"] --> L1
    T3["T3"] --> L1
    T4["T4"] --> L2["LWP2"]
    T5["T5"] --> L2
    T6["T6"] --> L2
```

Ưu điểm:

- Có thể tạo nhiều user thread hơn số LWP.
- Có thể tận dụng nhiều CPU core nếu có nhiều LWP.
- Thư viện thread có quyền tối ưu lập lịch ở user space.

Nhược điểm:

- Implementation phức tạp.
- Cần phối hợp tốt giữa kernel và thư viện thread.
- Dễ gặp vấn đề tinh vi với blocking, signal, priority và realtime behavior.

Solaris cũ là ví dụ nổi bật cho mô hình này ở tầng hệ điều hành.

> Many-to-many không biến mất mà chuyển lên tầng runtime của ngôn ngữ. Goroutine của Go, virtual thread của Java 21 và process của Erlang đều là user thread mà runtime tự multiplex lên một số ít kernel thread; bên dưới, các kernel thread đó vẫn là 1:1 với kernel.

## 9. So sánh LWP, process và user thread

| Tiêu chí | Process | User thread | LWP |
|---|---|---|---|
| Không gian địa chỉ | Thường có riêng | Chia sẻ trong process | Chia sẻ trong process chứa nó |
| Ai quản lý chính? | Kernel | Thư viện thread / runtime | Kernel |
| Ai lập lịch lên CPU? | Kernel scheduler (qua thread hoặc LWP của nó) | Thư viện thread / runtime chọn user thread nào chạy trên LWP nào; kernel mới đưa LWP đó lên CPU | Kernel scheduler |
| Chi phí tạo | Cao hơn | Thấp nếu thuần user space | Thấp hơn process, cao hơn user thread thuần |
| Chạy song song thật trên nhiều CPU? | Nhiều process thì có; một process chỉ dùng nhiều CPU cùng lúc nếu có nhiều thread/LWP | Chỉ khi được map lên nhiều LWP / kernel thread | Có |
| Ví dụ điển hình | `fork()` tạo process | Green thread, fiber, goroutine | Solaris LWP, Linux kernel task theo nghĩa thực dụng |

## 10. Sai lầm thường gặp

### 10.1. Cho rằng mỗi thread luôn có một LWP riêng

Không luôn đúng.

Ở Solaris và Linux, LWP đều là thứ kernel lập lịch: guide Solaris 8 định nghĩa LWP là *"threads in the kernel that execute kernel code and system calls"*, guide Solaris 10 gọi thẳng là *"kernel threads, also called LWPs"*; trên Linux đó là một kernel task. Chỗ khác nhau nằm ở phía trên LWP. Ở Solaris cũ, thread unbound không gắn cố định với LWP nào: thư viện thread multiplex nhiều user thread lên một pool LWP. Ở Solaris từ bản 9 và Linux, mỗi thread có đúng một LWP. Vì vậy phải hỏi rõ đang nói về hệ điều hành nào (guide Solaris 8 còn ghi chú rằng LWP của thư viện SunOS 4.0 không giống LWP của Solaris 2 đến 8).

### 10.2. Cho rằng kernel luôn biết mọi user thread

Không đúng với mô hình user-level thread hoặc many-to-many.

Trong Solaris cũ, kernel lập lịch LWP. Với unbound user thread, kernel không trực tiếp biết từng thread ở user space. Thư viện thread mới là nơi quản lý mapping user thread -> LWP. Goroutine của Go cũng vậy: kernel chỉ thấy các thread của runtime Go, không thấy từng goroutine.

### 10.3. Cho rằng POSIX thread bắt buộc một mô hình LWP cụ thể

POSIX chủ yếu chuẩn hóa API và hành vi lập trình thread. Implementation bên dưới có thể khác nhau giữa các hệ.

Ví dụ cùng là `pthread_create()`:

- Linux/glibc NPTL dùng mô hình 1:1.
- Solaris trước bản 9 mặc định multiplex user thread lên LWP.
- Các hệ khác có implementation riêng.

### 10.4. Cho rằng `pthread_t` trên Linux là TID của kernel

Không đúng.

Linux `gettid()` trả về TID của kernel. Còn `pthread_self()` trả về `pthread_t`, là định danh ở tầng pthread API; trên glibc nó là địa chỉ khối quản lý thread (mục 7 của [posix_thread.md](../posix_thread/posix_thread.md)). Hai giá trị này không phải cùng một khái niệm.

### 10.5. Cho rằng mỗi pthread có PID riêng

Không nên nói như vậy trên Linux hiện đại.

Trong một process nhiều thread trên Linux, mọi thread trong cùng nhóm thread có cùng PID khi gọi `getpid()`. Nhưng từng thread có TID riêng khi gọi `gettid()`. `ps -L` hiển thị cột LWP bằng chính TID này (mục 7).

Nói chặt hơn:

| Cách nhìn | Identifier |
|---|---|
| Process theo POSIX / user space | PID chung, lấy bằng `getpid()` |
| Thread / kernel task cụ thể | TID riêng, lấy bằng `gettid()` |
| Cột LWP trong `ps -L` | Chính là TID |
| Bên trong kernel (`/proc/<TID>/status`) | `Pid` là TID, `Tgid` là PID của process |

### 10.6. Cho rằng Linux kernel hoàn toàn không có khái niệm thread

Câu này cần hiểu theo nghĩa hẹp.

Linux kernel có dùng thuật ngữ thread trong các cơ chế như `CLONE_THREAD`, nhóm thread, thread-directed signal. Nhưng ở tầng biểu diễn và lập lịch, Linux dùng abstraction chung là task. Một thread POSIX trong Linux là một task nằm trong cùng nhóm thread và chia sẻ nhiều tài nguyên với các task khác trong nhóm.

Vì vậy câu chuẩn hơn là:

> Ở user space, ta làm việc với pthread/thread. Ở kernel Linux, scheduler làm việc với các task; thread là task chia sẻ tài nguyên và nằm trong cùng nhóm thread, chứ không phải một loại object hoàn toàn tách biệt với process.

## 11. Tóm tắt nhanh (cheat sheet)

- **LWP = thực thể thực thi mà kernel lập lịch được**, dùng chung tài nguyên của process; nghĩa chính xác tùy hệ điều hành.
- **Solaris cũ (M:N)**: thư viện thread xếp user thread lên pool LWP, kernel lập lịch LWP. Thread unbound thì được xếp động, thread bound gắn cố định một LWP.
- **Solaris 9 trở đi**: 1:1, mỗi thread một LWP (thư viện `/usr/lib/lwp` của Solaris 8 thành mặc định).
- **Linux**: 1:1, mỗi pthread là một kernel task tạo bằng `clone3()`/`clone()` với `CLONE_THREAD`. Không có lớp LWP riêng.
- **Trên Linux, "LWP" = TID**: cột `LWP` của `ps -L`, cột `PID` của `top -H`, tên thư mục trong `/proc/<PID>/task/`.
- **Kernel gọi TID là `Pid`, PID của process là `Tgid`.** `getpid()` trả `Tgid`, `gettid()` trả TID.
- **`pthread_t` không phải TID**: trên glibc nó là địa chỉ khối quản lý thread.
- **Ba mô hình**: many-to-one (nhanh, nhưng một block là đứng cả), one-to-one (đơn giản, dùng được nhiều CPU), many-to-many (linh hoạt, phức tạp; nay sống ở runtime như Go, Java 21, Erlang).

Cách nhớ:

```mermaid
flowchart LR
    subgraph S["Solaris cũ"]
        U["User thread"] -->|"thư viện thread"| W["LWP"] -->|"kernel"| C1["CPU"]
    end
    subgraph L["Linux hiện đại"]
        P["pthread"] -->|"NPTL"| T["Kernel task"] -->|"kernel"| C2["CPU"]
    end
```

> LWP là một execution resource nhẹ hơn process, chia sẻ tài nguyên của process nhưng có trạng thái thực thi riêng và được kernel lập lịch. Trong Solaris cũ, LWP là lớp trung gian giữa user thread và kernel scheduler. Trong Linux hiện đại không có lớp đó; pthread qua NPTL là 1:1, mỗi thread một kernel task với TID riêng, còn các thread trong cùng process có chung PID theo `getpid()`.

## 12. Nguồn tham khảo

- Oracle, *Multithreaded Programming Guide* (Solaris 8): [Covering Multithreading Basics](https://docs.oracle.com/cd/E19455-01/806-5257/6je9h0329/index.html), [System Scope (Bound Threads)](https://docs.oracle.com/cd/E19455-01/806-5257/mtintro-28348/index.html), [LWPs and Scheduling Classes](https://docs.oracle.com/cd/E19455-01/806-5257/6je9h0339/index.html): user thread, LWP, thread bound và unbound, scheduling class của LWP.
- Oracle, *Multithreaded Programming Guide* (Solaris 10): [Alternate Threads Library](https://docs.oracle.com/cd/E19253-01/816-5137/compile-14/index.html): thư viện `/usr/lib/lwp` của Solaris 8 thành mặc định từ Solaris 9.
- Linux man-pages: [`pthreads(7)`](https://man7.org/linux/man-pages/man7/pthreads.7.html): LinuxThreads và NPTL đều là 1:1, mỗi thread map tới một kernel scheduling entity.
- Linux man-pages: [`clone(2)`](https://man7.org/linux/man-pages/man2/clone.2.html): `CLONE_THREAD`, nhóm thread, TID và các tài nguyên được chia sẻ.
- Linux man-pages: [`gettid(2)`](https://man7.org/linux/man-pages/man2/gettid.2.html): TID riêng của từng thread, khác PID chung và khác `pthread_t`.
- Linux man-pages: [`ps(1)`](https://man7.org/linux/man-pages/man1/ps.1.html): định nghĩa cột `LWP` và `NLWP`.
- Linux man-pages: [`proc_pid_status(5)`](https://man7.org/linux/man-pages/man5/proc_pid_status.5.html): trường `Tgid` và `Pid` trong `/proc/<PID>/status`.
