# Mutex kiểm lỗi (error-checking mutex)

> Note này đọc sau [mutex.md](../../mutex.md): ở đó là mutex bảo đảm điều gì, futex bên dưới và bảng các loại mutex; ở đây là loại mutex tự phát hiện việc dùng sai và trả mã lỗi thay vì treo. Điều đáng ngạc nhiên nhất: glibc vốn ghi TID của thread đang giữ khóa vào mọi mutex, kể cả mutex thường (mục 5.1); ERRORCHECK chỉ thêm một phép so sánh với TID đó, nên trên máy này nó chỉ chậm hơn khoảng 2-3 ns mỗi cặp lock/unlock (mục 6).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), 22 CPU. Chương trình đo nằm trong [`code/`](code/).

## 1. Ý chính cần nắm

**Mutex kiểm lỗi** (error-checking mutex) là mutex POSIX có type `PTHREAD_MUTEX_ERRORCHECK`: khi bị dùng sai, nó trả mã lỗi thay vì treo hay âm thầm làm sai.

> ERRORCHECK không làm code đúng hơn. Nó biến ba lỗi dùng mutex (thread chủ khóa lại, thread không phải chủ gọi unlock, unlock một mutex đang mở) thành mã lỗi `EDEADLK` hoặc `EPERM`, và chỉ có ích khi code kiểm tra hai mã đó.

Ba điều quan trọng nhất:

- **Là gì**: một giá trị của thuộc tính type, đặt bằng `pthread_mutexattr_settype()`, hoặc initializer tĩnh `PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP` của glibc. Thư viện chuẩn C++ không có loại tương đương: `std::mutex` trên Linux luôn là mutex thường, kể cả khi build với `_GLIBCXX_DEBUG` (mục 3).
- **Để làm gì**: bắt lỗi dùng mutex ngay tại chỗ sai, nhất là trong bản build debug: tự deadlock thành `EDEADLK` thay vì treo mãi, unlock nhầm thread thành `EPERM` thay vì âm thầm mở khóa cho thread khác vào critical section (mục 4, 7).
- **Vì sao rẻ**: glibc vốn đã lưu TID của thread chủ trong mutex; ERRORCHECK chỉ đọc TID của chính mình từ khối quản lý thread rồi so sánh, không thêm system call hay lệnh nguyên tử nào (mục 5, 6).

## 2. Định nghĩa

Thuật ngữ dùng trong note này:

| Tiếng Việt | Tiếng Anh | Nghĩa |
|---|---|---|
| mutex kiểm lỗi | **error-checking mutex** | mutex trả mã lỗi khi bị dùng sai, thay vì treo hay làm bừa |
| thread chủ | **owner** | thread đã lock thành công và chưa unlock; glibc lưu TID của nó trong trường `__owner` |
| khóa lại | **relock** | thread chủ gọi lock thêm lần nữa trên mutex nó đang giữ |
| khóa lồng | **nested locking** | một lần khóa nằm bên trong một lần khóa khác của cùng thread trên cùng mutex; RECURSIVE cho phép và đếm bằng `__count` |
| tự deadlock | **self-deadlock** | một thread chờ chính nó nhả khóa, nên chờ mãi |
| mã lỗi | **error code** | số khác 0 mà hàm `pthread_*` trả về, như `EDEADLK`, `EPERM` |
| mã trả về | **return value** | giá trị hàm `pthread_*` trả về: `0` nếu thành công, mã lỗi nếu thất bại |
| thuộc tính mutex | **mutex attributes** | `pthread_mutexattr_t`: type, process-shared, robust, protocol; đặt trước khi init |
| initializer tĩnh | **static initializer** | macro khởi tạo mutex ngay lúc compile, không cần gọi hàm |
| hành vi không xác định | **undefined behavior** | chuẩn không quy định gì, chương trình làm gì cũng được |
| tiền điều kiện | **precondition** | điều người gọi phải bảo đảm trước khi gọi hàm; vi phạm là hành vi không xác định |
| loại trừ lẫn nhau | **mutual exclusion** | bảo đảm cốt lõi của mutex: không có hai thread cùng ở trong critical section |
| khối quản lý thread | **thread control block**, TCB | `struct pthread` của glibc, có trường `tid`; thanh ghi FS trỏ tới nó |
| thanh ghi | **register** | ô nhớ trong CPU; trên x86-64, thanh ghi FS trỏ tới khối quản lý thread |
| đường nhanh | **fast path** | nhánh code khi mutex không bị tranh chấp, không vào kernel |
| nhãn | **label** | tên đánh dấu một dòng code làm đích cho `goto`, như `simple:` trong glibc |
| tranh chấp | **contention** | thread muốn lấy mutex trong lúc thread khác đang giữ |
| lệnh nguyên tử | **atomic instruction** | lệnh đọc-sửa-ghi mà CPU khác không chen vào giữa được, như `lock cmpxchg` |
| bản build debug | **debug build** | bản build không định nghĩa `NDEBUG`, giữ các phép kiểm tra |
| trình xử lý fork | **fork handler** | hàm đăng ký bằng `pthread_atfork()`, chạy ngay trước và sau `fork()` |
| lỗi thời | **obsolescent** | POSIX đánh dấu tính năng có thể bị bỏ ở bản sau |
| khởi tạo lại | **re-initialize** | gọi `pthread_mutex_init()` lần nữa trên một mutex đã init |
| chờ có hạn | **timed wait** | chờ lấy khóa hay chờ condition variable kèm một hạn chót; quá hạn thì trả `ETIMEDOUT` |
| quay vòng | **wrap around** | số không dấu bị trừ khi đang bằng 0 thì thành giá trị lớn nhất của kiểu |
| ghim vào CPU | **CPU pinning** | buộc process chỉ chạy trên CPU đã chọn, ở đây bằng `taskset` |
| rảnh | **idle** | CPU không chạy việc gì khác trong lúc đo |
| ca thực tế | **real-world case** | code thật của một dự án đang được dùng, trích đúng phiên bản; xem mục 10 |
| thời gian thực | **real-time** | thread phải xong việc trước một hạn chót cố định trong mỗi chu kỳ |
| vòng điều khiển | **control loop** | vòng lặp chạy theo chu kỳ cố định: đọc trạng thái, tính toán, ra lệnh cho thiết bị, như robot |
| thứ tự khóa | **lock ordering** | quy ước mọi thread lấy nhiều mutex theo cùng một thứ tự; lấy sai thứ tự là nguồn deadlock giữa nhiều thread |
| bộ cấp phát bộ nhớ | **memory allocator** | phần cài `malloc()` và `free()`; PartitionAlloc là bộ cấp phát của Chromium |

POSIX có bốn type mutex: `PTHREAD_MUTEX_NORMAL`, `PTHREAD_MUTEX_ERRORCHECK`, `PTHREAD_MUTEX_RECURSIVE` và `PTHREAD_MUTEX_DEFAULT` (bảng đầy đủ các loại ở mục 7 của [mutex.md](../../mutex.md)). Khi mutex được dùng đúng, type không đổi gì: vẫn là loại trừ lẫn nhau như mục 2 của [mutex.md](../../mutex.md). Type chỉ quyết định chuyện gì xảy ra khi mutex bị dùng **sai**.

Mutex POSIX có khái niệm thread chủ: thread đã lock thành công là chủ cho tới khi unlock, và chỉ chủ mới được unlock. Mutex thường không kiểm tra luật đó lúc chạy; mutex kiểm lỗi thì có. Theo POSIX, với ERRORCHECK các hàm sau **phải** trả lỗi:

| Dùng sai | Hàm | Mã lỗi |
|---|---|---|
| Thread chủ khóa lại mutex nó đang giữ | `pthread_mutex_lock()`, `pthread_mutex_timedlock()` | `EDEADLK` |
| Thread không phải chủ gọi unlock | `pthread_mutex_unlock()` | `EPERM` |
| Unlock một mutex đang mở | `pthread_mutex_unlock()` | `EPERM` |
| Chờ condition variable khi không giữ mutex | `pthread_cond_wait()`, `pthread_cond_timedwait()` | `EPERM` |

Với NORMAL không robust, POSIX nói khóa lại là deadlock, còn unlock khi không phải chủ là hành vi không xác định. Với DEFAULT không robust, cả hai đều là hành vi không xác định, và implementation được phép map DEFAULT sang một type khác; glibc map `PTHREAD_MUTEX_DEFAULT` thành `PTHREAD_MUTEX_NORMAL` (`/usr/include/pthread.h` dòng 58). Vì vậy trên Linux, mutex không đặt type nào chính là mutex thường.

Hai việc ERRORCHECK **không** làm:

- Không phát hiện deadlock giữa nhiều thread (thread A giữ `m1` chờ `m2`, thread B giữ `m2` chờ `m1`, mục 5 của [mutex.md](../../mutex.md)). glibc chỉ so `__owner` với TID của chính thread đang gọi (mục 5.2), nên chỉ thấy được tự deadlock.
- Không phát hiện data race: code quên lock thì không gọi hàm mutex nào, không có gì để kiểm.

## 3. API

### 3.1. C++

Thư viện chuẩn C++ có `std::mutex`, `std::recursive_mutex`, `std::timed_mutex`, `std::shared_mutex`, nhưng không có mutex kiểm lỗi. Chuẩn coi việc thread chủ gọi `lock()` lần nữa là vi phạm tiền điều kiện: C++17 [thread.mutex.requirements.mutex] đoạn 7 yêu cầu *"the calling thread does not own the mutex"* với `std::mutex`, và đoạn 22 yêu cầu thread gọi `unlock()` phải là chủ. Chuẩn chỉ *cho phép* implementation phát hiện deadlock rồi báo `resource_deadlock_would_occur`, không bắt buộc.

libstdc++ 11 làm gì, đọc thẳng trong header đã cài trên máy (`bits/std_mutex.h` ở `/usr/include/c++/11/`, `bits/gthr-posix.h` ở `/usr/include/x86_64-linux-gnu/c++/11/`):

| File, dòng | Code | Nghĩa |
|---|---|---|
| `bits/std_mutex.h` 63 | `_M_mutex = __GTHREAD_MUTEX_INIT` | `std::mutex` chỉ là một `pthread_mutex_t` |
| `bits/gthr-posix.h` 59 | `#define __GTHREAD_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER` | luôn khởi tạo type mặc định, tức NORMAL |
| `bits/std_mutex.h` 98-105 | `if (__e) __throw_system_error(__e);` | `lock()` đổi mã lỗi thành `std::system_error` |
| `bits/std_mutex.h` 114-119 | `__gthread_mutex_unlock(&_M_mutex);` | `unlock()` bỏ qua mã trả về |

Nghĩa là nếu bên dưới là mutex ERRORCHECK thì `lock()` đã ném exception, nhưng libstdc++ không cho chọn type; còn `unlock()` dù nhận `EPERM` cũng nuốt mất.

**Debug mode không đổi gì.** `_GLIBCXX_DEBUG` bật kèm `_GLIBCXX_ASSERTIONS` (`bits/c++config.h` dòng 479-482), nhưng thư mục `/usr/include/c++/11/debug/` chỉ có bản debug của container (`vector`, `map`, `string`...), không có `mutex`, và `lock()`/`unlock()` của `std::mutex` không chứa `__glibcxx_assert` nào. Đo bằng [`code/relock.cpp`](code/relock.cpp), chế độ `std` khóa một `std::mutex` hai lần:

```bash
g++ -std=c++17 -O2 -pthread code/relock.cpp -o /tmp/relock
timeout 2 /tmp/relock std; echo "exit status: $?"
# -> first lock: done
# -> exit status: 124
g++ -std=c++17 -O2 -pthread -D_GLIBCXX_DEBUG code/relock.cpp -o /tmp/relock_debug
timeout 2 /tmp/relock_debug std; echo "exit status: $?"
# -> first lock: done
# -> exit status: 124
```

Exit status `124` là do `timeout` giết chương trình sau 2 giây: cả bản thường lẫn bản `_GLIBCXX_DEBUG` đều treo ở lần khóa thứ hai.

Trong libstdc++ chỉ có hai kiểu kiểm tra gần giống:

- Lớp lock RAII tự giữ cờ `_M_owns`. Với `std::unique_lock` (`bits/unique_lock.h` dòng 131-142 và 189-198), gọi `lock()` hai lần trên **cùng một** đối tượng thì ném `resource_deadlock_would_occur`, gọi `unlock()` khi nó không giữ khóa thì ném `operation_not_permitted`; `std::shared_lock` cũng có phép kiểm tra đó (`_M_lockable()`, `/usr/include/c++/11/shared_mutex` dòng 834-841). Đó là trạng thái của đối tượng lock, không phải của mutex: hai `std::lock_guard` lồng nhau trên cùng một mutex, lỗi điển hình ở mục 7.1, không bị phát hiện.
- Mutex dựng trên `pthread_rwlock_t`: `std::shared_mutex` (`shared_mutex` dòng 152 và 435, `lock()` ở dòng 190-198), và trên máy này cả `std::shared_timed_mutex` (dòng 444-445). glibc lưu TID của writer trong rwlock và trả `EDEADLK` khi writer khóa lại ([`pthread_rwlock_common.c` dòng 603-605](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_rwlock_common.c;hb=glibc-2.35#l603)), libstdc++ đổi nó thành exception:

```bash
timeout 2 /tmp/relock shared; echo "exit status: $?"
# -> first lock: done
# -> second lock threw std::system_error: Resource deadlock avoided
# -> exit status: 0
```

> Trong C++, muốn một mutex độc quyền có kiểm lỗi thì phải tự bọc `pthread_mutex_t` loại ERRORCHECK (mục 7.1).

### 3.2. POSIX

Cách chuẩn và portable: tạo bộ thuộc tính mutex, đặt type, rồi init mutex theo bộ thuộc tính đó.

```cpp
#include <pthread.h>

int InitErrorCheck(pthread_mutex_t* mutex) {
    pthread_mutexattr_t attr;
    int code = pthread_mutexattr_init(&attr);
    if (code != 0) {
        return code;
    }
    code = pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    if (code == 0) {
        code = pthread_mutex_init(mutex, &attr);
    }
    pthread_mutexattr_destroy(&attr);
    return code;
}
```

| Hàm | Vai trò |
|---|---|
| `pthread_mutexattr_init(&attr)` | tạo bộ thuộc tính; type mặc định là `PTHREAD_MUTEX_DEFAULT` |
| `pthread_mutexattr_settype(&attr, type)` | chọn type; glibc trả `EINVAL` nếu type nằm ngoài khoảng 0-3 ([`pthread_mutexattr_settype.c` dòng 27-28](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutexattr_settype.c;hb=glibc-2.35#l27)) |
| `pthread_mutexattr_gettype(&attr, &type)` | đọc lại type |
| `pthread_mutex_init(&mutex, &attr)` | tạo mutex theo bộ thuộc tính; hủy `attr` ngay sau đó cũng được |
| `pthread_mutexattr_destroy(&attr)` | hủy bộ thuộc tính |

Type là **một** giá trị duy nhất: ERRORCHECK không cộng được với RECURSIVE hay ADAPTIVE. Các thuộc tính khác (process-shared, robust, protocol) thì độc lập và kết hợp được với ERRORCHECK; mục 5.1 cho thấy chúng nằm ở các bit khác của cùng trường `__kind`.

### 3.3. glibc

POSIX chỉ có initializer tĩnh cho type mặc định (`PTHREAD_MUTEX_INITIALIZER`). glibc thêm một bản cho mỗi type, đuôi `_NP` (non-portable), trong `/usr/include/pthread.h` dòng 92-99. Giá trị `__kind` lấy từ enum ở dòng 47-52:

| Macro | Giá trị `__kind` |
|---|---:|
| `PTHREAD_MUTEX_INITIALIZER` | 0 |
| `PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP` | 1 |
| `PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP` | 2 |
| `PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP` | 3 |

Macro chỉ điền `__kind`, mọi trường khác bằng 0 (`/usr/include/x86_64-linux-gnu/bits/struct_mutex.h` dòng 55-57), nên mutex tạo bằng macro giống hệt mutex tạo bằng `pthread_mutexattr_settype()`; mục 5.1 đo được cả hai cùng `__kind=2`. `PTHREAD_MUTEX_ERRORCHECK_NP` là tên riêng của glibc cho cùng giá trị 2, và tên POSIX `PTHREAD_MUTEX_ERRORCHECK` được định nghĩa bằng chính nó (dòng 51 và 57). Bản thân libstdc++ dùng chính họ macro này: `std::recursive_mutex` được khởi tạo bằng `__GTHREAD_RECURSIVE_MUTEX_INIT` (`/usr/include/c++/11/mutex` dòng 76), và trên glibc macro đó chính là `PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP` (`bits/gthr-posix.h` dòng 64-65).

Các macro `_NP` nằm trong `#ifdef __USE_GNU`, tức chỉ có khi định nghĩa `_GNU_SOURCE`. g++ tự định nghĩa `_GNU_SOURCE` cho mọi file C++, còn gcc với file C thì không:

```bash
g++ -dM -E -x c++ /dev/null | grep _GNU_SOURCE
# -> #define _GNU_SOURCE 1
gcc -dM -E -x c /dev/null | grep -c _GNU_SOURCE
# -> 0
```

Vì vậy file C sau, lưu thành `init.c`:

```c
#include <pthread.h>

static pthread_mutex_t lock = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;

int main(void) {
    return pthread_mutex_lock(&lock);
}
```

chỉ compile được khi có `_GNU_SOURCE` (`LC_ALL=C` chỉ để gcc in dấu nháy ASCII):

```bash
LC_ALL=C gcc -c init.c -o /tmp/init.o 2>&1 | grep error
# -> init.c:3:31: error: 'PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP' undeclared here (not in a function)
gcc -D_GNU_SOURCE -c init.c -o /tmp/init.o && echo OK
# -> OK
```

Trong code C thật, đặt `#define _GNU_SOURCE` ở dòng đầu file, trước mọi `#include`.

## 4. Ngữ nghĩa chính xác

### 4.1. Bảng ngữ nghĩa

Khóa lại bằng `pthread_mutex_lock()` nằm trong [`code/relock.cpp`](code/relock.cpp), vì với NORMAL nó treo mãi:

```bash
timeout 2 /tmp/relock normal; echo "exit status: $?"
# -> first lock: 0
# -> exit status: 124
timeout 2 /tmp/relock errorcheck; echo "exit status: $?"
# -> first lock: 0
# -> second lock: 35 (Resource deadlock avoided)
# -> exit status: 0
```

Các tình huống còn lại nằm trong [`code/semantics.cpp`](code/semantics.cpp): chạy lần lượt trên một mutex NORMAL rồi một mutex ERRORCHECK, in mã trả về và `strerror()`. Các phép chờ có hạn dùng hạn 200 ms, kèm thời gian chờ thật:

```bash
g++ -std=c++17 -O2 -pthread code/semantics.cpp -o /tmp/semantics && /tmp/semantics
# -> NORMAL     owner trylock                     EBUSY     Device or resource busy
# -> NORMAL     owner timedlock (200 ms)          ETIMEDOUT Connection timed out
# -> NORMAL     other thread unlock               0         Success
# -> NORMAL       then other thread trylock       0         Success
# -> NORMAL     unlock while unlocked             0         Success
# -> NORMAL       then destroy                    EBUSY     Device or resource busy
# -> NORMAL     cond_timedwait, no lock (200 ms)  ETIMEDOUT Connection timed out
# -> NORMAL     owner exited, timedlock (200 ms)  ETIMEDOUT Connection timed out
# -> ERRORCHECK owner trylock                     EBUSY     Device or resource busy
# -> ERRORCHECK owner timedlock (0 ms)            EDEADLK   Resource deadlock avoided
# -> ERRORCHECK other thread unlock               EPERM     Operation not permitted
# -> ERRORCHECK   then other thread trylock       EBUSY     Device or resource busy
# -> ERRORCHECK unlock while unlocked             EPERM     Operation not permitted
# -> ERRORCHECK   then destroy                    0         Success
# -> ERRORCHECK cond_timedwait, no lock (0 ms)    EPERM     Operation not permitted
# -> ERRORCHECK owner exited, timedlock (200 ms)  ETIMEDOUT Connection timed out
```

Gom lại:

| Tình huống | NORMAL | ERRORCHECK |
|---|---|---|
| Thread chủ gọi `lock` lần nữa | treo mãi | `EDEADLK` |
| Thread chủ gọi `trylock` | `EBUSY` | `EBUSY` |
| Thread chủ gọi `timedlock`, hạn 200 ms | `ETIMEDOUT` sau 200 ms | `EDEADLK` sau 0 ms |
| Thread khác gọi `unlock` | `0`, và mutex mở thật | `EPERM`, mutex vẫn khóa |
| Unlock một mutex đang mở | `0`, rồi `destroy` trả `EBUSY` | `EPERM`, `destroy` trả `0` |
| `cond_timedwait` khi không giữ mutex | chờ hết 200 ms, `ETIMEDOUT` | `EPERM` sau 0 ms |
| Thread chủ thoát khi còn giữ, thread khác `timedlock` | `ETIMEDOUT` | `ETIMEDOUT` |

Đọc bảng:

- **`trylock` không trả `EDEADLK`.** POSIX định nghĩa `trylock` trả về ngay nếu mutex đang bị khóa *"by any thread, including the current thread"*, nên thread chủ nhận `EBUSY` như mọi thread khác. glibc cho ERRORCHECK đi chung nhánh với NORMAL trong [`pthread_mutex_trylock.c` dòng 69-79](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_trylock.c;hb=glibc-2.35#l69), không hề so TID. Ngoại lệ là mutex ERRORCHECK bật thêm robust hoặc priority inheritance: glibc xử lý hai loại này ở nhánh riêng, và ở đó thread chủ gọi `trylock` nhận `EDEADLK` (mục 10.2).
- **`timedlock` thì có kiểm.** ERRORCHECK trả `EDEADLK` ngay (0 ms), trong khi NORMAL ngồi chờ hết hạn rồi mới `ETIMEDOUT`.
- **NORMAL để thread khác mở khóa thật.** Unlock của NORMAL trong glibc không kiểm tra gì: thread khác gọi unlock nhận `0`, rồi `trylock` cũng được `0`, tức nó đã vào critical section trong khi thread chủ vẫn tưởng mình đang giữ khóa. POSIX gọi đây là hành vi không xác định; ERRORCHECK trả `EPERM` và mutex vẫn khóa (`trylock` của thread kia ra `EBUSY`).
- **Unlock mutex đang mở với NORMAL không lỗi ngay mà lỗi về sau.** Unlock vẫn trừ bộ đếm `__nusers` từ 0 xuống 4294967295 (mục 5.1 đo được), và `pthread_mutex_destroy()` thấy `__nusers` khác 0 nên trả `EBUSY` ([`pthread_mutex_destroy.c` dòng 31-34](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_destroy.c;hb=glibc-2.35#l31)): triệu chứng hiện ra ở chỗ hủy mutex, xa chỗ code sai.
- **Condition variable cũng được kiểm.** POSIX: gọi `pthread_cond_wait()` khi không giữ mutex là lỗi với ERRORCHECK và robust mutex, là hành vi không xác định với các mutex khác. glibc mở mutex bằng chính hàm unlock nội bộ và trả luôn mã lỗi của nó ([`pthread_cond_wait.c` dòng 419-425](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_cond_wait.c;hb=glibc-2.35#l419)). Với NORMAL không có gì chặn lại: hàm chờ đủ 200 ms như thể mọi thứ bình thường.
- **ERRORCHECK không phát hiện thread chủ đã chết.** Thread giữ khóa rồi thoát: cả hai type đều chờ tới `ETIMEDOUT`. Phát hiện chủ chết là việc của robust mutex ([robust.md](../robust/robust.md)).

### 4.2. Hành vi sau `fork()`

Sau `fork()`, thread của process con có TID mới, còn `__owner` trong mutex thì không đổi.

Cách dùng `pthread_atfork()` mà POSIX từng mô tả: trình xử lý fork `prepare` khóa mọi mutex trước `fork()`, còn `parent` và `child` mở chúng ra sau đó, để process con không thừa hưởng một mutex đang bị khóa giữa chừng. [`code/atfork.cpp`](code/atfork.cpp) làm đúng như vậy với một mutex NORMAL và một mutex ERRORCHECK:

```bash
g++ -std=c++17 -O2 -pthread code/atfork.cpp -o /tmp/atfork && /tmp/atfork
# -> parent: gettid = 106713
# -> child:  gettid = 106714, ERRORCHECK __owner = 106713
# -> child:  unlock NORMAL      -> 0 (Success)
# -> child:  unlock ERRORCHECK  -> 1 (Operation not permitted)
# -> child:  trylock ERRORCHECK -> 16 (Device or resource busy)
# -> parent: trylock ERRORCHECK -> 0 (Success)
```

`prepare` chạy trên thread của process cha (TID 106713), nên `__owner` ghi 106713. Sau `fork()`, thread duy nhất của process con có TID mới 106714: `_Fork()` của glibc gọi `clone()` với `CLONE_CHILD_SETTID` trỏ vào trường `tid` trong khối quản lý thread ([`_Fork.c` dòng 28](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/nptl/_Fork.c;hb=glibc-2.35#l28), [`arch-fork.h` dòng 37](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/unix/sysv/linux/arch-fork.h;hb=glibc-2.35#l37)), kernel ghi TID mới vào đó. Trường `__owner` trong mutex thì không ai sửa. Kết quả: `child` unlock nhận `EPERM`, và mutex ERRORCHECK nằm khóa vĩnh viễn trong process con (`trylock` ra `EBUSY`). NORMAL không kiểm tra nên unlock trót lọt.

Cách sửa là khởi tạo lại mutex trong `child` thay vì unlock. Chính glibc cũng làm vậy với các lock nội bộ có kiểm chủ của nó sau `fork()`: [`posix/fork.c` dòng 89-103](https://sourceware.org/git/?p=glibc.git;a=blob;f=posix/fork.c;hb=glibc-2.35#l89) reset lock của stdio (*"These are recursive mutexes"*) và khởi tạo lại lock của dynamic loader. Chạy lại với tham số `reinit`:

```bash
/tmp/atfork reinit
# -> parent: gettid = 106717
# -> child:  gettid = 106718, ERRORCHECK __owner = 106717
# -> child:  unlock NORMAL      -> 0 (Success)
# -> child:  re-init ERRORCHECK -> 0 (Success)
# -> child:  trylock ERRORCHECK -> 0 (Success)
# -> parent: trylock ERRORCHECK -> 0 (Success)
```

> POSIX nói init một mutex đã init là hành vi không xác định, nên khởi tạo lại chỉ là cách chạy được trên glibc. POSIX.1-2024 còn đánh dấu `pthread_atfork()` là lỗi thời (obsolescent, Austin Group Defect 851) và ghi rằng unlock mutex trong `child` là hành vi không xác định, vì các hàm unlock không async-signal-safe. Cách an toàn nhất vẫn là không để mutex nào bị khóa lúc gọi `fork()` trong process nhiều thread.

## 5. Cài đặt trên Linux

Phép kiểm của ERRORCHECK nằm trong glibc: so TID của thread gọi với `__owner`.

### 5.1. Bên trong `pthread_mutex_t`

Trên x86-64, `pthread_mutex_t` là union 40 byte (`__SIZEOF_PTHREAD_MUTEX_T`, `/usr/include/x86_64-linux-gnu/bits/pthreadtypes-arch.h` dòng 25) bọc `struct __pthread_mutex_s` (`bits/struct_mutex.h` dòng 22-36):

| Offset | Trường | Vai trò |
|---:|---|---|
| 0 | `__lock` | futex word (mục 3 của [mutex.md](../../mutex.md)) |
| 4 | `__count` | số lần khóa lồng, chỉ RECURSIVE dùng |
| 8 | `__owner` | TID của thread chủ, 0 khi mutex mở |
| 12 | `__nusers` | số lần lock trừ số lần unlock |
| 16 | `__kind` | type ở 2 bit thấp, các cờ khác ở bit cao |

Các bit của `__kind` theo [`sysdeps/nptl/pthreadP.h` dòng 70-116](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/nptl/pthreadP.h;hb=glibc-2.35#l70):

| Bit | Giá trị | Nghĩa |
|---:|---:|---|
| 0-1 | 0-3 | type: NORMAL, RECURSIVE, ERRORCHECK, ADAPTIVE |
| 4 | 16 | robust |
| 5 | 32 | priority inheritance |
| 6 | 64 | priority protect |
| 7 | 128 | process-shared |
| 8-9 | 256, 512 | cờ lock elision |

[`code/peek.cpp`](code/peek.cpp) in thẳng các trường đó (đọc trường nội bộ của glibc, chỉ để học):

```bash
g++ -std=c++17 -O2 -pthread code/peek.cpp -o /tmp/peek && /tmp/peek
# -> NORMAL, initializer            __kind=0   __lock=0 __owner=0       __nusers=0
# -> ERRORCHECK, _NP initializer    __kind=2   __lock=0 __owner=0       __nusers=0
# -> ERRORCHECK, settype            __kind=2   __lock=0 __owner=0       __nusers=0
# -> ERRORCHECK + PROCESS_SHARED    __kind=130 __lock=0 __owner=0       __nusers=0
# -> main gettid() = 106720
# -> NORMAL, locked by main         __kind=0   __lock=1 __owner=106720  __nusers=1
# -> NORMAL, unlocked               __kind=0   __lock=0 __owner=0       __nusers=0
# -> NORMAL, unlocked twice         __kind=0   __lock=0 __owner=0       __nusers=4294967295
# -> ERRORCHECK, locked by main     __kind=2   __lock=1 __owner=106720  __nusers=1
# -> worker gettid() = 106724
# -> ERRORCHECK, locked by worker   __kind=2   __lock=1 __owner=106724  __nusers=1
```

Ba điều đọc được:

- Type chỉ là con số trong `__kind`: macro `_NP` và `pthread_mutexattr_settype()` cho cùng `__kind=2`; thêm process-shared thành `130` = 2 + 128.
- **Mutex thường cũng ghi chủ**: main khóa NORMAL thì `__owner` = TID của main. Khi worker khóa ERRORCHECK, `__owner` đổi thành TID của worker. Thứ ERRORCHECK thêm vào không phải chỗ lưu chủ mà là phép so sánh.
- Unlock NORMAL lần thứ hai làm `__nusers` quay vòng thành 4294967295, nguyên nhân của `EBUSY` lúc `destroy` ở mục 4.1.

Ngoại lệ duy nhất là lock elision: mutex dùng elision không ghi chủ ([`pthread_mutex_lock.c` dòng 103-105](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_lock.c;hb=glibc-2.35#l103)). Trên x86, glibc chỉ bật elision khi tunable `glibc.elision.enable` bằng 1 **và** CPU có RTM ([`elision-conf.c` dòng 58-59](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/unix/sysv/linux/x86/elision-conf.c;hb=glibc-2.35#l58)); máy này không có cả hai:

```bash
/lib64/ld-linux-x86-64.so.2 --list-tunables | grep -E 'elision|mutex'
# -> glibc.elision.skip_lock_after_retries: 3 (min: 0, max: 2147483647)
# -> glibc.elision.tries: 3 (min: 0, max: 2147483647)
# -> glibc.elision.enable: 0 (min: 0, max: 1)
# -> glibc.elision.skip_lock_busy: 3 (min: 0, max: 2147483647)
# -> glibc.elision.skip_trylock_internal_abort: 3 (min: 0, max: 2147483647)
# -> glibc.elision.skip_lock_internal_abort: 3 (min: 0, max: 2147483647)
# -> glibc.pthread.mutex_spin_count: 100 (min: 0, max: 32767)
grep -c -w rtm /proc/cpuinfo
# -> 0
```

ERRORCHECK thì không bao giờ dùng elision. Danh sách trên còn cho thấy glibc không có tunable nào đổi type của mutex: không thể bật ERRORCHECK cho cả chương trình từ bên ngoài, phải đổi trong code (mục 7.1).

### 5.2. Đường lock và unlock trong glibc 2.35

```mermaid
flowchart TD
    subgraph LOCK["pthread_mutex_lock()"]
        L1{"type trong __kind?"} -->|"NORMAL"| L3["khóa futex word __lock<br/>(đường chung)"]
        L1 -->|"ERRORCHECK"| L2{"__owner bằng<br/>TID của mình?"}
        L2 -->|"bằng"| L4["trả EDEADLK<br/>không khóa gì"]
        L2 -->|"khác"| L3
        L3 --> L5["ghi __owner = TID<br/>tăng __nusers, trả 0"]
    end
    subgraph UNLOCK["pthread_mutex_unlock()"]
        U1{"type trong __kind?"} -->|"NORMAL"| U3["__owner = 0, giảm __nusers<br/>mở futex word, trả 0"]
        U1 -->|"ERRORCHECK"| U2{"__owner bằng TID của mình<br/>và mutex đang khóa?"}
        U2 -->|"không"| U4["trả EPERM<br/>không đổi gì"]
        U2 -->|"có"| U3
    end
```

Trong [`nptl/pthread_mutex_lock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_lock.c;hb=glibc-2.35#l75):

| Dòng | Code | Ý nghĩa |
|---:|---|---|
| 80 | `type = PTHREAD_MUTEX_TYPE_ELISION (mutex)` | đọc type từ `__kind` |
| 88-95 | `LLL_MUTEX_LOCK_OPTIMIZED (mutex)` | NORMAL: khóa futex word, không so TID; dòng 94 chỉ `assert` rằng `__owner` đang bằng 0; nhãn `simple:` ở dòng 91 |
| 157-165 | `if (__owner == id) return EDEADLK; goto simple;` | ERRORCHECK: so TID, khác thì nhảy về đúng đường của NORMAL |
| 167-172 | `mutex->__data.__owner = id; ++mutex->__data.__nusers;` | ghi TID chủ, chạy cho cả NORMAL |

Trong [`nptl/pthread_mutex_unlock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_unlock.c;hb=glibc-2.35#l47):

| Dòng | Code | Ý nghĩa |
|---:|---|---|
| 57-73 | `__owner = 0; --__nusers; lll_mutex_unlock_optimized (mutex);` | NORMAL: mở khóa, không kiểm tra; nhãn `normal:` ở dòng 61 |
| 95-103 | `__owner` khác TID, hoặc `! lll_islocked (__lock)`: `return EPERM` | ERRORCHECK: phải đúng chủ và mutex phải đang khóa, rồi `goto normal` |

`pthread_mutex_timedlock()` có nhánh riêng cho ERRORCHECK, cùng phép so TID và kèm câu *"Don't do lock elision on an error checking mutex"* ([`pthread_mutex_timedlock.c` dòng 76-82](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_timedlock.c;hb=glibc-2.35#l76)). `pthread_mutex_trylock()` thì không có (mục 4.1).

Bản `libc.so.6` cài trên máy được build từ đúng mã này. Nhánh ERRORCHECK của `pthread_mutex_lock()` chỉ có vài lệnh:

```bash
objdump -d --no-show-raw-insn --start-address=0x980e1 --stop-address=0x98107 /lib/x86_64-linux-gnu/libc.so.6 | tail -n 9 | tr -s '\t' ' '
# -> 980e1: mov %fs:0x2d0,%edx
# -> 980e9: mov 0x10(%rdi),%eax
# -> 980ec: and $0x7f,%eax
# -> 980ef: cmp $0x2,%eax
# -> 980f2: jne 9814d <__pthread_mutex_lock@GLIBC_2.2.5+0x29d>
# -> 980f4: cmp %edx,0x8(%rdi)
# -> 980f7: jne 97ee2 <__pthread_mutex_lock@GLIBC_2.2.5+0x32>
# -> 980fd: mov $0x23,%eax
# -> 98102: jmp 97f27 <__pthread_mutex_lock@GLIBC_2.2.5+0x77>
```

| Lệnh | Nghĩa |
|---|---|
| `mov %fs:0x2d0,%edx` | `THREAD_GETMEM (THREAD_SELF, tid)` ở dòng 159: đọc TID từ khối quản lý thread qua thanh ghi FS |
| `mov 0x10(%rdi),%eax` đến `jne 9814d` | `assert` ở dòng 160 rằng type là ERRORCHECK |
| `cmp %edx,0x8(%rdi)` | so với `__owner`, offset 8 |
| `jne 97ee2` | khác: nhảy về đường khóa chung của NORMAL |
| `mov $0x23,%eax` | bằng: trả 35, tức `EDEADLK` |

Bản glibc của Ubuntu giữ lại các `assert`, và chính chúng xác nhận binary khớp với mã nguồn ở trên: lời gọi `__assert_fail` tại `9814d` truyền số dòng `0xa0`, tức dòng 160. Nhánh ERRORCHECK của unlock có cùng hình dạng, và `99aef` là chỗ trả 1, tức `EPERM`:

```bash
objdump -d --no-show-raw-insn --start-address=0x9814d --stop-address=0x9816c /lib/x86_64-linux-gnu/libc.so.6 | grep -E 'mov +\$0xa0|call' | tr -s '\t' ' '
# -> 98154: mov $0xa0,%edx
# -> 98167: call 39e50 <__assert_fail>
objdump -d --no-show-raw-insn --start-address=0x99b1c --stop-address=0x99b33 /lib/x86_64-linux-gnu/libc.so.6 | tail -n 6 | tr -s '\t' ' '
# -> 99b1c: mov %fs:0x2d0,%edx
# -> 99b24: cmp %edx,0x8(%rdi)
# -> 99b27: jne 99aef <__pthread_mutex_unlock@GLIBC_2.2.5+0xbf>
# -> 99b29: cmpl $0x0,(%rdi)
# -> 99b2c: je 99aef <__pthread_mutex_unlock@GLIBC_2.2.5+0xbf>
# -> 99b2e: jmp 99a4c <__pthread_mutex_unlock@GLIBC_2.2.5+0x1c>
objdump -d --no-show-raw-insn --start-address=0x99aef --stop-address=0x99af4 /lib/x86_64-linux-gnu/libc.so.6 | tail -n 1 | tr -s '\t' ' '
# -> 99aef: mov $0x1,%eax
```

Không có system call, không có lệnh nguyên tử: phép kiểm tra chỉ là hai lần đọc bộ nhớ (TID và `__owner`) cộng một phép so sánh, nằm trên đường nhanh; unlock thêm một lần đọc `__lock` (`cmpl $0x0,(%rdi)`, tức `lll_islocked`).

Ngoài phép kiểm tra đó, ERRORCHECK còn trả thêm các phép so type: nó là nhánh `else` cuối cùng, cả trong lock (sau các phép so ở dòng 88, 97, 108 và 133) lẫn trong unlock (dòng 57, 74, 80 và 92), nên mỗi lần gọi phải so type với NORMAL, elision, RECURSIVE và ADAPTIVE trước, rồi còn `assert` type một lần nữa (dòng 160 của lock, dòng 98 của unlock).

### 5.3. TID và kernel

glibc đọc TID mà không hỏi kernel, và kernel không biết mutex nào là ERRORCHECK.

`THREAD_GETMEM (THREAD_SELF, tid)` đọc trường `tid` của `struct pthread` ([`nptl/descr.h` dòng 173](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/descr.h;hb=glibc-2.35#l173)), tức khối quản lý thread mà thanh ghi FS trỏ tới: một lệnh `mov`, không hỏi kernel. Giá trị trong trường đó do kernel cấp, ghi vào lúc thread ra đời:

| Thread | Cách TID vào `struct pthread` | Nguồn glibc 2.35 |
|---|---|---|
| Main thread | giá trị trả về của `set_tid_address()` lúc khởi động | [`dl-tls_init_tp.c` dòng 75](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/nptl/dl-tls_init_tp.c;hb=glibc-2.35#l75) |
| Thread tạo bằng `pthread_create()` | kernel ghi qua `CLONE_PARENT_SETTID` của `clone3()` | [`pthread_create.c` dòng 279-290](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_create.c;hb=glibc-2.35#l279) |
| Thread duy nhất của process con sau `fork()` | kernel ghi qua `CLONE_CHILD_SETTID` | [`arch-fork.h` dòng 37](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/unix/sysv/linux/arch-fork.h;hb=glibc-2.35#l37) |

Đây cũng là TID mà `gettid()` trả về và `ps -L` hiện ở cột `LWP` (mục 7 của [lwp.md](../../../thread/lwp/lwp.md)); flag `CLONE_PARENT_SETTID` đo được bằng `strace` ở mục 4 của [posix_thread.md](../../../thread/posix_thread/posix_thread.md).

Kernel không hề biết mutex này là ERRORCHECK: phép kiểm tra nằm trọn trong user space, và `__owner` là dữ liệu riêng của glibc. Khi có tranh chấp, ERRORCHECK đi đúng đường futex của NORMAL (`goto simple`), nên phần chờ trong kernel giống hệt mục 3 và mục 6 của [mutex.md](../../mutex.md). Chỉ robust mutex và priority-inheritance mutex mới đặt TID vào chính futex word để kernel đọc được ([`pthread_mutex_lock.c` dòng 213-215 và 415-420](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_lock.c;hb=glibc-2.35#l213)); đó là chuyện của [robust.md](../robust/robust.md) và [priority.md](../priority/priority.md).

## 6. Chi phí lock và unlock

[`code/bench.cpp`](code/bench.cpp) đo một cặp `pthread_mutex_lock()` + `pthread_mutex_unlock()` trên mutex không ai tranh, 10 triệu lần, lấy lần nhanh nhất trong 5 vòng. Nó đo hai lần: trước khi process tạo thread nào, rồi sau khi đã tạo và join một thread. Chạy ghim vào CPU 2 (P-core) bằng `taskset`:

```bash
g++ -std=c++17 -O2 -pthread code/bench.cpp -o /tmp/bench && taskset -c 2 /tmp/bench
# -> single-threaded  NORMAL  2.45 ns   ERRORCHECK  5.68 ns
# -> multi-threaded   NORMAL 11.32 ns   ERRORCHECK 12.98 ns
```

Lúc đo, máy còn chạy các job khác, nên mỗi lần chỉ chạy khi CPU được ghim đang rảnh (với CPU 2 thì cả CPU 1, hyper-thread cùng core với nó). Lặp 5 lần trên CPU 2 và 3 lần trên CPU 14 (E-core, `taskset -c 14`), khoảng giá trị đo được; cột chênh lệch tính trong từng lần chạy:

| Trạng thái process | CPU | NORMAL (ns) | ERRORCHECK (ns) | Chênh lệch (ns) |
|---|---|---:|---:|---:|
| Chưa tạo thread nào | 2 (P-core) | 2.42-2.56 | 5.47-5.73 | 3.05-3.22 |
| Đã tạo một thread | 2 (P-core) | 11.29-11.60 | 12.89-13.29 | 1.58-1.74 |
| Chưa tạo thread nào | 14 (E-core) | 4.23-4.28 | 6.61-6.73 | 2.34-2.45 |
| Đã tạo một thread | 14 (E-core) | 14.30-15.53 | 17.40-19.00 | 2.66-3.47 |

Số tuyệt đối dao động theo mức bận của máy: 5 lần chạy trước đó trên CPU 2, không chờ CPU rảnh (load average lúc đó khoảng 4), cho NORMAL 12.03-14.75 ns và ERRORCHECK 13.79-16.63 ns ở trạng thái đã có thread. Chênh lệch giữa hai type khi đó là 1.76-2.55 ns, vẫn quanh 2 ns.

Đọc kết quả:

- **Con số thật là dòng "đã tạo một thread"**: ERRORCHECK tốn thêm khoảng 2 ns mỗi cặp lock/unlock trên P-core (1.58-1.74 ns khi CPU rảnh) và khoảng 3 ns trên E-core (2.66-3.47 ns). Đó là giá của các phép so type để tới nhánh ERRORCHECK, cộng việc đọc TID, so với `__owner` và kiểm `lll_islocked` (mục 5.2); số lệnh nguyên tử thì bằng NORMAL.
- **Đo trong process chưa có thread nào cho số sai.** glibc 2.35 bỏ qua lệnh nguyên tử khi process chỉ có một thread: `lll_mutex_lock_optimized()` ghi thẳng `__lock = 1` ([`pthread_mutex_lock.c` dòng 34-49](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_lock.c;hb=glibc-2.35#l34)) và unlock ghi thẳng `__lock = 0` ([`pthread_mutex_unlock.c` dòng 32-44](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_unlock.c;hb=glibc-2.35#l32)) khi `SINGLE_THREAD_P`, tức cờ `header.multiple_threads` của thread bằng 0 ([`single-thread.h` dòng 35-37](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/unix/sysv/linux/single-thread.h;hb=glibc-2.35#l35)). Cờ này bật ở lần `pthread_create()` đầu tiên ([`pthread_create.c` dòng 885](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_create.c;hb=glibc-2.35#l885)) và vẫn bật sau khi thread đó đã join xong, như lần đo thứ hai cho thấy. Ở chế độ một thread, NORMAL rẻ tới mức các lệnh thêm của ERRORCHECK (mục 5.2) làm nó chậm hơn gấp đôi trên P-core, dù về tuyệt đối vẫn chỉ vài ns.
- **Khi có tranh chấp**, thời gian bị chi phối bởi futex và việc chờ (mục 6 của [mutex.md](../../mutex.md)); phần ERRORCHECK thêm vào vẫn chỉ là mấy lệnh trên đường nhanh, mỗi lần gọi một lần.

## 7. Ứng dụng trong debug

### 7.1. Lớp bọc `CheckedMutex`

glibc không có cách bật ERRORCHECK cho mọi mutex từ bên ngoài (mục 5.1), và C++ không có mutex kiểm lỗi (mục 3.1), nên cách thực tế là bọc `pthread_mutex_t` loại ERRORCHECK thành một class có `lock()`/`unlock()`/`try_lock()`, dùng được với `std::lock_guard` và `std::unique_lock` (RAII, mục 4 của [mutex.md](../../mutex.md)), rồi chọn kiểu theo `NDEBUG`. Phần chính của [`code/debug_mutex.cpp`](code/debug_mutex.cpp):

```cpp
#include <pthread.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <system_error>

class CheckedMutex {
public:
    CheckedMutex() {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
        pthread_mutex_init(&mutex_, &attr);
        pthread_mutexattr_destroy(&attr);
    }

    ~CheckedMutex() {
        pthread_mutex_destroy(&mutex_);
    }

    CheckedMutex(const CheckedMutex&) = delete;
    CheckedMutex& operator=(const CheckedMutex&) = delete;

    void lock() {
        const int code = pthread_mutex_lock(&mutex_);
        if (code != 0) {
            throw std::system_error(code, std::generic_category(), "CheckedMutex::lock");
        }
    }

    bool try_lock() {
        return pthread_mutex_trylock(&mutex_) == 0;
    }

    void unlock() {
        const int code = pthread_mutex_unlock(&mutex_);
        if (code != 0) {
            std::fprintf(stderr, "CheckedMutex::unlock: %s\n", std::strerror(code));
            std::abort();
        }
    }

private:
    pthread_mutex_t mutex_;
};

#ifdef NDEBUG
using AppMutex = std::mutex;
#else
using AppMutex = CheckedMutex;
#endif
```

`lock()` ném `std::system_error` giống cách `std::mutex::lock()` xử lý mã lỗi (mục 3.1). `unlock()` thì gọi `std::abort()`, vì nó chạy trong destructor của `std::lock_guard`, nơi ném exception sẽ gọi `std::terminate()`. Chương trình còn có class `Account` với lỗi tự deadlock kinh điển: `Deposit()` giữ khóa rồi gọi `Log()`, mà `Log()` lại khóa cùng mutex. Build debug và build release:

```bash
g++ -std=c++17 -O2 -pthread code/debug_mutex.cpp -o /tmp/debug_mutex && /tmp/debug_mutex; echo "exit status: $?"
# -> caught std::system_error: CheckedMutex::lock: Resource deadlock avoided
# -> exit status: 1
g++ -std=c++17 -O2 -DNDEBUG -pthread code/debug_mutex.cpp -o /tmp/release_mutex
timeout 2 /tmp/release_mutex; echo "exit status: $?"
# -> exit status: 124
```

Bản release treo im lặng; bản debug báo lỗi ngay ở lần khóa thứ hai. Trong debugger, `catch throw` dừng đúng chỗ đó với cả stack:

```bash
g++ -std=c++17 -g -O0 -pthread code/debug_mutex.cpp -o /tmp/debug_mutex_g
gdb -q -batch -ex 'catch throw' -ex run -ex bt /tmp/debug_mutex_g 2>&1 | awk '/^#/{print $1, $4, $NF}'
# -> #0 __cxa_throw /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #1 CheckedMutex::lock code/debug_mutex.cpp:38
# -> #2 std::lock_guard<CheckedMutex>::lock_guard /usr/include/c++/11/bits/std_mutex.h:229
# -> #3 Account::Log code/debug_mutex.cpp:74
# -> #4 Account::Deposit code/debug_mutex.cpp:69
# -> #5 main code/debug_mutex.cpp:85
```

Frame `#3` và `#4` chỉ thẳng lỗi: `Log()` khóa lại trong lúc `Deposit()` đang giữ khóa. Trong CI, cùng lỗi đó làm test fail ngay thay vì treo tới khi hết thời gian chờ.

### 7.2. Kiểm tra mã lỗi

Code dùng ERRORCHECK phải kiểm tra mã trả về.

ERRORCHECK báo lỗi bằng giá trị trả về, không chặn gì cả. Code bỏ qua giá trị đó còn tệ hơn dùng mutex thường. [`code/ignored_return.cpp`](code/ignored_return.cpp) giả lập một hàm ngoài khóa, gọi một hàm trong cũng khóa và unlock, rồi cho một thread khác thử vào:

```bash
g++ -std=c++17 -O2 -pthread code/ignored_return.cpp -o /tmp/ignored_return && /tmp/ignored_return
# -> outer lock             ->  0 (Success)
# -> inner lock             -> 35 (Resource deadlock avoided)
# -> inner unlock           ->  0 (Success)
# -> other thread trylock   ->  0 (Success)
# -> other thread unlock    ->  0 (Success)
# -> outer unlock           ->  1 (Operation not permitted)
```

Lần khóa trong thất bại (`EDEADLK`) nhưng code vẫn chạy tiếp, và lần unlock trong là hợp lệ vì thread vẫn đang là chủ: mutex mở ra trong khi hàm ngoài còn ở giữa critical section. Thread khác `trylock` được ngay, tức loại trừ lẫn nhau đã vỡ. Cuối cùng unlock ngoài nhận `EPERM`, cũng bị bỏ qua. Với mutex thường, cùng lỗi này chỉ làm chương trình treo: dễ thấy hơn nhiều.

> Dùng ERRORCHECK thì mọi lời gọi lock/unlock phải đi qua chỗ kiểm tra mã trả về, như `CheckedMutex` ở mục 7.1. Kết hợp với RAII còn có thêm một lợi ích: `lock()` ném exception thì `std::lock_guard` không được tạo, nên không có lần unlock nào sai theo.

### 7.3. So với DRD, Helgrind và ThreadSanitizer

DRD, Helgrind và ThreadSanitizer theo dõi chương trình lúc chạy, không cần đổi kiểu mutex. Thử chúng trên đúng lỗi khóa lại `std::mutex` của mục 3.1 (`/tmp/relock std`):

```bash
timeout 10 valgrind --tool=drd /tmp/relock std 2>&1 | grep -oE 'Recursive locking not allowed.*'
# -> Recursive locking not allowed: mutex 0x1ffefff380, recursion count 1, owner 1.
timeout 10 valgrind --tool=helgrind /tmp/relock std 2>&1 | grep -oE 'Attempt to re-lock.*|Exiting thread still holds.*'
# -> Exiting thread still holds 1 lock
g++ -std=c++17 -g -O1 -fsanitize=thread -pthread code/relock.cpp -o /tmp/relock_tsan
timeout 5 setarch "$(uname -m)" -R /tmp/relock_tsan std; echo "exit status: $?"
# -> first lock: done
# -> exit status: 124
```

`setarch -R` tắt ASLR cho riêng lần chạy này vì ThreadSanitizer của GCC 11 không chạy được trên kernel 6.8 với ASLR đầy đủ (mục 6.1 của [thread.md](../../../thread/thread.md)).

| Công cụ | Cần gì | Kết quả với `relock std` trên máy này |
|---|---|---|
| ERRORCHECK, bọc như mục 7.1 | đổi kiểu mutex trong code | `EDEADLK` thành exception ngay ở lần khóa thứ hai |
| Valgrind DRD 3.18.1 | chạy dưới `valgrind --tool=drd` | báo `Recursive locking not allowed`, rồi vẫn treo |
| Valgrind Helgrind 3.18.1 | chạy dưới `valgrind --tool=helgrind` | treo; chỉ báo `Exiting thread still holds 1 lock` lúc bị `timeout` giết |
| ThreadSanitizer, GCC 11 | build lại với `-fsanitize=thread` | treo, không báo gì |

Các công cụ này mạnh ở chỗ khác: ThreadSanitizer và Helgrind bắt data race, thứ ERRORCHECK không thể thấy (mục 2). Còn với lỗi dùng sai một mutex, ERRORCHECK có mặt trong mọi lần chạy bản build debug mà không cần công cụ nào.

## 8. Phạm vi áp dụng

Cách chọn loại mutex nói chung ở mục 8 của [mutex.md](../../mutex.md). Riêng ERRORCHECK:

Nên dùng:

- **Bản build debug, unit test, CI** của code có mutex: bật ERRORCHECK qua một kiểu bọc như mục 7.1. Lỗi khóa lại hay unlock sai thread hiện ra thành exception có stack, thay vì test treo tới hết giờ.
- **Code gọi pthread trực tiếp và đã kiểm tra mã trả về**: có thể giữ ERRORCHECK cả trong release, vì khi không tranh chấp nó chỉ tốn thêm khoảng 2-3 ns mỗi cặp lock/unlock (mục 6).
- **Code dùng condition variable**: `pthread_cond_wait()` trả `EPERM` khi quên giữ mutex, thay vì hành vi không xác định (mục 4.1).

Không nên dùng:

- **Khi cần khóa lồng có chủ đích**: dùng RECURSIVE ([recursive.md](../recursive/recursive.md)), hoặc tốt hơn là tách phần "đã giữ khóa" thành hàm riêng.
- **Khi code bỏ qua mã trả về**: ERRORCHECK biến một deadlock dễ thấy thành vỡ loại trừ lẫn nhau âm thầm (mục 7.2).
- **Khi một thread lock và thread khác unlock có chủ đích**: không type mutex POSIX nào cho phép điều đó (với NORMAL là hành vi không xác định, với ERRORCHECK là `EPERM`); dùng semaphore.
- **Với mutex mà child handler của `pthread_atfork()` unlock**: process con nhận `EPERM` và giữ mutex khóa mãi (mục 4.2).
- **Để phát hiện thread chủ đã chết**: ERRORCHECK không thấy, dùng robust mutex (mục 4.1).
- **Để tìm data race hay deadlock giữa nhiều thread**: dùng ThreadSanitizer, Helgrind hay DRD (mục 7.3).

## 9. Quan hệ với các loại mutex khác

| Loại | Khác hay giống ERRORCHECK ở đâu |
|---|---|
| [normal](../../mutex.md) | Cùng đường futex và cũng ghi `__owner`, chỉ thiếu phép so sánh: khóa lại thì treo, thread khác unlock thì mở khóa thật (mục 4.1) |
| [recursive](../recursive/recursive.md) | Cùng phép so `__owner` với TID, nhưng khi trùng thì tăng `__count` thay vì trả `EDEADLK`; unlock bởi thread không phải chủ cũng trả `EPERM` ([`pthread_mutex_unlock.c` dòng 84-85](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_unlock.c;hb=glibc-2.35#l84)) |
| [timed_mutex](../timed_mutex/timed_mutex.md) | `pthread_mutex_timedlock()` trên ERRORCHECK trả `EDEADLK` ngay thay vì chờ hết hạn (mục 4.1) |
| [robust](../robust/robust.md) | Kết hợp được với ERRORCHECK. Robust mutex thuộc mọi type đều trả `EPERM` khi thread không phải chủ unlock ([`pthread_mutex_unlock.c` dòng 139-145](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_unlock.c;hb=glibc-2.35#l139)), và còn phát hiện được chủ chết, việc ERRORCHECK không làm |
| [process_shared_mutex](../process_shared_mutex/process_shared_mutex.md) | Kết hợp được: bit 128 của `__kind`, đo được `__kind=130` (mục 5.1) |
| [priority](../priority/priority.md) | Kết hợp được: glibc có sẵn `PTHREAD_MUTEX_PI_ERRORCHECK_NP` và `PTHREAD_MUTEX_PP_ERRORCHECK_NP` (`pthreadP.h` dòng 87-88, 104-105) |
| [adaptive](../adaptive/adaptive.md) | Là một giá trị type khác (3), nên không cộng với ERRORCHECK được; unlock của nó đi thẳng vào nhánh NORMAL, không kiểm tra chủ ([`pthread_mutex_unlock.c` dòng 92-94](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_unlock.c;hb=glibc-2.35#l92)) |
| [shared_mutex](../shared_mutex/shared_mutex.md) | `pthread_rwlock_t` của glibc luôn so TID của writer và trả `EDEADLK` khi writer khóa lại, không cần đặt type; vì thế `std::shared_mutex` ném exception còn `std::mutex` thì treo (mục 3.1) |
| [spinlock](../spinlock/spinlock.md) | `pthread_spinlock_t` chỉ là `volatile int` (`bits/pthreadtypes.h` dòng 103), không có chỗ lưu chủ nên không thể kiểm như ERRORCHECK |

## 10. Ca thực tế

Bảng dưới gom các chỗ trong code thật đặt type ERRORCHECK hoặc tự cài lại phép kiểm thread chủ của nó, kể cả ba chỗ trong MDD: hai lỗi thật đúng loại ERRORCHECK bắt được và một trường thread chủ tự viết.

| Dự án | Chỗ dùng | Giải quyết việc gì |
|---|---|---|
| Chromium, `base::Lock` | [`base/synchronization/lock_impl_posix.cc` dòng 120-126](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl_posix.cc#L120-L126) | Trên POSIX, mọi `base::Lock` là ERRORCHECK khi không định nghĩa `NDEBUG`, và mọi mã trả về đều qua `DCHECK`: thread chủ khóa lại thì chương trình dừng ngay thay vì treo (mục 10.1) |
| ros2_control, `realtime_tools` | [`realtime_tools/mutex.hpp` dòng 171-175](https://github.com/ros-controls/realtime_tools/blob/5.4.0/realtime_tools/include/realtime_tools/mutex.hpp#L171-L175) | Mutex cho thread thời gian thực (real-time), ERRORCHECK cả trong release: `EDEADLK` thành exception `Deadlock detected` thay vì vòng điều khiển (control loop) của robot đứng im (mục 10.2) |
| MariaDB, `safe_mutex` | [`mysys/thr_mutex.c` dòng 247-263](https://github.com/MariaDB/server/blob/mariadb-10.11.6/mysys/thr_mutex.c#L247-L263) | Bản build debug (trừ Windows) cho mỗi `mysql_mutex_t` chứa một `safe_mutex_t`, lưu thread chủ cùng file và dòng của lần khóa gần nhất: khóa lại, kể cả bằng `trylock` (khác mục 4.1), unlock mutex đang mở hay mutex của thread khác đều in cả hai chỗ rồi `abort()`. Mutex nội bộ `global` của nó là ERRORCHECK khi có macro `PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP` của mục 3.3 ([`include/my_pthread.h` dòng 636-641](https://github.com/MariaDB/server/blob/mariadb-10.11.6/include/my_pthread.h#L636-L641)) |
| MSVC STL, `std::mutex` | [`stl/src/mutex.cpp` dòng 124-133](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp#L124-L133) | Lưu ID thread chủ và bộ đếm cạnh SRWLOCK: thread chủ khóa lại thì `lock()` ném `resource_deadlock_would_occur` ([`stl/inc/mutex` dòng 51-55](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L51-L55)), trong khi cùng code đó treo với libstdc++ (mục 3.1). Unlock sai chủ chỉ bị bắt ở debug runtime ([dòng 149-152](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp#L149-L152)) |
| Abseil, `absl::Mutex` | [`absl/synchronization/mutex.cc` dòng 1277-1288](https://github.com/abseil/abseil-cpp/blob/20260817.0/absl/synchronization/mutex.cc#L1277-L1288) | Khi không định nghĩa `NDEBUG`, mỗi thread có một bảng các mutex nó đang giữ: unlock mutex mình không giữ thì dừng với `thread releasing lock it does not hold`; khóa lại bị phép phát hiện deadlock báo `Potential Mutex deadlock` và mặc định dừng trước khi kịp treo. Phép này còn bắt sai thứ tự khóa (lock ordering) giữa nhiều mutex, việc ERRORCHECK không làm (mục 2) |
| Chromium, PartitionAlloc | [`partition_alloc/partition_lock.h` dòng 51-61](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_lock.h#L51-L61) | Lock của bộ cấp phát bộ nhớ (memory allocator) không dựa vào `DCHECK` của `base::Lock` (mục 10.1), vì in thông báo lỗi cũng cấp phát, tức gọi lại vào chính lock đang giữ, và trên Linux thì treo. Khi bật `DCHECK` hoặc cờ `ENABLE_PARTITION_LOCK_REENTRANCY_CHECK`, nó tự lưu thread chủ và so *trước khi* chặn, như glibc so `__owner` trước khi khóa futex (mục 5.2); trùng thì crash ngay, không in gì |
| PostgreSQL, LWLock | [`src/backend/storage/lmgr/lwlock.c` dòng 1810-1821](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/storage/lmgr/lwlock.c#L1810-L1821) | Mỗi process backend ghi các LWLock nó đang giữ vào mảng `held_lwlocks[]`, vốn để `LWLockReleaseAll()` nhả hết khóa sau một lỗi. Nhờ mảng đó, nhả một khóa không có trong mảng là lỗi `lock %s is not held`, tức phép kiểm `EPERM`, có cả trong release |
| MDD, `mdd-drive-lcd` | `mdd-drive-lcd/wshandler.h` dòng 53-58 và 67-71, commit `25b567d3` | Lỗi thật: `QueryScan` khóa một lần, unlock hai lần; ERRORCHECK sẽ trả `EPERM` ở lần thứ hai (mục 10.3) |
| MDD, `mdd-drive-lcd` | `mdd-drive-lcd/mvpUi.h` dòng 37-39 và 76-100, commit `bd72a415` | Trường thread chủ tự cài `stateOwner`: khi handler ném exception, khóa chỉ được nhả nếu thread đang gọi là chủ (mục 10.3) |
| MDD, `mdd-drive-backend` | `mdd-drive-backend/FSM/FSM.h` dòng 35 và 53-58, commit `e999a663` | Lỗi thật trong FD-2126: đổi `std::lock_guard<std::recursive_mutex>` thành `std::unique_lock<std::mutex>` rồi gọi thêm `guard.lock()`. Cờ `_M_owns` của `unique_lock` đã bật từ constructor nên mọi request của FSM ném `resource_deadlock_would_occur` (mục 3.1); commit `fbd42e34` hôm sau xóa dòng đó. Đây là cờ của đối tượng lock, không phải phép kiểm của mutex: hai `unique_lock` khác nhau trên cùng mutex trong cùng thread vẫn treo |

ERRORCHECK hiếm trong code thật. Code của chính Chromium chỉ đặt nó ở đúng một file, và chỉ khi không định nghĩa `NDEBUG`; trong sáu thư viện lớn được dò (Abseil, Folly, LLVM, Boost.Interprocess, Qt, CPython) không thấy thư viện nào đặt type này; code MDD và Toolkit cũng không có mutex ERRORCHECK nào. Các lý do đều đã gặp trong note: `std::mutex` không cho chọn type (mục 3.1), mã lỗi chỉ có ích khi mọi lời gọi đều được kiểm (mục 7.2), và nhiều dự án trong bảng tự cài phép kiểm thread chủ để làm được nhiều hơn ERRORCHECK: in file và dòng của lần khóa trước (MariaDB), hay bắt sai thứ tự khóa giữa nhiều mutex (MariaDB, Abseil), thứ ERRORCHECK không thấy (mục 2).

### 10.1. Chromium `base::Lock`

Trên POSIX, `base::Lock` của Chromium là ERRORCHECK trong bản build debug.

Mọi `base::Lock` của Chromium trên POSIX là một `pthread_mutex_t`, và constructor chọn type theo `NDEBUG`, đúng cách ở mục 7.1 ([`lock_impl_posix.cc` dòng 120-126](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl_posix.cc#L120-L126)):

```cpp
#ifndef NDEBUG
  // In debug, setup attributes for lock error checking.
  rv = pthread_mutexattr_settype(&mta, PTHREAD_MUTEX_ERRORCHECK);
  DCHECK_EQ(rv, 0) << ". " << SystemErrorCodeToString(rv);
#endif
  rv = pthread_mutex_init(&native_handle_, &mta);
  DCHECK_EQ(rv, 0) << ". " << SystemErrorCodeToString(rv);
```

Mã trả về của trylock, unlock và lock cũng đều qua `DCHECK` ([dòng 84-91](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl_posix.cc#L84-L91) và [dòng 144-145](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl_posix.cc#L144-L145)), nên không rơi vào bẫy của mục 7.2. Khi thread chủ khóa lại, `Lock()` thử `Try()` trước ([`lock_impl.h` dòng 107-119](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl.h#L107-L119)): `pthread_mutex_trylock()` trả `EBUSY`, và `DCHECK` của `Try()` chấp nhận `EBUSY` vì đó cũng là kết quả bình thường khi thread khác giữ khóa. Như mục 4.1, `trylock` không phân biệt được hai trường hợp này; phải tới `pthread_mutex_lock()` mới có `EDEADLK`, và `DCHECK_EQ(rv, 0)` làm chương trình dừng. Điểm cần để ý: công tắc là `NDEBUG` chứ không phải `DCHECK_IS_ON()`, nên bản release có bật `DCHECK` vẫn dùng mutex thường, và khóa lại ở đó thì treo như cột NORMAL của bảng mục 4.1.

### 10.2. ros2_control `realtime_tools`

`realtime_tools` giữ ERRORCHECK cả trong bản release.

`realtime_tools` của ros2_control dựng mutex cho thread thời gian thực với type `PTHREAD_MUTEX_ERRORCHECK` ([`mutex.hpp` dòng 43-46](https://github.com/ros-controls/realtime_tools/blob/5.4.0/realtime_tools/include/realtime_tools/mutex.hpp#L43-L46)), thêm priority inheritance và, trên Linux, robust: các thuộc tính kết hợp được như mục 9. Không có `#ifdef NDEBUG` nào, nên ERRORCHECK có mặt cả trong release, đúng trường hợp code gọi pthread trực tiếp và kiểm tra mã trả về ở mục 8. `lock()` đổi `EDEADLK` thành exception như `CheckedMutex::lock()` ở mục 7.1, để vòng điều khiển của robot không đứng im:

```cpp
    } else if (res == EDEADLK) {
      throw std::system_error(res, std::system_category(), "Deadlock detected");
    } else {
      throw std::runtime_error(std::string("Failed to lock mutex : ") + std::strerror(res));
    }
```

Đây là mutex mặc định của `RealtimeThreadSafeBox` ([`realtime_thread_safe_box.hpp` dòng 43-50](https://github.com/ros-controls/realtime_tools/blob/5.4.0/realtime_tools/include/realtime_tools/realtime_thread_safe_box.hpp#L43-L50)), kiểu mà code ros2_control dùng để chuyển dữ liệu giữa thread thời gian thực và thread thường; trên Windows, `mutex.hpp` báo `#error` và kiểu đó quay về `std::mutex`. Hai chỗ đáng học. Thứ nhất, `unlock()` là `noexcept` và chỉ in lỗi ra `std::cerr` ([dòng 178-185](https://github.com/ros-controls/realtime_tools/blob/5.4.0/realtime_tools/include/realtime_tools/mutex.hpp#L178-L185)): unlock sai chủ chỉ để lại một dòng log, mutex vẫn khóa (mục 4.1) còn code gọi chạy tiếp, khác `CheckedMutex::unlock()` gọi `abort()`. Thứ hai, `try_lock()` cũng xử lý `EDEADLK` ([dòng 209-210](https://github.com/ros-controls/realtime_tools/blob/5.4.0/realtime_tools/include/realtime_tools/mutex.hpp#L209-L210)). Với ERRORCHECK thuần trên glibc, nhánh đó không bao giờ chạy vì `trylock` của thread chủ trả `EBUSY` (mục 4.1); nhưng glibc 2.35 xử lý mutex robust và mutex priority inheritance ở nhánh riêng, và ở đó thread chủ gọi `trylock` nhận `EDEADLK` ([`pthread_mutex_trylock.c` dòng 132-142](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_trylock.c;hb=glibc-2.35#l132) cho robust, [dòng 240-248](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_trylock.c;hb=glibc-2.35#l240) cho priority inheritance, nhánh mà mutex của `realtime_tools` đi qua trên Linux).

### 10.3. MDD `QueryScan`

Trong submodule `mdd-drive-lcd`, ở commit `25b567d3`, `QueryScan` (`mdd-drive-lcd/wshandler.h` dòng 40) khóa `stateAcquire`, một `std::mutex` (`mdd-drive-lcd/mvpUi.h` dòng 34), một lần qua `LockState()`, nhưng gọi `UnlockState()` hai lần mỗi khi trạng thái hiện tại không phải `ScanProgress` hay `GenSupportPackage` (dòng 53-71, bỏ phần đối số JSON ở giữa):

```cpp
    MVPUI::Instance().LockState();
    if (MVPUI::Instance().CurrentState() != MDDScenarior::ScanProgress &&
            MVPUI::Instance().CurrentState() != MDDScenarior::GenSupportPackage) {
        if (MVPUI::Instance().CurrentState() != MDDScenarior::Confirm &&
                MVPUI::Instance().CurrentState() != MDDScenarior::Cancelling) {
            MVPUI::Instance().ChangeState(MDDScenarior::ScanProgress, json11::Json::object{
...
                    false, true);
        }
        MVPUI::Instance().UnlockState();
    }
    MVPUI::Instance().UnlockState();
```

`std::mutex` trên Linux là mutex thường (mục 3.1), nên lần unlock thứ hai không báo gì: nếu lúc đó mutex đang mở thì `__nusers` quay vòng, còn nếu thread khác vừa khóa thì lần unlock này mở luôn khóa của thread đó (mục 4.1). Lỗi có từ commit đầu tiên của file trong repo này (`8dc3069`, 2024-08-07), và chỉ được tìm ra khi QA review bản đầu của FD-7756.1, ghi là Blocker: hành vi không xác định ở lần `QueryScan` đầu tiên của mọi lần scan (commit sửa `57c2b180`, 2026-09-21). Nếu `stateAcquire` là mutex ERRORCHECK bọc như `CheckedMutex` ở mục 7.1, lần unlock ở dòng 71 nhận `EPERM` và bản debug dừng ngay tại đó.

Cách sửa không đổi type mutex mà xóa hẳn loại lỗi này: cả bảy cặp `LockState()`/`UnlockState()` viết tay trong `wshandler.h` được thay bằng scope guard `MVPUI::StateGuard` (`mdd-drive-lcd/mvpUi.h` dòng 60-66 ở commit `bd72a415`), tức RAII như mục 7.2 khuyên: mỗi lần khóa có đúng một lần mở trên mọi đường ra. Cùng commit đó thêm `stateOwner`, trường thread chủ tự cài giống `__owner` của glibc (mục 5.1): `LockState()` ghi `std::this_thread::get_id()`, và khi handler ném exception, catch-all của dispatcher gọi `ReleaseStateIfHeldByThisThread()`, hàm chỉ unlock nếu thread đang gọi đúng là chủ (dòng 92-100). Nhưng `UnlockState()` không so chủ, nên đây mới là một nửa ERRORCHECK, vốn so `__owner` ở mọi lần unlock (mục 5.2). Commit message cũng ghi: khi đã có `stateOwner`, lần unlock thừa của `QueryScan` có thể nhả khóa mà thread khác vừa lấy và xóa luôn `stateOwner` của thread đó.

## 11. Sai lầm thường gặp

- **Bật ERRORCHECK nhưng không kiểm tra mã trả về.** Lần khóa lồng thất bại âm thầm, lần unlock bên trong mở luôn khóa của hàm ngoài, và thread khác vào được critical section (mục 7.2).
- **Nghĩ `std::mutex` có chế độ kiểm lỗi, hoặc `_GLIBCXX_DEBUG` sẽ bật nó.** libstdc++ luôn khởi tạo `std::mutex` là NORMAL và bỏ qua mã trả về của unlock; bản `_GLIBCXX_DEBUG` vẫn treo khi khóa lại (mục 3.1).
- **Tin `std::unique_lock` bắt được tự deadlock.** Nó chỉ kiểm cờ của chính nó; hai `std::lock_guard` lồng nhau trên cùng một mutex không bị phát hiện (mục 3.1).
- **Chờ `trylock` của thread chủ trả `EDEADLK`.** Với ERRORCHECK thuần, nó trả `EBUSY` như với mọi thread khác; chỉ `lock` và `timedlock` mới trả `EDEADLK` (mục 4.1). Mutex ERRORCHECK bật thêm robust hoặc priority inheritance thì khác: `trylock` cũng trả `EDEADLK` (mục 10.2).
- **Nghĩ unlock từ thread khác trên mutex thường sẽ báo lỗi.** glibc trả `0` và mở khóa thật: thread kia `trylock` được ngay và vào critical section trong khi thread chủ vẫn tưởng mình đang giữ khóa (mục 4.1).
- **Unlock trong child handler của `pthread_atfork()` với mutex ERRORCHECK.** Thread của process con có TID mới, unlock nhận `EPERM` và mutex khóa vĩnh viễn trong process con (mục 4.2).
- **Đo chi phí mutex trong chương trình chưa tạo thread nào.** glibc bỏ lệnh nguyên tử khi process chỉ có một thread, nên số đo nhỏ hơn thực tế nhiều lần (mục 6).
- **Mong ERRORCHECK phát hiện thread chủ đã chết.** Thread khác vẫn chờ như với mutex thường; việc đó cần robust mutex (mục 4.1).
- **Dùng `PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP` trong file C mà không định nghĩa `_GNU_SOURCE`.** Macro chỉ có dưới `__USE_GNU`; g++ tự định nghĩa nó, gcc với file C thì không (mục 3.3).
- **Nghĩ ERRORCHECK bắt được data race hay deadlock giữa nhiều thread.** Nó chỉ so `__owner` với TID của thread đang gọi (mục 2, 5.2).

## 12. Tóm tắt nhanh (cheat sheet)

- **ERRORCHECK là một type của mutex POSIX, giá trị `2` trong glibc**: thread chủ khóa lại trả `EDEADLK`, thread không phải chủ unlock hoặc unlock mutex đang mở trả `EPERM`, `pthread_cond_wait()` khi không giữ mutex trả `EPERM`.
- **Tạo**: `pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK)` rồi `pthread_mutex_init(&m, &attr)`; hoặc `PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP` của glibc (cần `_GNU_SOURCE`, g++ có sẵn).
- **C++ không có loại tương đương**: `std::mutex` là NORMAL, kể cả với `_GLIBCXX_DEBUG`. Muốn có thì bọc pthread và chọn kiểu theo `NDEBUG`.
- **`trylock` của thread chủ trả `EBUSY`**, không phải `EDEADLK`, trừ khi mutex bật thêm robust hoặc priority inheritance (mục 10.2); `timedlock` thì trả `EDEADLK` ngay.
- **Cài đặt glibc**: mọi mutex đều lưu TID chủ ở `__owner` (offset 8); ERRORCHECK thêm `mov %fs:0x2d0`, một phép so với `__owner` và vài phép so type để tới nhánh của nó, không thêm system call hay lệnh nguyên tử. Kernel không biết gì về chuyện này.
- **Chi phí**: khoảng 2 ns (P-core) tới 3 ns (E-core) mỗi cặp lock/unlock không tranh chấp trên máy này; đo sau khi process đã có thread, nếu không glibc bỏ lệnh nguyên tử và số đo sai.
- **Phải kiểm tra mã trả về**: bỏ qua `EDEADLK` biến deadlock thành vỡ loại trừ lẫn nhau âm thầm.
- **Không phát hiện**: thread chủ đã chết (dùng robust), deadlock nhiều thread, data race.
- **Sau `fork()`**: TID đổi, `__owner` thì không, nên process con không unlock được mutex mà process cha khóa.

Một câu tóm gọn:

> Mutex kiểm lỗi là mutex thường cộng thêm một phép so TID của thread gọi với TID chủ mà glibc vốn đã lưu sẵn: rẻ đủ để bật trong mọi bản build debug, nhưng chỉ có giá trị khi mọi mã trả về đều được kiểm tra.

## 13. Nguồn tham khảo

- POSIX.1-2024: [`pthread_mutex_lock()`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_lock.html): bảng Relock / Unlock When Not Owner theo type, lỗi `EDEADLK` và `EPERM`, `trylock` trả `EBUSY` cả với thread chủ.
- POSIX.1-2024: [`pthread_mutexattr_settype()`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutexattr_gettype.html), [`pthread_mutex_timedlock()`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_timedlock.html), [`pthread_cond_wait()`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_wait.html), [`pthread_mutex_init()`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_init.html).
- POSIX.1-2024: [`pthread_atfork()`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_atfork.html): pattern khóa trong `prepare`, mở trong `parent` và `child`, và việc đánh dấu lỗi thời.
- C++17 (N4659): [[thread.mutex.requirements.mutex]](https://timsong-cpp.github.io/cppwp/n4659/thread.mutex.requirements.mutex): tiền điều kiện của `lock()` và `unlock()`, lỗi `resource_deadlock_would_occur`.
- cppreference: [`std::mutex::lock`](https://en.cppreference.com/w/cpp/thread/mutex/lock): khóa lại là hành vi không xác định, implementation được khuyến khích ném `resource_deadlock_would_occur`.
- libstdc++ 11.4.0: [`bits/std_mutex.h`](https://gcc.gnu.org/git/?p=gcc.git;a=blob;f=libstdc%2B%2B-v3/include/bits/std_mutex.h;hb=releases/gcc-11.4.0): giống hệt bản cài ở `/usr/include/c++/11/`.
- glibc 2.35: [`nptl/pthread_mutex_lock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_lock.c;hb=glibc-2.35), [`nptl/pthread_mutex_unlock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_unlock.c;hb=glibc-2.35), [`nptl/pthread_mutex_trylock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_trylock.c;hb=glibc-2.35), [`nptl/pthread_mutex_timedlock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_timedlock.c;hb=glibc-2.35): phép so `__owner` với TID của từng hàm.
- glibc 2.35: [`sysdeps/nptl/pthreadP.h`](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/nptl/pthreadP.h;hb=glibc-2.35): các bit của `__kind`; [`sysdeps/nptl/_Fork.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/nptl/_Fork.c;hb=glibc-2.35) và [`posix/fork.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=posix/fork.c;hb=glibc-2.35): TID mới trong process con và cách glibc reset lock của chính nó.
- Valgrind: [DRD manual](https://valgrind.org/docs/manual/drd-manual.html): các lỗi dùng mutex mà DRD phát hiện.
- Chromium 155.0.8059.39: [`base/synchronization/lock_impl_posix.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl_posix.cc), [`base/synchronization/lock_impl.h`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl.h): `base::Lock` là ERRORCHECK khi không định nghĩa `NDEBUG`; [`partition_alloc/partition_lock.h`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/allocator/partition_allocator/src/partition_alloc/partition_lock.h): lock của PartitionAlloc so thread chủ trước khi chặn.
- ros2_control `realtime_tools` 5.4.0: [`mutex.hpp`](https://github.com/ros-controls/realtime_tools/blob/5.4.0/realtime_tools/include/realtime_tools/mutex.hpp), [`realtime_thread_safe_box.hpp`](https://github.com/ros-controls/realtime_tools/blob/5.4.0/realtime_tools/include/realtime_tools/realtime_thread_safe_box.hpp): mutex ERRORCHECK, priority inheritance và robust cho thread thời gian thực.
- MariaDB 10.11.6: [`mysys/thr_mutex.c`](https://github.com/MariaDB/server/blob/mariadb-10.11.6/mysys/thr_mutex.c): `safe_mutex`; [`include/my_pthread.h`](https://github.com/MariaDB/server/blob/mariadb-10.11.6/include/my_pthread.h): `MY_MUTEX_INIT_ERRCHK`; [`CMakeLists.txt` dòng 312-318](https://github.com/MariaDB/server/blob/mariadb-10.11.6/CMakeLists.txt#L312-L318): bật `-DSAFE_MUTEX` cho bản debug, trừ Windows.
- MSVC STL `vs-2022-17.14`: [`stl/src/mutex.cpp`](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp), [`stl/inc/mutex`](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex): `std::mutex` phát hiện thread chủ khóa lại và ném `resource_deadlock_would_occur`.
- Abseil 20260817.0: [`absl/synchronization/mutex.cc`](https://github.com/abseil/abseil-cpp/blob/20260817.0/absl/synchronization/mutex.cc): bảng mutex đang giữ của mỗi thread và phép phát hiện deadlock trong bản debug.
- PostgreSQL 16.2: [`src/backend/storage/lmgr/lwlock.c`](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/storage/lmgr/lwlock.c): mảng `held_lwlocks[]` và lỗi `lock %s is not held`.
