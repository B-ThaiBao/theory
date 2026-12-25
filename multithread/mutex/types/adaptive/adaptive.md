# Mutex thích nghi (adaptive mutex)

> Note này đọc sau [mutex.md](../../mutex.md): ở đó là mutex bảo đảm gì, futex bên dưới và cái giá của tranh chấp; ở đây là loại mutex riêng của glibc: gặp khóa đang bị giữ thì quay trên CPU một lúc rồi mới ngủ trong kernel. Điều đáng ngạc nhiên nhất: trên máy 22 CPU này, khi 16 thread tranh nhau một critical section chỉ có một phép cộng, mutex thích nghi chậm hơn mutex thường 1.3 đến 1.8 lần tùy lần đo, dù số thread còn ít hơn số CPU; hạ trần số vòng quay về 0 bằng `GLIBC_TUNABLES` là phần lớn khoảng chênh đó biến mất (mục 6.4).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), 22 CPU. Chương trình đo nằm trong [`code/`](code/).

## 1. Ý chính cần nắm

**Mutex thích nghi** (adaptive mutex) là kiểu mutex riêng của glibc, `PTHREAD_MUTEX_ADAPTIVE_NP`: khi lock gặp khóa đang bị giữ, thread không ngủ ngay mà quay (spin) tối đa một số vòng, mỗi vòng một lệnh `pause` và một lần đọc khóa; hết số vòng mà vẫn chưa lấy được khóa thì mới ngủ trong kernel như mutex thường.

> Mutex thích nghi đặt cược rằng chủ khóa sắp nhả. Nó đổi một lần ngủ và một lần đánh thức trong kernel lấy vài micro giây quay trên CPU. Cược đúng khi critical section ngắn, ít thread cùng chờ và chủ khóa đang chạy trên CPU khác; cược sai thì CPU bị đốt mà thread vẫn phải ngủ.

Ba điều quan trọng nhất:

- **Là gì**: kiểu mutex số 3 của glibc, đặt bằng `pthread_mutexattr_settype()` hoặc initializer tĩnh `PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP`. Ngữ nghĩa giống hệt mutex thường (khóa lại thì treo, thread khác unlock hộ thì trả `0`), chỉ cách chờ là khác. POSIX không có kiểu này, thư viện chuẩn C++ cũng không (mục 3, mục 4).
- **Để làm gì**: tránh system call `futex` và chuyển ngữ cảnh khi khóa chỉ bị giữ rất ngắn. Đo ở mục 6.2: 8 thread tranh nhau, số lần ngủ trong kernel giảm từ hơn 30 nghìn xuống dưới 1 nghìn, sys CPU từ 199-298 ms xuống 0-11 ms.
- **Vì sao phải đo trước khi dùng**: glibc không biết chủ khóa có đang chạy hay không; nó chỉ đoán số vòng quay từ lịch sử của chính mutex đó (trung bình trượt `__spins`, trần mặc định 100 vòng mà comment trong glibc gọi là *"completely arbitrary"*, mục 5). Nhiều thread cùng quay thì chậm hơn mutex thường (mục 6.4); nhiều thread hơn CPU thì quay chỉ đốt CPU (mục 6.5).

## 2. Định nghĩa

Thuật ngữ dùng trong note này:

| Tiếng Việt | Tiếng Anh | Nghĩa |
|---|---|---|
| mutex thích nghi | **adaptive mutex** | mutex quay một lúc trước khi ngủ; trên glibc là kiểu `PTHREAD_MUTEX_ADAPTIVE_NP` |
| mutex thường | **normal mutex** | kiểu `PTHREAD_MUTEX_NORMAL` của POSIX; `std::mutex` trên Linux là loại này |
| kiểu mutex | **mutex type** | giá trị trong `__kind` quyết định lock và unlock xử lý ra sao: 0 thường, 1 đệ quy, 2 kiểm lỗi, 3 thích nghi |
| đệ quy | **recursive** | kiểu mutex mà chủ khóa lock thêm được nhiều lần |
| kiểm lỗi | **error checking** | kiểu mutex trả mã lỗi khi bị dùng sai |
| hằng | **constant** | tên có giá trị cố định lúc compile, ở đây là một giá trị enum |
| trường | **field** | một thành viên của struct, ví dụ `__spins` trong `pthread_mutex_t` |
| cờ | **flag** | bit đánh dấu thêm trong `__kind` |
| quay | **spin** | lặp kiểm tra khóa trên CPU thay vì ngủ |
| vòng quay | **spin iteration** | một lần lặp: lệnh `pause` rồi đọc khóa |
| quay rồi ngủ | **spin-then-park** | quay tối đa một ngân sách, chưa lấy được khóa thì ngủ |
| ngân sách quay | **spin budget** | số vòng tối đa của một lần lock; trong glibc là biến `max_cnt` |
| trung bình trượt | **moving average** | `__spins`: sau mỗi lần quay, dịch về phía số vòng vừa quay một phần tám khoảng cách |
| điểm dừng | **fixed point** | giá trị mà công thức cập nhật không còn làm thay đổi |
| phép chia nguyên | **integer division** | phép `/` của C trên số nguyên, cắt bỏ phần lẻ |
| ngủ | **sleep**, **block** | thread nằm trong kernel, không dùng CPU, chờ được đánh thức |
| đánh thức | **wake up** | kernel cho một thread đang ngủ chạy tiếp |
| chuyển ngữ cảnh | **context switch** | kernel đổi thread đang chạy trên một CPU |
| chuyển ngữ cảnh tự nguyện | **voluntary context switch** | thread tự rời CPU vì phải chờ; trong benchmark ở mục 6 đó là ngủ trong `futex_wait` |
| chuyển ngữ cảnh không tự nguyện | **involuntary context switch** | kernel lấy CPU của một thread đang muốn chạy tiếp |
| tranh chấp | **contention** | thread muốn lấy mutex trong lúc thread khác đang giữ |
| chủ khóa | **owner** | thread đang giữ mutex |
| khóa lại | **relock** | chủ khóa gọi lock thêm lần nữa trên mutex nó đang giữ |
| khóa bão hòa | **saturated lock** | khóa lúc nào cũng có thread chờ, nên nhịp lock/unlock của nó quyết định tốc độ cả chương trình |
| nhiều thread hơn CPU | **oversubscription** | số thread muốn chạy vượt số CPU |
| chủ khóa bị giành CPU | **lock holder preemption** | kernel cho chủ khóa nghỉ trong lúc nó còn giữ khóa |
| bão CAS | **CAS storm** | nhiều thread cùng thấy khóa trống và cùng CAS, chỉ một thread thắng |
| chuyền cache line | **cache line bouncing** | cache line chứa khóa bị chuyển qua lại liên tục giữa các core |
| đọc trước rồi mới CAS | **test and test-and-set** | chỉ thử CAS khi một lần đọc thường thấy khóa trống |
| trạng thái chia sẻ, giữ độc quyền | **shared**, **exclusive** (cache line) | nhiều core cùng giữ bản sao để đọc, hay một core giữ bản duy nhất để ghi |
| lùi theo cấp số nhân | **exponential backoff** | mỗi lần thử hỏng thì chờ gấp đôi lần trước |
| nhiễu ngẫu nhiên | **jitter** | phần ngẫu nhiên cộng thêm vào thời gian chờ để các thread không thử lại cùng lúc |
| lệnh nguyên tử | **atomic instruction** | lệnh đọc-sửa-ghi mà CPU khác không chen vào giữa được, như `lock cmpxchg` |
| mã máy | **machine code** | lệnh x86-64 thật trong `libc.so.6`, đọc bằng `objdump -d` |
| tham số tinh chỉnh | **tunable** | biến cấu hình của glibc, đặt qua biến môi trường `GLIBC_TUNABLES` |
| không portable | **nonportable** | ý nghĩa của hậu tố `_NP`: phần mở rộng của glibc, không có trong POSIX |
| initializer tĩnh | **static initializer** | macro khởi tạo mutex ngay lúc compile |
| thuộc tính mutex | **mutex attributes** | `pthread_mutexattr_t`: kiểu, robust, process-shared, protocol |
| lõi hiệu năng | **P-core** | lõi lớn, xung nhịp cao của CPU Intel lai |
| lõi tiết kiệm | **E-core** | lõi nhỏ hơn, xung nhịp thấp hơn của cùng CPU |
| luồng phần cứng | **hardware thread** (SMT) | một core chạy hai thread cùng lúc, Linux thấy thành hai CPU |
| xung nhịp | **clock frequency** | số chu kỳ mỗi giây của một core |
| chu kỳ | **cycle** | một nhịp xung của core; độ trễ của một lệnh thường tính bằng số chu kỳ |
| ghim vào CPU | **CPU pinning** | buộc thread chỉ chạy trên CPU đã chọn, ở đây bằng `sched_setaffinity()` |
| lượt chạy | **time slice** | khoảng thời gian kernel cho một thread chạy liền trước khi xét chuyển sang thread khác |
| trung vị | **median** | giá trị đứng giữa khi xếp các lần đo theo thứ tự |
| ca thực tế | **real-world case** | code thật trong một dự án đang được dùng, trích ở mục 9 |
| bản phát hành | **release** | phiên bản dự án đưa tới người dùng; tag phát hành là tag git đánh dấu đúng phiên bản đó |
| mutex toàn cục | **global mutex** | mutex là biến toàn cục, cả chương trình dùng chung |
| bộ cấp phát bộ nhớ | **memory allocator** | phần cấp phát và giải phóng bộ nhớ, như `malloc` |
| đường nhanh, đường chậm | **fast path**, **slow path** | nhánh chạy khi lấy được khóa ngay, và nhánh chạy khi phải chờ |
| máy một CPU, máy nhiều CPU | **uniprocessor**, **multiprocessor** | máy chỉ có một CPU, hay có nhiều CPU chạy thread song song |
| nhường CPU | **yield** | thread tự trả CPU để kernel cho thread khác chạy, như `sched_yield()` |
| bản build không có GIL | **free-threaded build** | CPython build với `--disable-gil`: không có GIL (global interpreter lock), nhiều thread chạy code Python song song |
| chen ngang | **barging** | thread vừa tới lấy khóa trước thread đã chờ sẵn |
| chết đói | **starvation** | thread chờ mãi không tới lượt |
| đường lui | **fallback** | cách làm thay thế khi nền tảng không có thứ cần dùng |
| thăm dò | **polling** | định kỳ tự thức dậy kiểm tra lại, thay vì được đánh thức |

Khi lock gặp mutex đang bị giữ, thread có hai cách chờ:

| Cách chờ | Làm gì | Tốn gì |
|---|---|---|
| Ngủ | Gọi `futex(FUTEX_WAIT)`, kernel đưa thread ra khỏi CPU; unlock gọi `futex(FUTEX_WAKE)` để đưa nó trở lại | Không tốn CPU trong lúc chờ, nhưng mỗi lần là system call, chuyển ngữ cảnh, và sau khi được đánh thức còn phải chờ kernel cho chạy lại |
| Quay | Lặp đọc khóa trên CPU tới khi thấy nó trống | Không vào kernel, thấy khóa trống gần như ngay khi nó được nhả; nhưng đốt CPU suốt thời gian chờ |

Mutex thường của glibc không quay: CAS hỏng là đi thẳng vào `__lll_lock_wait` để ngủ (mục 3 của [mutex.md](../../mutex.md)). Spinlock chỉ quay ([spinlock.md](../spinlock/spinlock.md)). Mutex thích nghi đi giữa: **quay rồi ngủ**.

Quay bao lâu thì hợp lý? Gọi $c$ là cái giá của một lần ngủ cộng một lần đánh thức, $t$ là thời gian khóa còn bị giữ. Biết trước $t$ thì cách tốt nhất tốn $\min(t, c)$: quay nếu $t < c$, ngủ ngay nếu không. Không biết $t$, chiến lược "quay tối đa $c$ rồi ngủ" tốn:

$$
\text{cost}(t) =
\begin{cases}
t & \text{if } t \le c \\
c + c = 2c & \text{if } t > c
\end{cases}
\qquad
\frac{\text{cost}(t)}{\min(t, c)} \le 2
$$

Quay đúng bằng cái giá của một lần ngủ thì không bao giờ tốn quá hai lần cách tốt nhất. Ngân sách nhỏ hơn $c$ thì tệ khi khóa được nhả ngay sau lúc bỏ cuộc; lớn hơn $c$ thì tệ khi chủ khóa giữ lâu. Ở cả hai phía, tỉ lệ xấu nhất đều vượt 2. Đó là cơ sở lý thuyết cho việc giới hạn thời gian quay ở quanh cái giá của một lần ngủ; mục 5.5 đo xem trần 100 vòng của glibc dài bao nhiêu trên máy này.

Kernel Solaris cũng gọi mutex mặc định của nó là adaptive, nhưng theo nghĩa khác. Comment *Big Theory Statement* trong `mutex.c` của illumos, bản mã nguồn mở kế thừa Solaris, viết: *"Adaptive mutexes (the default type) spin if the owner is running on another CPU and block otherwise."* Kernel Linux làm giống vậy với mutex của chính nó: `mutex_spin_on_owner()` trong `kernel/locking/mutex.c` (v6.8, dòng 352) quay bằng `cpu_relax()` chừng nào chủ khóa còn chạy trên CPU, và dừng ngay khi `owner_on_cpu()` trả false. Cả hai đều chạy trong kernel nên biết chủ khóa có đang chạy hay không.

glibc ở user space không có thông tin đó. Nó thay câu hỏi "chủ khóa có đang chạy không" bằng một con số: quay tối đa `max_cnt` vòng, với `max_cnt` tính từ số vòng mà các lần lock trước của cùng mutex đã phải quay (mục 5.1). "Thích nghi" của glibc là thích nghi theo lịch sử, không theo trạng thái của chủ khóa.

## 3. API

### 3.1. C++

Thư viện chuẩn C++ không có mutex thích nghi, và `std::mutex` không có cách nào đặt kiểu: libstdc++ 11 khởi tạo nó bằng `__GTHREAD_MUTEX_INIT` (`/usr/include/c++/11/bits/std_mutex.h` dòng 63), mà macro này là `PTHREAD_MUTEX_INITIALIZER` (`/usr/include/x86_64-linux-gnu/c++/11/bits/gthr-posix.h` dòng 59). Cả cây header libstdc++ trên máy không có chữ `ADAPTIVE` nào:

```bash
grep -rl ADAPTIVE /usr/include/c++/11/ /usr/include/x86_64-linux-gnu/c++/11/ | wc -l
# -> 0
```

Muốn dùng trong C++ thì tự bọc `pthread_mutex_t`. Lớp bọc chỉ cần ba hàm `lock()`, `try_lock()`, `unlock()` (yêu cầu *Lockable* của chuẩn) là dùng được với `std::lock_guard`, `std::unique_lock` và `std::scoped_lock`:

```cpp
#include <pthread.h>

#include <system_error>

class AdaptiveMutex {
public:
    AdaptiveMutex() = default;
    AdaptiveMutex(const AdaptiveMutex&) = delete;
    AdaptiveMutex& operator=(const AdaptiveMutex&) = delete;
    ~AdaptiveMutex() { pthread_mutex_destroy(&mutex_); }

    void lock() {
        const int rc = pthread_mutex_lock(&mutex_);
        if (rc != 0)
            throw std::system_error(rc, std::generic_category(), "pthread_mutex_lock");
    }
    bool try_lock() { return pthread_mutex_trylock(&mutex_) == 0; }
    void unlock() { pthread_mutex_unlock(&mutex_); }
    pthread_mutex_t* native_handle() { return &mutex_; }

private:
    pthread_mutex_t mutex_ = PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP;
};
```

Chương trình đầy đủ trong [`code/adaptive_lock.cpp`](code/adaptive_lock.cpp) dùng lớp này với `std::lock_guard` (8 thread, mỗi thread tăng biến chung 100000 lần), với `std::scoped_lock` trên hai mutex, và với `std::condition_variable_any`:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/adaptive_lock.cpp -o /tmp/adaptive_lock && /tmp/adaptive_lock
# -> lock_guard:  counter = 800000
# -> scoped_lock: both mutexes locked
# -> condition_variable_any: consumer woke up
```

`std::condition_variable` thì không nhận nó: mọi hàm chờ của lớp này (`wait`, `wait_for`, `wait_until`) đều nhận `unique_lock<mutex>&`, ví dụ `wait(unique_lock<mutex>& __lock)` ở dòng 96 của `/usr/include/c++/11/condition_variable`. Muốn chờ điều kiện trên mutex thích nghi thì dùng `std::condition_variable_any`, hoặc gọi thẳng `pthread_cond_wait()` với `native_handle()`.

### 3.2. POSIX

POSIX không có kiểu thích nghi, chỉ có cách đặt kiểu.

POSIX định nghĩa bốn kiểu mutex: `PTHREAD_MUTEX_NORMAL`, `PTHREAD_MUTEX_ERRORCHECK`, `PTHREAD_MUTEX_RECURSIVE` và `PTHREAD_MUTEX_DEFAULT`. Kiểu thích nghi không nằm trong số đó. Thứ POSIX cho là hàm `pthread_mutexattr_settype()`, và bản cài đặt của glibc nhận thêm giá trị riêng của nó:

| Bước | Hàm | Với kiểu thích nghi trên glibc 2.35 |
|---:|---|---|
| 1 | `pthread_mutexattr_init(&attr)` | Kiểu mặc định là `PTHREAD_MUTEX_NORMAL` (`pthread_mutexattr_init.c` dòng 35) |
| 2 | `pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ADAPTIVE_NP)` | Trả `0`; chỉ trả `EINVAL` khi `kind < PTHREAD_MUTEX_NORMAL \|\| kind > PTHREAD_MUTEX_ADAPTIVE_NP` (`pthread_mutexattr_settype.c` dòng 27) |
| 3 | `pthread_mutex_init(&mutex, &attr)` | `__kind = 3` trong mutex (đo ở mục 4.1) |
| 4 | `pthread_mutexattr_destroy(&attr)` | Hủy được ngay sau `init` |

Kiểu là **một** giá trị: không có mutex vừa thích nghi vừa đệ quy, hay vừa thích nghi vừa kiểm lỗi. Các thuộc tính mutex khác (robust, process-shared, protocol) thì đặt kèm được, nhưng chỉ process-shared còn giữ vòng quay (mục 4.2).

### 3.3. glibc

| Tên | Giá trị | Có khi nào | Dùng để |
|---|---|---|---|
| `PTHREAD_MUTEX_ADAPTIVE_NP` | `3` | Luôn có: enum ở `/usr/include/pthread.h` dòng 47-64, tên này ở dòng 52, không nằm trong `#ifdef` nào | Truyền cho `pthread_mutexattr_settype()` |
| `PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP` | `__kind = 3`, các trường khác bằng 0 (`bits/struct_mutex.h` dòng 56-57) | Chỉ khi có `__USE_GNU`, tức `_GNU_SOURCE` (`#ifdef` ở dòng 92, macro ở dòng 97-98) | Initializer tĩnh: mutex sẵn sàng ngay lúc compile, không cần gọi hàm |
| `glibc.pthread.mutex_spin_count` | `100` | Tham số tinh chỉnh (tunable), có từ glibc 2.29 | Trần số vòng quay của mọi mutex thích nghi trong process, từ 0 tới 32767 (mục 5.3) |

Hậu tố `_NP` nghĩa là không portable (*nonportable*): code dùng các tên này không build được với thư viện C khác như musl hay Apple libpthread (mục 7). g++ luôn định nghĩa `_GNU_SOURCE`, nên trong C++ cả hai tên đều dùng được. Trong C thì khác: `gcc` mặc định (`-std=gnu17`) có `__USE_XOPEN2K8` nhưng không có `__USE_GNU`, nên hằng thì dùng được mà initializer thì không. Lưu thành `adaptive_init.c`:

```c
#include <pthread.h>

static pthread_mutex_t staticLock = PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP;

static int InitAdaptive(pthread_mutex_t* mutex) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    int code = pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ADAPTIVE_NP);
    if (code == 0) {
        code = pthread_mutex_init(mutex, &attr);
    }
    pthread_mutexattr_destroy(&attr);
    return code;
}

int main(void) {
    pthread_mutex_t dynamicLock;
    return InitAdaptive(&dynamicLock) + pthread_mutex_lock(&staticLock);
}
```

```bash
g++ -dM -E -x c++ /dev/null | grep _GNU_SOURCE
# -> #define _GNU_SOURCE 1
gcc -dM -E -x c /dev/null | grep -c _GNU_SOURCE
# -> 0
LC_ALL=C gcc -c adaptive_init.c -o /tmp/adaptive_init.o 2>&1 | grep error
# -> adaptive_init.c:3:37: error: 'PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP' undeclared here (not in a function); did you mean 'PTHREAD_MUTEX_INITIALIZER'?
gcc -D_GNU_SOURCE -Wall -Wextra -c adaptive_init.c -o /tmp/adaptive_init.o && echo OK
# -> OK
```

Chỉ có một lỗi, ở dòng 3 (initializer); dòng 8 dùng `PTHREAD_MUTEX_ADAPTIVE_NP` vẫn compile được. Trong code C thật, đặt `#define _GNU_SOURCE` ở dòng đầu file, trước mọi `#include`.

## 4. Ngữ nghĩa chính xác

### 4.1. Bảng ngữ nghĩa

[`code/adaptive_semantics.cpp`](code/adaptive_semantics.cpp) chạy từng tình huống trên một mutex mới, lần lượt với kiểu thường, thích nghi và kiểm lỗi, rồi in mã trả về. Hai dòng `__spins` đọc trường riêng của glibc sau một lần lock (hoặc `timedlock`) phải chờ: main giữ khóa 20 ms trong lúc một thread khác chờ. Chế độ `selflock` khóa lại một mutex từ chính chủ khóa:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/adaptive_semantics.cpp -o /tmp/adaptive_semantics
/tmp/adaptive_semantics
# -> check                       normal     adaptive   errorcheck
# -> gettype                     0          3          2
# -> __kind after init           512        3          2
# -> trylock while held          EBUSY      EBUSY      EBUSY
# -> owner relocks (timedlock)   ETIMEDOUT  ETIMEDOUT  EDEADLK
# -> unlock by other thread      0          0          EPERM
# -> unlock when unlocked        0          0          EPERM
# -> destroy while locked        EBUSY      EBUSY      EBUSY
# -> __spins after lock          0          1          0
# -> __spins after timedlock     0          1          0
# -> robust+adaptive   __kind = 147, __spins after lock = 0
# -> inherit+adaptive  __kind =  35, __spins after lock = 0
# -> pshared+adaptive  __kind = 131, __spins after lock = 1
timeout 2 /tmp/adaptive_semantics selflock normal; echo "exit status: $?"
# -> normal: first lock = 0, locking again from the same thread
# -> exit status: 124
timeout 2 /tmp/adaptive_semantics selflock adaptive; echo "exit status: $?"
# -> adaptive: first lock = 0, locking again from the same thread
# -> exit status: 124
timeout 2 /tmp/adaptive_semantics selflock errorcheck; echo "exit status: $?"
# -> errorcheck: first lock = 0, locking again from the same thread
# -> errorcheck: second lock = EDEADLK
# -> exit status: 0
```

Chạy thêm hai lần, output giống hệt. Gom lại:

| Tình huống | Thường | Thích nghi | Kiểm lỗi |
|---|---|---|---|
| Kiểu đọc lại bằng `pthread_mutexattr_gettype()` | `0` | `3` | `2` |
| `__kind` trong mutex sau `init` | `512` | `3` | `2` |
| Chủ khóa gọi `lock` lần nữa | Treo, `timeout` trả `124` | Treo, `timeout` trả `124` | `EDEADLK` |
| Chủ khóa gọi `timedlock`, hạn 100 ms | `ETIMEDOUT` | `ETIMEDOUT` | `EDEADLK` |
| Thread khác gọi `trylock` khi khóa đang bị giữ | `EBUSY` | `EBUSY` | `EBUSY` |
| Thread khác gọi `unlock` | `0`, khóa mở thật | `0`, khóa mở thật | `EPERM` |
| Unlock một mutex đang mở | `0` | `0` | `EPERM` |
| `destroy` khi đang khóa | `EBUSY` | `EBUSY` | `EBUSY` |
| `__spins` sau một lần `lock` phải chờ | `0` | `1` | `0` |
| `__spins` sau một lần `timedlock` phải chờ | `0` | `1` | `0` |

Đọc bảng:

- **Về lỗi, cột thích nghi trùng hẳn cột thường.** Source glibc 2.35 cho thấy vì sao: unlock của kiểu thích nghi nhảy thẳng vào nhánh của mutex thường (`goto normal`, `pthread_mutex_unlock.c` dòng 92-94), không so `__owner` với ai; `trylock` dùng chung nhánh với kiểu thường và kiểm lỗi, chỉ một lần `lll_trylock` (`pthread_mutex_trylock.c` dòng 69-81); lock không so `__owner` với thread đang gọi.
- **`__kind` là đúng `3`.** Mutex thường đặt bằng `settype` có `__kind = 512` vì glibc cộng cờ cấm lock elision cho kiểu NORMAL; kiểu thích nghi không có cờ đó.
- **`__spins = 1` sau một lần chờ.** Lần đầu, ngân sách là $\min(100, 2 \cdot 0 + 10) = 10$ vòng; thread chờ quay hết 10 vòng rồi ngủ, bộ đếm dừng ở 11, và $\mathrm{trunc}(11 / 8) = 1$ (công thức ở mục 5.1).
- **`timedlock` cũng quay**, `trylock` thì không. Manual glibc ghi tunable ở mục 5.3 *"affects both `pthread_mutex_lock` and `pthread_mutex_timedlock`"*.

### 4.2. Đặt kèm thuộc tính khác

Ba dòng cuối của output trên đặt kiểu thích nghi kèm robust, kèm `PTHREAD_PRIO_INHERIT`, và kèm `PTHREAD_PROCESS_SHARED`. glibc nhận cả ba: chương trình kiểm mã trả về của mọi hàm đặt thuộc tính và của `pthread_mutex_init()`, lỗi thì in ra stderr, và không hàm nào báo lỗi. Nhưng chỉ một tổ hợp còn quay:

| Thuộc tính | `__kind` | Gồm | Đường lock | Quay? |
|---|---:|---|---|:---:|
| Chỉ thích nghi | 3 | kiểu 3 | Nhánh thích nghi | Có |
| + process-shared | 131 | 3 + 128 (`PTHREAD_MUTEX_PSHARED_BIT`) | Nhánh thích nghi: `PTHREAD_MUTEX_TYPE_ELISION` chỉ giữ các bit `127 \| 256` của `__kind`, bit 128 bị bỏ | Có |
| + robust | 147 | 3 + 16 + 128: glibc bật luôn bit process-shared cho mutex robust (`pthread_mutex_init.c` dòng 132-136) | `__pthread_mutex_lock_full` | Không |
| + priority inheritance | 35 | 3 + 32 | `__pthread_mutex_lock_full` | Không |

`pthread_mutex_lock()` kiểm tra trước tiên: còn bit nào ngoài kiểu (`3`) và hai cờ elision không, nếu còn thì giao cho `__pthread_mutex_lock_full` (`pthread_mutex_lock.c` dòng 84-86). Hàm đó xử lý `PTHREAD_MUTEX_ROBUST_ADAPTIVE_NP` chung với robust thường (dòng 188-191) và các kiểu PI, PP tương tự, không có vòng quay nào. Nghĩa là với robust hay priority inheritance, chữ "thích nghi" trong `__kind` không còn tác dụng gì.

## 5. Cài đặt trên Linux

### 5.1. Vòng quay trong glibc 2.35

Toàn bộ phần thích nghi là 24 dòng trong `nptl/pthread_mutex_lock.c` (dòng 133-156):

```mermaid
flowchart TD
    A["pthread_mutex_lock()<br/>__kind = 3"] --> B{"CAS __lock từ 0 lên 1"}
    B -- "được" --> Z["Ghi __owner, tăng __nusers<br/>trả 0"]
    B -- "hỏng" --> C["max_cnt = min(spin_count, 2 x __spins + 10)<br/>cnt = 0"]
    C --> D{"cnt đã tới max_cnt?<br/>so xong thì cnt tăng 1"}
    D -- "chưa" --> E["pause"]
    E --> F{"Đọc thường: __lock bằng 0?"}
    F -- "không" --> D
    F -- "có" --> G{"CAS __lock từ 0 lên 1"}
    G -- "hỏng" --> D
    G -- "được" --> U["__spins += (cnt - __spins) / 8"]
    D -- "rồi" --> H["Đường của mutex thường:<br/>CAS, hỏng thì đặt 2 và futex_wait"]
    H --> U
    U --> Z
```

| Dòng | Code | Nghĩa |
|---:|---|---|
| 136 | `if (LLL_MUTEX_TRYLOCK (mutex) != 0)` | Một lần CAS `__lock` từ 0 lên 1; được thì xong, không quay |
| 139-140 | `max_cnt = MIN (max_adaptive_count (), mutex->__data.__spins * 2 + 10)` | Ngân sách quay của lần này |
| 143-147 | `if (cnt++ >= max_cnt) { LLL_MUTEX_LOCK (mutex); break; }` | Hết ngân sách: đi đường của mutex thường, tức CAS rồi `__lll_lock_wait` (đặt `__lock = 2`, `futex_wait`) |
| 148 | `atomic_spin_nop ();` | Trên x86 là `__asm ("pause")` (`sysdeps/x86/atomic-machine.h` dòng 541) |
| 150-151 | `while (LLL_MUTEX_READ_LOCK (mutex) != 0 \|\| LLL_MUTEX_TRYLOCK (mutex) != 0);` | Đọc thường trước; chỉ khi thấy `0` mới CAS |
| 153 | `mutex->__data.__spins += (cnt - mutex->__data.__spins) / 8;` | Cập nhật trung bình trượt |

Viết thành công thức, với `spin_count` là tunable ở mục 5.3:

$$
\begin{aligned}
\text{max\_cnt} &= \min\left(\text{spin\_count},\ 2 \cdot \text{spins} + 10\right) \\
\text{spins} &\leftarrow \text{spins} + \mathrm{trunc}\left(\frac{\text{cnt} - \text{spins}}{8}\right)
\end{aligned}
$$

Ba điều đọc ra từ code:

- **Ngân sách tối thiểu là 10 vòng (trừ khi tunable nhỏ hơn 10), tối đa là tunable.** `__spins` không bao giờ âm, nên $2 \cdot \text{spins} + 10 \ge 10$. Các lần lock gần đây phải quay nhiều thì ngân sách lớn lên: gấp đôi trung bình rồi cộng 10 để chừa chỗ.
- **`__spins` được ghi sau khi đã lấy được khóa**, nên mỗi lúc chỉ có một thread ghi nó; các thread đang quay chỉ đọc nó, không qua lệnh nguyên tử nào. Đây là một ước lượng, sai lệch một chút cũng không hỏng gì.
- **Đọc trước rồi mới CAS** là thay đổi của glibc 2.35. Commit `d672a98a1af1` (H.J. Lu, 11/2021) giải thích: *"The full compare and swap will grab the cache line exclusive and cause excessive cache line bouncing."* Bản đầu đặt phép đọc sai chỗ nên CAS vẫn chạy mỗi vòng; commit `6b8dbbd03ac8` (12/2021) sửa lại thành điều kiện `||` ở dòng 150-151. Kỹ thuật này gọi là test and test-and-set: đọc thường thì cache line được nhiều core cùng giữ ở trạng thái chia sẻ, chỉ CAS mới đòi giữ độc quyền cache line đó.

Không phải hàm nào của mutex thích nghi cũng quay:

| Hàm | Quay? | Mỗi vòng | Source glibc 2.35 |
|---|:---:|---|---|
| `pthread_mutex_lock()` | Có | `pause`, đọc thường, CAS khi thấy `0` | `pthread_mutex_lock.c` dòng 133-156 |
| `pthread_mutex_timedlock()`, `pthread_mutex_clocklock()` | Có | `pause`, rồi CAS ngay, không đọc trước | `pthread_mutex_timedlock.c` dòng 101-122; vòng lặp ở dòng 118 |
| `pthread_cond_wait()`, lúc lấy lại khóa sau khi thức | Có | Như `lock`, nhưng CAS từ 0 lên 2 | `pthread_cond_wait.c` dòng 607 gọi `__pthread_mutex_cond_lock()`, dựng từ chính `pthread_mutex_lock.c` (`pthread_mutex_cond_lock.c`) |
| `pthread_mutex_trylock()` | Không | Một lần CAS | `pthread_mutex_trylock.c` dòng 72-81 |
| `pthread_mutex_unlock()` | Không | Như mutex thường | `pthread_mutex_unlock.c` dòng 92-94 |

Vòng quay đổi tiếp ở glibc 2.36: commit `8162147872491b` (5/2022) thêm lùi theo cấp số nhân có nhiễu ngẫu nhiên. Mỗi vòng chạy một loạt lệnh `pause` thay vì một lệnh; độ dài loạt gấp đôi sau mỗi vòng (cộng một phần ngẫu nhiên) và thôi tăng khi chạm `MAX_BACKOFF` = 16 (`sysdeps/x86_64/nptl/pthread_mutex_backoff.h`). Lý do theo commit: *"once lock owner releases the lock, waiters will see lock available and all try to lock, which may cause an expensive CAS storm"*. Ubuntu 22.04 dùng glibc 2.35 nên không có thay đổi này; mọi số đo trong note là của vòng quay ở bảng trên.

### 5.2. Mã máy trong `libc.so.6`

Muốn chắc bản glibc trên máy (gói `2.35-0ubuntu3.15`) đúng là vòng quay trên, đọc thẳng mã máy trong `libc.so.6` (địa chỉ khác nhau giữa các bản build):

```bash
dpkg -s libc6 | grep '^Version'
# -> Version: 2.35-0ubuntu3.15
nm -D /lib/x86_64-linux-gnu/libc.so.6 | grep -E ' T pthread_mutex_(lock|clocklock)@@'
# -> 0000000000098de0 T pthread_mutex_clocklock@@GLIBC_2.34
# -> 0000000000097eb0 T pthread_mutex_lock@@GLIBC_2.2.5
objdump -d --no-show-raw-insn --start-address=0x980ab --stop-address=0x980c4 /lib/x86_64-linux-gnu/libc.so.6 | grep -E '^ +[0-9a-f]+:' | awk '{$1=$1};1'
# -> 980ab: lea 0x1(%rax),%ebx
# -> 980ae: cmp %edx,%eax
# -> 980b0: jge 98107 <__pthread_mutex_lock@GLIBC_2.2.5+0x257>
# -> 980b2: pause
# -> 980b4: mov (%rdi),%eax
# -> 980b6: test %eax,%eax
# -> 980b8: je 980be <__pthread_mutex_lock@GLIBC_2.2.5+0x20e>
# -> 980ba: mov %ebx,%eax
# -> 980bc: jmp 980ab <__pthread_mutex_lock@GLIBC_2.2.5+0x1fb>
# -> 980be: lock cmpxchg %ecx,(%rdi)
# -> 980c2: jne 980ba <__pthread_mutex_lock@GLIBC_2.2.5+0x20a>
```

Đó là nguyên vòng quay: `cnt++` và so với `max_cnt`, `pause`, đọc thường `__lock` (offset 0), chỉ khi bằng 0 mới `lock cmpxchg`. Các lệnh quanh nó, đọc bằng cùng lệnh `objdump` với các khoảng địa chỉ khác:

| Địa chỉ | Lệnh | Nghĩa | Source |
|---:|---|---|---|
| `98024` | `mov 0x10(%rdi),%edx` | Đọc `__kind` ở offset 16 | `PTHREAD_MUTEX_TYPE (mutex)` |
| `98027` | `and $0x7f,%edx` | Giữ 7 bit thấp, tức `& 127` | `PTHREAD_MUTEX_TYPE` |
| `9802a` | `cmp $0x3,%edx` | Có phải kiểu 3 không | `== PTHREAD_MUTEX_ADAPTIVE_NP` |
| `98038` | `lock cmpxchg %edx,(%rdi)` | CAS đầu tiên; hỏng thì nhảy tới `98090` | `LLL_MUTEX_TRYLOCK` |
| `98090` | `movswl 0x14(%rdi),%eax` | Đọc `__spins` (offset 20, kiểu `short`) | `mutex->__data.__spins` |
| `98094` | `movswl 0x182211(%rip),%edx # 21a2ac <__GI___mutex_aconf>` | Đọc tunable, mỗi lần lock phải quay | `max_adaptive_count ()` |
| `980a0` | `lea 0xa(%rax,%rax,1),%eax` | `2 * __spins + 10` | |
| `980a6` | `cmovle %eax,%edx` | Lấy số nhỏ hơn | `MIN (...)` |
| `980d4` | `idiv %esi` (với `%esi = 8`) | Chia cho 8, cắt phần lẻ | `/ 8` |
| `980d8` | `mov %cx,0x14(%rdi)` | Ghi `__spins` mới | `+=` |
| `98122` | `call 91250 <__GI___lll_lock_wait>` | Hết ngân sách và CAS vẫn hỏng: đi ngủ | `LLL_MUTEX_LOCK` |

Lần CAS đầu ở `98038` là lệnh nguyên tử ngay cả khi process chỉ có một thread: nhánh thích nghi không có tối ưu một thread như mutex thường (mục 3.3 của [mutex.md](../../mutex.md)). Số đo 1 thread ở mục 6.1 không cho thấy chi phí này: process ở đó còn có main thread, nên cờ `multiple_threads` đã bật (`nptl/pthread_create.c` dòng 885, `nptl/allocatestack.c` dòng 296 và 417) và mutex thường ở đó cũng phải `lock cmpxchg`.

`pthread_mutex_timedlock()` và `pthread_mutex_clocklock()` cùng gọi `__pthread_mutex_clocklock_common()` (`pthread_mutex_timedlock.c` dòng 574 và 609). Vòng quay trong hàm đó khác đúng như source của nó: sau `pause` là `lock cmpxchg` luôn, không có lần đọc thường nào:

```bash
objdump -d --no-show-raw-insn --start-address=0x9881e --stop-address=0x98839 /lib/x86_64-linux-gnu/libc.so.6 | grep -E '^ +[0-9a-f]+:' | awk '{$1=$1};1'
# -> 9881e: lea 0x1(%rax),%r15d
# -> 98822: cmp %eax,%edx
# -> 98824: jle 98d86 <__pthread_mutex_clocklock_common+0x9d6>
# -> 9882a: pause
# -> 9882c: mov %esi,%eax
# -> 9882e: lock cmpxchg %ecx,0x0(%rbp)
# -> 98833: jne 98d7e <__pthread_mutex_clocklock_common+0x9ce>
```

### 5.3. Tunable `glibc.pthread.mutex_spin_count`

Dynamic loader in được giá trị hiện hành của mọi tunable:

```bash
/lib64/ld-linux-x86-64.so.2 --list-tunables | grep mutex_spin_count
# -> glibc.pthread.mutex_spin_count: 100 (min: 0, max: 32767)
GLIBC_TUNABLES=glibc.pthread.mutex_spin_count=1000 /lib64/ld-linux-x86-64.so.2 --list-tunables | grep mutex_spin_count
# -> glibc.pthread.mutex_spin_count: 1000 (min: 0, max: 32767)
GLIBC_TUNABLES=glibc.pthread.mutex_spin_count=0 /lib64/ld-linux-x86-64.so.2 --list-tunables | grep mutex_spin_count
# -> glibc.pthread.mutex_spin_count: 0 (min: 0, max: 32767)
GLIBC_TUNABLES=glibc.pthread.mutex_spin_count=40000 /lib64/ld-linux-x86-64.so.2 --list-tunables 2>&1 | grep mutex_spin
# -> glibc.pthread.mutex_spin_count: 100 (min: 0, max: 32767)
GLIBC_TUNABLES=glibc.pthread.mutex_spin_cnt=5 /lib64/ld-linux-x86-64.so.2 --list-tunables 2>&1 | grep mutex_spin
# -> glibc.pthread.mutex_spin_count: 100 (min: 0, max: 32767)
```

Hai lệnh cuối cho thấy giá trị ngoài khoảng 0-32767 và tên gõ sai đều bị bỏ qua **mà không có cảnh báo nào**, kể cả trên stderr: tunable vẫn là 100. Đặt cho một chương trình thì đặt biến môi trường khi chạy nó, ví dụ `GLIBC_TUNABLES=glibc.pthread.mutex_spin_count=1000 ./app`; nhiều tunable thì nối bằng dấu `:`.

Tunable đi vào mutex như sau, theo source glibc 2.35:

| Bước | Ở đâu | Làm gì |
|---:|---|---|
| 1 | `sysdeps/nptl/dl-tunables.list` dòng 20-25 | Khai báo `mutex_spin_count`: `INT_32`, min 0, max 32767, mặc định 100 |
| 2 | `sysdeps/generic/adaptive_spin_count.h` dòng 22 | `#define DEFAULT_ADAPTIVE_COUNT 100` |
| 3 | `nptl/pthread_mutex_conf.c` dòng 37-52 | `__pthread_tunables_init()` chép giá trị vào `__mutex_aconf.spin_count`. Hàm này chạy một lần lúc libc khởi tạo: `__libc_early_init()` gọi `__pthread_early_init()` (`elf/libc_early_init.c` dòng 44), hàm đó gọi nó (`sysdeps/nptl/pthread_early_init.h` dòng 57) |
| 4 | `sysdeps/nptl/pthreadP.h` dòng 51-58 | `max_adaptive_count()` trả `__mutex_aconf.spin_count` |
| 5 | Mã máy `98094` (mục 5.2) | Mỗi lần lock phải quay đọc lại biến đó |

Chính glibc không bênh vực con số 100. Comment ngay trên dòng `#define` viết: *"The choice of 100 spins for the default spin count for an adaptive spin is a completely arbitrary choice that has not been evaluated thoroughly using modern hardware."* Trước khi có tunable, con số đó là hằng `MAX_ADAPTIVE_COUNT` trong `nptl/pthreadP.h` (glibc 2.28, dòng 52); commit thêm tunable (`6310e6be9b7c`, Kemi Wang của Intel, 12/2018, vào glibc 2.29) giữ nguyên 100 *"with the reference to the previous number of times of spinning via trylock"*, và giải thích trần 32767: *"to avoid the overflow of mutex->__data.__spins variable with the possible type of short"*.

Hai giới hạn của tunable:

- **Một giá trị cho cả process.** Mọi mutex thích nghi trong process dùng chung một trần; không có số vòng riêng cho từng mutex.
- **Không phải ABI ổn định.** Manual glibc: *"Tunables are not part of the GNU C Library stable ABI, and they are subject to change or removal across releases."*

### 5.4. Trung bình trượt `__spins`

[`code/spin_budget.cpp`](code/spin_budget.cpp) chạy 40 vòng; mỗi vòng main giữ một mutex thích nghi 2 ms trong lúc một thread khác gọi `pthread_mutex_lock()`. 2 ms dài hơn ngân sách quay rất nhiều, nên lần nào thread chờ cũng quay hết ngân sách rồi ngủ. Chương trình in `__spins` sau mỗi vòng, và đếm số vòng mà thread chờ có chuyển ngữ cảnh tự nguyện bên trong `pthread_mutex_lock()`, tức là đã ngủ thật:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/spin_budget.cpp -o /tmp/spin_budget
/tmp/spin_budget
# -> GLIBC_TUNABLES: (unset)
# -> __spins after rounds  1-20: 1 2 3 4 5 7 9 11 13 16 19 22 26 30 35 40 46 52 58 63
# -> __spins after rounds 21-40: 67 71 74 77 80 82 84 86 87 88 89 90 91 92 93 94 94 94 94 94
# -> rounds that slept in the kernel: 40 of 40
GLIBC_TUNABLES=glibc.pthread.mutex_spin_count=1000 /tmp/spin_budget
# -> GLIBC_TUNABLES: glibc.pthread.mutex_spin_count=1000
# -> __spins after rounds  1-20: 1 2 3 4 5 7 9 11 13 16 19 22 26 30 35 40 46 53 61 70
# -> __spins after rounds 21-40: 80 91 103 117 133 151 171 193 218 246 278 314 354 399 450 507 568 622 669 710
# -> rounds that slept in the kernel: 40 of 40
GLIBC_TUNABLES=glibc.pthread.mutex_spin_count=0 /tmp/spin_budget
# -> GLIBC_TUNABLES: glibc.pthread.mutex_spin_count=0
# -> __spins after rounds  1-20: 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
# -> __spins after rounds 21-40: 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
# -> rounds that slept in the kernel: 40 of 40
```

Output giống hệt qua nhiều lần chạy, vì khi lần nào cũng thất bại thì dãy số chỉ phụ thuộc công thức ở mục 5.1. Lần nào cũng quay đủ ngân sách rồi mới bỏ cuộc, nên $\text{cnt} = \text{max\_cnt} + 1$. Vài vòng đầu với trần 100:

| Vòng | `__spins` trước | `max_cnt` | `cnt` lúc bỏ cuộc | `__spins` sau |
|---:|---:|---:|---:|---:|
| 1 | 0 | 10 | 11 | 1 |
| 2 | 1 | 12 | 13 | 2 |
| 6 | 5 | 20 | 21 | 7 |
| 20 | 58 | 100 | 101 | 63 |
| 36 | 93 | 100 | 101 | 94 |
| 37 | 94 | 100 | 101 | 94 |

Tính lại cả dãy bằng công thức (Python, `int()` cắt phần lẻ về phía 0 như C) ra đúng từng số của cả ba lần chạy. `__spins` dừng ở 94 chứ không phải 100 vì phép chia nguyên: khi ngân sách đã chạm trần $L$, mỗi vòng cộng thêm $\mathrm{trunc}((L + 1 - \text{spins}) / 8)$, và số này bằng 0 ngay khi $\text{spins} \ge L - 6$. Điểm dừng là $L - 6$: 94 với trần 100. Với trần 1000, sau 40 vòng `__spins` mới tới 710 và còn tăng; với trần 0, ngân sách luôn là 0, không quay vòng nào.

> Trung bình trượt chỉ nhớ lần trước đã quay bao nhiêu vòng, không nhớ lần quay đó có được gì không. Ở đây khóa bị giữ 2 ms, cả 40 lần quay đều vô ích (thread vẫn phải ngủ cả 40 vòng), vậy mà `__spins` vẫn tăng sát trần: mutex quay nhiều nhất đúng trong trường hợp quay vô ích nhất. Ngược lại, khi khóa thường được nhả sau khoảng $k$ vòng, `__spins` dần về $k$ và ngân sách là $2k + 10$.

### 5.5. Thời gian một vòng quay

Trần 100 vòng là số vòng, không phải thời gian. Thời gian thì tùy CPU, và máy này là CPU Intel lai:

```bash
lscpu | grep 'Model name'
# -> Model name:                           Intel(R) Core(TM) Ultra 7 165H
cat /sys/devices/cpu_core/cpus /sys/devices/cpu_atom/cpus
# -> 0-11
# -> 12-21
LC_ALL=C lscpu --extended=CPU,CORE,MAXMHZ | awk 'NR==1 || $1==0 || $1==5 || $1==12 || $1==20'
# -> CPU CORE    MAXMHZ
# ->   0    0 4700.0000
# ->   5    0 4700.0000
# ->  12    6 3800.0000
# ->  20   14 2500.0000
```

CPU 0-11 là 6 lõi hiệu năng (P-core), mỗi lõi hai luồng phần cứng (CPU 0 và 5 cùng là core 0); CPU 12-21 là lõi tiết kiệm (E-core), trong đó CPU 20-21 là hai lõi có xung nhịp tối đa chỉ 2.5 GHz. [`code/pause_cost.cpp`](code/pause_cost.cpp) lần lượt ghim vào CPU được chỉ định, rồi đo 10 triệu lần đúng việc của một vòng quay khi khóa vẫn bị giữ: một `pause` và một lần đọc thường:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/pause_cost.cpp -o /tmp/pause_cost && /tmp/pause_cost 0 12 20
# -> cpu  0: one spin = 194.6 ns, 100 spins = 19.46 us
# -> cpu 12: one spin =  57.7 ns, 100 spins =  5.77 us
# -> cpu 20: one spin = 101.7 ns, 100 spins = 10.17 us
```

Sáu lần chạy lúc không có benchmark nào khác trên máy (một lần thứ bảy bị bỏ: process bị dừng giữa chừng, 82 giây đồng hồ cho 4 giây CPU):

| CPU | Loại lõi | Một vòng (ns) | 100 vòng (µs) |
|---:|---|---:|---:|
| 0 | P-core | 118.8-251.2 | 11.9-25.1 |
| 12 | E-core | 44.1-73.1 | 4.4-7.3 |
| 20 | E-core xung thấp | 101.6-105.0 | 10.2-10.5 |

Chạy lại sáu lần vào một ngày khác, cũng chỉ khi máy rảnh: CPU 0 cho 278.9-336.2 ns, CPU 12 cho 69.1-89.4 ns, CPU 20 cho 101.4-101.8 ns. Số đo trên P-core dao động mạnh giữa các lần chạy và giữa các ngày; trong cùng một lần chạy, một vòng trên CPU 0 dài gấp 2 đến 5 lần trên CPU 12. Cùng trần 100, thread chờ trên P-core quay 12-34 µs trước khi chịu ngủ, trên E-core 4-10.5 µs.

So với cái giá của một lần ngủ: ở mục 6.2, 8 thread dùng mutex thường tốn 199-298 ms sys CPU cho 31394-41023 lần ngủ; chia từng lần chạy ra 5.8-7.3 µs CPU trong kernel cho mỗi lần ngủ, đã tính cả lời gọi đánh thức. Lấy con số đó làm $c$ trong phép tính ở mục 2 thì trần 100 vòng xấp xỉ $c$ trên E-core, nhưng gấp khoảng 2 đến 5 lần $c$ trên P-core. Đây chỉ là ước lượng thô: $c$ ở đây chưa tính thời gian thread được đánh thức phải chờ để chạy lại.

Các số trên đo lúc core chỉ chạy mỗi vòng `pause`, nên core tự hạ xung: mục 7.2 của [spinlock.md](../spinlock/spinlock.md) đo CPU 2 chạy một mình chỉ ở 400-500 MHz, một `pause` 282-287 ns, còn khi core được giữ ở 4700 MHz thì chỉ khoảng 37 ns. Khi core đang ở xung cao, như lúc các thread còn đang chạy việc, 100 vòng trên P-core chỉ khoảng 4 µs, trên E-core khoảng 2.3 µs, tức nhỏ hơn $c$ ở cả hai loại core. Con số 12-34 µs chỉ đúng khi core đã hạ xung.

### 5.6. Phía kernel

Kernel không biết mutex nào là thích nghi: vòng quay nằm hết ở user space, và khi đã hết ngân sách thì glibc dùng đúng giao thức futex ba trạng thái của mutex thường (mục 3 của [mutex.md](../../mutex.md)). Đếm các lời gọi futex của `spin_budget`, thay địa chỉ bằng `ADDR`:

```bash
strace -f -e trace=futex /tmp/spin_budget 2>&1 | grep -E 'FUTEX_(WAIT|WAKE)_PRIVATE' | sed -E 's/^\[pid +[0-9]+\] //; s/0x[0-9a-f]+/ADDR/' | sort | uniq -c | sort -rn
# ->      40 futex(ADDR, FUTEX_WAKE_PRIVATE, 1) = 1
# ->      40 futex(ADDR, FUTEX_WAKE_PRIVATE, 1) = 0
# ->      40 futex(ADDR, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
```

- 40 lần `FUTEX_WAIT_PRIVATE` với giá trị 2: thread chờ hết ngân sách, đặt `__lock = 2` rồi ngủ, mỗi vòng một lần.
- 40 lần `FUTEX_WAKE_PRIVATE` đánh thức được 1 thread: main unlock, thấy giá trị cũ là 2.
- 40 lần `FUTEX_WAKE_PRIVATE` không đánh thức ai (`= 0`): thread vừa thức dậy lấy khóa bằng cách đổi `__lock` thành 2, vì nó không biết còn ai chờ hay không; đến lượt nó unlock thì thấy 2 nên lại gọi kernel, dù chẳng còn ai ngủ.

Cả ba đều y hệt mutex thường. Khác với mutex trong kernel (mục 2), không có gì ở đây hỏi kernel xem chủ khóa có đang chạy hay không.

## 6. Kết quả đo

### 6.1. Chương trình đo

[`code/adaptive_bench.cpp`](code/adaptive_bench.cpp) tạo `<threads>` thread, chờ nhau ở một barrier rồi cùng chạy. Mỗi thread lặp `<iterations>` lần: lock một mutex chung, `++counter`, unlock, rồi làm `<outside-work>` vòng tính toán riêng (bộ sinh số LCG, không đụng dữ liệu chung). Critical section chỉ có một phép cộng. Mutex là `PTHREAD_MUTEX_NORMAL` hoặc `PTHREAD_MUTEX_ADAPTIVE_NP` tùy tham số đầu.

Số đo lấy bằng `getrusage(RUSAGE_THREAD)` trong từng worker, trước và sau vòng lặp, rồi cộng lại:

| Cột | Nghĩa |
|---|---|
| `wall` | Từ lúc barrier mở tới khi join xong mọi thread |
| `user`, `sys` | CPU time của các worker ở user space và trong kernel |
| `voluntary` | Số chuyển ngữ cảnh tự nguyện. Trong vòng lặp chỉ có `futex_wait` là có thể làm thread ngủ, nên đây là số lần ngủ trong kernel |
| `involuntary` | Số chuyển ngữ cảnh không tự nguyện: kernel lấy CPU của thread đang muốn chạy |

Cách đếm này không thêm system call nào vào vòng lặp. strace thì đếm được cả lời gọi `futex` không làm thread ngủ, nhưng làm méo chính thứ đang đo (mục 6.3).

Trước hết, 1 thread để biết 1000 vòng tính toán riêng dài bao lâu:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/adaptive_bench.cpp -o /tmp/adaptive_bench
/tmp/adaptive_bench normal 1 100000 1000
# -> normal   threads=1 wall=110 ms user=108 ms sys=0 ms voluntary=0 involuntary=8 counter=100000
/tmp/adaptive_bench adaptive 1 100000 1000
# -> adaptive threads=1 wall=98 ms user=98 ms sys=0 ms voluntary=0 involuntary=3 counter=100000
```

Năm lần chạy cho 96-128 ms với mutex thường và 95-108 ms với mutex thích nghi: khoảng 1 µs cho mỗi vòng, gần như toàn bộ là phần tính toán riêng. Không tranh chấp thì hai loại như nhau.

Mọi số đo ở mục 6 dùng 100000 vòng lặp và 1000 vòng tính toán riêng, mỗi cấu hình chạy 5 lần xen kẽ hai loại mutex. Mỗi lần chạy chỉ bắt đầu sau khi `/proc/stat` cho thấy trong một giây liền không quá 6 task đang chạy, tức không có benchmark nào khác trên máy. Đối chiếu `/proc/stat` trước và sau: với các lần chạy dài từ 0.5 giây trở lên, các process nền dùng trung bình khoảng 1 CPU trong lúc đo, nhiều nhất 2.7 CPU. Bảng ghi khoảng nhỏ nhất - lớn nhất của 5 lần.

### 6.2. 4 và 8 thread

Với 4 và 8 thread, mutex thích nghi quay thay cho ngủ.

```bash
for run in 1 2 3 4 5; do for kind in normal adaptive; do /tmp/adaptive_bench $kind 8 100000 1000; done; done
# -> normal   threads=8 wall=158 ms user=959 ms sys=199 ms voluntary=34357 involuntary=35 counter=800000
# -> adaptive threads=8 wall=155 ms user=1159 ms sys=11 ms voluntary=683 involuntary=8 counter=800000
```

(Output trên là lần chạy đầu; vòng lặp cho 4 thread giống hệt, thay `8` bằng `4`.)

| Thread | Mutex | Wall (ms) | User CPU (ms) | Sys CPU (ms) | Lần ngủ | Bị giành CPU |
|---:|---|---:|---:|---:|---:|---:|
| 4 | thường | 114-132 | 424-461 | 6-23 | 728-1869 | 10-32 |
| 4 | thích nghi | 110-139 | 410-489 | 0 | 0-5 | 10-32 |
| 8 | thường | 158-177 | 874-1050 | 199-298 | 31394-41023 | 13-49 |
| 8 | thích nghi | 153-188 | 1103-1304 | 0-11 | 271-939 | 8-49 |

Đọc bảng:

- **Quay đã thay cho ngủ.** Với 8 thread, mutex thường ngủ hơn 30 nghìn lần và tốn khoảng 200-300 ms trong kernel; mutex thích nghi ngủ dưới 1 nghìn lần, sys CPU gần 0. Với 4 thread, nó gần như không bao giờ ngủ.
- **Đổi lại là user CPU**, cao hơn khoảng 20% với 8 thread: thời gian quay được tính vào user.
- **Wall time gần như không đổi.** Khoảng của hai loại chồng lên nhau, trung vị gần bằng nhau. Chạy lại vào một ngày khác: lúc máy cắm sạc, khoảng của hai loại vẫn chồng lên nhau (thích nghi 146-165 ms, thường 159-185 ms); lúc máy dùng pin (`/sys/class/power_supply/BAT0/status` là `Discharging`), mutex thích nghi nhanh hơn ở cả 10 cặp, 8-14%: 164-187 ms so với 183-204 ms. Cách giải thích hợp lý nhất cho khoảng chênh nhỏ đó: trong lúc một thread ngủ, các thread khác vẫn giữ khóa bận rộn, nên bỏ được các lần ngủ cũng không làm khóa chuyền nhanh hơn bao nhiêu.

Lợi ích chắc chắn ở đây là ít vào kernel hơn: ít system call, ít chuyển ngữ cảnh; wall time thì nhanh hơn chút ít hoặc không đổi, tùy lần đo. Tổng CPU (user cộng sys) của hai loại thì gần như bằng nhau: phần sys bớt được đã thành phần user tăng thêm.

### 6.3. Đo bằng strace

strace làm mỗi lời gọi `futex` đắt hơn nhiều lần, nên làm đổi kết quả đo.

strace đếm được mọi lời gọi `futex`, kể cả những lời gọi không làm thread ngủ (đánh thức, hay `futex_wait` trả về ngay):

```bash
LC_ALL=C strace -f -c -e trace=futex /tmp/adaptive_bench normal 8 100000 1000 2>&1 | grep -E 'threads=|futex$'
# -> normal   threads=8 wall=465 ms user=1239 ms sys=218 ms voluntary=136268 involuntary=554 counter=800000
# -> 100.00    0.689947          10     68093     18552 futex
LC_ALL=C strace -f -c -e trace=futex /tmp/adaptive_bench adaptive 8 100000 1000 2>&1 | grep -E 'threads=|futex$'
# -> adaptive threads=8 wall=173 ms user=1213 ms sys=17 ms voluntary=8332 involuntary=142 counter=800000
# -> 100.00    0.028942           6      4170      1462 futex
```

Cột `calls` là số lời gọi `futex`, cột `errors` là số lần lỗi; ghi chi tiết một lần chạy mutex thích nghi bằng `strace -f -e trace=futex -o` rồi đếm, mọi lỗi đều là `EAGAIN`: giá trị khóa đã đổi trước khi kịp ngủ. Hai lần chạy, mỗi lần với 8 và 22 thread:

| Thread | Mutex | Lời gọi `futex` | Lỗi | Wall dưới strace (ms) | Wall không strace, mục 6.2 và 6.4 (ms) |
|---:|---|---:|---:|---:|---:|
| 8 | thường | 65267-68093 | 18552-19065 | 465-530 | 158-177 |
| 8 | thích nghi | 4170-4788 | 1462-1684 | 173-181 | 153-188 |
| 22 | thường | 200240-210455 | 58351-62339 | 1343-1357 | 778-798 |
| 22 | thích nghi | 42729-72042 | 16204-28699 | 502-507 | 1346-1552 |

Với 8 thread, số lời gọi cùng chiều với mục 6.2: mutex thích nghi vào kernel ít hơn khoảng 15 lần (bốn lần chạy lại vào một ngày khác: 13 đến 22 lần). (`LC_ALL=C` vì với locale tiếng Việt, strace in số thập phân bằng dấu phẩy.) Nhưng strace dừng thread ở mỗi lời gọi `futex` để ghi lại, nên mỗi lời gọi đắt hơn nhiều lần bình thường. Chương trình nào gọi `futex` nhiều thì bị chậm nhiều: mutex thường với 8 thread chậm đi 2.4 đến 3 lần, còn mutex thích nghi gần như không đổi.

Với 22 thread, kết luận đảo ngược hẳn: dưới strace mutex thích nghi nhanh hơn mutex thường 2.2 đến 2.7 lần (bảng: 2.7 lần; bốn cặp chạy lại: 2.2 đến 2.6 lần), còn không có strace thì chậm hơn 1.6 đến 1.9 lần (mục 6.4). Lý do có thể là strace làm mỗi thread đã ngủ nằm lâu hơn hẳn trong kernel, nên số thread cùng quay giảm đi, đúng thứ làm mutex thích nghi chậm ở mục 6.4. Bài học: dùng strace để đếm, đừng dùng để đo thời gian.

### 6.4. 16 và 22 thread

Với 16 và 22 thread, quay làm mutex thích nghi chậm hơn mutex thường.

Cùng vòng lặp với 16 và 22 thread, chưa vượt số CPU:

```bash
for run in 1 2 3 4 5; do for kind in normal adaptive; do /tmp/adaptive_bench $kind 16 100000 1000; done; done
# -> normal   threads=16 wall=442 ms user=2443 ms sys=3753 ms voluntary=230459 involuntary=2541 counter=1600000
# -> adaptive threads=16 wall=773 ms user=9252 ms sys=1805 ms voluntary=380342 involuntary=1342 counter=1600000
```

| Thread | Mutex | Wall (ms) | User CPU (ms) | Sys CPU (ms) | Lần ngủ | Bị giành CPU |
|---:|---|---:|---:|---:|---:|---:|
| 16 | thường | 434-490 | 2443-2675 | 3753-4464 | 230459-286160 | 807-2541 |
| 16 | thích nghi | 684-835 | 8075-10054 | 1611-1811 | 307109-380342 | 813-1420 |
| 22 | thường | 778-798 | 3782-3853 | 9896-11079 | 346247-410842 | 7267-14705 |
| 22 | thích nghi | 1346-1552 | 17889-20881 | 6385-7327 | 814694-880338 | 20009-34854 |

Tính theo trung vị của 5 lần: với 16 thread, mutex thích nghi chậm hơn 1.77 lần và tốn user CPU gấp 3.7 lần; với 22 thread, chậm hơn 1.83 lần và tốn user CPU gấp 5.1 lần. Chạy lại cùng vòng lặp vào một ngày khác thì hệ số đổi, chiều thì không: lúc máy cắm sạc, 16 thread chậm hơn 1.37 và 1.34 lần (hai lượt 5 cặp), 22 thread chậm hơn 1.64 lần; lúc máy dùng pin, 16 thread chậm hơn 1.79 lần, 22 thread chậm hơn 1.93 lần. Số lần ngủ của nó cũng không giảm: với 16 thread bằng hoặc nhiều hơn mutex thường, với 22 thread khoảng gấp đôi. Thread quay hết ngân sách rồi vẫn phải ngủ, tức trả cả hai cái giá.

Ở mức tranh chấp này, mutex là một khóa bão hòa: lúc nào cũng có thread chờ, và tốc độ cả chương trình chính là tốc độ chuyền khóa từ thread này sang thread kia. Mỗi lần unlock, mười mấy thread đang quay cùng đọc thấy `__lock = 0` và cùng CAS; chỉ một thread thắng, những thread còn lại gây chuyền cache line: cache line chứa khóa bị chuyển qua lại liên tục giữa các core. Mà `__owner`, `__nusers` cũng nằm trên cache line đó, nên thread vừa thắng phải giành lại nó để ghi, và lần unlock kế tiếp lại phải giành thêm lần nữa. Đây chính là bão CAS mà commit của glibc 2.36 ở mục 5.1 mô tả.

Kiểm chứng rằng chính vòng quay gây ra chỗ chậm: giữ nguyên chương trình, 16 thread, mutex thích nghi, chỉ đổi trần số vòng quay. Mỗi giá trị chạy 3 lần:

```bash
for count in 0 10 100 1000; do GLIBC_TUNABLES=glibc.pthread.mutex_spin_count=$count /tmp/adaptive_bench adaptive 16 100000 1000; done
# -> adaptive threads=16 wall=515 ms user=2897 ms sys=4545 ms voluntary=344121 involuntary=600 counter=1600000
# -> adaptive threads=16 wall=576 ms user=4765 ms sys=3287 ms voluntary=342886 involuntary=497 counter=1600000
# -> adaptive threads=16 wall=798 ms user=9483 ms sys=1920 ms voluntary=327026 involuntary=916 counter=1600000
# -> adaptive threads=16 wall=795 ms user=9628 ms sys=1599 ms voluntary=366334 involuntary=1859 counter=1600000
```

| `mutex_spin_count` | Wall (ms) | User CPU (ms) | Sys CPU (ms) | Lần ngủ |
|---:|---:|---:|---:|---:|
| 0 | 515-529 | 2897-3118 | 4391-4676 | 332318-344121 |
| 10 | 558-600 | 4453-4765 | 3287-3813 | 297987-342886 |
| 100 (mặc định) | 798-828 | 9483-10338 | 1666-1920 | 327026-374696 |
| 1000 | 795-847 | 9628-9957 | 1599-1819 | 355365-366334 |
| Mutex thường, mục trên | 434-490 | 2443-2675 | 3753-4464 | 230459-286160 |

Trần càng thấp càng nhanh. Với trần 0, mutex thích nghi không quay vòng nào, chỉ còn thử CAS thêm một lần so với mutex thường trước khi ngủ, và phần lớn khoảng chênh biến mất: 515-529 ms so với 798-828 ms ở trần mặc định và 434-490 ms của mutex thường. Số lần ngủ gần như không đổi theo trần: thêm vòng quay không làm giảm số lần ngủ, chỉ đốt thêm user CPU. Trần 1000 cho kết quả như trần 100.

> Bảng chọn ở mục 8 của [mutex.md](../../mutex.md) ghi "thread ít hơn số core" là điều kiện để thử mutex thích nghi. Số đo ở đây cho thấy điều kiện đó chưa đủ: 16 thread trên 22 CPU đã chậm hơn. Thứ quyết định là có bao nhiêu thread cùng quay trên một khóa.

### 6.5. 44 thread trên 22 CPU

Với 44 thread trên 22 CPU, quay chỉ đốt CPU.

Khi số thread vượt số CPU, kernel phải chia giờ: thread đang quay có thể chiếm CPU trong lúc chủ khóa bị giành CPU và đang nằm chờ đến lượt. Quay khi đó không thể thành công, vì không ai nhả khóa. Mutex trong kernel thấy được tình huống này và thôi quay (`owner_on_cpu()`, mục 2); glibc thì không.

```bash
for run in 1 2 3 4 5; do for kind in normal adaptive; do /tmp/adaptive_bench $kind 44 100000 1000; done; done
# -> normal   threads=44 wall=1608 ms user=8181 ms sys=25561 ms voluntary=837688 involuntary=241716 counter=4400000
# -> adaptive threads=44 wall=2899 ms user=37781 ms sys=23293 ms voluntary=1788383 involuntary=400020 counter=4400000
```

| Thread | Mutex | Wall (ms) | User CPU (ms) | Sys CPU (ms) | Lần ngủ | Bị giành CPU |
|---:|---|---:|---:|---:|---:|---:|
| 44 | thường | 1608-1738 | 8181-9108 | 25561-27052 | 814473-883913 | 205570-241716 |
| 44 | thích nghi | 2899-3368 | 37781-44637 | 23293-24950 | 1788383-1992433 | 359413-400020 |

- **Chậm hơn 1.7 đến 2.1 lần** cho cùng một lượng việc: trung vị 1.96 lần trong bảng; hai lượt 5 cặp chạy lại vào một ngày khác cho 1.69 lần (cắm sạc) và 2.07 lần (dùng pin).
- **User CPU gấp 4 đến 5.5 lần** (bảng khoảng 5 lần, hai lượt chạy lại 4.1 và 5.5 lần): 38-45 giây user CPU trong bảng, trong khi phần việc thật chỉ cần khoảng 4.4 giây (4.4 triệu vòng, mỗi vòng khoảng 1 µs, mục 6.1); phần còn lại chủ yếu là quay.
- **Bị giành CPU nhiều hơn 1.4 đến 1.7 lần** (hai lượt chạy lại: 1.44 và 1.45 lần): thread đang quay vẫn muốn chạy, nên khi hết lượt chạy nó bị kernel lấy CPU thay vì tự nhường CPU như một thread đang ngủ.
- **Sys CPU của hai loại xấp xỉ nhau**, 23-27 giây trong bảng (hai lượt chạy lại: 22-26 giây lúc cắm sạc, 34-39 giây lúc dùng pin): với hơn 800 nghìn lần ngủ, mutex thường cũng tốn nhiều CPU trong kernel. Mutex thích nghi không bớt được phần đó mà còn cộng thêm phần quay.

## 7. Phạm vi áp dụng

Dùng mutex thích nghi chỉ khi có đủ các điều kiện:

- Critical section rất ngắn, ngắn hơn cái giá của một lần ngủ (vài micro giây).
- Mỗi lúc chỉ vài thread cùng chờ một khóa, và tổng số thread chạy được ít hơn hẳn số CPU.
- Đã đo trên đúng máy và đúng tải, thấy số lần ngủ và sys CPU giảm mà wall time không tăng (mục 6.2).
- Chấp nhận code chỉ build được với glibc, không với musl hay macOS (mục 3.3).

Không dùng khi:

| Tình huống | Vì sao | Dùng thay |
|---|---|---|
| Critical section dài: I/O, cấp phát lớn, gọi code lạ | Quay hết ngân sách rồi vẫn ngủ, và `__spins` còn tăng lên trần (mục 5.4) | Mutex thường; rút ngắn critical section (mục 6 của [mutex.md](../../mutex.md)) |
| Nhiều thread cùng tranh một khóa | Bão CAS, chậm hơn mutex thường (mục 6.4) | Giảm tranh chấp: chia nhỏ dữ liệu, gom việc trước khi lock, `std::atomic` |
| Nhiều thread hơn CPU, hoặc máy đang chạy việc khác | Quay trong lúc chủ khóa bị giành CPU (mục 6.5) | Mutex thường |
| Cần chạy trên musl, macOS, Windows | Header `pthread.h` của musl và của Apple libpthread không có chữ `ADAPTIVE` nào; Windows không có pthread | `std::mutex` |
| Cần robust hoặc priority inheritance | Đặt kèm được nhưng không còn quay (mục 4.2) | [robust.md](../robust/robust.md), [priority.md](../priority/priority.md) |
| Muốn không bao giờ ngủ | Mutex thích nghi vẫn ngủ khi hết ngân sách | [spinlock.md](../spinlock/spinlock.md), chỉ sau khi đã đo |

## 8. Quan hệ với các loại mutex khác

Bảng đầy đủ mọi loại mutex ở mục 7 của [mutex.md](../../mutex.md). Bảng dưới chỉ nói mỗi loại liên quan gì tới mutex thích nghi:

| Loại | So với mutex thích nghi |
|---|---|
| [normal](../../mutex.md) | Cùng ngữ nghĩa, cùng futex word 3 trạng thái, cùng đường unlock; chỉ khác là mutex thường ngủ ngay. Mutex thích nghi với trần 0 không quay vòng nào và chỉ chậm hơn mutex thường chút ít (mục 6.4) |
| [errorcheck_mutex](../errorcheck_mutex/errorcheck_mutex.md), [recursive_mutex](../recursive_mutex/recursive_mutex.md) | Loại trừ nhau: kiểu mutex là một giá trị duy nhất (mục 3.2) |
| [timed_mutex](../timed_mutex/timed_mutex.md) | `pthread_mutex_timedlock()` trên mutex thích nghi cũng quay, nhưng CAS mỗi vòng (mục 5.1, 5.2). `std::timed_mutex` là kiểu 0 nên không quay |
| [shared_mutex](../shared_mutex/shared_mutex.md) | `pthread_rwlock_t` của glibc 2.35 không quay; source còn ghi `/* TODO Spin first.  */` (`pthread_rwlock_common.c` dòng 317) |
| [robust](../robust/robust.md), [priority](../priority/priority.md) | Đặt kèm được, nhưng lock đi `__pthread_mutex_lock_full` và không quay (mục 4.2) |
| [process_shared_mutex](../process_shared_mutex/process_shared_mutex.md) | Đặt kèm được và vẫn quay; futex là loại dùng chung giữa process thay vì `PRIVATE` |
| [spinlock](../spinlock/spinlock.md) | Không bao giờ ngủ. Mutex thích nghi là spinlock có trần, hết trần thì ngủ như mutex thường |
| `CRITICAL_SECTION` của Windows | Cùng ý tưởng nhưng số vòng đặt riêng cho từng khóa bằng `InitializeCriticalSectionAndSpinCount()`; tài liệu Microsoft ghi heap manager dùng khoảng 4000 vòng. glibc chỉ có một tunable cho cả process (mục 5.3) |

## 9. Ca thực tế

Mục này gom các ca thực tế (real-world case): code thật trong các dự án mã nguồn mở lớn, link trỏ tới đúng tag phát hành, và mỗi chỗ đã được mở lại để đối chiếu.

Không ca nào đến từ MDD (MetaDefender Drive) hay Toolkit (MetaDefender Drive Toolkit): code của hai repo này, không tính thư viện bên thứ ba đi kèm, không có `PTHREAD_MUTEX_ADAPTIVE_NP`, `InitializeCriticalSectionAndSpinCount` hay khóa tự viết nào quay có giới hạn rồi ngủ; gần nhất là spinlock quay mãi không ngủ trong `mdd-drive-backend/spin_lock.h` (mục 8 của [spinlock.md](../spinlock/spinlock.md)).

Bản thân kiểu `PTHREAD_MUTEX_ADAPTIVE_NP` hiếm gặp. Trong các dự án đã tra, chỉ MySQL và MariaDB dùng nó trên Linux; code của chính Chromium không dùng nó ở đâu, còn glibc 2.35 chỉ dùng nó trong chính phần cài đặt mutex và test của phần đó. Dự án nào cần quay trước khi ngủ thường tự viết khóa quay rồi ngủ: khóa tự viết chạy được ngoài glibc và đặt được ngân sách riêng cho từng khóa hay từng nền tảng, hai điều mà kiểu `_NP` với một tunable cho cả process không cho (mục 3.3, mục 5.3).

| Dự án | Chỗ dùng | Giải quyết việc gì |
|---|---|---|
| MySQL 9.7.2 | [`mysys/my_thr_init.cc` dòng 164-176](https://github.com/mysql/mysql-server/blob/mysql-9.7.2/mysys/my_thr_init.cc#L164-L176) | Dựng một thuộc tính mutex dùng chung, `my_fast_mutexattr` kiểu `PTHREAD_MUTEX_ADAPTIVE_NP` (macro `MY_MUTEX_INIT_FAST`), cho các mutex toàn cục (global mutex) của thư viện `mysys` như `THR_LOCK_malloc`, `THR_LOCK_open`, `THR_LOCK_net` (dòng 186-195). Ngoài glibc, macro này là `NULL`, tức mutex thường (mục 9.1) |
| MariaDB 10.11.6 | [`mysys/thr_mutex.c` dòng 80-109](https://github.com/MariaDB/server/blob/mariadb-10.11.6/mysys/thr_mutex.c#L80-L109) | Cùng thuộc tính, cùng comment với MySQL. `init_thread_environment()` trong `sql/mysqld.cc` (dòng 4477-4565) có 25 chỗ gọi `mysql_mutex_init()`: 21 chỗ dùng `MY_MUTEX_INIT_FAST`, như `LOCK_status`, `LOCK_thread_id`; 4 chỗ dùng `MY_MUTEX_INIT_SLOW`, tức mutex thường, như `LOCK_commit_ordered`. Code không ghi lý do chọn |
| MariaDB 10.11.6, InnoDB | [`storage/innobase/sync/srw_lock.cc` dòng 295-352](https://github.com/MariaDB/server/blob/mariadb-10.11.6/storage/innobase/sync/srw_lock.cc#L295-L352) | Mutex tự viết trên futex, quay hay không chọn lúc compile cho từng khóa: `srw_spin_mutex` (như `trx_t::mutex`, `dict_table_t::autoinc_mutex`) quay tối đa `innodb_sync_spin_loops` vòng (mặc định 30) rồi mới futex wait, `srw_mutex` ngủ ngay. Khi chủ khóa còn giữ, mỗi vòng chỉ là một lần đọc thường, không có `pause` (dòng 307-308); `pause` chỉ chạy sau một lần `fetch_or` hỏng trên khóa trông như trống (dòng 316-319). Nên lúc khóa đang bị giữ, 30 vòng chỉ là 30 lần đọc liên tiếp, ngắn hơn nhiều so với 30 vòng có `pause` |
| PostgreSQL 16.2 | [`src/backend/storage/lmgr/s_lock.c` dòng 168-199](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/storage/lmgr/s_lock.c#L168-L199) | Đường chậm (slow path) của spinlock: quay `spins_per_delay` vòng rồi ngủ bằng `pg_usleep()`. Ngân sách tự chỉnh theo kết quả: lấy được khóa mà không phải ngủ thì cộng 100, phải ngủ thì trừ 1 (mục 9.2) |
| Chromium 155.0.8059.39, PartitionAlloc | [`base/allocator/partition_allocator/src/partition_alloc/spinning_mutex.cc` dòng 134-144](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/spinning_mutex.cc#L134-L144) | `SpinningMutex`, khóa của bộ cấp phát bộ nhớ (memory allocator) của Chrome: quay có lùi theo cấp số nhân tới `kSpinCount` lệnh rồi mới futex wait trên Linux, `AcquireSRWLockExclusive()` trên Windows, `os_unfair_lock` trên Apple. Ngân sách tính từ giá của một lần ngủ (mục 9.3) |
| Chromium 155.0.8059.39, PartitionAlloc trên macOS | [`base/allocator/partition_allocator/src/partition_alloc/spinning_mutex.cc` dòng 319-328](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/spinning_mutex.cc#L319-L328) | Hết vòng quay ở user space, đường chậm gọi `os_unfair_lock_lock_with_options()` với cờ `OS_UNFAIR_LOCK_ADAPTIVE_SPIN`: kernel chỉ quay khi chủ khóa đang chạy (comment dòng 305-307), đúng quy tắc mà glibc ở user space không làm được (mục 2) |
| Chromium 155.0.8059.39, `base::Lock` | [`base/synchronization/lock_impl_posix.cc` dòng 136-146](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl_posix.cc#L136-L146) | Thử đưa vòng quay vào lớp khóa chính của Chromium: `TrySpin()` chạy cùng logic với `SpinningMutex` trước `pthread_mutex_lock()`. Tắt sẵn: feature `kBaseLockTrySpin` là `FEATURE_DISABLED_BY_DEFAULT`, số vòng mặc định 0 (`base/features.cc` dòng 219-229); không có field trial (thử nghiệm Chromium bật từ xa cho một phần người dùng) đặt số vòng khác 0 thì bản phát hành vẫn ngủ ngay |
| Abseil 20260817.0 | [`absl/synchronization/mutex.cc` dòng 1837-1858](https://github.com/abseil/abseil-cpp/blob/20260817.0/absl/synchronization/mutex.cc#L1837-L1858) | `absl::Mutex` chỉ quay khi máy có hơn một CPU: lần tranh chấp đầu tiên đặt ngân sách dùng chung cho cả process là 1500 vòng, hoặc -1 (không quay) trên máy một CPU (uniprocessor), nơi chủ khóa không thể chạy song song với thread đang quay. Khóa đang bị reader giữ thì cũng thôi quay ngay (dòng 1522-1536) |
| CPython 3.14.8 | [`Python/lock.c` dòng 24-31](https://github.com/python/cpython/blob/v3.14.8/Python/lock.c#L24-L31) | `PyMutex`, khóa 1 byte dùng bên trong interpreter, chỉ quay ở bản build không có GIL (free-threaded build), nơi mỗi object có một khóa `ob_mutex`: tối đa 40 lần nhường CPU (yield) khi chưa có thread nào ngủ chờ, rồi mới ngủ. Có GIL thì `MAX_SPIN_COUNT = 0`: chỉ thread giữ GIL chạy code Python, nên chủ khóa hiếm khi chạy song song với thread đang chờ |

> Các ca ở đây trả lời câu hỏi "quay bao lâu" theo bốn cách: MySQL và MariaDB giao cho glibc, tức theo số vòng các lần trước đã quay; PostgreSQL theo việc các lần trước có phải ngủ hay không; Abseil và CPython theo việc chủ khóa có thể chạy song song hay không; InnoDB và Chromium bằng một con số cố định. Chỉ đường chậm trên macOS hỏi đúng câu của mục 2, "chủ khóa có đang chạy không", vì nó nhờ kernel trả lời.

### 9.1. MySQL và MariaDB `MY_MUTEX_INIT_FAST`

Đây là hai ca hiếm hoi dùng đúng kiểu của glibc, và dùng theo cách ở mục 3.2: một `pthread_mutexattr_t` toàn cục được đặt kiểu một lần lúc khởi động, rồi truyền vào `pthread_mutex_init()` của từng mutex cần quay. Bản của MySQL (`mysys/my_thr_init.cc` dòng 164-176):

```cpp
#ifdef PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP
  /*
    Set mutex type to "fast" a.k.a "adaptive"

    In this case the thread may steal the mutex from some other thread
    that is waiting for the same mutex.  This will save us some
    context switches but may cause a thread to 'starve forever' while
    waiting for the mutex (not likely if the code within the mutex is
    short).
  */
  pthread_mutexattr_init(&my_fast_mutexattr);
  pthread_mutexattr_settype(&my_fast_mutexattr, PTHREAD_MUTEX_ADAPTIVE_NP);
#endif
```

Ba điều đáng học:

- **Điều kiện đúng, lời giải thích lệch.** Comment cho rằng thread chờ khó bị chết đói (starvation) nếu critical section ngắn, và critical section ngắn cũng là điều kiện đầu tiên ở mục 7. Nhưng chen ngang (barging), tức thread đến sau lấy khóa trước thread đã chờ, và chết đói đều có sẵn ở mutex thường của glibc, vì unlock đặt futex word về 0 rồi mới đánh thức (mục 3.6 của [mutex.md](../../mutex.md)). Thứ kiểu thích nghi thêm vào chỉ là vòng quay có giới hạn trước `futex_wait` (mục 5.1).
- **`#ifdef` thử initializer, không thử hằng.** Hằng `PTHREAD_MUTEX_ADAPTIVE_NP` là một giá trị enum, preprocessor không thấy được, nên code thử macro initializer; mà `PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP` chỉ có khi có `_GNU_SOURCE` (mục 3.3). `my_thr_init.cc` là file C++ nên g++ tự định nghĩa `_GNU_SOURCE`; `thr_mutex.c` của MariaDB là file C nên dự án phải tự định nghĩa nó, và trên Linux `include/my_global.h` làm việc đó ở dòng 193-196. Thiếu `_GNU_SOURCE` thì `#ifdef` sai, `MY_MUTEX_INIT_FAST` thành `NULL` (`include/my_pthread.h` dòng 628-641 của MariaDB), và mọi mutex "fast" lặng lẽ thành mutex thường, không có lỗi compile nào. Ngoài glibc, đó là đường lui (fallback) có chủ đích: code vẫn chạy, chỉ không quay.
- **Chọn theo từng khóa.** Không phải mutex nào cũng thành "fast": MySQL để `THR_LOCK_myisam`, MariaDB để `LOCK_delayed_create`, `LOCK_prepare_ordered`, `LOCK_after_binlog_sync` và `LOCK_commit_ordered` là `MY_MUTEX_INIT_SLOW`. InnoDB cũng chọn theo từng khóa, và trên nền tảng không có futex hay `WaitOnAddress()` thì `srw_spin_mutex` của nó chính là một mutex tạo bằng `MY_MUTEX_INIT_FAST` (`storage/innobase/include/srw_lock.h` dòng 23-31 và 44-50); nếu nền tảng đó cũng không có initializer thích nghi thì InnoDB tự quay: tối đa `innodb_sync_spin_loops` vòng, mỗi vòng một loạt `pause` rồi một lần `pthread_mutex_trylock()`, hết vòng mới `pthread_mutex_lock()` (`storage/innobase/sync/srw_lock.cc` dòng 132-160). Code không ghi lý do chọn; số đo ở mục 6.4 cho thấy câu cần trả lời cho từng khóa là có bao nhiêu thread cùng quay trên nó.

### 9.2. PostgreSQL `spins_per_delay`

Ngân sách quay của PostgreSQL học từ kết quả: các lần chờ trước có phải ngủ hay không.

Spinlock của PostgreSQL chỉ được giữ trong vài chục lệnh (`src/backend/storage/lmgr/README` dòng 8-18), nên câu hỏi ở đường chậm đúng là câu hỏi của mục 2: quay bao lâu rồi mới ngủ. Comment đầu `s_lock.c` (dòng 6-13) cũng đoán con số 100 như glibc (mục 5.3), nhưng chỉ làm điểm xuất phát: *"100 iterations seems about right as an initial guess"* (`DEFAULT_SPINS_PER_DELAY` là 100, `src/include/storage/s_lock.h` dòng 832), rồi để con số đó tự chỉnh. Cách chỉnh nằm trong `finish_spin_delay()` (dòng 185-199), chạy mỗi lần lấy được một khóa đã phải chờ:

```c
void
finish_spin_delay(SpinDelayStatus *status)
{
	if (status->cur_delay == 0)
	{
		/* we never had to delay */
		if (spins_per_delay < MAX_SPINS_PER_DELAY)
			spins_per_delay = Min(spins_per_delay + 100, MAX_SPINS_PER_DELAY);
	}
	else
	{
		if (spins_per_delay > MIN_SPINS_PER_DELAY)
			spins_per_delay = Max(spins_per_delay - 1, MIN_SPINS_PER_DELAY);
	}
}
```

So với công thức của glibc ở mục 5.1: `__spins` chỉ nhớ các lần trước đã quay bao nhiêu vòng, nên quay vô ích vẫn đẩy ngân sách lên sát trần (mục 5.4). PostgreSQL nhìn kết quả: lần nào lấy được khóa mà không phải ngủ thì ngân sách tăng nhanh 100, tới trần `MAX_SPINS_PER_DELAY` = 1000; lần nào phải ngủ thì giảm chậm 1, xuống tới `MIN_SPINS_PER_DELAY` = 10 (dòng 58-59). Comment của hàm (dòng 168-184) nói rõ đích đến: lên trần trên máy nhiều CPU (multiprocessor), về mức thấp nhất trên máy một CPU. Mỗi process còn gộp con số của mình vào một ước lượng dùng chung khi thoát, bằng trung bình trượt $(15 \cdot \text{shared} + \text{local}) / 16$ (dòng 212-231).

Chỗ khác hẳn mutex thích nghi là cách ngủ. `pg_usleep()` ngủ có hạn: lần đầu 1 ms, mỗi lần sau nhân với một hệ số ngẫu nhiên từ 1 đến 2, quá 1 s thì quay về 1 ms (dòng 122-166). Không ai đánh thức process đang ngủ khi khóa được nhả, tức là thăm dò (polling), nên ca này cũng có thể xếp vào [spinlock.md](../spinlock/spinlock.md). Sau 1000 lần ngủ (`NUM_DELAYS`), nó báo lỗi `PANIC` *"stuck spinlock detected"* (dòng 84).

> Thích nghi chỉ tốt bằng tín hiệu nó dùng. Số vòng đã quay không cho biết quay có đáng không; việc có phải ngủ hay không thì cho biết.

### 9.3. Chromium `SpinningMutex`

`SpinningMutex` tính ngân sách quay từ giá của một lần ngủ.

Khóa của PartitionAlloc, bộ cấp phát bộ nhớ của Chrome, là `SpinningMutex` tự viết. Comment thiết kế (`spinning_mutex.h` dòng 50-79) muốn *"the best of both worlds"*: đường nhanh (fast path) chỉ một lần CAS inline, chờ ngắn thì không vào kernel, tranh chấp thật thì ngủ. Vòng quay (`spinning_mutex.cc` dòng 112-144, bỏ đoạn comment dài ở giữa):

```cpp
void SpinningMutex::AcquireSpinThenBlock() {
  int tries = 0;
  int backoff = 1;

  do {
    if (Try()) [[likely]] {
      return;
    }
...
    for (int yields = 0; yields < backoff; yields++) {
      PA_YIELD_PROCESSOR;
      tries++;
    }
    constexpr int kMaxBackoff = 16;
    backoff = std::min(kMaxBackoff, backoff << 1);
  } while (tries < kSpinCount);

  ScopedLockAcquisitionTimer timer;
  LockSlow();
}
```

Đặt cạnh vòng quay của glibc:

| Điểm | glibc 2.35 | `SpinningMutex` |
|---|---|---|
| Mỗi lần thử | Đọc thường, thấy trống mới CAS (mục 5.1) | Như glibc: `Try()` đọc rồi mới `compare_exchange_weak` (`spinning_mutex.h` dòng 203-213) |
| Giữa hai lần thử | Một lệnh `pause` | Một loạt `PA_YIELD_PROCESSOR` (lệnh `pause` trên x86, `yield` trên ARM64, `yield_processor.h` dòng 26-30) dài gấp đôi loạt trước, tối đa 16, giống `MAX_BACKOFF` = 16 của glibc 2.36 (mục 5.1) |
| Ngân sách | Theo lịch sử của từng mutex, trần 100 vòng cho cả process (mục 5.3, mục 5.4) | Hằng lúc compile, đếm theo số lệnh: `kSpinCount` = 64, riêng Android ARM64 là 2048 (`spinning_mutex.h` dòng 106-118) |
| Hết ngân sách | futex ba trạng thái (mục 5.6) | Trên Linux: `exchange` sang `kLockedContended` rồi `FutexWait()` (`spinning_mutex.cc` dòng 282-289), cũng ba trạng thái (`spinning_mutex.h` dòng 125-127) |

Con số 64 không đoán mò như con số 100 của glibc (mục 5.3). Comment ở `spinning_mutex.h` dòng 112-114 coi mỗi lệnh tốn tới khoảng 150 chu kỳ (cycle), tính `150 * 64 / 3e9 ~= 3.2us` cho 64 lệnh ở 3 GHz, rồi so với *"sleeping costs a few us"*: đó chính là quy tắc ở mục 2, quay khoảng bằng cái giá của một lần ngủ. Dòng 116-117 ghi trên ARM64 lệnh `yield` là NOP, nên cần quay nhiều lần hơn; trên Android ARM64 ngân sách là 2048, vì theo dòng 107-109 chừng đó lần quay mất 500-1500 ns trên phần lớn thiết bị Android, xấp xỉ thời gian một lần gọi futex. Ước lượng 3.2 µs giả định core chạy ở 3 GHz; mục 5.5 cho thấy khi core đã tự hạ xung, cùng số lệnh `pause` có thể dài gấp nhiều lần.

Trên macOS, đường chậm còn nhờ kernel làm phần glibc không làm được: `os_unfair_lock_lock_with_options()` với `OS_UNFAIR_LOCK_ADAPTIVE_SPIN`, theo comment dòng 305-307 *"will spin in the kernel if the lock owner is currently running"*. Đó là quy tắc của Solaris và của mutex trong kernel Linux ở mục 2. Còn khi đưa cùng vòng quay vào `base::Lock` (`TrySpin()`), Chromium để nó sau một feature tắt sẵn với số vòng mặc định 0 và để field trial đặt số vòng khác 0: không có field trial thì bản phát hành vẫn ngủ ngay. Cách làm đó khớp điều kiện thứ ba ở mục 7: đo trên đúng tải rồi mới bật.

## 10. Sai lầm thường gặp

- **Nghĩ mutex thích nghi luôn nhanh hơn mutex thường khi critical section ngắn.** Với 16 thread trên 22 CPU, nó chậm hơn 1.3 đến 1.8 lần; với 8 thread, nó chủ yếu bớt được số lần ngủ, wall time chỉ nhanh hơn chút ít hoặc không đổi (mục 6.2, mục 6.4).
- **Nghĩ "thích nghi" nghĩa là biết lúc nào nên thôi quay.** glibc không biết chủ khóa có đang chạy hay không, và `__spins` còn tăng khi quay vô ích (mục 2, mục 5.4).
- **Dùng khi số thread vượt số CPU.** Quay trong lúc chủ khóa bị giành CPU chỉ đốt CPU: user CPU gấp 4 đến 5.5 lần, chậm 1.7 đến 2.1 lần (mục 6.5).
- **Đo bằng strace rồi kết luận về tốc độ.** strace làm mỗi lời gọi `futex` đắt hơn nhiều lần, đến mức đảo ngược kết luận ở 22 thread (mục 6.3).
- **Coi trần 100 vòng là một khoảng thời gian cố định.** Nó phụ thuộc xung CPU lúc quay: trên P-core khoảng 4 µs khi core đang ở xung cao nhưng 12-34 µs khi core đã tự hạ xung, trên E-core khoảng 2.3 µs và 4-10.5 µs (mục 5.5).
- **Đặt `GLIBC_TUNABLES` sai tên hoặc ngoài khoảng 0-32767.** glibc bỏ qua mà không cảnh báo, trần vẫn là 100; kiểm lại bằng `--list-tunables` (mục 5.3).
- **Đặt kiểu thích nghi kèm robust hay `PTHREAD_PRIO_INHERIT` rồi tưởng vẫn quay.** Lock đi `__pthread_mutex_lock_full`, không có vòng quay nào (mục 4.2).
- **Nghĩ `trylock` cũng quay.** Nó chỉ thử một lần CAS (mục 5.1).
- **Nghĩ mutex thích nghi bắt được lỗi dùng mutex.** Về lỗi nó y hệt mutex thường: khóa lại thì treo, thread khác unlock hộ thì trả `0` (mục 4.1).
- **Chờ `std::condition_variable` trên mutex thích nghi tự bọc.** Không compile được; dùng `std::condition_variable_any` (mục 3.1).
- **Dùng `PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP` trong file C mà quên `_GNU_SOURCE`.** Hằng `PTHREAD_MUTEX_ADAPTIVE_NP` vẫn có, initializer thì không (mục 3.3).

## 11. Tóm tắt nhanh (cheat sheet)

- **Mutex thích nghi = mutex thường + quay trước khi ngủ.** Kiểu `PTHREAD_MUTEX_ADAPTIVE_NP` = 3, riêng của glibc; POSIX và C++ chuẩn không có.
- **Tạo**: `pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ADAPTIVE_NP)`, hoặc `PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP` (cần `_GNU_SOURCE` trong C). Trong C++ thì tự bọc thành lớp có `lock()`/`try_lock()`/`unlock()`, chờ điều kiện bằng `std::condition_variable_any`.
- **Ngữ nghĩa**: y hệt mutex thường; `__kind = 3`.
- **Vòng quay glibc 2.35**: CAS một lần; hỏng thì mỗi vòng `pause` + đọc thường + CAS khi thấy 0; ngân sách $\min(\text{spin\_count}, 2 \cdot \text{spins} + 10)$; hết thì ngủ bằng futex như mutex thường.
- **`__spins`** là trung bình trượt: cộng thêm $(\text{cnt} - \text{spins}) / 8$ sau mỗi lần quay. Lần nào cũng thất bại thì dừng ở trần trừ 6 (94 với trần 100).
- **Tunable** `glibc.pthread.mutex_spin_count`: mặc định 100, khoảng 0-32767, đặt bằng `GLIBC_TUNABLES`, xem bằng `/lib64/ld-linux-x86-64.so.2 --list-tunables`. Sai tên hay ngoài khoảng thì bị bỏ qua không báo.
- **Quay ở**: `lock`, `timedlock`, lấy lại khóa trong `pthread_cond_wait`. **Không quay ở**: `trylock`, và khi đặt kèm robust hoặc PI/PP.
- **100 vòng trên máy này**: khoảng 4 µs trên P-core và 2.3 µs trên E-core khi core ở xung cao; 12-34 µs và 4-10.5 µs khi core đã tự hạ xung.
- **Đo trên 22 CPU, critical section một phép cộng**: 4-8 thread thì gần như không còn ngủ (8 thread: hơn 30 nghìn lần xuống dưới 1 nghìn), sys CPU về gần 0, wall không đổi hoặc nhanh hơn chút ít; 16-22 thread chậm hơn 1.3 đến 1.9 lần; 44 thread chậm 1.7 đến 2.1 lần và đốt user CPU gấp 4 đến 5.5.
- **Đếm futex bằng strace, đo thời gian thì không.**

Một câu tóm gọn:

> Mutex thích nghi của glibc là một con số đoán thay cho câu hỏi "chủ khóa có đang chạy không". Khi ít thread chờ một khóa giữ rất ngắn, đoán đúng và nó bớt được các lần vào kernel; khi nhiều thread cùng quay hay thread nhiều hơn CPU, đoán sai và nó chậm hơn mutex thường. Dùng nó chỉ sau khi đã đo.

## 12. Nguồn tham khảo

- glibc 2.35: [`nptl/pthread_mutex_lock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_lock.c;hb=glibc-2.35) (vòng quay, dòng 133-156), [`nptl/pthread_mutex_timedlock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_timedlock.c;hb=glibc-2.35), [`nptl/pthread_mutex_trylock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_trylock.c;hb=glibc-2.35), [`nptl/pthread_mutex_unlock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_unlock.c;hb=glibc-2.35), [`nptl/pthread_mutex_cond_lock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_cond_lock.c;hb=glibc-2.35), [`nptl/pthread_cond_wait.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_cond_wait.c;hb=glibc-2.35), [`nptl/pthread_mutex_init.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_init.c;hb=glibc-2.35), [`nptl/pthread_mutexattr_settype.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutexattr_settype.c;hb=glibc-2.35), [`nptl/pthread_rwlock_common.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_rwlock_common.c;hb=glibc-2.35), [`nptl/pthread_create.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_create.c;hb=glibc-2.35) và [`nptl/allocatestack.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/allocatestack.c;hb=glibc-2.35) (cờ `multiple_threads`).
- glibc 2.35, phần tunable và hằng: [`nptl/pthread_mutex_conf.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_conf.c;hb=glibc-2.35), [`elf/libc_early_init.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=elf/libc_early_init.c;hb=glibc-2.35), [`sysdeps/nptl/pthread_early_init.h`](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/nptl/pthread_early_init.h;hb=glibc-2.35), [`sysdeps/nptl/dl-tunables.list`](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/nptl/dl-tunables.list;hb=glibc-2.35), [`sysdeps/generic/adaptive_spin_count.h`](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/generic/adaptive_spin_count.h;hb=glibc-2.35), [`sysdeps/nptl/pthreadP.h`](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/nptl/pthreadP.h;hb=glibc-2.35), [`sysdeps/x86/atomic-machine.h`](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/x86/atomic-machine.h;hb=glibc-2.35), [`sysdeps/nptl/lowlevellock.h`](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/nptl/lowlevellock.h;hb=glibc-2.35), [`nptl/lowlevellock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/lowlevellock.c;hb=glibc-2.35).
- glibc 2.28: [`nptl/pthreadP.h`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthreadP.h;hb=glibc-2.28) (hằng `MAX_ADAPTIVE_COUNT` trước khi có tunable).
- glibc, các commit đổi vòng quay: [`6310e6be9b7c`](https://sourceware.org/git/?p=glibc.git;a=commit;h=6310e6be9b7c322d56a45729b3ebcd22e26dd0c2) (thêm tunable, 2018), [`d672a98a1af1`](https://sourceware.org/git/?p=glibc.git;a=commit;h=d672a98a1af106bd68deb15576710cd61363f7a6) và [`6b8dbbd03ac8`](https://sourceware.org/git/?p=glibc.git;a=commit;h=6b8dbbd03ac88f169b65b5c7d7278576a11d2e44) (đọc trước rồi mới CAS, 2.35), [`8162147872491b`](https://sourceware.org/git/?p=glibc.git;a=commit;h=8162147872491bb5b48e91543b19c49a29ae6b6d) (lùi theo cấp số nhân, 2.36); bản 2.36: [`nptl/pthread_mutex_lock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_lock.c;hb=glibc-2.36), [`sysdeps/x86_64/nptl/pthread_mutex_backoff.h`](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/x86_64/nptl/pthread_mutex_backoff.h;hb=glibc-2.36).
- glibc 2.35 manual: [Tunables](https://sourceware.org/glibc/manual/2.35/html_node/Tunables.html) (`GLIBC_TUNABLES`, tunable không phải ABI ổn định), [POSIX Thread Tunables](https://sourceware.org/glibc/manual/2.35/html_node/POSIX-Thread-Tunables.html) (`glibc.pthread.mutex_spin_count`, áp dụng cho cả `lock` và `timedlock`).
- Linux v6.8: [`kernel/locking/mutex.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/locking/mutex.c) (`mutex_spin_on_owner()`), [`include/linux/sched.h`](https://elixir.bootlin.com/linux/v6.8/source/include/linux/sched.h) (`owner_on_cpu()`).
- illumos-gate, commit `b76c1c3a726a`: [`usr/src/uts/common/os/mutex.c`](https://github.com/illumos/illumos-gate/blob/b76c1c3a726a450c3935ceb78c5eb72191fce71a/usr/src/uts/common/os/mutex.c#L44-L45): Big Theory Statement về mutex adaptive của Solaris.
- POSIX: [`pthread_mutexattr_settype`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutexattr_settype.html): bốn kiểu mutex chuẩn.
- Linux man-pages: [`pthread_mutexattr_init(3)`](https://man7.org/linux/man-pages/man3/pthread_mutexattr_init.3.html), [`pthread_mutexattr_settype(3p)`](https://man7.org/linux/man-pages/man3/pthread_mutexattr_settype.3p.html), [`futex(2)`](https://man7.org/linux/man-pages/man2/futex.2.html), [`getrusage(2)`](https://man7.org/linux/man-pages/man2/getrusage.2.html) (`RUSAGE_THREAD`, `ru_nvcsw`, `ru_nivcsw`), [`strace(1)`](https://man7.org/linux/man-pages/man1/strace.1.html).
- cppreference: [*Lockable*](https://en.cppreference.com/w/cpp/named_req/Lockable), [`std::condition_variable`](https://en.cppreference.com/w/cpp/thread/condition_variable), [`std::condition_variable_any`](https://en.cppreference.com/w/cpp/thread/condition_variable_any).
- Ulrich Drepper: [*Futexes Are Tricky*](https://www.akkadia.org/drepper/futex.pdf): futex word ba trạng thái mà mutex thích nghi dùng sau khi hết ngân sách.
- Header của thư viện C khác, không có kiểu thích nghi: [musl 1.2.6 `include/pthread.h`](https://git.musl-libc.org/cgit/musl/tree/include/pthread.h?h=v1.2.6), [Apple libpthread-539.100.4 `pthread.h`](https://github.com/apple-oss-distributions/libpthread/blob/libpthread-539.100.4/include/pthread/pthread.h).
- Microsoft: [`InitializeCriticalSectionAndSpinCount`](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-initializecriticalsectionandspincount): spin count riêng cho từng critical section.
- MySQL 9.7.2, ca thực tế ở mục 9.1: [`mysys/my_thr_init.cc`](https://github.com/mysql/mysql-server/blob/mysql-9.7.2/mysys/my_thr_init.cc#L164-L176) (thuộc tính `my_fast_mutexattr`, dòng 164-176; các mutex dùng nó ở dòng 186-195), [`include/thr_mutex.h`](https://github.com/mysql/mysql-server/blob/mysql-9.7.2/include/thr_mutex.h#L63-L68) (`MY_MUTEX_INIT_FAST` là `NULL` khi không có initializer thích nghi).
- MariaDB 10.11.6, ca thực tế ở mục 9.1: [`mysys/thr_mutex.c`](https://github.com/MariaDB/server/blob/mariadb-10.11.6/mysys/thr_mutex.c#L80-L109) (`my_mutex_init()`), [`include/my_pthread.h`](https://github.com/MariaDB/server/blob/mariadb-10.11.6/include/my_pthread.h#L628-L641) (`MY_MUTEX_INIT_FAST`, `MY_MUTEX_INIT_SLOW`), [`include/my_global.h`](https://github.com/MariaDB/server/blob/mariadb-10.11.6/include/my_global.h#L193-L196) (`_GNU_SOURCE` trên Linux), [`sql/mysqld.cc`](https://github.com/MariaDB/server/blob/mariadb-10.11.6/sql/mysqld.cc#L4477-L4565) (`init_thread_environment()`).
- MariaDB 10.11.6, InnoDB: [`storage/innobase/sync/srw_lock.cc`](https://github.com/MariaDB/server/blob/mariadb-10.11.6/storage/innobase/sync/srw_lock.cc#L295-L352) (`srw_mutex_impl::wait_and_lock()`; vòng quay bằng `trylock` khi không có futex lẫn initializer thích nghi ở [dòng 132-160](https://github.com/MariaDB/server/blob/mariadb-10.11.6/storage/innobase/sync/srw_lock.cc#L132-L160)), [`storage/innobase/include/srw_lock.h`](https://github.com/MariaDB/server/blob/mariadb-10.11.6/storage/innobase/include/srw_lock.h) (`srw_spin_mutex`, `srw_mutex`, bản dựng trên `pthread_mutex_t`), [`storage/innobase/handler/ha_innodb.cc`](https://github.com/MariaDB/server/blob/mariadb-10.11.6/storage/innobase/handler/ha_innodb.cc#L19323-L19331) (`innodb_sync_spin_loops`, `innodb_spin_wait_delay`).
- PostgreSQL 16.2, ca thực tế ở mục 9.2: [`src/backend/storage/lmgr/s_lock.c`](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/storage/lmgr/s_lock.c#L168-L199) (`finish_spin_delay()`; comment thiết kế ở [dòng 1-37](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/storage/lmgr/s_lock.c#L1-L37)), [`src/include/storage/s_lock.h`](https://github.com/postgres/postgres/blob/REL_16_2/src/include/storage/s_lock.h#L832) (`DEFAULT_SPINS_PER_DELAY`), [`src/backend/storage/lmgr/README`](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/storage/lmgr/README#L8-L18) (spinlock chỉ giữ vài chục lệnh).
- Chromium 155.0.8059.39, ca thực tế ở mục 9.3: [`partition_alloc/spinning_mutex.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/spinning_mutex.cc#L134-L144) (vòng quay của `SpinningMutex`), [`partition_alloc/spinning_mutex.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/spinning_mutex.cc#L319-L328) (đường chậm trên macOS), [`partition_alloc/spinning_mutex.h`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/spinning_mutex.h) (comment thiết kế, `kSpinCount`, `Try()`), [`partition_alloc/yield_processor.h`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/yield_processor.h#L26-L30) (`PA_YIELD_PROCESSOR`), [`base/synchronization/lock_impl_posix.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl_posix.cc#L136-L146) (`TrySpin()`), [`base/features.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/features.cc#L219-L229) (`kBaseLockTrySpin`).
- Abseil 20260817.0: [`absl/synchronization/mutex.cc`](https://github.com/abseil/abseil-cpp/blob/20260817.0/absl/synchronization/mutex.cc#L1837-L1858) (`Mutex::LockSlow()`, ngân sách 1500 hay -1; vòng quay `TryAcquireWithSpinning()` ở dòng 1522-1536).
- CPython 3.14.8: [`Python/lock.c`](https://github.com/python/cpython/blob/v3.14.8/Python/lock.c#L24-L31) (`MAX_SPIN_COUNT`; vòng quay rồi ngủ trong `_PyMutex_LockTimed()` ở dòng 52-137).
