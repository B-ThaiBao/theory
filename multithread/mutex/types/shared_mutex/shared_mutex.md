# Mutex đọc-ghi (reader-writer lock)

> Note này đọc sau [mutex.md](../../mutex.md): mutex bảo đảm gì (mục 2), futex word bên dưới (mục 3), RAII (mục 4), deadlock (mục 5) và bảng các loại mutex (mục 7). Mục 7 của note này dùng thêm khái niệm cache line và giá chuyển một cache line giữa hai core, ở [mesi.md](../../../../memory/cache/coherence/mesi/mesi.md). Chủ đề của note là loại mutex cho nhiều thread cùng đọc một lúc. Điều đáng ngạc nhiên nhất: với libstdc++ trên glibc (GCC trên Linux), `std::shared_mutex` là một `pthread_rwlock_t` ưu tiên reader (reader preference). Chỉ cần lúc nào cũng còn ít nhất một reader giữ khóa là writer chờ mãi. Trong lab ở mục 6, writer chờ 1001.7 ms (median của 5 lượt): reader tự dừng 1000 ms sau khi writer đến, rồi writer chờ nốt vùng đọc cuối cùng.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35` (bản `2.35-0ubuntu3.15`), GCC `11.4` (x86-64, header libstdc++ của GCC 11.4), gdb `12.1`, strace `5.16`, CPU Intel Core Ultra 7 165H với 22 CPU. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Code MDD và DTK được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/), giữ đúng số dòng.

## 1. Ý chính cần nắm

**Mutex đọc-ghi** (reader-writer lock, gọi tắt rwlock) là mutex có hai chế độ. Nhiều thread cùng giữ nó ở chế độ chia sẻ (shared) để đọc, hoặc đúng một thread giữ nó ở chế độ độc quyền (exclusive) để ghi.

> Khóa đọc không miễn phí. Mỗi lần khóa đọc (read lock) và unlock vẫn ghi vào một word dùng chung, như `std::mutex` ghi vào futex word của nó, nên phần khóa và unlock của các reader vẫn chạy lần lượt. Trên đường đọc, điểm khác duy nhất là vùng đọc (read-side critical section, đoạn code giữa `lock_shared()` và `unlock_shared()`): `std::mutex` bắt reader đọc lần lượt, `std::shared_mutex` cho đọc song song. Trong lab ở mục 7, `std::shared_mutex` chỉ nhanh hơn ở mọi phép đo khi vùng đọc từ khoảng 26 ns.

Ba điều quan trọng nhất:

- **Là gì**: reader gọi `lock_shared()`, writer gọi `lock()`. C++ có `std::shared_mutex` (C++17) và `std::shared_timed_mutex` (C++14), POSIX có `pthread_rwlock_t`. Với libstdc++ trên glibc, cả hai kiểu C++ đều là `pthread_rwlock_t` theo chính sách (policy) ưu tiên reader, và C++ không có API đổi chính sách đó (mục 3.3). Số khóa đọc và ba bit cờ nằm chung trong một word 32 bit (mục 5.2). glibc chỉ đếm reader chứ không nhớ reader nào đang giữ khóa (mục 4).
- **Để làm gì**: bảo vệ dữ liệu đọc nhiều ghi ít, như bảng cấu hình hay cache, khi mỗi lần đọc giữ khóa đủ lâu. Với vùng đọc khoảng 310 ns, từ 2 tới 22 thread, `std::shared_mutex` nhanh hơn `std::mutex` ở mọi phép đo của năm lần chạy. Gộp 25 phép đo mỗi lần chạy, median của tỉ số thông lượng (throughput) là 6.5-7.1 khi chỉ đọc và 4.7-5.0 khi cứ 1000 thao tác có một lần ghi. Ở lần chạy đầu, riêng 2 thread chỉ gấp khoảng 3 lần (mục 7).
- **Vì sao không thay hết `std::mutex` bằng nó**: với vùng đọc vài ns, từ 2 tới 22 thread, nó không nhanh hơn `std::mutex`. Khi chỉ đọc, kiểu nào nhanh hơn đổi giữa các lần chạy. Khi cứ 1000 thao tác có một lần ghi, với vùng đọc 1-1.5 ns, nó chậm hơn ở 23-25 trên 25 phép đo (mục 7). Writer có thể bị bỏ đói (starvation): reader mới cứ vào trong lúc writer chờ (mục 6.1). Chống bỏ đói writer thì phải trả giá: khóa đọc lồng nhau (recursive read lock) deadlock khi có writer chờ (mục 4.2, mục 6.1), hay reader bị bỏ đói khi writer nối nhau (mục 6.2). Rwlock của glibc cũng không có nâng cấp khóa (lock upgrade) từ đọc lên ghi (mục 4.1).

## 2. Định nghĩa

Mutex thường cho mỗi lúc đúng một thread vào critical section, kể cả khi mọi thread chỉ đọc (mục 2 của [mutex.md](../../mutex.md)). Nhưng nhiều thread cùng đọc mà không ai ghi thì không có data race (mục 6.1 của [thread.md](../../../thread/thread.md)), nên bắt reader xếp hàng sau nhau là phí. Mutex đọc-ghi có hai loại khóa:

- **Khóa đọc** (read lock, C++ gọi là shared lock): reader giữ khóa ở chế độ chia sẻ, nhiều reader giữ cùng lúc được.
- **Khóa ghi** (write lock, C++ gọi là exclusive lock): writer giữ khóa ở chế độ độc quyền, và trong lúc đó không ai khác giữ được gì.

<div align="center">

| Đang giữ | Xin khóa đọc | Xin khóa ghi |
|:---|:---|:---|
| Không ai | Được ngay | Được ngay |
| Một hay nhiều reader | Được ngay nếu không có writer chờ. Có writer chờ thì tùy chính sách, xem dưới bảng | Chờ reader cuối cùng unlock |
| Một writer | Chờ | Chờ |

</div>

Chuẩn C++ để ngỏ đúng một ô của bảng: reader đang giữ, một writer đang chờ, thì reader mới tới có được vào ngay không. Mỗi implementation tự chọn chính sách cho ô này. Note này so hai chính sách cơ bản: ưu tiên reader và ưu tiên writer. Hình dưới đây cho R1, R2, R3 và writer W đến theo cùng một thứ tự dưới hai chính sách đó. Với ưu tiên reader, các lần đọc đến sau W vẫn vào ngay, nên W chờ mãi. Với ưu tiên writer, R3 và R1 đến sau W phải chờ W xong:

<p align="center">
  <img src="images/preference.svg" alt="Cùng một chuỗi reader: ưu tiên reader cho reader đến sau writer vào ngay nên writer chờ mãi; ưu tiên writer bắt reader đến sau chờ writer xong">
</p>

- **Ưu tiên reader** (reader preference): reader mới vào ngay. Chỉ cần lúc nào cũng còn ít nhất một reader giữ khóa, tức các vùng đọc gối đầu nhau (overlap), là writer chờ mãi. glibc mặc định chọn cách này (mục 3.3, mục 6.1).
- **Ưu tiên writer** (writer preference): writer đang chờ chặn reader mới. Writer không bị bỏ đói. Nhưng thread đang giữ khóa đọc mà xin đọc thêm đúng lúc có writer chờ thì deadlock: lần xin thứ hai chờ writer, còn writer chờ chính thread đó unlock (mục 4.2). glibc có một chế độ cài đúng chính sách này, `PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP`. glibc gọi mỗi chế độ là một kind, và chế độ này là kind 2 (mục 3.3). Kind 2 bỏ đói reader khi writer nối nhau không dứt (mục 6.2).

## 3. API

### 3.1. C++

`std::shared_mutex`, `std::shared_timed_mutex` và `std::shared_lock` nằm trong header `<shared_mutex>`:

<div align="center">

| Hàm | Khóa | `std::shared_mutex` (C++17) | `std::shared_timed_mutex` (C++14) |
|:---|:---|:---:|:---:|
| `lock()`, `try_lock()`, `unlock()` | Ghi | Có | Có |
| `lock_shared()`, `try_lock_shared()`, `unlock_shared()` | Đọc | Có | Có |
| `try_lock_for()`, `try_lock_until()` | Ghi, có hạn chờ (timeout) | Không | Có |
| `try_lock_shared_for()`, `try_lock_shared_until()` | Đọc, có hạn chờ | Không | Có |
| `native_handle()` | Handle bên dưới | Có (libstdc++) | Không |

</div>

Trong libstdc++, `native_handle()` trả `void*` trỏ tới `pthread_rwlock_t` bên trong ([dòng 430-432](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L430-L432)).

`std::shared_timed_mutex` (C++14) ra đời trước `std::shared_mutex` (C++17) mà lại có tên dài hơn. Nó là kiểu có hẹn giờ (timed), tức có thêm các hàm khóa nhận hạn chờ, như [mutex có hẹn giờ](../timed_mutex/timed_mutex.md). Bản nháp C++14 gọi kiểu này là `shared_mutex`, rồi N3891 ([mục Background](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2014/n3891.htm)) đổi tên thành `shared_timed_mutex` cho khớp với `timed_mutex`. Tên `shared_mutex` được để dành cho kiểu không có hạn chờ. Lý do N3891 nêu: trên Windows, kiểu không có hạn chờ cài được bằng SRWLOCK (mục 10), kiểu khóa nhanh hơn cả mutex thường trong vài benchmark. SRWLOCK không có hàm khóa nào nhận hạn chờ ([danh sách hàm SRW lock](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks)), nên kiểu có hẹn giờ không cài thẳng bằng nó được. `std::shared_mutex` vào C++17 qua N4508 ([mục Proposed Wording](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2015/n4508.html)). libstdc++ giữ hai class riêng, nhưng bên trong cùng là một `pthread_rwlock_t` (mục 5.1).

Khóa đọc dùng RAII qua `std::shared_lock`, khóa ghi qua `std::unique_lock` hoặc `std::lock_guard` (mục 4 của [mutex.md](../../mutex.md)). Ví dụ một bảng cấu hình đọc nhiều ghi ít, chương trình đầy đủ ở mục 5.1:

```cpp
class config {
public:
    std::string get(const std::string& key) const {
        std::shared_lock<std::shared_mutex> lock(mutex_);  // many readers at once
        auto it = values_.find(key);
        return it == values_.end() ? std::string() : it->second;
    }
    void set(const std::string& key, const std::string& value) {
        std::unique_lock<std::shared_mutex> lock(mutex_);  // one writer, no readers
        values_[key] = value;
    }
private:
    mutable std::shared_mutex mutex_;
    std::map<std::string, std::string> values_;
};
```

- **`get()` là hàm `const`**, nên mutex phải khai báo `mutable`.
- **`get()` trả bản copy.** Nếu trả `const std::string&` thì reference sống lâu hơn `shared_lock`. Khóa vừa unlock là writer có thể sửa hay hủy chuỗi mà người gọi vẫn đang cầm.

### 3.2. POSIX

<div align="center">

| Hàm | Việc |
|:---|:---|
| `pthread_rwlock_init()`, `PTHREAD_RWLOCK_INITIALIZER`, `pthread_rwlock_destroy()` | Khởi tạo và hủy |
| `pthread_rwlock_rdlock()`, `pthread_rwlock_tryrdlock()` | Khóa đọc. Bản `try` trả `EBUSY` thay vì chờ |
| `pthread_rwlock_timedrdlock()`, `pthread_rwlock_clockrdlock()` | Khóa đọc có hạn chờ. Bản `clock` chọn được đồng hồ, như `CLOCK_MONOTONIC` |
| `pthread_rwlock_wrlock()`, `trywrlock()`, `timedwrlock()`, `clockwrlock()` | Bốn bản tương ứng cho khóa ghi |
| `pthread_rwlock_unlock()` | Unlock, một hàm cho cả hai loại khóa |
| `pthread_rwlockattr_setpshared()` | Dùng chung rwlock giữa các process (mục 9) |

</div>

Trong glibc 2.35, bản `clock` chỉ được khai báo khi có `_GNU_SOURCE` ([`sysdeps/nptl/pthread.h`, dòng 1002-1004](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread.h#L1002-L1004)). POSIX.1-2024 đã đưa nó vào chuẩn (mục CHANGE HISTORY của [`pthread_rwlock_clockrdlock()`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_rwlock_clockrdlock.html)). Trên Linux, `g++` tự thêm `-D_GNU_SOURCE` khi dịch C++ ([`gcc/config/gnu-user.h` của GCC 11.4, dòng 94-95](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/gcc/config/gnu-user.h#L94-L95)), nên code C++ gọi được ngay (lệnh cuối ở mục 5.1).

Như mọi hàm `pthread_*`, các hàm này trả thẳng mã lỗi chứ không dùng `errno` (mục 6 của [posix_thread.md](../../../thread/posix_thread/posix_thread.md)). glibc 2.35 trả các mã sau:

- `EBUSY` từ bản `try` khi không lấy được khóa ngay ([`pthread_rwlock_tryrdlock.c`, dòng 43-59](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_tryrdlock.c#L43-L59), [`pthread_rwlock_trywrlock.c`, dòng 40-65](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_trywrlock.c#L40-L65)).
- `ETIMEDOUT` từ bản có hạn chờ (mục 5.6).
- `EDEADLK` khi thread đang giữ khóa ghi gọi bản chờ hay bản có hạn chờ. Bản `try` trả `EBUSY` cho trường hợp này (mục 4.1).
- `EAGAIN` khi quá số reader tối đa (mục 4.3).
- `EINVAL` khi hạn chờ hay đồng hồ không hợp lệ, kiểm cả khi khóa đang rỗi ([`pthread_rwlock_common.c`, dòng 292-294](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L292-L294) và [dòng 597-599](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L597-L599), lab ở mục 5.6).

`pthread_rwlockattr_t` chỉ có hai thuộc tính, `pshared` của POSIX và `kind` của glibc ([`sysdeps/nptl/internaltypes.h`, dòng 100-105](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/internaltypes.h#L100-L105)). `pthread_mutexattr_t` có thuộc tính robust, priority inheritance và kiểu đệ quy, còn `pthread_rwlockattr_t` không có thuộc tính nào trong ba thuộc tính đó (mục 9).

### 3.3. glibc

glibc gọi chính sách ưu tiên là kind, và cho chọn kind bằng `pthread_rwlockattr_setkind_np()`. Đuôi `_np` nghĩa là non-portable, tức phần mở rộng riêng của glibc:

<div align="center">

| Kind | Giá trị | Reader mới khi writer đang chờ | Writer bàn giao cho writer | Khóa đọc lồng nhau |
|:---|---:|:---|:---:|:---|
| `PTHREAD_RWLOCK_PREFER_READER_NP`, mặc định | 0 | Vào ngay | Không | An toàn |
| `PTHREAD_RWLOCK_PREFER_WRITER_NP` | 1 | **Vẫn vào ngay** | Có | An toàn |
| `PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP` | 2 | Chờ writer đi trước | Có | Deadlock nếu writer đang chờ (mục 4.2) |

</div>

Cột thứ tư là bàn giao giữa writer (writer-to-writer hand-over). Mục đích của nó là ưu tiên writer ([dòng 49-52](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L49-L52)). Ở kind 1 và 2, writer unlock mà còn writer khác đang chờ thì khóa không về trạng thái rỗi mà ở lại phía writer. Reader đang chờ vì vậy không lấy được khóa giữa hai writer. Đây không phải handoff theo nghĩa ở mục 3.6 của [mutex.md](../../mutex.md), tức chuyển khóa cho đúng thread đang chờ. Writer nào giành được trước thì có khóa, kể cả chính writer vừa unlock (cơ chế ở mục 5.3, hệ quả ở mục 6.2).

Ba giá trị trên, và việc `PTHREAD_RWLOCK_INITIALIZER` là kind 0, nằm trong [`sysdeps/nptl/pthread.h`, dòng 102-118](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread.h#L102-L118). Cách đặt kind lúc khởi tạo:

```cpp
#include <pthread.h>

int main() {
    pthread_rwlockattr_t attr;
    pthread_rwlockattr_init(&attr);
    pthread_rwlockattr_setkind_np(&attr, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);

    pthread_rwlock_t rwlock;
    pthread_rwlock_init(&rwlock, &attr);
    pthread_rwlockattr_destroy(&attr);

    pthread_rwlock_rdlock(&rwlock);
    pthread_rwlock_unlock(&rwlock);
    pthread_rwlock_destroy(&rwlock);
}
```

Man page [`pthread_rwlockattr_setkind_np(3)`](https://manpages.ubuntu.com/manpages/jammy/en/man3/pthread_rwlockattr_setkind_np.3.html) nói thẳng về kind mặc định: *"As long as there are readers, the writer will be starved."* Kind 1 dễ bị dùng nhầm. Tên `PREFER_WRITER_NP` hứa ưu tiên writer, nhưng cũng man page đó ghi rằng glibc bỏ qua kind này, vì POSIX bắt buộc cho phép khóa đọc lồng nhau. Code glibc 2.35 không bỏ qua hẳn kind 1: nó không chặn reader mới, nhưng vẫn bật bàn giao giữa writer (mục 5.3). Reader mới chỉ bị chặn khi kind đúng bằng `PREFER_WRITER_NONRECURSIVE_NP` ([`pthread_rwlock_common.c`, dòng 310-348](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L310-L348)). Trong lab ở mục 6, kind 1 bỏ đói writer giống hệt kind mặc định. Nó còn bỏ đói reader khi writer nối nhau, như kind 2, vì cả hai đều bàn giao giữa writer (mục 6.2).

C++ không có API nào chọn kind. libstdc++ khởi tạo `pthread_rwlock_t` bên trong `std::shared_mutex` bằng `PTHREAD_RWLOCK_INITIALIZER`, tức kind 0 (mục 5.1). Muốn ưu tiên writer thì có hai cách:

- Dùng `pthread_rwlock_t` trực tiếp với kind `PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP`, bọc trong một class có `lock()`, `unlock()`, `lock_shared()`, `unlock_shared()` để dùng chung được với `std::unique_lock` và `std::shared_lock`, như `pthread_rw` ở mục 6.
- Đặt một `std::mutex` làm cửa quay (turnstile) trước `std::shared_mutex`. Mọi thread qua `std::mutex` đó trước, và writer giữ nó suốt lúc chờ reader cũ ra, nên reader mới phải đứng chờ ở cửa (mục 6.1).

## 4. Ngữ nghĩa chính xác

Cột C++ và cột POSIX lấy từ hai chuẩn, nguồn của từng cột ghi ngay dưới bảng. Hai cột glibc là hành vi của glibc 2.35, đọc từ source. Ô nào có số mục thì được kiểm bằng lab ở mục đó:

<div align="center">

| Tình huống | Chuẩn C++ | POSIX | glibc kind 0, cũng là `std::shared_mutex` | glibc kind 2 |
|:---|:---|:---|:---|:---|
| Reader đang giữ, không writer nào chờ, reader mới xin | Được | Được | Được | Được |
| Reader đang giữ, writer đang chờ, reader mới xin | Không quy định | Không quy định, trừ thread realtime | **Được ngay**, writer có thể chờ mãi (mục 6.1) | Chờ writer đi trước (mục 5.4) |
| Reader đang giữ, writer xin | Chờ reader cuối cùng unlock | Như C++ | Như C++ | Như C++ |
| Thread đang giữ khóa đọc xin đọc lần nữa | Undefined behavior | Được, unlock đủ số lần | Được (mục 4.2) | Deadlock nếu writer đang chờ (mục 4.2) |
| Thread đang giữ khóa đọc gọi `lock()` | Undefined behavior | Deadlock hoặc `EDEADLK` | **Deadlock**, không trả `EDEADLK` (mục 4.1) | Như kind 0 |
| Thread đang giữ khóa ghi gọi `lock()` hay `lock_shared()` | Undefined behavior | Deadlock hoặc `EDEADLK` | `EDEADLK`, libstdc++ ném `std::system_error` (mục 4.1) | Như kind 0 |
| Thread đang giữ khóa ghi gọi bản `try`, hay đang giữ khóa đọc gọi `try_lock()` | Undefined behavior | `EBUSY` | `EBUSY`, libstdc++ trả `false` (mục 4.1) | Như kind 0 |
| Thread đang giữ khóa ghi gọi bản có hạn chờ của khóa đọc | Undefined behavior | Hết hạn hoặc `EDEADLK` | `EDEADLK` (mục 4.1) | Như kind 0 |
| Unlock khóa mình không giữ | Undefined behavior | Undefined behavior | Không phát hiện, tính như một reader unlock (mục 5.7) | Như kind 0 |
| Số khóa đọc giữ cùng lúc tối đa | Ít nhất 10000 thread, vượt thì chờ | Tùy implementation, vượt thì có thể trả `EAGAIN` | 268435455 lần khóa đọc, kể cả của cùng một thread, vượt thì `EAGAIN` (mục 4.3) | Như kind 0 |
| Hủy rwlock đang bị giữ | Undefined behavior | Undefined behavior | Trả 0, không kiểm gì ([`pthread_rwlock_destroy.c`, dòng 22-29](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_destroy.c#L22-L29)) | Như kind 0 |

</div>

Cột C++ theo N4659. Hai chế độ sở hữu và mức tối thiểu 10000 thread nằm ở [[thread.sharedmutex.requirements] đoạn 2](https://timsong-cpp.github.io/cppwp/n4659/thread.sharedmutex.requirements#2). Thread gọi `lock_shared()` hay `try_lock_shared()` phải chưa sở hữu mutex ở chế độ nào ([đoạn 4](https://timsong-cpp.github.io/cppwp/n4659/thread.sharedmutex.requirements#4), [đoạn 18](https://timsong-cpp.github.io/cppwp/n4659/thread.sharedmutex.requirements#18)), còn thread gọi `unlock_shared()` phải đang giữ khóa đọc ([đoạn 12](https://timsong-cpp.github.io/cppwp/n4659/thread.sharedmutex.requirements#12)). Ba điều kiện tương ứng của `lock()`, `try_lock()` và `unlock()` nằm ở [[thread.mutex.requirements.mutex] đoạn 7](https://timsong-cpp.github.io/cppwp/n4659/thread.mutex.requirements.mutex#7), [đoạn 15](https://timsong-cpp.github.io/cppwp/n4659/thread.mutex.requirements.mutex#15) và [đoạn 22](https://timsong-cpp.github.io/cppwp/n4659/thread.mutex.requirements.mutex#22). Hai bản có hạn chờ của khóa đọc cũng đòi thread chưa sở hữu mutex ([[thread.sharedtimedmutex.requirements] đoạn 3](https://timsong-cpp.github.io/cppwp/n4659/thread.sharedtimedmutex.requirements#3), [đoạn 10](https://timsong-cpp.github.io/cppwp/n4659/thread.sharedtimedmutex.requirements#10)). Vi phạm các điều kiện Requires đó là undefined behavior ([[res.on.required] đoạn 1](https://timsong-cpp.github.io/cppwp/n4659/res.on.required#1)). Hủy mutex đang bị giữ là undefined behavior theo [[thread.sharedmutex.class] đoạn 3](https://timsong-cpp.github.io/cppwp/n4659/thread.sharedmutex.class#3). Cột POSIX theo mục DESCRIPTION và ERRORS của [`pthread_rwlock_rdlock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_rwlock_rdlock.html), [`pthread_rwlock_trywrlock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_rwlock_trywrlock.html) (trang này tả cả `pthread_rwlock_wrlock()`), [`pthread_rwlock_timedrdlock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_rwlock_timedrdlock.html), [`pthread_rwlock_unlock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_rwlock_unlock.html) và [`pthread_rwlock_destroy()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_rwlock_destroy.html) trong POSIX.1-2017.

Các ô "Như kind 0" của cột kind 2 đi qua đúng đoạn code của kind 0: kind chỉ đổi đường của reader mới và việc bàn giao giữa writer (mục 5.3). Ở hàng thứ hai, POSIX chỉ quy định khi hệ hỗ trợ Thread Execution Scheduling và thread chạy `SCHED_FIFO`, `SCHED_RR` hay `SCHED_SPORADIC` ([POSIX.1-2017, `pthread_rwlock_rdlock()`, mục DESCRIPTION](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_rwlock_rdlock.html)). Khi đó reader mới không được khóa nếu đang có writer chờ với priority bằng hoặc cao hơn chính reader đó. Hệ không hỗ trợ Thread Execution Scheduling thì POSIX để implementation tự chọn (implementation-defined). glibc 2.35 không theo quy tắc realtime này. Code rwlock của nó không đọc policy hay priority của thread nào, và phép kiểm cho reader mới chỉ nhìn `__readers` và kind ([`pthread_rwlock_common.c`, dòng 310-348](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L310-L348), [dòng 381-391](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L381-L391)). Vì vậy với kind 0, reader chạy `SCHED_FIFO` vẫn vào ngay khi writer có priority cao hơn đang chờ. Điều này đọc từ source, chưa đo.

Ở hàng thứ tám, glibc trả `EDEADLK`, nhưng hai bản có hạn chờ của libstdc++ xử lý mã đó khác nhau. `try_lock_shared_for()` trả `false`, còn `try_lock_shared_until()` theo `system_clock` gọi lại mãi (mục 4.1).

Hai điều chỉ thấy khi đọc code:

- **Writer được nhận diện bằng TID, reader thì không.** glibc ghi TID của writer vào `__cur_writer` ([`pthread_rwlock_common.c`, dòng 946-948](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L946-L948)), còn reader chỉ được đếm. Vì vậy bản chờ và bản có hạn chờ phát hiện được writer xin lại (`EDEADLK`, [dòng 296-300](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L296-L300) và [dòng 601-605](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L601-L605)), nhưng không phát hiện được reader xin ghi. Bản `try` không nhìn `__cur_writer`: khóa đang bị giữ là trả `EBUSY` (mục 5.3).
- **`pthread_rwlock_unlock()` đoán loại khóa.** Nó so `__cur_writer` với TID của thread gọi ([`pthread_rwlock_unlock.c`, dòng 33-43](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_unlock.c#L33-L43)). Trùng thì unlock khóa ghi, khác thì coi như một reader unlock và trừ bộ đếm reader. `unlock_shared()` của libstdc++ gọi thẳng `unlock()`, nên xuống tới glibc cũng chỉ còn hàm này (mục 5.1).

### 4.1. Nâng cấp từ đọc lên ghi

Nhu cầu nâng cấp hay gặp nhất là cache: tra một key dưới khóa đọc, không thấy thì muốn đổi sang khóa ghi để thêm vào. `std::shared_mutex`, `pthread_rwlock_t` và SRWLOCK không có nâng cấp khóa, tức đang giữ khóa đọc rồi đổi sang khóa ghi mà không unlock. Lý do: hai reader cùng muốn nâng cấp thì mỗi bên chờ bên kia unlock khóa đọc, mà không bên nào unlock. Thiết kế `upgrade_mutex` của N2406 ([mục upgrade_mutex Rationale](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2007/n2406.html)) và Folly `SharedMutex` nâng cấp được vì chúng thêm chế độ thứ ba, upgrade, mà mỗi lúc chỉ một thread giữ được ([`folly/SharedMutex.h`, dòng 107-112](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/SharedMutex.h#L107-L112)). Chuẩn C++ coi mọi lần xin thêm quyền sở hữu khi đang giữ là undefined behavior ([N4659, [thread.sharedmutex.class] đoạn 3](https://timsong-cpp.github.io/cppwp/n4659/thread.sharedmutex.class#3)). glibc phát hiện được writer xin lại, nhưng không phát hiện được reader xin khóa ghi, vì nó không nhớ ai đang đọc. Chương trình dưới đây thử ba trường hợp:

1. Đang giữ khóa ghi rồi gọi `lock()`, `lock_shared()`, hai bản `try` và hai bản có hạn chờ của khóa đọc.
2. Đang giữ khóa đọc rồi gọi `try_lock()` và `try_lock_for(500ms)`.
3. Đang giữ khóa đọc rồi gọi `lock()`.

<details>
<summary>Code</summary>

```cpp
// A thread that already owns a shared mutex asks for it again.
//   1) exclusive, then lock() or lock_shared(): glibc sees its own TID in
//      __cur_writer and returns EDEADLK; libstdc++ throws std::system_error.
//      try_lock() and try_lock_shared() do not look at __cur_writer: the
//      lock is busy, so EBUSY, which libstdc++ turns into false. The timed
//      shared versions get EDEADLK too: try_lock_shared_for() returns false,
//      try_lock_shared_until() with system_clock calls glibc again and again.
//      That call never returns, so it runs in a child process, 5 runs: the
//      parent reads the child's CPU time after 300 ms and kills it.
//   2) shared, then try_lock() or try_lock_for(): glibc does not track
//      readers. try_lock() fails at once; try_lock_for() sleeps until the
//      timeout and burns almost no CPU (5 runs, "median [min-max]").
//   3) shared, then lock(): the "upgrade" waits for itself forever.
// All of these are undefined behavior in standard C++; this shows what
// libstdc++ 11 with glibc 2.35 does. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread no_upgrade.cpp -o /tmp/no_upgrade
//   timeout 6 /tmp/no_upgrade; echo "exit status: $?"

#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <shared_mutex>
#include <system_error>
#include <thread>
#include <vector>

static double thread_cpu_ms() {
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

template <typename call_type>
static void report(const char* what, call_type call) {
    try {
        call();
        std::printf("%s: granted\n", what);
    } catch (const std::system_error& e) {
        std::printf("%s: std::system_error \"%s\"\n", what, e.what());
    }
}

static double child_cpu_ms(pid_t child) {
    clockid_t clock;
    clock_getcpuclockid(child, &clock);
    timespec ts;
    clock_gettime(clock, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

int main() {
    using namespace std::chrono;

    {
        std::shared_timed_mutex m;
        std::unique_lock<std::shared_timed_mutex> writer(m);
        report("1) exclusive, then lock()", [&] { m.lock(); });
        report("1) exclusive, then lock_shared()", [&] { m.lock_shared(); });
        const bool w = m.try_lock();
        const bool r = m.try_lock_shared();
        std::printf("1) exclusive, then try_lock(): %s, try_lock_shared(): %s\n",
                w ? "true" : "false", r ? "true" : "false");
        const auto start = steady_clock::now();
        const bool t = m.try_lock_shared_for(milliseconds(100));
        std::printf("1) exclusive, then try_lock_shared_for(100ms): %s after %.1f ms\n",
                t ? "true" : "false", duration<double, std::milli>(steady_clock::now() - start).count());
    }

    {
        std::vector<double> cpu;
        int inside = 0;
        for (int run = 0; run < 5; ++run) {
            const pid_t child = fork();
            if (child == 0) {
                std::shared_timed_mutex m;
                m.lock();
                m.try_lock_shared_until(system_clock::now() + milliseconds(100));
                std::_Exit(0);
            }
            std::this_thread::sleep_for(milliseconds(300));
            cpu.push_back(child_cpu_ms(child));
            int status = 0;
            inside += waitpid(child, &status, WNOHANG) == 0;
            kill(child, SIGKILL);
            waitpid(child, &status, 0);
        }
        std::sort(cpu.begin(), cpu.end());
        std::printf("1) exclusive, then try_lock_shared_until(system_clock + 100ms), 5 runs: still inside after 300 ms in %d of 5, CPU %.0f ms [%.0f-%.0f]\n",
                inside, cpu[2], cpu[0], cpu[4]);
    }

    {
        std::shared_timed_mutex m;
        std::shared_lock<std::shared_timed_mutex> reader(m);
        std::printf("2) shared, then try_lock(): %s\n", m.try_lock() ? "true" : "false");
        std::vector<double> waited, cpu;
        int upgraded = 0;
        for (int run = 0; run < 5; ++run) {
            const auto start = steady_clock::now();
            const double cpu_start = thread_cpu_ms();
            upgraded += m.try_lock_for(milliseconds(500));
            cpu.push_back(thread_cpu_ms() - cpu_start);
            waited.push_back(duration<double, std::milli>(steady_clock::now() - start).count());
        }
        std::sort(waited.begin(), waited.end());
        std::sort(cpu.begin(), cpu.end());
        std::printf("2) shared, then try_lock_for(500ms), 5 runs: true %d times; waited %.1f ms [%.1f-%.1f], CPU %.2f ms [%.2f-%.2f]\n",
                upgraded, waited[2], waited[0], waited[4], cpu[2], cpu[0], cpu[4]);
    }

    {
        std::shared_mutex m;
        std::shared_lock<std::shared_mutex> reader(m);
        std::printf("3) shared, then lock(): waiting...\n");
        std::fflush(stdout);
        m.lock();
        std::printf("3) never printed\n");
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread no_upgrade.cpp -o /tmp/no_upgrade
timeout 6 /tmp/no_upgrade; echo "exit status: $?"
# -> 1) exclusive, then lock(): std::system_error "Resource deadlock avoided"
# -> 1) exclusive, then lock_shared(): std::system_error "Resource deadlock avoided"
# -> 1) exclusive, then try_lock(): false, try_lock_shared(): false
# -> 1) exclusive, then try_lock_shared_for(100ms): false after 0.0 ms
# -> 1) exclusive, then try_lock_shared_until(system_clock + 100ms), 5 runs: still inside after 300 ms in 5 of 5, CPU 300 ms [298-300]
# -> 2) shared, then try_lock(): false
# -> 2) shared, then try_lock_for(500ms), 5 runs: true 0 times; waited 500.1 ms [500.1-500.3], CPU 0.04 ms [0.02-0.05]
# -> 3) shared, then lock(): waiting...
# -> exit status: 124
```

</details>

- **Trường hợp 1**: glibc thấy TID của chính thread gọi trong `__cur_writer` và trả `EDEADLK` cho cả `lock()` lẫn `lock_shared()`. libstdc++ đổi mã đó thành `std::system_error`. Bản `try` không kiểm `__cur_writer`. Nó thấy khóa đang bị giữ nên trả `EBUSY`, và libstdc++ trả `false`. Hai bản có hạn chờ của khóa đọc cũng nhận `EDEADLK`. `try_lock_shared_for()` trả `false` ngay. `try_lock_shared_until()` theo `system_clock` gọi lại glibc mỗi khi gặp `EDEADLK` hay `EAGAIN` ([dòng 608-610](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L608-L610)). Comment của libstdc++ ở đó định chờ tới hết hạn rồi mới trả `false` ([dòng 604-607](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L604-L607)), nhưng glibc trả `EDEADLK` trước khi xét hạn chờ (mục 5.3), nên hạn 100 ms không bao giờ tới. Ở cả 5 lần chạy, lời gọi chưa ra sau 300 ms và đã tốn 300 ms CPU (median), tức quay hết một core.
- **Trường hợp 2**: `try_lock()` trả `false` ngay. `try_lock_for()` chờ khóa đọc mà chính thread gọi đang giữ, tới hết hạn 500 ms, rồi trả `false`, ở cả 5 lần gọi. Mỗi lần chờ 500.1 ms mà chỉ tốn 0.04 ms CPU (median), vì thread ngủ trong futex. Hết hạn thì rwlock trở lại trạng thái trước lần gọi, trừ một bit vô hại mà mục 5.6 giải thích. Bản có hạn chờ chỉ biến deadlock thành một lần thất bại muộn.
- **Trường hợp 3, đang giữ khóa đọc mà gọi `lock()`**: treo hẳn. `timeout` giết process sau 6 s, nên exit status là `124`.

> Đang giữ khóa đọc mà gọi `lock()` là treo mãi: glibc không phát hiện, không trả lỗi, libstdc++ không ném exception.

Cách làm đúng là unlock khóa đọc, xin khóa ghi, rồi kiểm lại điều vừa thấy lúc đọc, như `lookup()` dưới đây kiểm lại `key` còn thiếu trong `cache` không. Trong khoảng giữa hai lần khóa, một writer khác có thể đã thêm đúng `key` đó:

```cpp
std::string lookup(int key) {
    {
        std::shared_lock<std::shared_mutex> reader(cache_mutex);
        auto it = cache.find(key);
        if (it != cache.end()) {
            return it->second;
        }
    }
    std::unique_lock<std::shared_mutex> writer(cache_mutex);
    auto it = cache.find(key);  // check again: another writer may have filled it
    if (it == cache.end()) {
        it = cache.emplace(key, compute(key)).first;
    }
    return it->second;
}
```

Chương trình dưới đây cho 8 thread cùng tra một `key` chưa có, trong lúc main giữ khóa đọc. Cả 8 thread thấy thiếu khi giữ khóa đọc, rồi xếp hàng chờ khóa ghi. Chương trình chạy hai bản: `lookup()` ở trên, và `lookup_no_recheck()` là bản bỏ dòng kiểm lại. Mỗi bản chạy 5 lần, và chương trình đếm số lần `compute()` chạy:

<details>
<summary>Code</summary>

```cpp
// Why a cache lookup checks again after taking the write lock. Eight threads
// look up the same missing key while the main thread holds a read lock, so
// all eight miss under their read lock and queue for the write lock.
// compute() counts how often it runs. Each version runs 5 times.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread lookup.cpp -o /tmp/lookup && /tmp/lookup

#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

std::shared_mutex cache_mutex;
std::map<int, std::string> cache;
std::atomic<int> compute_calls{0};

std::string compute(int key) {
    ++compute_calls;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));  // the slow part
    return std::to_string(key * key);
}

std::string lookup(int key) {
    {
        std::shared_lock<std::shared_mutex> reader(cache_mutex);
        auto it = cache.find(key);
        if (it != cache.end()) {
            return it->second;
        }
    }
    std::unique_lock<std::shared_mutex> writer(cache_mutex);
    auto it = cache.find(key);  // check again: another writer may have filled it
    if (it == cache.end()) {
        it = cache.emplace(key, compute(key)).first;
    }
    return it->second;
}

std::string lookup_no_recheck(int key) {
    {
        std::shared_lock<std::shared_mutex> reader(cache_mutex);
        auto it = cache.find(key);
        if (it != cache.end()) {
            return it->second;
        }
    }
    std::unique_lock<std::shared_mutex> writer(cache_mutex);
    cache[key] = compute(key);
    return cache[key];
}

static int run(std::string (*lookup_function)(int)) {
    cache.clear();
    compute_calls = 0;
    std::vector<std::thread> threads;
    {
        std::shared_lock<std::shared_mutex> hold(cache_mutex);  // keeps every writer waiting
        for (int i = 0; i < 8; ++i) {
            threads.emplace_back([lookup_function] { lookup_function(7); });
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));  // all eight have missed by now
    }
    for (std::thread& t : threads) {
        t.join();
    }
    return compute_calls;
}

static void report(const char* name, std::string (*lookup_function)(int)) {
    std::map<int, int> runs_per_count;
    for (int run_index = 0; run_index < 5; ++run_index) {
        ++runs_per_count[run(lookup_function)];
    }
    std::printf("%-22s", name);
    for (const auto& [calls, runs] : runs_per_count) {
        std::printf(" compute() ran %d time(s) in %d of 5 runs", calls, runs);
    }
    std::printf("\n");
}

int main() {
    report("lookup():", lookup);
    report("lookup_no_recheck():", lookup_no_recheck);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread lookup.cpp -o /tmp/lookup && /tmp/lookup
# -> lookup():              compute() ran 1 time(s) in 5 of 5 runs
# -> lookup_no_recheck():   compute() ran 8 time(s) in 5 of 5 runs
```

</details>

Có dòng kiểm lại thì chỉ writer đầu tiên tính, ở cả 5 lần chạy. Bảy writer sau thấy `key` đã có và trả luôn. Bỏ dòng đó thì cả 8 writer tính lại, cũng ở cả 5 lần chạy, và lần sau ghi đè kết quả của lần trước.

### 4.2. Khóa đọc lồng nhau

Khóa đọc lồng nhau xảy ra cả khi không hàm nào gọi đệ quy: hàm `outer()` khóa đọc rồi gọi `inner()`, và `inner()` cũng khóa đọc cùng mutex. Thread A ở trong `outer()`, writer W xin khóa ghi nên phải chờ A. Rồi A vào `inner()`. Với ưu tiên writer, A chờ W đi trước, trong khi W chờ A unlock:

<div align="center">

| Bước | Thread A | Writer W |
|---:|:---|:---|
| 1 | Khóa đọc trong `outer()` | |
| 2 | | Xin khóa ghi, phải chờ A nên ngủ |
| 3 | Khóa đọc trong `inner()`: thấy writer đang chờ nên ngủ, chờ W đi trước | |
| 4 | Chờ W | Chờ A |

</div>

Mục 5.4 cho thấy word trạng thái của rwlock ở từng bước. Chương trình dưới đây dựng đúng bốn bước đó. Lần khóa đọc thứ hai thử `pthread_rwlock_tryrdlock()` trước, rồi `pthread_rwlock_clockrdlock()` với hạn chờ 1 s để chương trình không treo:

<details>
<summary>Code</summary>

```cpp
// Recursive read lock while a writer is queued. The main thread takes a read
// lock, a writer thread blocks behind it, then the main thread asks for a
// second read lock: first with pthread_rwlock_tryrdlock(), then with a 1 s
// timeout (pthread_rwlock_clockrdlock).
// Default kind: the second read lock is granted at once.
// PREFER_WRITER_NONRECURSIVE_NP: tryrdlock fails with EBUSY; the timed call
// makes the main thread wait for the writer while the writer waits for the
// main thread, and only the timeout breaks the cycle.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread recursive_read.cpp -o /tmp/recursive_read && /tmp/recursive_read

#include <pthread.h>
#include <time.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

static void run(const char* name, int kind) {
    pthread_rwlockattr_t attr;
    pthread_rwlockattr_init(&attr);
    pthread_rwlockattr_setkind_np(&attr, kind);
    pthread_rwlock_t rwlock;
    pthread_rwlock_init(&rwlock, &attr);
    pthread_rwlockattr_destroy(&attr);

    pthread_rwlock_rdlock(&rwlock);
    std::thread writer([&rwlock] {
        pthread_rwlock_wrlock(&rwlock);
        pthread_rwlock_unlock(&rwlock);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    const int try_rc = pthread_rwlock_tryrdlock(&rwlock);
    if (try_rc == 0) {
        pthread_rwlock_unlock(&rwlock);
    }

    timespec deadline{};
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += 1;
    const auto start = std::chrono::steady_clock::now();
    const int rc = pthread_rwlock_clockrdlock(&rwlock, CLOCK_MONOTONIC, &deadline);
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();

    if (rc == 0) {
        std::printf("%-46s tryrdlock: %s, timed rdlock: granted after %lld ms\n", name,
                try_rc == 0 ? "0" : strerrorname_np(try_rc), static_cast<long long>(waited));
        pthread_rwlock_unlock(&rwlock);
    } else {
        std::printf("%-46s tryrdlock: %s, timed rdlock: %s after %lld ms\n", name,
                try_rc == 0 ? "0" : strerrorname_np(try_rc), strerrorname_np(rc), static_cast<long long>(waited));
    }
    pthread_rwlock_unlock(&rwlock);
    writer.join();
    pthread_rwlock_destroy(&rwlock);
}

int main() {
    run("PTHREAD_RWLOCK_PREFER_READER_NP (default)", PTHREAD_RWLOCK_PREFER_READER_NP);
    run("PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP", PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread recursive_read.cpp -o /tmp/recursive_read && /tmp/recursive_read
# -> PTHREAD_RWLOCK_PREFER_READER_NP (default)      tryrdlock: 0, timed rdlock: granted after 0 ms
# -> PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP   tryrdlock: EBUSY, timed rdlock: ETIMEDOUT after 1000 ms
```

</details>

Kind mặc định cho lần khóa đọc thứ hai vào ngay. Ở kind 2, `tryrdlock` trả `EBUSY` ngay, còn bản có hạn chờ chờ tới hết hạn. Đó là lý do tên kind có chữ `NONRECURSIVE`: dùng nó là cam kết không bao giờ khóa đọc lồng nhau.

Với `std::shared_mutex` trên glibc, `inner()` vẫn chạy vì kind mặc định ưu tiên reader. Nhưng chuẩn C++ coi khóa đọc lồng nhau là undefined behavior, và với hai implementation dưới đây, code đó deadlock khi có writer đang chờ. Máy đo không có libc++ hay Windows, nên hai điều này đọc từ source và tài liệu, chưa chạy:

- **libc++ của LLVM** cài `std::shared_mutex` bằng một mutex và hai condition variable, theo thuật toán hai "gate" của N2406 ([mục shared_mutex Reference Implementation](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2007/n2406.html)). `lock()` bật cờ `__write_entered_` trước khi chờ reader ra ([`libcxx/src/shared_mutex.cpp`, dòng 23-30](https://github.com/llvm/llvm-project/blob/llvmorg-23.1.3/libcxx/src/shared_mutex.cpp#L23-L30)), và `lock_shared()` chờ chừng nào cờ đó còn bật ([dòng 51-58](https://github.com/llvm/llvm-project/blob/llvmorg-23.1.3/libcxx/src/shared_mutex.cpp#L51-L58)). Vì vậy cặp `outer()` và `inner()` viết bằng `std::shared_mutex` mà build với libc++ sẽ deadlock mỗi khi lần khóa đọc thứ hai rơi đúng lúc có writer đang chờ.
- **SRWLOCK của Windows** là `std::shared_mutex` của MSVC (mục 10), và [tài liệu của Microsoft](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks) dặn *"Shared mode SRW locks should not be acquired recursively as this can lead to deadlocks when combined with exclusive acquisition."*

ClickHouse gặp deadlock này với hai lần khóa đọc thuộc cùng một query nhưng nằm trên hai thread khác nhau ([`src/Common/RWLock.h`, dòng 22-40](https://github.com/ClickHouse/ClickHouse/blob/v26.8.20.9-lts/src/Common/RWLock.h#L22-L40)). `RWLockImpl` của nó phục vụ reader và writer luân phiên theo từng đợt (phase-fair): có writer chờ thì reader mới xếp hàng sau writer, như kind 2 của glibc. Khóa ở đây thuộc về query chứ không thuộc về thread. Thread thứ nhất của một query `SELECT` khóa đọc, rồi lệnh `ALTER` xin khóa ghi và chờ thread đó. Thread thứ hai của cùng query xin khóa đọc thì xếp hàng sau `ALTER`. Vòng chờ có ba bên. Thread thứ hai chờ `ALTER`. `ALTER` chờ khóa đọc của thread thứ nhất. Khóa đó được giữ tới khi cả query chạy xong, tức sau khi thread thứ hai xong. Interpreter chuyển khóa của bảng vào query plan để kéo dài vòng đời của nó ([`InterpreterSelectQuery.cpp`, dòng 1325-1328](https://github.com/ClickHouse/ClickHouse/blob/v26.8.20.9-lts/src/Interpreters/InterpreterSelectQuery.cpp#L1325-L1328)). Khóa nằm trong `table_locks` của `QueryPlanResourceHolder`, và comment ở đó ghi pipeline của query sống tới khi query xong ([`QueryPlanResourceHolder.h`, dòng 41-46](https://github.com/ClickHouse/ClickHouse/blob/v26.8.20.9-lts/src/QueryPipeline/QueryPlanResourceHolder.h#L41-L46)). Cách gỡ là cho các thread có cùng `query_id` khóa đọc mà không xếp hàng ([`RWLock.cpp`, dòng 149-184](https://github.com/ClickHouse/ClickHouse/blob/v26.8.20.9-lts/src/Common/RWLock.cpp#L149-L184)).

> Khóa đọc lồng nhau chạy được với `std::shared_mutex` trên glibc chỉ vì kind mặc định ưu tiên reader. Với kind 2 và với cửa quay, lab cho thấy nó deadlock khi có writer đang chờ (mục 4.2, mục 6.1). Theo source của libc++ và tài liệu của SRWLOCK, hai implementation đó cũng vậy (mục 10).

### 4.3. Số khóa đọc tối đa

Một rwlock của glibc cho giữ tối đa 268435455 khóa đọc cùng lúc, tức $2^{28} - 1$. Vượt số đó thì `pthread_rwlock_rdlock()` trả `EAGAIN`. Con số này đến từ cách glibc đếm reader trong một word 32 bit (mục 5.2). Kind mặc định cho cùng một thread khóa đọc lặp lại, nên một thread đủ để chạm giới hạn này. Chương trình dưới đây khóa đọc tới khi `pthread_rwlock_rdlock()` báo lỗi, rồi cho thread khác gọi các hàm của libstdc++ trên rwlock đã đầy: `try_lock_shared()` và `lock_shared()` của `std::shared_mutex`, rồi hai bản có hạn chờ của `std::shared_timed_mutex`. Chương trình còn in word trạng thái `__readers` của rwlock, và mục 5.2 giải thích các giá trị đó. Lần build thứ hai bật `_GLIBCXX_ASSERTIONS`, chế độ kiểm thêm của libstdc++:

<details>
<summary>Code</summary>

```cpp
// How many read locks can one glibc rwlock carry? The main thread takes read
// locks until pthread_rwlock_rdlock() fails; the default kind lets the same
// thread read-lock again and again. Then other threads call libstdc++ on the
// full lock:
//   1) std::shared_mutex::try_lock_shared(), once;
//   2) std::shared_mutex::lock_shared(), 5 runs: the thread retries for
//      300 ms while main samples __readers, then main unlocks once and lets
//      it in;
//   3) on a full std::shared_timed_mutex: try_lock_shared_for(100ms) once,
//      then try_lock_shared_until(system_clock + 100ms) 5 runs as in 2).
// With the argument "timed" only the first call of 3) runs: built with
// -D_GLIBCXX_ASSERTIONS, libstdc++ checks the result of glibc there.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread reader_limit.cpp -o /tmp/reader_limit && /tmp/reader_limit
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -D_GLIBCXX_ASSERTIONS reader_limit.cpp -o /tmp/reader_limit_assert
//   { /tmp/reader_limit_assert timed; echo "exit status: $?"; } 2>&1

#include <pthread.h>
#include <time.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <shared_mutex>
#include <thread>
#include <vector>

using namespace std::chrono;

// In libstdc++ 11 the pthread_rwlock_t is the only member of both classes.
static_assert(sizeof(std::shared_timed_mutex) == sizeof(pthread_rwlock_t));

static double cpu_ms(pthread_t thread) {
    clockid_t clock;
    pthread_getcpuclockid(thread, &clock);
    timespec ts;
    clock_gettime(clock, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static unsigned readers_of(pthread_rwlock_t* rw) {
    return __atomic_load_n(&rw->__data.__readers, __ATOMIC_RELAXED);
}

static unsigned long fill(pthread_rwlock_t* rw, int* rc) {
    unsigned long held = 0;
    while ((*rc = pthread_rwlock_rdlock(rw)) == 0) {
        ++held;
    }
    return held;
}

// Runs enter() on a new thread 5 times. Each time main samples __readers
// for 300 ms and reads the thread's CPU time, then unlocks one read lock so
// that the thread gets in, and takes the read lock back afterwards.
template <typename enter_type>
static void spin_runs(const char* what, pthread_rwlock_t* rw, enter_type enter) {
    std::vector<double> used, high;
    int entered_early = 0;
    int entered_after = 0;
    for (int run = 0; run < 5; ++run) {
        std::atomic<bool> entered{false};
        std::thread spinner([&] { entered = enter(); });
        long samples = 0;
        long bit31 = 0;
        const auto end = steady_clock::now() + milliseconds(300);
        while (steady_clock::now() < end) {
            ++samples;
            bit31 += readers_of(rw) >> 31;
        }
        entered_early += entered;
        used.push_back(cpu_ms(spinner.native_handle()));
        high.push_back(100.0 * bit31 / samples);
        pthread_rwlock_unlock(rw);
        spinner.join();
        entered_after += entered;
        pthread_rwlock_rdlock(rw);
    }
    std::sort(used.begin(), used.end());
    std::sort(high.begin(), high.end());
    std::printf("%s, 5 runs of 300 ms: entered in %d of 5, CPU used %.0f ms [%.0f-%.0f]; "
                "bit 31 set in %.0f%% [%.0f-%.0f] of main's reads of __readers\n",
            what, entered_early, used[2], used[0], used[4], high[2], high[0], high[4]);
    std::printf("after one unlock by main: entered in %d of 5\n", entered_after);
}

static void timed_for(std::shared_timed_mutex& tm, pthread_rwlock_t* trw) {
    std::thread([&] {
        const auto start = steady_clock::now();
        const bool got = tm.try_lock_shared_for(milliseconds(100));
        std::printf("try_lock_shared_for(100ms): %s after %.1f ms, __readers = 0x%08x\n", got ? "true" : "false",
                duration<double, std::milli>(steady_clock::now() - start).count(), readers_of(trw));
        if (got) {
            tm.unlock_shared();
            std::printf("then unlock_shared(): __readers = 0x%08x\n", readers_of(trw));
        }
    }).join();
}

int main(int argc, char** argv) {
    std::shared_timed_mutex tm;
    auto* trw = reinterpret_cast<pthread_rwlock_t*>(&tm);
    int rc = 0;
    if (argc > 1 && std::strcmp(argv[1], "timed") == 0) {
        // The assertion message goes to stdout, so flush every line before abort().
        std::setvbuf(stdout, nullptr, _IOLBF, 0);
        std::printf("std::shared_timed_mutex, read locks held: %lu\n", fill(trw, &rc));
        timed_for(tm, trw);
        return 0;
    }

    std::shared_mutex m;
    auto* rw = static_cast<pthread_rwlock_t*>(m.native_handle());
    const auto start = steady_clock::now();
    const unsigned long held = fill(rw, &rc);
    const double seconds = duration<double>(steady_clock::now() - start).count();
    std::printf("read locks held: %lu (%.1f s), next rdlock: %s, __readers = 0x%08x\n",
            held, seconds, strerrorname_np(rc), readers_of(rw));

    bool got = true;
    std::thread([&] { got = m.try_lock_shared(); }).join();
    std::printf("1) try_lock_shared() from another thread: %s\n", got ? "true" : "false");

    spin_runs("2) lock_shared()", rw, [&] {
        m.lock_shared();
        m.unlock_shared();
        return true;
    });

    const unsigned long theld = fill(trw, &rc);
    std::printf("3) std::shared_timed_mutex, read locks held: %lu, __readers = 0x%08x\n", theld, readers_of(trw));
    timed_for(tm, trw);
    pthread_rwlock_rdlock(trw);
    spin_runs("3) try_lock_shared_until(system_clock + 100ms)", trw, [&] {
        if (!tm.try_lock_shared_until(system_clock::now() + milliseconds(100))) {
            return false;
        }
        tm.unlock_shared();
        return true;
    });

    for (unsigned long i = 0; i < held; ++i) {
        pthread_rwlock_unlock(rw);
    }
    for (unsigned long i = 0; i < theld; ++i) {
        pthread_rwlock_unlock(trw);
    }
    std::printf("all released: __readers = 0x%08x and 0x%08x\n", readers_of(rw), readers_of(trw));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread reader_limit.cpp -o /tmp/reader_limit && /tmp/reader_limit
# -> read locks held: 268435455 (1.7 s), next rdlock: EAGAIN, __readers = 0x7ffffff8
# -> 1) try_lock_shared() from another thread: false
# -> 2) lock_shared(), 5 runs of 300 ms: entered in 0 of 5, CPU used 300 ms [300-300]; bit 31 set in 22% [16-24] of main's reads of __readers
# -> after one unlock by main: entered in 5 of 5
# -> 3) std::shared_timed_mutex, read locks held: 268435455, __readers = 0x7ffffff8
# -> try_lock_shared_for(100ms): true after 0.0 ms, __readers = 0x7ffffff8
# -> then unlock_shared(): __readers = 0x7ffffff0
# -> 3) try_lock_shared_until(system_clock + 100ms), 5 runs of 300 ms: entered in 0 of 5, CPU used 300 ms [299-300]; bit 31 set in 15% [14-15] of main's reads of __readers
# -> after one unlock by main: entered in 5 of 5
# -> all released: __readers = 0x00000000 and 0x00000000
g++ -std=c++17 -O2 -Wall -Wextra -pthread -D_GLIBCXX_ASSERTIONS reader_limit.cpp -o /tmp/reader_limit_assert
{ /tmp/reader_limit_assert timed; echo "exit status: $?"; } 2>&1
# -> std::shared_timed_mutex, read locks held: 268435455
# -> /usr/include/c++/11/shared_mutex:640: bool std::shared_timed_mutex::try_lock_shared_until(const std::chrono::time_point<std::chrono::_V2::steady_clock, _Duration>&) [with _Duration = std::chrono::duration<long int, std::ratio<1, 1000000000> >]: Assertion '__ret == 0' failed.
# -> bash: line 1: 925453 Aborted                 (core dumped) /tmp/reader_limit_assert timed
# -> exit status: 134
```

</details>

- **Lần khóa thứ 268435456 trả `EAGAIN`.** Main giữ được đúng 268435455 khóa đọc. Giá trị `__readers` in ra ở dòng đó giải thích ở mục 5.2.
- **`try_lock_shared()` trả `false`.** libstdc++ đổi cả `EBUSY` lẫn `EAGAIN` thành `false` ([`shared_mutex`, dòng 237-248](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L237-L248)).
- **`lock_shared()` gọi lại liên tục.** Gặp `EAGAIN`, nó gọi lại `pthread_rwlock_rdlock()` ngay ([dòng 220-235](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L220-L235)). Trong 5 lần thử, mỗi lần 300 ms, thread đó tốn 300 ms CPU (median), trong khi thread ngủ chờ ở trường hợp 2 của mục 4.1 chỉ tốn 0.04 ms. Main unlock một lần thì thread gọi `lock_shared()` mới vào được, ở cả 5 lần. Phần về bit 31 ở cuối dòng output đó giải thích ở mục 5.2.
- **Hai bản có hạn chờ của `std::shared_timed_mutex` xử lý `EAGAIN` khác nhau.** `try_lock_shared_for()` đi qua `try_lock_shared_until()` theo `steady_clock` (mục 5.1). Bản đó chỉ đổi `ETIMEDOUT` và `EDEADLK` thành `false`. Sau hai mã đó chỉ còn `__glibcxx_assert(__ret == 0)`, rỗng khi không bật `_GLIBCXX_ASSERTIONS`, nên gặp `EAGAIN` thì trả `true` mà không giữ khóa nào ([dòng 633-641](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L633-L641)). Lab cho đúng kết quả đó: `true` sau 0.0 ms, và `__readers` không đổi. Lần `unlock_shared()` sau đó vì vậy trả mất một khóa đọc của main: số khóa đọc glibc đếm giảm đi 1 dù main không unlock. Đây là lỗi [A] ở mục 5.7.
- **Build với `_GLIBCXX_ASSERTIONS` thì chương trình dừng ngay ở chỗ đó.** `__glibcxx_assert` in dòng 640 của header rồi gọi `abort()`, nên exit status là `134`.
- **Bản theo `system_clock` gọi lại khi gặp `EAGAIN`** ([dòng 608-610](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L608-L610)). glibc trả `EAGAIN` trước khi xét hạn chờ ([`pthread_rwlock_common.c`, dòng 370-379](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L370-L379)), nên hạn 100 ms không có tác dụng. Ở cả 5 lần, lời gọi quay suốt 300 ms, tốn 300 ms CPU (median), và chỉ vào được khi main unlock một lần.

Chỉ code khóa đọc lồng nhau mà quên unlock mới chạm được giới hạn này. Linux không cho quá 4194304 thread trên cả hệ thống (`PID_MAX_LIMIT`, [`include/linux/threads.h`, dòng 30-35](https://github.com/torvalds/linux/blob/v6.8/include/linux/threads.h#L30-L35)), nên muốn chạm giới hạn 268435455 thì trung bình mỗi thread phải giữ cùng lúc ít nhất $268435455 / 4194304 \approx 64$ khóa đọc.

## 5. Cài đặt trên Linux

Mục này đi từ trên xuống: lớp vỏ của libstdc++ (5.1), word trạng thái và đường đi của từng thao tác trong glibc (5.2-5.4), rồi các lời gọi futex (5.5). Hai mục cuối là hai đường ít gặp, hết hạn chờ (5.6) và bộ đếm reader bị lệch (5.7). Mục 6 và 7 chỉ cần mục 5.2 và 5.3.

### 5.1. libstdc++

Trong libstdc++ 11, `std::shared_mutex` chỉ là vỏ (wrapper) của `pthread_rwlock_t` ([`include/std/shared_mutex`, dòng 409-440](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L409-L440)). Khi có `pthread_rwlock_t` thì `_GLIBCXX_USE_PTHREAD_RWLOCK_T` bằng 1, và class chứa đúng một `__shared_mutex_pthread`:

- **Khởi tạo bằng `PTHREAD_RWLOCK_INITIALIZER`** ([dòng 156-157](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L156-L157)), tức kind 0, ưu tiên reader (mục 3.3).
- **`lock()` và `lock_shared()` đổi `EDEADLK` thành `std::system_error`** ([dòng 190-198](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L190-L198), [dòng 220-235](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L220-L235)). `lock_shared()` còn gọi lại khi gặp `EAGAIN` (mục 4.3).
- **`try_lock()` và `try_lock_shared()` trả `false` khi gặp `EBUSY`**, và `try_lock_shared()` cả khi gặp `EAGAIN` ([dòng 200-208](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L200-L208), [dòng 237-248](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L237-L248)).
- **`unlock_shared()` gọi `unlock()`** ([dòng 250-254](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L250-L254)), và cả hai xuống `pthread_rwlock_unlock()`.
- **`std::shared_timed_mutex` dựng trên cùng lớp đó** khi có cả `pthread_rwlock_t` lẫn `pthread_mutex_timedlock()`, tức khi có cả hai macro `_GLIBCXX_USE_PTHREAD_RWLOCK_T` và `_GTHREAD_USE_MUTEX_TIMEDLOCK` ([dòng 444-448](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L444-L448)). `try_lock_for()` và `try_lock_shared_for()` cộng hạn chờ vào `steady_clock::now()` ([dòng 458-462](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L458-L462), [dòng 477-485](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L477-L485), [dòng 493-501](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L493-L501)). Bản `until` cho `steady_clock` gọi `pthread_rwlock_clockwrlock()` và `pthread_rwlock_clockrdlock()` với `CLOCK_MONOTONIC` ([dòng 546](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L546), [dòng 633](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L633)). `CLOCK_MONOTONIC` không nhảy theo khi đồng hồ hệ thống bị đặt lại, nên hạn chờ cũng không nhảy theo ([`clock_gettime(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/clock_gettime.2.html)). Mục 5.5 cho thấy lời gọi futex dùng đồng hồ này. Ở bản `until` cho `steady_clock`, `EDEADLK` không thành exception mà thành `false` ([dòng 548-551](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L548-L551), [dòng 637-638](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L637-L638)). Riêng `try_lock_shared_until()` cho `system_clock` gọi lại khi gặp `EDEADLK` hay `EAGAIN` ([dòng 608-610](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L608-L610)), nên có thể quay mãi (mục 4.1, mục 4.3).
- **Nhánh `__shared_mutex_cv` cài theo N2406**, giống libc++ ở mục 4.2 ([dòng 260-404](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L260-L404)). `std::shared_mutex` chỉ dùng nó khi thiếu `pthread_rwlock_t` ([dòng 430-439](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L430-L439)), còn `std::shared_timed_mutex` dùng nó cả khi thiếu `pthread_mutex_timedlock()`. GCC 16.2 vẫn dùng `pthread_rwlock_t` khi có ([`shared_mutex` của GCC 16.2, dòng 442-451](https://github.com/gcc-mirror/gcc/blob/releases/gcc-16.2.0/libstdc++-v3/include/std/shared_mutex#L442-L451)).

Kiểm trên file chạy thật. Chương trình dưới đây là bảng cấu hình ở mục 3.1. Nó chỉ dùng API C++, nhưng các symbol rwlock nó gọi đều là của pthread:

<details>
<summary>Code</summary>

```cpp
// The config table of section 3.1 as a whole program. It uses only the C++
// API, yet the symbols it imports are the pthread rwlock functions.
// Build, then list the imported rwlock symbols:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread config.cpp -o /tmp/config
//   nm -D --undefined-only /tmp/config | awk '/rwlock/ {print $1, $2}'

#include <map>
#include <mutex>
#include <shared_mutex>
#include <string>

class config {
public:
    std::string get(const std::string& key) const {
        std::shared_lock<std::shared_mutex> lock(mutex_);  // many readers at once
        auto it = values_.find(key);
        return it == values_.end() ? std::string() : it->second;
    }
    void set(const std::string& key, const std::string& value) {
        std::unique_lock<std::shared_mutex> lock(mutex_);  // one writer, no readers
        values_[key] = value;
    }
private:
    mutable std::shared_mutex mutex_;
    std::map<std::string, std::string> values_;
};

int main() {
    config c;
    c.set("mode", "scan");
    return c.get("mode") == "scan" ? 0 : 1;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread config.cpp -o /tmp/config
nm -D --undefined-only /tmp/config | awk '/rwlock/ {print $1, $2}'
# -> U pthread_rwlock_rdlock@GLIBC_2.34
# -> U pthread_rwlock_unlock@GLIBC_2.34
# -> U pthread_rwlock_wrlock@GLIBC_2.34
grep -E 'define (_GLIBCXX_USE_PTHREAD_RWLOCK_(T|CLOCKLOCK)|_GTHREAD_USE_MUTEX_TIMEDLOCK) ' /usr/include/x86_64-linux-gnu/c++/11/bits/c++config.h
# -> #define _GLIBCXX_USE_PTHREAD_RWLOCK_CLOCKLOCK 1
# -> #define _GLIBCXX_USE_PTHREAD_RWLOCK_T 1
# -> #define _GTHREAD_USE_MUTEX_TIMEDLOCK 1
echo | g++ -dM -E -x c++ - | grep -w _GNU_SOURCE
# -> #define _GNU_SOURCE 1
```

</details>

- **`nm` chỉ thấy ba hàm của glibc**: `pthread_rwlock_rdlock`, `pthread_rwlock_wrlock` và `pthread_rwlock_unlock`. `unlock_shared()` không có symbol riêng, vì nó gọi cùng `pthread_rwlock_unlock`.
- **`c++config.h` bật `_GLIBCXX_USE_PTHREAD_RWLOCK_T`, `_GTHREAD_USE_MUTEX_TIMEDLOCK` và `_GLIBCXX_USE_PTHREAD_RWLOCK_CLOCKLOCK`**, nên cả hai kiểu C++ đi qua `pthread_rwlock_t`, và bản có hạn chờ dùng `CLOCK_MONOTONIC`.
- **Lệnh cuối cho thấy `g++` định nghĩa sẵn `_GNU_SOURCE`** (mục 3.2).

### 5.2. Trạng thái trong glibc

Rwlock của glibc được thiết kế cho tải gồm phần lớn là reader. Khi rwlock đang hay vừa do reader giữ, khóa đọc chỉ là một lệnh cộng atomic. Unlock khóa đọc chỉ là một lần CAS khi không có writer chen vào. Tải chủ yếu là writer được coi là thứ yếu ([`pthread_rwlock_common.c`, dòng 40-46](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L40-L46)). Để làm được vậy, glibc ghép hai khóa nội bộ, khác với khóa đọc và khóa ghi ở mục 2, vào một rwlock ([dòng 59-63](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L59-L63)):

- **Khóa giữa các writer** chọn ra đúng một writer chính (primary writer) trong số các writer đang xin khóa ghi. Writer chính có thể đang giữ khóa, hay đang chờ reader ra.
- **Khóa chọn giai đoạn** (phase) quyết định rwlock đang thuộc về reader, gọi là giai đoạn đọc (read phase), hay thuộc về writer chính, gọi là giai đoạn ghi (write phase).

Cả hai khóa nằm trong một word 32 bit, `__readers`, cùng với số khóa đọc. Các bit của nó được định nghĩa trong [`pthreadP.h`, dòng 162-171](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L162-L171):

- **WP** (`PTHREAD_RWLOCK_WRPHASE`, bit 0): đang ở giai đoạn ghi. Bằng 0 là giai đoạn đọc.
- **WL** (`PTHREAD_RWLOCK_WRLOCKED`, bit 1): đã có writer chính, tức thread đã bật được bit này từ 0 lên 1.
- **RW** (`PTHREAD_RWLOCK_RWAITING`, bit 2, viết tắt của readers waiting): có thể có reader đang chờ vì writer được ưu tiên. Chỉ kind 2 bật bit này, và reader hết hạn chờ không tắt nó (mục 5.6).
- **R** (bit 3-31): số khóa đọc đang giữ hoặc đang xin, tức bộ đếm reader. Mỗi lần khóa đọc cộng 8 vào `__readers`.

R có 29 bit, nhưng glibc chỉ cho dùng 28 bit. Khóa đọc cộng 8 trước rồi mới kiểm tràn, nên mỗi thread đang xin có thể tạm đẩy R vượt ngưỡng rồi mới trừ lại. Vì vậy glibc coi là tràn ngay khi bit 31 bật. Bit 31 không dùng để đếm mà làm vùng đệm cho các lần cộng 8 chưa kịp trừ lại. Vì vậy R chỉ dùng bit 3 tới bit 30, và tối đa là $2^{28} - 1 = 268435455$ ([`pthread_rwlock_common.c`, dòng 353-379](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L353-L379), [`pthreadP.h`, dòng 163-168](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L163-L168)). Comment của glibc giả định số thread chạy cùng lúc nhỏ hơn $2^{28}$, nên các lần cộng dở không bao giờ làm `__readers` vượt quá 32 bit ([dòng 357-369](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L357-L369)).

Lab ở mục 4.3 in đúng các trạng thái này. Rwlock đầy có `__readers` là `0x7ffffff8`, tức 268435455 dịch trái 3 bit. Lần khóa thứ 268435456 cộng 8 vào đó làm bit 31 bật, nên glibc trừ lại 8 rồi trả `EAGAIN`. Trong lúc thread kia gọi lại `lock_shared()` liên tục, main đọc `__readers` và có lúc thấy bit 31 bật: thread kia vừa cộng 8 mà chưa kịp trừ lại. Lab chỉ cho thấy trạng thái đó bắt gặp được. Tỉ lệ in ra là của một lần chạy, không phải một hằng số của glibc.

Thread phải chờ thì ngủ trên futex (mục 3 của [mutex.md](../../mutex.md)). glibc gần như không ngủ trên `__readers`, vì hai lý do ([dòng 97-106](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L97-L106)). Thứ nhất, thread chờ hai điều khác nhau: chờ đổi giai đoạn, và chờ writer chính unlock. Thứ hai, số khóa đọc đổi mỗi lần có reader vào ra. Nếu writer ngủ trên `__readers`, nó phải gọi `futex_wait` với giá trị vừa đọc, và chỉ cần một reader vào hay ra ở giữa là `futex_wait` trả `EAGAIN` ngay (mục 3.1 của [mutex.md](../../mutex.md)). Vì vậy mỗi điều kiện chờ có futex word riêng: `__wrphase_futex` và `__writers_futex`. Ngoại lệ duy nhất là reader của kind 2 chờ writer đi trước, trạng thái #4a ở bảng cuối mục này. Lúc đó rwlock còn ở giai đoạn đọc và đã có writer chính chờ. Reader mới đứng chờ mà không cộng vào R, chỉ reader cũ unlock, nên R chỉ có thể giảm và số lần `futex_wait` thất bại có giới hạn. glibc vì vậy ngủ thẳng trên `__readers` cho đơn giản ([dòng 163-168](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L163-L168)).

Hai futex word `__wrphase_futex` và `__writers_futex` có bit `PTHREAD_RWLOCK_FUTEX_USED` (giá trị 2, từ đây gọi là `FUTEX_USED`), cùng vai với giá trị 2 của futex word ở mutex thường (mục 3.1 của [mutex.md](../../mutex.md)). `__readers` không có bit này: giá trị 2 trong `__readers` là WL. Thread sắp ngủ bật bit này trước, và thread unlock chỉ gọi `futex_wake` khi thấy nó ([dòng 153-161](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L153-L161)). Nhờ vậy khi chưa thread nào từng ngủ thì unlock không có syscall nào.

Thread đang chờ đổi giai đoạn lại không được tự đi tiếp khi thấy WP đã đổi, vì POSIX cho hủy rwlock ngay khi không còn ai giữ ([dòng 104-127](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L104-L127)). Bảng dưới đây là chuyện xảy ra nếu reader X đang chờ writer W mà tự đi tiếp:

<div align="center">

| Bước | Writer W unlock | Reader X đang chờ |
|---:|:---|:---|
| 1 | Tắt WL và WP trong `__readers` | |
| 2 | | Thấy giai đoạn đọc, đi tiếp mà không chờ futex word |
| 3 | | Đọc xong, unlock, gọi `pthread_rwlock_destroy()` rồi giải phóng bộ nhớ |
| 4 | Ghi `__wrphase_futex` vào vùng nhớ đã giải phóng | |

</div>

Vì vậy thread chờ chỉ đi tiếp khi thấy chính futex word đổi, và lần ghi futex word đó là lần ghi cuối của thread unlock vào rwlock. Sau lần ghi đó, thread unlock còn có thể gọi `futex_wake` trên word ấy, cả khi vùng nhớ đã bị giải phóng. Việc này vô hại, vì `FUTEX_WAKE` không ghi gì vào word ([dòng 111-114](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L111-L114)). Nếu vùng nhớ đã thành futex word của thứ khác, thread chờ ở đó chỉ bị đánh thức thừa (spurious wake-up), rồi tự kiểm lại điều kiện của nó.

Note gọi cách này là bàn giao giai đoạn, comment của glibc gọi là *explicit hand-over* ([dòng 126-127](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L126-L127)). Thread unlock đổi giai đoạn thay cho thread đang chờ, rồi ghi futex word và đánh thức thread đó. Thread được đánh thức không phải tranh lại khóa, vì nó đã được tính vào R hay đã là writer chính từ trước. Đây là handoff theo nghĩa ở mục 3.6 của [mutex.md](../../mutex.md): unlock chuyển khóa cho thread đang chờ.

Bàn giao giữa writer (mục 3.3) là cơ chế khác, chỉ có ở kind 1 và 2. Writer unlock giữ nguyên WL và đặt một token, và writer đã đăng ký nào lấy được token trước thì thành writer chính ([dòng 139-147](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L139-L147)). Không thread nào được chọn trước, nên đây không phải handoff.

Trong glibc 2.35, `pthread_rwlock_t` trên x86-64 dài 56 byte ([`struct_rwlock.h`, dòng 23-55](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/struct_rwlock.h#L23-L55)). Bảng dưới đây là cả 56 byte. Offset của các field chính được in ở dòng đầu của lab mục 5.4, và gdb in cả 56 byte ở cuối mục đó:

<div align="center">

| Offset | Độ dài | Field | Vai trò |
|---:|---:|:---|:---|
| 0 | 4 | `__readers` | Word trạng thái: số khóa đọc R và ba bit cờ |
| 4 | 4 | `__writers` | Số writer đăng ký chờ, chỉ dùng ở kind 1 và 2. Bit 31 là token `WRHANDOVER` |
| 8 | 4 | `__wrphase_futex` | Futex word chờ đổi giai đoạn |
| 12 | 4 | `__writers_futex` | Futex word chờ writer chính unlock |
| 16 | 8 | `__pad3`, `__pad4` | Không dùng |
| 24 | 4 | `__cur_writer` | TID của writer đang giữ khóa, `0` nếu không có |
| 28 | 4 | `__shared` | `0` là futex private, khác 0 là dùng chung giữa process (mục 9) |
| 32 | 16 | `__rwelision`, `__pad1`, `__pad2` | Không dùng trong glibc 2.35 |
| 48 | 4 | `__flags` | Kind: 0, 1 hoặc 2 |
| 52 | 4 | | Padding cho đủ 56 byte |

</div>

Thread vừa đổi WP ghi 0 hay 1 vào `__wrphase_futex` ngay sau lần CAS đổi WP. Writer chính ghi 1 vào `__writers_futex` ngay sau khi bật WL, và ghi 0 ngay trước khi tắt WL. Thread sắp ngủ trên một trong hai word thì bật thêm `FUTEX_USED` trong word đó. Hai futex word chỉ được ghi sau lần đổi `__readers`, nên mỗi word có một khoảng thời gian ngắn (window) mà giá trị của nó chưa khớp `__readers`. Note gọi khoảng đó là khe. `__wrphase_futex` còn giữ giá trị của giai đoạn trước, ngay sau lần CAS đổi WP ([dòng 104-106](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L104-L106)). `__writers_futex` còn là 0 trong khi writer chính đã bật WL mà chưa kịp ghi 1 ([dòng 132-138](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L132-L138)). Mục 5.3 nói thread chờ xử lý hai khe đó thế nào.

Hình dưới đây là các trạng thái của `__readers` và các thao tác chuyển giữa chúng. Số hiệu #1-#8 lấy từ comment đầu `pthread_rwlock_common.c` ([dòng 69-95](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L69-L95)). Mũi tên đỏ là lúc reader cuối cùng bàn giao giai đoạn cho writer, mũi tên tím là lúc writer bàn giao giai đoạn cho reader. Hai trạng thái thoáng qua #3 và #6 không có khối riêng, mà ghi trên mũi tên đi qua chúng. Hình chỉ vẽ một đường hết hạn chờ, từ #4:

<p align="center">
  <img src="images/readers_states.svg" alt="Máy trạng thái của __readers: giai đoạn đọc #1, #2, #4, #4a và giai đoạn ghi #5, #7, #8, cùng các thao tác rdlock, wrlock, rdunlock, wrunlock, hết hạn chờ và bàn giao giữa hai writer">
</p>

<div align="center">

| Trạng thái | WP | WL | R | RW | Nghĩa |
|:---|---:|---:|:---|---:|:---|
| #1 | 0 | 0 | 0 | 0 | Rỗi, ở giai đoạn đọc |
| #2 | 0 | 0 | > 0 | 0 | Reader đang giữ |
| #3 | 0 | 1 | 0 | 0 | Không ai giữ, một writer sắp bắt đầu giai đoạn ghi |
| #4 | 0 | 1 | > 0 | 0 | Reader đang giữ, writer chính chờ được bàn giao giai đoạn |
| #4a | 0 | 1 | > 0 | 1 | Như #4, và có reader mới đang chờ vì writer được ưu tiên |
| #5 | 1 | 0 | 0 | 0 | Rỗi, nhưng vẫn ở giai đoạn ghi |
| #6 | 1 | 0 | > 0 | 0 | Giai đoạn ghi, reader đang chuyển sang giai đoạn đọc |
| #7 | 1 | 1 | 0 | 0 | Writer đang giữ |
| #8 | 1 | 1 | > 0 | 0 | Writer đang giữ, reader chờ được bàn giao giai đoạn |

</div>

### 5.3. Đường đi của reader và writer

Dưới đây là các bước của bốn thao tác, kèm dòng code trong `nptl/pthread_rwlock_common.c` của glibc 2.35. Đường hết hạn chờ ở mục 5.6, bản `try` ở cuối mục này.

**Khóa đọc** ([dòng 280-523](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L280-L523)):

1. Hạn chờ không hợp lệ thì trả `EINVAL` ([dòng 292-294](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L292-L294)). Chính thread này đang giữ khóa ghi thì trả `EDEADLK` ([dòng 296-300](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L296-L300)).
2. Chỉ ở kind 2: nếu đang ở giai đoạn đọc, WL bật và R > 0 thì bật RW rồi ngủ trên futex `__readers`, chưa cộng gì ([dòng 310-348](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L310-L348)). R = 0 nghĩa là writer chính chưa bắt đầu giai đoạn ghi (#3). Lúc đó reader và writer chính tranh nhau xem ai đổi giai đoạn trước. Comment của glibc chấp nhận cuộc đua (race) đó, nên reader không chờ mà đi tiếp bước 3 ([dòng 302-309](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L302-L309)).
3. Cộng 8 vào `__readers` bằng một lệnh `fetch_add` ([dòng 353-355](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L353-L355)). Tràn thì trừ lại và trả `EAGAIN` ([dòng 370-379](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L370-L379)).
4. Đang ở giai đoạn đọc thì xong, **kể cả khi WL đang bật** ([dòng 390-391](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L390-L391)). Ưu tiên reader nằm ở đúng phép kiểm này.
5. Đang ở giai đoạn ghi mà không có writer chính (#6): dùng CAS tắt WP, tự mở giai đoạn đọc, rồi đặt `__wrphase_futex` về 0 và đánh thức thread ngủ trên đó ([dòng 395-420](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L395-L420)). Thread ngủ ở đó là các reader thua lần CAS này.
6. Còn lại: đã có writer chính (#8), hoặc CAS ở bước 5 thất bại vì một reader khác vừa tắt WP trước. Reader không phân biệt được hai trường hợp này, nên trong cả hai đều chờ bàn giao giai đoạn qua `__wrphase_futex` ([dòng 427-429](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L427-L429)). Reader ngủ trên `__wrphase_futex` khi word đó là 1, tức giai đoạn ghi, không kể bit `FUTEX_USED`. Thấy 0 thì reader chưa đi tiếp ngay, mà đọc lại `__readers`. Nếu WP đã tắt, giai đoạn đọc đã được bàn giao, và reader đi tiếp. Nếu WP còn bật, số 0 là giá trị cũ của giai đoạn đọc trước mà writer chưa kịp ghi 1 (khe ở mục 5.2), và reader lặp lại mà không ngủ (dòng [427-446](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L427-L446), [449-520](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L449-L520)).

**Unlock khóa đọc** ([dòng 224-277](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L224-L277)):

1. Trừ 8 bằng một vòng CAS ([dòng 232-258](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L232-L258)). Nếu đây là reader cuối cùng và WL đang bật, cùng lần CAS đó bật WP. Reader cuối cùng cũng tắt RW ([dòng 240-245](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L240-L245)).
2. Vừa bật WP thì đặt `__wrphase_futex` = 1 và đánh thức mọi thread ngủ trên đó ([dòng 259-273](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L259-L273)). Đó là lúc bàn giao giai đoạn cho writer chính.
3. Vừa tắt RW thì đánh thức các reader ngủ trên `__readers` ([dòng 274-276](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L274-L276)).

**Khóa ghi** ([dòng 587-950](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L587-L950)):

1. Kiểm `EINVAL` ([dòng 597-599](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L597-L599)) và `EDEADLK` ([dòng 601-605](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L601-L605)) như khóa đọc.
2. Bật WL bằng một lệnh `fetch_or` ([dòng 622-623](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L622-L623)). WL đã bật sẵn tức đã có writer chính khác. Khi đó writer ở kind 1 và 2 tăng `__writers` để đăng ký chờ ([dòng 627-636](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L627-L636)). Writer ở mọi kind chỉ ngủ trên `__writers_futex` khi word đó là 1 hay 3, tức đang có writer chính, có hoặc không bit `FUTEX_USED`. Thấy 0 thì chưa ngủ được, vì writer chính vừa unlock hay writer chính mới chưa kịp ghi 1. Khi đó writer đọc lại `__readers` và thử bật WL lần nữa ([dòng 701-720](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L701-L720)).
3. Thành writer chính thì đặt `__writers_futex` = 1. Writer vừa được đánh thức trên word này thì đặt 3, tức giữ `FUTEX_USED`. Nó không biết còn writer nào khác ngủ ở đó không, nên lần unlock của nó phải gọi `futex_wake` cho chắc (dòng [721-729](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L721-L729), [778-780](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L778-L780)). Mutex thường cũng vậy: thread vừa thức dậy lock bằng cách đổi futex word thành 2, không phải 1 (mục 3.2 của [mutex.md](../../mutex.md)).
4. Đang ở giai đoạn ghi (#5, #6) thì có khóa ngay, không CAS, không chờ ([dòng 782-784](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L782-L784)). Reader ở #6 đã cộng 8 mà chưa kịp tắt WP sẽ thấy WL, và chờ writer này ở #8.
5. Giai đoạn đọc mà không có reader: CAS bật WP, đặt `__wrphase_futex` = 1, xong ([dòng 786-805](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L786-L805)).
6. Có reader (#4): ngủ trên `__wrphase_futex` khi word đó là 0, tức giai đoạn đọc. Như bước 6 của khóa đọc, thấy word khác 0 thì writer đọc lại `__readers` và chỉ đi tiếp khi WP đã bật ([dòng 809-944](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L809-L944)).
7. Ghi TID vào `__cur_writer` ([dòng 946-948](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L946-L948)).

**Unlock khóa ghi** ([dòng 526-584](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L526-L584)):

1. Xóa `__cur_writer`, đặt `__writers_futex` về 0, và nhớ word đó có `FUTEX_USED` không ([dòng 531-536](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L531-L536)).
2. Ở kind 1 và 2, nếu `__writers` khác 0: bật bit `WRHANDOVER` trong `__writers` và giữ nguyên WL ([dòng 538-554](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L538-L554)). Đó là bàn giao giữa hai writer. Writer đã đăng ký nào CAS lấy được token trước thì thành writer chính, kể cả writer vừa tới hay chính writer vừa unlock ([dòng 669-693](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L669-L693)). WL không lúc nào tắt, nên không reader nào lấy được khóa giữa hai writer.
3. Còn lại: dùng CAS tắt WL, và tắt luôn WP nếu có reader đang chờ ([dòng 556-568](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L556-L568)). Có reader thì đặt `__wrphase_futex` về 0 và đánh thức chúng ([dòng 569-578](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L569-L578)). Đó là bàn giao giai đoạn cho reader.
4. `__writers_futex` có `FUTEX_USED` thì đánh thức một writer ([dòng 580-583](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L580-L583)).

**Thứ tự bộ nhớ** (memory ordering). Ở đường nhanh, mọi lần đổi `__readers` để lấy khóa dùng `acquire`: `fetch_add` của khóa đọc (dòng [353](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L353)), `fetch_or` của khóa ghi (dòng [622](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L622)), và các CAS ở dòng [402](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L402), [646](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L646), [795](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L795). Thread phải chờ thì lấy khóa ở lần đọc lại `__readers` sau khi thức, cũng bằng `acquire`: dòng [512](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L512) cho reader chờ ở #8, dòng [941](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L941) cho writer chờ reader ra ở #4. Hai đường hết hạn mà vẫn lấy được khóa (mục 5.6) dùng fence `acquire` ở dòng [489](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L489) và [923](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L923). Writer hết hạn mà gặp token `WRHANDOVER` lấy token bằng CAS `acquire` ở dòng [746](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L746). Unlock dùng CAS `release` trên `__readers`: dòng [254](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L254) cho khóa đọc, dòng [561](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L561) cho khóa ghi. Bàn giao giữa writer cũng là một cặp như vậy, trên `__writers`: writer unlock đặt token bằng CAS `release` (dòng [548](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L548)), writer lấy token bằng CAS `acquire` (dòng [685](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L685)). Reader cuối cùng còn chạy một fence `acquire` trước khi ghi 1 vào `__wrphase_futex` (dòng [269](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L269)). Theo comment ở đó, fence này để lần ghi đó đứng sau lần ghi 0 của reader đã mở giai đoạn đọc, còn mọi quan hệ đồng bộ khác đi qua `__readers` (dòng [261-268](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L261-L268)). Với bảng cấu hình ở mục 3.1, bảo đảm ở mục 2 của [mutex.md](../../mutex.md) có hai chiều:

- **Writer trước, reader sau**: chuỗi mà `set()` ghi trước `unlock()` (`release`) được `get()` thấy trọn vẹn sau `lock_shared()` (`acquire`), không thấy nửa cũ nửa mới.
- **Reader trước, writer sau**: lần copy chuỗi của `get()` trước `unlock_shared()` (`release`) xảy ra trước lần ghi của `set()` sau `lock()` (`acquire`), nên writer không sửa chuỗi trong lúc reader còn copy. Writer đã phải chờ thì đồng bộ với reader cuối cùng qua CAS `release` của reader đó (dòng [254](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L254)) và lần đọc `acquire` sau khi thức (dòng [941](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L941)).

**Bản `try`** không ngủ và không kiểm `__cur_writer`:

- `pthread_rwlock_tryrdlock()` cộng 8 bằng một vòng CAS. Ở giai đoạn đọc, nó lấy được khóa, trừ khi là kind 2 và WL đang bật. Ở giai đoạn ghi, nó chỉ lấy được khi không có writer chính, và khi đó tự tắt WP như bước 5 của khóa đọc ([`pthread_rwlock_tryrdlock.c`, dòng 39-112](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_tryrdlock.c#L39-L112)).
- `pthread_rwlock_trywrlock()` lấy được khi WL tắt và R = 0 (#1, #5), hay ở #6 với kind 1 và 2. Nó bật cả WP lẫn WL trong một lần CAS ([`pthread_rwlock_trywrlock.c`, dòng 27-65](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_trywrlock.c#L27-L65)).
- Mọi trường hợp khác trả `EBUSY` ngay. Riêng `tryrdlock` trả `EAGAIN` khi R tràn ([`pthread_rwlock_tryrdlock.c`, dòng 72-73](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_tryrdlock.c#L72-L73)).

Ba chi tiết giải thích các con số ở mục 5.4 và 5.5:

- **`FUTEX_USED` có thể còn lại sau khi thread đang ngủ đã thức**, như số 3 ở bước 3 của khóa ghi. Khi đó `futex_wake` vẫn được gọi, và kernel trả 0 vì không còn ai để đánh thức (mục 5.5).
- **Đánh thức tất cả trên `__wrphase_futex`, một thread trên `__writers_futex`.** Thread chờ đổi giai đoạn có thể là nhiều reader, nên glibc dùng `INT_MAX` (dòng [272](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L272), [417](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L417), [577](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L577)). Chỉ một writer được làm writer chính, nên glibc đánh thức 1 writer ([dòng 583](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L583)).
- **Không spin trước khi ngủ, nhưng có lặp ở ba khe.** Chỗ lẽ ra spin trước khi ngủ chỉ có comment `TODO Spin first` ([dòng 317](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L317)) và `TODO Spin until WRLOCKED is 0` ([dòng 639](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L639)). Vì vậy, ngoài ba khe dưới đây, thread chờ gần như không tốn CPU: 0.04 ms CPU cho 500 ms chờ ở trường hợp 2 của mục 4.1. Khe thứ nhất là lúc `__wrphase_futex` còn giữ giá trị của giai đoạn trước (bước 6 của khóa đọc và khóa ghi). Khe thứ hai là lúc `__writers_futex` còn là 0 trong khi đã có writer chính (bước 2 của khóa ghi). Khe thứ ba là lúc đã hết hạn mà giai đoạn vừa được bàn giao cho thread đang chờ (dòng [490-499](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L490-L499), [924-931](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L924-L931)). Khi thread đang đổi trạng thái không bị preempt giữa lần đổi `__readers` và lần ghi futex word, mỗi khe chỉ dài vài lệnh.

Hai khe đầu dựng lại được. Chương trình dưới đây giữ khóa ghi rồi ghi 0 vào một futex word, đúng như lúc writer vừa đổi `__readers` mà chưa kịp ghi 1. Phần 1 ghi vào `__wrphase_futex` với một reader chờ, phần 2 ghi vào `__writers_futex` với một writer chờ. Nó đo CPU của thread đang chờ trong 200 ms, trước và sau khi ghi 1, qua 5 lần chạy mỗi phần:

<details>
<summary>Code</summary>

```cpp
// Two waits that spin instead of sleeping while a futex word is stale.
//   1) __wrphase_futex: a writer turns WP on with one CAS on __readers and
//      writes 1 into __wrphase_futex with a separate store
//      (pthread_rwlock_common.c lines 795-802). A reader that arrives in
//      between sees 0, the value of the read phase before.
//   2) __writers_futex: a primary writer sets WL with one fetch_or and
//      writes 1 into __writers_futex with a separate store (lines 622-623,
//      778-780). A second writer that arrives in between sees 0.
// The main thread takes the write lock, then writes 0 back into the futex
// word, which rebuilds the moment between the two steps. A waiting thread
// then asks for the lock: a reader in 1), a writer in 2). Its CPU time over
// 200 ms shows whether it sleeps. The main thread then stores 1, the second
// step, measures again, and unlocks. Five runs of each.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread stale_word.cpp -o /tmp/stale_word && /tmp/stale_word

#include <pthread.h>
#include <time.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

static double cpu_ms(pthread_t thread) {
    clockid_t clock;
    pthread_getcpuclockid(thread, &clock);
    timespec ts;
    clock_gettime(clock, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void pause_ms(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

static double median(std::vector<double> v, double* low, double* high) {
    std::sort(v.begin(), v.end());
    *low = v.front();
    *high = v.back();
    return v[v.size() / 2];
}

static void run(const char* name, bool writer_waits) {
    std::vector<double> stale_cpu, fresh_cpu;
    int flag_set = 0;
    int entered = 0;
    for (int round = 0; round < 5; ++round) {
        pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
        pthread_rwlock_wrlock(&rw);
        unsigned* word = writer_waits ? &rw.__data.__writers_futex : &rw.__data.__wrphase_futex;
        __atomic_store_n(word, 0, __ATOMIC_RELAXED);
        std::atomic<bool> in{false};
        std::thread waiter([&] {
            if (writer_waits) {
                pthread_rwlock_wrlock(&rw);
            } else {
                pthread_rwlock_rdlock(&rw);
            }
            in = true;
            pthread_rwlock_unlock(&rw);
        });
        pause_ms(10);
        double before = cpu_ms(waiter.native_handle());
        pause_ms(200);
        stale_cpu.push_back(cpu_ms(waiter.native_handle()) - before);

        __atomic_store_n(word, 1, __ATOMIC_RELAXED);
        pause_ms(10);
        before = cpu_ms(waiter.native_handle());
        pause_ms(200);
        fresh_cpu.push_back(cpu_ms(waiter.native_handle()) - before);
        flag_set += __atomic_load_n(word, __ATOMIC_RELAXED) == 3;

        pthread_rwlock_unlock(&rw);
        waiter.join();
        entered += in;
    }
    double low, high;
    double mid = median(stale_cpu, &low, &high);
    std::printf("%s, waiter CPU in 200 ms while the word is 0: median %.1f ms [%.1f-%.1f]\n", name, mid, low, high);
    mid = median(fresh_cpu, &low, &high);
    std::printf("%s, waiter CPU in 200 ms after the store of 1: median %.1f ms [%.1f-%.1f]\n", name, mid, low, high);
    std::printf("%s, word was 3 after the store in %d of 5 runs; the waiter got the lock after unlock in %d of 5\n",
            name, flag_set, entered);
}

int main() {
    run("1) reader, __wrphase_futex", false);
    run("2) writer, __writers_futex", true);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread stale_word.cpp -o /tmp/stale_word && /tmp/stale_word
# -> 1) reader, __wrphase_futex, waiter CPU in 200 ms while the word is 0: median 200.0 ms [199.7-200.1]
# -> 1) reader, __wrphase_futex, waiter CPU in 200 ms after the store of 1: median 0.0 ms [0.0-0.0]
# -> 1) reader, __wrphase_futex, word was 3 after the store in 5 of 5 runs; the waiter got the lock after unlock in 5 of 5
# -> 2) writer, __writers_futex, waiter CPU in 200 ms while the word is 0: median 200.1 ms [200.0-200.1]
# -> 2) writer, __writers_futex, waiter CPU in 200 ms after the store of 1: median 0.0 ms [0.0-0.0]
# -> 2) writer, __writers_futex, word was 3 after the store in 5 of 5 runs; the waiter got the lock after unlock in 5 of 5
```

</details>

Khi word còn là 0, thread chờ tốn trọn 200 ms CPU trong 200 ms ở cả hai phần: reader lặp ở bước 6 của khóa đọc, writer lặp ở bước 2 của khóa ghi, và không thread nào ngủ. Ghi 1 xong, thread chờ bật `FUTEX_USED` (word thành 3), ngủ, và không tốn thêm CPU. Main unlock thì thread chờ vào được, ở cả 5 lần của mỗi phần. Từ đó suy ra: writer bị preempt đúng giữa lần đổi `__readers` và lần ghi 1 vào futex word thì mọi thread tới sau sẽ lặp như vậy cho tới khi writer được chạy lại.

### 5.4. Lab trạng thái

Mỗi bước ở mục 5.3 để lại một giá trị nhìn thấy được trong các word của rwlock. Chương trình dưới đây đưa một `pthread_rwlock_t` qua các trạng thái trên, với các thread bị chặn trong `futex_wait`, và in các word sau mỗi bước. Phần đầu dùng kind 0 như `std::shared_mutex`, phần hai dùng kind 2, phần ba cho hai writer nối nhau, phần cuối cho một reader chờ trong lúc writer bàn giao cho writer. Thứ tự giữa các thread dựa vào các lần ngủ 50 ms. Chương trình đã chạy thêm 5 lần, và cả 5 lần cho đúng output in dưới đây: cuối khối Output, `md5sum` của 5 lần chạy chỉ ra một giá trị, bằng hash của output đó.

<details>
<summary>Code</summary>

```cpp
// Walks a glibc 2.35 pthread_rwlock_t through the states described at the top
// of nptl/pthread_rwlock_common.c and prints its words after every step
// (the last part shows a reader that stays at #8 while writers hand over):
// __readers (reader count << 3 | RWAITING 4 | WRLOCKED 2 | WRPHASE 1),
// __wrphase_futex, __writers_futex, __writers and __cur_writer.
// Other threads really block in futex_wait; the main thread sleeps 50 ms
// after each step so that they get there before the next print.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread rwlock_state.cpp -o /tmp/rwlock_state && /tmp/rwlock_state

#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <shared_mutex>
#include <thread>

static std::atomic<int> tid_main{0};
static std::atomic<int> tid_w{0};
static std::atomic<int> tid_w2{0};

static const char* who(int tid) {
    if (tid == 0) {
        return "0";
    }
    if (tid == tid_main) {
        return "main";
    }
    if (tid == tid_w) {
        return "W";
    }
    if (tid == tid_w2) {
        return "W2";
    }
    return "?";
}

static const char* state_of(unsigned r) {
    const bool wp = r & 1u;
    const bool wl = r & 2u;
    const bool waiting = r & 4u;
    const unsigned n = r >> 3;
    if (!wp && !wl) {
        return n == 0 ? "#1" : "#2";
    }
    if (!wp && wl) {
        if (n == 0) {
            return "#3";
        }
        return waiting ? "#4a" : "#4";
    }
    if (wp && !wl) {
        return n == 0 ? "#5" : "#6";
    }
    return n == 0 ? "#7" : "#8";
}

static void show(const char* step, pthread_rwlock_t* rw) {
    const unsigned r = __atomic_load_n(&rw->__data.__readers, __ATOMIC_ACQUIRE);
    std::printf("%-24s __readers 0x%02x (R %u RW %u WL %u WP %u) %-3s | wrphase_futex %u, writers_futex %u, writers %u, cur_writer %s\n",
            step, r, r >> 3, (r >> 2) & 1u, (r >> 1) & 1u, r & 1u, state_of(r),
            __atomic_load_n(&rw->__data.__wrphase_futex, __ATOMIC_RELAXED),
            __atomic_load_n(&rw->__data.__writers_futex, __ATOMIC_RELAXED),
            __atomic_load_n(&rw->__data.__writers, __ATOMIC_RELAXED),
            who(__atomic_load_n(&rw->__data.__cur_writer, __ATOMIC_RELAXED)));
}

static void pause_50ms() {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

static void wait_for(const std::atomic<bool>& flag) {
    while (!flag) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

static void init_kind(pthread_rwlock_t* rw, int kind) {
    pthread_rwlockattr_t attr;
    pthread_rwlockattr_init(&attr);
    pthread_rwlockattr_setkind_np(&attr, kind);
    pthread_rwlock_init(rw, &attr);
    pthread_rwlockattr_destroy(&attr);
}

static void reader_preferred() {
    std::printf("[kind 0, PTHREAD_RWLOCK_PREFER_READER_NP, as in std::shared_mutex]\n");
    pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
    std::atomic<bool> go_r1{false}, go_n{false}, go_w{false}, go_r2{false};
    show("idle", &rw);

    pthread_rwlock_rdlock(&rw);
    std::thread r1([&] { pthread_rwlock_rdlock(&rw); wait_for(go_r1); pthread_rwlock_unlock(&rw); });
    pause_50ms();
    show("main and R1 read", &rw);

    std::thread w([&] { tid_w = gettid(); pthread_rwlock_wrlock(&rw); wait_for(go_w); pthread_rwlock_unlock(&rw); });
    pause_50ms();
    show("W waits to write", &rw);

    std::thread n([&] { pthread_rwlock_rdlock(&rw); wait_for(go_n); pthread_rwlock_unlock(&rw); });
    pause_50ms();
    show("N reads, W still waits", &rw);

    go_r1 = true;
    go_n = true;
    r1.join();
    n.join();
    pthread_rwlock_unlock(&rw);
    pause_50ms();
    show("last reader left, W", &rw);

    std::thread r2([&] { pthread_rwlock_rdlock(&rw); wait_for(go_r2); pthread_rwlock_unlock(&rw); });
    pause_50ms();
    show("R2 waits to read", &rw);

    go_w = true;
    w.join();
    pause_50ms();
    show("W left, R2 reads", &rw);

    go_r2 = true;
    r2.join();
    show("idle", &rw);

    pthread_rwlock_wrlock(&rw);
    show("main writes", &rw);
    pthread_rwlock_unlock(&rw);
    show("idle after a writer", &rw);
    pthread_rwlock_wrlock(&rw);
    show("main writes again", &rw);
    pthread_rwlock_unlock(&rw);
    show("idle again", &rw);
    pthread_rwlock_rdlock(&rw);
    show("main reads", &rw);
    pthread_rwlock_unlock(&rw);
    show("idle", &rw);
}

static void writer_preferred() {
    std::printf("[kind 2, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP]\n");
    pthread_rwlock_t rw;
    init_kind(&rw, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);
    std::atomic<bool> go_w{false}, go_n{false};

    pthread_rwlock_rdlock(&rw);
    show("main reads", &rw);

    std::thread w([&] { tid_w = gettid(); pthread_rwlock_wrlock(&rw); wait_for(go_w); pthread_rwlock_unlock(&rw); });
    pause_50ms();
    show("W waits to write", &rw);

    std::thread n([&] { pthread_rwlock_rdlock(&rw); wait_for(go_n); pthread_rwlock_unlock(&rw); });
    pause_50ms();
    show("N waits behind W", &rw);

    pthread_rwlock_unlock(&rw);
    pause_50ms();
    show("main left, W, N waits", &rw);

    go_w = true;
    w.join();
    pause_50ms();
    show("W left, N reads", &rw);

    go_n = true;
    n.join();
    show("idle", &rw);
    pthread_rwlock_destroy(&rw);
}

static void writer_to_writer(int kind, const char* label) {
    std::printf("[%s, two writers]\n", label);
    pthread_rwlock_t rw;
    init_kind(&rw, kind);
    std::atomic<bool> go_w2{false};

    pthread_rwlock_wrlock(&rw);
    std::thread w2([&] { tid_w2 = gettid(); pthread_rwlock_wrlock(&rw); wait_for(go_w2); pthread_rwlock_unlock(&rw); });
    pause_50ms();
    show("main writes, W2 waits", &rw);

    pthread_rwlock_unlock(&rw);
    pause_50ms();
    show("main left, W2", &rw);

    go_w2 = true;
    w2.join();
    pthread_rwlock_destroy(&rw);
}

static void handover_reader() {
    std::printf("[kind 1, a reader waits while main hands over to W2]\n");
    pthread_rwlock_t rw;
    init_kind(&rw, PTHREAD_RWLOCK_PREFER_WRITER_NP);
    std::atomic<bool> go_w2{false};

    pthread_rwlock_wrlock(&rw);
    std::thread n([&] { pthread_rwlock_rdlock(&rw); pthread_rwlock_unlock(&rw); });
    pause_50ms();
    std::thread w2([&] { tid_w2 = gettid(); pthread_rwlock_wrlock(&rw); wait_for(go_w2); pthread_rwlock_unlock(&rw); });
    pause_50ms();
    show("main writes, N, W2 wait", &rw);

    pthread_rwlock_unlock(&rw);
    pause_50ms();
    show("main left, W2, N waits", &rw);

    go_w2 = true;
    w2.join();
    n.join();
    show("W2 left, N in and out", &rw);
    pthread_rwlock_destroy(&rw);
}

int main() {
    tid_main = gettid();
    std::printf("sizeof(std::shared_mutex) %zu, sizeof(pthread_rwlock_t) %zu; offsets: __readers %zu, __writers %zu, "
                "__wrphase_futex %zu, __writers_futex %zu, __cur_writer %zu, __flags %zu\n",
            sizeof(std::shared_mutex), sizeof(pthread_rwlock_t),
            offsetof(pthread_rwlock_t, __data.__readers), offsetof(pthread_rwlock_t, __data.__writers),
            offsetof(pthread_rwlock_t, __data.__wrphase_futex), offsetof(pthread_rwlock_t, __data.__writers_futex),
            offsetof(pthread_rwlock_t, __data.__cur_writer), offsetof(pthread_rwlock_t, __data.__flags));
    reader_preferred();
    writer_preferred();
    writer_to_writer(PTHREAD_RWLOCK_PREFER_READER_NP, "kind 0");
    writer_to_writer(PTHREAD_RWLOCK_PREFER_WRITER_NP, "kind 1, PTHREAD_RWLOCK_PREFER_WRITER_NP");
    handover_reader();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread rwlock_state.cpp -o /tmp/rwlock_state && /tmp/rwlock_state
# -> sizeof(std::shared_mutex) 56, sizeof(pthread_rwlock_t) 56; offsets: __readers 0, __writers 4, __wrphase_futex 8, __writers_futex 12, __cur_writer 24, __flags 48
# -> [kind 0, PTHREAD_RWLOCK_PREFER_READER_NP, as in std::shared_mutex]
# -> idle                     __readers 0x00 (R 0 RW 0 WL 0 WP 0) #1  | wrphase_futex 0, writers_futex 0, writers 0, cur_writer 0
# -> main and R1 read         __readers 0x10 (R 2 RW 0 WL 0 WP 0) #2  | wrphase_futex 0, writers_futex 0, writers 0, cur_writer 0
# -> W waits to write         __readers 0x12 (R 2 RW 0 WL 1 WP 0) #4  | wrphase_futex 2, writers_futex 1, writers 0, cur_writer 0
# -> N reads, W still waits   __readers 0x1a (R 3 RW 0 WL 1 WP 0) #4  | wrphase_futex 2, writers_futex 1, writers 0, cur_writer 0
# -> last reader left, W      __readers 0x03 (R 0 RW 0 WL 1 WP 1) #7  | wrphase_futex 1, writers_futex 1, writers 0, cur_writer W
# -> R2 waits to read         __readers 0x0b (R 1 RW 0 WL 1 WP 1) #8  | wrphase_futex 3, writers_futex 1, writers 0, cur_writer W
# -> W left, R2 reads         __readers 0x08 (R 1 RW 0 WL 0 WP 0) #2  | wrphase_futex 0, writers_futex 0, writers 0, cur_writer 0
# -> idle                     __readers 0x00 (R 0 RW 0 WL 0 WP 0) #1  | wrphase_futex 0, writers_futex 0, writers 0, cur_writer 0
# -> main writes              __readers 0x03 (R 0 RW 0 WL 1 WP 1) #7  | wrphase_futex 1, writers_futex 1, writers 0, cur_writer main
# -> idle after a writer      __readers 0x01 (R 0 RW 0 WL 0 WP 1) #5  | wrphase_futex 1, writers_futex 0, writers 0, cur_writer 0
# -> main writes again        __readers 0x03 (R 0 RW 0 WL 1 WP 1) #7  | wrphase_futex 1, writers_futex 1, writers 0, cur_writer main
# -> idle again               __readers 0x01 (R 0 RW 0 WL 0 WP 1) #5  | wrphase_futex 1, writers_futex 0, writers 0, cur_writer 0
# -> main reads               __readers 0x08 (R 1 RW 0 WL 0 WP 0) #2  | wrphase_futex 0, writers_futex 0, writers 0, cur_writer 0
# -> idle                     __readers 0x00 (R 0 RW 0 WL 0 WP 0) #1  | wrphase_futex 0, writers_futex 0, writers 0, cur_writer 0
# -> [kind 2, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP]
# -> main reads               __readers 0x08 (R 1 RW 0 WL 0 WP 0) #2  | wrphase_futex 0, writers_futex 0, writers 0, cur_writer 0
# -> W waits to write         __readers 0x0a (R 1 RW 0 WL 1 WP 0) #4  | wrphase_futex 2, writers_futex 1, writers 0, cur_writer 0
# -> N waits behind W         __readers 0x0e (R 1 RW 1 WL 1 WP 0) #4a | wrphase_futex 2, writers_futex 1, writers 0, cur_writer 0
# -> main left, W, N waits    __readers 0x0b (R 1 RW 0 WL 1 WP 1) #8  | wrphase_futex 3, writers_futex 1, writers 0, cur_writer W
# -> W left, N reads          __readers 0x08 (R 1 RW 0 WL 0 WP 0) #2  | wrphase_futex 0, writers_futex 0, writers 0, cur_writer 0
# -> idle                     __readers 0x00 (R 0 RW 0 WL 0 WP 0) #1  | wrphase_futex 0, writers_futex 0, writers 0, cur_writer 0
# -> [kind 0, two writers]
# -> main writes, W2 waits    __readers 0x03 (R 0 RW 0 WL 1 WP 1) #7  | wrphase_futex 1, writers_futex 3, writers 0, cur_writer main
# -> main left, W2            __readers 0x03 (R 0 RW 0 WL 1 WP 1) #7  | wrphase_futex 1, writers_futex 3, writers 0, cur_writer W2
# -> [kind 1, PTHREAD_RWLOCK_PREFER_WRITER_NP, two writers]
# -> main writes, W2 waits    __readers 0x03 (R 0 RW 0 WL 1 WP 1) #7  | wrphase_futex 1, writers_futex 3, writers 1, cur_writer main
# -> main left, W2            __readers 0x03 (R 0 RW 0 WL 1 WP 1) #7  | wrphase_futex 1, writers_futex 3, writers 0, cur_writer W2
# -> [kind 1, a reader waits while main hands over to W2]
# -> main writes, N, W2 wait  __readers 0x0b (R 1 RW 0 WL 1 WP 1) #8  | wrphase_futex 3, writers_futex 3, writers 1, cur_writer main
# -> main left, W2, N waits   __readers 0x0b (R 1 RW 0 WL 1 WP 1) #8  | wrphase_futex 3, writers_futex 3, writers 0, cur_writer W2
# -> W2 left, N in and out    __readers 0x00 (R 0 RW 0 WL 0 WP 0) #1  | wrphase_futex 0, writers_futex 0, writers 0, cur_writer 0
cut -d' ' -f1-3 /proc/loadavg
# -> 2.31 2.74 3.62
/tmp/rwlock_state | md5sum
# -> a3e7266f317174f1cfe936927fa373c3  -
for i in $(seq 5); do /tmp/rwlock_state | md5sum; done | sort | uniq -c
# ->       5 a3e7266f317174f1cfe936927fa373c3  -
```

</details>

Từng dòng khớp với một bước ở mục 5.3:

<div align="center">

| Bước | Giá trị | Vì sao |
|:---|:---|:---|
| `main and R1 read` | `0x10` | 2 reader, mỗi reader cộng 8 |
| `W waits to write` | `0x12`, `wrphase_futex 2`, `writers_futex 1` | W bật WL (#4) và thành writer chính, rồi bật `FUTEX_USED` trước khi ngủ trên `__wrphase_futex` |
| `N reads, W still waits` | `0x1a` | N cộng 8 và vào ngay vì đang ở giai đoạn đọc: ưu tiên reader |
| `last reader left, W` | `0x03`, `wrphase_futex 1` | Reader cuối bật WP trong lần CAS trừ 8, đặt `__wrphase_futex` = 1, W thức dậy |
| `R2 waits to read` | `0x0b`, `wrphase_futex 3` | R2 cộng 8 ở giai đoạn ghi (#8), rồi bật `FUTEX_USED`: $1 + 2 = 3$ |
| `W left, R2 reads` | `0x08`, `wrphase_futex 0` | W tắt cả WL lẫn WP vì có reader chờ, rồi bàn giao giai đoạn cho R2 |
| `main writes` | `0x03`, `wrphase_futex 1` | Không có reader: bật WL, CAS bật WP, đặt `__wrphase_futex` = 1 (bước 5 của khóa ghi) |
| `idle after a writer` | `0x01` | Writer unlock khi không có reader: còn WP (#5), `__wrphase_futex` vẫn 1 |
| `main writes again` | `0x03` | WP đã bật nên main có khóa ngay sau `fetch_or`, không CAS (bước 4 của khóa ghi) |
| `main reads` sau `idle again` | `0x08`, `wrphase_futex 0` | Reader cộng 8 (#6) rồi CAS tắt WP: thêm một lệnh CAS so với khóa đọc ở giai đoạn đọc |
| `N waits behind W`, kind 2 | `0x0e` | N bật RW (#4a) và ngủ trên `__readers` mà không cộng 8 |
| `main left, W, N waits` | `0x0b`, `wrphase_futex 3` | Main bật WP, tắt RW, đánh thức W và N. N cộng 8 ở giai đoạn ghi rồi chờ W |
| Hai writer, kind 0 | `writers 0`, `writers_futex 3` | W2 ngủ trên `__writers_futex` sau khi bật `FUTEX_USED` ($1 + 2 = 3$). Lúc thành writer chính, W2 đặt lại 3 vì đã từng ngủ ở đó |
| Hai writer, kind 1 | `writers 1`, rồi `0` | W2 đăng ký trong `__writers`. Main bàn giao giữa writer bằng `WRHANDOVER`, W2 lấy token và trừ về 0 |
| `main writes, N, W2 wait`, kind 1 | `0x0b`, `writers 1` | N cộng 8 ở giai đoạn ghi và chờ ở #8, W2 đăng ký trong `__writers` |
| `main left, W2, N waits` | `0x0b`, `cur_writer W2` | Main bàn giao giữa writer: WL không tắt, W2 lấy token, N vẫn ở #8 |
| `W2 left, N in and out` | `0x00` | Không còn writer đăng ký: W2 tắt WL và WP, bàn giao giai đoạn cho N. N đọc rồi unlock |

</div>

glibc không phân biệt N với chính main: phép kiểm ở [dòng 310-315](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L310-L315) chỉ nhìn `__readers`. Vì vậy ba dòng đầu của phần kind 2 cũng là bước 1-3 của mục 4.2, khi lần khóa đọc thứ hai đến từ chính thread đang giữ khóa.

Ở hai dòng của phần `[kind 0, two writers]`, `__readers` đều là `0x03`, nhưng trong khoảng giữa hai lần in, giá trị đã đổi rồi đổi lại. Main unlock tắt WL (về `0x01`, #5), rồi W2 bật lại. Trong khoảnh khắc đó, một reader đến kịp có thể mở giai đoạn đọc trước W2 (bước 5 của khóa đọc). Ngược lại, nếu W2 bật WL trước khi reader kịp CAS tắt WP, W2 có khóa ngay, và reader chờ ở #8 (bước 4 của khóa ghi). Ở kind 1, WL không tắt lúc nào, nên không reader nào lấy được khóa giữa hai writer.

Chương trình thật bị treo thì không sửa code để in như trên được, nhưng gdb đọc được cùng các word đó. Chương trình dưới đây là trường hợp 3 của mục 4.1: main giữ khóa đọc rồi xin khóa ghi. `alarm(1)` gửi `SIGALRM` sau 1 s, và gdb dừng chương trình ở đó:

<details>
<summary>Code</summary>

```cpp
// Case 3 of section 4.1, run under gdb: the main thread holds a read lock
// and asks for the write lock, so it hangs. alarm(1) delivers SIGALRM after
// 1 s; gdb stops there and prints the 56 bytes of the rwlock.
// Build and run:
//   g++ -std=c++17 -O0 -g -Wall -Wextra -pthread hang.cpp -o /tmp/hang
//   gdb -q -batch -ex 'handle SIGALRM stop print' -ex run -ex 'frame function main' -ex 'p/x m._M_impl._M_rwlock.__data' -ex 'x/14wx &m' /tmp/hang 2>&1

#include <unistd.h>

#include <shared_mutex>

int main() {
    std::shared_mutex m;
    m.lock_shared();
    alarm(1);
    m.lock();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O0 -g -Wall -Wextra -pthread hang.cpp -o /tmp/hang
gdb -q -batch -ex 'handle SIGALRM stop print' -ex run -ex 'frame function main' -ex 'p/x m._M_impl._M_rwlock.__data' -ex 'x/14wx &m' /tmp/hang 2>&1
# -> [Thread debugging using libthread_db enabled]
# -> Using host libthread_db library "/lib/x86_64-linux-gnu/libthread_db.so.1".
# ->
# -> Program received signal SIGALRM, Alarm clock.
# -> __futex_abstimed_wait_common (cancel=false, private=0, abstime=0x0, clockid=0, expected=2, futex_word=0x7fffffffd518) at ./nptl/futex-internal.c:103
# -> 103	./nptl/futex-internal.c: No such file or directory.
# -> #7  0x0000555555555249 in main () at hang.cpp:16
# -> 16	    m.lock();
# -> $1 = {__readers = 0xa, __writers = 0x0, __wrphase_futex = 0x2, __writers_futex = 0x1, __pad3 = 0x0, __pad4 = 0x0, __cur_writer = 0x0, __shared = 0x0, __rwelision = 0x0, __pad1 = {0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0}, __pad2 = 0x0, __flags = 0x0}
# -> 0x7fffffffd510:	0x0000000a	0x00000000	0x00000002	0x00000001
# -> 0x7fffffffd520:	0x00000000	0x00000000	0x00000000	0x00000000
# -> 0x7fffffffd530:	0x00000000	0x00000000	0x00000000	0x00000000
# -> 0x7fffffffd540:	0x00000000	0x00000000
```

</details>

- **Chỗ dừng là `__futex_abstimed_wait_common`** với `futex_word` bằng địa chỉ rwlock cộng 8, tức `__wrphase_futex`, và `expected=2`, tức 0 (giai đoạn đọc) cộng `FUTEX_USED` (2). Main là writer chính đang ngủ chờ bàn giao giai đoạn, ở bước 6 của khóa ghi.
- **`p/x` in từng field theo tên.** `__readers = 0xa` là R = 1 cộng WL, tức trạng thái #4. Reader duy nhất là chính main, nên không ai bàn giao giai đoạn được.
- **Bốn tham số còn lại.** `clockid=0` là `CLOCK_REALTIME` và `abstime=0x0` là không có hạn chờ, vì `pthread_rwlock_wrlock()` truyền đúng hai giá trị đó ([`pthread_rwlock_wrlock.c`, dòng 26](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_wrlock.c#L26)). `private=0` là hằng `LLL_PRIVATE`, tức futex private: glibc lật bit `FUTEX_PRIVATE_FLAG` lúc gọi syscall ([`lowlevellock-futex.h`, dòng 47-55](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock-futex.h#L47-L55)). `cancel=false` vì rwlock không phải điểm hủy (cancellation point) ([dòng 208-209](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L208-L209)).
- **`x/14wx` in đúng 56 byte theo bảng ở mục 5.2.** Bốn word đầu là `__readers`, `__writers`, `__wrphase_futex` và `__writers_futex`. Word thứ bảy là `__cur_writer`, vẫn 0 vì main chưa giữ được khóa ghi. Word thứ mười ba là `__flags`, 0 nghĩa là kind 0.

### 5.5. Lời gọi futex

Khi phải chờ, rwlock ngủ trên futex như mutex thường (mục 3 của [mutex.md](../../mutex.md)), nhưng trên ba futex word: `__readers` (chỉ ở #4a), `__wrphase_futex` và `__writers_futex` (mục 5.2). Chương trình dưới đây chạy ba trường hợp chờ: (1) main giữ khóa đọc, một writer chờ; (2) main giữ khóa ghi, writer W2 chờ; (3) main giữ khóa đọc, thread khác gọi `try_lock_for(100ms)`. strace in các lời gọi futex:

<details>
<summary>Code</summary>

```cpp
// The futex calls behind three waits, printed by strace:
//   1) the main thread holds a read lock, a writer waits, main unlocks;
//   2) the main thread holds the write lock, writer W2 waits, main unlocks,
//      then W2 unlocks while nobody waits;
//   3) the main thread holds a read lock and another thread calls
//      std::shared_timed_mutex::try_lock_for(100ms).
// Each step waits 100 ms so the other thread is asleep before main goes on.
// The program writes its own lines to stderr so they interleave with strace.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread futex_trace.cpp -o /tmp/futex_trace
//   strace -f -e trace=futex /tmp/futex_trace

#include <pthread.h>

#include <chrono>
#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <thread>

static void pause_100ms() {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

int main() {
    std::shared_mutex m;
    auto* rw = static_cast<pthread_rwlock_t*>(m.native_handle());
    std::fprintf(stderr, "&__wrphase_futex = %p, &__writers_futex = %p\n",
            static_cast<void*>(&rw->__data.__wrphase_futex),
            static_cast<void*>(&rw->__data.__writers_futex));

    std::fprintf(stderr, "1) main reads, a writer waits\n");
    m.lock_shared();
    std::thread writer([&m] { std::unique_lock<std::shared_mutex> lock(m); });
    pause_100ms();
    m.unlock_shared();
    writer.join();

    std::fprintf(stderr, "2) main writes, W2 waits\n");
    m.lock();
    std::thread w2([&m] { std::unique_lock<std::shared_mutex> lock(m); });
    pause_100ms();
    m.unlock();
    w2.join();

    std::shared_timed_mutex tm;
    using namespace std::chrono;
    std::fprintf(stderr, "3) main reads, try_lock_for(100ms); &tm = %p, steady_clock %.1f s, system_clock %.1f s\n",
            static_cast<void*>(&tm), duration<double>(steady_clock::now().time_since_epoch()).count(),
            duration<double>(system_clock::now().time_since_epoch()).count());
    tm.lock_shared();
    std::thread timed([&tm] { std::fprintf(stderr, "try_lock_for: %d\n", tm.try_lock_for(milliseconds(100))); });
    timed.join();
    tm.unlock_shared();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread futex_trace.cpp -o /tmp/futex_trace
strace -f -e trace=futex /tmp/futex_trace
# -> &__wrphase_futex = 0x7ffe2e13f688, &__writers_futex = 0x7ffe2e13f68c
# -> 1) main reads, a writer waits
# -> strace: Process 672618 attached
# -> [pid 672618] futex(0x7ffe2e13f688, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 2, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> [pid 672617] futex(0x7ffe2e13f688, FUTEX_WAKE_PRIVATE, 2147483647) = 1
# -> [pid 672618] <... futex resumed>)       = 0
# -> [pid 672617] futex(0x76b4f6800910, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 672618, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> [pid 672618] +++ exited with 0 +++
# -> <... futex resumed>)                    = 0
# -> 2) main writes, W2 waits
# -> strace: Process 672629 attached
# -> [pid 672629] futex(0x7ffe2e13f68c, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 3, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> [pid 672617] futex(0x7ffe2e13f68c, FUTEX_WAKE_PRIVATE, 1) = 1
# -> [pid 672629] <... futex resumed>)       = 0
# -> [pid 672617] futex(0x76b4f6800910, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 672629, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> [pid 672629] futex(0x7ffe2e13f68c, FUTEX_WAKE_PRIVATE, 1) = 0
# -> [pid 672617] <... futex resumed>)       = 0
# -> [pid 672629] +++ exited with 0 +++
# -> 3) main reads, try_lock_for(100ms); &tm = 0x7ffe2e13f6c0, steady_clock 21812.7 s, system_clock 1794467929.8 s
# -> strace: Process 672651 attached
# -> [pid 672617] futex(0x76b4f6800910, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 672651, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> [pid 672651] futex(0x7ffe2e13f6c8, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=21812, tv_nsec=756186110}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> try_lock_for: 0
# -> [pid 672617] <... futex resumed>)       = 0
# -> [pid 672651] +++ exited with 0 +++
# -> +++ exited with 0 +++
```

</details>

- **Mọi lần chờ đều là `FUTEX_WAIT_BITSET` với bitmask `FUTEX_BITSET_MATCH_ANY`.** Với bitmask đó, lệnh này làm đúng việc của `FUTEX_WAIT` ở mục 3.1 của mutex.md, nhưng nhận hạn chờ tuyệt đối ([`futex(2)`, phần `FUTEX_WAIT_BITSET`](https://manpages.ubuntu.com/manpages/jammy/en/man2/futex.2.html)). glibc thêm `FUTEX_CLOCK_REALTIME` khi đồng hồ là `CLOCK_REALTIME`, và không thêm gì khi là `CLOCK_MONOTONIC` ([`futex-internal.c`, dòng 83-84](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L83-L84)). `pthread_rwlock_wrlock()` truyền `CLOCK_REALTIME` với hạn `NULL` ([`pthread_rwlock_wrlock.c`, dòng 26](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_wrlock.c#L26)), nên trường hợp 1 và 2 có cờ đó mà không có hạn chờ nào. Đuôi `_PRIVATE` có vì `__shared` bằng 0 ([`pthread_rwlock_common.c`, dòng 218-222](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L218-L222)).
- **Trường hợp 1, writer ngủ trên `__wrphase_futex`** với giá trị chờ `2`, tức 0 (giai đoạn đọc) cộng `FUTEX_USED` (2). Reader cuối cùng gọi `FUTEX_WAKE` với `2147483647`, tức `INT_MAX`, và kernel trả `1` vì chỉ có writer chính ngủ ở đó.
- **Trường hợp 2, W2 ngủ trên `__writers_futex`** với giá trị chờ `3`: có writer chính (1) cộng `FUTEX_USED` (2). Main unlock đánh thức đúng 1 writer. Lúc W2 unlock thì không còn ai chờ, nhưng W2 đã từng ngủ nên giữ `FUTEX_USED` (bước 3 của khóa ghi). Vì vậy nó vẫn gọi `FUTEX_WAKE`, và kernel trả `0`.
- **Trường hợp 3, `try_lock_for()` chờ trên `&tm` cộng 8**, tức `__wrphase_futex` của `tm`, và không có cờ `FUTEX_CLOCK_REALTIME`. `tv_sec` của hạn chờ bằng số giây của `steady_clock`, tức `CLOCK_MONOTONIC` đếm từ lúc boot, không phải số giây của `system_clock`. Hết hạn, kernel trả `ETIMEDOUT`, và `try_lock_for()` trả `0`, tức `false`.
- **Các lời gọi futex không có `_PRIVATE`, với giá trị chờ là TID của thread con, là `pthread_join()`** chờ TID đó về 0 (mục 4 của [posix_thread.md](../../../thread/posix_thread/posix_thread.md)). Chúng không liên quan tới rwlock.

### 5.6. Hết hạn chờ

Bản có hạn chờ (`timedrdlock`, `clockrdlock`, `timedwrlock`, `clockwrlock`, và `try_lock_for()`, `try_lock_until()` của C++) đi cùng đường với bản chờ. Chỉ khác ở chỗ `futex_wait` có thể trả `ETIMEDOUT`. Khi đó thread phải gỡ những gì nó đã ghi vào rwlock, tùy chỗ nó đang chờ:

<div align="center">

| Đang chờ ở | Hết hạn thì | Dòng | Lab |
|:---|:---|:---|:---|
| Reader ở #4a, kind 2 | Trả `ETIMEDOUT` ngay, vì reader chưa cộng gì vào R | [335-338](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L335-L338) | [F] |
| Reader ở #8, vẫn ở giai đoạn ghi | Trừ 8 rồi trả `ETIMEDOUT` | [473-484](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L473-L484) | [D] |
| Reader ở #8, writer đã bàn giao giai đoạn | Vẫn lấy khóa và trả 0 | [485-501](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L485-L501) | Không |
| Writer chưa thành writer chính, ngủ trên `__writers_futex` | Trả `ETIMEDOUT`. Ở kind 1 và 2, writer rút khỏi `__writers` trước | [733-761](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L733-L761) | [E] |
| Như trên, nhưng là writer cuối cùng rút và gặp token `WRHANDOVER` | Phải nhận vai writer chính và chờ tiếp | [744-757](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L744-L757) | Không |
| Writer chính ở #4, kind 1 và 2, có writer đã đăng ký | Chuyển vai writer chính cho writer đó qua `WRHANDOVER`, rồi trả `ETIMEDOUT` | [834-875](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L834-L875) | [G] |
| Writer chính ở #4, vẫn ở giai đoạn đọc | CAS tắt WL và RW, đánh thức writer và reader đang chờ, rồi trả `ETIMEDOUT` | [876-918](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L876-L918) | [A], [B] |
| Writer chính ở #4, reader cuối đã bật WP | Vẫn lấy khóa và trả 0 | [919-933](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L919-L933) | Không |

</div>

Trường hợp "vẫn lấy khóa" là khi giai đoạn đã được bàn giao cho thread đang chờ. Comment của glibc coi việc này hợp lệ, vì hạn chờ chỉ phải có hiệu lực khi thread phải chờ thread khác ([dòng 465-472](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L465-L472)). Cột Lab ghi phần nào của lab dưới đây kiểm hàng tương ứng. Ba hàng không có lab là các cuộc đua giữa lúc hết hạn và lúc được bàn giao, không dựng lại chắc chắn được bằng các lần ngủ. Chương trình chạy bảy trường hợp rồi in các word như lab ở mục 5.4:

- [A], [B]: writer chính hết hạn ở kind 0 và kind 2.
- [C]: hai hạn chờ sai trên rwlock rỗi.
- [D]: reader hết hạn ở #8.
- [E]: writer chưa thành writer chính hết hạn.
- [F]: reader hết hạn ở #4a.
- [G]: writer chính hết hạn ở kind 1 khi đã có writer khác đăng ký.

Thứ tự giữa các thread dựa vào các lần ngủ 50 ms. Chương trình đã chạy thêm 8 lần, và cả 8 lần cho đúng output in dưới đây, như lab ở mục 5.4 (dòng `uniq -c` cuối khối Output):

<details>
<summary>Code</summary>

```cpp
// What a timed-out lock call leaves behind in a glibc 2.35 rwlock.
//   A) kind 0: main reads; W calls pthread_rwlock_clockwrlock() with a
//      100 ms CLOCK_MONOTONIC timeout, the call try_lock_for() makes.
//   B) kind 2: main reads; W waits with a 200 ms timeout; N asks to read
//      and waits behind W; then W times out.
//   C) an invalid timeout on a lock that is free;
//   D) kind 0: main writes; a reader waits at #8 with a 100 ms timeout;
//   E) kind 1: main writes; a second writer waits with a 100 ms timeout;
//   F) kind 2: main reads; W waits; N waits behind W with a 100 ms timeout;
//   G) kind 1: main reads; W1 waits with a 100 ms timeout, W2 without one.
// The words are printed as in the state lab of section 5.4.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread timeout_state.cpp -o /tmp/timeout_state && /tmp/timeout_state

#include <pthread.h>
#include <string.h>
#include <time.h>

#include <chrono>
#include <cstdio>
#include <thread>

static const char* state_of(unsigned r) {
    const bool wp = r & 1u;
    const bool wl = r & 2u;
    const unsigned n = r >> 3;
    if (!wp && !wl) {
        return n == 0 ? "#1" : "#2";
    }
    if (!wp) {
        if (n == 0) {
            return "#3";
        }
        return (r & 4u) ? "#4a" : "#4";
    }
    if (!wl) {
        return n == 0 ? "#5" : "#6";
    }
    return n == 0 ? "#7" : "#8";
}

static void show(const char* step, pthread_rwlock_t* rw) {
    const unsigned r = __atomic_load_n(&rw->__data.__readers, __ATOMIC_ACQUIRE);
    std::printf("%-28s __readers 0x%02x (R %u RW %u WL %u WP %u) %-3s | wrphase_futex %u, writers_futex %u, writers %u\n",
            step, r, r >> 3, (r >> 2) & 1u, (r >> 1) & 1u, r & 1u, state_of(r),
            __atomic_load_n(&rw->__data.__wrphase_futex, __ATOMIC_RELAXED),
            __atomic_load_n(&rw->__data.__writers_futex, __ATOMIC_RELAXED),
            __atomic_load_n(&rw->__data.__writers, __ATOMIC_RELAXED));
}

static void pause_ms(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

static timespec monotonic_in(int ms) {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_nsec += ms * 1000000L;
    ts.tv_sec += ts.tv_nsec / 1000000000L;
    ts.tv_nsec %= 1000000000L;
    return ts;
}

static void init_kind(pthread_rwlock_t* rw, int kind) {
    pthread_rwlockattr_t attr;
    pthread_rwlockattr_init(&attr);
    pthread_rwlockattr_setkind_np(&attr, kind);
    pthread_rwlock_init(rw, &attr);
    pthread_rwlockattr_destroy(&attr);
}

int main() {
    std::printf("[A] kind 0, as in std::shared_timed_mutex\n");
    pthread_rwlock_t a = PTHREAD_RWLOCK_INITIALIZER;
    pthread_rwlock_rdlock(&a);
    int rc = -1;
    std::thread w([&] {
        const timespec deadline = monotonic_in(100);
        rc = pthread_rwlock_clockwrlock(&a, CLOCK_MONOTONIC, &deadline);
    });
    pause_ms(50);
    show("W waits, 100 ms timeout", &a);
    w.join();
    std::printf("W returned %s\n", strerrorname_np(rc));
    show("after the timeout", &a);
    pthread_rwlock_unlock(&a);
    show("main left", &a);
    std::printf("main wrlock: %d\n", pthread_rwlock_wrlock(&a));
    show("main writes", &a);
    pthread_rwlock_unlock(&a);

    std::printf("[B] kind 2, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP\n");
    pthread_rwlock_t b;
    init_kind(&b, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);
    pthread_rwlock_rdlock(&b);
    std::thread w2([&] {
        const timespec deadline = monotonic_in(200);
        rc = pthread_rwlock_clockwrlock(&b, CLOCK_MONOTONIC, &deadline);
    });
    pause_ms(50);
    std::thread n([&] { pthread_rwlock_rdlock(&b); });
    pause_ms(50);
    show("W waits, N waits behind W", &b);
    w2.join();
    n.join();
    std::printf("W returned %s\n", strerrorname_np(rc));
    show("after the timeout, N reads", &b);

    std::printf("[C] invalid timeouts on a free lock\n");
    pthread_rwlock_t c = PTHREAD_RWLOCK_INITIALIZER;
    timespec bad = monotonic_in(100);
    bad.tv_nsec = 1000000000L;
    std::printf("clockrdlock, tv_nsec = 1000000000: %s\n",
            strerrorname_np(pthread_rwlock_clockrdlock(&c, CLOCK_MONOTONIC, &bad)));
    const timespec good = monotonic_in(100);
    std::printf("clockwrlock, CLOCK_PROCESS_CPUTIME_ID: %s\n",
            strerrorname_np(pthread_rwlock_clockwrlock(&c, CLOCK_PROCESS_CPUTIME_ID, &good)));
    show("lock still free", &c);

    std::printf("[D] kind 0: a reader times out at #8\n");
    pthread_rwlock_t d = PTHREAD_RWLOCK_INITIALIZER;
    pthread_rwlock_wrlock(&d);
    std::thread reader([&] {
        const timespec deadline = monotonic_in(100);
        rc = pthread_rwlock_clockrdlock(&d, CLOCK_MONOTONIC, &deadline);
    });
    pause_ms(50);
    show("N waits, 100 ms timeout", &d);
    reader.join();
    std::printf("N returned %s\n", strerrorname_np(rc));
    show("after the timeout", &d);
    pthread_rwlock_unlock(&d);
    show("main left", &d);
    pthread_rwlock_rdlock(&d);
    show("main reads", &d);
    pthread_rwlock_unlock(&d);

    std::printf("[E] kind 1: a second writer times out\n");
    pthread_rwlock_t e;
    init_kind(&e, PTHREAD_RWLOCK_PREFER_WRITER_NP);
    pthread_rwlock_wrlock(&e);
    std::thread w3([&] {
        const timespec deadline = monotonic_in(100);
        rc = pthread_rwlock_clockwrlock(&e, CLOCK_MONOTONIC, &deadline);
    });
    pause_ms(50);
    show("W2 waits, 100 ms timeout", &e);
    w3.join();
    std::printf("W2 returned %s\n", strerrorname_np(rc));
    show("after the timeout", &e);
    pthread_rwlock_unlock(&e);
    show("main left", &e);
    pthread_rwlock_destroy(&e);

    std::printf("[F] kind 2: a reader times out at #4a\n");
    pthread_rwlock_t f;
    init_kind(&f, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);
    pthread_rwlock_rdlock(&f);
    std::thread w4([&] { pthread_rwlock_wrlock(&f); pause_ms(100); pthread_rwlock_unlock(&f); });
    pause_ms(50);
    std::thread n2([&] {
        const timespec deadline = monotonic_in(100);
        rc = pthread_rwlock_clockrdlock(&f, CLOCK_MONOTONIC, &deadline);
    });
    pause_ms(50);
    show("W waits, N waits behind W", &f);
    n2.join();
    std::printf("N returned %s\n", strerrorname_np(rc));
    show("after the timeout", &f);
    pthread_rwlock_unlock(&f);
    pause_ms(50);
    show("main left, W writes", &f);
    w4.join();
    pthread_rwlock_destroy(&f);

    std::printf("[G] kind 1: the primary writer times out while W2 waits\n");
    pthread_rwlock_t g;
    init_kind(&g, PTHREAD_RWLOCK_PREFER_WRITER_NP);
    pthread_rwlock_rdlock(&g);
    std::thread w5([&] {
        const timespec deadline = monotonic_in(150);
        rc = pthread_rwlock_clockwrlock(&g, CLOCK_MONOTONIC, &deadline);
    });
    pause_ms(50);
    int rc2 = -1;
    std::thread w6([&] { rc2 = pthread_rwlock_wrlock(&g); pause_ms(100); pthread_rwlock_unlock(&g); });
    pause_ms(50);
    show("W1 and W2 wait", &g);
    w5.join();
    std::printf("W1 returned %s\n", strerrorname_np(rc));
    pause_ms(50);
    show("after the timeout", &g);
    pthread_rwlock_unlock(&g);
    pause_ms(50);
    show("main left, W2 writes", &g);
    w6.join();
    std::printf("W2 returned %d\n", rc2);
    pthread_rwlock_destroy(&g);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread timeout_state.cpp -o /tmp/timeout_state && /tmp/timeout_state
# -> [A] kind 0, as in std::shared_timed_mutex
# -> W waits, 100 ms timeout      __readers 0x0a (R 1 RW 0 WL 1 WP 0) #4  | wrphase_futex 2, writers_futex 1, writers 0
# -> W returned ETIMEDOUT
# -> after the timeout            __readers 0x08 (R 1 RW 0 WL 0 WP 0) #2  | wrphase_futex 2, writers_futex 0, writers 0
# -> main left                    __readers 0x00 (R 0 RW 0 WL 0 WP 0) #1  | wrphase_futex 2, writers_futex 0, writers 0
# -> main wrlock: 0
# -> main writes                  __readers 0x03 (R 0 RW 0 WL 1 WP 1) #7  | wrphase_futex 1, writers_futex 1, writers 0
# -> [B] kind 2, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP
# -> W waits, N waits behind W    __readers 0x0e (R 1 RW 1 WL 1 WP 0) #4a | wrphase_futex 2, writers_futex 1, writers 0
# -> W returned ETIMEDOUT
# -> after the timeout, N reads   __readers 0x10 (R 2 RW 0 WL 0 WP 0) #2  | wrphase_futex 2, writers_futex 0, writers 0
# -> [C] invalid timeouts on a free lock
# -> clockrdlock, tv_nsec = 1000000000: EINVAL
# -> clockwrlock, CLOCK_PROCESS_CPUTIME_ID: EINVAL
# -> lock still free              __readers 0x00 (R 0 RW 0 WL 0 WP 0) #1  | wrphase_futex 0, writers_futex 0, writers 0
# -> [D] kind 0: a reader times out at #8
# -> N waits, 100 ms timeout      __readers 0x0b (R 1 RW 0 WL 1 WP 1) #8  | wrphase_futex 3, writers_futex 1, writers 0
# -> N returned ETIMEDOUT
# -> after the timeout            __readers 0x03 (R 0 RW 0 WL 1 WP 1) #7  | wrphase_futex 3, writers_futex 1, writers 0
# -> main left                    __readers 0x01 (R 0 RW 0 WL 0 WP 1) #5  | wrphase_futex 3, writers_futex 0, writers 0
# -> main reads                   __readers 0x08 (R 1 RW 0 WL 0 WP 0) #2  | wrphase_futex 0, writers_futex 0, writers 0
# -> [E] kind 1: a second writer times out
# -> W2 waits, 100 ms timeout     __readers 0x03 (R 0 RW 0 WL 1 WP 1) #7  | wrphase_futex 1, writers_futex 3, writers 1
# -> W2 returned ETIMEDOUT
# -> after the timeout            __readers 0x03 (R 0 RW 0 WL 1 WP 1) #7  | wrphase_futex 1, writers_futex 3, writers 0
# -> main left                    __readers 0x01 (R 0 RW 0 WL 0 WP 1) #5  | wrphase_futex 1, writers_futex 0, writers 0
# -> [F] kind 2: a reader times out at #4a
# -> W waits, N waits behind W    __readers 0x0e (R 1 RW 1 WL 1 WP 0) #4a | wrphase_futex 2, writers_futex 1, writers 0
# -> N returned ETIMEDOUT
# -> after the timeout            __readers 0x0e (R 1 RW 1 WL 1 WP 0) #4a | wrphase_futex 2, writers_futex 1, writers 0
# -> main left, W writes          __readers 0x03 (R 0 RW 0 WL 1 WP 1) #7  | wrphase_futex 1, writers_futex 1, writers 0
# -> [G] kind 1: the primary writer times out while W2 waits
# -> W1 and W2 wait               __readers 0x0a (R 1 RW 0 WL 1 WP 0) #4  | wrphase_futex 2, writers_futex 3, writers 1
# -> W1 returned ETIMEDOUT
# -> after the timeout            __readers 0x0a (R 1 RW 0 WL 1 WP 0) #4  | wrphase_futex 2, writers_futex 3, writers 0
# -> main left, W2 writes         __readers 0x03 (R 0 RW 0 WL 1 WP 1) #7  | wrphase_futex 1, writers_futex 3, writers 0
# -> W2 returned 0
cut -d' ' -f1-3 /proc/loadavg
# -> 2.29 2.73 3.62
/tmp/timeout_state | md5sum
# -> b9fae072af9aae68d673439a2f84b3b2  -
for i in $(seq 8); do /tmp/timeout_state | md5sum; done | sort | uniq -c
# ->       8 b9fae072af9aae68d673439a2f84b3b2  -
```

</details>

- **[A] Writer chính hết hạn ở kind 0.** W bật WL rồi ngủ (`0x0a`, #4). Hết 100 ms, W dùng CAS tắt WL, `__readers` về `0x08`, và W trả `ETIMEDOUT`. W bỏ vai writer chính nên đặt `__writers_futex` về 0 ([dòng 885-886](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L885-L886)). Main unlock thì rwlock về #1, và lần `wrlock` sau có khóa ngay. `__wrphase_futex` vẫn là 2: bit `FUTEX_USED` mà W để lại không gây hại, vì writer kế tiếp ghi đè word đó khi bật WP.
- **[B] Writer chính hết hạn ở kind 2.** N đang chờ ở #4a vì W. W hết hạn thì tắt WL và RW rồi đánh thức N. N cộng 8 và vào, nên R = 2: main và N.
- **[C] Hạn chờ sai bị từ chối cả khi khóa đang rỗi.** `tv_nsec` phải nhỏ hơn $10^{9}$, và đồng hồ phải là `CLOCK_REALTIME` hay `CLOCK_MONOTONIC` ([`pthread_rwlock_common.c`, dòng 286-294](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L286-L294) và [`lowlevellock-futex.h`, dòng 83-84](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock-futex.h#L83-L84)). POSIX cho phép bỏ qua bước kiểm này khi lấy được khóa ngay ([POSIX.1-2017, `pthread_rwlock_timedrdlock()`, mục DESCRIPTION](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_rwlock_timedrdlock.html)), nhưng glibc 2.35 vẫn kiểm.
- **[D] Reader hết hạn ở #8, kind 0.** N cộng 8 ở giai đoạn ghi (`0x0b`, R = 1) rồi ngủ. Hết hạn mà WP vẫn bật, N trừ 8, `__readers` về `0x03`, và N trả `ETIMEDOUT`. Bit `FUTEX_USED` mà N bật vẫn ở lại trong `__wrphase_futex` (3), qua cả lần main unlock. Reader kế tiếp mở giai đoạn đọc, đổi word về 0 và thấy bit đó, nên gọi `futex_wake` dù không còn ai để đánh thức ([dòng 413-418](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L413-L418)).
- **[E] Writer chưa thành writer chính hết hạn, kind 1.** W2 đăng ký (`writers 1`) rồi ngủ trên `__writers_futex` (3). Hết hạn, W2 rút khỏi `__writers` (về 0) và trả `ETIMEDOUT`. `__writers_futex` vẫn là 3, nên lần main unlock gọi `futex_wake` cho một writer dù không còn ai chờ (bước 4 của unlock khóa ghi).
- **[F] Reader hết hạn ở #4a, kind 2.** N chờ sau W mà chưa cộng gì vào R, nên hết hạn là trả `ETIMEDOUT` ngay, không dọn gì ([dòng 335-338](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L335-L338)). RW vẫn bật (`0x0e`) dù không còn reader nào chờ. Vì vậy RW chỉ có nghĩa là có thể có reader đang chờ. Bit này chỉ tắt khi reader cuối cùng unlock: main unlock thì `__readers` thành `0x03`, và W có khóa ghi.
- **[G] Writer chính hết hạn ở kind 1 khi W2 đã đăng ký.** W1 là writer chính. W2 đăng ký (`writers 1`) rồi ngủ trên `__writers_futex`. W1 hết hạn thì không tắt WL, mà đặt token `WRHANDOVER` cho W2 rồi trả `ETIMEDOUT` ([dòng 834-875](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L834-L875)). W2 lấy token và thành writer chính: `writers` về 0, WL vẫn bật, và W2 chờ được bàn giao giai đoạn như W1 trước đó. Main unlock thì W2 có khóa ghi (`0x03`, #7) và trả 0.

### 5.7. Lỗi lệch bộ đếm reader

glibc không nhớ reader nào đang giữ khóa (mục 4). Vì vậy mọi lỗi làm R khác số reader đang giữ khóa đều lọt qua, và chỉ để lại dấu vết trong R. Chương trình dưới đây chạy ba lỗi trên một rwlock kind 0 như `std::shared_mutex`, và in `__readers` sau mỗi bước:

<details>
<summary>Code</summary>

```cpp
// glibc counts readers but does not remember who they are. Three mistakes
// that make the count wrong, on a kind 0 rwlock as in std::shared_mutex:
//   A) another thread unlocks the read lock that main holds;
//   B) one, then two unlocks too many on a free lock;
//   C) a thread exits while it holds a read lock.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread reader_count.cpp -o /tmp/reader_count && /tmp/reader_count

#include <pthread.h>
#include <string.h>
#include <time.h>

#include <cstdio>
#include <thread>

static void show(const char* step, pthread_rwlock_t* rw) {
    const unsigned r = __atomic_load_n(&rw->__data.__readers, __ATOMIC_ACQUIRE);
    std::printf("%-40s __readers 0x%08x (R %u WL %u WP %u)\n", step, r, r >> 3, (r >> 1) & 1u, r & 1u);
}

static const char* in_other_thread(int (*call)(pthread_rwlock_t*), pthread_rwlock_t* rw) {
    int rc = -1;
    std::thread([&] { rc = call(rw); }).join();
    return rc == 0 ? "0" : strerrorname_np(rc);
}

static int wrlock_300ms(pthread_rwlock_t* rw) {
    timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_nsec += 300000000L;
    deadline.tv_sec += deadline.tv_nsec / 1000000000L;
    deadline.tv_nsec %= 1000000000L;
    return pthread_rwlock_clockwrlock(rw, CLOCK_MONOTONIC, &deadline);
}

int main() {
    std::printf("[A] another thread unlocks main's read lock\n");
    pthread_rwlock_t a = PTHREAD_RWLOCK_INITIALIZER;
    pthread_rwlock_rdlock(&a);
    show("main reads", &a);
    std::printf("unlock from another thread: %s\n", in_other_thread(pthread_rwlock_unlock, &a));
    show("main still reads", &a);
    pthread_rwlock_t* shared_a = &a;
    std::thread writer([shared_a] {
        std::printf("trywrlock from a third thread: %d\n", pthread_rwlock_trywrlock(shared_a));
        show("a writer holds it, main still reads", shared_a);
        pthread_rwlock_unlock(shared_a);
    });
    writer.join();

    std::printf("[B] unlocks too many\n");
    pthread_rwlock_t b = PTHREAD_RWLOCK_INITIALIZER;
    std::printf("unlock a free lock: %d\n", pthread_rwlock_unlock(&b));
    show("nobody holds it", &b);
    std::printf("trywrlock from another thread: %s\n", in_other_thread(pthread_rwlock_trywrlock, &b));
    std::printf("300 ms clockwrlock from another thread: %s\n", in_other_thread(wrlock_300ms, &b));
    std::printf("rdlock: %d\n", pthread_rwlock_rdlock(&b));
    show("main reads", &b);
    std::printf("trywrlock from another thread: %s\n", in_other_thread(pthread_rwlock_trywrlock, &b));
    show("a writer holds it too", &b);
    pthread_rwlock_t b2 = PTHREAD_RWLOCK_INITIALIZER;
    pthread_rwlock_unlock(&b2);
    pthread_rwlock_unlock(&b2);
    show("two unlocks on a free lock", &b2);
    const int rd = pthread_rwlock_rdlock(&b2);
    const int tryrd = pthread_rwlock_tryrdlock(&b2);
    std::printf("rdlock: %s, tryrdlock: %s\n", strerrorname_np(rd), strerrorname_np(tryrd));

    std::printf("[C] a reader thread exits without unlocking\n");
    pthread_rwlock_t c = PTHREAD_RWLOCK_INITIALIZER;
    std::printf("rdlock in a thread that then exits: %s\n", in_other_thread(pthread_rwlock_rdlock, &c));
    std::printf("300 ms clockwrlock from another thread: %s\n", in_other_thread(wrlock_300ms, &c));
    show("nobody alive holds it", &c);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread reader_count.cpp -o /tmp/reader_count && /tmp/reader_count
# -> [A] another thread unlocks main's read lock
# -> main reads                               __readers 0x00000008 (R 1 WL 0 WP 0)
# -> unlock from another thread: 0
# -> main still reads                         __readers 0x00000000 (R 0 WL 0 WP 0)
# -> trywrlock from a third thread: 0
# -> a writer holds it, main still reads      __readers 0x00000003 (R 0 WL 1 WP 1)
# -> [B] unlocks too many
# -> unlock a free lock: 0
# -> nobody holds it                          __readers 0xfffffff8 (R 536870911 WL 0 WP 0)
# -> trywrlock from another thread: EBUSY
# -> 300 ms clockwrlock from another thread: ETIMEDOUT
# -> rdlock: 0
# -> main reads                               __readers 0x00000000 (R 0 WL 0 WP 0)
# -> trywrlock from another thread: 0
# -> a writer holds it too                    __readers 0x00000003 (R 0 WL 1 WP 1)
# -> two unlocks on a free lock               __readers 0xfffffff0 (R 536870910 WL 0 WP 0)
# -> rdlock: EAGAIN, tryrdlock: EAGAIN
# -> [C] a reader thread exits without unlocking
# -> rdlock in a thread that then exits: 0
# -> 300 ms clockwrlock from another thread: ETIMEDOUT
# -> nobody alive holds it                    __readers 0x00000008 (R 1 WL 0 WP 0)
```

</details>

- **[A] Thread khác unlock thay.** `pthread_rwlock_unlock()` không thấy TID của thread gọi trong `__cur_writer`, nên coi đó là một reader unlock và trả 0. R về 0 trong lúc main vẫn đang đọc, và một writer lấy được khóa ngay.
- **[B] Unlock thừa.** Thừa một lần: R đang là 0, trừ 8 trên số `unsigned` 32 bit cho `0xfffffff8`, tức R = 536870911, bằng $2^{29} - 1$. Writer không vào được nữa: `trywrlock` trả `EBUSY`, bản có hạn chờ trả `ETIMEDOUT`. Reader vẫn vào được, vì lần cộng 8 làm `__readers` tràn về 0 (wrap around), và 0 không bị coi là quá số khóa đọc tối đa (mục 4.3). Lúc main đang đọc thì `__readers` lại là 0, nên một writer lấy được khóa. Thừa hai lần thì `__readers` là `0xfffffff0`. Cộng 8 vẫn bật bit 31, nên cả reader cũng bị từ chối: `rdlock` và `tryrdlock` trả `EAGAIN`, và `lock_shared()` của libstdc++ sẽ gọi lại mãi như ở mục 4.3.
- **[C] Thread giữ khóa đọc rồi kết thúc.** R ở lại 1 mãi, và writer chờ tới hết hạn. Chuẩn C++ coi thread kết thúc khi đang giữ khóa là undefined behavior ([N4659, [thread.sharedmutex.class] đoạn 3](https://timsong-cpp.github.io/cppwp/n4659/thread.sharedmutex.class#3)). Rwlock cũng không có cơ chế robust nào để dọn (mục 9).

> Khi debug một rwlock treo, nhìn giá trị của `__readers`. Gần `0xffffffff`, như `0xfffffff8` hay `0xfffffff0`, là unlock thừa: R đã tràn qua 0 (wrap around). R đầy vì thiếu unlock thì `__readers` là `0x7ffffff8` cộng các bit cờ, như lab ở mục 4.3 in ra. Nếu có thread đang gọi lại `lock_shared()` khi R đã đầy, lúc dừng chương trình còn có thể bắt gặp `0x80000000` cộng các bit cờ: thread đó vừa cộng 8 mà chưa kịp trừ lại (mục 5.2).

## 6. Bỏ đói

Bỏ đói có hai chiều. Writer bị bỏ đói khi các vùng đọc gối đầu nhau không dứt, và reader bị bỏ đói khi writer nối nhau không dứt. Chương trình dưới đây dựng cả hai:

<div align="center">

| Tham số | Bỏ đói writer | Bỏ đói reader |
|:---|:---|:---|
| Bên đến liên tục | 4 reader gối đầu nhau, lệch nhau 0.5 ms | 2 writer nối nhau |
| Mỗi lần giữ khóa | Chờ bận (busy-wait) 2 ms | Chờ bận 2 ms |
| Thread đến muộn | Một writer, lúc 100 ms | Một reader, lúc 101 ms, giữa một vùng ghi |
| Bên đến liên tục tự dừng | Lúc 1100 ms | Lúc 1100 ms |

</div>

Chương trình đo thread đến muộn chờ bao lâu, và đếm số lần bên kia được cấp khóa trong lúc thread đó chờ. Ở phần bỏ đói reader, chương trình còn đếm ba thứ. `writer sleeps meanwhile` là tổng số lần hai writer ngủ trong lúc reader chờ, tức số lần tự nhường CPU (voluntary context switch) đọc từ `/proc/self/task/<tid>/status`. `writer changes` là số lần khóa ghi chuyển từ writer này sang writer kia, in kèm giá trị của từng lượt (`rounds`). `last change at` là thời điểm của lần chuyển cuối, tính từ đầu lượt. Output in thêm tải của máy (load average) trước và sau khi chạy, cùng chế độ tần số của CPU. Chương trình chạy cho `std::shared_mutex`, cho ba kind của glibc, và cho `std::shared_mutex` đặt sau một cửa quay. Mỗi cấu hình chạy 5 lượt (round), và mỗi giá trị là median [min-max] qua 5 lượt:

<details>
<summary>Code</summary>

```cpp
// Starvation on a reader-writer lock. Each configuration runs 5 rounds, and
// each value is "median [min-max]" over those rounds.
//   Writer starvation: four readers loop on 2 ms read sections, started
//   0.5 ms apart, so some reader always holds the lock. A writer arrives
//   after 100 ms; the readers give up 1000 ms after that.
//   Reader starvation: two writers loop on 2 ms write sections. A reader
//   arrives after 101 ms, in the middle of a write section; the writers
//   give up 1000 ms after the writer part's 100 ms mark. The program also
//   counts how often the write lock passed from one writer to the other
//   while the reader waited, with the count of each round, and when the
//   last such change happened, in ms after the start of the round. It also
//   counts how often the writers went to sleep while the reader waited: the
//   sum of voluntary_ctxt_switches in /proc/self/task/<tid>/status over both
//   writers, read just before and just after the reader's lock call.
// The program prints how long the late thread waited and how many locks the
// other side got while it waited, for std::shared_mutex, for the three glibc
// rwlock kinds, and for std::shared_mutex behind a turnstile mutex.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread starvation.cpp -o /tmp/starvation && /tmp/starvation

#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>

using clock_type = std::chrono::steady_clock;

constexpr int rounds = 5;
constexpr auto section = std::chrono::microseconds(2000);
constexpr auto late_arrival = std::chrono::milliseconds(100);
constexpr auto reader_arrival = std::chrono::microseconds(101000);
constexpr auto give_up_after = std::chrono::milliseconds(1000);

class pthread_rw {
public:
    explicit pthread_rw(int kind) {
        pthread_rwlockattr_t attr;
        pthread_rwlockattr_init(&attr);
        pthread_rwlockattr_setkind_np(&attr, kind);
        pthread_rwlock_init(&rwlock_, &attr);
        pthread_rwlockattr_destroy(&attr);
    }
    ~pthread_rw() { pthread_rwlock_destroy(&rwlock_); }
    pthread_rw(const pthread_rw&) = delete;
    pthread_rw& operator=(const pthread_rw&) = delete;

    void lock_shared() { pthread_rwlock_rdlock(&rwlock_); }
    void unlock_shared() { pthread_rwlock_unlock(&rwlock_); }
    void lock() { pthread_rwlock_wrlock(&rwlock_); }
    void unlock() { pthread_rwlock_unlock(&rwlock_); }

private:
    pthread_rwlock_t rwlock_;
};

// Every request passes the gate first. A writer keeps the gate while it waits
// for the readers inside to leave, so new readers queue at the gate.
class turnstile_rw {
public:
    void lock_shared() {
        std::lock_guard<std::mutex> pass(gate_);
        rw_.lock_shared();
    }
    void unlock_shared() { rw_.unlock_shared(); }
    void lock() {
        std::lock_guard<std::mutex> pass(gate_);
        rw_.lock();
    }
    void unlock() { rw_.unlock(); }

private:
    std::mutex gate_;
    std::shared_mutex rw_;
};

struct result {
    double waited_ms;
    long granted;
    long sleeps;
    long changes;
    double last_change_ms;  // -1: no change
};

static void busy_wait(clock_type::duration d) {
    const auto until = clock_type::now() + d;
    while (clock_type::now() < until) {
    }
}

static double ms(clock_type::duration d) {
    return std::chrono::duration<double, std::milli>(d).count();
}

static long voluntary_switches(pid_t tid) {
    const std::string path = "/proc/self/task/" + std::to_string(tid) + "/status";
    std::FILE* file = std::fopen(path.c_str(), "r");
    char line[256];
    long count = -1;
    while (std::fgets(line, sizeof line, file)) {
        if (std::sscanf(line, "voluntary_ctxt_switches: %ld", &count) == 1) {
            break;
        }
    }
    std::fclose(file);
    return count;
}

// Four readers overlap; a writer comes late.
template <typename lock_type>
static result writer_waits(lock_type& lock) {
    std::atomic<bool> writer_done{false};
    std::atomic<bool> writer_waiting{false};
    std::atomic<long> granted{0};
    const auto start = clock_type::now();
    const auto give_up = start + late_arrival + give_up_after;
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back([&, i] {
            std::this_thread::sleep_until(start + section * i / 4);
            while (!writer_done && clock_type::now() < give_up) {
                lock.lock_shared();
                if (writer_waiting) {
                    ++granted;
                }
                busy_wait(section);
                lock.unlock_shared();
            }
        });
    }
    std::this_thread::sleep_until(start + late_arrival);
    const auto arrived = clock_type::now();
    writer_waiting = true;
    lock.lock();
    const auto acquired = clock_type::now();
    writer_waiting = false;
    lock.unlock();
    writer_done = true;
    for (std::thread& t : readers) {
        t.join();
    }
    return {ms(acquired - arrived), granted, 0, 0, -1};
}

// Two writers loop; a reader comes late.
template <typename lock_type>
static result reader_waits(lock_type& lock) {
    std::atomic<bool> reader_waiting{false};
    std::atomic<long> granted{0};
    std::atomic<long> changes{0};
    std::atomic<int> last_writer{-1};
    std::atomic<long> last_change_us{-1};
    std::atomic<pid_t> tids[2]{};
    std::atomic<bool> sleeps_read{false};
    const auto start = clock_type::now();
    const auto give_up = start + late_arrival + give_up_after;
    std::vector<std::thread> writers;
    for (int i = 0; i < 2; ++i) {
        writers.emplace_back([&, i] {
            tids[i] = gettid();
            while (clock_type::now() < give_up) {
                lock.lock();
                if (reader_waiting) {
                    ++granted;
                    const int previous = last_writer.exchange(i);
                    if (previous != -1 && previous != i) {
                        ++changes;
                        last_change_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                clock_type::now() - start).count();
                    }
                }
                busy_wait(section);
                lock.unlock();
            }
            // Stay alive, without sleeping, until the reader has read the /proc entry.
            while (!sleeps_read) {
            }
        });
    }
    std::this_thread::sleep_until(start + reader_arrival);
    const long sleeps_before = voluntary_switches(tids[0]) + voluntary_switches(tids[1]);
    const auto arrived = clock_type::now();
    reader_waiting = true;
    lock.lock_shared();
    const auto acquired = clock_type::now();
    const long sleeps = voluntary_switches(tids[0]) + voluntary_switches(tids[1]) - sleeps_before;
    sleeps_read = true;
    reader_waiting = false;
    lock.unlock_shared();
    for (std::thread& t : writers) {
        t.join();
    }
    return {ms(acquired - arrived), granted, sleeps, changes, last_change_us / 1000.0};
}

static std::string one_decimal(double v) {
    char text[32];
    std::snprintf(text, sizeof text, "%.1f", v);
    return text;
}

static std::string whole(double v) {
    char text[32];
    std::snprintf(text, sizeof text, "%.0f", v);
    return text;
}

// "median [min-max]" of the values.
static std::string summary(std::vector<double> v, std::string (*format)(double)) {
    std::sort(v.begin(), v.end());
    return format(v[v.size() / 2]) + " [" + format(v.front()) + "-" + format(v.back()) + "]";
}

struct config {
    const char* name;
    std::function<result(bool)> run;  // true: writer starvation, false: reader starvation
};

template <typename lock_type, typename... args>
static std::function<result(bool)> make(args... a) {
    return [=](bool writer_part) {
        lock_type lock(a...);
        return writer_part ? writer_waits(lock) : reader_waits(lock);
    };
}

int main() {
    const std::vector<config> configs = {
        {"std::shared_mutex", make<std::shared_mutex>()},
        {"PTHREAD_RWLOCK_PREFER_READER_NP (default)", make<pthread_rw>(PTHREAD_RWLOCK_PREFER_READER_NP)},
        {"PTHREAD_RWLOCK_PREFER_WRITER_NP", make<pthread_rw>(PTHREAD_RWLOCK_PREFER_WRITER_NP)},
        {"PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP", make<pthread_rw>(PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP)},
        {"std::shared_mutex behind a turnstile mutex", make<turnstile_rw>()},
    };
    for (bool writer_part : {true, false}) {
        std::printf(writer_part ? "[writer starvation: 4 readers overlap, a writer arrives]\n"
                                : "[reader starvation: 2 writers loop, a reader arrives]\n");
        std::vector<std::vector<result>> results(configs.size());
        for (int round = 0; round < rounds; ++round) {
            for (std::size_t c = 0; c < configs.size(); ++c) {
                results[c].push_back(configs[c].run(writer_part));
            }
        }
        for (std::size_t c = 0; c < configs.size(); ++c) {
            std::vector<double> waited, granted, sleeps, changes, last_change;
            std::string changes_by_round;
            for (const result& r : results[c]) {
                waited.push_back(r.waited_ms);
                granted.push_back(r.granted);
                sleeps.push_back(r.sleeps);
                changes.push_back(r.changes);
                changes_by_round += " " + whole(r.changes);
                if (r.last_change_ms >= 0) {
                    last_change.push_back(r.last_change_ms);
                }
            }
            std::printf("%-46s %s waited %s ms, %s locks granted meanwhile %s",
                    configs[c].name, writer_part ? "writer" : "reader", summary(waited, one_decimal).c_str(),
                    writer_part ? "read" : "write", summary(granted, whole).c_str());
            if (!writer_part) {
                std::printf(",\n%-46s writer sleeps meanwhile %s, writer changes %s (rounds:%s)", "",
                        summary(sleeps, whole).c_str(), summary(changes, whole).c_str(), changes_by_round.c_str());
                if (last_change.size() == results[c].size()) {
                    std::printf(", last change at %s ms", summary(last_change, one_decimal).c_str());
                }
            }
            std::printf("\n");
        }
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread starvation.cpp -o /tmp/starvation
cut -d' ' -f1-3 /proc/loadavg
# -> 2.62 4.33 4.34
cat /sys/devices/system/cpu/cpu*/cpufreq/{scaling_governor,energy_performance_preference} | sort | uniq -c
# ->      22 balance_performance
# ->      22 powersave
grep . /sys/devices/system/cpu/intel_pstate/no_turbo /sys/class/power_supply/AC/online
# -> /sys/devices/system/cpu/intel_pstate/no_turbo:0
# -> /sys/class/power_supply/AC/online:1
/tmp/starvation
# -> [writer starvation: 4 readers overlap, a writer arrives]
# -> std::shared_mutex                              writer waited 1001.7 [1001.6-1001.7] ms, read locks granted meanwhile 2000 [2000-2000]
# -> PTHREAD_RWLOCK_PREFER_READER_NP (default)      writer waited 1001.7 [1001.6-1001.7] ms, read locks granted meanwhile 2000 [2000-2000]
# -> PTHREAD_RWLOCK_PREFER_WRITER_NP                writer waited 1001.6 [1001.6-1001.7] ms, read locks granted meanwhile 2000 [2000-2000]
# -> PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP   writer waited 1.5 [1.5-2.1] ms, read locks granted meanwhile 0 [0-0]
# -> std::shared_mutex behind a turnstile mutex     writer waited 1.6 [1.5-2.0] ms, read locks granted meanwhile 0 [0-0]
# -> [reader starvation: 2 writers loop, a reader arrives]
# -> std::shared_mutex                              reader waited 1.1 [1.0-1.2] ms, write locks granted meanwhile 0 [0-0],
# ->                                                writer sleeps meanwhile 2 [2-2], writer changes 0 [0-0] (rounds: 0 0 0 0 0)
# -> PTHREAD_RWLOCK_PREFER_READER_NP (default)      reader waited 1.1 [1.1-1.2] ms, write locks granted meanwhile 0 [0-0],
# ->                                                writer sleeps meanwhile 2 [2-2], writer changes 0 [0-0] (rounds: 0 0 0 0 0)
# -> PTHREAD_RWLOCK_PREFER_WRITER_NP                reader waited 1001.6 [1001.6-1001.7] ms, write locks granted meanwhile 500 [500-500],
# ->                                                writer sleeps meanwhile 499 [499-499], writer changes 1 [1-1] (rounds: 1 1 1 1 1), last change at 1100.7 [1100.6-1100.8] ms
# -> PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP   reader waited 1001.5 [1001.5-1001.7] ms, write locks granted meanwhile 500 [500-500],
# ->                                                writer sleeps meanwhile 499 [499-499], writer changes 1 [1-1] (rounds: 1 1 1 1 1), last change at 1100.7 [1100.5-1100.7] ms
# -> std::shared_mutex behind a turnstile mutex     reader waited 3.6 [3.4-4.0] ms, write locks granted meanwhile 1 [1-1],
# ->                                                writer sleeps meanwhile 3 [2-3], writer changes 0 [0-0] (rounds: 0 0 0 0 0)
cut -d' ' -f1-3 /proc/loadavg
# -> 3.29 4.29 4.33
```

</details>

### 6.1. Bỏ đói writer

Với `std::shared_mutex` trên glibc, writer bị bỏ đói khi lúc nào cũng còn ít nhất một reader giữ khóa. Lý do nằm ở bước 4 của khóa đọc (mục 5.3). Writer bật WL rồi chờ reader cuối cùng bàn giao giai đoạn, nhưng reader mới cứ cộng vào R vì đang ở giai đoạn đọc. R không lúc nào về 0, nên không có reader cuối cùng nào để bàn giao, và trạng thái #4 kéo dài mãi. Trong lab, bốn reader lệch nhau 0.5 ms, và reader nào vừa unlock là khóa lại ngay, nên R không lúc nào về 0.

- **Ba dòng đầu, writer chờ khoảng 1001.7 ms**: median 1001.7 ms với `std::shared_mutex` và kind 0, 1001.6 ms với kind 1, min-max của cả ba dòng là 1001.6-1001.7 ms. Writer đến ở mốc 100 ms và chờ tới lúc reader tự dừng ở mốc 1100 ms, cộng phần còn lại của vùng đọc cuối cùng. Reader không dừng thì writer chờ mãi.
- **2000 lần khóa đọc (median, min-max 2000-2000)** là $4 \times 1000 / 2 = 2000$: 4 reader, mỗi lần đọc giữ khóa 2 ms, trong 1000 ms. Reader chạy hết tốc độ như thể không có writer nào chờ.
- **Kind 1 bỏ đói writer giống hệt kind mặc định**, đúng như man page nói (mục 3.3).
- **Kind 2 chặn reader mới**, nên writer chỉ chờ các vùng đọc đang dở. Lúc writer đến, vùng đọc mới nhất bắt đầu chưa quá 0.5 ms, nên còn khoảng 1.5-2 ms nữa mới xong. Con số đó khớp với 1.5 ms (median, min-max 1.5-2.1) đo được.

Cửa quay là cách có ưu tiên writer mà vẫn dùng `std::shared_mutex`. Mọi thread đi qua một `std::mutex` trước, và writer giữ nó trong lúc chờ reader ra:

```cpp
class turnstile_rw {
public:
    void lock_shared() {
        std::lock_guard<std::mutex> pass(gate_);
        rw_.lock_shared();
    }
    void unlock_shared() { rw_.unlock_shared(); }
    void lock() {
        std::lock_guard<std::mutex> pass(gate_);
        rw_.lock();
    }
    void unlock() { rw_.unlock(); }

private:
    std::mutex gate_;
    std::shared_mutex rw_;
};
```

Reader lấy khóa đọc trong lúc còn giữ `gate_`. Vì vậy khi writer đang giữ `gate_` để chờ reader cũ ra, không reader mới nào lấy được khóa đọc, và writer chờ 1.6 ms (median), gần mức 1.5 ms của kind 2. Cái giá cũng giống kind 2: thread đang giữ khóa đọc mà đi qua cửa quay lần nữa thì deadlock nếu có writer đang giữ `gate_`. Lần đi qua thứ hai chờ `gate_`, còn writer giữ `gate_` thì chờ chính khóa đọc của thread đó. Chương trình dưới đây dựng đúng cảnh đó:

<details>
<summary>Code</summary>

```cpp
// The turnstile of section 6.1 deadlocks on a nested read lock. The main
// thread takes a read lock through the turnstile. A writer arrives and waits
// for that read lock while it holds the gate. Then the main thread asks for
// a second read lock, which first has to pass the gate.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread turnstile_reentry.cpp -o /tmp/turnstile_reentry
//   timeout 3 /tmp/turnstile_reentry; echo "exit status: $?"

#include <chrono>
#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <thread>

class turnstile_rw {
public:
    void lock_shared() {
        std::lock_guard<std::mutex> pass(gate_);
        rw_.lock_shared();
    }
    void unlock_shared() { rw_.unlock_shared(); }
    void lock() {
        std::lock_guard<std::mutex> pass(gate_);
        rw_.lock();
    }
    void unlock() { rw_.unlock(); }

private:
    std::mutex gate_;
    std::shared_mutex rw_;
};

int main() {
    turnstile_rw rw;
    rw.lock_shared();
    std::printf("main holds a read lock\n");
    std::thread writer([&rw] {
        rw.lock();
        rw.unlock();
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::printf("the writer waits inside the gate; main asks for a second read lock...\n");
    std::fflush(stdout);
    rw.lock_shared();
    std::printf("never printed\n");
    rw.unlock_shared();
    rw.unlock_shared();
    writer.join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread turnstile_reentry.cpp -o /tmp/turnstile_reentry
timeout 3 /tmp/turnstile_reentry; echo "exit status: $?"
# -> main holds a read lock
# -> the writer waits inside the gate; main asks for a second read lock...
# -> exit status: 124
```

</details>

Main không in được dòng thứ ba: lần đi qua thứ hai chờ `gate_`, còn writer giữ `gate_` và chờ khóa đọc đầu tiên của main. `timeout` giết process sau 3 s, nên exit status là `124`.

> Bỏ đói không cần nhiều thread: lab chỉ có 4 reader. Chỉ cần các vùng đọc gối đầu nhau, ví dụ vài worker cùng đọc một cache dùng chung trên mỗi request, là writer của `std::shared_mutex` trên glibc có thể không bao giờ vào được.

Hai hệ thống lớn chọn hai hướng ngược nhau:

- **Kernel Linux hạn chế reader vượt writer đang chờ.** Khi có thread chờ, `rw_semaphore` bật cờ `RWSEM_FLAG_WAITERS`, nên reader mới không vào theo fast path ([`kernel/locking/rwsem.c`, dòng 127-128](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L127-L128), [dòng 248](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L248)). Reader vẫn lấy trộm khóa (lock stealing) được khi khóa không do reader khác giữ, chưa có writer giữ và chưa ai bật cờ `HANDOFF` ([dòng 1003-1015](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L1003-L1015)). Writer chờ quá khoảng 4 ms (`RWSEM_WAIT_TIMEOUT`, [dòng 354-359](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L354-L359)) thì bật `HANDOFF`, và từ đó không ai lấy khóa trước nó được ([dòng 614-645](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L614-L645)).
- **MariaDB cần ưu tiên reader tuyệt đối.** Bộ dò deadlock của hệ thống metadata lock cần một bảo đảm: lock đang có reader thì lần khóa đọc mới không bao giờ bị chặn, kể cả khi có writer đang chờ. Header của `rw_pr_lock_t` ghi bảo đảm đó thành hợp đồng của lock ([`include/my_pthread.h`, dòng 490-501](https://github.com/MariaDB/server/blob/mariadb-10.11.6/include/my_pthread.h#L490-L501)).

### 6.2. Bỏ đói reader

Ở kind 1 và 2, reader bị bỏ đói khi writer nối nhau, vì bàn giao giữa writer (mục 5.3) không trả giai đoạn cho reader. Kind 2 vì vậy đổi bỏ đói writer lấy bỏ đói reader, còn kind 1 bỏ đói cả hai chiều. Writer unlock mà còn writer đăng ký chờ thì giữ nguyên WL, nên giai đoạn không bao giờ chuyển sang reader. Reader đến lúc writer đang giữ khóa thì cộng 8 rồi chờ ở #8 (bước 6 của khóa đọc). Nó chỉ được bàn giao giai đoạn khi một writer unlock mà không còn writer nào chờ.

- **Kind 1 và 2, reader chờ 1001.5-1001.6 ms (median, min-max 1001.5-1001.7)**, tới khi writer tự dừng. Trong lúc đó hai writer được cấp 500 khóa ghi, đúng bằng $1000 / 2 = 500$ vùng ghi 2 ms. Hai writer không luân phiên: ở cả 5 lượt của mỗi kind, khóa ghi chỉ chuyển sang writer kia đúng một lần (`writer changes` là 1 ở mọi lượt). Writer vừa unlock gọi `lock()` ngay, đăng ký lại và lấy lại chính token nó vừa đặt ([dòng 669-693](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L669-L693)). Writer kia vẫn đăng ký trong `__writers`, nên ở mỗi lần unlock `__writers` khác 0 và WL không tắt. Lần chuyển cuối xảy ra ở mốc 1100.7 ms (median, min-max 1100.5-1100.8). Writer đang giữ khóa hết giờ ở mốc 1100 ms, và lần unlock cuối của nó bàn giao cho writer kia. Writer kia chạy thêm một vùng ghi 2 ms rồi mới dừng. Reader đến ở mốc 101 ms, nên chờ khoảng $1100.7 + 2 - 101 = 1001.7$ ms, khớp với số đo trong khoảng 0.2 ms.
- **Writer thua bị đánh thức ở mỗi lần unlock rồi ngủ lại.** Gọi writer đang giữ khóa là A, writer kia là B. B đã bật `FUTEX_USED` trên `__writers_futex` trước khi ngủ, nên mỗi lần A unlock, glibc đánh thức một writer đang ngủ trên word đó (bước 1 và 4 của unlock khóa ghi, mục 5.3). B thức dậy thì A đã lấy lại token, nên B ngủ tiếp. Lab đếm được 499 lần ngủ (median, min-max 499-499) trong lúc reader chờ, so với 500 khóa ghi được cấp. Chương trình không tách số lần ngủ theo từng writer, nên cách chia dưới đây là suy luận khớp với hai số đo. A unlock 500 lần trong lúc reader chờ. Sau 499 lần đầu, B thức dậy, thua và ngủ lại. Lần thứ 500, ở mốc 1100.7 ms, A hết giờ nên không khóa lại, B lấy được token, và đó là lần đổi writer duy nhất.
- **Kind 0, reader chờ 1.1 ms (median, min-max 1.0-1.2)**, tức phần còn lại của vùng ghi đang dở, vì reader đến giữa vùng ghi 2 ms. Kind 0 không bàn giao giữa writer, nên writer unlock là tắt WL và bàn giao giai đoạn cho reader đang chờ. Hai writer chỉ ngủ 2 lần trong lúc reader chờ, so với 499 lần ở kind 1 và 2.
- **Cửa quay, reader chờ 3.6 ms (median, min-max 3.4-4.0)**, với 1 khóa ghi được cấp và 3 lần writer ngủ (median). Bên trong cửa quay là kind 0, và bảng dưới đây là thứ tự các bước.

Lúc reader đến, writer W1 đang giữ khóa ghi, còn writer W2 giữ `gate_` trong lúc chờ W1 bên trong `rw_.lock()`:

<div align="center">

| Bước | W1 | W2 | Reader |
|---:|:---|:---|:---|
| 1 | Giữ khóa ghi | Giữ `gate_`, chờ W1 | |
| 2 | | | Đến lúc 101 ms, chờ `gate_` |
| 3 | Unlock, quay lại chờ `gate_` | Có khóa ghi, trả `gate_` | |
| 4 | | | Lấy `gate_`, giữ nó trong lúc chờ W2 |
| 5 | | Unlock | Có khóa đọc, trả `gate_` |

</div>

Cửa quay không bỏ đói bên nào trong hai lab. Ở lab này, reader chờ phần còn lại của vùng ghi của W1, từ 0 tới 2 ms tùy lúc reader đến, cộng trọn 2 ms của W2 và các lần đánh thức thread. Số đo 3.6 ms (median) nằm trong khoảng 2-4 ms đó. Cả 5 lượt chỉ có 1 khóa ghi được cấp trong lúc reader chờ. Nếu W1 lấy `gate_` trước reader ở bước 4 thì W1 sẽ được cấp thêm một khóa ghi, nên ở cả 5 lượt reader đã lấy `gate_` trước W1. Thứ tự đó không được bảo đảm, vì `std::mutex` không hứa thứ tự nào (mục 3.6 của [mutex.md](../../mutex.md)).

## 7. So sánh hiệu năng với `std::mutex`

Kết luận dưới đây đúng ở cả năm lần chạy riêng, từ 2 tới 22 thread. Với vùng đọc từ khoảng 26 ns (64 phần tử), `std::shared_mutex` nhanh hơn `std::mutex` ở mọi phép đo. Ở khoảng 15 ns (32 phần tử), nó chậm hơn ở 2-9 trên 25 phép đo mỗi lần chạy. Với vùng đọc 1.0-5.9 ns (1-16 phần tử) và chỉ đọc, không kiểu nào nhanh hơn ổn định: số phép đo `std::shared_mutex` chậm hơn đổi từ 6 tới 24 trên 25 giữa các lần chạy. Khi cứ 1000 thao tác có một lần ghi, ở 1 và 4 phần tử, nó chậm hơn ở 23-25 trên 25 phép đo mỗi lần chạy. Mọi số trong mục này đo trên máy ở blockquote đầu note. Thread không được ghim, trừ phần 1 thread chạy bằng `taskset` trong khối Output đầu tiên. Điều kiện đo in ở đầu mỗi lần chạy: governor `powersave` với EPP `balance_performance`, turbo bật, cắm điện, trừ lần chạy thứ tư chạy pin (`AC/online:0`). Máy vẫn chạy các ứng dụng desktop thường ngày. Load average 1 phút trước mỗi lần chạy chỉ đọc là 2.5-3.0. Lần chạy có ghi bắt đầu ngay sau đó, nên load lúc đó còn gồm tải của lần chạy trước (8.3-8.9). Số in sau khi chạy gồm cả các thread của chính lab. Kết luận chỉ đúng trong điều kiện đó.

Chương trình dưới đây cho mỗi thread lặp trong 150 ms. Một lần đọc có ba bước: lock, tính tổng N phần tử đầu của một bảng `uint64_t` dùng chung (N = 1, 4, 16, 32, 64 hoặc 1024, cột `elements`), rồi unlock. Khóa là `lock()` với `std::mutex`, `lock_shared()` với `std::shared_mutex`. Số thread là 1, 2, 4, 8, 16 và 22. Có hai chế độ: chỉ đọc (tham số `0`), và cứ 1000 thao tác thì một lần ghi dưới `lock()`. Ở chế độ chỉ đọc có thêm cột `no lock`: cùng vòng lặp mà không khóa gì, hợp lệ vì không ai ghi. Cột này cho biết vùng đọc dài bao nhiêu, và thông lượng khi không có khóa nào.

Mỗi cấu hình chạy 5 lượt (round). Mỗi ô là median [min-max] qua 5 lượt, ghi hai chữ số có nghĩa, vì min và max lệch nhau tới vài chục phần trăm. Cột `ratio` là `std::shared_mutex` chia `std::mutex` trong cùng một lượt, lớn hơn 1 là `std::shared_mutex` nhanh hơn. Cuối mỗi chế độ là sáu dòng tổng hợp cho 2-22 thread, mỗi dòng gom 25 phép đo (5 mức thread nhân 5 lượt). Chương trình chạy năm lần riêng, mỗi lần đủ hai chế độ, các lần bắt đầu cách nhau 10-37 phút. Khối Output in đủ bảng của lần chạy đầu, rồi phần 1 thread ghim CPU (giải thích ở cuối mục này), rồi chỉ dòng tổng hợp của bốn lần chạy sau:

<details>
<summary>Code</summary>

```cpp
// Read-mostly throughput, std::mutex vs std::shared_mutex. A measurement
// runs every thread for 150 ms. A read takes the lock (lock() for
// std::mutex, lock_shared() for std::shared_mutex), sums the first N
// entries of a shared table (N = 1, 4, 16, 32, 64 or 1024, column
// "elements"), and unlocks. With the first argument K > 0, every K-th
// operation of a thread is a write that bumps one entry under lock()
// (default 1000; 0 = reads only). The second argument caps the number of
// threads (default 22).
// Every configuration runs in 5 rounds. A cell is "median [min-max]" over
// the rounds, in millions of operations per second summed over all threads,
// with two significant digits. "ratio" is shared_mutex / mutex within one
// round. With reads only, a last column runs the same loop with no lock at
// all (nobody writes, so there is no race).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread read_mostly_bench.cpp -o /tmp/read_mostly_bench
//   /tmp/read_mostly_bench 0
//   /tmp/read_mostly_bench

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

using clock_type = std::chrono::steady_clock;

constexpr auto run_time = std::chrono::milliseconds(150);
constexpr int rounds = 5;
constexpr int table_size = 4096;
constexpr int thread_counts[] = {1, 2, 4, 8, 16, 22};
constexpr int section_lengths[] = {1, 4, 16, 32, 64, 1024};

alignas(64) static std::uint64_t table[table_size];

struct no_lock {
    void lock() {}
    void unlock() {}
};

static void read_lock(std::mutex& m) { m.lock(); }
static void read_unlock(std::mutex& m) { m.unlock(); }
static void read_lock(std::shared_mutex& m) { m.lock_shared(); }
static void read_unlock(std::shared_mutex& m) { m.unlock_shared(); }
static void read_lock(no_lock&) {}
static void read_unlock(no_lock&) {}

struct alignas(64) control {
    std::atomic<bool> go{false};
    std::atomic<bool> stop{false};
};

template <typename lock_type>
static double mops(int thread_count, int section_length, long write_every) {
    alignas(64) lock_type m;
    control ctl;
    std::vector<long> ops(thread_count, 0);
    std::atomic<std::uint64_t> sink{0};
    std::vector<std::thread> threads;

    for (int t = 0; t < thread_count; ++t) {
        threads.emplace_back([&, t] {
            while (!ctl.go.load(std::memory_order_acquire)) {
            }
            long done = 0;
            std::uint64_t sum = 0;
            while (!ctl.stop.load(std::memory_order_relaxed)) {
                if (write_every > 0 && done % write_every == write_every - 1) {
                    std::lock_guard<lock_type> lock(m);
                    ++table[done % table_size];
                } else {
                    read_lock(m);
                    for (int k = 0; k < section_length; ++k) {
                        sum += table[k];
                    }
                    read_unlock(m);
                }
                ++done;
            }
            ops[t] = done;
            sink += sum;
        });
    }

    const auto start = clock_type::now();
    ctl.go.store(true, std::memory_order_release);
    std::this_thread::sleep_for(run_time);
    ctl.stop = true;
    for (std::thread& th : threads) {
        th.join();
    }
    const double seconds = std::chrono::duration<double>(clock_type::now() - start).count();
    long total = 0;
    for (long done : ops) {
        total += done;
    }
    return total / seconds / 1e6;
}

// Two significant digits: 11296 -> "11000", 61.57 -> "62", 8.064 -> "8.1", 0.964 -> "0.96".
static std::string sig2(double v) {
    char text[32];
    if (v <= 0) {
        return "0";
    }
    int digits = static_cast<int>(std::floor(std::log10(v)));
    double mantissa = std::round(v / std::pow(10.0, digits - 1));
    if (mantissa >= 100) {  // 99.6 rounds up to 100: one more digit before the point
        mantissa /= 10;
        ++digits;
    }
    std::snprintf(text, sizeof text, "%.*f", std::max(0, 1 - digits), mantissa * std::pow(10.0, digits - 1));
    return text;
}

// "median [min-max]" of the values.
static std::string summary(std::vector<double> v, std::string (*format)(double)) {
    std::sort(v.begin(), v.end());
    return format(v[v.size() / 2]) + " [" + format(v.front()) + "-" + format(v.back()) + "]";
}

int main(int argc, char** argv) {
    const long write_every = argc > 1 ? std::atol(argv[1]) : 1000;
    const int max_threads = argc > 2 ? std::atoi(argv[2]) : 22;
    const bool reads_only = write_every == 0;
    const int lengths = std::size(section_lengths);
    const int counts = std::size(thread_counts);

    // [length][count] -> one value per round
    using cell = std::vector<std::vector<std::vector<double>>>;
    const auto empty = [&] { return cell(lengths, std::vector<std::vector<double>>(counts)); };
    cell plain = empty(), shared = empty(), ratio = empty(), none = empty();

    for (int round = 0; round < rounds; ++round) {
        for (int l = 0; l < lengths; ++l) {
            for (int c = 0; c < counts && thread_counts[c] <= max_threads; ++c) {
                const int n = thread_counts[c];
                const int len = section_lengths[l];
                const double p = mops<std::mutex>(n, len, write_every);
                const double s = mops<std::shared_mutex>(n, len, write_every);
                plain[l][c].push_back(p);
                shared[l][c].push_back(s);
                ratio[l][c].push_back(s / p);
                if (reads_only) {
                    none[l][c].push_back(mops<no_lock>(n, len, write_every));
                }
            }
        }
    }

    std::printf("write every %ld operations (0 = reads only), %d rounds, median [min-max] in Mop/s\n", write_every, rounds);
    std::printf("%7s %8s %20s %20s %18s", "threads", "elements", "mutex", "shared_mutex", "ratio");
    if (reads_only) {
        std::printf(" %22s", "no lock");
    }
    std::printf("\n");
    for (int l = 0; l < lengths; ++l) {
        for (int c = 0; c < counts && thread_counts[c] <= max_threads; ++c) {
            std::printf("%7d %8d %20s %20s %18s", thread_counts[c], section_lengths[l],
                    summary(plain[l][c], sig2).c_str(), summary(shared[l][c], sig2).c_str(),
                    summary(ratio[l][c], sig2).c_str());
            if (reads_only) {
                std::printf(" %22s", summary(none[l][c], sig2).c_str());
            }
            std::printf("\n");
        }
    }

    if (max_threads < 2) {
        return 0;
    }
    std::printf("2-22 threads, all rounds:\n");
    for (int l = 0; l < lengths; ++l) {
        std::vector<double> ratios, shared_mops;
        int slower = 0;
        for (int c = 1; c < counts && thread_counts[c] <= max_threads; ++c) {
            for (int r = 0; r < rounds; ++r) {
                ratios.push_back(ratio[l][c][r]);
                shared_mops.push_back(shared[l][c][r]);
                slower += ratio[l][c][r] < 1.0;
            }
        }
        std::printf("  elements %4d: ratio %s, shared_mutex slower in %d of %zu, shared_mutex peak %s Mop/s\n",
                section_lengths[l], summary(ratios, sig2).c_str(), slower, ratios.size(),
                sig2(*std::max_element(shared_mops.begin(), shared_mops.end())).c_str());
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread read_mostly_bench.cpp -o /tmp/read_mostly_bench
# run 1 of 5
cut -d' ' -f1-3 /proc/loadavg
# -> 2.96 2.71 3.27
cat /sys/devices/system/cpu/cpu*/cpufreq/{scaling_governor,energy_performance_preference} | sort | uniq -c
# ->      22 balance_performance
# ->      22 powersave
grep . /sys/devices/system/cpu/intel_pstate/no_turbo /sys/class/power_supply/AC/online
# -> /sys/devices/system/cpu/intel_pstate/no_turbo:0
# -> /sys/class/power_supply/AC/online:1
/tmp/read_mostly_bench 0
# -> write every 0 operations (0 = reads only), 5 rounds, median [min-max] in Mop/s
# -> threads elements                mutex         shared_mutex              ratio                no lock
# ->       1        1           64 [60-81]           59 [57-77]   0.94 [0.87-0.97]         980 [880-1300]
# ->       2        1           14 [14-18]           13 [12-16]   0.92 [0.84-0.95]       1900 [1700-2600]
# ->       4        1           12 [10-14]           12 [11-14]     1.1 [0.93-1.1]       3700 [3400-4300]
# ->       8        1          11 [9.5-12]          11 [9.5-13]      1.0 [1.0-1.1]       6300 [5800-8700]
# ->      16        1         9.4 [8.7-10]           10 [10-11]      1.1 [1.0-1.3]     10000 [9800-12000]
# ->      22        1         8.8 [7.8-10]          10 [8.5-11]     1.2 [0.89-1.4]     10000 [9600-11000]
# ->       1        4           65 [56-76]           62 [53-70]   0.95 [0.85-0.96]          670 [570-770]
# ->       2        4           14 [13-15]           13 [11-14]   0.91 [0.77-0.93]       1300 [1300-1400]
# ->       4        4           12 [11-13]          11 [9.6-13]   0.95 [0.85-0.98]       2600 [2300-2900]
# ->       8        4          10 [8.9-12]          11 [9.5-12]     1.1 [0.95-1.3]       3800 [3400-5100]
# ->      16        4         8.9 [8.3-10]           10 [10-11]      1.1 [1.1-1.2]       5300 [5100-6000]
# ->      22        4        8.4 [7.5-9.8]           11 [10-11]      1.2 [1.0-1.4]       5000 [4800-5700]
# ->       1       16           62 [47-76]           57 [53-73]    0.97 [0.89-1.1]          170 [160-200]
# ->       2       16           15 [14-16]           12 [11-16]    0.89 [0.77-1.0]          320 [270-370]
# ->       4       16           11 [10-12]           11 [11-15]     1.1 [0.97-1.3]          590 [580-770]
# ->       8       16         9.4 [8.5-10]          10 [9.5-12]      1.1 [1.0-1.2]       1100 [1100-1400]
# ->      16       16        8.5 [7.4-9.5]          10 [8.3-10]      1.2 [1.0-1.4]       2100 [1700-2100]
# ->      22       16        7.8 [7.1-9.4]         9.8 [9.0-10]      1.3 [1.1-1.4]       2000 [1900-2100]
# ->       1       32           51 [40-64]           49 [45-56]     1.0 [0.77-1.2]             65 [54-85]
# ->       2       32           13 [12-14]           13 [13-16]    0.98 [0.93-1.2]          120 [110-180]
# ->       4       32         9.6 [9.0-11]           12 [10-14]      1.2 [1.1-1.3]          250 [230-300]
# ->       8       32         8.3 [7.4-10]          11 [9.0-12]      1.3 [1.2-1.3]          530 [480-610]
# ->      16       32        6.9 [6.2-7.9]        9.3 [8.8-9.6]      1.3 [1.2-1.5]        1000 [890-1000]
# ->      22       32        6.5 [6.0-7.8]        8.9 [8.5-9.7]      1.4 [1.1-1.5]       1000 [1000-1100]
# ->       1       64           26 [26-32]           27 [25-29]    0.99 [0.92-1.0]             39 [37-47]
# ->       2       64          11 [9.2-11]           14 [11-16]      1.3 [1.1-1.5]             77 [76-93]
# ->       4       64        8.2 [6.9-9.7]           13 [11-16]      1.5 [1.3-1.9]          150 [140-180]
# ->       8       64        6.0 [5.7-6.9]           11 [11-14]      1.9 [1.8-2.0]          280 [270-340]
# ->      16       64        5.2 [4.9-5.9]        9.3 [8.8-9.6]      1.7 [1.6-2.0]          490 [480-530]
# ->      22       64        5.0 [4.1-5.9]        9.0 [7.9-9.4]      1.8 [1.6-1.9]          570 [560-600]
# ->       1     1024        3.2 [3.1-3.9]        3.4 [3.3-3.5]     1.1 [0.89-1.1]          3.2 [3.2-3.9]
# ->       2     1024        1.9 [1.7-2.1]        5.9 [5.5-6.7]      3.1 [2.7-3.8]          6.7 [6.4-7.5]
# ->       4     1024        1.5 [1.3-1.5]         9.9 [9.0-11]      7.2 [6.5-7.8]             13 [11-15]
# ->       8     1024        1.3 [1.3-1.4]           14 [12-16]        10 [9.2-11]             22 [21-25]
# ->      16     1024        1.2 [1.2-1.3]        9.1 [7.8-9.6]      7.3 [6.8-7.5]             36 [34-37]
# ->      22     1024       1.0 [0.93-1.1]        6.8 [6.5-8.2]      6.8 [6.5-7.2]             39 [39-41]
# -> 2-22 threads, all rounds:
# ->   elements    1: ratio 1.0 [0.84-1.4], shared_mutex slower in 8 of 25, shared_mutex peak 16 Mop/s
# ->   elements    4: ratio 1.0 [0.77-1.4], shared_mutex slower in 11 of 25, shared_mutex peak 14 Mop/s
# ->   elements   16: ratio 1.1 [0.77-1.4], shared_mutex slower in 6 of 25, shared_mutex peak 16 Mop/s
# ->   elements   32: ratio 1.3 [0.93-1.5], shared_mutex slower in 3 of 25, shared_mutex peak 16 Mop/s
# ->   elements   64: ratio 1.7 [1.1-2.0], shared_mutex slower in 0 of 25, shared_mutex peak 16 Mop/s
# ->   elements 1024: ratio 6.9 [2.7-11], shared_mutex slower in 0 of 25, shared_mutex peak 16 Mop/s
cut -d' ' -f1-3 /proc/loadavg
# -> 8.57 4.76 3.96
/tmp/read_mostly_bench
# -> write every 1000 operations (0 = reads only), 5 rounds, median [min-max] in Mop/s
# -> threads elements                mutex         shared_mutex              ratio
# ->       1        1           64 [58-68]           56 [53-58]   0.89 [0.85-0.90]
# ->       2        1           15 [13-16]           12 [11-12]   0.78 [0.73-0.84]
# ->       4        1          11 [9.5-12]        8.7 [8.4-9.8]   0.81 [0.68-0.97]
# ->       8        1        9.1 [9.0-9.9]        7.2 [6.4-7.6]   0.78 [0.71-0.80]
# ->      16        1        8.1 [7.7-8.5]        6.8 [6.5-7.2]   0.84 [0.81-0.92]
# ->      22        1        7.9 [7.6-8.4]        6.8 [6.8-7.2]   0.87 [0.81-0.91]
# ->       1        4           60 [55-63]           56 [50-58]   0.92 [0.90-0.95]
# ->       2        4           15 [14-16]           12 [11-13]   0.85 [0.74-0.89]
# ->       4        4           11 [10-12]         9.5 [7.7-10]   0.84 [0.73-0.96]
# ->       8        4         9.5 [8.8-10]        7.5 [6.2-7.5]   0.78 [0.62-0.86]
# ->      16        4        8.1 [7.3-8.3]        6.9 [6.6-6.9]   0.84 [0.83-0.92]
# ->      22        4        7.9 [7.7-8.2]        6.8 [6.3-7.3]   0.84 [0.82-0.89]
# ->       1       16           56 [47-57]           52 [47-53]    0.96 [0.81-1.1]
# ->       2       16           14 [13-14]           12 [10-12]   0.87 [0.78-0.91]
# ->       4       16          10 [9.6-11]         8.7 [8.4-10]   0.88 [0.81-0.95]
# ->       8       16        8.6 [8.1-9.2]        7.4 [7.1-7.7]   0.85 [0.82-0.92]
# ->      16       16        7.1 [7.0-7.7]        6.7 [6.6-7.6]   0.94 [0.87-0.99]
# ->      22       16        7.1 [6.9-7.3]        6.9 [6.3-7.1]    0.99 [0.91-1.0]
# ->       1       32           44 [39-46]           46 [44-50]      1.1 [1.0-1.2]
# ->       2       32           13 [13-13]           12 [10-12]   0.90 [0.77-0.96]
# ->       4       32        8.8 [8.3-9.9]         9.7 [8.0-10]     1.1 [0.92-1.2]
# ->       8       32        7.4 [7.2-7.6]        7.8 [6.7-8.5]     1.0 [0.93-1.1]
# ->      16       32        6.4 [5.9-6.8]        7.2 [6.6-7.5]     1.1 [0.97-1.2]
# ->      22       32        5.9 [5.8-6.2]        7.0 [6.7-7.0]      1.2 [1.1-1.2]
# ->       1       64           24 [21-26]           25 [24-26]     1.1 [0.94-1.2]
# ->       2       64          10 [9.0-11]           13 [11-13]      1.3 [1.2-1.4]
# ->       4       64        6.7 [5.9-7.3]          10 [9.2-11]      1.6 [1.4-1.7]
# ->       8       64        5.3 [5.0-5.5]        7.9 [7.4-8.4]      1.5 [1.4-1.6]
# ->      16       64        4.6 [4.5-4.9]        7.4 [7.2-7.7]      1.6 [1.5-1.7]
# ->      22       64        4.5 [4.3-4.6]        7.5 [7.2-7.6]      1.7 [1.6-1.7]
# ->       1     1024        2.9 [2.7-3.2]        3.1 [3.0-3.3]      1.1 [1.0-1.1]
# ->       2     1024        1.7 [1.7-1.9]        5.1 [4.8-5.6]      2.9 [2.8-3.2]
# ->       4     1024        1.4 [1.2-1.4]        7.8 [6.9-8.4]      5.9 [4.8-6.5]
# ->       8     1024        1.2 [1.2-1.2]        6.1 [5.4-7.1]      5.2 [4.6-5.9]
# ->      16     1024       1.1 [0.94-1.1]        5.0 [4.6-5.0]      4.5 [4.0-5.4]
# ->      22     1024      0.94 [0.82-1.0]        4.8 [4.6-5.7]      5.0 [4.7-6.9]
# -> 2-22 threads, all rounds:
# ->   elements    1: ratio 0.81 [0.68-0.97], shared_mutex slower in 25 of 25, shared_mutex peak 12 Mop/s
# ->   elements    4: ratio 0.84 [0.62-0.96], shared_mutex slower in 25 of 25, shared_mutex peak 13 Mop/s
# ->   elements   16: ratio 0.90 [0.78-1.0], shared_mutex slower in 24 of 25, shared_mutex peak 12 Mop/s
# ->   elements   32: ratio 1.1 [0.77-1.2], shared_mutex slower in 9 of 25, shared_mutex peak 12 Mop/s
# ->   elements   64: ratio 1.6 [1.2-1.7], shared_mutex slower in 0 of 25, shared_mutex peak 13 Mop/s
# ->   elements 1024: ratio 4.9 [2.8-6.9], shared_mutex slower in 0 of 25, shared_mutex peak 8.4 Mop/s
cut -d' ' -f1-3 /proc/loadavg
# -> 8.19 5.32 4.20
# run 1, one thread pinned to a P-core (CPU 0) and to an E-core (CPU 12)
cat /sys/devices/cpu_core/cpus /sys/devices/cpu_atom/cpus
# -> 0-11
# -> 12-21
grep . /sys/devices/system/cpu/cpu{0,12,20}/cpufreq/cpuinfo_max_freq
# -> /sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq:4700000
# -> /sys/devices/system/cpu/cpu12/cpufreq/cpuinfo_max_freq:3800000
# -> /sys/devices/system/cpu/cpu20/cpufreq/cpuinfo_max_freq:2500000
cut -d' ' -f1-3 /proc/loadavg
# -> 2.93 4.14 3.93
taskset -c 0 /tmp/read_mostly_bench 0 1
# -> write every 0 operations (0 = reads only), 5 rounds, median [min-max] in Mop/s
# -> threads elements                mutex         shared_mutex              ratio                no lock
# ->       1        1           91 [90-93]           79 [78-79]   0.86 [0.85-0.87]       1400 [1400-1500]
# ->       1        4           91 [90-93]           79 [77-79]   0.86 [0.84-0.88]          960 [940-970]
# ->       1       16           85 [83-86]           78 [76-78]   0.91 [0.89-0.94]          220 [220-220]
# ->       1       32           73 [66-75]           70 [68-72]    0.96 [0.95-1.0]           100 [80-120]
# ->       1       64           40 [40-41]           38 [37-38]   0.94 [0.91-0.95]             54 [53-55]
# ->       1     1024        4.4 [4.4-4.4]        4.4 [4.2-4.4]    0.99 [0.96-1.0]          4.5 [4.5-4.5]
cut -d' ' -f1-3 /proc/loadavg
# -> 2.95 4.09 3.91
taskset -c 12 /tmp/read_mostly_bench 0 1
# -> write every 0 operations (0 = reads only), 5 rounds, median [min-max] in Mop/s
# -> threads elements                mutex         shared_mutex              ratio                no lock
# ->       1        1           54 [53-56]           73 [68-74]      1.3 [1.2-1.4]          750 [670-750]
# ->       1        4           55 [52-58]           69 [61-70]      1.2 [1.2-1.3]          310 [300-320]
# ->       1       16           62 [58-62]           63 [59-63]     1.0 [0.95-1.1]          180 [170-190]
# ->       1       32           52 [52-52]           56 [56-56]      1.1 [1.1-1.1]             96 [89-97]
# ->       1       64           37 [35-38]           35 [33-36]    0.95 [0.88-1.0]             47 [46-47]
# ->       1     1024        2.6 [2.6-2.6]        2.5 [2.5-2.6]    0.95 [0.93-1.0]          2.7 [2.3-2.7]
cut -d' ' -f1-3 /proc/loadavg
# -> 2.96 4.03 3.90
# run 2 of 5
cut -d' ' -f1-3 /proc/loadavg
# -> 2.61 4.24 4.02
cat /sys/devices/system/cpu/cpu*/cpufreq/{scaling_governor,energy_performance_preference} | sort | uniq -c
# ->      22 balance_performance
# ->      22 powersave
grep . /sys/devices/system/cpu/intel_pstate/no_turbo /sys/class/power_supply/AC/online
# -> /sys/devices/system/cpu/intel_pstate/no_turbo:0
# -> /sys/class/power_supply/AC/online:1
/tmp/read_mostly_bench 0 > ro2.txt
sed -n '/^2-22/,$p' ro2.txt
# -> 2-22 threads, all rounds:
# ->   elements    1: ratio 0.96 [0.76-1.2], shared_mutex slower in 14 of 25, shared_mutex peak 18 Mop/s
# ->   elements    4: ratio 0.98 [0.83-1.2], shared_mutex slower in 14 of 25, shared_mutex peak 17 Mop/s
# ->   elements   16: ratio 0.99 [0.80-1.3], shared_mutex slower in 14 of 25, shared_mutex peak 15 Mop/s
# ->   elements   32: ratio 1.2 [0.87-1.5], shared_mutex slower in 5 of 25, shared_mutex peak 17 Mop/s
# ->   elements   64: ratio 1.7 [1.0-2.0], shared_mutex slower in 0 of 25, shared_mutex peak 15 Mop/s
# ->   elements 1024: ratio 7.1 [2.6-12], shared_mutex slower in 0 of 25, shared_mutex peak 18 Mop/s
cut -d' ' -f1-3 /proc/loadavg
# -> 8.57 5.78 4.58
/tmp/read_mostly_bench > rw2.txt
sed -n '/^2-22/,$p' rw2.txt
# -> 2-22 threads, all rounds:
# ->   elements    1: ratio 0.92 [0.79-1.1], shared_mutex slower in 24 of 25, shared_mutex peak 12 Mop/s
# ->   elements    4: ratio 0.91 [0.78-1.1], shared_mutex slower in 23 of 25, shared_mutex peak 13 Mop/s
# ->   elements   16: ratio 0.98 [0.85-1.2], shared_mutex slower in 13 of 25, shared_mutex peak 13 Mop/s
# ->   elements   32: ratio 1.1 [0.97-1.3], shared_mutex slower in 5 of 25, shared_mutex peak 13 Mop/s
# ->   elements   64: ratio 1.7 [1.2-1.9], shared_mutex slower in 0 of 25, shared_mutex peak 15 Mop/s
# ->   elements 1024: ratio 4.9 [2.5-6.5], shared_mutex slower in 0 of 25, shared_mutex peak 8.3 Mop/s
cut -d' ' -f1-3 /proc/loadavg
# -> 8.74 6.31 4.83
# run 3 of 5
cut -d' ' -f1-3 /proc/loadavg
# -> 2.50 3.60 4.06
cat /sys/devices/system/cpu/cpu*/cpufreq/{scaling_governor,energy_performance_preference} | sort | uniq -c
# ->      22 balance_performance
# ->      22 powersave
grep . /sys/devices/system/cpu/intel_pstate/no_turbo /sys/class/power_supply/AC/online
# -> /sys/devices/system/cpu/intel_pstate/no_turbo:0
# -> /sys/class/power_supply/AC/online:1
/tmp/read_mostly_bench 0 > ro3.txt
sed -n '/^2-22/,$p' ro3.txt
# -> 2-22 threads, all rounds:
# ->   elements    1: ratio 0.94 [0.79-1.3], shared_mutex slower in 15 of 25, shared_mutex peak 17 Mop/s
# ->   elements    4: ratio 0.88 [0.73-1.5], shared_mutex slower in 17 of 25, shared_mutex peak 16 Mop/s
# ->   elements   16: ratio 1.0 [0.77-1.3], shared_mutex slower in 12 of 25, shared_mutex peak 15 Mop/s
# ->   elements   32: ratio 1.3 [0.93-1.5], shared_mutex slower in 2 of 25, shared_mutex peak 17 Mop/s
# ->   elements   64: ratio 1.7 [1.3-2.1], shared_mutex slower in 0 of 25, shared_mutex peak 17 Mop/s
# ->   elements 1024: ratio 6.5 [2.5-11], shared_mutex slower in 0 of 25, shared_mutex peak 14 Mop/s
cut -d' ' -f1-3 /proc/loadavg
# -> 8.33 5.22 4.60
/tmp/read_mostly_bench > rw3.txt
sed -n '/^2-22/,$p' rw3.txt
# -> 2-22 threads, all rounds:
# ->   elements    1: ratio 0.86 [0.71-1.1], shared_mutex slower in 23 of 25, shared_mutex peak 15 Mop/s
# ->   elements    4: ratio 0.86 [0.71-1.0], shared_mutex slower in 24 of 25, shared_mutex peak 12 Mop/s
# ->   elements   16: ratio 0.95 [0.81-1.1], shared_mutex slower in 17 of 25, shared_mutex peak 13 Mop/s
# ->   elements   32: ratio 1.1 [0.84-1.3], shared_mutex slower in 4 of 25, shared_mutex peak 12 Mop/s
# ->   elements   64: ratio 1.6 [1.3-1.9], shared_mutex slower in 0 of 25, shared_mutex peak 13 Mop/s
# ->   elements 1024: ratio 5.0 [2.6-6.5], shared_mutex slower in 0 of 25, shared_mutex peak 8.3 Mop/s
cut -d' ' -f1-3 /proc/loadavg
# -> 9.58 6.14 4.95
# run 4 of 5, on battery
cut -d' ' -f1-3 /proc/loadavg
# -> 2.86 2.79 3.17
cat /sys/devices/system/cpu/cpu*/cpufreq/{scaling_governor,energy_performance_preference} | sort | uniq -c
# ->      22 balance_performance
# ->      22 powersave
grep . /sys/devices/system/cpu/intel_pstate/no_turbo /sys/class/power_supply/AC/online
# -> /sys/devices/system/cpu/intel_pstate/no_turbo:0
# -> /sys/class/power_supply/AC/online:0
/tmp/read_mostly_bench 0 > ro4.txt
sed -n '/^2-22/,$p' ro4.txt
# -> 2-22 threads, all rounds:
# ->   elements    1: ratio 0.86 [0.77-1.0], shared_mutex slower in 24 of 25, shared_mutex peak 16 Mop/s
# ->   elements    4: ratio 0.86 [0.78-1.1], shared_mutex slower in 23 of 25, shared_mutex peak 17 Mop/s
# ->   elements   16: ratio 0.88 [0.75-1.1], shared_mutex slower in 20 of 25, shared_mutex peak 17 Mop/s
# ->   elements   32: ratio 1.0 [0.97-1.5], shared_mutex slower in 9 of 25, shared_mutex peak 17 Mop/s
# ->   elements   64: ratio 1.5 [1.2-2.2], shared_mutex slower in 0 of 25, shared_mutex peak 20 Mop/s
# ->   elements 1024: ratio 7.1 [2.6-11], shared_mutex slower in 0 of 25, shared_mutex peak 16 Mop/s
cut -d' ' -f1-3 /proc/loadavg
# -> 8.91 4.79 3.84
/tmp/read_mostly_bench > rw4.txt
sed -n '/^2-22/,$p' rw4.txt
# -> 2-22 threads, all rounds:
# ->   elements    1: ratio 0.83 [0.74-0.94], shared_mutex slower in 25 of 25, shared_mutex peak 14 Mop/s
# ->   elements    4: ratio 0.83 [0.75-1.0], shared_mutex slower in 24 of 25, shared_mutex peak 14 Mop/s
# ->   elements   16: ratio 0.90 [0.79-0.97], shared_mutex slower in 25 of 25, shared_mutex peak 13 Mop/s
# ->   elements   32: ratio 1.1 [0.92-1.2], shared_mutex slower in 6 of 25, shared_mutex peak 14 Mop/s
# ->   elements   64: ratio 1.5 [1.2-1.7], shared_mutex slower in 0 of 25, shared_mutex peak 15 Mop/s
# ->   elements 1024: ratio 4.7 [2.5-6.5], shared_mutex slower in 0 of 25, shared_mutex peak 9.0 Mop/s
cut -d' ' -f1-3 /proc/loadavg
# -> 9.73 5.67 4.20
# run 5 of 5
cut -d' ' -f1-3 /proc/loadavg
# -> 2.85 2.89 3.30
cat /sys/devices/system/cpu/cpu*/cpufreq/{scaling_governor,energy_performance_preference} | sort | uniq -c
# ->      22 balance_performance
# ->      22 powersave
grep . /sys/devices/system/cpu/intel_pstate/no_turbo /sys/class/power_supply/AC/online
# -> /sys/devices/system/cpu/intel_pstate/no_turbo:0
# -> /sys/class/power_supply/AC/online:1
/tmp/read_mostly_bench 0 > ro5.txt
sed -n '/^2-22/,$p' ro5.txt
# -> 2-22 threads, all rounds:
# ->   elements    1: ratio 1.0 [0.87-1.1], shared_mutex slower in 11 of 25, shared_mutex peak 17 Mop/s
# ->   elements    4: ratio 1.0 [0.85-1.2], shared_mutex slower in 10 of 25, shared_mutex peak 17 Mop/s
# ->   elements   16: ratio 1.1 [0.82-1.3], shared_mutex slower in 8 of 25, shared_mutex peak 16 Mop/s
# ->   elements   32: ratio 1.2 [0.99-1.3], shared_mutex slower in 2 of 25, shared_mutex peak 16 Mop/s
# ->   elements   64: ratio 1.6 [1.2-2.2], shared_mutex slower in 0 of 25, shared_mutex peak 20 Mop/s
# ->   elements 1024: ratio 6.9 [2.6-12], shared_mutex slower in 0 of 25, shared_mutex peak 19 Mop/s
cut -d' ' -f1-3 /proc/loadavg
# -> 8.64 4.67 3.89
/tmp/read_mostly_bench > rw5.txt
sed -n '/^2-22/,$p' rw5.txt
# -> 2-22 threads, all rounds:
# ->   elements    1: ratio 0.87 [0.68-0.98], shared_mutex slower in 25 of 25, shared_mutex peak 13 Mop/s
# ->   elements    4: ratio 0.88 [0.73-0.99], shared_mutex slower in 25 of 25, shared_mutex peak 13 Mop/s
# ->   elements   16: ratio 0.96 [0.83-1.1], shared_mutex slower in 19 of 25, shared_mutex peak 13 Mop/s
# ->   elements   32: ratio 1.1 [0.87-1.3], shared_mutex slower in 2 of 25, shared_mutex peak 13 Mop/s
# ->   elements   64: ratio 1.6 [1.3-2.0], shared_mutex slower in 0 of 25, shared_mutex peak 14 Mop/s
# ->   elements 1024: ratio 4.8 [2.4-6.1], shared_mutex slower in 0 of 25, shared_mutex peak 8.5 Mop/s
cut -d' ' -f1-3 /proc/loadavg
# -> 8.84 5.32 4.15
```

</details>

Cột `no lock` với 1 thread cho biết vùng đọc dài bao nhiêu: một lần đọc tốn 1000 chia cho số triệu thao tác mỗi giây, tính bằng ns. Bảng dưới đây tính độ dài đó theo median của lần chạy đầu. Hai cột "chậm hơn" là số phép đo `std::shared_mutex` chậm hơn, trên 25, ở từng lần chạy theo thứ tự. Hai cột `ratio` là khoảng median của `ratio` qua năm lần chạy:

<div align="center">

| Phần tử | `no lock`, 1 thread (Mop/s) | Một lần đọc | Chỉ đọc: chậm hơn | Chỉ đọc: `ratio` | Có ghi: chậm hơn | Có ghi: `ratio` |
|---:|---:|---:|:---|:---|:---|:---|
| 1 | 980 [880-1300] | $1000 / 980 = 1.0$ ns | 8, 14, 15, 24, 11 | 0.86-1.0 | 25, 24, 23, 25, 25 | 0.81-0.92 |
| 4 | 670 [570-770] | $1000 / 670 = 1.5$ ns | 11, 14, 17, 23, 10 | 0.86-1.0 | 25, 23, 24, 24, 25 | 0.83-0.91 |
| 16 | 170 [160-200] | $1000 / 170 = 5.9$ ns | 6, 14, 12, 20, 8 | 0.88-1.1 | 24, 13, 17, 25, 19 | 0.90-0.98 |
| 32 | 65 [54-85] | $1000 / 65 = 15$ ns | 3, 5, 2, 9, 2 | 1.0-1.3 | 9, 5, 4, 6, 2 | 1.1 |
| 64 | 39 [37-47] | $1000 / 39 = 26$ ns | 0, 0, 0, 0, 0 | 1.5-1.7 | 0, 0, 0, 0, 0 | 1.5-1.7 |
| 1024 | 3.2 [3.2-3.9] | $1000 / 3.2 = 310$ ns | 0, 0, 0, 0, 0 | 6.5-7.1 | 0, 0, 0, 0, 0 | 4.7-5.0 |

</div>

- **Vùng đọc 1.0-5.9 ns (1, 4 và 16 phần tử), chỉ đọc: không kiểu nào nhanh hơn ổn định.** Số phép đo `std::shared_mutex` chậm hơn đổi từ 6 tới 24 trên 25 giữa các lần chạy. Median của `ratio` là 0.86-1.1. Các số cao nhất, 24, 23 và 20, đến từ lần chạy thứ tư, lần duy nhất chạy pin. Bốn lần cắm điện cho 6-17. Một lần chạy pin chưa đủ để nói nguồn điện là nguyên nhân. Hai kiểu trả cùng một giá trên đường đọc. Mỗi lần đọc, cả hai làm hai lệnh có `lock` trên một cache line dùng chung (đoạn 1 thread ở cuối mục), nên phần khóa và unlock của mọi reader chạy lần lượt ở cả hai kiểu. Chỗ khác nhau là vùng đọc, mà vùng đọc vài ns ngắn hơn nhiều so với giá chuyển cache line giữa hai CPU, 17-98 ns trên máy đo (mục 5.2 của [mesi.md](../../../../memory/cache/coherence/mesi/mesi.md)). Vì vậy đọc song song gần như không bù được gì. Vùng đọc càng dài thì phần đọc song song bù được càng nhiều, như các hàng dưới của bảng.
- **Có ghi, 1 và 4 phần tử: `std::shared_mutex` chậm hơn ở 23-25 trên 25 phép đo mỗi lần chạy.** Median của `ratio` là 0.81-0.92, dù min-max có lần chạm 1.1. Ở 16 phần tử, số đó đổi từ 13 tới 25 giữa các lần chạy. Phần `[sleeps]` của lab dưới đây cho thấy mỗi lần ghi bắt reader của `std::shared_mutex` ngủ, còn với `std::mutex` thì lần ghi không khác lần đọc.
- **Vùng đọc khoảng 15 ns (32 phần tử): `std::shared_mutex` chậm hơn ở 2-9 trên 25 phép đo mỗi lần chạy.** Ở các phép đo còn lại nó nhanh hơn. Từ khoảng 26 ns (64 phần tử), nó nhanh hơn ở mọi phép đo của cả năm lần chạy.
- **Vùng đọc khoảng 310 ns (1024 phần tử): nhiều thread qua `std::mutex` cho tổng thông lượng thấp hơn một thread.** Ở lần chạy đầu, khi chỉ đọc, `std::mutex` với 2-22 thread chỉ đạt 1.0-1.9 triệu thao tác mỗi giây (median). Một thread chạy một mình đạt 3.2 triệu. Ở 2 thread, `std::shared_mutex` chỉ nhanh hơn 2.9-3.1 lần (median, hai chế độ), từ 4 thread là 4.5-10 lần. Gộp 2-22 thread, median của `ratio` là 6.5-7.1 khi chỉ đọc và 4.7-5.0 khi có ghi, qua năm lần chạy.

Chương trình dưới đây tách hai nguyên nhân: thread ngủ trong futex (phần `[sleeps]`), và mọi reader ghi vào cùng một cache line (phần `[ceiling]`). Phần `[sleeps]` đếm số lần thread tự nhường CPU (voluntary context switch) trên mỗi 1000 thao tác, đọc từ `getrusage()`, ở cả sáu độ dài và cả hai chế độ của lab đầu mục. Thread chỉ tự nhường CPU khi phải ngủ trong futex. Phần `[ceiling]` đặt `std::shared_mutex` cạnh ba chương trình chỉ gồm đúng các thao tác atomic mà glibc làm trên 56 byte của rwlock cho một lần khóa đọc và unlock, ở 1 phần tử và chế độ chỉ đọc:

- **`word`**: `fetch_add` cộng 8, rồi vòng CAS trừ 8, trên một word nằm riêng một cache line (mục 5.3).
- **`word + loads`**: như trên, cộng thêm các lần đọc mà glibc làm trước hai lệnh đó: `__cur_writer` và `__flags` trước `fetch_add`, `__cur_writer` và `__shared` trước CAS. Các field này nằm đúng offset như trong `pthread_rwlock_t`, cùng cache line với word.
- **`loads elsewhere`**: cùng các lần đọc như `word + loads`, nhưng từ một cache line khác.

<details>
<summary>Code</summary>

```cpp
// Where the read loop of section 7 loses its time. Every thread loops for
// 150 ms, 5 rounds, cells are "median [min-max]".
// [sleeps] every section length of section 7, reads only and 1 write every
//   1000 operations (as in section 7): voluntary context switches per 1000
//   operations, writes included (getrusage RUSAGE_THREAD), i.e. how often a
//   thread slept in futex_wait, for std::mutex and for std::shared_mutex.
// [ceiling] 1 element, reads only: std::shared_mutex next to programs that
//   make only the atomic operations glibc makes on its 56 bytes for one read
//   lock and unlock, in Mop/s:
//   word:            fetch_add(8) on a word, then a CAS loop that takes 8
//                    off again, on a cache line of its own;
//   word + loads:    the same, plus the loads glibc makes before them
//                    (__cur_writer and __flags before the fetch_add,
//                    __cur_writer and __shared before the CAS), at their
//                    pthread_rwlock_t offsets on the same cache line;
//   loads elsewhere: the same loads, before, from another cache line.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread contention.cpp -o /tmp/contention && /tmp/contention

#include <sys/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

using clock_type = std::chrono::steady_clock;

constexpr auto run_time = std::chrono::milliseconds(150);
constexpr int rounds = 5;
constexpr int table_size = 4096;
constexpr int thread_counts[] = {1, 2, 4, 8, 16, 22};
constexpr int section_lengths[] = {1, 4, 16, 32, 64, 1024};
constexpr long write_modes[] = {0, 1000};

alignas(64) static std::uint64_t table[table_size];

// One cache line laid out like the first 52 bytes of pthread_rwlock_t.
struct alignas(64) line_type {
    std::atomic<unsigned> readers{0};
    unsigned pad0[5]{};
    std::atomic<int> cur_writer{0};
    std::atomic<int> shared{0};
    unsigned pad1[4]{};
    std::atomic<unsigned> flags{0};
};
static_assert(offsetof(line_type, cur_writer) == 24 && offsetof(line_type, shared) == 28 &&
              offsetof(line_type, flags) == 48 && sizeof(line_type) == 64, "layout");

static void take_8(std::atomic<unsigned>& word) {
    unsigned r = word.load(std::memory_order_relaxed);
    while (!word.compare_exchange_weak(r, r - 8, std::memory_order_release, std::memory_order_relaxed)) {
    }
}

// The programs of [ceiling] only read.
struct read_only {
    void write(long) {}
};

struct mutex_policy {
    std::mutex m;
    void lock(unsigned long&) { m.lock(); }
    void unlock(unsigned long&) { m.unlock(); }
    void write(long done) {
        std::lock_guard<std::mutex> lock(m);
        ++table[done % table_size];
    }
};

struct shared_policy {
    std::shared_mutex m;
    void lock(unsigned long&) { m.lock_shared(); }
    void unlock(unsigned long&) { m.unlock_shared(); }
    void write(long done) {
        std::lock_guard<std::shared_mutex> lock(m);
        ++table[done % table_size];
    }
};

struct word_policy : read_only {
    line_type a;
    void lock(unsigned long&) { a.readers.fetch_add(8, std::memory_order_acquire); }
    void unlock(unsigned long&) { take_8(a.readers); }
};

struct near_policy : read_only {
    line_type a;
    void lock(unsigned long& acc) {
        acc += a.cur_writer.load(std::memory_order_relaxed) + a.flags.load(std::memory_order_relaxed);
        a.readers.fetch_add(8, std::memory_order_acquire);
    }
    void unlock(unsigned long& acc) {
        acc += a.cur_writer.load(std::memory_order_relaxed) + a.shared.load(std::memory_order_relaxed);
        take_8(a.readers);
    }
};

struct far_policy : read_only {
    line_type a;
    line_type b;
    void lock(unsigned long& acc) {
        acc += b.cur_writer.load(std::memory_order_relaxed) + b.flags.load(std::memory_order_relaxed);
        a.readers.fetch_add(8, std::memory_order_acquire);
    }
    void unlock(unsigned long& acc) {
        acc += b.cur_writer.load(std::memory_order_relaxed) + b.shared.load(std::memory_order_relaxed);
        take_8(a.readers);
    }
};

struct alignas(64) control {
    std::atomic<bool> go{false};
    std::atomic<bool> stop{false};
};

struct result {
    double mops;
    double sleeps_per_1000;
};

template <typename policy>
static result measure(int thread_count, int section_length, long write_every) {
    policy p;
    control ctl;
    std::vector<long> ops(thread_count, 0);
    std::vector<long> sleeps(thread_count, 0);
    std::atomic<unsigned long> sink{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < thread_count; ++t) {
        threads.emplace_back([&, t] {
            while (!ctl.go.load(std::memory_order_acquire)) {
            }
            rusage before;
            getrusage(RUSAGE_THREAD, &before);
            long done = 0;
            unsigned long acc = 0;
            while (!ctl.stop.load(std::memory_order_relaxed)) {
                if (write_every > 0 && done % write_every == write_every - 1) {
                    p.write(done);
                } else {
                    p.lock(acc);
                    for (int k = 0; k < section_length; ++k) {
                        acc += table[k];
                    }
                    p.unlock(acc);
                }
                ++done;
            }
            rusage after;
            getrusage(RUSAGE_THREAD, &after);
            ops[t] = done;
            sleeps[t] = after.ru_nvcsw - before.ru_nvcsw;
            sink += acc;
        });
    }
    const auto start = clock_type::now();
    ctl.go.store(true, std::memory_order_release);
    std::this_thread::sleep_for(run_time);
    ctl.stop = true;
    for (std::thread& th : threads) {
        th.join();
    }
    const double seconds = std::chrono::duration<double>(clock_type::now() - start).count();
    long total = 0;
    long total_sleeps = 0;
    for (int t = 0; t < thread_count; ++t) {
        total += ops[t];
        total_sleeps += sleeps[t];
    }
    return {total / seconds / 1e6, 1000.0 * total_sleeps / total};
}

// Two significant digits: 11296 -> "11000", 61.57 -> "62", 8.064 -> "8.1", 0.964 -> "0.96".
static std::string sig2(double v) {
    char text[32];
    if (v <= 0) {
        return "0";
    }
    int digits = static_cast<int>(std::floor(std::log10(v)));
    double mantissa = std::round(v / std::pow(10.0, digits - 1));
    if (mantissa >= 100) {  // 99.6 rounds up to 100: one more digit before the point
        mantissa /= 10;
        ++digits;
    }
    std::snprintf(text, sizeof text, "%.*f", std::max(0, 1 - digits), mantissa * std::pow(10.0, digits - 1));
    return text;
}

// "median [min-max]" of the values.
static std::string summary(std::vector<double> v, std::string (*format)(double)) {
    std::sort(v.begin(), v.end());
    return format(v[v.size() / 2]) + " [" + format(v.front()) + "-" + format(v.back()) + "]";
}

int main() {
    for (int k = 0; k < table_size; ++k) {
        table[k] = k;  // written at run time, so the compiler cannot drop the reads
    }
    const int counts = std::size(thread_counts);
    const int lengths = std::size(section_lengths);
    const int modes = std::size(write_modes);
    // [mode][length][count] -> one value per round
    using cell = std::vector<std::vector<std::vector<double>>>;
    std::vector<cell> m_sleeps(modes, cell(lengths, std::vector<std::vector<double>>(counts)));
    std::vector<cell> s_sleeps = m_sleeps;
    std::vector<std::vector<double>> s_mops(counts), w_mops(counts), near_mops(counts), far_mops(counts);
    for (int round = 0; round < rounds; ++round) {
        for (int c = 0; c < counts; ++c) {
            const int n = thread_counts[c];
            for (int w = 0; w < modes; ++w) {
                for (int l = 0; l < lengths; ++l) {
                    const int len = section_lengths[l];
                    m_sleeps[w][l][c].push_back(measure<mutex_policy>(n, len, write_modes[w]).sleeps_per_1000);
                    s_sleeps[w][l][c].push_back(measure<shared_policy>(n, len, write_modes[w]).sleeps_per_1000);
                }
            }
            s_mops[c].push_back(measure<shared_policy>(n, 1, 0).mops);
            w_mops[c].push_back(measure<word_policy>(n, 1, 0).mops);
            near_mops[c].push_back(measure<near_policy>(n, 1, 0).mops);
            far_mops[c].push_back(measure<far_policy>(n, 1, 0).mops);
        }
    }
    for (int w = 0; w < modes; ++w) {
        char mode[64] = "reads only";
        if (write_modes[w] > 0) {
            std::snprintf(mode, sizeof mode, "1 write every %ld operations", write_modes[w]);
        }
        for (int lock = 0; lock < 2; ++lock) {
            std::printf("[sleeps: %s sleeps per 1000 operations, %s, columns = elements, %d rounds, "
                        "median [min-max]]\n",
                    lock == 0 ? "std::mutex" : "std::shared_mutex", mode, rounds);
            std::printf("%7s", "threads");
            for (int l = 0; l < lengths; ++l) {
                std::printf(" %17d", section_lengths[l]);
            }
            std::printf("\n");
            for (int c = 0; c < counts; ++c) {
                std::printf("%7d", thread_counts[c]);
                for (int l = 0; l < lengths; ++l) {
                    const cell& sleeps = (lock == 0 ? m_sleeps : s_sleeps)[w];
                    std::printf(" %17s", summary(sleeps[l][c], sig2).c_str());
                }
                std::printf("\n");
            }
        }
    }
    std::printf("[ceiling: 1 element, %d rounds, median [min-max] in Mop/s]\n", rounds);
    std::printf("%7s %14s %14s %14s %15s\n", "threads", "shared_mutex", "word", "word + loads", "loads elsewhere");
    for (int c = 0; c < counts; ++c) {
        std::printf("%7d %14s %14s %14s %15s\n", thread_counts[c], summary(s_mops[c], sig2).c_str(),
                summary(w_mops[c], sig2).c_str(), summary(near_mops[c], sig2).c_str(),
                summary(far_mops[c], sig2).c_str());
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread contention.cpp -o /tmp/contention
cut -d' ' -f1-3 /proc/loadavg
# -> 2.81 4.15 3.74
cat /sys/devices/system/cpu/cpu*/cpufreq/{scaling_governor,energy_performance_preference} | sort | uniq -c
# ->      22 balance_performance
# ->      22 powersave
grep . /sys/devices/system/cpu/intel_pstate/no_turbo /sys/class/power_supply/AC/online
# -> /sys/devices/system/cpu/intel_pstate/no_turbo:0
# -> /sys/class/power_supply/AC/online:1
/tmp/contention
# -> [sleeps: std::mutex sleeps per 1000 operations, reads only, columns = elements, 5 rounds, median [min-max]]
# -> threads                 1                 4                16                32                64              1024
# ->       1           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]
# ->       2  0.67 [0.39-0.98]  0.38 [0.043-1.3]  0.18 [0.053-1.0]  0.45 [0.062-1.7] 0.64 [0.095-0.87]     160 [160-210]
# ->       4        31 [22-33]        30 [21-34]        37 [26-40]        39 [30-41]        57 [41-61]     530 [520-560]
# ->       8        54 [43-58]        55 [47-62]        62 [53-66]        71 [60-81]       98 [73-110]     820 [820-860]
# ->      16        50 [45-63]        57 [54-62]        55 [47-69]        86 [75-88]      100 [77-120]     900 [880-900]
# ->      22        49 [41-52]        49 [43-60]        54 [46-55]        69 [60-75]        96 [83-98]     810 [790-880]
# -> [sleeps: std::shared_mutex sleeps per 1000 operations, reads only, columns = elements, 5 rounds, median [min-max]]
# -> threads                 1                 4                16                32                64              1024
# ->       1           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]
# ->       2           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]
# ->       4           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]
# ->       8           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]      0 [0-0.0041]           0 [0-0]
# ->      16           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]
# ->      22           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]
# -> [sleeps: std::mutex sleeps per 1000 operations, 1 write every 1000 operations, columns = elements, 5 rounds, median [min-max]]
# -> threads                 1                 4                16                32                64              1024
# ->       1           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]
# ->       2 0.42 [0.044-0.79]  0.19 [0.14-0.78]  0.37 [0.24-0.80]  0.55 [0.058-1.5]  0.18 [0.11-0.55]     170 [160-180]
# ->       4        26 [20-30]        29 [23-31]        31 [24-37]        36 [34-42]        51 [43-62]     530 [510-550]
# ->       8        51 [40-54]        52 [43-58]        60 [46-65]        71 [63-77]      110 [80-110]     820 [810-830]
# ->      16        52 [47-64]        56 [53-65]        64 [55-72]        76 [73-83]     110 [100-120]     890 [880-910]
# ->      22        50 [42-51]        50 [47-54]        60 [54-62]        69 [60-76]       99 [85-110]     840 [810-890]
# -> [sleeps: std::shared_mutex sleeps per 1000 operations, 1 write every 1000 operations, columns = elements, 5 rounds, median [min-max]]
# -> threads                 1                 4                16                32                64              1024
# ->       1           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]           0 [0-0]
# ->       2 0.052 [0.044-0.069] 0.047 [0.039-0.060] 0.045 [0.030-0.053] 0.044 [0.026-0.073] 0.041 [0.026-0.045]     1.2 [1.2-1.3]
# ->       4     3.6 [3.5-3.6]     3.5 [3.4-3.6]     3.6 [3.5-3.6]     3.5 [3.4-3.5]     3.2 [2.9-3.6]     3.9 [3.9-4.0]
# ->       8     7.4 [7.3-7.5]     7.4 [7.3-7.6]     7.4 [7.2-7.5]     7.4 [7.3-7.5]     7.5 [7.2-7.7]     4.8 [4.6-5.0]
# ->      16     7.4 [7.3-7.5]     7.3 [7.2-7.4]     7.4 [7.3-7.4]     7.4 [7.3-7.5]     7.6 [7.4-7.7]     4.4 [4.3-4.6]
# ->      22     7.3 [7.3-7.4]     7.2 [7.1-7.3]     7.4 [7.2-7.5]     7.4 [7.3-7.5]     7.5 [7.4-7.6]     4.3 [4.2-4.4]
# -> [ceiling: 1 element, 5 rounds, median [min-max] in Mop/s]
# -> threads   shared_mutex           word   word + loads loads elsewhere
# ->       1     63 [61-78]     81 [80-84]     80 [65-89]      80 [77-94]
# ->       2     14 [13-17]     21 [20-22]     15 [14-16]      21 [18-23]
# ->       4     11 [10-14]     19 [16-21]    12 [9.7-14]      20 [15-21]
# ->       8    11 [9.4-12]     18 [15-21]    11 [9.4-12]      17 [15-21]
# ->      16   9.7 [9.3-11]     19 [16-20]     11 [11-12]      17 [14-18]
# ->      22   9.3 [8.7-10]     18 [18-19]     11 [11-12]      14 [14-16]
cut -d' ' -f1-3 /proc/loadavg
# -> 8.36 5.74 4.37
```

</details>

- **`std::mutex` chỉ ngủ nhiều khi vùng đọc dài.** Ở 1024 phần tử, từ 8 thread trở lên, cứ 1000 thao tác có 810-900 lần thread ngủ trong futex rồi được đánh thức (median, cả hai chế độ). Các bước của một lần như vậy ở mục 3.5 của [mutex.md](../../mutex.md). Ở 1-64 phần tử thì chỉ có 0-110 lần mỗi 1000 thao tác. Khi chỉ đọc, reader của `std::shared_mutex` không ngủ lần nào ở mọi độ dài (bảng toàn 0). Không ai bật WL, nên `lock_shared()` luôn xong ở bước 4 của khóa đọc (mục 5.3).
- **Khi có ghi, reader của `std::shared_mutex` ngủ ở mỗi lần ghi.** Ở 1-64 phần tử, bảng `std::shared_mutex` có ghi là khoảng 0.05 lần mỗi 1000 thao tác ở 2 thread, 3.2-3.6 ở 4 thread, và 7.2-7.6 từ 8 thread. Cứ 1000 thao tác có một lần ghi, nên các số đó cũng là số lần ngủ trên mỗi lần ghi. Mỗi lần ghi bắt rwlock đổi sang giai đoạn ghi rồi đổi về, và reader đến trong giai đoạn ghi phải ngủ ở #8 (bước 6 của khóa đọc). Lab không cho biết vì sao số lần ngủ dừng ở khoảng 7.4 từ 8 thread. Với `std::mutex`, lần ghi đi đúng đường của lần đọc, và ở 1, 4, 16 phần tử, min-max của hai chế độ chồng nhau ở mọi mức thread.
- **Số lần ngủ không giải thích hết vì sao `std::shared_mutex` chậm hơn khi có ghi.** `std::mutex` ngủ khoảng 50 lần mỗi 1000 thao tác từ 8 thread, nhiều hơn, mà vẫn nhanh hơn. Khác nhau ở chỗ thread ngủ trong `std::mutex` không chặn thread khác lấy khóa, còn trong giai đoạn ghi của `std::shared_mutex` thì không reader nào vào được. Lab không đo giai đoạn ghi kéo dài bao lâu, nên chưa tách được phần chậm hơn nào đến từ đó.
- **`std::shared_mutex` có trần vì mọi reader ghi vào một cache line.** Từ 2 thread, bản `word`, chỉ gồm hai lệnh atomic, đạt 18-21 triệu thao tác mỗi giây (median). Thêm các lần đọc trên cùng cache line như glibc (`word + loads`) kéo xuống 11-15 triệu, gần `std::shared_mutex` (9.3-14 triệu). Cùng các lần đọc đó ở cache line khác (`loads elsewhere`) thì đạt 17-21 triệu từ 2 tới 16 thread, gần `word`, và 14 triệu ở 22 thread. Vậy phần lớn khoảng chênh giữa `word` và `std::shared_mutex` đến từ các lần đọc nằm cùng cache line với `__readers`. Lab chỉ đo thông lượng, không đếm số lần chuyển cache line, nên không tách được giá của từng lần đọc.
- **Từ 2 thread, cả `word` cũng chỉ đạt khoảng một phần tư mức 1 thread.** Một thread chạy `word` đạt 81 triệu thao tác mỗi giây. Từ 2 thread, nó chỉ còn 18-21 triệu, vì mỗi thao tác phải kéo cache line từ core khác về. Giá mỗi lần chuyển line giữa hai CPU trên máy đo là 17-98 ns tùy cặp CPU, và đo không ghim thread thì kết quả tùy chỗ scheduler đặt thread (mục 5.2 của [mesi.md](../../../../memory/cache/coherence/mesi/mesi.md)). Lab ở đây không ghim thread, nên không tách được phần nào đến từ cặp CPU nào.

Ở cả năm lần chạy, từ 2 thread trở lên, `std::shared_mutex` không vượt 20 triệu thao tác mỗi giây ở bất kỳ độ dài vùng đọc nào (`shared_mutex peak` ở các dòng tổng hợp).

> Lấy khóa đọc là một lần ghi vào bộ nhớ dùng chung. Với vùng đọc khoảng 1 ns, 22 reader cộng lại đọc được ít hơn một reader chạy một mình: ở lần chạy đầu là 10 so với 59 triệu lần mỗi giây (median), vì mọi reader cùng ghi vào `__readers`.

Header của `folly::SharedMutex` ghi đúng nhận xét này: rwlock *"often provide no improvement over a mutex"* vì giao thức coherence của cache ([`folly/SharedMutex.h`, dòng 153-163](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/SharedMutex.h#L153-L163)). Cách của Folly là cho reader ghi lần khóa đọc vào một cache line riêng của core đang chạy, thay vì vào word của lock, nên hai reader trên hai core không ghi chung cache line nào ([dòng 165-184](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/SharedMutex.h#L165-L184)).

Với 1 thread thì không có gì chạy song song, nên `ratio` chỉ so chi phí cố định của một lần khóa và unlock. Mỗi kiểu làm hai lệnh có `lock` trên một cache line không ai tranh chấp. `std::mutex` là `lock cmpxchg` rồi `xchg` (mục 3.3 của [mutex.md](../../mutex.md)). `std::shared_mutex` là `fetch_add` rồi CAS (mục 5.3), tức `lock xadd` (mục 3.2 của [atomic.md](../../../atomic/atomic.md)) và `lock cmpxchg` (mục 2 của [cas.md](../../../atomic/cas/cas.md)). Ở lần chạy đầu, `ratio` với 1 thread có median 0.89-1.1 qua sáu độ dài và hai chế độ, min-max từ 0.77 tới 1.2. Hai lệnh `taskset` trong khối Output đầu mục chạy lại phần 1 thread, chỉ đọc, ghim vào một CPU. Trên P-core (CPU 0), `std::mutex` đạt 91 triệu thao tác mỗi giây ở 1 phần tử, tức khoảng 11 ns một lần khóa, đọc và unlock. Con số này gần giá của một cặp lock và unlock không tranh chấp ở mục 3.4 của [mutex.md](../../mutex.md). `std::shared_mutex` đạt 79 triệu, nên `ratio` là 0.86 ở 1 và 4 phần tử. Trên E-core (CPU 12), thứ hạng đảo: `std::mutex` chỉ đạt 54-55 triệu, và `ratio` là 1.3 và 1.2. Khi ghim, min-max của `ratio` ở 1 và 4 phần tử hẹp (0.84-0.88 trên P-core, 1.2-1.4 trên E-core). Vì vậy dao động khi không ghim nhiều khả năng đến từ chỗ scheduler đặt thread, nhưng lab không ghi thread chạy trên CPU nào. Lab cũng không giải thích vì sao trên E-core `std::mutex` chậm hơn.

## 8. Phạm vi áp dụng

<div align="center">

| Tình huống | Nên dùng | Vì sao |
|:---|:---|:---|
| Vùng đọc vài ns, như đọc một biến hay một con trỏ | `std::mutex`, hoặc `std::atomic` nếu chỉ là một biến | `std::shared_mutex` không nhanh hơn khi chỉ đọc, chậm hơn khi có ghi và vùng đọc 1-1.5 ns (mục 7) |
| Đọc nhiều ghi ít, vùng đọc từ khoảng 26 ns, từ 2 thread đọc cùng lúc | `std::shared_mutex` | Nhanh hơn ở mọi phép đo của năm lần chạy. Ở khoảng 310 ns, median gấp 6.5-7.1 lần khi chỉ đọc (mục 7) |
| Writer phải vào được cả khi các vùng đọc gối đầu nhau không dứt | Cửa quay trước `std::shared_mutex`, hoặc `pthread_rwlock_t` kind 2 nếu writer không nối nhau liên tục | `std::shared_mutex` trên glibc ưu tiên reader (mục 6.1). Kind 2 bỏ đói reader khi writer nối nhau (mục 6.2) |
| Kiểm rồi sửa trong cùng một bước | `std::unique_lock` ngay từ đầu, hoặc unlock khóa đọc, xin khóa ghi, rồi kiểm lại | Không có nâng cấp khóa (mục 4.1) |
| Hàm khóa đọc gọi hàm khác cũng khóa đọc | Khóa một lần ở ngoài, hàm bên trong dựa vào khóa đó | Khóa đọc lồng nhau là undefined behavior, deadlock khi ưu tiên writer (mục 4.2) |
| Cần thông lượng đọc tăng theo số thread | Kỹ thuật mà reader không ghi gì vào bộ nhớ chung, như seqlock hay RCU | Mọi `lock_shared()` ghi vào `__readers` (mục 7) |
| Rwlock dùng chung giữa các process | `pthread_rwlock_t` với `PTHREAD_PROCESS_SHARED` | `std::shared_mutex` không đặt được thuộc tính này (mục 9) |

</div>

Lab đo sáu độ dài vùng đọc trên một máy. Code thật có vùng đọc khoảng 6-26 ns, nơi thứ hạng của hai kiểu đổi theo lần chạy và theo tỉ lệ ghi, thì nên tự đo.

Hai kỹ thuật ở hàng thứ sáu, tóm tắt:

- **Seqlock**: writer tăng một bộ đếm trước và sau khi ghi. Reader đọc bộ đếm trước và sau khi đọc dữ liệu, thấy số lẻ hay hai lần khác nhau thì đọc lại.
- **RCU** (read-copy-update): writer dựng bản mới rồi đổi một con trỏ. Reader chỉ đọc con trỏ đó, và bản cũ được giải phóng khi mọi reader cũ đã xong. Mẫu công bố con trỏ của RCU có ở mục 5 của [consume.md](../../../memory-order/types/consume/consume.md).

Hai kỹ thuật này sẽ có note riêng ở `multithread/seqlock/` và `multithread/rcu/`.

## 9. Quan hệ với các loại khác

Bảng tổng của mọi loại nằm ở mục 7 của [mutex.md](../../mutex.md). Riêng với mutex đọc-ghi:

<div align="center">

| Loại | Quan hệ với mutex đọc-ghi |
|:---|:---|
| [Thường](../../mutex.md) | `std::mutex` chỉ có khóa ghi, 40 byte so với 56 byte (mục 3 của mutex.md). Ngang `std::shared_mutex` khi chỉ đọc với vùng đọc vài ns, nhanh hơn khi có ghi và vùng đọc 1-1.5 ns (mục 7) |
| [Kiểm lỗi](../errorcheck_mutex/errorcheck_mutex.md) | Rwlock của glibc tự kiểm một phần: writer xin lại thì `EDEADLK`, reader xin ghi thì treo (mục 4.1) |
| [Đệ quy](../recursive_mutex/recursive_mutex.md) | Khóa ghi không lồng được (`EDEADLK`). Khóa đọc lồng nhau POSIX cho phép, C++ coi là undefined behavior (mục 4.2) |
| [Có hẹn giờ](../timed_mutex/timed_mutex.md) | `std::shared_timed_mutex` là bản có hẹn giờ của `std::shared_mutex`, cùng một `pthread_rwlock_t` (mục 5.1, mục 5.6) |
| [Bền vững](../robust/robust.md) | Không có rwlock robust. Thread chết khi giữ khóa đọc thì R không bao giờ về 0, writer chờ mãi (mục 5.7) |
| [Dùng chung giữa process](../process_shared_mutex/process_shared_mutex.md) | Rwlock đặt trong shared memory và khởi tạo với thuộc tính `PTHREAD_PROCESS_SHARED` (`pthread_rwlockattr_setpshared()`) thì dùng chung được giữa các process. `std::shared_mutex` không đặt được thuộc tính này |
| [Giao thức ưu tiên](../priority/priority.md) | Không có priority inheritance cho rwlock: `pthread_rwlockattr_t` không có thuộc tính protocol (mục 3.2) |
| [Thích nghi](../adaptive/adaptive.md) | Rwlock của glibc 2.35 không spin trước khi ngủ (mục 5.3) |
| [Spinlock](../spinlock/spinlock.md) | `pthread_spinlock_t` chỉ có một chế độ. pthread không có spinlock đọc-ghi |

</div>

## 10. Đối chiếu trên Windows

Trên Windows, `std::shared_mutex` của MSVC là một SRWLOCK, có kích thước bằng một con trỏ ([`stl/inc/shared_mutex`, dòng 27-64](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/shared_mutex#L27-L64), [`stl/src/sharedmutex.cpp`, dòng 12-37](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/sharedmutex.cpp#L12-L37)). [Tài liệu SRWLOCK của Microsoft](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks) ghi ba điều cần biết khi đem code từ glibc sang. Hai điều đầu khác kind mặc định của glibc, điều thứ ba giống glibc:

- *"SRW locks are neither fair nor FIFO"*: không có chính sách ưu tiên nào được hứa, trong khi kind mặc định của glibc hứa ưu tiên reader.
- Khóa đọc lồng nhau có thể deadlock khi có thread xin khóa ghi, như kind 2 (mục 4.2).
- Thread đang giữ khóa đọc không nâng cấp lên khóa ghi được, như glibc (mục 4.1).

Các hành vi trên lấy từ tài liệu của Microsoft, chưa được đo trong note này. Cơ chế bên trong SRWLOCK sẽ viết ở note riêng, `multithread/mutex/types/shared_mutex/srwlock/`.

## 11. Ứng dụng trên Linux (MDD)

### 11.1. Vòng đời database của báo cáo

**Bài toán.** Trang báo cáo scan của MDD đọc database SQLite của một báo cáo. File database nằm trong một squashfs được mount, và object `ReportModel` giữ kết nối `_db` tới file database đó. Nhiều thread cùng chạy phân trang và query, mỗi thread cầm một `SQLite::Statement` trỏ vào `_db`. Phía writer, `SelectReport(force=true)` xóa `_db`, unmount, mount báo cáo mới rồi mở lại database ([`ReportInstance.cpp`, dòng 105-177](code/mdd/ReportInstance.cpp#L105-L177)), còn `Unmount()` xóa `_db` rồi unmount ([dòng 182-200](code/mdd/ReportInstance.cpp#L182-L200)). Thứ cần bảo vệ không phải một giá trị mà là vòng đời (lifetime) của một object. Reader cần `_db` còn sống suốt lúc dùng, writer cần không còn ai dùng khi xóa.

**Cách làm.** `_m_selected` là một `std::shared_mutex` ([`ReportInstance.h`, dòng 34-42](code/mdd/ReportInstance.h#L34-L42)):

- **Writer giữ khóa ghi từ lúc xóa `_db` tới lúc mở xong database mới.** `SelectReport()` và `Unmount()` mở đầu bằng `std::unique_lock` ([dòng 107-109](code/mdd/ReportInstance.cpp#L107-L109), [dòng 183](code/mdd/ReportInstance.cpp#L183)). Writer chờ mọi reader đang cầm `Statement` unlock hết, rồi mới xóa `_db`.
- **Mọi hàm public chạm `_db` lấy khóa đọc rồi kiểm `_db` khác null**, 14 chỗ trong file, ví dụ `FullScanResults()` ([dòng 249-256](code/mdd/ReportInstance.cpp#L249-L256)). Khóa đọc bảo đảm `_db` không bị xóa *trong lúc* đọc, nhưng không bảo đảm nó còn đó *lúc bắt đầu* đọc. `Unmount()` để lại `_db` bằng null, và `SelectReport()` cũng vậy khi mount thất bại ([dòng 147-155](code/mdd/ReportInstance.cpp#L147-L155)).
- **Chỉ hàm public lấy khóa, mỗi hàm đúng một lần.** Hàm phụ nó gọi dựa vào khóa đó. `GetFileResultDetail()` khóa một lần rồi gọi `GetBlockedFilesDetail()` và `GetCleanFilesDetail()`, hai hàm này không khóa lại ([dòng 1565-1578](code/mdd/ReportInstance.cpp#L1565-L1578)). `is_select_all_check()` cũng dựa vào khóa của người gọi ([dòng 1543-1545](code/mdd/ReportInstance.cpp#L1543-L1545)). Đó là cách mục 8 khuyên cho khóa đọc lồng nhau.
- **Thứ tự khóa (lock ordering) cố định.** `_m_selected_paths` là một `std::mutex` bảo vệ danh sách file đang được chọn trên trang báo cáo ([`ReportInstance.h`, dòng 66-67](code/mdd/ReportInstance.h#L66-L67)). Comment ở chỗ khai báo `_m_selected` quy định lấy nó trước `_m_selected_paths` ([dòng 41](code/mdd/ReportInstance.h#L41)), và `GetSelectedPath()` lấy cả hai theo đúng thứ tự đó ([`ReportInstance.cpp`, dòng 885-890](code/mdd/ReportInstance.cpp#L885-L890)). Hai thread lấy hai khóa này không thể chờ vòng tròn (circular wait) (mục 5 của [mutex.md](../../mutex.md)).

### 11.2. Cache cấu hình của backend

**Bài toán.** Backend MDD giữ `settings.json` trong bộ nhớ, và mỗi lần sửa setting phải lưu cả file xuống đĩa. Cần hai điều: reader không phải chờ lần ghi file, và hai lần sửa đồng thời không làm mất thay đổi của nhau. Bản trong bộ nhớ nằm trong một `JsonDatabase` ([`settings_v2.h`, dòng 41-79](code/mdd/settings_v2.h#L41-L79)). Code đọc setting gọi `InternalGetSettings()`. Code sửa setting gọi một trong bốn hàm ([dòng 444-500](code/mdd/settings_v2.h#L444-L500)): `InternalSetSettings()` và `InternalApplyFromCentralManagement()` merge một object JSON vào setting, `InternalReplaceSettings()` thay cả object, `InternalUpdateSettings()` sửa qua một callback. Lúc khởi động và khi file đổi trên đĩa, backend còn nạp lại cả file bằng `Replace()` ([dòng 223](code/mdd/settings_v2.h#L223), [dòng 439](code/mdd/settings_v2.h#L439)).

**Cách làm.** `JsonDatabase` có một `std::shared_mutex` ([dòng 45](code/mdd/settings_v2.h#L45)):

- **`Get()` lấy khóa đọc và trả bản copy** ([dòng 61-64](code/mdd/settings_v2.h#L61-L64)), đúng như ví dụ ở mục 3.1. Người gọi đọc bản copy mà không còn giữ khóa.
- **`MergeJson()`, `Replace()` và `Update()` lấy khóa ghi** ([dòng 53-79](code/mdd/settings_v2.h#L53-L79)). `MergeJson()` không xóa được key nào, vì key không có trong JSON đem merge vẫn được giữ lại. Khi chấm dứt một lần đăng ký thiết bị với My OPSWAT Central Management, backend lại cần xóa key, nên phải đọc, sửa rồi thay cả object JSON.
- **`Update()` làm trọn đọc, sửa, thay trong một lần giữ khóa ghi** ([dòng 71-79](code/mdd/settings_v2.h#L71-L79)). Rwlock không nâng cấp được khóa (mục 4.1). Nếu tách thành `Get()` rồi `Replace()`, một lần `MergeJson()` xảy ra giữa hai bước đó sẽ bị `Replace()` ghi đè.
- **Khóa ghi chỉ bao phần sửa bộ nhớ.** Writer đi qua `Mutate()`. `Mutate()` giữ `_save_lock`, một `std::mutex` riêng cho việc ghi file, suốt cả lần sửa lẫn lần ghi file ([dòng 116](code/mdd/settings_v2.h#L116), [dòng 266-274](code/mdd/settings_v2.h#L266-L274)). Phần ghi file lấy object JSON qua `Get()`, tức chỉ giữ khóa đọc trong lúc copy ([dòng 230-236](code/mdd/settings_v2.h#L230-L236)). Ghi file và đồng bộ xuống đĩa vì vậy không chặn reader chỉ lấy khóa đọc.

mdd-rs là gateway viết bằng Rust, chạy thành process riêng. Khi mdd-rs vừa ghi lại `settings.json` ([dòng 119-125](code/mdd/settings_v2.h#L119-L125)), reader lấy thêm `_save_lock` để đọc lại file ([dòng 158-164](code/mdd/settings_v2.h#L158-L164)). Còn lại, reader chỉ lấy khóa đọc.

## 12. Ứng dụng trên Windows (DTK)

**Bài toán.** DTK giữ bản sao trong bộ nhớ của `settings.json`, `configuration.json` và `operator_settings.json` trên mỗi ổ MetaDefender Drive đang cắm. Mỗi bản sao là một `JsonDatabase`, thành viên của `MDDrivePhysicalDisk` ([`MDDrivePhysicalDisk.h`, dòng 285-288](code/dtk/MDDrivePhysicalDisk.h#L285-L288)). Nhiều chức năng ghi các file này: heartbeat của My OPSWAT Central Management ghi lại `settings.json` mỗi 15 s, còn đăng ký thiết bị, khôi phục và flash cũng ghi file này ([`MDDrivePhysicalDisk.cpp`, dòng 325-344](code/dtk/MDDrivePhysicalDisk.cpp#L325-L344)). Object `MDDrivePhysicalDisk` còn được copy qua lại, ví dụ `USBProcess` nhận một bản copy lúc tạo ([`USBProcess.cpp`, dòng 12-19](code/dtk/USBProcess.cpp#L12-L19)). Cần hai điều. Thứ nhất, không lần ghi nào làm mất lần ghi khác, kể cả lần ghi của backend trên chính ổ đó. Thứ hai, copy một object không đọc phải dữ liệu đang sửa dở.

**Cách làm.** `JsonDatabase` của DTK cũng dựa trên `std::shared_mutex` ([`MDDrivePhysicalDisk.h`, dòng 23-100](code/dtk/MDDrivePhysicalDisk.h#L23-L100)):

- **`Get()` lấy khóa đọc, các hàm sửa lấy khóa ghi**, như bản của backend ở mục 11.2.
- **`MergeAndSave()` đọc lại file, merge rồi ghi file, tất cả trong một lần giữ khóa ghi** ([dòng 82-91](code/dtk/MDDrivePhysicalDisk.h#L82-L91)). Comment ở đầu `MergeConfigurationJson()` nói vì sao phải đọc lại file: backend của chính ổ đó cũng ghi file này ([`MDDrivePhysicalDisk.cpp`, dòng 382-394](code/dtk/MDDrivePhysicalDisk.cpp#L382-L394)).
- **`SaveToFile()` là hàm `const` nhưng vẫn lấy khóa ghi** ([dòng 93-99](code/dtk/MDDrivePhysicalDisk.h#L93-L99)). Hai lần lưu qua cùng một object `JsonDatabase` nhờ vậy không ghi đan xen.
- **Copy cần khóa cả hai object.** `std::shared_mutex` không copy được, nên `JsonDatabase` tự viết copy constructor và copy assignment ([dòng 44-59](code/dtk/MDDrivePhysicalDisk.h#L44-L59)). Cả hai tạo hai `std::unique_lock` với `std::defer_lock` rồi khóa bằng `std::lock`. Chuẩn C++ bảo đảm `std::lock` không deadlock, kể cả khi hai thread chạy `a = b` và `b = a` cùng lúc ([N4659, [thread.lock.algorithm] đoạn 5](https://timsong-cpp.github.io/cppwp/n4659/thread.lock.algorithm#5)).

DTK build bằng MSVC, nên `std::shared_mutex` ở đây là SRWLOCK (mục 10). `JsonDatabase` của DTK không khóa lồng và không nâng cấp, nên không vướng điều thứ hai và điều thứ ba ở mục 10.

## 13. Sai lầm thường gặp

- **Nghĩ `std::shared_mutex` luôn nhanh hơn `std::mutex` khi đọc nhiều.** Với vùng đọc vài ns, nó không nhanh hơn khi chỉ đọc. Với vùng đọc 1-1.5 ns và cứ 1000 thao tác có một lần ghi, nó chậm hơn ở 23-25 trên 25 phép đo. Nó chỉ nhanh hơn ở mọi phép đo từ vùng đọc khoảng 26 ns, và ở khoảng 310 ns thì median gấp 6.5-7.1 lần khi chỉ đọc, 4.7-5.0 lần khi có ghi (mục 7).
- **Nghĩ khóa đọc không ghi gì vào bộ nhớ.** Mỗi `lock_shared()` là một `fetch_add`, mỗi `unlock_shared()` là một vòng CAS trên cùng word `__readers` (mục 5.3). Với vùng đọc khoảng 1 ns, thêm thread đọc làm tổng số lần đọc mỗi giây giảm (mục 7).
- **Tin writer sẽ sớm được vào.** `std::shared_mutex` trên glibc ưu tiên reader. Reader gối đầu nhau là writer chờ mãi (mục 6.1).
- **Dùng `PTHREAD_RWLOCK_PREFER_WRITER_NP` để chống bỏ đói writer.** glibc vẫn cho reader mới vào. Phải dùng `PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP`, hoặc cửa quay (mục 3.3, mục 6.1). Kind 1 và kind 2 còn bỏ đói reader khi writer nối nhau (mục 6.2).
- **Nâng cấp từ đọc lên ghi.** `lock()` treo mãi, glibc không phát hiện, còn `try_lock()` luôn trả `false`. Unlock khóa đọc, xin khóa ghi, rồi kiểm lại (mục 4.1).
- **Khóa đọc lồng nhau qua hai hàm.** Undefined behavior trong C++. Chạy được với `std::shared_mutex` trên glibc vì kind mặc định ưu tiên reader. Khi có writer đang chờ, lab cho thấy nó deadlock với kind 2 và với cửa quay (mục 4.2, mục 6.1). Theo source và tài liệu, libc++ và SRWLOCK cũng vậy (mục 4.2, mục 10).
- **Trả reference ra ngoài `shared_lock`.** Khóa vừa unlock là writer sửa được. Trả bản copy (mục 3.1).
- **Unlock từ thread không giữ khóa, hay unlock thừa.** glibc không phát hiện. Bộ đếm reader R trong `__readers` lệch đi, và writer có thể vào trong lúc reader còn đọc (mục 5.7).
- **Có khóa đọc rồi mà không kiểm object còn tồn tại.** Khóa chỉ giữ object không bị xóa trong lúc đọc. Writer có thể đã xóa nó trước khi reader lấy khóa (mục 11.1).

## 14. Tóm tắt nhanh (cheat sheet)

- **Mutex đọc-ghi là khóa đọc cho reader cộng khóa ghi cho writer.** C++ có `std::shared_mutex` (C++17) và `std::shared_timed_mutex` (C++14), RAII bằng `std::shared_lock` và `std::unique_lock`. POSIX có `pthread_rwlock_t`.
- **Với libstdc++ trên glibc**, cả hai kiểu C++ là `pthread_rwlock_t` 56 byte, khởi tạo bằng `PTHREAD_RWLOCK_INITIALIZER`, tức ưu tiên reader. C++ không có API đổi kind.
- **glibc giữ số reader và ba bit cờ trong một word `__readers`**: R ở bit 3-31, cộng ba bit WP, WL, RW. Khóa đọc là một `fetch_add`, unlock khóa đọc là một vòng CAS. Phải chờ thì ngủ trên futex, không spin trước, trừ ba khe thời gian ngắn mà futex word chưa khớp `__readers` (mục 5.3).
- **Ưu tiên reader nằm ở một phép kiểm** ([dòng 390-391](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L390-L391) của `pthread_rwlock_common.c`): đang ở giai đoạn đọc thì reader vào, kể cả khi WL đang bật. Các vùng đọc gối đầu nhau không dứt thì writer chờ mãi. Trong lab, writer chờ 1001.7 ms (median), tới khi reader tự dừng.
- **Muốn ưu tiên writer** thì dùng kind 2 (`PREFER_WRITER_NONRECURSIVE_NP`) hay một cửa quay `std::mutex`. Trong lab, writer chờ 1.5 ms với kind 2 và 1.6 ms với cửa quay (median). Với cả hai, đừng khóa đọc lồng nhau. Kind 1 (`PREFER_WRITER_NP`) vẫn cho reader mới vào, nên không chống được bỏ đói writer. Kind 1 và 2 bỏ đói reader khi writer nối nhau.
- **Không nâng cấp** từ đọc lên ghi được: `lock()` treo mãi, glibc không phát hiện. Writer xin lại thì `EDEADLK`, libstdc++ ném `std::system_error`. Bản `try` trả `false`, còn `try_lock_shared_until()` theo `system_clock` thì quay mãi (mục 4.1).
- **Số khóa đọc giữ cùng lúc tối đa là 268435455.** Vượt thì `EAGAIN`: `try_lock_shared()` trả `false`, `lock_shared()` của libstdc++ gọi lại liên tục, còn `try_lock_shared_for()` trả `true` mà không giữ khóa khi không bật `_GLIBCXX_ASSERTIONS` (mục 4.3).
- **Hiệu năng, từ 2 thread trở lên**: với vùng đọc vài ns, `std::shared_mutex` không nhanh hơn `std::mutex` khi chỉ đọc. Với vùng đọc 1-1.5 ns và cứ 1000 thao tác có một lần ghi, nó chậm hơn ở 23-25 trên 25 phép đo. Từ khoảng 26 ns nó nhanh hơn ở mọi phép đo. Với khoảng 310 ns, median gấp 6.5-7.1 lần khi chỉ đọc và 4.7-5.0 lần khi có ghi, nhưng ở 2 thread chỉ khoảng 3 lần (lần chạy đầu). Trên máy đo, thông lượng của nó không vượt 20 triệu thao tác mỗi giây, vì mọi reader ghi vào một cache line.
- **Khóa đọc vẫn ghi vào bộ nhớ chung.** Muốn thông lượng đọc tăng theo số thread thì reader không được ghi gì chung: seqlock, RCU, hay ô ghi nhận theo core như Folly.
- **Windows**: `std::shared_mutex` của MSVC là SRWLOCK, không công bằng, không FIFO, và tài liệu Microsoft dặn không khóa đọc lồng nhau vì có thể deadlock.

## 15. Nguồn tham khảo

- ISO/IEC JTC1/SC22/WG21, N4659, *Working Draft, Standard for Programming Language C++*, 2017, bản cuối của C++17: [[thread.sharedmutex.requirements]](https://timsong-cpp.github.io/cppwp/n4659/thread.sharedmutex.requirements) về hai chế độ sở hữu và tối thiểu 10000 reader, [[thread.sharedmutex.class]](https://timsong-cpp.github.io/cppwp/n4659/thread.sharedmutex.class#3) đoạn 3 về undefined behavior, [[thread.lock.algorithm]](https://timsong-cpp.github.io/cppwp/n4659/thread.lock.algorithm#5) đoạn 5 về `std::lock`.
- G. Nishanov, H. Sutter, N3891, *A proposal to rename shared_mutex to shared_timed_mutex*, 2014, mục Background. [open-std.org](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2014/n3891.htm)
- G. Nishanov, N4508, *A proposal to add shared_mutex (untimed) (Revision 4)*, 2015, mục Proposed Wording. [open-std.org](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2015/n4508.html)
- H. E. Hinnant, N2406, *Mutex, Lock, Condition Variable Rationale*, 2007, mục shared_mutex Reference Implementation và upgrade_mutex Rationale. [open-std.org](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2007/n2406.html)
- The Open Group, IEEE, *IEEE Std 1003.1-2017 (POSIX.1-2017)*, 2018, mục DESCRIPTION và ERRORS của [`pthread_rwlock_rdlock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_rwlock_rdlock.html), [`pthread_rwlock_timedrdlock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_rwlock_timedrdlock.html), [`pthread_rwlock_trywrlock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_rwlock_trywrlock.html), [`pthread_rwlock_unlock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_rwlock_unlock.html) và [`pthread_rwlock_destroy()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_rwlock_destroy.html).
- The Open Group, IEEE, *IEEE Std 1003.1-2024 (POSIX.1-2024)*, 2024, mục CHANGE HISTORY của [`pthread_rwlock_clockrdlock()`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_rwlock_clockrdlock.html).
- Linux man-pages project, *man-pages 5.10*, bản trong gói `manpages-dev` của Ubuntu 22.04, 2020: [*pthread_rwlockattr_setkind_np(3)*](https://manpages.ubuntu.com/manpages/jammy/en/man3/pthread_rwlockattr_setkind_np.3.html) về ba kind và việc glibc bỏ qua `PREFER_WRITER_NP`, [*futex(2)*](https://manpages.ubuntu.com/manpages/jammy/en/man2/futex.2.html) phần `FUTEX_WAIT_BITSET` về hạn chờ tuyệt đối và `FUTEX_BITSET_MATCH_ANY`, [*clock_gettime(2)*](https://manpages.ubuntu.com/manpages/jammy/en/man2/clock_gettime.2.html) về `CLOCK_MONOTONIC`.
- GNU Project, *GNU C Library 2.35*, 2022: [`nptl/pthread_rwlock_common.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_common.c#L30-L215) về thuật toán và các trạng thái. Các file khác: [`nptl/pthread_rwlock_tryrdlock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_tryrdlock.c#L39-L112), [`nptl/pthread_rwlock_trywrlock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_trywrlock.c#L27-L65), [`nptl/pthread_rwlock_unlock.c`, dòng 33-43](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_unlock.c#L33-L43), [`nptl/pthread_rwlock_destroy.c`, dòng 22-29](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_destroy.c#L22-L29), [`nptl/pthread_rwlock_wrlock.c`, dòng 26](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_rwlock_wrlock.c#L26), [`nptl/futex-internal.c`, dòng 83-84](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L83-L84), [`sysdeps/nptl/lowlevellock-futex.h`, dòng 47-55](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock-futex.h#L47-L55), [`sysdeps/nptl/pthreadP.h`, dòng 162-171](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L162-L171), [`sysdeps/x86/nptl/bits/struct_rwlock.h`, dòng 23-55](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/struct_rwlock.h#L23-L55), [`sysdeps/nptl/pthread.h`, dòng 102-118](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread.h#L102-L118), [`sysdeps/nptl/internaltypes.h`, dòng 100-105](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/internaltypes.h#L100-L105).
- GNU Project, *GCC 11.4*, libstdc++, 2023: [`include/std/shared_mutex`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/shared_mutex#L152-L448), [`gcc/config/gnu-user.h`, dòng 94-95](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/gcc/config/gnu-user.h#L94-L95) về `-D_GNU_SOURCE`. *GCC 16.2*, 2026: [`include/std/shared_mutex`, dòng 442-451](https://github.com/gcc-mirror/gcc/blob/releases/gcc-16.2.0/libstdc++-v3/include/std/shared_mutex#L442-L451).
- LLVM Project, *LLVM 23.1.3*, libc++, 2026: [`libcxx/src/shared_mutex.cpp`, dòng 23-58](https://github.com/llvm/llvm-project/blob/llvmorg-23.1.3/libcxx/src/shared_mutex.cpp#L23-L58).
- Microsoft, *Microsoft C++ Standard Library (STL)*, tag `vs-2022-17.14`, 2025: [`stl/inc/shared_mutex`, dòng 27-64](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/shared_mutex#L27-L64), [`stl/src/sharedmutex.cpp`, dòng 12-37](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/sharedmutex.cpp#L12-L37). Microsoft, [*Slim Reader/Writer (SRW) Locks*](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks), 2021.
- ClickHouse, *ClickHouse v26.8.20.9-lts*, 2026: [`src/Common/RWLock.h`, dòng 22-40](https://github.com/ClickHouse/ClickHouse/blob/v26.8.20.9-lts/src/Common/RWLock.h#L22-L40), [`src/Common/RWLock.cpp`, dòng 149-184](https://github.com/ClickHouse/ClickHouse/blob/v26.8.20.9-lts/src/Common/RWLock.cpp#L149-L184) về `RWLockImpl`; [`src/Interpreters/InterpreterSelectQuery.cpp`, dòng 1325-1328](https://github.com/ClickHouse/ClickHouse/blob/v26.8.20.9-lts/src/Interpreters/InterpreterSelectQuery.cpp#L1325-L1328), [`src/QueryPipeline/QueryPlanResourceHolder.h`, dòng 41-46](https://github.com/ClickHouse/ClickHouse/blob/v26.8.20.9-lts/src/QueryPipeline/QueryPlanResourceHolder.h#L41-L46) về khóa của bảng sống tới khi query xong.
- Facebook, *Folly v2026.10.05.00*, 2026: [`folly/SharedMutex.h`, dòng 107-112](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/SharedMutex.h#L107-L112) về chế độ upgrade, [dòng 153-184](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/SharedMutex.h#L153-L184) về vì sao rwlock thường không hơn mutex và vùng ghi nhận theo core.
- Linux kernel, *Linux v6.8*, 2024: `kernel/locking/rwsem.c` [dòng 127-128](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L127-L128), [dòng 248](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L248) và [dòng 1003-1015](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L1003-L1015) về fast path và lấy trộm khóa của reader, [dòng 354-359](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L354-L359) về `RWSEM_WAIT_TIMEOUT`, [dòng 614-645](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rwsem.c#L614-L645) về cờ `HANDOFF`; [`include/linux/threads.h`, dòng 30-35](https://github.com/torvalds/linux/blob/v6.8/include/linux/threads.h#L30-L35) về `PID_MAX_LIMIT`.
- MariaDB Foundation, *MariaDB Server 10.11.6*, 2023: [`include/my_pthread.h`, dòng 490-519](https://github.com/MariaDB/server/blob/mariadb-10.11.6/include/my_pthread.h#L490-L519) về hợp đồng ưu tiên reader của `rw_pr_lock_t`.
- OPSWAT, *MetaDefender Drive backend* (MDD), submodule `mdd-drive-backend` commit `3f0a3d20`, 2026: `database/ReportInstance.h`, `database/ReportInstance.cpp`, `settings/settings_v2.h` (chép ở [`code/mdd/`](code/mdd/)).
- OPSWAT, *MetaDefender Drive Toolkit* (DTK), repo `mdd-drive-toolkit` commit `a9f25d6b`, 2026: `NewMetaDefender-Drive-Creator/MDDrivePhysicalDisk.h`, `MDDrivePhysicalDisk.cpp`, `USBProcess.cpp` (chép ở [`code/dtk/`](code/dtk/)).
