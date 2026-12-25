# Spinlock

> Note này đọc sau [mutex.md](../../mutex.md): ở đó là mutex bảo đảm điều gì, futex bên dưới và bảng các loại mutex; ở đây là loại khóa duy nhất trong bảng đó không bao giờ ngủ. Điều đáng ngạc nhiên nhất: ticket lock, loại spinlock công bằng nhất, lại sụp nặng nhất khi số thread vượt số CPU. Với 44 thread trên 22 CPU, trong khoảng nửa giây nó chỉ trao khóa được từ 3193 đến 16085 lần, trong khi TTAS trao được từ 479042 đến 686426 lần và `std::mutex` hơn 4 triệu lần, vì ticket lock chỉ trao khóa cho đúng thread cầm số kế tiếp, mà thread đó rất có thể đang không được chạy (mục 7.5).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), 22 CPU. Chương trình đo nằm trong [`code/`](code/).

## 1. Ý chính cần nắm

**Spinlock** là khóa loại trừ lẫn nhau mà thread chờ bằng cách quay vòng kiểm tra khóa ngay trên CPU (chờ bận), thay vì ngủ trong kernel như mutex.

> Mutex chờ bằng cách ngủ, spinlock chờ bằng cách đốt CPU. Spinlock chỉ có lợi khi critical section cực ngắn và thread đang giữ khóa không bao giờ bị lấy mất CPU giữa chừng; điều thứ hai thì code user space trên Linux không tự bảo đảm được.

Ba điều quan trọng nhất:

- **Là gì**: một biến 1 hoặc 4 byte cộng một vòng lặp. Thread đổi giá trị biến bằng một lệnh atomic; thất bại thì đọc lại rồi thử lại, không bao giờ gọi kernel. POSIX có `pthread_spinlock_t`; thư viện chuẩn C++ không có kiểu spinlock nào, muốn có thì tự viết trên `std::atomic` (mục 3, mục 6).
- **Để làm gì**: bỏ chi phí ngủ và đánh thức (system call `futex`, chuyển ngữ cảnh) khi critical section chỉ dài vài chục nano giây và mỗi thread chờ có một CPU riêng. Không tranh chấp, một cặp lock + unlock của TAS hay TTAS tự viết tốn chưa tới một nửa `std::mutex`: 5,4 ns so với 12,9 ns trên P-core của máy này (mục 7.2). Chỗ hợp nhất là bên trong kernel, nơi giữ spinlock đồng nghĩa với đã tắt preemption (mục 5.3).
- **Vì sao hầu như không nên dùng trong code ứng dụng**: khi thread giữ khóa không chạy (bị kernel lấy CPU, đang chờ I/O, đã chết), mọi thread chờ quay vô ích. Đo trên máy này, cùng 880000 lần lock với 44 thread trên 22 CPU: `std::mutex` xong trong khoảng 132 ms và tốn 2,7 giây CPU, TAS mất khoảng 2,2 giây và đốt 45 giây CPU, ticket lock không xong sau 10 giây (mục 7.5). Ngay cả khi số thread không vượt số CPU, từ 4 thread trở lên `std::mutex` đã nhanh hơn mọi spinlock (mục 7.3).

## 2. Định nghĩa

Thuật ngữ dùng trong note này:

| Tiếng Việt | Tiếng Anh | Nghĩa |
|---|---|---|
| loại trừ lẫn nhau | **mutual exclusion** | mỗi lúc chỉ một thread ở trong critical section |
| quay | **spin** | lặp kiểm tra khóa trên CPU thay vì ngủ |
| chờ bận | **busy waiting** | vòng lặp thử liên tục, đốt CPU suốt lúc chờ |
| tranh chấp | **contention** | nhiều thread cùng muốn một khóa trong cùng lúc |
| ngủ | **sleep**, **block** | thread nằm trong kernel, không dùng CPU, chờ được đánh thức |
| đánh thức | **wake up** | kernel cho một thread đang ngủ chạy tiếp |
| chuyển ngữ cảnh | **context switch** | kernel cất trạng thái một thread khỏi CPU và nạp thread khác vào |
| lượt chạy | **time slice** | khoảng thời gian scheduler cho một thread chạy trước khi xét đổi sang thread khác |
| giành quyền chạy | **preemption** | kernel lấy CPU khỏi thread đang chạy để cho thread khác chạy |
| quá tải CPU | **oversubscription** | số thread muốn chạy nhiều hơn số CPU |
| lỗi trang | **page fault** | truy cập trang nhớ chưa có sẵn; kernel có thể phải đọc đĩa và cho thread ngủ |
| chủ sở hữu | **owner** | thread đang giữ khóa |
| công bằng | **fairness** | thread chờ trước được vào trước |
| trao tay | **handoff** | lúc unlock, khóa được giao cho một thread đang chờ |
| chết đói | **starvation** | thread chờ mãi không tới lượt |
| tự deadlock | **self-deadlock** | thread chờ một khóa mà chính nó đang giữ |
| dòng cache | **cache line** | 64 byte, đơn vị mà các core chuyền cho nhau |
| giao thức nhất quán cache | **cache coherence protocol** (MESI) | quy tắc để mọi core thấy cùng một giá trị của một dòng cache |
| lệnh đọc-sửa-ghi | **read-modify-write** (RMW) | lệnh atomic vừa đọc vừa ghi một ô nhớ: `xchg`, `lock cmpxchg`, `lock xadd` |
| thứ tự bộ nhớ | **memory ordering** | `acquire`, `release`, `relaxed`: thứ ghi trước bên này có chắc được thấy bên kia không |
| đồng bộ hóa với | **synchronizes-with** | quan hệ trong memory model giữa một release và acquire đọc được giá trị của nó |
| lùi lại | **back-off** | chờ lâu dần giữa các lần thử để bớt tranh chấp |
| nhường CPU | **yield** | tự trả CPU cho scheduler mà vẫn sẵn sàng chạy tiếp, như `sched_yield()` |
| hàng đợi | **queue** | danh sách thread chờ theo thứ tự đến |
| cuối hàng đợi | **tail** | thread vào hàng sau cùng; thread mới đến xếp ngay sau nó |
| luồng phần cứng | **hardware thread**, SMT | hai CPU logic dùng chung một core vật lý; luồng kia là luồng anh em |
| ngắt | **interrupt** | tín hiệu phần cứng bắt CPU tạm dừng việc đang làm |
| mức lồng | **nesting level** | một trong bốn ngữ cảnh có thể lồng vào nhau trong kernel: task, softirq, hardirq, NMI |
| khóa ngủ | **sleeping lock** | khóa mà thread chờ được cho ngủ, như mutex |
| chính sách lập lịch | **scheduling policy** | quy tắc kernel chọn thread nào chạy: `SCHED_OTHER`, `SCHED_FIFO`, `SCHED_RR` |
| thời gian thực | **real-time** | chính sách `SCHED_FIFO`/`SCHED_RR`: mức ưu tiên cố định, luôn được chạy trước mọi thread thường |
| đảo ưu tiên | **priority inversion** | thread ưu tiên cao phải chờ thread ưu tiên thấp đang giữ khóa |
| bộ nhớ dùng chung | **shared memory** | vùng nhớ map vào nhiều process cùng lúc |
| process con | **child process** | process tạo ra bằng `fork()`; process gọi `fork()` là process cha |
| trang | **page** | đơn vị 4 KiB mà kernel quản lý bộ nhớ ảo, có quyền như `rw-p` |
| mã máy | **machine code** | chương trình ở dạng lệnh x86-64 thật, đọc bằng `objdump -d` |
| lệnh máy | **machine instruction** | một lệnh trong mã máy, ví dụ `xchg`, `pause` |
| tiền tố | **prefix** | byte đứng trước lệnh để đổi nghĩa của nó, như `lock` làm lệnh thành atomic |
| ghi thường, đọc thường | **plain store**, **plain load** | lệnh `mov` bình thường, không có tiền tố `lock` |
| symbol động | **dynamic symbol** | tên hàm mà thư viện chia sẻ xuất ra cho chương trình khác gọi, đọc bằng `nm -D` |
| code chết | **unreachable code**, dead code | đoạn code không đường nào chạy tới; compiler bỏ đi |
| nhánh | **branch** | nhánh git, hoặc một hướng rẽ của lệnh nhảy trong mã máy |
| initializer tĩnh | **static initializer** | macro khởi tạo khóa ngay lúc khai báo, như `PTHREAD_MUTEX_INITIALIZER` |
| thuộc tính | **attributes** | `pthread_mutexattr_t`: kiểu, dùng giữa các process, robust... |
| mã lỗi | **error code** | số khác 0 mà hàm `pthread_*` trả về, ví dụ `EBUSY` |
| thất bại giả | **spurious failure** | `try_lock()` trả `false` dù không ai giữ khóa; `std::mutex` được phép làm vậy |
| mutex thường | **normal mutex** | `std::mutex`, `PTHREAD_MUTEX_NORMAL` |
| kiểm lỗi | **error checking** | mutex tự phát hiện dùng sai và trả mã lỗi |
| đệ quy | **recursive** | chủ sở hữu lock lại được, phải unlock đủ số lần |
| có hẹn giờ | **timed** | chờ khóa có giới hạn thời gian |
| đọc-ghi | **reader-writer** | nhiều thread đọc cùng lúc, hoặc một thread ghi |
| bền vững | **robust** | chủ chết khi đang giữ thì thread sau được báo `EOWNERDEAD` |
| dùng chung giữa process | **process-shared** | khóa đặt trong bộ nhớ dùng chung, khóa được giữa các process |
| giao thức ưu tiên | **priority protocol** | `PTHREAD_PRIO_INHERIT`, `PTHREAD_PRIO_PROTECT`, chống đảo ưu tiên |
| thích nghi | **adaptive** | mutex quay một lúc rồi mới ngủ |
| xung | **clock frequency** | tần số CPU chạy, tính bằng MHz |
| cụm | **cluster** | nhóm E-core dùng chung một L2 |
| ghim | **pin**, CPU affinity | buộc thread chỉ chạy trên CPU chỉ định, ví dụ bằng `taskset` |
| trung vị | **median** | giá trị đứng giữa khi xếp các lần đo theo thứ tự |
| ca thực tế | **real-world case** | đoạn code thật của một dự án đang được dùng, đối chiếu đúng phiên bản; xem mục 11 |

Mọi khóa phải trả lời cùng một câu hỏi: thread không lấy được khóa thì làm gì trong lúc chờ? Mutex trên Linux trả lời bằng futex (mục 3 của [mutex.md](../../mutex.md)): nhờ kernel cho ngủ, và thread unlock sẽ nhờ kernel đánh thức nó. Spinlock trả lời: không đi đâu cả, cứ đứng trên CPU đọc lại khóa cho tới khi thấy nó mở, rồi thử lấy lần nữa. Vòng lặp đó gọi là quay (spin), kiểu chờ đó gọi là chờ bận.

```mermaid
flowchart LR
    subgraph M["Mutex: chờ bằng cách ngủ"]
        M1["lock: CAS 0 -> 1"] -->|"hỏng"| M2["futex_wait<br/>ngủ trong kernel, không tốn CPU"]
        M2 -->|"thread unlock gọi futex_wake"| M1
    end
    subgraph S["Spinlock: chờ bằng cách quay"]
        S1["lock: exchange 1"] -->|"hỏng"| S2["đọc lại khóa, PAUSE<br/>chiếm trọn một CPU"]
        S2 -->|"thấy khóa mở"| S1
    end
```

Hai cách chờ đổi cho nhau những thứ sau:

| Tiêu chí | Mutex trên futex | Spinlock |
|---|---|---|
| Thread chờ ở đâu | Ngủ trong kernel, không dùng CPU | Trên CPU, quay vòng |
| Giá của một lần phải chờ | System call `futex_wait`, chuyển ngữ cảnh lúc ngủ và lúc thức, cộng system call `futex_wake` ở bên unlock | Cả quãng chờ của một CPU |
| Thấy khóa mở sau bao lâu | Sau khi được đánh thức và được xếp lại lên CPU | Ở lần đọc kế tiếp |
| Thread giữ khóa không được chạy | Thread chờ vẫn ngủ, không tốn gì | Mọi thread chờ quay vô ích cho tới khi nó chạy lại |
| Ghi lại ai đang giữ | Có trường owner, dù mutex thường không dùng tới (mục 3 của [mutex.md](../../mutex.md)) | Không có chỗ nào ghi |
| Vào kernel | Khi phải chờ hoặc phải đánh thức | Không bao giờ |

Từ bảng đó ra quy tắc gốc: quay chỉ lời khi quãng chờ ngắn hơn giá của ngủ cộng đánh thức, **và** thread đang giữ khóa đang chạy trên một CPU khác. Điều kiện đầu là chuyện critical section ngắn hay dài, lập trình viên kiểm soát được. Điều kiện sau thì không: trong user space, kernel có thể giành quyền chạy (preemption) khỏi bất kỳ thread nào khi hết lượt chạy (time slice), kể cả thread đang giữ spinlock; thread đó cũng có thể tự ngủ giữa chừng vì một system call hay một lỗi trang.

> Kernel dùng spinlock khắp nơi, vì ở trong kernel, lấy spinlock nghĩa là tắt preemption trên CPU đó: thread giữ khóa không thể bị lấy CPU, và cũng không được phép ngủ (mục 5.3). Code user space không có quyền đó. Vì vậy man page `pthread_spin_init(3)` mở đầu bằng: *"Most programs should use mutexes instead of spin locks."*

## 3. API

### 3.1. C++

Thư viện chuẩn C++, kể cả C++20, không có lớp spinlock; trong `/usr/include/c++/11` cũng không có lớp nào như vậy, chỉ có vài vòng quay nội bộ trong phần cài đặt `wait` (mục 5.2). Chuẩn chỉ đưa nguyên liệu để tự làm:

| Công cụ | Từ | Dùng vào việc gì |
|---|---|---|
| `std::atomic_flag::test_and_set`, `clear` | C++11 | Kiểu duy nhất được chuẩn bảo đảm lock-free; đủ để làm TAS (mục 6.1) |
| `std::atomic_flag::test` | C++20 | Đọc cờ mà không ghi, cần cho TTAS (mục 6.2) |
| `std::atomic<bool>::exchange`, `load`, `store` | C++11 | Cách viết hay gặp hơn của TAS và TTAS |
| `std::atomic<std::uint32_t>::fetch_add` | C++11 | Lấy số thứ tự cho ticket lock (mục 6.3) |
| `std::memory_order_acquire`, `release`, `relaxed` | C++11 | Thứ tự bộ nhớ: lock là acquire, unlock là release, vòng đọc chờ là relaxed ([memory-order.md](../../../memory-order/memory-order.md)) |
| `std::atomic_flag::wait`, `notify_one`, `notify_all` | C++20 | Ngủ chờ giá trị đổi; đây là công cụ khác, không phải quay (mục 5.2, mục 7.7) |
| `__builtin_ia32_pause()` | GCC, Clang | Sinh lệnh `pause` của x86 trong vòng chờ; MSVC dùng `_mm_pause()` |

Một lớp chỉ cần `lock()` và `unlock()` là thỏa yêu cầu *BasicLockable*, nên dùng được ngay với `std::lock_guard`, `std::unique_lock` và `std::scoped_lock` (RAII ở mục 4 của [mutex.md](../../mutex.md)); thêm `try_lock()` là thỏa *Lockable*. Spinlock nhỏ nhất, viết bằng `std::atomic_flag`, lưu thành `flag_lock.cpp`:

```cpp
#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>

constexpr int Iterations = 1000000;

class FlagSpinLock {
public:
    void lock() noexcept {
        while (flag_.test_and_set(std::memory_order_acquire)) {
        }
    }

    void unlock() noexcept { flag_.clear(std::memory_order_release); }

private:
    std::atomic_flag flag_ = ATOMIC_FLAG_INIT;
};

int main() {
    FlagSpinLock lock;
    long counter = 0;
    auto work = [&] {
        for (int i = 0; i < Iterations; ++i) {
            std::lock_guard<FlagSpinLock> guard(lock);
            ++counter;
        }
    };
    std::thread a(work);
    std::thread b(work);
    a.join();
    b.join();
    std::printf("counter = %ld\n", counter);
}
```

```bash
g++ -std=c++17 -O2 -pthread flag_lock.cpp -o flag_lock && ./flag_lock
# -> counter = 2000000
```

`ATOMIC_FLAG_INIT` cần cho C++17: trước C++20, `std::atomic_flag` tạo bằng constructor mặc định có trạng thái không xác định; từ C++20 nó được xóa sẵn. Lớp này còn thiếu hai thứ mà mục 6 sẽ thêm: vòng chờ chỉ đọc và lệnh `pause`.

### 3.2. POSIX

Năm hàm trong `<pthread.h>`, có từ POSIX.1-2001 và glibc 2.2. Cột cuối là thứ glibc 2.35 trên x86-64 thật sự làm (mục 5.1):

| Hàm hoặc hằng | Làm gì | glibc 2.35 x86-64 |
|---|---|---|
| `pthread_spin_init(&s, pshared)` | Khởi tạo ở trạng thái mở | Ghi số `1`, không nhìn `pshared` |
| `PTHREAD_PROCESS_PRIVATE` | Chỉ các thread trong process gọi `init` được dùng | Giá trị `0` |
| `PTHREAD_PROCESS_SHARED` | Mọi process thấy vùng nhớ chứa khóa đều dùng được | Giá trị `1`; chạy y hệt `PRIVATE` (mục 4.3) |
| `pthread_spin_lock(&s)` | Quay tới khi lấy được | Không bao giờ vào kernel, luôn trả `0` |
| `pthread_spin_trylock(&s)` | Thử một lần, không quay | `0`, hoặc `EBUSY` |
| `pthread_spin_unlock(&s)` | Nhả khóa | Ghi số `1`, không kiểm tra ai gọi (mục 4.1) |
| `pthread_spin_destroy(&s)` | Hủy | Không làm gì, trả `0` |

So với `pthread_mutex_t` thì thiếu ba thứ:

- **Không có initializer tĩnh.** Không có `PTHREAD_SPINLOCK_INITIALIZER`; trong `/usr/include/pthread.h` không có tên nào chứa `PTHREAD_SPIN` (`grep -c PTHREAD_SPIN` trả `0`). Khóa toàn cục phải gọi `init` lúc chạy; quên gọi thì trên x86-64 nó đang **bị giữ** sẵn (mục 4.1).
- **Không có thuộc tính.** Chỉ một tham số `pshared`; không có kiểu kiểm lỗi, đệ quy, bền vững hay giao thức ưu tiên như ở mục 7 của [mutex.md](../../mutex.md).
- **Không có bản chờ có hạn.** Không có `pthread_spin_timedlock`; muốn bỏ cuộc sau một lúc thì tự vòng `trylock` và tự xem đồng hồ.

Trang man nói thẳng dùng nó khi nào: *"General note: Most programs should use mutexes instead of spin locks. Spin locks are primarily useful in conjunction with real-time scheduling policies."*, tức đi cùng chính sách lập lịch thời gian thực như `SCHED_FIFO`. Phần NOTES giải thích: nếu thread giữ khóa chạy với chính sách lập lịch thường `SCHED_OTHER` mà bị lấy CPU, các thread khác quay vô ích cho tới khi nó được chạy lại, nên dùng spinlock với `SCHED_OTHER` *"probably indicates a design mistake"*.

## 4. Ngữ nghĩa chính xác

POSIX để gần như mọi cách dùng sai là undefined, rồi trong phần *rationale* khuyến nghị nên báo mã lỗi nào nếu phát hiện được. glibc trên x86-64 không làm theo khuyến nghị nào: nó không kiểm tra gì cả. Cột cuối là hành vi đo được của một bản glibc cụ thể, không phải lời hứa.

| Tình huống | POSIX | glibc 2.35 x86-64, đo được |
|---|---|---|
| Dùng khi chưa `init` (vùng nhớ toàn số 0) | Undefined; khuyến nghị `EINVAL` | Số `0` nghĩa là đang bị giữ: `trylock` trả `EBUSY`, `lock` quay mãi (mục 4.1) |
| Thread đang giữ gọi `lock` lần nữa | Undefined; khuyến nghị `EDEADLK` | Quay mãi, đốt trọn một CPU (mục 4.2) |
| Thread đang giữ gọi `trylock` | `EBUSY` | `EBUSY` (mục 4.1) |
| Thread không giữ khóa gọi `unlock` | Undefined; khuyến nghị `EPERM` | Trả `0`, khóa mở thật (mục 4.1) |
| `unlock` một khóa đang mở | Undefined | Trả `0`, khóa vẫn mở: `unlock` chỉ ghi số `1` (mục 5.1) |
| `destroy` khi đang bị giữ | Undefined; khuyến nghị `EBUSY` | Trả `0`, không làm gì (mục 4.1) |
| `init` lại khi đang bị giữ | Undefined; khuyến nghị `EBUSY` | Trả `0`, khóa mở luôn (mục 4.1) |
| `pshared` không phải một trong hai hằng | Không nói | Trả `0`, bị bỏ qua (mục 4.1) |
| Thread hay process giữ khóa chết | Không có cơ chế nào | Khóa đóng mãi, ai `lock` cũng quay mãi (mục 4.3) |
| Ai được khóa khi nó mở | *"an unspecified spinning thread shall acquire the lock"* | Thread nào `lock decl` trước thì được, không có hàng đợi (mục 5.1) |

> Với spinlock của glibc, "undefined" có nghĩa rất cụ thể: hoặc lỗi im lặng (unlock hộ, init lại làm mở khóa), hoặc một thread đốt trọn một CPU mãi mãi. Không có trường hợp nào trả mã lỗi, trừ `EBUSY` của `trylock`.

### 4.1. Biểu diễn bên trong

Trên x86-64, `pthread_spinlock_t` chỉ là một số `int`: `1` là mở, `0` là bị giữ. Đo bằng [`code/spin_semantics.cpp`](code/spin_semantics.cpp): in số `int` bên trong khóa sau từng bước, và thử từng cách dùng sai ở bảng trên.

```bash
g++ -std=c++17 -O2 -pthread code/spin_semantics.cpp -o /tmp/spin_semantics && /tmp/spin_semantics
# -> sizeof: pthread_spinlock_t 4, TtasLock 1, TicketLock 8, std::mutex 40
# -> never initialized (zero-filled): value=0, trylock -> EBUSY
# -> after pthread_spin_init:         value=1
# -> after pthread_spin_lock:         value=0
# -> holder calls trylock again:      EBUSY, value=0
# -> while one thread spins in lock:  value=-1
# -> unlock from a non-holder thread: returns 0
# -> waiter got the lock while main never unlocked: yes, value=0
# -> destroy while held:              returns 0, value=0
# -> init again while held:           returns 0, value=1
# -> init with pshared = 12345:       returns 0, value=1
```

Đọc kết quả:

- `pthread_spinlock_t` là `typedef volatile int` (`/usr/include/x86_64-linux-gnu/bits/pthreadtypes.h`, dòng 103): 4 byte, so với 40 byte của `std::mutex`. TTAS tự viết còn nhỏ hơn, 1 byte; ticket lock 8 byte (hai số đếm 4 byte).
- Trên x86-64, `1` là mở, `0` là bị giữ, số âm là bị giữ và đã có thread thử lấy rồi thất bại: mỗi lần thử hỏng trừ thêm 1 (mục 5.1). Vì vậy một khóa toàn cục chưa `init`, nằm trong vùng nhớ toàn số 0, là khóa **đang bị giữ**: `trylock` trả `EBUSY` và `lock` sẽ quay mãi.
- Không có chỗ nào lưu chủ sở hữu. Một thread lạ gọi `unlock` nhận `0`, và thread đang quay lấy được khóa dù main chưa bao giờ nhả.
- `destroy` không đổi gì (vẫn `0`, tức vẫn bị giữ); `init` lại thì khóa mở (`1`) dù đang có người giữ; `pshared = 12345` vẫn được nhận.

> Số `0` nghĩa ngược nhau trên hai kiến trúc. Bản x86 của glibc dùng `1` là mở, còn bản generic, dùng cho aarch64, riscv và mọi kiến trúc không có bản riêng, dùng `0` là mở (mục 5.1). Code coi vùng nhớ toàn số 0 là một khóa mở sẽ chạy được trên ARM nhưng treo trên x86-64.

### 4.2. Khóa lại khóa đang giữ

Thread khóa lại spinlock mình đang giữ sẽ quay mãi, đốt trọn một CPU. Với `std::mutex`, lock lại mutex mình đang giữ là treo, và thread treo đó nằm ngủ trong `futex_wait` (mục 5 của [mutex.md](../../mutex.md)). Với spinlock, thread đó quay. Đo bằng [`code/relock.cpp`](code/relock.cpp), mỗi bản chạy dưới `timeout 2`:

```bash
g++ -std=c++17 -O2 -pthread code/relock.cpp -o /tmp/relock
/usr/bin/time -f '%e s wall, %U s user, %S s sys' timeout 2 /tmp/relock spin
# -> spin: locked once, locking again
# -> Command exited with non-zero status 124
# -> 2.00 s wall, 1.99 s user, 0.00 s sys
/usr/bin/time -f '%e s wall, %U s user, %S s sys' timeout 2 /tmp/relock mutex
# -> mutex: locked once, locking again
# -> Command exited with non-zero status 124
# -> 2.00 s wall, 0.00 s user, 0.00 s sys
```

Cả hai đều không tự kết thúc (`124` là mã của `timeout`), nhưng trong 2 giây, bản spinlock đốt 1,99 giây CPU còn bản `std::mutex` không tốn gì. Tự deadlock với mutex là chương trình đứng; tự deadlock với spinlock là chương trình đứng **và** một CPU chạy 100%. POSIX cho phép báo `EDEADLK` ở đây, nhưng muốn phát hiện thì phải biết ai đang giữ, mà khóa này không lưu điều đó.

### 4.3. Giữa các process và khi chủ chết

Trên glibc, khóa chỉ là một số trong bộ nhớ và mọi thao tác là lệnh atomic trên chính số đó, nên đặt nó trong bộ nhớ dùng chung (shared memory) là khóa được giữa các process. Vẫn phải truyền `PTHREAD_PROCESS_SHARED`: POSIX nói dùng khóa `PRIVATE` giữa các process là undefined, và thư viện C khác có thể cần cờ đó. Đo bằng [`code/shared_spin.cpp`](code/shared_spin.cpp): khóa nằm trong một vùng `mmap(MAP_SHARED | MAP_ANONYMOUS)`; bản `count` cho 4 process con mỗi process cộng 1000000 lần, bản `dead-holder` cho một process con lấy khóa rồi thoát:

```bash
g++ -std=c++17 -O2 -pthread code/shared_spin.cpp -o /tmp/shared_spin
/tmp/shared_spin count
# -> counter = 4000000 (expected 4000000)
/usr/bin/time -f '%e s wall, %U s user, %S s sys' timeout 2 /tmp/shared_spin dead-holder
# -> child exited while holding the lock; parent now calls pthread_spin_lock
# -> Command exited with non-zero status 124
# -> 2.00 s wall, 1.99 s user, 0.00 s sys
```

Khi chủ chết, khóa đóng mãi, và process cha quay suốt 2 giây cho tới khi `timeout` giết nó. Không có gì giống `EOWNERDEAD` của mutex bền vững: muốn biết chủ đã chết thì khóa phải lưu chủ là ai, và kernel phải dọn khi thread chết, hai thứ spinlock không có (xem [robust.md](../robust/robust.md)).

## 5. Cài đặt trên Linux

Khác với mutex, spinlock user space không có phần kernel nào: toàn bộ nằm trong vài lệnh máy của glibc hoặc của chính chương trình. Kernel chỉ dính vào ở hai chỗ: nó lấy CPU khỏi thread, thứ làm spinlock hỏng; và nó có spinlock riêng, chạy theo luật khác (mục 5.3).

### 5.1. glibc 2.35

Trên x86-64, glibc 2.35 cài spinlock bằng bốn đoạn assembly, không có system call nào. `libc.so.6` của máy này đã bỏ bảng symbol đầy đủ (stripped), nhưng bảng symbol động đủ để tìm cả năm hàm:

```bash
nm -D /lib/x86_64-linux-gnu/libc.so.6 | grep -E ' T pthread_spin_.*@@'
# -> 000000000009bd60 T pthread_spin_destroy@@GLIBC_2.34
# -> 000000000009bdb0 T pthread_spin_init@@GLIBC_2.34
# -> 000000000009bd70 T pthread_spin_lock@@GLIBC_2.34
# -> 000000000009bd90 T pthread_spin_trylock@@GLIBC_2.34
# -> 000000000009bdb0 T pthread_spin_unlock@@GLIBC_2.34
objdump -d --no-show-raw-insn --start-address=0x9bd60 --stop-address=0x9bdc0 /lib/x86_64-linux-gnu/libc.so.6
# -> 000000000009bd60 <pthread_spin_destroy@@GLIBC_2.34>:
# ->    9bd60:    endbr64
# ->    9bd64:    xor    %eax,%eax
# ->    9bd66:    ret
# -> 000000000009bd70 <pthread_spin_lock@@GLIBC_2.34>:
# ->    9bd70:    endbr64
# ->    9bd74:    lock decl (%rdi)
# ->    9bd77:    jne    9bd80 <pthread_spin_lock@@GLIBC_2.34+0x10>
# ->    9bd79:    xor    %eax,%eax
# ->    9bd7b:    ret
# ->    9bd80:    pause
# ->    9bd82:    cmpl   $0x0,(%rdi)
# ->    9bd85:    jg     9bd74 <pthread_spin_lock@@GLIBC_2.34+0x4>
# ->    9bd87:    jmp    9bd80 <pthread_spin_lock@@GLIBC_2.34+0x10>
# -> 000000000009bd90 <pthread_spin_trylock@@GLIBC_2.34>:
# ->    9bd90:    endbr64
# ->    9bd94:    mov    $0x1,%eax
# ->    9bd99:    xor    %ecx,%ecx
# ->    9bd9b:    lock cmpxchg %ecx,(%rdi)
# ->    9bd9f:    mov    $0x10,%eax
# ->    9bda4:    cmove  %ecx,%eax
# ->    9bda7:    ret
# -> 000000000009bdb0 <pthread_spin_init@@GLIBC_2.34>:
# ->    9bdb0:    endbr64
# ->    9bdb4:    movl   $0x1,(%rdi)
# ->    9bdba:    xor    %eax,%eax
# ->    9bdbc:    ret
```

(Output đã bỏ phần đầu của `objdump`, các dòng trống và các lệnh `nop` đệm giữa các hàm.) `pthread_spin_init` và `pthread_spin_unlock` có **cùng một địa chỉ** `0x9bdb0`: là một hàm. Đối chiếu với source glibc 2.35 trong `sysdeps/x86_64/nptl/`:

| Hàm | Lệnh máy | Ý nghĩa |
|---|---|---|
| `pthread_spin_lock` | `lock decl (%rdi)`, bằng 0 thì trả về | Trừ 1 một cách atomic; từ `1` xuống `0` là lấy được |
| `pthread_spin_lock`, nhánh hỏng | `pause`, `cmpl $0x0,(%rdi)`, `jg` | Quay: chờ một nhịp, đọc thường, chỉ thử `lock decl` lại khi thấy số dương |
| `pthread_spin_trylock` | `lock cmpxchg` đổi `1` thành `0` | Hỏng thì trả `0x10`, tức `EBUSY` |
| `pthread_spin_unlock`, cũng là `pthread_spin_init` | `movl $0x1,(%rdi)` | Ghi thường số `1`; source ghi *"The implementation of pthread_spin_init is identical."* |
| `pthread_spin_destroy` | `xor %eax,%eax` | Trả `0`; source (`nptl/pthread_spin_destroy.c`) ghi *"Nothing to do."* |

Ba điều rút ra:

- Đây là TTAS (mục 6.2): một lệnh atomic để thử, rồi quay bằng đọc thường cộng `pause`. Không có lùi lại (back-off), không `sched_yield`, không futex: thread chờ không bao giờ tự rời CPU.
- `unlock` là một lệnh ghi thường, không có tiền tố `lock`. Trên x86-64, một lệnh `MOV` vào bộ nhớ đã đủ cho ngữ nghĩa release (bảng *C/C++11 mappings to processors* của nhóm Cambridge ghi *"Store Release: MOV (into memory)"*). Mutex thì phải đổi giá trị bằng một lệnh atomic để biết có ai đang ngủ chờ hay không (mục 3 của [mutex.md](../../mutex.md)); đó là một phần lý do spinlock rẻ hơn khi không tranh chấp (mục 7.2).
- Không hàm nào đọc `pshared` hay ghi chủ sở hữu. Mọi cột "đo được" ở mục 4 đều suy ra thẳng từ mấy lệnh này.

Bản generic trong `nptl/pthread_spin_lock.c` viết cùng ý bằng C: `atomic_exchange_acquire(lock, 1)`, hỏng thì quay `atomic_spin_nop()` cộng `atomic_load_relaxed()` tới khi thấy `0` rồi `compare_exchange`. Bản này dùng `0` là mở, và `nptl/pthread_spin_init.c` ghi số `0`. Trong cây glibc 2.35, chỉ alpha, hppa, i386, ia64, powerpc, sh, sparc và x86_64 có file `pthread_spin_*` riêng; aarch64 và riscv dùng bản generic. Trong vòng quay của bản generic có dòng `/* TODO Back-off.  */`, tới 2.35 vẫn để đó.

### 5.2. libstdc++ 11

libstdc++ 11 không có spinlock, nhưng `wait` của nó quay một chút trước khi ngủ. `std::atomic_flag::wait` (C++20) không phải spinlock, nhưng phần cài đặt của nó trong `/usr/include/c++/11/bits/atomic_wait.h` cho thấy libstdc++ cũng phải chọn giữa quay và ngủ:

| Bước | Code trong `atomic_wait.h` | Làm gì |
|---:|---|---|
| 1 | `__atomic_spin`, `__atomic_spin_count_relax = 12` | Kiểm tra giá trị 12 lần, xen giữa là `__thread_relax()`, tức `__builtin_ia32_pause()` trên x86 |
| 2 | `__atomic_spin_count = 16` | Thêm 4 lần nữa, xen giữa là `__thread_yield()`, tức `sched_yield()` |
| 3 | `__platform_wait` | Vẫn chưa đổi thì gọi `syscall(SYS_futex, ...)` với `FUTEX_WAIT` và ngủ |
| 4 | `__platform_notify` | `notify_one`/`notify_all` gọi `FUTEX_WAKE`, chỉ khi bộ đếm thread đang chờ khác 0 |

Futex chỉ chờ trên một số 4 byte (`__platform_wait_t` là `int`), còn `atomic_flag` chỉ có 1 byte. Với kiểu không đúng 4 byte, libstdc++ 11 không chờ trên chính biến đó mà trên một ô đếm `_M_ver` trong một bảng 16 ô dùng chung cho cả chương trình, chọn ô bằng `(addr >> 2) % 16`. Vì một ô có thể bị nhiều biến atomic dùng chung, `notify_one` trên ô đó phải đánh thức **tất cả** thread đang chờ ở ô (`__all = true` trong `_M_notify`). Mục 7.7 thấy đúng điều này bằng `strace`.

### 5.3. Kernel 6.8

Trong kernel, giữ spinlock đồng nghĩa với tắt preemption trên CPU đó. Kernel Linux có spinlock riêng (`spinlock_t`, `raw_spinlock_t`) và dùng chúng ở khắp nơi. Thứ làm chúng an toàn nằm trong `include/linux/spinlock_api_smp.h`:

| Hàm trong kernel 6.8 | Làm theo thứ tự |
|---|---|
| `__raw_spin_lock()` | `preempt_disable()`, rồi mới lấy khóa (`LOCK_CONTENDED(lock, do_raw_spin_trylock, do_raw_spin_lock)`) |
| `__raw_spin_unlock()` | Nhả khóa (`do_raw_spin_unlock`), rồi `preempt_enable()` |
| `__raw_spin_lock_irqsave()` | `local_irq_save()` tắt cả ngắt trên CPU đó, `preempt_disable()`, rồi lấy khóa |

`Documentation/locking/locktypes.rst` tóm lại: *"Spinning locks implicitly disable preemption"*. Trong lúc một CPU giữ spinlock của kernel, scheduler không thể đổi thread trên CPU đó: thread giữ khóa chạy tới khi nhả. Code giữ spinlock cũng không được ngủ: gọi tới scheduler trong lúc preemption đang tắt là lỗi mà `kernel/sched/core.c` in ra thành `BUG: scheduling while atomic`. Đó chính là hai điều code user space không tự bảo đảm được. Vài chi tiết khác:

- Vòng quay trong kernel gọi `cpu_relax()`, mà trên x86 là `rep_nop()`, tức `rep; nop`, cũng chính là mã của lệnh `pause` (`arch/x86/include/asm/vdso/processor.h`).
- x86 dùng ticket spinlock (mục 6.3) từ 2.6.25, và từ 4.2 chuyển sang queued spinlock (`kernel/locking/qspinlock.c`).
- Trên kernel `PREEMPT_RT`, `spinlock_t` không còn quay nữa: *"On a PREEMPT_RT kernel spinlock_t is mapped to a separate implementation based on rt_mutex"*, và với nó *"Preemption is not disabled"* (cùng file `locktypes.rst`). Nó thành khóa ngủ; chỉ `raw_spinlock_t` còn quay. Tức là ngay trong kernel, bản dành cho độ trễ thời gian thực cũng đổi phần lớn spinlock thành khóa ngủ.
- Lượt chạy tối thiểu mà scheduler EEVDF cho mỗi thread là `sysctl_sched_base_slice` trong `kernel/sched/fair.c`, bằng $0{,}75 \times (1 + \log_2 \min(n, 8))$ ms với $n$ là số CPU, tức 3 ms trên máy 22 CPU này (giá trị đang chạy nằm trong debugfs, cần root nên không đọc được ở đây). Thread giữ spinlock trong user space mà bị lấy CPU nhường chỗ cho một thread khác cùng CPU thì có thể phải chờ cỡ đó mới được chạy lại.

## 6. Tự viết spinlock trên `std::atomic`

Ba lớp trong [`code/spinlocks.h`](code/spinlocks.h) là ba bước tiến hóa kinh điển, đều có `lock()`/`unlock()` nên dùng được với `std::lock_guard`. Muốn hiểu vì sao chúng khác nhau thì phải nhìn qua cache.

Mỗi biến atomic nằm trong một dòng cache 64 byte. Giao thức nhất quán cache (họ MESI, xem [mesi.md](../../../../memory/cache/coherence/mesi/mesi.md)) cho phép nhiều core cùng giữ một bản **đọc** của dòng đó, nhưng muốn **ghi** thì core phải giành quyền sở hữu riêng, và bản sao ở mọi core khác bị hủy. Một lệnh đọc-sửa-ghi atomic luôn là một lần ghi, kể cả khi giá trị không đổi: tài liệu Intel về `cmpxchg` ghi *"the destination operand receives a write cycle without regard to the result of the comparison"*.

### 6.1. TAS (test-and-set)

```cpp
#include <atomic>

class TasLock {
public:
    void lock() noexcept {
        while (locked_.exchange(true, std::memory_order_acquire)) {
        }
    }

    bool try_lock() noexcept { return !locked_.exchange(true, std::memory_order_acquire); }

    void unlock() noexcept { locked_.store(false, std::memory_order_release); }

private:
    std::atomic<bool> locked_{false};
};
```

Test-and-set: mỗi vòng là một `exchange`, tức một lệnh `xchg`. Với toán hạng bộ nhớ, `xchg` tự chạy như lệnh có khóa: *"the processor's locking protocol is automatically implemented for the duration of the exchange operation, regardless of the presence or absence of the LOCK prefix"*. Với N thread đang chờ, dòng cache chứa khóa bị N core giật qua giật lại liên tục, kể cả lúc khóa đang bị giữ và chẳng ai lấy được; thread giữ khóa muốn `unlock` cũng phải giành lại dòng đó giữa đám đông. Đo ở mục 7.3: từ 8 thread, TAS chậm hơn TTAS rõ rệt, ở 16 thread là gần 3 lần.

### 6.2. TTAS (test-and-test-and-set)

TTAS chỉ đọc trong lúc chờ, và thêm lệnh `pause` vào vòng đọc.

```cpp
#include <atomic>

class TtasLock {
public:
    void lock() noexcept {
        for (;;) {
            if (!locked_.exchange(true, std::memory_order_acquire)) {
                return;
            }
            while (locked_.load(std::memory_order_relaxed)) {
                __builtin_ia32_pause();
            }
        }
    }

    bool try_lock() noexcept {
        return !locked_.load(std::memory_order_relaxed) &&
               !locked_.exchange(true, std::memory_order_acquire);
    }

    void unlock() noexcept { locked_.store(false, std::memory_order_release); }

private:
    std::atomic<bool> locked_{false};
};
```

Test-and-test-and-set: thử `exchange` một lần; hỏng thì quay bằng `load` thường cho tới khi thấy khóa mở, rồi mới `exchange` lần nữa. Trong lúc khóa bị giữ, mọi thread chờ đọc bản sao của dòng cache trong cache riêng của mình, không ai ghi, nên không có lưu lượng nào giữa các core. Khi `unlock` ghi `false`, các bản sao bị hủy, mọi thread chờ đọc lại, thấy mở và cùng lao vào `exchange`: chỉ một thread thắng, số còn lại quay lại đọc. `try_lock` cũng đọc trước, để vòng `while (!try_lock())` ở bên ngoài không biến thành TAS.

`relaxed` đủ cho vòng đọc vì vòng đó chỉ dùng để biết lúc nào nên thử lại. Quan hệ đồng bộ hóa với (synchronizes-with) giữa unlock và lock kế tiếp (mục 2 của [mutex.md](../../mutex.md)) do cặp `store` với `release` và `exchange` với `acquire` tạo ra, và `exchange` luôn là thao tác cuối cùng trước khi `lock()` trả về.

`__builtin_ia32_pause()` sinh lệnh `pause`. Theo tài liệu Intel, lệnh này báo cho CPU đây là vòng chờ, để CPU tránh bị phạt vì *"a possible memory order violation"* khi thoát vòng, và để giảm điện năng; bài của Rigtorp ở mục 14 nói thêm nó bớt tranh tài nguyên với luồng phần cứng anh em trên cùng core. Nhưng nó không miễn phí: trên P-core của máy này, một lệnh `pause` tốn khoảng 37 ns khi core chạy ở xung cao, gấp khoảng 7 lần cả một cặp lock + unlock không tranh chấp, và còn dài hơn nhiều khi core chỉ chạy `pause` nên tự hạ xung (mục 7.2). Thread chờ chỉ thấy khóa mở sau khi lệnh `pause` đang chạy kết thúc.

`pthread_spinlock_t` của glibc trên x86-64 chính là TTAS này viết bằng assembly (mục 5.1), nên khi có tranh chấp, hai cột TTAS và `pthread_spinlock_t` ở mục 7.3 gần như trùng nhau.

### 6.3. Ticket lock

```cpp
#include <atomic>
#include <cstdint>

class TicketLock {
public:
    void lock() noexcept {
        const std::uint32_t ticket = next_.fetch_add(1, std::memory_order_relaxed);
        while (serving_.load(std::memory_order_acquire) != ticket) {
            __builtin_ia32_pause();
        }
    }

    void unlock() noexcept {
        const std::uint32_t current = serving_.load(std::memory_order_relaxed);
        serving_.store(current + 1, std::memory_order_release);
    }

private:
    std::atomic<std::uint32_t> next_{0};
    std::atomic<std::uint32_t> serving_{0};
};
```

Như lấy số ở quầy giao dịch: `lock` lấy một số bằng `fetch_add` (lệnh `lock xadd`), rồi chờ tới khi bảng `serving_` gọi đúng số mình; `unlock` tăng `serving_` lên một. Thread lấy số trước được phục vụ trước, nên đây là spinlock **công bằng** theo thứ tự đến (FIFO), và không thread nào trong hàng bị chết đói. Đây là loại spinlock mà kernel Linux dùng trên x86 từ 2.6.25.

Cái giá của sự công bằng là trao tay cứng nhắc: khóa chỉ được trao cho **đúng** thread cầm số kế tiếp. Nếu thread đó đang không có CPU, mọi thread khác, kể cả những thread đang chạy và sẵn sàng, đều phải đứng chờ nó. Mục 7.5 cho thấy đây là chỗ ticket lock sụp.

Còn một điểm yếu nữa: mọi thread chờ đọc cùng một `serving_`, nên mỗi lần unlock vẫn hủy bản sao ở mọi core. MCS lock (Mellor-Crummey và Scott, 1991) sửa điểm này bằng một hàng đợi liên kết trong đó mỗi thread quay trên biến của riêng nó, và queued spinlock (qspinlock) mà kernel Linux dùng trên x86 từ 4.2 là một bản MCS được nén vào 4 byte.

## 7. Kết quả đo

### 7.1. Máy đo

Máy đo có 22 CPU logic, thuộc ba loại core: P-core, E-core và LP E-core. Spinlock nhạy với phần cứng hơn mutex, nên cần biết máy đo trước. Đây là Intel Core Ultra 7 165H; topology đọc từ `/sys`:

```bash
cd /sys/devices/system/cpu && for c in 0 1 12 16 20; do echo "cpu$c: max $(( $(cat cpu$c/cpufreq/cpuinfo_max_freq) / 1000 )) MHz, same core: $(cat cpu$c/topology/thread_siblings_list), same L2: $(cat cpu$c/cache/index2/shared_cpu_list), L3: $(cat cpu$c/cache/index3/shared_cpu_list 2>/dev/null || echo none)"; done
# -> cpu0: max 4700 MHz, same core: 0,5, same L2: 0,5, L3: 0-19
# -> cpu1: max 5000 MHz, same core: 1-2, same L2: 1-2, L3: 0-19
# -> cpu12: max 3800 MHz, same core: 12, same L2: 12-15, L3: 0-19
# -> cpu16: max 3800 MHz, same core: 16, same L2: 16-19, L3: 0-19
# -> cpu20: max 2500 MHz, same core: 20, same L2: 20-21, L3: none
cat /sys/devices/cpu_core/cpus /sys/devices/cpu_atom/cpus
# -> 0-11
# -> 12-21
```

| CPU logic | Loại core | Xung tối đa (MHz) | Chung L2 với | L3 |
|---|---|---:|---|---|
| 0-11 | P-core: 6 core, mỗi core 2 luồng phần cứng | 4700-5000 | luồng anh em cùng core | chung 0-19 |
| 12-19 | E-core: 8 core, 1 luồng | 3800 | 4 E-core cùng cụm | chung 0-19 |
| 20-21 | LP E-core: 2 core, 1 luồng | 2500 | nhau | không có |

Cách đo chung cho cả mục này:

- Spinlock dao động mạnh giữa các lần chạy, nên mỗi cấu hình chạy 3 lần; bảng ghi trung vị, khi cần thì kèm thấp nhất và cao nhất. Lần chạy chỉ bắt đầu khi phần còn lại của máy đang dùng dưới 1 CPU.
- [`code/spin_bench.cpp`](code/spin_bench.cpp) chia đều 880000 lần lock cho T thread; mỗi lần là lock, cộng 1 vào một biến chung, unlock, không có việc gì ngoài khóa, tức tranh chấp tối đa. Nó in thời gian trôi qua (`wall`), thời gian CPU của cả process (`usr` + `sys`, từ `getrusage`), số CPU bận trung bình (`cpus` = cpu / wall), ns cho mỗi lần lock và số lần chuyển ngữ cảnh: `vcsw` là thread tự ngủ, `ivcsw` là bị kernel lấy CPU.
- `wall` được bấm từ chính các worker (lúc worker đầu tiên qua barrier tới lúc worker cuối cùng xong), không bấm ở main thread: khi thread nhiều hơn CPU, main thread có thể bị lấy CPU ngay sau barrier và bấm giờ trễ, làm thời gian đo ngắn hơn thật. Bản đầu của chương trình này mắc đúng lỗi đó, và nó lộ ra khi ghim nhiều thread vào một CPU: thời gian CPU đo được lớn hơn thời gian trôi qua, điều không thể xảy ra trên một CPU.

### 7.2. Không tranh chấp và chi phí của PAUSE

Một thread, 8800000 lần lock + unlock để mỗi lần đo kéo dài vài chục ms, chạy tự do hoặc ghim vào một CPU bằng `taskset`. Ví dụ một ô của bảng:

```bash
taskset -c 2 /tmp/spin_bench mutex 1 8800000
# -> mutex   T= 1 wall=   113 ms cpu=   113 ms (usr    113, sys     0) cpus= 1.0 ns/op=     12.8 vcsw=     2 ivcsw=      2 ok
```

Các ô còn lại chạy cùng lệnh với tên khóa và CPU khác (dòng "Tự do" là bỏ `taskset`):

| Chạy trên | TAS | TTAS | `pthread_spinlock_t` | Ticket | `std::mutex` |
|---|---:|---:|---:|---:|---:|
| Tự do (scheduler chọn) | 5.8 | 8.9 | 9.9 | 7.0 | 14.9 |
| CPU 2 (P-core) | 5.4 | 5.6 | 8.4 | 6.8 | 12.9 |
| CPU 14 (E-core) | 8.1 | 7.1 | 7.2 | 7.6 | 18.8 |
| CPU 20 (LP E-core) | 10.7 | 9.2 | 9.4 | 10.0 | 26.7 |

(ns cho một cặp lock + unlock, trung vị 3 lần.) Không ai tranh, spinlock rẻ hơn `std::mutex` từ 1,5 tới 2,9 lần: lock của nó là một lệnh atomic, unlock là một lệnh ghi thường, còn mutex cần lệnh atomic ở cả hai đầu cộng phần sổ sách (mục 3 của [mutex.md](../../mutex.md)). `pthread_spinlock_t` chậm hơn TTAS tự viết trên P-core dù cùng một thuật toán; khác biệt về code là mỗi lần lock và unlock của nó là một lời gọi hàm vào `libc.so.6`, còn TTAS được inline.

Giá của một lệnh `pause`, đo bằng [`code/pause_cost.cpp`](code/pause_cost.cpp) (10000000 lệnh `pause`, chia thời gian CPU của thread):

```bash
g++ -std=c++17 -O2 code/pause_cost.cpp -o /tmp/pause_cost
for cpu in 2 14 20; do taskset -c $cpu /tmp/pause_cost; done
# -> CPU  2: 172.4 ns per pause
# -> CPU 14:  61.1 ns per pause
# -> CPU 20: 102.9 ns per pause
```

Ba lần chạy cho P-core từ 172,4 đến 207,6 ns, E-core từ 54,4 đến 79,4 ns, LP E-core 102,8 đến 102,9 ns. Nhưng con số này đi theo xung chứ không chỉ theo lệnh `pause`: core chỉ chạy `pause` thì tự hạ xung, và hạ bao nhiêu thì đổi theo từng lần. Ba lần chạy lại đúng vòng lệnh trên cho CPU 2 từ 51,4 đến 276,5 ns, CPU 14 từ 29,3 đến 86,7 ns, CPU 20 từ 36,2 đến 102,7 ns. Muốn thấy giá của chính lệnh `pause` thì giữ core ở xung cao: cho luồng anh em của CPU 2 (CPU 1, cùng core) hoặc một E-core cùng cụm với CPU 14 (CPU 15) chạy một vòng TAS bận trong lúc đo, và đọc xung bằng `scaling_cur_freq`:

```bash
for pair in 1:2 15:14; do
    taskset -c ${pair%%:*} /tmp/spin_bench tas 1 2000000000 > /dev/null & spinner=$!
    sleep 0.3; taskset -c ${pair##*:} /tmp/pause_cost & sleep 0.1
    echo "cpu${pair##*:} at $(( $(cat /sys/devices/system/cpu/cpu${pair##*:}/cpufreq/scaling_cur_freq) / 1000 )) MHz"
    wait $!; kill $spinner; wait $spinner 2> /dev/null
done
# -> cpu2 at 4700 MHz
# -> CPU  2:  37.0 ns per pause
# -> cpu14 at 3357 MHz
# -> CPU 14:  22.7 ns per pause
taskset -c 2 /tmp/pause_cost & sleep 0.5; echo "cpu2 at $(( $(cat /sys/devices/system/cpu/cpu2/cpufreq/scaling_cur_freq) / 1000 )) MHz"; wait
# -> cpu2 at 500 MHz
# -> CPU  2: 283.7 ns per pause
```

Ba lần chạy: có core bận bên cạnh thì CPU 2 ở 4700 đến 4749 MHz và một lệnh `pause` tốn 36,9 đến 37,0 ns, CPU 14 tốn 22,4 đến 23,4 ns; CPU 2 chạy một mình thì chỉ ở 400 đến 500 MHz và tốn 281,9 đến 287,4 ns. Ở xung cao, một lệnh `pause` trên P-core vẫn dài bằng khoảng 7 lần một cặp lock + unlock không tranh chấp (5,4 ns), và thread TTAS chỉ nhận ra khóa đã mở khi lệnh `pause` đang chạy xong. Con số này khác nhau giữa các loại core và theo xung lúc chạy, và tài liệu Intel không hứa con số nào, chỉ viết *"The delay is finite and can be zero for some processors."*

### 7.3. Tranh chấp trong giới hạn số CPU

```bash
g++ -std=c++17 -O2 -pthread code/spin_bench.cpp -o /tmp/spin_bench
for k in tas ttas pthread ticket mutex; do /tmp/spin_bench $k 22; done
# -> tas     T=22 wall=   450 ms cpu=  7125 ms (usr   7115, sys    10) cpus=15.8 ns/op=    511.6 vcsw=    28 ivcsw=    254 ok
# -> ttas    T=22 wall=   224 ms cpu=  3535 ms (usr   3532, sys     2) cpus=15.8 ns/op=    254.8 vcsw=    27 ivcsw=    116 ok
# -> pthread T=22 wall=   243 ms cpu=  3904 ms (usr   3899, sys     5) cpus=16.1 ns/op=    276.0 vcsw=    24 ivcsw=    592 ok
# -> ticket  T=22 wall=  2498 ms cpu= 53113 ms (usr  53099, sys    14) cpus=21.3 ns/op=   2839.0 vcsw=    25 ivcsw=   3180 ok
# -> mutex   T=22 wall=   148 ms cpu=  2843 ms (usr    164, sys  2680) cpus=19.2 ns/op=    168.5 vcsw= 76777 ivcsw=    947 ok
```

Cùng lệnh với T từ 2 tới 22, trung vị ns cho mỗi lần lock (3 lần chạy, ngoặc là thấp nhất - cao nhất):

| Số thread | TAS | TTAS | `pthread_spinlock_t` | Ticket | `std::mutex` |
|---:|---:|---:|---:|---:|---:|
| 2 | 43.5 (38.7-44.0) | 54.7 (39.1-60.6) | 44.7 (44.6-55.5) | 84.7 (83.8-99.1) | 71.6 (66.1-73.9) |
| 4 | 114.1 (109.4-114.1) | 113.7 (110.2-115.2) | 120.6 (118.5-127.0) | 158.5 (141.1-165.9) | 93.2 (90.8-107.3) |
| 8 | 236.8 (164.2-252.0) | 150.3 (149.8-157.4) | 151.6 (148.3-155.9) | 195.1 (188.4-206.5) | 120.0 (110.9-120.0) |
| 16 | 567.1 (543.9-607.9) | 209.6 (192.2-253.9) | 209.2 (208.2-256.0) | 1009.7 (980.8-1062.3) | 172.4 (158.2-188.4) |
| 22 | 511.6 (510.7-1289.5) | 269.7 (254.8-468.8) | 276.0 (248.3-288.6) | 2839.0 (2502.9-3087.2) | 168.1 (159.2-168.5) |

Cột `std::mutex` ở đây cao hơn bảng ở mục 3 của [mutex.md](../../mutex.md) (22 thread: 168,1 so với 92,8-126,9 ns) dù cùng việc lock, cộng 1, unlock. Hai bảng không so trực tiếp được: `spin_bench` đặt biến đếm trên một dòng cache riêng (`alignas(64)`), nên mỗi lần lock có hai dòng cache phải chuyền giữa các core thay vì một, cho mọi thread xuất phát cùng lúc từ barrier, và được đo ở buổi khác. Chỉ so các cột trong cùng bảng này với nhau.

Đọc bảng:

- **2 thread**: spinlock thắng, trừ ticket lock. TAS và `pthread_spinlock_t` khoảng 44 ns, `std::mutex` khoảng 72 ns, ticket lock khoảng 85 ns. TTAS không nhanh hơn TAS khi chỉ có một thread chờ: không có đám đông nào để vòng đọc tránh.
- **Từ 4 thread**: trung vị của `std::mutex` đã thấp nhất, và khoảng cách lớn dần. Không có số thread nào trong bảng mà spinlock thắng mutex khi tranh chấp từ 4 thread trở lên.
- **TAS so với TTAS**: từ 8 thread TAS chậm hẳn, ở 16 thread gần gấp 3 (567,1 so với 209,6 ns). Đó là cái giá của việc mọi thread chờ cùng ghi vào một dòng cache (mục 6.1).
- **Ticket lock** tệ nhất từ 16 thread: mỗi lần trao tay phải tới đúng một thread, và khi tất cả CPU đều bận, thread đó đôi khi đang không chạy. Ở 22 thread nó tốn 2,5 tới 3,1 µs mỗi lần lock, và `ivcsw` lên hàng nghìn.
- **CPU**: ở 22 thread, spinlock giữ 16 tới 21 CPU bận suốt lúc chạy (`cpus`). `std::mutex` cũng giữ khoảng 19 CPU bận, nhưng gần hết là thời gian trong kernel (`sys` 2680 ms so với `usr` 164 ms) cho khoảng 77000 lần ngủ (`vcsw`): với critical section chỉ một phép cộng, mutex vẫn không rẻ, chỉ đỡ tệ hơn.

### 7.4. Công bằng

[`code/fairness.cpp`](code/fairness.cpp) cho T thread cùng xuất phát rồi tranh một khóa trong khoảng 500 ms, đếm mỗi thread lấy được bao nhiêu lần (lần lấy sau khi hết giờ không tính):

```bash
g++ -std=c++17 -O2 -pthread code/fairness.cpp -o /tmp/fairness && /tmp/fairness 8
# -> tas    T= 8 in 500 ms: total  1797951, per thread min    83195 max   563578
# -> ttas   T= 8 in 500 ms: total  3467383, per thread min    50105 max  1104102
# -> ticket T= 8 in 500 ms: total  3417172, per thread min   424547 max   428519
# -> mutex  T= 8 in 500 ms: total  4787891, per thread min   535106 max   673719
```

Ba lần chạy cho cùng một bức tranh:

| Khóa | Tổng số lần lấy (3 lần chạy) | Thread ít nhất / nhiều nhất, lần lệch nhất |
|---|---:|---:|
| TAS | 1060686 - 2124638 | 15507 / 373956 |
| TTAS | 2963229 - 3467383 | 16661 / 1372079 |
| Ticket | 3417172 - 3445855 | 427820 / 432359 |
| `std::mutex` | 4707563 - 4787891 | 535106 / 673719 |

TTAS không hứa gì về thứ tự: có lần một thread lấy được khóa 1372079 lần trong khi thread khác chỉ được 16661 lần, chênh 82 lần. Ticket lock chia đều gần như tuyệt đối (lần lệch nhất chênh khoảng 1%). `std::mutex` cũng không hứa công bằng (mục 2 của [mutex.md](../../mutex.md)) nhưng ở đây chênh chưa tới 1,3 lần, và tổng lại cao nhất.

### 7.5. 44 thread trên 22 CPU

Cùng 880000 lần lock, giờ chia cho 44 thread, gấp đôi số CPU (quá tải CPU):

```bash
for k in mutex ttas pthread tas; do /tmp/spin_bench $k 44; done
# -> mutex   T=44 wall=   132 ms cpu=  2738 ms (usr    191, sys   2547) cpus=20.7 ns/op=    150.4 vcsw= 70160 ivcsw=  20107 ok
# -> ttas    T=44 wall=   351 ms cpu=  7144 ms (usr   7141, sys     3) cpus=20.3 ns/op=    399.1 vcsw=    50 ivcsw=    652 ok
# -> pthread T=44 wall=   515 ms cpu= 10702 ms (usr  10697, sys     5) cpus=20.8 ns/op=    585.6 vcsw=    50 ivcsw=   1282 ok
# -> tas     T=44 wall=  2221 ms cpu= 46820 ms (usr  46806, sys    14) cpus=21.1 ns/op=   2523.4 vcsw=    52 ivcsw=   9709 ok
/usr/bin/time -f '%e s wall, %U s user, %S s sys' timeout 10 /tmp/spin_bench ticket 44
# -> Command exited with non-zero status 124
# -> 10.00 s wall, 214.87 s user, 0.11 s sys
```

So với 22 thread, cùng lượng việc (trung vị 3 lần chạy; ticket 44 thread chạy một lần, CPU của nó là 10 giây trước khi `timeout` dừng chương trình):

| Khóa | Wall, 22 thread (ms) | Wall, 44 thread (ms) | CPU, 22 thread (s) | CPU, 44 thread (s) |
|---|---:|---:|---:|---:|
| `std::mutex` | 148 | 132 | 2.8 | 2.7 |
| TTAS | 237 | 385 | 3.8 | 7.9 |
| `pthread_spinlock_t` | 243 | 366 | 3.9 | 7.5 |
| TAS | 450 | 2187 | 7.4 | 45.4 |
| Ticket | 2498 | không xong sau 10000 | 53.1 | 215.0 |

Bốn kiểu phản ứng khác nhau:

- **`std::mutex` không đổi**: 132 ms, ngang 22 thread. Thread chờ ngủ, nên thêm thread chỉ thêm người ngủ.
- **TAS sụp**: chậm gần 5 lần so với chính nó ở 22 thread và 17 lần so với mutex, đốt 45 giây CPU cho việc mutex làm bằng 2,7 giây. Ba lần chạy cho TAS 44 thread từ 2067 đến 2221 ms.
- **TTAS và `pthread_spinlock_t` chậm đi chừng 1,5 lần và đốt gấp đôi CPU**, nhưng không sụp. Hai khóa này không công bằng: khi mở, khóa rơi vào tay thread nào đang chạy và đọc được trước. Thread giữ khóa chỉ giữ trong một phép cộng, nên xác suất nó bị lấy CPU đúng lúc đang giữ rất nhỏ.
- **Ticket lock sụp hẳn**: không xong sau 10 giây, trong lúc đó đốt 215 giây CPU, tức khoảng 21 CPU quay liên tục. Mỗi lần trao tay phải tới đúng thread cầm số kế tiếp, và với 44 thread trên 22 CPU, ít nhất một nửa số thread đang nằm chờ CPU. Mỗi khi đến lượt một thread như vậy, mọi CPU khác quay vô ích cho tới khi scheduler cho nó chạy lại; lượt chạy tối thiểu ở kernel này là 3 ms (mục 5.3), trong khi một lần trao tay bình thường chỉ mất vài trăm ns.

Đo kiểu khác cho thấy rõ hơn, bằng `fairness` với khoảng 500 ms:

```bash
/tmp/fairness 44
# -> tas    T=44 in 500 ms: total   160200, per thread min      302 max    32550
# -> ttas   T=44 in 504 ms: total   479042, per thread min      635 max   111175
# -> ticket T=44 in 504 ms: total    16085, per thread min        2 max      993
# -> mutex  T=44 in 500 ms: total  4186463, per thread min    86385 max   119557
```

Ba lần chạy: ticket lock trao khóa được 3193, 5901 và 16085 lần; TTAS 479042 đến 686426 lần; `std::mutex` 4017743 đến 4186463 lần. Ticket lock còn có thread chỉ được 0 lần trong cả nửa giây: nó chỉ công bằng với những thread đã lấy số, mà thread không có CPU thì không lấy được số. Ngay cả 22 thread trên 22 CPU cũng không an toàn cho ticket lock: ba lần chạy `fairness 22` cho 280001, 13122 và 131961 lần. Số thread không vượt số CPU, nhưng thread vẫn bị lấy CPU: ba lần chạy ticket lock 22 thread ở mục 7.3 có từ 3180 đến 13645 lần `ivcsw`.

> Spinlock không công bằng chịu được việc thread giữ khóa thỉnh thoảng bị lấy CPU, vì khóa có thể đi tiếp sang thread khác ngay khi được nhả. Spinlock công bằng thì không: nó buộc khóa phải đi qua đúng thread kế tiếp, và một thread không có CPU chặn cả hàng.

### 7.6. Critical section dài

Critical section dài hơn thì spinlock xong sớm hơn mutex, nhưng đốt gấp 2,4 tới 3,6 lần CPU. Tham số thứ tư của `spin_bench` là số phép cộng trong critical section. Với 1000 phép cộng, một thread một mình mất khoảng 0,4 đến 0,6 µs cho mỗi lần lock (dòng `T= 1`); chia 88000 lần lock cho 22 và 44 thread:

```bash
for t in 1 22 44; do for k in mutex ttas pthread; do /tmp/spin_bench $k $t 88000 1000; done; done
# -> mutex   T= 1 wall=    46 ms cpu=    46 ms (usr     46, sys     0) cpus= 1.0 ns/op=    522.4 vcsw=     2 ivcsw=      2 ok
# -> ttas    T= 1 wall=    38 ms cpu=    38 ms (usr     38, sys     0) cpus= 1.0 ns/op=    434.9 vcsw=     2 ivcsw=      1 ok
# -> pthread T= 1 wall=    45 ms cpu=    44 ms (usr     44, sys     0) cpus= 1.0 ns/op=    510.1 vcsw=     2 ivcsw=      3 ok
# -> mutex   T=22 wall=   104 ms cpu=   406 ms (usr    111, sys    295) cpus= 3.9 ns/op=   1180.4 vcsw= 76857 ivcsw=    121 ok
# -> ttas    T=22 wall=    72 ms cpu=   787 ms (usr    787, sys     0) cpus=10.9 ns/op=    819.6 vcsw=    26 ivcsw=     22 ok
# -> pthread T=22 wall=    63 ms cpu=  1049 ms (usr   1047, sys     2) cpus=16.7 ns/op=    714.8 vcsw=    28 ivcsw=     45 ok
# -> mutex   T=44 wall=   103 ms cpu=   428 ms (usr    134, sys    294) cpus= 4.1 ns/op=   1173.9 vcsw= 77251 ivcsw=    190 ok
# -> ttas    T=44 wall=    83 ms cpu=  1376 ms (usr   1374, sys     2) cpus=16.6 ns/op=    941.2 vcsw=    51 ivcsw=     83 ok
# -> pthread T=44 wall=   112 ms cpu=  2051 ms (usr   2050, sys     1) cpus=18.4 ns/op=   1267.5 vcsw=    50 ivcsw=    110 ok
```

| Khóa | Wall, 22 thread (ms) | CPU bận, 22 thread | Wall, 44 thread (ms) | CPU bận, 44 thread |
|---|---:|---:|---:|---:|
| `std::mutex` | 104 | 3.9 | 106 | 4.0 |
| TTAS | 72 | 13.2 | 75 | 17.6 |
| `pthread_spinlock_t` | 63 | 15.5 | 80 | 19.2 |

(Trung vị 3 lần chạy.) Khi critical section dài cỡ nửa micro giây, giá trao tay của mutex lộ ra: với 88000 lần lock có khoảng 77000 lần một thread phải ngủ (`vcsw`), nên phần lớn lần lock là một lần đánh thức, và mỗi lần lock của mutex tốn khoảng 1,2 µs so với 0,5 µs khi chạy một mình. Spinlock trao tay nhanh hơn nên xong sớm hơn 25 tới 40%, nhưng giữ 13 tới 19 CPU bận so với khoảng 4 của mutex; tính tổng, trung vị CPU của TTAS và `pthread_spinlock_t` là 974 đến 1554 ms, của mutex là 406 đến 428 ms, gấp 2,4 tới 3,6 lần. Tiết kiệm được chừng 30 ms, nhưng suốt quãng đó mười mấy CPU không làm được việc gì khác; trên một máy còn chạy việc khác, số CPU đó lấy từ chính những việc ấy.

### 7.7. Chờ một sự kiện

Nhiều chỗ "spinlock" thật ra là chờ một cờ bật lên. [`code/flag_wait.cpp`](code/flag_wait.cpp) cho một thread chờ cờ mà main bật sau 300 ms, một lần bằng vòng `test()` + `pause`, một lần bằng `wait()` của C++20:

```bash
g++ -std=c++20 -O2 -pthread code/flag_wait.cpp -o /tmp/flag_wait && /tmp/flag_wait
# -> spin  wall  300 ms, waiter CPU 299.883 ms, flag at 0x7fff90c0f20f
# -> wait  wall  300 ms, waiter CPU   0.027 ms, flag at 0x7fff90c0f20f
```

Ba lần chạy: thread quay tốn 299,9 đến 300,1 ms CPU, thread `wait` tốn 0,027 đến 0,040 ms. Nhìn bên dưới bằng `strace`:

```bash
strace -f -e trace=futex,sched_yield /tmp/flag_wait 2>&1 | grep -v -E 'resumed|^\+\+\+|exited|attached'
# -> [pid 426450] futex(0x787d3fa00910, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 426451, NULL, FUTEX_BITSET_MATCH_ANY) = 0
# -> [pid 426459] sched_yield()              = 0
# -> [pid 426459] sched_yield()              = 0
# -> [pid 426459] sched_yield()              = 0
# -> [pid 426459] sched_yield()              = 0
# -> [pid 426459] futex(0x63af9d7fc640, FUTEX_WAIT, 1, NULL <unfinished ...>
# -> [pid 426450] futex(0x63af9d7fc640, FUTEX_WAKE, 2147483647) = 1
# -> [pid 426450] futex(0x787d3fa00910, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 426459, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> spin  wall  301 ms, waiter CPU 300.113 ms, flag at 0x7ffdd51a37ef
# -> wait  wall  302 ms, waiter CPU   0.127 ms, flag at 0x7ffdd51a37ef
nm -C -S /tmp/flag_wait | grep _S_for
# -> 0000000000004080 0000000000000800 u std::__detail::__waiter_pool_base::_S_for(void const*)::__w
```

Khớp từng bước với mục 5.2:

- Dòng `FUTEX_WAIT_BITSET` đầu và cuối là main chờ `join`. Thread `wait` gọi `sched_yield()` đúng 4 lần (bước 2), 12 lần `pause` trước đó không hiện vì không phải system call, rồi `FUTEX_WAIT` và ngủ.
- Địa chỉ futex `0x63af9d7fc640` không phải địa chỉ của cờ (`0x7ffdd51a37ef`, trên stack). Chạy lại dưới `strace` và đọc `/proc/<pid>/maps` trong lúc thread đang ngủ thì thấy địa chỉ futex nằm trong trang `rw-p` của chính file `flag_wait`, nơi `nm` thấy bảng `__w` 2048 byte, tức 16 ô, mỗi ô 128 byte.
- `notify_one()` gọi `FUTEX_WAKE` với `2147483647` (`INT_MAX`): đánh thức tất cả thread chờ trên ô đó, không phải một.

`wait`/`notify` là công cụ để chờ một sự kiện mà không đốt CPU, không phải một spinlock tốt hơn. Dựng một khóa từ `atomic_flag` + `wait` + `notify_one` thì được một khóa ngủ, và với libstdc++ 11, mỗi `notify_one` khi có người chờ là một lần đánh thức cả nhóm.

## 8. Spinlock của MDD

### 8.1. Lỗi đặt sai dấu ngoặc

`SpinLock::lock()` của MDD đặt dấu `}` đóng vòng `for` sai chỗ, nên vòng chờ thành code chết. `spin_lock.h` trong submodule `mdd-drive-backend` của nhánh `v4.4.11`, nguyên văn (bản sao nằm ở [`code/mdd_spin_lock.h`](code/mdd_spin_lock.h), chỉ thêm hai dòng comment ở đầu):

```cpp
#pragma once

#include <atomic>
#include <mutex>

class SpinLock {
    std::atomic_bool _lock;
public:
    SpinLock() :
        _lock{false} {}

    bool try_lock() {
        return  !_lock.load(std::memory_order_relaxed) &&
                !_lock.exchange(true, std::memory_order_acquire);
    }

    void lock() {
        for(;;) {
            if(!_lock.exchange(true, std::memory_order_acquire)) {
                return;
            }
        }

        while(_lock.load(std::memory_order_relaxed)) {
            __builtin_ia32_pause();
        }
    }

    void unlock() {
        _lock.store(false, std::memory_order_release);
    }
};
```

Vòng `for(;;)` không có `break`, chỉ thoát bằng `return`. Vì vậy vòng `while` có `__builtin_ia32_pause()` nằm **sau** một vòng vô hạn: không đường nào chạy tới nó, nó là code chết. `lock()` thật sự chỉ là `exchange` lặp liên tục, tức đúng TAS ở mục 6.1, không có vòng đọc, không có `pause`. Ý định rõ ràng là TTAS ở mục 6.2: `try_lock` giống hệt `try_lock` trong bài *Correctly implementing a spinlock in C++* của Erik Rigtorp, chỉ khác tên biến, còn `lock()` là vòng lặp của bài đó, chỉ khác là dấu `}` đóng `for` bị đặt trước vòng `while` thay vì sau nó.

Lịch sử của file:

```bash
git -C mdd-drive-backend log --format='%h %ad %s' --date=short -- spin_lock.h
# -> 9c5bee57d 2023-03-03 in progress: stuck somewhere ...
# -> a03a9a893 2021-10-20 Remove SpinLock_RAII class
# -> 82d635686 2021-10-20 Fix implementation of spin lock
# -> 4994968da 2021-10-04 save
```

| Commit | Ngày | Hàm lấy khóa | Thực chất |
|---|---|---|---|
| `4994968da` | 2021-10-04 | `AcquireLock()`: `while(!_lock.exchange(true, ...));` | Điều kiện ngược: lặp khi khóa **mở**, thoát ngay khi khóa đang bị giữ, nên hai thread có thể cùng "giữ" khóa |
| `82d635686` | 2021-10-20 | `AcquireLock()`: `while(_lock.exchange(true, ...));` | TAS đúng |
| `a03a9a893` | 2021-10-20 | Đổi tên thành `lock()`, `try_lock()`, `unlock()`, thân giữ nguyên | TAS, và từ đây dùng được với `std::lock_guard` |
| `9c5bee57d` | 2023-03-03 | Bản ở trên | Định viết TTAS, đặt sai ngoặc, kết quả vẫn là TAS |

Compiler xác nhận vòng `while` đã biến mất. [`code/lock_codegen.cpp`](code/lock_codegen.cpp) gọi `lock()` của ba lớp; output rút gọn:

```bash
g++ -std=c++17 -O2 -c code/lock_codegen.cpp -o /tmp/lock_codegen.o && objdump -d --no-show-raw-insn -C /tmp/lock_codegen.o
# -> 0000000000000000 <LockMdd(SpinLock&)>:
# ->   10:    mov    %edx,%eax
# ->   12:    xchg   %al,(%rdi)
# ->   14:    test   %al,%al
# ->   16:    jne    10 <LockMdd(SpinLock&)+0x10>
# ->   18:    ret
# -> 0000000000000020 <LockTas(TasLock&)>:
# ->   30:    mov    %edx,%eax
# ->   32:    xchg   %al,(%rdi)
# ->   34:    test   %al,%al
# ->   36:    jne    30 <LockTas(TasLock&)+0x10>
# ->   38:    ret
# -> 0000000000000040 <LockTtas(TtasLock&)>:
# ->   50:    mov    %edx,%eax
# ->   52:    xchg   %al,(%rdi)
# ->   54:    test   %al,%al
# ->   56:    je     70 <LockTtas(TtasLock&)+0x30>
# ->   60:    movzbl (%rdi),%eax
# ->   63:    test   %al,%al
# ->   65:    je     50 <LockTtas(TtasLock&)+0x10>
# ->   67:    pause
# ->   69:    jmp    60 <LockTtas(TtasLock&)+0x20>
# ->   70:    ret
for o in O0 O2; do g++ -std=c++17 -$o -c code/lock_codegen.cpp -o /tmp/lc.o; echo "$o: $(objdump -d -C /tmp/lc.o | grep -c pause) pause, in $(objdump -d -C /tmp/lc.o | awk '/^[0-9a-f]+ </{fn=$2} /pause/{print fn}')"; done
# -> O0: 1 pause, in <TtasLock::lock()>:
# -> O2: 1 pause, in <LockTtas(TtasLock&)>:
```

`LockMdd` và `LockTas` là cùng bốn lệnh `mov`, `xchg`, `test`, `jne`. Lệnh `pause` duy nhất trong file object thuộc về TTAS, ở cả `-O0` lẫn `-O2`: GCC không sinh mã cho đoạn không đường nào tới được, kể cả khi không tối ưu. Và không công cụ nào trên máy này báo lỗi: `g++ -Wall -Wextra -Wunreachable-code` im lặng, vì GCC 11 giữ cờ đó chỉ để tương thích (`gcc -Q --help=warnings` in `-Wunreachable-code [ignored]`), còn `cppcheck 2.7 --enable=all --language=c++` chỉ báo các hàm chưa được gọi (`unusedFunction`) và thiếu header hệ thống, không nói gì về vòng `while`.

### 8.2. So sánh với TTAS

`spin_bench mdd` dùng đúng file nguyên văn ở trên, và chạy xen kẽ trong cùng các đợt đo của mục 7.2, 7.3 và 7.5:

```bash
/tmp/spin_bench mdd 22
# -> mdd     T=22 wall=   515 ms cpu=  8249 ms (usr   8245, sys     4) cpus=16.0 ns/op=    585.3 vcsw=    28 ivcsw=    838 ok
```

Trung vị 3 lần chạy:

| Số thread | TAS (ns/lock) | `SpinLock` của MDD (ns/lock) | TTAS (ns/lock) | MDD chậm hơn TTAS |
|---:|---:|---:|---:|---:|
| 1, CPU 2 | 5.4 | 5.6 | 5.6 | 1.0 lần |
| 8 | 236.8 | 234.8 | 150.3 | 1.6 lần |
| 16 | 567.1 | 563.1 | 209.6 | 2.7 lần |
| 22 | 511.6 | 585.3 | 269.7 | 2.2 lần |
| 44 | 2484.8 | 1436.6 | 437.3 | 3.3 lần |

Không tranh chấp thì không có khác biệt, vì vòng chờ không bao giờ chạy. Có tranh chấp thì `SpinLock` của MDD đi cùng TAS, chậm hơn TTAS từ 1,6 đến 3,3 lần. Ở 44 thread, ba lần chạy cho MDD 597, 1268 và 1264 ms, đốt 11,1 đến 26,5 giây CPU, so với TTAS 351 đến 454 ms và 7,1 đến 9,3 giây.

Sửa ngoặc là đủ để thành TTAS. Nhưng mục 8.3 cho thấy vấn đề lớn hơn không nằm ở dấu ngoặc.

### 8.3. Thao tác trong critical section

Sáu chỗ khai báo `SpinLock` trong `mdd-drive-backend`:

| Biến | File | Giữ khóa trong lúc | Bên chờ |
|---|---|---|---|
| `ProcessFork::_lock` | `TransferFiles/transfer_process_v2.h` | `Fork()`: duyệt `_forks`, tạo và `detach` tối đa 5 `std::thread`, gọi `forkable->Fork()` cho từng phần | `RemoveProcess()` gọi `lock()`: quay |
| `FileProcessFork::_lock` | `TransferFiles/transfer_process_v2.h` | `GetFile()`: `_source->Next()`; `Fork()`: `_source->Fragment()`, với thư mục là duyệt đĩa lấy tối đa 128 file thường (`FolderSrc` trong `storage_v2.h`) | `lock()`: quay |
| `BigFileHandles::_lock` | `TransferFiles/storage_v2.h`, `usb.cpp` | `Interrupt()`, gọi khi hủy chép: với mỗi pid, `Utils::SimpleSpawn("kill -15 <pid>")`, tức `popen()` + đọc output + `pclose()` | `Add()`/`Remove()` gọi `lock()`: quay |
| `TransferFileNotif::_lock` | `TransferFiles/transfer_file_v2.h` | `_message.Send()` gửi tiến độ lên UI | Chỉ `try_lock`, bận thì bỏ qua |
| `RestoreNotif::_send_msg` | `RestorationFiles/restoration_files.h` | `_message.Send()` | Chỉ `try_lock` |
| `ScanSession::_uiLock` | `session.h` | Chỗ dùng trong `session.cpp` đã bị comment | Không dùng |

Ba chỗ đầu có thread quay thật, và cả ba giữ khóa trong lúc làm những việc có thể ngủ: tạo thread (cấp stack, `clone3`), duyệt thư mục trên ổ USB (system call đọc đĩa), chạy một shell (`popen` tạo process, chờ nó kết thúc). Trong `ProcessFork`, thread vừa chạy xong `ExecuteFork` gọi `RemoveProcess()`, và nếu lúc đó một thread khác đang ở trong `Fork()` tạo thread mới thì nó quay suốt quãng ấy. Với `BigFileHandles`, mỗi file lớn hơn 100 MiB (`BIG_FILE_SIZE_LIMIT`) được chép bằng một process `cp` riêng (`Usb::CopyBigFile`), pid của nó được `Add()` vào danh sách và `Remove()` khi xong; thread chép nào bắt đầu hay kết thúc một file lớn trong lúc `Interrupt()` đang chạy lệnh `kill` thì quay theo.

Đo giá của hai kiểu giữ khóa đó bằng [`code/hold_cost.cpp`](code/hold_cost.cpp), dùng `SpinLock` nguyên văn: giữ khóa trong lúc tạo 5 thread (mỗi thread mới xin khóa ngay, trường hợp xấu nhất là một worker xong việc tức thì), và giữ khóa trong lúc chạy 5 lệnh `popen("kill -0 <pid của mình>")`, đúng kiểu `SimpleSpawn`:

```bash
g++ -std=c++17 -O2 -pthread code/hold_cost.cpp -o /tmp/hold_cost && /tmp/hold_cost
# -> threads: held    199 us to create 5 threads, they spun    129 us CPU in total
# -> popen:   held   4800 us to run 5 commands, the waiter spun   4748 us CPU
```

Ba lần chạy: tạo 5 thread giữ khóa 199 đến 365 µs, các thread chờ đốt tổng cộng 99 đến 235 µs CPU; 5 lệnh `popen` giữ khóa 4800 đến 5574 µs, và thread chờ đốt 4748 đến 5377 µs CPU, tức gần trọn thời gian giữ. Với spinlock, mỗi micro giây chủ ngủ là một micro giây CPU của mỗi thread chờ bị đốt, và đó là với 5 lệnh trên một máy rảnh; `Interrupt()` chạy một lệnh cho mỗi file lớn đang chép, lúc người dùng hủy giữa chừng.

### 8.4. Cách sửa

Thứ tự nên làm:

1. **Thay `SpinLock` bằng `std::mutex`.** Lớp của MDD đã có đúng ba hàm `lock`, `unlock`, `try_lock`, nên đổi kiểu khai báo là đủ, các chỗ gọi giữ nguyên. Chuẩn C++ cho phép `std::mutex::try_lock` thất bại giả, và không phải chỗ nào cũng chịu được: lần `Fork()` đầu tiên trong `Process()` mà bỏ qua thì không thread nào được tạo, còn `Process()` chờ `IsDone()` mãi. Nhưng glibc 2.35 không thất bại giả khi lock elision tắt, mà mặc định nó tắt (`sysdeps/unix/sysv/linux/x86/elision-conf.c`: *"the default, which is disabled"*): `try_lock` của mutex thường là một lệnh CAS đổi `0` thành `1` (`lll_trylock` trong `sysdeps/nptl/lowlevellock.h`), chỉ hỏng khi khóa đang bị giữ, giống `try_lock` của `SpinLock`. Theo mục 7.3, ở mọi mức tranh chấp từ 4 thread trở lên, mutex nhanh hơn; và khi chủ ngủ (mục 8.3), thread chờ ngủ theo thay vì đốt CPU.
2. **Đưa việc chậm ra khỏi critical section.** `Interrupt()` chỉ cần chép danh sách handle trong khóa, rồi chạy `kill` ngoài khóa; `Fork()` có thể chọn phần việc trong khóa rồi tạo thread sau khi nhả. Đây là đúng bài học critical section ngắn ở mục 6 của [mutex.md](../../mutex.md).
3. **Nếu vẫn muốn một spinlock** cho chỗ nào đó thật sự chỉ giữ vài chục ns, thì đóng `for` sau vòng `while`, tức đúng `TtasLock` ở mục 6.2, và đo trước khi tin (mục 7).

## 9. Phạm vi áp dụng

| Tình huống | Dùng | Vì sao |
|---|---|---|
| Code ứng dụng thông thường, kể cả critical section ngắn | `std::mutex` | Từ 4 thread tranh chấp, mutex nhanh hơn mọi spinlock (mục 7.3) |
| Critical section có system call, I/O, cấp phát lớn, tạo thread, gọi code lạ | `std::mutex` | Chủ có thể ngủ giữa chừng; spinlock biến thời gian đó thành CPU bị đốt (mục 8.3) |
| Số thread có thể vượt số CPU, hoặc máy chạy chung với tiến trình khác | `std::mutex` | Thread chờ ngủ nên không giành CPU của thread giữ khóa (mục 7.5) |
| Cần thứ tự FIFO | Không dùng ticket lock trong user space | Một thread không có CPU chặn cả hàng (mục 7.5) |
| Critical section vài chục ns, rất ít thread, mỗi thread ghim một CPU riêng | TTAS có `pause` hoặc `pthread_spinlock_t`, sau khi đo | Ở 2 thread spinlock thắng (mục 7.3) |
| Thread `SCHED_FIFO` trên CPU riêng, không ai khác chạy ở đó | `pthread_spinlock_t` có thể hợp | Trường hợp man page nhắm tới; vẫn phải lo đảo ưu tiên (mục 10) |
| Chờ một sự kiện, không phải khóa | `std::atomic_flag::wait`/`notify` (C++20) hoặc condition variable | Ngủ thay vì quay (mục 7.7) |
| Muốn quay một chút rồi mới ngủ | `PTHREAD_MUTEX_ADAPTIVE_NP` | Xem [adaptive.md](../adaptive/adaptive.md) |
| Code trong kernel | `spinlock_t` | Giữ khóa là tắt preemption (mục 5.3) |

Linus Torvalds viết về đúng chủ đề này năm 2020: *"I repeat: do not use spinlocks in user space, unless you actually know what you're doing. And be aware that the likelihood that you know what you are doing is basically nil."* Trong cùng bài, ông giải thích vì sao trong kernel thì được: *"inside the kernel spinlocks are fine, because the kernel itself can say "hey, I'm doing a spinlock, you can't schedule me right now""*, và vì sao chêm `sched_yield()` vào vòng quay không cứu được: *"It will easily result in scheduling storms while people are yielding to all the wrong processes."*

> Câu hỏi đúng không phải "spinlock có nhanh hơn không" mà là "trong lúc tôi giữ khóa, có chắc tôi luôn đang chạy trên CPU không". Trong user space, câu trả lời gần như luôn là không.

## 10. Quan hệ với các loại mutex khác

| Loại | So với spinlock |
|---|---|
| [Thường](../../mutex.md) | Cùng ngữ nghĩa: loại trừ lẫn nhau, không đệ quy, không kiểm tra lỗi. Khác ở chỗ chờ: ngủ trên futex thay vì quay |
| [Thích nghi](../adaptive/adaptive.md) | Lai giữa hai: quay một số vòng giới hạn như spinlock, hết vòng mà chưa lấy được thì ngủ như mutex thường |
| [Kiểm lỗi](../errorcheck_mutex/errorcheck_mutex.md) | Biết chủ là ai nên trả `EDEADLK`, `EPERM`; spinlock không lưu chủ nên khóa lại là quay mãi, unlock hộ là thành công (mục 4) |
| [Đệ quy](../recursive_mutex/recursive_mutex.md) | Phải biết chủ để đếm số lần lock; spinlock không làm được, tự lock lại là tự deadlock (mục 4.2) |
| [Có hẹn giờ](../timed_mutex/timed_mutex.md) | Spinlock không có `timedlock`; muốn bỏ cuộc thì tự vòng `trylock` |
| [Đọc-ghi](../shared_mutex/shared_mutex.md) | POSIX không có spinlock đọc-ghi; `pthread_rwlock_t` ngủ khi phải chờ |
| [Bền vững](../robust/robust.md) | Chủ chết thì spinlock đóng mãi và ai chờ cũng quay mãi (mục 4.3); robust mutex trả `EOWNERDEAD` |
| [Dùng chung giữa process](../process_shared_mutex/process_shared_mutex.md) | Cả hai đặt trong bộ nhớ dùng chung với `PTHREAD_PROCESS_SHARED`; spinlock của glibc không cần futex nên cờ đó không đổi gì bên trong (mục 4.3) |
| [Giao thức ưu tiên](../priority/priority.md) | Spinlock không có giao thức ưu tiên. Với `SCHED_FIFO`, sched(7) viết *"A SCHED_FIFO thread runs until either it is blocked by an I/O request, it is preempted by a higher priority thread, or it calls sched_yield(2)"*: thread ưu tiên cao quay trên cùng CPU với thread ưu tiên thấp đang giữ khóa thì thread kia không bao giờ được chạy để nhả. Man page `pthread_spin_init(3)` gọi spinlock là *"prone to priority inversion and unbounded spin times"* |

## 11. Ca thực tế

Spinlock trong code user space hiếm hơn mutex nhiều, vì những lý do ở mục 7.5 và mục 9, và không ca nào dưới đây dùng `pthread_spinlock_t` của mục 3.2: dự án nào cần spinlock cũng tự viết trên lệnh atomic.

| Dự án | Chỗ dùng | Giải quyết việc gì |
|---|---|---|
| MDD | `mdd-drive-backend/spin_lock.h`, dòng 17-27 | `SpinLock::lock()` định viết TTAS, nhưng dấu `}` đặt sai biến vòng đọc có `pause` thành code chết, nên thật ra là TAS, chậm hơn TTAS từ 1,6 đến 3,3 lần khi có tranh chấp (mục 8.1, mục 8.2) |
| MDD | `mdd-drive-backend/spin_lock.h`, dòng 12-18 ở commit `4994968da` | Bản đầu của `AcquireLock()` viết ngược điều kiện, rồi được đem thay `std::mutex` ở chỗ 5 thread chia nhau kết quả quét; suốt 15 ngày chỗ đó mất loại trừ lẫn nhau mỗi khi có tranh chấp (mục 11.3) |
| MDD | `mdd-drive-backend/TransferFiles/transfer_process_v2.h`, dòng 60-63, 67-70, 128-156, 172-174 | Giữ `SpinLock` trong lúc duyệt thư mục trên ổ USB (`FolderSrc::Fragment`, `mdd-drive-backend/TransferFiles/storage_v2.h` dòng 96-103) và trong lúc tạo `std::thread`; thread chờ đốt CPU suốt quãng đó, đúng chỗ cần `std::mutex` (mục 8.3) |
| PostgreSQL 16.2 | [`src/include/storage/s_lock.h`, dòng 205-250](https://github.com/postgres/postgres/blob/REL_16_2/src/include/storage/s_lock.h#L205-L250) | Spinlock giữa các process trong bộ nhớ dùng chung, trên x86_64 là một byte: `TAS()` là `lock; xchgb`, vòng chờ dùng `TAS_SPIN` đọc trước rồi mới `xchgb`, tức TTAS. Luật của dự án cấm giữ nó quá vài chục lệnh hay qua một system call (mục 11.1) |
| PostgreSQL 16.2 | [`src/backend/storage/lmgr/s_lock.c`, dòng 122-199](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/storage/lmgr/s_lock.c#L122-L199) | Phần chờ của spinlock trên: quay `spins_per_delay` vòng rồi ngủ bằng `pg_usleep`, thời gian ngủ tăng ngẫu nhiên để process giữ khóa có lúc được chạy; số vòng quay tự thích nghi, và sau 1000 lần ngủ thì báo *"stuck spinlock detected"* (mục 11.1) |
| Linux 6.8 | [`kernel/locking/qspinlock.c`, dòng 32-67](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/qspinlock.c#L32-L67), [`include/asm-generic/qspinlock.h`, dòng 102-116](https://github.com/torvalds/linux/blob/v6.8/include/asm-generic/qspinlock.h#L102-L116) | `spinlock_t` trên x86 là queued spinlock: không tranh chấp thì một lệnh `cmpxchg`, có tranh chấp thì xếp hàng kiểu MCS (mục 6.3). Để cả khóa vừa 4 byte, cuối hàng đợi (tail) không lưu bằng một địa chỉ 8 byte mà bằng số CPU cộng 2 bit mức lồng (task, softirq, hardirq, NMI); làm được vì *"a spinlock disables recursion of its own context"* và chỉ có 4 mức lồng |
| Folly | [`folly/synchronization/MicroSpinLock.h`, dòng 77-87](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/synchronization/MicroSpinLock.h#L77-L87) | TTAS một byte, kiểu POD, vùng nhớ toàn số 0 là khóa mở, dành cho rất nhiều mẩu dữ liệu nhỏ; trên x86 quay tới 4096 lệnh `pause` rồi chuyển sang ngủ từng 500 µs. Header của nó mở đầu bằng lời khuyên đừng dùng spinlock (mục 11.2) |
| Boost.Interprocess 1.92.0 | [`sync/spin/mutex.hpp`, dòng 98-109](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/spin/mutex.hpp#L98-L109), [`sync/spin/wait.hpp`, dòng 120-150](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/spin/wait.hpp#L120-L150) | Trên Windows (mặc định), macOS, FreeBSD và Cygwin, `interprocess_mutex` chính là spinlock này trong bộ nhớ dùng chung: một số 32 bit, `0` là mở nên vùng nhớ vừa xóa về 0 đã là mutex hợp lệ; lock là CAS `0` thành `1`, unlock là CAS `1` thành `0`; lúc chờ trên máy nhiều core thì thử lại liền 8 lần, rồi 24 lần có `pause` xen giữa, rồi nhường CPU hoặc ngủ một tick hệ thống (system tick). Không lưu chủ, nên process chết khi đang giữ thì khóa đóng mãi như mục 4.3; macro `BOOST_INTERPROCESS_ENABLE_TIMEOUT_WHEN_LOCKING` chỉ làm `lock()` ném exception sau 10 giây, khóa vẫn bị giữ |
| Chromium 155.0.8059.39 | [`allocator_shim_default_dispatch_to_partition_alloc.cc`, dòng 57-68](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/shim/allocator_shim_default_dispatch_to_partition_alloc.cc#L57-L68) | Khóa bảo vệ việc tạo partition chính của `malloc`, chỉ làm một lần (double-checked locking trong `GetSlowPath`). Đoạn này có thể chạy ngay ở lần cấp phát đầu tiên, khi CRT của Windows còn đang khởi tạo nên chưa dùng được biến `static` trong hàm, và code chủ ý tránh `base::Lock`. Vòng CAS trần, không `pause`: chấp nhận được chỉ vì nó hiếm khi chạy và gần như không có tranh chấp |
| Chromium 155.0.8059.39 | [`components/viz/service/debugger/viz_debugger.cc`, dòng 377-398](https://github.com/chromium/chromium/blob/155.0.8059.39/components/viz/service/debugger/viz_debugger.cc#L377-L398), [`rwlock.cc`, dòng 11-42](https://github.com/chromium/chromium/blob/155.0.8059.39/components/viz/service/debugger/rwlock.cc#L11-L42) | Khóa đọc-ghi tự viết, quay CAS trên một số `int32_t` (số reader, hoặc `-1` khi có writer), không `pause`, không nhường CPU. `FilterDebugStream` gọi `WriteLock()` ở dòng 378, rồi `return` ở dòng 384 và 398 khi JSON thiếu `filters` hay `active` mà không gọi `WriteUnLock()`: số đó kẹt ở `-1`, và mọi `ReadLock()`, `WriteLock()` sau đó quay mãi. Lỗi nằm trong công cụ debug, mặc định tắt ở official build |

### 11.1. PostgreSQL `slock_t`

Spinlock của PostgreSQL có luật dùng, và có lối thoát: quay một lúc chưa được thì ngủ. Các backend của PostgreSQL là những process riêng dùng chung một vùng bộ nhớ, nên mọi khóa của nó là khóa giữa các process, và spinlock là tầng thấp nhất (README gọi nó là *"infrastructure for lightweight locks"*). Bản x86_64 trong `s_lock.h`, dòng 221-235, nguyên văn:

```c
#define TAS_SPIN(lock)    (*(lock) ? 1 : TAS(lock))

static __inline__ int
tas(volatile slock_t *lock)
{
	slock_t		_res = 1;

	__asm__ __volatile__(
		"	lock			\n"
		"	xchgb	%0,%1	\n"
:		"+q"(_res), "+m"(*lock)
:		/* no inputs */
:		"memory", "cc");
	return (int) _res;
}
```

`tas()` là TAS của mục 6.1: một lệnh `xchgb` ghi `1` vào byte khóa và trả về giá trị cũ, `0` nghĩa là lấy được. `TAS_SPIN` đọc thường byte đó trước và chỉ `xchgb` khi thấy nó bằng `0`: đó là TTAS của mục 6.2. Macro `S_LOCK` thử `TAS()` trần một lần, hỏng mới vào `s_lock()` để quay bằng `TAS_SPIN`, vì comment ngay trên trích tài liệu của Intel: đọc trước chỉ có lợi *"only when spinning"*. Mỗi vòng quay gọi `SPIN_DELAY()`, trên x86_64 là `rep; nop`, tức lệnh `pause` (mục 5.3).

Thứ đáng chép nhất là luật dùng, ở [`src/backend/storage/lmgr/README`, dòng 8-18](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/storage/lmgr/README#L8-L18): khóa phải giữ lâu hơn *"a few dozen instructions, or across any sort of kernel call (or even a call to a nontrivial subroutine)"* thì không được dùng spinlock; spinlock cũng không có phát hiện deadlock và không tự nhả khi lỗi. Hai vế đầu chính là hai điều `SpinLock` của MDD vi phạm ở mục 8.3, nơi khóa bị giữ qua `popen`, qua tạo thread và qua duyệt thư mục.

Phần chờ trong `s_lock.c` là lối thoát cho chuyện ở mục 7.5. Quay `spins_per_delay` vòng mà chưa được thì ngủ bằng `pg_usleep`: lần đầu 1 ms, mỗi lần sau nhân với một hệ số ngẫu nhiên từ 1 tới 2, quá 1 giây thì quay về 1 ms. Comment đầu file giải thích vì sao phải tăng: process giữ khóa có thể bị scheduler hạ mức ưu tiên (*"nice'd down"*), và khi đó *"it will not get scheduled until all would-be acquirers are sleeping"*. Khác mutex thích nghi ([adaptive.md](../adaptive/adaptive.md)), không ai đánh thức process đang ngủ khi khóa mở: nó tự dậy khi hết giờ. Số vòng quay cũng tự thích nghi: lấy được khóa mà chưa phải ngủ thì `spins_per_delay` cộng 100 (tối đa 1000), phải ngủ thì trừ 1 (tối thiểu 10). Sau `NUM_DELAYS` = 1000 lần ngủ, `s_lock_stuck()` báo lỗi mức `PANIC` *"stuck spinlock detected"*. README gọi khoảng chờ đó là *"a minute or so"*, comment trong `s_lock.c` ước *"2 or so minutes"*; đằng nào cũng là vô tận so với thời gian giữ khóa dự kiến, nên PostgreSQL coi đó là lỗi, trong khi `pthread_spinlock_t` của glibc quay mãi không báo gì (mục 4.3).

### 11.2. Folly `MicroSpinLock`

Header [`MicroSpinLock.h`](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/synchronization/MicroSpinLock.h#L17-L31) mở đầu bằng *"You most likely do _not_ want to use MicroSpinLock or any other kind of spinlock"*, với đúng lý do của mục 7.5 và mục 9: để scheduler cho thread ngủ tốt hơn là *"wasting a timeslice repeatedly querying a lock held by a thread that's blocked, and you can't prevent userspace programs blocking"*, và *"Spinlocks in an operating system kernel make much more sense than they do in userspace."* Hàm `lock()` (dòng 77-87), nguyên văn:

```cpp
  void lock() noexcept {
    detail::Sleeper sleeper;
    while (xchg_acquire(LOCKED) != FREE) {
      do {
        sleeper.wait();
      } while (payload()->load(std::memory_order_relaxed) == LOCKED);
    }
    assert(payload()->load() == LOCKED);
    annotate_rwlock_acquired(
        this, annotate_rwlock_level::wrlock, __FILE__, __LINE__);
  }
```

Khung là `TtasLock` của mục 6.2: `exchange` với `acquire`, hỏng thì quay trên `load` với `relaxed`. Khác ở hai chỗ, và cả hai đều đáng học:

- **Là POD, nên vùng nhớ toàn số 0 đã là khóa mở.** `TtasLock` chứa một `std::atomic<bool>` có initializer, nên phải được constructor khởi tạo. `MicroSpinLock` chỉ chứa một `uint8_t` trần (comment ở dòng 63: không dùng `std::atomic<>` để giữ tính POD), làm thao tác atomic qua một `reinterpret_cast` sang `std::atomic<uint8_t>*`, và `FREE = 0`. Header hứa *"Zero initializing these is guaranteed to be as good as calling init()"* (dòng 53-54): khóa nhúng được vào struct khác, kể cả struct packed, và vùng nhớ vừa xóa về 0 đã là khóa mở. `pthread_spinlock_t` của glibc trên x86-64 thì ngược lại: vùng nhớ toàn số 0 là khóa **đang bị giữ** (mục 4.1).
- **Quay có giới hạn rồi ngủ.** Trên x86, `sleeper.wait()` ([`detail/Sleeper.h`, dòng 35-72](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/synchronization/detail/Sleeper.h#L35-L72)) chạy một lệnh `pause` cho mỗi lần gọi, tới lần thứ 4096; từ đó mỗi lần gọi là `std::this_thread::sleep_for` 500 µs. Không ai đánh thức thread đang ngủ khi khóa mở, nên khi chủ giữ khóa lâu, độ trễ lấy khóa nhảy lên từng bậc nửa mili giây. Đó là cái giá của việc tự gắn "ngủ" vào spinlock thay vì ngủ trên futex như mutex (mục 3 của [mutex.md](../../mutex.md)).

### 11.3. MDD `AcquireLock()`

MDD từng đổi `std::mutex` sang spinlock tự viết và mất loại trừ lẫn nhau suốt 15 ngày. Bản đầu tiên của `mdd-drive-backend/spin_lock.h` (commit `4994968da`, 2021-10-04), dòng 12-18, nguyên văn:

```cpp
    bool RelaxLock() {
        return !_lock.exchange(true, std::memory_order_acquire);
    }

    void AcquireLock() {
        while(!_lock.exchange(true, std::memory_order_acquire));
    }
```

`exchange` trả về giá trị cũ. Khi khóa đang mở, vòng đầu ghi `true` và nhận `false`, `!false` là `true` nên lặp tiếp; vòng sau nhận lại chính `true` vừa ghi và thoát: thread lấy được khóa, chỉ tốn thêm một vòng. Khi khóa đang bị giữ, vòng đầu nhận `true` và thoát ngay: thread đi thẳng vào critical section trong lúc chủ còn ở trong đó. Hôm sau, commit `294fcb5d2` (*"Change mutex to SpinLock when parsing results"*, 2021-10-05) đổi `std::mutex lock_data` trong `ScanSession::ParsingResult` (`mdd-drive-backend/session.h`) thành `SpinLock`, đúng chỗ 5 thread (`NUM_PARSING_THREADS`) cùng đọc rồi tăng một iterator chung `data`. Tới commit `82d635686` (2021-10-20) mới bỏ dấu `!`; suốt 15 ngày đó, mỗi khi hai thread cùng muốn khóa thì cả hai cùng vào.

Ba điều rút ra:

- Lỗi này qua mọi test chạy một thread, vì không có tranh chấp thì khóa vẫn "lấy được". Muốn nó lộ ra thì test phải cho nhiều thread tranh cùng một khóa và kiểm được kết quả, chẳng hạn cùng cộng một biến rồi so tổng, như `spin_bench` ở mục 7 làm sau mỗi lần chạy (chữ `ok` cuối dòng).
- `RelaxLock()` ngay phía trên dùng cùng biểu thức `!_lock.exchange(...)` mà vẫn đúng, vì với try-lock, `true` nghĩa là đã lấy được. Chép biểu thức đó vào điều kiện vòng lặp, nơi `true` phải nghĩa là "chưa lấy được, thử lại", thì nghĩa đảo ngược.
- `std::mutex` vốn đúng sẵn, và theo mục 7.3 còn nhanh hơn mọi spinlock từ 4 thread tranh chấp. Đổi nó lấy spinlock tự viết là nhận rủi ro mà không chắc được gì; lịch sử ở mục 8.1 cho thấy lần sửa năm 2023, định nâng lên TTAS, lại đặt sai ngoặc.

## 12. Sai lầm thường gặp

- **Dùng spinlock vì nghĩ nó luôn nhanh hơn mutex.** Chỉ đúng khi không tranh chấp hoặc rất ít thread; từ 4 thread tranh chấp, `std::mutex` đã nhanh hơn (mục 7.3).
- **Giữ spinlock trong lúc làm việc có thể ngủ.** Tạo thread, đọc đĩa, `popen` trong khóa: thread chờ đốt CPU suốt thời gian đó (mục 8.3).
- **Viết TAS trần, không có vòng đọc và `pause`.** Từ 8 thread chậm hơn TTAS rõ rệt, ở 44 thread đốt gần gấp 6 lần CPU của TTAS (mục 6.1, mục 7.5).
- **Đặt sai ngoặc làm vòng chờ thành code chết, rồi tin compiler sẽ cảnh báo.** GCC 11 bỏ qua `-Wunreachable-code`, cppcheck cũng im; chỉ đọc mã máy mới thấy (mục 8.1).
- **Chọn ticket lock vì muốn công bằng.** Khi số thread có thể vượt số CPU, hoặc chỉ cần máy còn tiến trình khác, nó sụp nặng nhất (mục 7.5).
- **Quên `pthread_spin_init` cho khóa toàn cục.** Trên x86-64, vùng nhớ toàn số 0 là khóa đang bị giữ; trên aarch64 lại là khóa mở (mục 4.1).
- **Dựa vào spinlock để bắt lỗi dùng sai.** glibc trả `0` khi unlock hộ, khi `destroy` hay `init` lại một khóa đang bị giữ (mục 4.1).
- **Nghĩ `PTHREAD_PROCESS_SHARED` làm khóa an toàn khi process chết.** Chủ chết giữa chừng thì mọi process khác quay mãi (mục 4.3).
- **Chêm `sched_yield()` vào vòng quay cho "lịch sự".** Nhường CPU cho ai là việc của scheduler, không phải của vòng quay; Linus gọi kết quả là "scheduling storms" (mục 9).
- **Dùng `atomic_flag::wait`/`notify_one` làm khóa mà không biết giá của nó.** Với libstdc++ 11, `notify_one` đánh thức mọi thread chờ trên cùng ô của bảng 16 ô (mục 7.7).
- **Bấm giờ benchmark ở main thread khi thread nhiều hơn CPU.** Main thread có thể bị lấy CPU ngay sau barrier, cho thời gian đo ngắn hơn thật (mục 7.1).

## 13. Tóm tắt nhanh (cheat sheet)

- **Spinlock = khóa chờ bằng cách quay trên CPU**, không bao giờ ngủ, không bao giờ vào kernel. Chỉ lời khi critical section cực ngắn **và** thread giữ khóa chắc chắn đang chạy.
- **C++ không có kiểu spinlock**; tự viết bằng `std::atomic<bool>`/`std::atomic_flag`, `exchange` với `acquire`, `store` với `release`, vòng đọc `relaxed` cộng `__builtin_ia32_pause()`.
- **POSIX**: `pthread_spin_init/lock/trylock/unlock/destroy`, `PTHREAD_PROCESS_PRIVATE`/`SHARED`. Không initializer tĩnh, không thuộc tính, không `timedlock`.
- **glibc 2.35 x86-64**: một `int`, `1` là mở; lock là `lock decl` + vòng `pause`/đọc (TTAS); unlock = init = ghi số `1`; destroy không làm gì; không kiểm tra chủ, không lỗi nào ngoài `EBUSY`.
- **Ba thuật toán**: TAS (`exchange` liên tục, tệ khi đông), TTAS (đọc tới khi thấy mở rồi mới `exchange`, nên dùng), ticket (FIFO, sụp khi thiếu CPU). MCS/qspinlock là bản hàng đợi mà kernel dùng.
- **Số đo trên máy này**: không tranh chấp TAS 5,4 ns so với mutex 12,9 ns (P-core); 2 thread spinlock thắng, trừ ticket lock; từ 4 thread mutex thắng; 44 thread trên 22 CPU: mutex 132 ms, TTAS 385 ms, TAS 2187 ms, ticket hơn 10 giây.
- **`pause` không miễn phí**: ở xung cao, khoảng 37 ns trên P-core, 22 tới 23 ns trên E-core; core chỉ chạy `pause` thì tự hạ xung và con số đo được lên tới gần 300 ns.
- **Kernel**: giữ spinlock là tắt preemption; `PREEMPT_RT` biến `spinlock_t` thành khóa ngủ.
- **MDD**: `SpinLock::lock()` đặt sai ngoặc nên là TAS không `pause`; tệ hơn, nó bị giữ qua tạo thread, duyệt thư mục và `popen`. Thay bằng `std::mutex` và đưa việc chậm ra khỏi khóa.
- **Chờ sự kiện**: `atomic_flag::wait`/`notify` (C++20) hoặc condition variable, không quay.

Một câu tóm gọn:

> Spinlock đổi CPU lấy độ trễ, và chỉ là món hời khi thread giữ khóa chắc chắn đang chạy; trong user space trên Linux, điều đó gần như không bao giờ được bảo đảm, nên mặc định là `std::mutex`.

## 14. Nguồn tham khảo

- Linux man-pages: [`pthread_spin_init(3)`](https://man7.org/linux/man-pages/man3/pthread_spin_init.3.html), [`pthread_spin_lock(3)`](https://man7.org/linux/man-pages/man3/pthread_spin_lock.3.html): API, và phần NOTES về `SCHED_OTHER`; [`sched(7)`](https://man7.org/linux/man-pages/man7/sched.7.html): `SCHED_FIFO` chạy tới khi nào; [`futex(2)`](https://man7.org/linux/man-pages/man2/futex.2.html).
- POSIX: [`pthread_spin_lock`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_spin_lock.html), [`pthread_spin_init`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_spin_init.html), [`pthread_spin_unlock`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_spin_unlock.html): undefined behavior và các mã lỗi được khuyến nghị.
- glibc 2.35: [`sysdeps/x86_64/nptl/pthread_spin_lock.S`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/sysdeps/x86_64/nptl/pthread_spin_lock.S), [`pthread_spin_trylock.S`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/sysdeps/x86_64/nptl/pthread_spin_trylock.S), [`pthread_spin_unlock.S`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/sysdeps/x86_64/nptl/pthread_spin_unlock.S), bản generic [`nptl/pthread_spin_lock.c`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/nptl/pthread_spin_lock.c) và [`nptl/pthread_spin_init.c`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/nptl/pthread_spin_init.c); [`sysdeps/nptl/lowlevellock.h`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/sysdeps/nptl/lowlevellock.h) và [`sysdeps/unix/sysv/linux/x86/elision-conf.c`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/sysdeps/unix/sysv/linux/x86/elision-conf.c): `try_lock` của mutex thường và lock elision.
- libstdc++ (GCC 11.4): [`include/bits/atomic_wait.h`](https://raw.githubusercontent.com/gcc-mirror/gcc/releases/gcc-11.4.0/libstdc%2B%2B-v3/include/bits/atomic_wait.h): 16 vòng quay rồi futex, bảng 16 ô dùng chung.
- cppreference: [`std::atomic_flag`](https://en.cppreference.com/w/cpp/atomic/atomic_flag), [`std::atomic_flag::wait`](https://en.cppreference.com/w/cpp/atomic/atomic_flag/wait), [*BasicLockable*](https://en.cppreference.com/w/cpp/named_req/BasicLockable).
- Linux 6.8: [`include/linux/spinlock_api_smp.h`](https://raw.githubusercontent.com/torvalds/linux/v6.8/include/linux/spinlock_api_smp.h), [`kernel/locking/qspinlock.c`](https://raw.githubusercontent.com/torvalds/linux/v6.8/kernel/locking/qspinlock.c), [`kernel/sched/fair.c`](https://raw.githubusercontent.com/torvalds/linux/v6.8/kernel/sched/fair.c), [`kernel/sched/core.c`](https://raw.githubusercontent.com/torvalds/linux/v6.8/kernel/sched/core.c), [Lock types and their rules](https://docs.kernel.org/locking/locktypes.html); queued spinlock ở mục 11: [`kernel/locking/qspinlock.c`, dòng 32-67](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/qspinlock.c#L32-L67), [`include/asm-generic/qspinlock.h`, dòng 102-116](https://github.com/torvalds/linux/blob/v6.8/include/asm-generic/qspinlock.h#L102-L116).
- LWN: [*Ticket spinlocks*](https://lwn.net/Articles/267968/) (2008), [*MCS locks and qspinlocks*](https://lwn.net/Articles/590243/) (2014); Kernel Newbies: [Linux 2.6.25](https://kernelnewbies.org/Linux_2_6_25) (FIFO ticket spinlock trên x86), [Linux 4.2](https://kernelnewbies.org/Linux_4.2) (queued spinlock thành mặc định).
- John M. Mellor-Crummey, Michael L. Scott: [*Algorithms for Scalable Synchronization on Shared-Memory Multiprocessors*](https://www.cs.rochester.edu/u/scott/papers/1991_TOCS_synch.pdf) (ACM TOCS, 1991): MCS lock.
- Intel SDM, bản HTML: [`PAUSE`](https://www.felixcloutier.com/x86/pause), [`XCHG`](https://www.felixcloutier.com/x86/xchg), [`CMPXCHG`](https://www.felixcloutier.com/x86/cmpxchg).
- Peter Sewell và cộng sự: [*C/C++11 mappings to processors*](https://www.cl.cam.ac.uk/~pes20/cpp/cpp0xmappings.html): store release trên x86 là một `MOV`.
- Erik Rigtorp: [*Correctly implementing a spinlock in C++*](https://rigtorp.se/spinlock/): TAS, TTAS, `pause`, và bản gốc của `try_lock` mà MDD dùng.
- Linus Torvalds trên Real World Technologies (2020-01-04): [bài về spinlock trong user space](https://www.realworldtech.com/forum/?threadid=189711&curpostid=189723).
- PostgreSQL 16.2 (tag `REL_16_2`), mục 11.1: [`src/include/storage/s_lock.h`, dòng 205-250](https://github.com/postgres/postgres/blob/REL_16_2/src/include/storage/s_lock.h#L205-L250), [`src/backend/storage/lmgr/s_lock.c`, dòng 122-199](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/storage/lmgr/s_lock.c#L122-L199), [`src/backend/storage/lmgr/README`, dòng 8-18](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/storage/lmgr/README#L8-L18): `TAS`, `TAS_SPIN`, phần chờ có ngủ và luật dùng spinlock.
- Folly (tag `v2026.10.05.00`), mục 11.2: [`folly/synchronization/MicroSpinLock.h`, dòng 17-31](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/synchronization/MicroSpinLock.h#L17-L31), [`folly/synchronization/MicroSpinLock.h`, dòng 77-87](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/synchronization/MicroSpinLock.h#L77-L87), [`folly/synchronization/detail/Sleeper.h`, dòng 35-72](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/synchronization/detail/Sleeper.h#L35-L72).
- Boost.Interprocess 1.92.0 (tag `boost-1.92.0`), mục 11: [`sync/spin/mutex.hpp`, dòng 98-109](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/spin/mutex.hpp#L98-L109), [`sync/spin/wait.hpp`, dòng 120-150](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/spin/wait.hpp#L120-L150), [`sync/detail/common_algorithms.hpp`, dòng 59-90](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/detail/common_algorithms.hpp#L59-L90); nơi chọn spinlock cho `interprocess_mutex`: [`detail/workaround.hpp`, dòng 28-84](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/detail/workaround.hpp#L28-L84), [`sync/interprocess_mutex.hpp`, dòng 35-54](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/interprocess_mutex.hpp#L35-L54).
- Chromium 155.0.8059.39, mục 11: [`allocator_shim_default_dispatch_to_partition_alloc.cc`, dòng 57-68](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/shim/allocator_shim_default_dispatch_to_partition_alloc.cc#L57-L68), [`components/viz/service/debugger/viz_debugger.cc`, dòng 377-398](https://github.com/chromium/chromium/blob/155.0.8059.39/components/viz/service/debugger/viz_debugger.cc#L377-L398), [`components/viz/service/debugger/rwlock.cc`, dòng 11-42](https://github.com/chromium/chromium/blob/155.0.8059.39/components/viz/service/debugger/rwlock.cc#L11-L42).
