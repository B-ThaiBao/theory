# Mutex có hẹn giờ (timed mutex)

> Note này đọc sau [mutex.md](../../mutex.md), nhất là mục 3.1 (futex word và ba trạng thái 0, 1, 2), mục 3.3 (lock và unlock trong glibc) và mục 6.2 (`try_lock`). Phần đồng hồ (clock) và timer slack nối tiếp mục 9 của [condition_variable.md](../../../condition_variable/condition_variable.md). Futex chưa có note riêng, note đó sẽ nằm ở `multithread/futex/`. Ở đây chỉ dùng hai thao tác của futex: wait (so giá trị rồi ngủ) và wake.
>
> Điều đáng ngạc nhiên nhất: trên một mutex đang bị giữ, `try_lock_for(0ms)` không phải là một `try_lock()`. Trong lab ở mục 5.3, `try_lock()` thất bại sau 12.1 ns. `try_lock_for(0ms)` thì vào kernel, ngủ, rồi trả `false` sau 53.2 µs. `try_lock_for(-1ms)` lại chỉ mất 3.8 µs. Chênh lệch đến từ timer slack 50 µs của thread.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc 2.35, GCC 11.4 với libstdc++ 11 (x86-64), strace 5.16, CPU Intel Core Ultra 7 165H với 22 CPU. Máy cắm sạc, governor `powersave`, EPP `balance_performance`. Lab đo thời gian in các điều kiện này trong Output, và giữ một file khóa chung bằng `flock` để không chạy chồng lên nhau. Các lab đo thời gian ngoài máy ảo, ở mục 5.2-5.4 và 7, ghim thread vào P-core, trừ lab về khoảng chờ quá lớn ở mục 5.3. Lab ở mục 9.1 không ghim thread, như sản phẩm, trừ các chế độ ghim mà phần C đem ra so. Ba lab cần quyền root chạy trong máy ảo: lab chỉnh giờ hệ thống (mục 4.3), lab đọc hrtimer bằng tracefs (mục 5.1) và lab đếm lời gọi futex (mục 7.2). Máy ảo chạy Ubuntu 24.04.5 với 4 vCPU, kernel `6.8.0-147-generic`, glibc 2.39 và GCC 13.3. Link tới glibc trỏ vào tag `glibc-2.35`, tới libstdc++ vào tag `releases/gcc-11.4.0`, tới kernel vào tag `v6.8`. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Code MDD và DTK được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/), giữ đúng số dòng.

## 1. Ý chính cần nắm

> **Timed mutex là mutex có thêm hạn chót cho lần chờ.** Trên Linux, `std::timed_mutex` chính là `pthread_mutex_t` của `std::mutex`. Chỉ các hàm khóa có hẹn giờ là khác. glibc gửi hạn chót xuống futex dưới dạng một thời điểm tuyệt đối, và kernel chờ tới thời điểm đó bằng một hrtimer có hai mốc. Mốc sớm là hạn chót. Mốc muộn là hạn chót cộng timer slack của thread (mục 5.1).

- **Là gì.** Một mutex có thêm `try_lock_for(d)` và `try_lock_until(t)`. Hai hàm này chờ như `lock()`, nhưng trả `false` khi tới hạn chót mà chưa lấy được mutex. Phía POSIX có `pthread_mutex_timedlock`, đo hạn chót bằng `CLOCK_REALTIME`, và `pthread_mutex_clocklock`, đo bằng đồng hồ được chọn.
- **Để làm gì.** Để thread đang chờ mutex vẫn giữ quyền quyết định. Nó có thể bỏ cuộc khi quá hạn và báo lỗi thay vì treo. Nó cũng có thể chờ từng đoạn ngắn và kiểm một cờ hủy giữa các đoạn (mục 9.1).
- **Vì sao phải hiểu cơ chế.** Hạn chót theo đồng hồ thực đi theo mỗi lần chỉnh giờ (mục 4.3). Lần chờ hết hạn trả về muộn hơn hạn chót khoảng một timer slack, mặc định 50 µs, trừ khi một ngắt timer khác rơi vào giữa hạn chót và mốc muộn. Ở lab của mục 5.2, điều đó xảy ra ở khoảng 4% lần gọi. Với thread ghim vào một P-core, lần chờ có hạn chót bằng lúc gọi mất 53.1 µs (mục 5.2). Với thread không ghim chờ từng lát 200 ms, phần muộn có median 85.7 µs, và một lát muộn tới 15.5 ms (mục 9.1). `ETIMEDOUT` không phân biệt chủ đang bận với chủ đã chết (mục 6.3). Khi nhiều thread chờ theo từng đoạn ngắn, thread lấy được mutex không nhất thiết là thread đến trước (mục 9.1).

## 2. API

### 2.1. C++

C++ có hai lớp: `std::timed_mutex` và `std::recursive_timed_mutex`. Ngoài `lock`, `try_lock` và `unlock` như mutex thường, mỗi lớp có thêm hai hàm:

<div align="center">

| Hàm | Đối số | Trả `true` khi |
|:---|:---|:---|
| `try_lock_for(rel_time)` | Khoảng chờ, kiểu `std::chrono::duration` | Lấy được mutex trong khoảng chờ |
| `try_lock_until(abs_time)` | Hạn chót, kiểu `std::chrono::time_point` của một đồng hồ | Lấy được mutex trước hạn chót |

</div>

Chuẩn C++20 (N4861) đặt các quy tắc sau cho hai hàm này ([thread.timedmutex.requirements](https://timsong-cpp.github.io/cppwp/n4861/thread.timedmutex.requirements#5), đoạn 5 và 12):

- Khoảng chờ nhỏ hơn hay bằng 0, hoặc hạn chót đã qua, thì hàm "attempts to obtain ownership without blocking (as if by calling try_lock())". Mục 5.3 cho thấy libstdc++ 11 không làm vậy.
- Hàm chỉ trả về trước hạn chót khi đã lấy được mutex.
- Giống `try_lock()`, hàm có thể trả `false` dù mutex đang rảnh. Điều duy nhất chuẩn nói về việc này nằm trong một Note, phần ghi chú không có tính bắt buộc: bản cài "are expected to make a strong effort" để lấy mutex khi nó rảnh.
- Thread đang giữ `std::timed_mutex` mà gọi lại `lock`, `try_lock`, `try_lock_for` hay `try_lock_until` trên chính nó là undefined behavior ([thread.timedmutex.class](https://timsong-cpp.github.io/cppwp/n4861/thread.timedmutex.class#3), đoạn 3). `std::recursive_timed_mutex` thì cho thread chủ khóa thêm nhiều cấp ([thread.timedmutex.recursive](https://timsong-cpp.github.io/cppwp/n4861/thread.timedmutex.recursive#3), đoạn 3).

Thường dùng hai hàm này qua `std::unique_lock`. Constructor nhận một khoảng chờ thì gọi `try_lock_for`, và `owns_lock()` cho biết kết quả ([thread.lock.unique.cons](https://timsong-cpp.github.io/cppwp/n4861/thread.lock.unique.cons#16), đoạn 16-17):

```cpp
bool update_within(std::timed_mutex& m, std::chrono::milliseconds limit) {
  std::unique_lock<std::timed_mutex> lk(m, limit);
  if (!lk.owns_lock())
    return false;
  update_shared_state();
  return true;
}
```

### 2.2. POSIX

POSIX có hai hàm, mô tả chung trong một trang ([`pthread_mutex_clocklock`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_clocklock.html)):

```c
int pthread_mutex_timedlock(pthread_mutex_t *mutex, const struct timespec *abstime);
int pthread_mutex_clocklock(pthread_mutex_t *mutex, clockid_t clock_id,
                            const struct timespec *abstime);
```

Cả hai chỉ nhận hạn chót tuyệt đối, không nhận khoảng chờ. `pthread_mutex_timedlock` đo hạn chót bằng `CLOCK_REALTIME`. `pthread_mutex_clocklock` đo bằng đồng hồ được truyền vào, và mọi bản cài phải nhận ít nhất `CLOCK_REALTIME` và `CLOCK_MONOTONIC`. glibc có `pthread_mutex_clocklock` từ bản 2.30 ([NEWS, dòng 43-50](https://github.com/bminor/glibc/blob/glibc-2.30/NEWS#L43-L50)), và POSIX đưa nó vào bản 2024.

Ngoài `0` khi lấy được mutex, đặc tả liệt kê các lỗi mà hai hàm phải trả ("shall fail"):

<div align="center">

| Mã | Khi nào |
|:---|:---|
| `0` | Lấy được mutex |
| `ETIMEDOUT` | Tới hạn chót mà chưa lấy được mutex |
| `EINVAL` | Thread lẽ ra phải chờ, và hoặc `tv_nsec` ngoài khoảng 0 tới 999999999, hoặc `pthread_mutex_clocklock` nhận một đồng hồ không hợp lệ hay không được hỗ trợ |
| `EINVAL` | Mutex dùng giao thức `PTHREAD_PRIO_PROTECT`, và priority của thread gọi cao hơn priority ceiling của mutex |
| `EDEADLK` | Mutex loại `ERRORCHECK` và thread gọi đang giữ nó |
| `EAGAIN` | Mutex đệ quy đã khóa tới số cấp tối đa |
| `EAGAIN` | Mutex robust, và tài nguyên dành cho các mutex robust đang giữ sẽ vượt giới hạn |
| `EOWNERDEAD` | Mutex robust, và tiến trình của chủ cũ kết thúc khi chủ đang giữ. Thread gọi nhận mutex |
| `ENOTRECOVERABLE` | Trạng thái mà mutex bảo vệ không khôi phục được nữa |

</div>

Hai lỗi `EINVAL` đầu tiên của bảng đều chỉ áp dụng khi thread lẽ ra phải chờ. glibc thì kiểm đồng hồ trước mọi thứ khác, nên đồng hồ không được hỗ trợ bị từ chối cả khi mutex rảnh (mục 4.2, ca 7). Danh sách lỗi có thể trả ("may fail") còn có `EDEADLK` khi bản cài phát hiện deadlock, và `EOWNERDEAD` khi chủ cũ là một thread đã kết thúc. Mục 6.3 đo ca thứ hai này.

Đặc tả còn hai quy tắc dễ bị bỏ qua. Mutex lấy được ngay thì hàm không được trả `ETIMEDOUT`, và "the validity of the abstime parameter need not be checked". Hàm cũng không bao giờ trả `EINTR` ("These functions shall not return an error code of [EINTR]"). Mục 4.2 và 6.2 cho thấy glibc theo hai quy tắc này thế nào.

## 3. Đường đi tới futex

Trên Linux, mutex có hẹn giờ không có cấu trúc dữ liệu riêng. Hạn chót đi qua ba tầng: libstdc++ đổi lời gọi C++ thành một hạn chót trên một đồng hồ, glibc chuyển nó vào system call `futex`, và kernel chờ bằng một hrtimer. Hình dưới đây tóm tắt đường đi đó. Các mục con đi qua từng tầng, rồi một lab đọc system call thật.

<p align="center">
  <img src="images/timed_lock_path.svg" alt="Đường đi của try_lock_for, try_lock_until và pthread_mutex_timedlock qua libstdc++, glibc và kernel tới futex và hrtimer">
</p>

### 3.1. libstdc++

libstdc++ 11 cài `std::timed_mutex` bằng một `pthread_mutex_t` mặc định, như `std::mutex`. Phần hẹn giờ nằm trong template `__timed_mutex_impl`, dùng chung cho cả hai lớp có hẹn giờ ([`std/mutex`, dòng 134-209](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L134-L209)). `try_lock_for` đổi khoảng chờ thành hạn chót trên `steady_clock` ([dòng 139-153](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L139-L153)):

```cpp
auto __rt = chrono::duration_cast<__clock::duration>(__rtime);
if (ratio_greater<__clock::period, _Period>())
  ++__rt;
return _M_try_lock_until(__clock::now() + __rt);
```

`__clock` là `steady_clock` khi macro `_GLIBCXX_USE_PTHREAD_MUTEX_CLOCKLOCK` bật, và là `system_clock` khi macro tắt. Trên Ubuntu 22.04, macro này bật (Output ở mục 3.4). Dòng `++__rt` chỉ làm tròn lên khi đồng hồ thô hơn đơn vị của khoảng chờ. `steady_clock` đếm nanosecond nên không làm tròn gì với mili giây. Hàm không có nhánh riêng cho khoảng chờ bằng 0 hay âm: khoảng 0 thành hạn chót "bây giờ", khoảng âm thành hạn chót đã qua. Bản 13.3, 14.2 và 16.2 của libstdc++ vẫn giữ nguyên thân hàm này ([13.3](https://github.com/gcc-mirror/gcc/blob/releases/gcc-13.3.0/libstdc++-v3/include/std/mutex#L154-L168), [14.2](https://github.com/gcc-mirror/gcc/blob/releases/gcc-14.2.0/libstdc++-v3/include/std/mutex#L159-L173), [16.2](https://github.com/gcc-mirror/gcc/blob/releases/gcc-16.2.0/libstdc++-v3/include/std/mutex#L161-L175)).

`try_lock_until` có ba overload, chọn theo đồng hồ của hạn chót ([dòng 155-208](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L155-L208)):

<div align="center">

| Đồng hồ của hạn chót | Hàm của libstdc++ | Hàm của glibc |
|:---|:---|:---|
| `system_clock` | `_M_timedlock` | `pthread_mutex_timedlock` |
| `steady_clock` | `_M_clocklock(CLOCK_MONOTONIC, ...)` | `pthread_mutex_clocklock` |
| Đồng hồ khác | Vòng lặp, mỗi vòng gọi `_M_try_lock_for` với phần thời gian còn lại | `pthread_mutex_clocklock` với `CLOCK_MONOTONIC`, mỗi vòng một lần |

</div>

Hai overload đầu chỉ tách hạn chót thành giây và nanosecond rồi gọi glibc ([dòng 265-267](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L265-L267), [dòng 270-272](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L270-L272)). Overload thứ ba dành cho đồng hồ do người dùng định nghĩa. Nó đọc đồng hồ đó, đổi phần còn lại thành khoảng chờ trên `steady_clock`, chờ, rồi đọc lại đồng hồ và lặp tới khi qua hạn chót ([dòng 190-208](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L190-L208)). Comment ở đó nêu lý do: "The user-supplied clock may not tick at the same rate as steady_clock". Mục 4.3 cho thấy hệ quả của vòng này khi giờ hệ thống bị chỉnh.

Khi thư viện C không có `pthread_mutex_timedlock`, macro `_GTHREAD_USE_MUTEX_TIMEDLOCK` tắt. Khi đó libstdc++ dựng `timed_mutex` từ một `mutex`, một `condition_variable` và một cờ `bool` ([dòng 342-349](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L342-L349)). Trên glibc, nhánh này không được dùng.

### 3.2. glibc

`pthread_mutex_timedlock` và `pthread_mutex_clocklock` đi chung một hàm, `__pthread_mutex_clocklock_common`. `timedlock` truyền `CLOCK_REALTIME` vào hàm chung ([`pthread_mutex_timedlock.c`, dòng 604-610](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L604-L610)). `clocklock` kiểm đồng hồ trước, rồi mới gọi hàm chung ([dòng 565-575](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L565-L575)). Chỉ `CLOCK_REALTIME` và `CLOCK_MONOTONIC` qua được bước kiểm này ([`lowlevellock-futex.h`, dòng 83-84](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock-futex.h#L83-L84)).

Hàm chung rẽ nhánh theo loại mutex ([dòng 45-90](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L45-L90)). Comment đầu hàm nói rõ: "We must not check ABSTIME here. If the thread does not block abstime must not be checked for a valid value." ([dòng 40-41](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L40-L41)). Với loại mặc định `PTHREAD_MUTEX_TIMED_NP`, loại của `std::timed_mutex`, hàm gọi `__futex_clocklock64` ([`futex-internal.h`, dòng 316-332](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h#L316-L332)):

```c
if (__glibc_unlikely (atomic_compare_and_exchange_bool_acq (futex, 1, 0)))
  {
    while (atomic_exchange_acq (futex, 2) != 0)
      {
        int err = 0;
        err = __futex_abstimed_wait64 ((unsigned int *) futex, 2, clockid,
                                       abstime, private);
        if (err == EINVAL || err == ETIMEDOUT || err == EOVERFLOW)
          return err;
      }
  }
return 0;
```

Đây là đường lock ở mục 3.3 của [mutex.md](../../mutex.md), cộng thêm hạn chót:

1. CAS futex word từ 0 lên 1. Thành công thì thread đã có mutex, và hạn chót không được đọc.
2. Thất bại thì đổi word thành 2, nghĩa là "đang bị giữ, có thể có thread chờ". Nếu giá trị cũ là 0 thì chủ vừa unlock, và thread đã có mutex.
3. Ngược lại thì ngủ trên futex, với giá trị mong đợi 2 và hạn chót.
4. Lần ngủ trả `ETIMEDOUT`, `EINVAL` hay `EOVERFLOW` thì hàm trả luôn mã đó. Mọi kết quả khác, như bị đánh thức hay bị signal cắt ngang, quay lại bước 2 với cùng hạn chót.

`__futex_abstimed_wait_common` dựng system call ([`futex-internal.c`, dòng 66-120](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L66-L120)):

- Hạn chót có `tv_sec` âm thì trả `ETIMEDOUT` ngay, không gọi kernel. Comment giải thích: kernel từ chối timeout âm dù chúng hợp lệ ([dòng 75-78](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L75-L78)).
- Op là `FUTEX_WAIT_BITSET`, thêm cờ `FUTEX_CLOCK_REALTIME` khi đồng hồ là `CLOCK_REALTIME`, và thêm `FUTEX_PRIVATE_FLAG` khi mutex không dùng chung giữa các process ([dòng 83-84](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L83-L84)).
- Đối số cuối là `FUTEX_BITSET_MATCH_ANY` ([dòng 61-63](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L61-L63)). Với bitset gồm mọi bit, `FUTEX_WAIT_BITSET` chờ giống `FUTEX_WAIT`. glibc chọn nó vì nó nhận hạn chót tuyệt đối, còn `FUTEX_WAIT` nhận khoảng chờ (mục 3.3).
- Kernel trả `EAGAIN`, `EINTR`, `ETIMEDOUT`, `EINVAL` hay `EOVERFLOW` thì hàm chuyển mã đó lên. Mã khác bị coi là lỗi không thể xảy ra và dừng process bằng `futex_fatal_error` ([dòng 103-120](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L103-L120)).

### 3.3. Kernel

Ở kernel 6.8, system call `futex` kiểm và đổi timeout trong `futex_init_timeout` ([`syscalls.c`, dòng 146-158](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/syscalls.c#L146-L158)):

- `timespec64_valid` sai thì trả `EINVAL` ([dòng 149-150](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/syscalls.c#L149-L150)). Hàm này từ chối `tv_sec` âm và `tv_nsec` từ $10^{9}$ trở lên, so sánh `tv_nsec` như số không dấu ([`time64.h`, dòng 92-101](https://github.com/torvalds/linux/blob/v6.8/include/linux/time64.h#L92-L101)).
- Chỉ `FUTEX_WAIT` coi timeout là khoảng tương đối và cộng giờ hiện tại vào ([dòng 153-154](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/syscalls.c#L153-L154)). `FUTEX_WAIT_BITSET` giữ nguyên thời điểm tuyệt đối.

`futex_wait` tạo một hrtimer cho hạn chót bằng `futex_setup_timer`. Độ rộng (range) của timer là `current->timer_slack_ns`, timer slack của thread ([`waitwake.c`, dòng 694-695](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L694-L695)). Timer chạy trên `CLOCK_REALTIME` khi lời gọi có `FUTEX_CLOCK_REALTIME`, ngược lại trên `CLOCK_MONOTONIC`, và luôn ở chế độ tuyệt đối `HRTIMER_MODE_ABS` ([`core.c`, dòng 135-152](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/core.c#L135-L152)). Thread vào hàng chờ của futex trước, rồi timer mới được bật, rồi thread ngủ ([`waitwake.c`, dòng 343-372](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L343-L372)). Khi thread thức, `__futex_wait` phân biệt ba trường hợp ([dòng 671-685](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L671-L685)):

- Một `FUTEX_WAKE` đã gỡ thread khỏi hàng chờ: trả 0.
- Timer đã chạy: trả `ETIMEDOUT`.
- Có signal: trả `ERESTARTSYS`. `futex_wait` lưu địa chỉ, giá trị mong đợi và hạn chót vào restart block của thread, rồi đổi mã thành `ERESTART_RESTARTBLOCK` ([dòng 706-715](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L706-L715)).

Signal có hai đường đi tiếp. Signal có handler thì kernel đổi mã thành `EINTR` trước khi chạy handler ([`signal.c`, dòng 240-243](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/signal.c#L240-L243)). glibc nhận `EINTR` và gọi futex lại với cùng hạn chót (bước 4 ở mục 3.2). Signal không có handler, như `SIGSTOP` rồi `SIGCONT`, thì kernel tự gọi lại lần chờ qua `restart_syscall`, với hạn chót đã lưu ([`signal.c`, dòng 327-330](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/signal.c#L327-L330), [`waitwake.c`, dòng 720-733](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L720-L733)). glibc không thấy lần cắt ngang này. Mục 6.2 đo cả hai đường.

Timer có hai mốc, và thời điểm nó chạy nằm giữa hai mốc hay sau mốc thứ hai (mục 5.1).

### 3.4. Lời gọi futex của từng hàm

Chương trình dưới đây cho thread chính giữ một `std::timed_mutex` và một `std::recursive_timed_mutex`. Thread thứ hai gọi chín lần khóa có hẹn giờ, đánh số M1 tới M9, và lần nào cũng hết hạn:

<div align="center">

| Lần gọi | Lời gọi | Đồng hồ của hạn chót | Hạn chót |
|:---|:---|:---|:---|
| M1 | `m.try_lock_for(20ms)` | `steady_clock` | Do libstdc++ tính |
| M2 | `m.try_lock_until(steady_clock::now() + 20ms)` | `steady_clock` | Lúc gọi cộng 20 ms |
| M3 | `m.try_lock_until(system_clock::now() + 20ms)` | `system_clock` | Lúc gọi cộng 20 ms |
| M4 | `m.try_lock_until(my_clock::now() + 20ms)` | `my_clock` | Lúc gọi cộng 20 ms |
| M5 | `pthread_mutex_timedlock` | `CLOCK_REALTIME` | Giờ của dòng đánh dấu cộng 20 ms |
| M6 | `pthread_mutex_clocklock(CLOCK_MONOTONIC)` | `CLOCK_MONOTONIC` | Giờ của dòng đánh dấu cộng 20 ms |
| M7 | `pthread_mutex_clocklock(CLOCK_REALTIME)` | `CLOCK_REALTIME` | Giờ của dòng đánh dấu cộng 20 ms |
| M8 | `m.try_lock_for(0ms)` | `steady_clock` | Do libstdc++ tính |
| M9 | `rm.try_lock_for(20ms)` | `steady_clock` | Do libstdc++ tính |

</div>

`m` là `std::timed_mutex`, `rm` là `std::recursive_timed_mutex`. `my_clock` là một đồng hồ tự định nghĩa, trả về đúng giờ của `steady_clock` nhưng khác kiểu. Trước mỗi lần gọi, thread ghi một dòng đánh dấu bằng `write(2)`, kèm giờ `CLOCK_MONOTONIC`, giờ `CLOCK_REALTIME` và futex word. strace in dòng đánh dấu và system call `futex` ngay sau nó. Script ghép hai dòng đó, rồi in hạn chót trong system call trừ đi giờ của dòng đánh dấu cộng 20 ms, cho ba lần chạy. Chương trình nhỏ thứ ba chỉ dùng template của `<mutex>`, để xem binary gọi hàm nào của glibc:

<details>
<summary>Code (timed_path.cpp)</summary>

```cpp
// Shows the system call behind each failing timed lock on a held mutex: the
// clock, the absolute deadline and the futex word. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread timed_path.cpp -o /tmp/timed_path
//   strace -f -qq -s 100 -e trace=futex,write -o trace.1 /tmp/timed_path > /dev/null
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

using namespace std::chrono;

// Ticks like steady_clock, but libstdc++ only knows it as "some other clock".
struct my_clock {
  using rep = steady_clock::rep;
  using period = steady_clock::period;
  using duration = steady_clock::duration;
  using time_point = std::chrono::time_point<my_clock>;
  static constexpr bool is_steady = true;
  static time_point now() {
    return time_point(steady_clock::now().time_since_epoch());
  }
};

struct stamp {
  timespec mono;
  timespec real;
};

std::timed_mutex m;
std::recursive_timed_mutex rm;
int done_pipe[2];

void out(const char* fmt, ...) {
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  [[maybe_unused]] ssize_t r = write(1, buf, n);
}

int word(pthread_mutex_t* h) {
  return __atomic_load_n(&h->__data.__lock, __ATOMIC_RELAXED);
}

template <class M>
void show_layout(const char* name) {
  M x;
  out("%-27s sizeof=%zu alignof=%zu kind=%d\n", name, sizeof(M), alignof(M),
      x.native_handle()->__data.__kind);
}

stamp mark(const char* name, pthread_mutex_t* h) {
  stamp s;
  clock_gettime(CLOCK_MONOTONIC, &s.mono);
  clock_gettime(CLOCK_REALTIME, &s.real);
  out("%s mono=%ld.%09ld real=%ld.%09ld word=%d\n", name, s.mono.tv_sec,
      s.mono.tv_nsec, s.real.tv_sec, s.real.tv_nsec, word(h));
  return s;
}

void cpp_result(const char* tag, bool ok, pthread_mutex_t* h) {
  out("%s -> %s word=%d\n", tag, ok ? "true" : "false", word(h));
}

void c_result(const char* tag, int r, pthread_mutex_t* h) {
  out("%s -> %d %s word=%d\n", tag, r, strerrorname_np(r), word(h));
}

timespec plus_20ms(timespec t) {
  t.tv_nsec += 20000000;
  if (t.tv_nsec >= 1000000000) {
    t.tv_nsec -= 1000000000;
    ++t.tv_sec;
  }
  return t;
}

void contender() {
  pthread_mutex_t* h = m.native_handle();
  pthread_mutex_t* rh = rm.native_handle();
  stamp s;
  timespec d;

  mark("M1 try_lock_for(20ms)", h);
  cpp_result("M1", m.try_lock_for(milliseconds(20)), h);

  mark("M2 try_lock_until(steady+20ms)", h);
  cpp_result("M2", m.try_lock_until(steady_clock::now() + milliseconds(20)), h);

  mark("M3 try_lock_until(system+20ms)", h);
  cpp_result("M3", m.try_lock_until(system_clock::now() + milliseconds(20)), h);

  mark("M4 try_lock_until(my_clock+20ms)", h);
  cpp_result("M4", m.try_lock_until(my_clock::now() + milliseconds(20)), h);

  s = mark("M5 timedlock(real+20ms)", h);
  d = plus_20ms(s.real);
  c_result("M5", pthread_mutex_timedlock(h, &d), h);

  s = mark("M6 clocklock(MONOTONIC,mono+20ms)", h);
  d = plus_20ms(s.mono);
  c_result("M6", pthread_mutex_clocklock(h, CLOCK_MONOTONIC, &d), h);

  s = mark("M7 clocklock(REALTIME,real+20ms)", h);
  d = plus_20ms(s.real);
  c_result("M7", pthread_mutex_clocklock(h, CLOCK_REALTIME, &d), h);

  mark("M8 try_lock_for(0ms)", h);
  cpp_result("M8", m.try_lock_for(milliseconds(0)), h);

  mark("M9 rm.try_lock_for(20ms)", rh);
  cpp_result("M9", rm.try_lock_for(milliseconds(20)), rh);

  char c = 1;
  [[maybe_unused]] ssize_t r = write(done_pipe[1], &c, 1);
}

int main() {
  show_layout<std::mutex>("std::mutex");
  show_layout<std::timed_mutex>("std::timed_mutex");
  show_layout<std::recursive_mutex>("std::recursive_mutex");
  show_layout<std::recursive_timed_mutex>("std::recursive_timed_mutex");

  [[maybe_unused]] int p = pipe(done_pipe);
  m.lock();
  rm.lock();
  out("main holds m (word at %p) and rm (word at %p)\n",
      static_cast<void*>(&m.native_handle()->__data.__lock),
      static_cast<void*>(&rm.native_handle()->__data.__lock));
  // Detached and joined through a pipe, so no join futex shows in the trace.
  std::thread(contender).detach();
  char c;
  [[maybe_unused]] ssize_t r = read(done_pipe[0], &c, 1);

  out("main unlocks m then rm\n");
  m.unlock();
  rm.unlock();
  out("end\n");
}
```

</details>

<details>
<summary>Code (deadline.py)</summary>

```python
# Pairs every marker in strace logs of timed_path or kind_path with the futex
# calls that follow it, and prints deadline - (marker clock + timeout) in
# microseconds.
# Run: python3 deadline.py trace.1 trace.2 trace.3
import re
import sys

marker_re = re.compile(r'write\(1, "([A-Z]\d) .*?(\d+)ms\) mono=(\d+)\.(\d+) '
                       r'real=(\d+)\.(\d+) word=(\w+)')
futex_re = re.compile(r'futex\(0x[0-9a-f]+, (\S+), (?:\d+, )?\{tv_sec=(\d+), '
                      r'tv_nsec=(\d+)\}.*\) += (-1 \w+|\d+)')
result_re = re.compile(r'write\(1, "([A-Z]\d) -> .* word=(\w+)')
lock_pi_ops = ('FUTEX_LOCK_PI', 'FUTEX_LOCK_PI_PRIVATE')


def clock_of(op):
    # FUTEX_LOCK_PI has no clock bit and always uses CLOCK_REALTIME.
    if 'CLOCK_REALTIME' in op or op in lock_pi_ops:
        return 'real'
    return 'mono'


def word_shape(w):
    v = int(w, 0)
    if v <= 2:
        return str(v)
    return ('WAITERS|' if v & 0x80000000 else '') + 'tid'


def parse(path):
    calls = {}
    cur = None
    for line in open(path):
        if mk := marker_re.search(line):
            name, ms = mk.group(1), int(mk.group(2))
            mono = int(mk.group(3)) * 10**9 + int(mk.group(4))
            real = int(mk.group(5)) * 10**9 + int(mk.group(6))
            cur = {'ms': ms, 'mono': mono, 'real': real,
                   'before': mk.group(7), 'futex': []}
            calls[name] = cur
        elif fx := futex_re.search(line):
            if cur is not None:
                ns = int(fx.group(2)) * 10**9 + int(fx.group(3))
                cur['futex'].append((fx.group(1), ns, fx.group(4)))
        elif rs := result_re.search(line):
            cur['after'] = rs.group(2)
            cur = None
    return calls


runs = [parse(p) for p in sys.argv[1:]]
for name in runs[0]:
    shape = set()
    diffs = []
    for calls in runs:
        c = calls[name]
        op, ns, ret = c['futex'][0]
        base = c[clock_of(op)]
        diffs.append((ns - base - c['ms'] * 10**6) / 1000)
        shape.add((op, len(c['futex']), ret, word_shape(c['before']),
                   word_shape(c['after'])))
    op, n, ret, before, after = shape.pop()
    print(f'{name} {op.replace("FUTEX_", ""):34} calls={n} {ret[3:]}'
          f' word {before}->{after} | {clock_of(op)}+{runs[0][name]["ms"]}ms +',
          ' '.join(f'{d:5.1f}' for d in diffs), 'us |',
          'same in all runs' if not shape else 'RUNS DIFFER')
```

</details>

<details>
<summary>Code (tm_only.cpp)</summary>

```cpp
// Only the <mutex> templates, no direct pthread calls: which pthread_mutex
// functions does the binary import? Build and inspect:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread tm_only.cpp -o /tmp/tm_only
//   nm -D /tmp/tm_only | grep pthread_mutex
#include <chrono>
#include <mutex>

std::timed_mutex m;

int main() {
  bool a = m.try_lock_for(std::chrono::milliseconds(1));
  bool b = m.try_lock_until(std::chrono::system_clock::now());
  return a + b;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread ./timed_path.cpp -o /tmp/timed_path
for r in 1 2 3; do strace -f -qq -s 100 -e trace=futex,write -o trace.$r /tmp/timed_path > /dev/null; done
cat trace.1
# -> 789039 write(1, "std::mutex                  sizeof=40 alignof=8 kind=0\n", 55) = 55
# -> 789039 write(1, "std::timed_mutex            sizeof=40 alignof=8 kind=0\n", 55) = 55
# -> 789039 write(1, "std::recursive_mutex        sizeof=40 alignof=8 kind=1\n", 55) = 55
# -> 789039 write(1, "std::recursive_timed_mutex  sizeof=40 alignof=8 kind=1\n", 55) = 55
# -> 789039 write(1, "main holds m (word at 0x5ef2953cb0a0) and rm (word at 0x5ef2953cb020)\n", 70) = 70
# -> 789040 write(1, "M1 try_lock_for(20ms) mono=27694.722315397 real=1798054856.611982179 word=1\n", 76) = 76
# -> 789040 futex(0x5ef2953cb0a0, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=27694, tv_nsec=742404732}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 789040 write(1, "M1 -> false word=2\n", 19) = 19
# -> 789040 write(1, "M2 try_lock_until(steady+20ms) mono=27694.743172605 real=1798054856.632839358 word=2\n", 85) = 85
# -> 789040 futex(0x5ef2953cb0a0, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=27694, tv_nsec=763545039}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 789040 write(1, "M2 -> false word=2\n", 19) = 19
# -> 789040 write(1, "M3 try_lock_until(system+20ms) mono=27694.763983511 real=1798054856.653650265 word=2\n", 85) = 85
# -> 789040 futex(0x5ef2953cb0a0, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 2, {tv_sec=1798054856, tv_nsec=673920839}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 789040 write(1, "M3 -> false word=2\n", 19) = 19
# -> 789040 write(1, "M4 try_lock_until(my_clock+20ms) mono=27694.784845980 real=1798054856.674512734 word=2\n", 87) = 87
# -> 789040 futex(0x5ef2953cb0a0, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=27694, tv_nsec=805245378}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 789040 write(1, "M4 -> false word=2\n", 19) = 19
# -> 789040 write(1, "M5 timedlock(real+20ms) mono=27694.806116200 real=1798054856.695782962 word=2\n", 78) = 78
# -> 789040 futex(0x5ef2953cb0a0, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 2, {tv_sec=1798054856, tv_nsec=715782962}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 789040 write(1, "M5 -> 110 ETIMEDOUT word=2\n", 27) = 27
# -> 789040 write(1, "M6 clocklock(MONOTONIC,mono+20ms) mono=27694.826794394 real=1798054856.716461172 word=2\n", 88) = 88
# -> 789040 futex(0x5ef2953cb0a0, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=27694, tv_nsec=846794394}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 789040 write(1, "M6 -> 110 ETIMEDOUT word=2\n", 27) = 27
# -> 789040 write(1, "M7 clocklock(REALTIME,real+20ms) mono=27694.847414377 real=1798054856.737081131 word=2\n", 87) = 87
# -> 789040 futex(0x5ef2953cb0a0, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 2, {tv_sec=1798054856, tv_nsec=757081131}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 789040 write(1, "M7 -> 110 ETIMEDOUT word=2\n", 27) = 27
# -> 789040 write(1, "M8 try_lock_for(0ms) mono=27694.868333759 real=1798054856.758000531 word=2\n", 75) = 75
# -> 789040 futex(0x5ef2953cb0a0, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=27694, tv_nsec=868502126}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 789040 write(1, "M8 -> false word=2\n", 19) = 19
# -> 789040 write(1, "M9 rm.try_lock_for(20ms) mono=27694.868967663 real=1798054856.758634444 word=1\n", 79) = 79
# -> 789040 futex(0x5ef2953cb020, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=27694, tv_nsec=889053534}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 789040 write(1, "M9 -> false word=2\n", 19) = 19
# -> 789040 write(4, "\1", 1)                = 1
# -> 789039 write(1, "main unlocks m then rm\n", 23) = 23
# -> 789039 futex(0x5ef2953cb0a0, FUTEX_WAKE_PRIVATE, 1) = 0
# -> 789039 futex(0x5ef2953cb020, FUTEX_WAKE_PRIVATE, 1) = 0
# -> 789039 write(1, "end\n", 4)             = 4
python3 deadline.py trace.1 trace.2 trace.3
# -> M1 WAIT_BITSET_PRIVATE                calls=1 ETIMEDOUT word 1->2 | mono+20ms +  89.3  99.1 112.9 us | same in all runs
# -> M2 WAIT_BITSET_PRIVATE                calls=1 ETIMEDOUT word 2->2 | mono+20ms + 372.4  65.8  36.4 us | same in all runs
# -> M3 WAIT_BITSET_PRIVATE|CLOCK_REALTIME calls=1 ETIMEDOUT word 2->2 | real+20ms + 270.6  43.9  32.8 us | same in all runs
# -> M4 WAIT_BITSET_PRIVATE                calls=1 ETIMEDOUT word 2->2 | mono+20ms + 399.4  45.2  27.8 us | same in all runs
# -> M5 WAIT_BITSET_PRIVATE|CLOCK_REALTIME calls=1 ETIMEDOUT word 2->2 | real+20ms +   0.0   0.0   0.0 us | same in all runs
# -> M6 WAIT_BITSET_PRIVATE                calls=1 ETIMEDOUT word 2->2 | mono+20ms +   0.0   0.0   0.0 us | same in all runs
# -> M7 WAIT_BITSET_PRIVATE|CLOCK_REALTIME calls=1 ETIMEDOUT word 2->2 | real+20ms +   0.0   0.0   0.0 us | same in all runs
# -> M8 WAIT_BITSET_PRIVATE                calls=1 ETIMEDOUT word 2->2 | mono+0ms + 168.4  51.2 332.6 us | same in all runs
# -> M9 WAIT_BITSET_PRIVATE                calls=1 ETIMEDOUT word 1->2 | mono+20ms +  85.9 490.7  50.9 us | same in all runs
grep -c "FUTEX_WAKE_PRIVATE, 1) = 0" trace.1 trace.2 trace.3
# -> trace.1:2
# -> trace.2:2
# -> trace.3:2
strace -f -qq -e trace=futex -e raw=futex -o raw.1 /tmp/timed_path > /dev/null
cat raw.1
# -> 789084 futex(0x6524d97020a0, 0x89, 0x2, 0x75ac7f3ffdd0, 0, 0xffffffff) = -1 ETIMEDOUT (Connection timed out)
# -> 789084 futex(0x6524d97020a0, 0x89, 0x2, 0x75ac7f3ffdd0, 0, 0xffffffff) = -1 ETIMEDOUT (Connection timed out)
# -> 789084 futex(0x6524d97020a0, 0x189, 0x2, 0x75ac7f3ffdd0, 0, 0xffffffff) = -1 ETIMEDOUT (Connection timed out)
# -> 789084 futex(0x6524d97020a0, 0x89, 0x2, 0x75ac7f3ffdd0, 0, 0xffffffff) = -1 ETIMEDOUT (Connection timed out)
# -> 789084 futex(0x6524d97020a0, 0x189, 0x2, 0x75ac7f3ffda0, 0, 0xffffffff) = -1 ETIMEDOUT (Connection timed out)
# -> 789084 futex(0x6524d97020a0, 0x89, 0x2, 0x75ac7f3ffda0, 0, 0xffffffff) = -1 ETIMEDOUT (Connection timed out)
# -> 789084 futex(0x6524d97020a0, 0x189, 0x2, 0x75ac7f3ffda0, 0, 0xffffffff) = -1 ETIMEDOUT (Connection timed out)
# -> 789084 futex(0x6524d97020a0, 0x89, 0x2, 0x75ac7f3ffdd0, 0, 0xffffffff) = -1 ETIMEDOUT (Connection timed out)
# -> 789084 futex(0x6524d9702020, 0x89, 0x2, 0x75ac7f3ffdd0, 0, 0xffffffff) = -1 ETIMEDOUT (Connection timed out)
# -> 789083 futex(0x6524d97020a0, 0x81, 0x1, 0, 0, 0x7ffc79c8fbf0) = 0
# -> 789083 futex(0x6524d9702020, 0x81, 0x1, 0, 0, 0x7ffc79c8fbf0) = 0
g++ -std=c++17 -O2 -Wall -Wextra -pthread ./tm_only.cpp -o /tmp/tm_only
nm -D /tmp/tm_only | grep pthread_mutex
# ->                  U pthread_mutex_clocklock@GLIBC_2.34
# ->                  U pthread_mutex_timedlock@GLIBC_2.34
grep -n "_GLIBCXX_USE_PTHREAD_MUTEX_CLOCKLOCK\|_GTHREAD_USE_MUTEX_TIMEDLOCK" /usr/include/x86_64-linux-gnu/c++/11/bits/c++config.h
# -> 1749:#define _GLIBCXX_USE_PTHREAD_MUTEX_CLOCKLOCK 1
# -> 1809:#define _GTHREAD_USE_MUTEX_TIMEDLOCK 1
```

</details>

Kết quả:

- **Bốn kiểu mutex đều là `pthread_mutex_t` 40 byte, căn 8.** `kind` là 0 cho `std::mutex` và `std::timed_mutex`, là 1 cho hai lớp đệ quy. `std::timed_mutex` không lớn hơn `std::mutex`. Hai kiểu chỉ khác nhau ở các hàm thành viên.
- **Mỗi lần khóa có hẹn giờ là đúng một system call.** Đó là `FUTEX_WAIT_BITSET_PRIVATE` với giá trị mong đợi 2 và một thời điểm tuyệt đối, kết quả `ETIMEDOUT`. Script ghép in `calls=1` cho cả chín lần, giống nhau ở ba lần chạy.
- **Cờ `FUTEX_CLOCK_REALTIME` chỉ có ở M3, M5 và M7.** Đó là `try_lock_until` theo `system_clock`, `pthread_mutex_timedlock`, và `pthread_mutex_clocklock` với `CLOCK_REALTIME`. Hạn chót của ba lần này là giờ Unix (`tv_sec=1798054856`). Sáu lần còn lại có hạn chót là số giây từ lúc máy khởi động (`tv_sec=27694`). `try_lock_for` (M1, M8, M9) và `my_clock` (M4) cùng đi đường của `steady_clock`.
- **Dạng số của op cho thấy từng cờ.** Lần chạy với `-e raw=futex` in op 0x89 và 0x189. 0x89 = 9 (`FUTEX_WAIT_BITSET`) + 128 (`FUTEX_PRIVATE_FLAG`), còn 0x189 thêm 256 (`FUTEX_CLOCK_REALTIME`). Đối số cuối 0xffffffff là `FUTEX_BITSET_MATCH_ANY`.
- **Hạn chót bằng giờ gọi cộng khoảng chờ.** Với M5, M6, M7, chương trình tự tính hạn chót từ giờ của dòng đánh dấu, và script ghép in `+ 0.0 us`. Với các lời gọi C++, hạn chót trong system call muộn hơn giờ của dòng đánh dấu cộng 20 ms từ 27.8 tới 490.7 µs. libstdc++ tự đọc đồng hồ sau dòng đánh dấu, và strace dừng thread ở mỗi lần `write`. Phần lớn độ lệch này là của strace: không có strace, libstdc++ đọc giờ sau dòng đánh dấu chỉ vài µs (mục 5.1).
- **M8 `try_lock_for(0ms)` cũng vào kernel.** Hạn chót của nó là giờ libstdc++ vừa đọc (`mono+0ms`), và nó hết hạn như các lần khác. Mục 5.3 đo nó mất bao lâu.
- **M4 chỉ có một system call.** Vòng của đồng hồ khác chạy một lượt, vì sau lần hết hạn đầu, `my_clock` đã qua hạn chót.
- **Futex word lên 2 và ở lại 2.** Word là 1 khi chỉ có chủ giữ mutex. Lần chờ đầu (M1 với `m`, M9 với `rm`) đổi nó thành 2. Thread bỏ cuộc không hạ word về 1, vì nó không biết còn ai khác đang chờ. Khi thread chính unlock, nó thấy 2 nên gọi `FUTEX_WAKE_PRIVATE`, dù không còn ai chờ. Kernel trả 0, tức không đánh thức thread nào. `grep -c` đếm hai lời gọi như vậy mỗi lần chạy, một cho `m` và một cho `rm`.
- **Code của template nằm trong chương trình.** `nm -D` cho thấy binary chỉ dùng `<mutex>` vẫn tự gọi `pthread_mutex_clocklock` và `pthread_mutex_timedlock`. glibc 2.35 xuất hai hàm này trong `libc` với phiên bản `GLIBC_2.34`. Bản cũ trong `libpthread` được giữ để tương thích: `pthread_mutex_clocklock` với phiên bản `GLIBC_2.30` ([`pthread_mutex_timedlock.c`, dòng 597-602](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L597-L602)), `pthread_mutex_timedlock` với phiên bản `GLIBC_2.2` ([dòng 627-637](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L627-L637)).
- **Hai macro của libstdc++ đều bật.** `_GLIBCXX_USE_PTHREAD_MUTEX_CLOCKLOCK` và `_GTHREAD_USE_MUTEX_TIMEDLOCK` cùng là 1 trong `c++config.h` của Ubuntu 22.04.

### 3.5. Mutex dùng chung và mutex PI

Loại mutex đổi op của futex. Chương trình dưới đây khởi tạo ba `pthread_mutex_t`: một mutex thường dùng chung giữa các process (`PTHREAD_PROCESS_SHARED`), một mutex kế thừa ưu tiên (priority inheritance, PI), và một mutex PI dùng chung. Một thread giữ cả ba. Thread chính gọi hai lần khóa có hẹn giờ 20 ms trên mỗi mutex: `pthread_mutex_timedlock`, rồi `pthread_mutex_clocklock` với `CLOCK_MONOTONIC`. S1 và S2 là hai lần gọi trên mutex dùng chung, P1 và P2 trên mutex PI, Q1 và Q2 trên mutex PI dùng chung. Số 1 là `pthread_mutex_timedlock`, số 2 là `pthread_mutex_clocklock`. Output dùng lại script ghép của mục 3.4:

<details>
<summary>Code (kind_path.cpp)</summary>

```cpp
// Shows how the mutex kind changes the futex operation of a failing timed
// lock: process-shared and priority-inheritance mutexes held by another
// thread. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread kind_path.cpp -o /tmp/kind_path
//   strace -f -qq -s 100 -e trace=futex,write -o ktrace.1 /tmp/kind_path > /dev/null
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>

struct stamp {
  timespec mono;
  timespec real;
};

pthread_mutex_t shared_mx;
pthread_mutex_t pi_mx;
pthread_mutex_t pi_shared_mx;
int held_pipe[2];
int done_pipe[2];
pid_t holder_tid;

void out(const char* fmt, ...) {
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  [[maybe_unused]] ssize_t r = write(1, buf, n);
}

unsigned word(pthread_mutex_t* h) {
  return __atomic_load_n(&h->__data.__lock, __ATOMIC_RELAXED);
}

void init(pthread_mutex_t* h, int pshared, int protocol) {
  pthread_mutexattr_t a;
  pthread_mutexattr_init(&a);
  pthread_mutexattr_setpshared(&a, pshared);
  pthread_mutexattr_setprotocol(&a, protocol);
  pthread_mutex_init(h, &a);
  pthread_mutexattr_destroy(&a);
}

stamp mark(const char* name, pthread_mutex_t* h) {
  stamp s;
  clock_gettime(CLOCK_MONOTONIC, &s.mono);
  clock_gettime(CLOCK_REALTIME, &s.real);
  out("%s mono=%ld.%09ld real=%ld.%09ld word=0x%08x\n", name, s.mono.tv_sec,
      s.mono.tv_nsec, s.real.tv_sec, s.real.tv_nsec, word(h));
  return s;
}

void result(const char* tag, int r, pthread_mutex_t* h) {
  out("%s -> %d %s word=0x%08x\n", tag, r, strerrorname_np(r), word(h));
}

timespec plus_20ms(timespec t) {
  t.tv_nsec += 20000000;
  if (t.tv_nsec >= 1000000000) {
    t.tv_nsec -= 1000000000;
    ++t.tv_sec;
  }
  return t;
}

void* holder(void*) {
  holder_tid = gettid();
  pthread_mutex_lock(&shared_mx);
  pthread_mutex_lock(&pi_mx);
  pthread_mutex_lock(&pi_shared_mx);
  char c = 1;
  [[maybe_unused]] ssize_t r = write(held_pipe[1], &c, 1);
  r = read(done_pipe[0], &c, 1);
  out("holder unlocks the three mutexes\n");
  pthread_mutex_unlock(&shared_mx);
  pthread_mutex_unlock(&pi_mx);
  pthread_mutex_unlock(&pi_shared_mx);
  r = write(held_pipe[1], &c, 1);
  return nullptr;
}

void timed_pair(const char* tag_timed, const char* tag_clock,
                pthread_mutex_t* h) {
  char name[64];
  snprintf(name, sizeof name, "%s timedlock(real+20ms)", tag_timed);
  stamp s = mark(name, h);
  timespec d = plus_20ms(s.real);
  result(tag_timed, pthread_mutex_timedlock(h, &d), h);

  snprintf(name, sizeof name, "%s clocklock(MONOTONIC,mono+20ms)", tag_clock);
  s = mark(name, h);
  d = plus_20ms(s.mono);
  result(tag_clock, pthread_mutex_clocklock(h, CLOCK_MONOTONIC, &d), h);
}

int main() {
  init(&shared_mx, PTHREAD_PROCESS_SHARED, PTHREAD_PRIO_NONE);
  init(&pi_mx, PTHREAD_PROCESS_PRIVATE, PTHREAD_PRIO_INHERIT);
  init(&pi_shared_mx, PTHREAD_PROCESS_SHARED, PTHREAD_PRIO_INHERIT);
  [[maybe_unused]] int p = pipe(held_pipe);
  p = pipe(done_pipe);

  pthread_t t;
  pthread_create(&t, nullptr, holder, nullptr);
  char c;
  [[maybe_unused]] ssize_t r = read(held_pipe[0], &c, 1);
  out("holder tid=%d (0x%08x); kind: shared=%d pi=%d pi_shared=%d\n",
      holder_tid, holder_tid, shared_mx.__data.__kind, pi_mx.__data.__kind,
      pi_shared_mx.__data.__kind);
  out("words at shared=%p pi=%p pi_shared=%p\n",
      static_cast<void*>(&shared_mx.__data.__lock),
      static_cast<void*>(&pi_mx.__data.__lock),
      static_cast<void*>(&pi_shared_mx.__data.__lock));

  timed_pair("S1", "S2", &shared_mx);
  timed_pair("P1", "P2", &pi_mx);
  timed_pair("Q1", "Q2", &pi_shared_mx);

  r = write(done_pipe[1], &c, 1);
  r = read(held_pipe[0], &c, 1);
  out("after unlock: shared=0x%08x pi=0x%08x pi_shared=0x%08x\n",
      word(&shared_mx), word(&pi_mx), word(&pi_shared_mx));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread ./kind_path.cpp -o /tmp/kind_path
for r in 1 2 3; do strace -f -qq -s 100 -e trace=futex,write -o ktrace.$r /tmp/kind_path > /dev/null; done
cat ktrace.1
# -> 789133 futex(0x7ffe17ffaf34, FUTEX_UNLOCK_PI_PRIVATE) = -1 EPERM (Operation not permitted)
# -> 789134 write(4, "\1", 1)                = 1
# -> 789133 write(1, "holder tid=789134 (0x000c0a8e); kind: shared=128 pi=32 pi_shared=160\n", 69) = 69
# -> 789133 write(1, "words at shared=0x5c0a862f00e0 pi=0x5c0a862f00a0 pi_shared=0x5c0a862f0060\n", 74) = 74
# -> 789133 write(1, "S1 timedlock(real+20ms) mono=27695.766952107 real=1798054857.656618923 word=0x00000001\n", 87) = 87
# -> 789133 futex(0x5c0a862f00e0, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 2, {tv_sec=1798054857, tv_nsec=676618923}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 789133 write(1, "S1 -> 110 ETIMEDOUT word=0x00000002\n", 36) = 36
# -> 789133 write(1, "S2 clocklock(MONOTONIC,mono+20ms) mono=27695.787113708 real=1798054857.676780477 word=0x00000002\n", 97) = 97
# -> 789133 futex(0x5c0a862f00e0, FUTEX_WAIT_BITSET, 2, {tv_sec=27695, tv_nsec=807113708}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 789133 write(1, "S2 -> 110 ETIMEDOUT word=0x00000002\n", 36) = 36
# -> 789133 write(1, "P1 timedlock(real+20ms) mono=27695.807244777 real=1798054857.696911498 word=0x000c0a8e\n", 87) = 87
# -> 789133 futex(0x5c0a862f00a0, FUTEX_LOCK_PI_PRIVATE, {tv_sec=1798054857, tv_nsec=716911498}) = -1 ETIMEDOUT (Connection timed out)
# -> 789133 write(1, "P1 -> 110 ETIMEDOUT word=0x800c0a8e\n", 36) = 36
# -> 789133 write(1, "P2 clocklock(MONOTONIC,mono+20ms) mono=27695.827469166 real=1798054857.717135903 word=0x800c0a8e\n", 97) = 97
# -> 789133 futex(0x5c0a862f00a0, FUTEX_LOCK_PI2_PRIVATE, {tv_sec=27695, tv_nsec=847469166}) = -1 ETIMEDOUT (Connection timed out)
# -> 789133 write(1, "P2 -> 110 ETIMEDOUT word=0x800c0a8e\n", 36) = 36
# -> 789133 write(1, "Q1 timedlock(real+20ms) mono=27695.847577571 real=1798054857.737244279 word=0x000c0a8e\n", 87) = 87
# -> 789133 futex(0x5c0a862f0060, FUTEX_LOCK_PI, {tv_sec=1798054857, tv_nsec=757244279}) = -1 ETIMEDOUT (Connection timed out)
# -> 789133 write(1, "Q1 -> 110 ETIMEDOUT word=0x800c0a8e\n", 36) = 36
# -> 789133 write(1, "Q2 clocklock(MONOTONIC,mono+20ms) mono=27695.867647924 real=1798054857.757314643 word=0x800c0a8e\n", 97) = 97
# -> 789133 futex(0x5c0a862f0060, FUTEX_LOCK_PI2, {tv_sec=27695, tv_nsec=887647924}) = -1 ETIMEDOUT (Connection timed out)
# -> 789133 write(1, "Q2 -> 110 ETIMEDOUT word=0x800c0a8e\n", 36) = 36
# -> 789133 write(6, "\1", 1)                = 1
# -> 789134 write(1, "holder unlocks the three mutexes\n", 33) = 33
# -> 789134 futex(0x5c0a862f00e0, FUTEX_WAKE, 1) = 0
# -> 789134 futex(0x5c0a862f00a0, FUTEX_UNLOCK_PI_PRIVATE) = 0
# -> 789134 futex(0x5c0a862f0060, FUTEX_UNLOCK_PI) = 0
# -> 789134 write(4, "\1", 1)                = 1
# -> 789133 write(1, "after unlock: shared=0x00000000 pi=0x00000000 pi_shared=0x00000000\n", 67) = 67
python3 deadline.py ktrace.1 ktrace.2 ktrace.3
# -> S1 WAIT_BITSET|CLOCK_REALTIME         calls=1 ETIMEDOUT word 1->2 | real+20ms +   0.0   0.0   0.0 us | same in all runs
# -> S2 WAIT_BITSET                        calls=1 ETIMEDOUT word 2->2 | mono+20ms +   0.0   0.0   0.0 us | same in all runs
# -> P1 LOCK_PI_PRIVATE                    calls=1 ETIMEDOUT word tid->WAITERS|tid | real+20ms +   0.0   0.0   0.0 us | same in all runs
# -> P2 LOCK_PI2_PRIVATE                   calls=1 ETIMEDOUT word WAITERS|tid->WAITERS|tid | mono+20ms +   0.0   0.0   0.0 us | same in all runs
# -> Q1 LOCK_PI                            calls=1 ETIMEDOUT word tid->WAITERS|tid | real+20ms +   0.0   0.0   0.0 us | same in all runs
# -> Q2 LOCK_PI2                           calls=1 ETIMEDOUT word WAITERS|tid->WAITERS|tid | mono+20ms +   0.0   0.0   0.0 us | same in all runs
grep -c "FUTEX_UNLOCK_PI.*) = 0\|FUTEX_WAKE, 1) = 0" ktrace.1 ktrace.2 ktrace.3
# -> ktrace.1:3
# -> ktrace.2:3
# -> ktrace.3:3
strace -f -qq -e trace=futex -e raw=futex -o kraw.1 /tmp/kind_path > /dev/null
cat kraw.1
# -> 789185 futex(0x7ffecc1b3bc4, 0x87, 0, 0, 0x78ff53651f10, 0x78ff5367a040) = -1 EPERM (Operation not permitted)
# -> 789185 futex(0x653df63a20e0, 0x109, 0x2, 0x7ffecc1b3b80, 0, 0xffffffff) = -1 ETIMEDOUT (Connection timed out)
# -> 789185 futex(0x653df63a20e0, 0x9, 0x2, 0x7ffecc1b3b80, 0, 0xffffffff) = -1 ETIMEDOUT (Connection timed out)
# -> 789185 futex(0x653df63a20a0, 0x86, 0, 0x7ffecc1b3b80, 0, 0) = -1 ETIMEDOUT (Connection timed out)
# -> 789185 futex(0x653df63a20a0, 0x8d, 0, 0x7ffecc1b3b80, 0x1, 0) = -1 ETIMEDOUT (Connection timed out)
# -> 789185 futex(0x653df63a2060, 0x6, 0, 0x7ffecc1b3b80, 0, 0) = -1 ETIMEDOUT (Connection timed out)
# -> 789185 futex(0x653df63a2060, 0xd, 0, 0x7ffecc1b3b80, 0x1, 0) = -1 ETIMEDOUT (Connection timed out)
# -> 789186 futex(0x653df63a20e0, 0x1, 0x1, 0, 0, 0x78ff533ffc00) = 0
# -> 789186 futex(0x653df63a20a0, 0x87, 0, 0, 0x653df63a20a0, 0x78ff533ffc00) = 0
# -> 789186 futex(0x653df63a2060, 0x7, 0, 0, 0x653df63a2060, 0x78ff533ffc00) = 0
```

</details>

Kết quả:

- **`kind` ghép loại mutex với các cờ.** Dòng `holder` in `kind` 128, 32 và 160. 128 là `PTHREAD_MUTEX_PSHARED_BIT`, bit của mutex dùng chung ([`pthreadP.h`, dòng 116](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L116)). 32 là `PTHREAD_MUTEX_PRIO_INHERIT_NP` ([dòng 82](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L82)). 160 là 128 + 32.
- **Mutex dùng chung không có cờ private.** S1 là `FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME` (0x109) và S2 là `FUTEX_WAIT_BITSET` (0x9). Cờ private chỉ được thêm khi mutex không dùng chung ([`futex-internal.c`, dòng 84](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L84)). Mọi thứ khác giống mục 3.4: một system call, giá trị mong đợi 2, word từ 1 lên 2. Lý do kernel cần biết futex có dùng chung không nằm ở mục 4.1 của [process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md).
- **Mutex PI dùng hai op khác nhau.** glibc gọi `__futex_lock_pi64` cho mutex PI ([`pthread_mutex_timedlock.c`, dòng 361-367](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L361-L367)). `pthread_mutex_timedlock` thành `FUTEX_LOCK_PI_PRIVATE` (0x86). Op này không có cờ chọn đồng hồ, và kernel luôn đo hạn chót của nó bằng `CLOCK_REALTIME` ([`syscalls.c`, dòng 114-115](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/syscalls.c#L114-L115)). `pthread_mutex_clocklock` với `CLOCK_MONOTONIC` thành `FUTEX_LOCK_PI2_PRIVATE` (0x8d). `FUTEX_LOCK_PI2` có từ Linux 5.14 và chọn được đồng hồ ([`kernel-features.h`, dòng 231-237](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/kernel-features.h#L231-L237)). Khi glibc được build để chạy cả trên kernel cũ hơn 5.14, nó chỉ dùng `FUTEX_LOCK_PI2` cho hạn chót không theo `CLOCK_REALTIME`. Comment ở đó viết: "FUTEX_LOCK_PI does not support clock selection, so for CLOCK_MONOTONIC the only option is to use FUTEX_LOCK_PI2" ([`futex-internal.c`, dòng 150-160](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L150-L160)). P1 đi `FUTEX_LOCK_PI_PRIVATE` cho thấy bản glibc của Ubuntu 22.04 đi nhánh này.
- **Futex word của mutex PI chứa TID của chủ.** Trước P1, word là `0x000c0a8e`, đúng TID 789134 của thread giữ. Sau lần chờ đầu, kernel bật bit `FUTEX_WAITERS` (0x80000000), và word thành `0x800c0a8e`. Bit này còn nguyên sau khi thread chờ bỏ cuộc, nên unlock của chủ phải vào kernel (`FUTEX_UNLOCK_PI_PRIVATE`). Cấu trúc word của mutex PI có ở mục 6.1 của [priority.md](../priority/priority.md).
- **Hai đối số cuối của `FUTEX_LOCK_PI` không có nghĩa.** Lần chạy với `-e raw=futex` in đủ sáu đối số. Với op 0x86 và 0x8d, glibc chỉ truyền bốn đối số: địa chỉ, op, 0 và hạn chót ([`futex-internal.c`, dòng 163](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L163)). Macro system call của x86-64 với bốn đối số chỉ nạp bốn thanh ghi `rdi`, `rsi`, `rdx` và `r10` ([`sysdep.h`, dòng 301-319](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/x86_64/sysdep.h#L301-L319)). Giá trị thứ năm và thứ sáu strace in ra, như `0x1`, là nội dung còn lại trong `r8` và `r9`. Kernel không đọc hai giá trị này với op PI ([`syscalls.c`, dòng 114-118](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/syscalls.c#L114-L118)).
- **Dòng đầu tiên không thuộc lần chờ nào.** `FUTEX_UNLOCK_PI_PRIVATE` trả `EPERM` là lúc glibc hỏi kernel có hỗ trợ PI không, khi khởi tạo mutex PI đầu tiên ([`pthread_mutex_init.c`, dòng 39-48](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c#L39-L48)). Chỉ `ENOSYS` mới có nghĩa là không hỗ trợ.

## 4. Đồng hồ của hạn chót

Hạn chót là một thời điểm trên một đồng hồ. Đồng hồ đó quyết định hai điều: kernel đo hạn chót bằng gì, và hạn chót có đổi theo khi giờ hệ thống bị đặt lại không. Mục này đi qua đồng hồ của từng hàm, các cách truyền sai hạn chót, và điều xảy ra khi giờ bị đặt lại trong lúc chờ.

### 4.1. Đồng hồ của từng hàm

Hạn chót của futex nằm trên một trong hai đồng hồ (mục 3.3). Trang [clock_gettime(2)](https://manpages.ubuntu.com/manpages/jammy/man2/clock_gettime.2.html) mô tả chúng như sau:

- `CLOCK_REALTIME` là giờ thực (wall-clock). Nó nhảy khi người quản trị đặt lại giờ, và đổi dần khi NTP điều chỉnh.
- `CLOCK_MONOTONIC` không đặt lại được. Trên Linux, nó đếm từ lúc máy khởi động. Nó không nhảy khi giờ hệ thống bị đặt lại, và không đếm thời gian máy ngủ (suspend).
- `CLOCK_BOOTTIME` giống `CLOCK_MONOTONIC`, nhưng đếm cả thời gian máy ngủ. Hạn chót trên `CLOCK_MONOTONIC` vì vậy không tính thời gian máy ngủ. `pthread_mutex_clocklock` cũng không nhận `CLOCK_BOOTTIME`, vì chỉ `CLOCK_REALTIME` và `CLOCK_MONOTONIC` qua được bước kiểm ở mục 3.2. Không lab nào trong note này đo một lần chờ kéo dài qua lúc máy ngủ.

Bảng dưới gom kết quả của mục 3.1 và 3.4. Cột cuối là kết quả đo ở mục 4.3:

<div align="center">

| Lời gọi | Đồng hồ của futex | Đổi theo khi giờ bị đặt lại |
|:---|:---|:---|
| `try_lock_for(d)` | `CLOCK_MONOTONIC` | Không |
| `try_lock_until(t)`, `t` của `steady_clock` | `CLOCK_MONOTONIC` | Không |
| `try_lock_until(t)`, `t` của `system_clock` | `CLOCK_REALTIME` | Có |
| `try_lock_until(t)`, `t` của đồng hồ khác | `CLOCK_MONOTONIC`, mỗi lượt chờ một hạn chót | Chỉ giữa hai lượt chờ |
| `pthread_mutex_timedlock` | `CLOCK_REALTIME` | Có |
| `pthread_mutex_clocklock(CLOCK_MONOTONIC)` | `CLOCK_MONOTONIC` | Không |
| `pthread_mutex_clocklock(CLOCK_REALTIME)` | `CLOCK_REALTIME` | Có |

</div>

Hàng cuối không được đo ở mục 4.3. Nó gửi xuống kernel đúng op của `pthread_mutex_timedlock` (M5 và M7 ở mục 3.4), nên kết quả suy ra từ hàng `pthread_mutex_timedlock`.

Chuẩn C++ đặt quy tắc cho từng loại hàm ([thread.req.timing](https://timsong-cpp.github.io/cppwp/n4861/thread.req.timing#3), đoạn 3 và 4):

- Hàm tên kết thúc bằng `_for` nhận khoảng chờ, và "Implementations should use a steady clock to measure time for these functions".
- Hàm tên kết thúc bằng `_until` đo bằng đồng hồ của time point. Nếu đồng hồ bị chỉnh tới một giờ đã qua hạn chót, hàm nên thức ngay. Nếu đồng hồ bị chỉnh tới một giờ chưa qua hạn chót, hàm không nên hết hạn trước khi `Clock::now()` tới hạn chót.
- Bản cài được trả về ở bất kỳ lúc nào trong một khoảng. Đầu khoảng là thời điểm theo quy tắc trên. Cuối khoảng là lúc một lần chờ tương đối trên một đồng hồ ổn định (steady clock) sẽ trả về, với khoảng chờ bằng hạn chót trừ lúc gọi.

POSIX nói điều tương tự cho hạn chót tuyệt đối trên `CLOCK_REALTIME`. Sau `clock_settime`, giờ mới được dùng để xét hạn chót. Hạn chót đã qua so với giờ mới thì "the time service shall expire immediately", còn lần chờ tương đối thì không bị ảnh hưởng ([clock_getres](https://pubs.opengroup.org/onlinepubs/9799919799/functions/clock_getres.html#tag_17_78_03)).

### 4.2. Hạn chót sai

Hạn chót của POSIX là một `struct timespec` tuyệt đối, nên dễ truyền sai. Chương trình dưới đây thử tám ca trên một mutex mặc định, cùng loại với `std::timed_mutex`. Sáu ca gọi `pthread_mutex_timedlock` với các hạn chót sai, một ca với hạn chót đúng để so. Ca 7 và 8 gọi `pthread_mutex_clocklock`. Ca 1 tới 7 chạy hai lần: lần đầu mutex rảnh, lần sau một thread khác đang giữ mutex. Mỗi lần in mã trả về, thời gian của lời gọi và futex word ngay sau đó. Ca 8 chờ rất lâu, nên chạy riêng dưới `timeout 2`. Các lệnh `uniq -c` đếm kết quả của ba lần chạy thêm, với thời gian làm tròn tới 10 ms:

<details>
<summary>Code</summary>

```cpp
// Shows what pthread_mutex_timedlock and pthread_mutex_clocklock return for
// wrong deadlines, on a free mutex and on a mutex another thread holds.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread deadline_mistakes.cpp -o /tmp/deadline_mistakes
//   /tmp/deadline_mistakes                    cases 1-7, free then held
//   timeout 2 /tmp/deadline_mistakes forever  case 8, held
#include <pthread.h>
#include <semaphore.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>

static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static sem_t locked, release;

static void* holder(void*) {
  pthread_mutex_lock(&mtx);
  sem_post(&locked);
  sem_wait(&release);
  pthread_mutex_unlock(&mtx);
  return nullptr;
}

static timespec now_plus_100ms(clockid_t clock) {
  timespec ts;
  clock_gettime(clock, &ts);
  ts.tv_nsec += 100000000;
  if (ts.tv_nsec >= 1000000000) {
    ts.tv_sec += 1;
    ts.tv_nsec -= 1000000000;
  }
  return ts;
}

static int run_case(int n) {
  timespec t = now_plus_100ms(CLOCK_REALTIME);
  switch (n) {
    case 1: t = {0, 100000000}; break;
    case 2: t = now_plus_100ms(CLOCK_MONOTONIC); break;
    case 3: break;
    case 4: t.tv_nsec = 1000000000; break;
    case 5: t.tv_nsec = -1; break;
    case 6: t.tv_sec = -1; break;
    case 7:
      t = now_plus_100ms(CLOCK_PROCESS_CPUTIME_ID);
      return pthread_mutex_clocklock(&mtx, CLOCK_PROCESS_CPUTIME_ID, &t);
    case 8: return pthread_mutex_clocklock(&mtx, CLOCK_MONOTONIC, &t);
  }
  return pthread_mutex_timedlock(&mtx, &t);
}

static const char* code_name(int rc) { return rc == 0 ? "0" : strerrorname_np(rc); }

static void run(int n, bool held) {
  pthread_t h;
  if (held) {
    pthread_create(&h, nullptr, holder, nullptr);
    sem_wait(&locked);
  }
  auto t0 = std::chrono::steady_clock::now();
  int rc = run_case(n);
  std::chrono::duration<double, std::milli> ms = std::chrono::steady_clock::now() - t0;
  std::printf("case %d %-5s %-9s %6.1f ms  word %d\n", n, held ? "held" : "free", code_name(rc),
              ms.count(), mtx.__data.__lock);
  if (rc == 0) pthread_mutex_unlock(&mtx);
  if (held) {
    sem_post(&release);
    pthread_join(h, nullptr);
  }
}

int main(int argc, char**) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  sem_init(&locked, 0, 0);
  sem_init(&release, 0, 0);
  timespec mono, real;
  clock_gettime(CLOCK_MONOTONIC, &mono);
  clock_gettime(CLOCK_REALTIME, &real);
  std::printf("mutex %p CLOCK_MONOTONIC %ld s CLOCK_REALTIME %ld s\n", (void*)&mtx,
              (long)mono.tv_sec, (long)real.tv_sec);
  if (argc > 1) {
    long wait_s = real.tv_sec - mono.tv_sec;
    std::printf("case 8 waits about %ld - %ld = %ld s = %.1f years\n", (long)real.tv_sec,
                (long)mono.tv_sec, wait_s, wait_s / (365.25 * 86400));
    run(8, true);
    return 0;
  }
  for (int n = 1; n <= 7; ++n) run(n, false);
  for (int n = 1; n <= 7; ++n) run(n, true);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread deadline_mistakes.cpp -o /tmp/deadline_mistakes
/tmp/deadline_mistakes
# -> mutex 0x592e9fb12080 CLOCK_MONOTONIC 27666 s CLOCK_REALTIME 1798054828 s
# -> case 1 free  0            0.0 ms  word 1
# -> case 2 free  0            0.0 ms  word 1
# -> case 3 free  0            0.0 ms  word 1
# -> case 4 free  0            0.0 ms  word 1
# -> case 5 free  0            0.0 ms  word 1
# -> case 6 free  0            0.0 ms  word 1
# -> case 7 free  EINVAL       0.0 ms  word 0
# -> case 1 held  ETIMEDOUT    0.0 ms  word 2
# -> case 2 held  ETIMEDOUT    0.0 ms  word 2
# -> case 3 held  ETIMEDOUT  100.1 ms  word 2
# -> case 4 held  EINVAL       0.0 ms  word 2
# -> case 5 held  EINVAL       0.0 ms  word 2
# -> case 6 held  ETIMEDOUT    0.0 ms  word 2
# -> case 7 held  EINVAL       0.0 ms  word 1
for i in 1 2 3; do /tmp/deadline_mistakes | awk '/^case/ {print "case", $2, $3, $4, "about", int($5 / 10 + 0.5) * 10, "ms, word", $8}'; done | sort | uniq -c
# ->       3 case 1 free 0 about 0 ms, word 1
# ->       3 case 1 held ETIMEDOUT about 0 ms, word 2
# ->       3 case 2 free 0 about 0 ms, word 1
# ->       3 case 2 held ETIMEDOUT about 0 ms, word 2
# ->       3 case 3 free 0 about 0 ms, word 1
# ->       3 case 3 held ETIMEDOUT about 100 ms, word 2
# ->       3 case 4 free 0 about 0 ms, word 1
# ->       3 case 4 held EINVAL about 0 ms, word 2
# ->       3 case 5 free 0 about 0 ms, word 1
# ->       3 case 5 held EINVAL about 0 ms, word 2
# ->       3 case 6 free 0 about 0 ms, word 1
# ->       3 case 6 held ETIMEDOUT about 0 ms, word 2
# ->       3 case 7 free EINVAL about 0 ms, word 0
# ->       3 case 7 held EINVAL about 0 ms, word 1
date -u -d @27666 '+%F %T'
# -> 1970-01-01 07:41:06
timeout 2 /tmp/deadline_mistakes forever; echo "exit status $?"
# -> mutex 0x6266d7d2b080 CLOCK_MONOTONIC 27687 s CLOCK_REALTIME 1798054849 s
# -> case 8 waits about 1798054849 - 27687 = 1798027162 s = 57.0 years
# -> exit status 124
for i in 1 2; do timeout 2 /tmp/deadline_mistakes forever > /dev/null; echo "exit status $?"; done
# -> exit status 124
# -> exit status 124
LC_ALL=C timeout 1 strace -qq -e trace=futex /tmp/deadline_mistakes forever 2>&1 | awk '/^mutex/ {a = "futex(" $2 ","} /^case 8/ || (a && index($0, a))'
# -> case 8 waits about 1798054855 - 27693 = 1798027162 s = 57.0 years
# -> futex(0x62431fc10080, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=1798054855, tv_nsec=928658715}, FUTEX_BITSET_MATCH_ANY <detached ...>
LC_ALL=C strace -T -qq -e trace=futex /tmp/deadline_mistakes 2>&1 | awk '/^mutex/ {a = "futex(" $2 ","} /^case . held/ || (a && index($0, a))'
# -> futex(0x60b6182e9080, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 2, {tv_sec=0, tv_nsec=100000000}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out) <0.000016>
# -> case 1 held  ETIMEDOUT    0.1 ms  word 2
# -> futex(0x60b6182e9080, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 2, {tv_sec=27695, tv_nsec=38878810}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out) <0.000013>
# -> case 2 held  ETIMEDOUT    0.1 ms  word 2
# -> futex(0x60b6182e9080, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 2, {tv_sec=1798054856, tv_nsec=928770947}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out) <0.100145>
# -> case 3 held  ETIMEDOUT  100.3 ms  word 2
# -> futex(0x60b6182e9080, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 2, {tv_sec=1798054857, tv_nsec=1000000000}, FUTEX_BITSET_MATCH_ANY) = -1 EINVAL (Invalid argument) <0.000008>
# -> case 4 held  EINVAL       0.0 ms  word 2
# -> futex(0x60b6182e9080, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 2, {tv_sec=1798054857, tv_nsec=18446744073709551615}, FUTEX_BITSET_MATCH_ANY) = -1 EINVAL (Invalid argument) <0.000008>
# -> case 5 held  EINVAL       0.0 ms  word 2
# -> case 6 held  ETIMEDOUT    0.0 ms  word 2
# -> case 7 held  EINVAL       0.0 ms  word 1
```

</details>

Kết quả, giống nhau ở cả bốn lần chạy:

<div align="center">

| Ca | Hạn chót | Mutex rảnh | Mutex bị giữ |
|---:|:---|:---|:---|
| 1 | Khoảng chờ `{0, 100000000}` | `0` | `ETIMEDOUT` ngay |
| 2 | Giờ `CLOCK_MONOTONIC` cộng 100 ms | `0` | `ETIMEDOUT` ngay |
| 3 | Giờ `CLOCK_REALTIME` cộng 100 ms, hạn chót đúng | `0` | `ETIMEDOUT` sau 100.1 ms |
| 4 | Như ca 3, nhưng `tv_nsec` là 1000000000 | `0` | `EINVAL` |
| 5 | Như ca 3, nhưng `tv_nsec` là -1 | `0` | `EINVAL` |
| 6 | Như ca 3, nhưng `tv_sec` là -1 | `0` | `ETIMEDOUT` ngay, không vào kernel |
| 7 | `clocklock` với `CLOCK_PROCESS_CPUTIME_ID` | `EINVAL` | `EINVAL` |
| 8 | Giờ `CLOCK_REALTIME` cộng 100 ms, cho `clocklock(CLOCK_MONOTONIC)` | Không chạy | Chờ khoảng 57 năm |

</div>

Giải thích:

- **Mutex rảnh che mọi hạn chót sai, trừ ca 7.** Ca 1 tới 6 trả 0 với word 1, tức thread đã lấy được mutex. Bước CAS đầu tiên ở mục 3.2 thành công, nên glibc không đọc hạn chót. POSIX cho phép điều này: "The validity of the abstime parameter need not be checked if the mutex can be locked immediately". Hạn chót sai vì vậy chỉ lộ ra khi có tranh chấp.
- **Ca 7 bị từ chối trước khi đụng tới mutex.** `pthread_mutex_clocklock` kiểm đồng hồ trước mọi bước khác ([`pthread_mutex_timedlock.c`, dòng 570-571](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L570-L571)). Word 0 ở lần mutex rảnh cho thấy mutex không bị lấy. Word 1 ở lần mutex bị giữ cho thấy word của chủ không bị đổi thành 2.
- **Ca 1 và 2 hết hạn ngay, không chờ 100 ms.** `{0, 100000000}` là 0.1 giây sau mốc 1970-01-01 00:00:00 UTC. Ca 2 truyền giờ `CLOCK_MONOTONIC`, tức số giây từ lúc máy khởi động. Đọc như giờ thực, 27666 s là 1970-01-01 07:41:06 (dòng `date -u`). Cả hai hạn chót đều đã qua, nên hrtimer của futex hết hạn ngay khi được bật (mục 5.1). strace ghi 0.000016 s và 0.000013 s cho hai system call này.
- **Ca 4 và 5 bị kernel trả `EINVAL`.** Với mutex mặc định, glibc không kiểm `tv_nsec`, nên giá trị hỏng đi thẳng xuống kernel. Hai dòng strace có `tv_nsec=1000000000` và `tv_nsec=18446744073709551615`. Số sau là -1 đọc như số không dấu 64 bit, tức $2^{64}-1$. `timespec64_valid` cũng so sánh `tv_nsec` như số không dấu, nên từ chối cả hai ([`time64.h`, dòng 97-99](https://github.com/torvalds/linux/blob/v6.8/include/linux/time64.h#L97-L99)).
- **Ca 6 trả `ETIMEDOUT` mà không vào kernel.** glibc chặn `tv_sec` âm trước system call: "Work around the fact that the kernel rejects negative timeout values despite them being valid" ([`futex-internal.c`, dòng 75-78](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L75-L78)). strace không có dòng nào cho ca này. Word 2 cho thấy bước 2 ở mục 3.2 đã chạy trước bước chặn đó.
- **Ca 8 chờ 57 năm.** Hạn chót là giờ `CLOCK_REALTIME`, khoảng 1.8 tỉ giây, nhưng được đo trên `CLOCK_MONOTONIC`, mới khoảng 27700 giây. Hạn chót này hợp lệ, nên không bước kiểm nào từ chối nó. Chương trình in thời gian chờ: 1798027162 s, tức 57.0 năm. Cả ba lần chạy đều bị `timeout 2` dừng, với exit status 124. strace cho thấy lời gọi còn nằm trong kernel, với op không có cờ `FUTEX_CLOCK_REALTIME`.

API C++ tránh được các lỗi này. Kiểu của time point chọn hàm glibc và đồng hồ (mục 3.1), và libstdc++ tự tách giây với nanosecond. Khi gọi thẳng POSIX, lấy hạn chót từ đúng đồng hồ của hàm, và chuẩn hóa `tv_nsec` về 0 tới 999999999 sau khi cộng, như hàm `now_plus_100ms` trong chương trình. Đường lỗi cần được test với mutex đang bị giữ, vì mutex rảnh không lộ ra hạn chót sai.

### 4.3. Chỉnh giờ hệ thống

Chương trình dưới đây cho sáu thread cùng chờ một `std::timed_mutex` mà thread chính đang giữ. Mỗi thread dùng một kiểu hạn chót:

<div align="center">

| Thread | Lời gọi | Đồng hồ của futex |
|:---|:---|:---|
| A | `try_lock_until(system_clock::now() + d)` | `CLOCK_REALTIME` |
| B | `try_lock_until(steady_clock::now() + d)` | `CLOCK_MONOTONIC` |
| C | `try_lock_for(d)` | `CLOCK_MONOTONIC` |
| D | `pthread_mutex_timedlock` | `CLOCK_REALTIME` |
| E | `pthread_mutex_clocklock` với `CLOCK_MONOTONIC` | `CLOCK_MONOTONIC` |
| F | `try_lock_until(wall_clock::now() + d)` | `CLOCK_MONOTONIC`, mỗi lượt chờ một hạn chót |

</div>

`wall_clock` đọc `system_clock` nhưng là một kiểu riêng, nên F đi overload cho đồng hồ khác (mục 3.1). Ở giây thứ 1, thread chính đặt lại `CLOCK_REALTIME` bằng `clock_settime`. Chế độ `forward` cho giờ nhanh thêm 1 giờ, với d là 10 s. Chế độ `back` cho giờ lùi 1 giờ, với d là 3 s, rồi unlock mutex ở giây thứ 6. Ở chế độ `back`, sáu thread mang tên A2 tới F2. Thread nào lấy được mutex thì unlock ngay, để thread sau lấy được. Cuối mỗi lần chạy, chương trình đặt giờ về như cũ. Dòng `realtime-monotonic` in hiệu `CLOCK_REALTIME` trừ `CLOCK_MONOTONIC`, nên chỉ đổi khi giờ thực bị đặt lại.

`clock_settime` cần quyền root, nên lab chạy trong máy ảo, và NTP tắt trong lúc chạy. Chương trình được build trong máy ảo, nên dùng libstdc++ 13 và glibc 2.39. Các dòng `grep -n` đầu Output là code libstdc++ 13 của các hàm ở mục 3.1: cùng các bước, chỉ khác số dòng. Mỗi chế độ chạy 5 lần, xen kẽ nhau. Sau đó `back` chạy thêm một lần dưới strace:

<details>
<summary>Code (clock_jump.cpp)</summary>

```cpp
// clock_jump.cpp: timed waits on a locked std::timed_mutex while
// CLOCK_REALTIME is stepped by clock_settime, then stepped back at the end.
// Needs root for clock_settime.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread clock_jump.cpp -o /tmp/clock_jump
//   sudo /tmp/clock_jump forward   # 10 s waits, realtime +1 h at 1 s
//   sudo /tmp/clock_jump back      # 3 s waits, realtime -1 h at 1 s,
//                                  # main unlocks at 6 s
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <pthread.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace std::chrono;

// Reads system_clock, but is its own type, so try_lock_until takes the
// generic (user clock) overload.
struct wall_clock {
  using duration = system_clock::duration;
  using rep = duration::rep;
  using period = duration::period;
  using time_point = std::chrono::time_point<wall_clock>;
  static constexpr bool is_steady = false;
  static time_point now() noexcept {
    return time_point(system_clock::now().time_since_epoch());
  }
};

static steady_clock::time_point t0;
static std::timed_mutex m;

static double since() {
  return duration<double>(steady_clock::now() - t0).count();
}

// CLOCK_REALTIME minus CLOCK_MONOTONIC, in seconds.
static double rt_minus_mono() {
  timespec r, mo;
  clock_gettime(CLOCK_REALTIME, &r);
  clock_gettime(CLOCK_MONOTONIC, &mo);
  return double(r.tv_sec - mo.tv_sec) + (r.tv_nsec - mo.tv_nsec) / 1e9;
}

static void step(long secs) {
  timespec t;
  clock_gettime(CLOCK_REALTIME, &t);
  t.tv_sec += secs;
  if (clock_settime(CLOCK_REALTIME, &t) != 0) {
    perror("clock_settime");
    exit(1);
  }
}

static timespec abs_in(clockid_t clk, seconds d) {
  timespec t;
  clock_gettime(clk, &t);
  t.tv_sec += d.count();
  return t;
}

static std::string pthread_result(int e) {
  return e == 0 ? "0" : strerrorname_np(e);
}

struct result {
  const char* name = "";
  char kind = 0;
  int tid = 0;
  double at = -1;
  std::string res;
  std::atomic<bool> done{false};
};

// kind: 's' = try_lock_until(system_clock), 't' = try_lock_until(steady_clock),
// 'f' = try_lock_for, 'r' = pthread_mutex_timedlock (CLOCK_REALTIME),
// 'm' = pthread_mutex_clocklock(CLOCK_MONOTONIC), 'w' = try_lock_until(wall_clock).
// A waiter that gets m unlocks it at once, so the next waiter can get it.
static void waiter(result* r, seconds d) {
  r->tid = gettid();
  bool got = false;
  if (r->kind == 's') {
    got = m.try_lock_until(system_clock::now() + d);
    r->res = got ? "true" : "false";
  } else if (r->kind == 't') {
    got = m.try_lock_until(steady_clock::now() + d);
    r->res = got ? "true" : "false";
  } else if (r->kind == 'f') {
    got = m.try_lock_for(d);
    r->res = got ? "true" : "false";
  } else if (r->kind == 'w') {
    got = m.try_lock_until(wall_clock::now() + d);
    r->res = got ? "true" : "false";
  } else if (r->kind == 'r') {
    timespec ts = abs_in(CLOCK_REALTIME, d);
    int e = pthread_mutex_timedlock(m.native_handle(), &ts);
    got = e == 0;
    r->res = pthread_result(e);
  } else {
    timespec ts = abs_in(CLOCK_MONOTONIC, d);
    int e = pthread_mutex_clocklock(m.native_handle(), CLOCK_MONOTONIC, &ts);
    got = e == 0;
    r->res = pthread_result(e);
  }
  r->at = since();
  r->done = true;
  if (got) m.unlock();
}

int main(int argc, char** argv) {
  bool fwd = argc == 2 && strcmp(argv[1], "forward") == 0;
  bool back = argc == 2 && strcmp(argv[1], "back") == 0;
  if (!fwd && !back) {
    fprintf(stderr, "usage: %s forward|back\n", argv[0]);
    return 2;
  }
  const char* names_fwd[] = {"A", "B", "C", "D", "E", "F"};
  const char* names_back[] = {"A2", "B2", "C2", "D2", "E2", "F2"};
  const char kinds[] = {'s', 't', 'f', 'r', 'm', 'w'};
  long jump = fwd ? 3600 : -3600;
  seconds d = fwd ? seconds(10) : seconds(3);

  result res[6];
  for (int i = 0; i < 6; i++) {
    res[i].name = fwd ? names_fwd[i] : names_back[i];
    res[i].kind = kinds[i];
  }
  t0 = steady_clock::now();
  m.lock();
  std::vector<std::thread> th;
  for (auto& r : res) th.emplace_back(waiter, &r, d);

  std::this_thread::sleep_until(t0 + seconds(1));
  double before = rt_minus_mono();
  step(jump);
  printf("at %6.3f s: realtime-monotonic %.6f -> %.6f s\n", since(), before,
         rt_minus_mono());
  if (back) {
    std::this_thread::sleep_until(t0 + seconds(6));
    std::string waiting;
    for (auto& r : res)
      if (!r.done) waiting += std::string(" ") + r.name;
    printf("at %6.3f s: still waiting:%s; main unlocks m\n", since(),
           waiting.c_str());
    m.unlock();
  }
  for (auto& t : th) t.join();
  if (fwd) m.unlock();
  step(-jump);
  printf("restored: realtime-monotonic %.6f s\n", rt_minus_mono());
  for (auto& r : res)
    printf("%-2s tid %d returned at %6.3f s  %s\n", r.name, r.tid, r.at,
           r.res.c_str());
  return 0;
}
```

</details>

<details>
<summary>Code (summary.py)</summary>

```python
# summary.py: median and min-max of the clock_jump lines collected by tee.
#   python3 summary.py runs.txt
import re
import sys
from collections import Counter, defaultdict

step_re = re.compile(r"at +([0-9.]+) s: realtime-monotonic ([0-9.]+) -> ([0-9.]+) s")
check_re = re.compile(r"at +([0-9.]+) s: still waiting:(.*); main unlocks m")
restore_re = re.compile(r"restored: realtime-monotonic ([0-9.]+) s")
ret_re = re.compile(r"(\w+) +tid \d+ returned at +([0-9.]+) s +(\w+)")

steps = defaultdict(list)
drift = defaultdict(list)
checks = []
rets = defaultdict(list)
kind = None
before = None
for line in open(sys.argv[1]):
    m = step_re.search(line)
    if m:
        at, before, after = float(m[1]), float(m[2]), float(m[3])
        kind = "forward" if after > before else "back"
        steps[kind].append((at, after - before))
        continue
    m = restore_re.search(line)
    if m:
        drift[kind].append((float(m[1]) - before) * 1e6)
        continue
    m = check_re.search(line)
    if m:
        checks.append((float(m[1]), m[2].strip()))
        continue
    m = ret_re.search(line)
    if m:
        rets[m[1]].append((float(m[2]), m[3]))


def mid(xs, fmt="%.3f"):
    xs = sorted(xs)
    return ("median " + fmt + " min " + fmt + " max " + fmt) % (
        xs[len(xs) // 2], xs[0], xs[-1])


for k in ("forward", "back"):
    s = steps[k]
    print("step %-7s n=%d at %s s; change %s s; restored minus before %s us" % (
        k, len(s), mid([a for a, _ in s]), mid([c for _, c in s], "%.6f"),
        mid(drift[k], "%.1f")))
print("check n=%d at %s s; still waiting: %s" % (
    len(checks), mid([a for a, _ in checks]),
    dict(Counter(w for _, w in checks))))
for name in ("A", "B", "C", "D", "E", "F", "A2", "B2", "C2", "D2", "E2", "F2"):
    r = rets[name]
    print("%-2s n=%d returned at %s s; %s" % (
        name, len(r), mid([t for t, _ in r]), dict(Counter(s for _, s in r))))
```

</details>

<details>
<summary>Output</summary>

```bash
# in the lab VM, as user lab, in its home directory
uname -r
# -> 6.8.0-147-generic
ldd --version | head -1
# -> ldd (Ubuntu GLIBC 2.39-0ubuntu8.12) 2.39
g++ --version | head -1
# -> g++ (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0
nproc
# -> 4
cut -d' ' -f1-3 /proc/loadavg
# -> 0.00 0.00 0.00
grep -nE '_M_try_lock_for\(const|using __clock = chrono::steady_clock|return _M_try_lock_until\(__clock::now|_M_try_lock_until\(const chrono::time_point<(chrono::(system|steady)_clock,|_Clock, _Duration>& __atime\))|_Derived\*>\(this\)->_M_(timedlock|clocklock)|user-supplied clock|__now = _Clock::now|__rtime = __atime - __now|if \(_M_try_lock_for\(__rtime\)\)|while \(__atime > __now\)|return !__gthread_mutex_timedlock|return !pthread_mutex_clocklock' /usr/include/c++/13/mutex | head -16
# -> 156:	_M_try_lock_for(const chrono::duration<_Rep, _Period>& __rtime)
# -> 159:	  using __clock = chrono::steady_clock;
# -> 167:	  return _M_try_lock_until(__clock::now() + __rt);
# -> 172:	_M_try_lock_until(const chrono::time_point<chrono::system_clock,
# -> 183:	  return static_cast<_Derived*>(this)->_M_timedlock(__ts);
# -> 189:	_M_try_lock_until(const chrono::time_point<chrono::steady_clock,
# -> 200:	  return static_cast<_Derived*>(this)->_M_clocklock(CLOCK_MONOTONIC,
# -> 207:	_M_try_lock_until(const chrono::time_point<_Clock, _Duration>& __atime)
# -> 212:	  // The user-supplied clock may not tick at the same rate as
# -> 215:	  auto __now = _Clock::now();
# -> 217:	    auto __rtime = __atime - __now;
# -> 218:	    if (_M_try_lock_for(__rtime))
# -> 220:	    __now = _Clock::now();
# -> 221:	  } while (__atime > __now);
# -> 293:      { return !__gthread_mutex_timedlock(&_M_mutex, &__ts); }
# -> 298:      { return !pthread_mutex_clocklock(&_M_mutex, __clockid, &__ts); }
grep -nE 'define (_GLIBCXX_USE_PTHREAD_MUTEX_CLOCKLOCK|_GTHREAD_USE_MUTEX_TIMEDLOCK)' /usr/include/x86_64-linux-gnu/c++/13/bits/c++config.h
# -> 1885:#define _GLIBCXX_USE_PTHREAD_MUTEX_CLOCKLOCK 1
# -> 1959:#define _GTHREAD_USE_MUTEX_TIMEDLOCK 1
grep -nE '^__gthread_mutex_timedlock|__gthrw_\(pthread_mutex_timedlock\) \(' /usr/include/x86_64-linux-gnu/c++/13/bits/gthr-default.h
# -> 765:__gthread_mutex_timedlock (__gthread_mutex_t *__mutex,
# -> 769:    return __gthrw_(pthread_mutex_timedlock) (__mutex, __abs_timeout);
sudo timedatectl set-ntp false && sleep 2 && timedatectl show -p NTP && systemctl is-active systemd-timesyncd
# -> NTP=no
# -> inactive
g++ -std=c++17 -O2 -Wall -Wextra -pthread clock_jump.cpp -o /tmp/clock_jump
sudo /tmp/clock_jump forward | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1798054811.108535 -> 1798058411.108530 s
# -> restored: realtime-monotonic 1798054811.108526 s
# -> A  tid 1410 returned at  1.000 s  false
# -> B  tid 1411 returned at 10.001 s  false
# -> C  tid 1412 returned at 10.001 s  false
# -> D  tid 1413 returned at  1.000 s  ETIMEDOUT
# -> E  tid 1414 returned at 10.001 s  ETIMEDOUT
# -> F  tid 1415 returned at 10.001 s  false
sudo /tmp/clock_jump back | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1798054811.108526 -> 1798051211.108520 s
# -> at  6.000 s: still waiting: A2 D2 F2; main unlocks m
# -> restored: realtime-monotonic 1798054811.108516 s
# -> A2 tid 1421 returned at  6.000 s  true
# -> B2 tid 1422 returned at  3.000 s  false
# -> C2 tid 1423 returned at  3.000 s  false
# -> D2 tid 1424 returned at  6.000 s  0
# -> E2 tid 1425 returned at  3.000 s  ETIMEDOUT
# -> F2 tid 1426 returned at  6.000 s  true
sudo /tmp/clock_jump forward | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1798054811.108516 -> 1798058411.108512 s
# -> restored: realtime-monotonic 1798054811.108509 s
# -> A  tid 1436 returned at  1.000 s  false
# -> B  tid 1437 returned at 10.000 s  false
# -> C  tid 1438 returned at 10.000 s  false
# -> D  tid 1439 returned at  1.000 s  ETIMEDOUT
# -> E  tid 1440 returned at 10.000 s  ETIMEDOUT
# -> F  tid 1441 returned at 10.000 s  false
sudo /tmp/clock_jump back | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1798054811.108509 -> 1798051211.108504 s
# -> at  6.000 s: still waiting: A2 D2 F2; main unlocks m
# -> restored: realtime-monotonic 1798054811.108501 s
# -> A2 tid 1450 returned at  6.000 s  true
# -> B2 tid 1451 returned at  3.000 s  false
# -> C2 tid 1452 returned at  3.000 s  false
# -> D2 tid 1453 returned at  6.000 s  0
# -> E2 tid 1454 returned at  3.000 s  ETIMEDOUT
# -> F2 tid 1455 returned at  6.000 s  true
sudo /tmp/clock_jump forward | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1798054811.108501 -> 1798058411.108497 s
# -> restored: realtime-monotonic 1798054811.108493 s
# -> A  tid 1468 returned at  1.000 s  false
# -> B  tid 1469 returned at 10.000 s  false
# -> C  tid 1470 returned at 10.000 s  false
# -> D  tid 1471 returned at  1.001 s  ETIMEDOUT
# -> E  tid 1472 returned at 10.000 s  ETIMEDOUT
# -> F  tid 1473 returned at 10.000 s  false
sudo /tmp/clock_jump back | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1798054811.108493 -> 1798051211.108485 s
# -> at  6.000 s: still waiting: A2 D2 F2; main unlocks m
# -> restored: realtime-monotonic 1798054811.108482 s
# -> A2 tid 1479 returned at  6.000 s  true
# -> B2 tid 1480 returned at  3.000 s  false
# -> C2 tid 1481 returned at  3.000 s  false
# -> D2 tid 1482 returned at  6.000 s  0
# -> E2 tid 1483 returned at  3.000 s  ETIMEDOUT
# -> F2 tid 1484 returned at  6.000 s  true
sudo /tmp/clock_jump forward | tee -a runs.txt
# -> at  1.001 s: realtime-monotonic 1798054811.108481 -> 1798058411.108473 s
# -> restored: realtime-monotonic 1798054811.108470 s
# -> A  tid 1494 returned at  1.001 s  false
# -> B  tid 1495 returned at 10.000 s  false
# -> C  tid 1496 returned at 10.000 s  false
# -> D  tid 1497 returned at  1.001 s  ETIMEDOUT
# -> E  tid 1498 returned at 10.000 s  ETIMEDOUT
# -> F  tid 1499 returned at 10.000 s  false
sudo /tmp/clock_jump back | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1798054811.108470 -> 1798051211.108461 s
# -> at  6.000 s: still waiting: A2 D2 F2; main unlocks m
# -> restored: realtime-monotonic 1798054811.108456 s
# -> A2 tid 1505 returned at  6.000 s  true
# -> B2 tid 1506 returned at  3.000 s  false
# -> C2 tid 1507 returned at  3.000 s  false
# -> D2 tid 1508 returned at  6.001 s  0
# -> E2 tid 1509 returned at  3.000 s  ETIMEDOUT
# -> F2 tid 1510 returned at  6.001 s  true
sudo /tmp/clock_jump forward | tee -a runs.txt
# -> at  1.001 s: realtime-monotonic 1798054811.108456 -> 1798058411.108451 s
# -> restored: realtime-monotonic 1798054811.108447 s
# -> A  tid 1520 returned at  1.001 s  false
# -> B  tid 1521 returned at 10.001 s  false
# -> C  tid 1522 returned at 10.001 s  false
# -> D  tid 1523 returned at  1.001 s  ETIMEDOUT
# -> E  tid 1524 returned at 10.001 s  ETIMEDOUT
# -> F  tid 1525 returned at 10.001 s  false
sudo /tmp/clock_jump back | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1798054811.108447 -> 1798051211.108439 s
# -> at  6.000 s: still waiting: A2 D2 F2; main unlocks m
# -> restored: realtime-monotonic 1798054811.108435 s
# -> A2 tid 1531 returned at  6.000 s  true
# -> B2 tid 1532 returned at  3.000 s  false
# -> C2 tid 1533 returned at  3.000 s  false
# -> D2 tid 1534 returned at  6.000 s  0
# -> E2 tid 1535 returned at  3.000 s  ETIMEDOUT
# -> F2 tid 1536 returned at  6.001 s  true
python3 summary.py runs.txt
# -> step forward n=5 at median 1.000 min 1.000 max 1.001 s; change median 3599.999995 min 3599.999992 max 3599.999996 s; restored minus before median -8.8 min -11.0 max -6.9 us
# -> step back    n=5 at median 1.000 min 1.000 max 1.000 s; change median -3600.000008 min -3600.000009 max -3600.000005 s; restored minus before median -11.2 min -14.1 max -8.1 us
# -> check n=5 at median 6.000 min 6.000 max 6.000 s; still waiting: {'A2 D2 F2': 5}
# -> A  n=5 returned at median 1.000 min 1.000 max 1.001 s; {'false': 5}
# -> B  n=5 returned at median 10.000 min 10.000 max 10.001 s; {'false': 5}
# -> C  n=5 returned at median 10.000 min 10.000 max 10.001 s; {'false': 5}
# -> D  n=5 returned at median 1.001 min 1.000 max 1.001 s; {'ETIMEDOUT': 5}
# -> E  n=5 returned at median 10.000 min 10.000 max 10.001 s; {'ETIMEDOUT': 5}
# -> F  n=5 returned at median 10.000 min 10.000 max 10.001 s; {'false': 5}
# -> A2 n=5 returned at median 6.000 min 6.000 max 6.000 s; {'true': 5}
# -> B2 n=5 returned at median 3.000 min 3.000 max 3.000 s; {'false': 5}
# -> C2 n=5 returned at median 3.000 min 3.000 max 3.000 s; {'false': 5}
# -> D2 n=5 returned at median 6.000 min 6.000 max 6.001 s; {'0': 5}
# -> E2 n=5 returned at median 3.000 min 3.000 max 3.000 s; {'ETIMEDOUT': 5}
# -> F2 n=5 returned at median 6.000 min 6.000 max 6.001 s; {'true': 5}
sudo strace -f -qq -e trace=futex -o trace.txt /tmp/clock_jump back
# -> at  1.002 s: realtime-monotonic 1798054811.108435 -> 1798051211.108267 s
# -> at  6.000 s: still waiting: A2 D2 F2; main unlocks m
# -> restored: realtime-monotonic 1798054811.108247 s
# -> A2 tid 1549 returned at  6.001 s  true
# -> B2 tid 1550 returned at  3.002 s  false
# -> C2 tid 1551 returned at  3.002 s  false
# -> D2 tid 1552 returned at  6.001 s  0
# -> E2 tid 1553 returned at  3.002 s  ETIMEDOUT
# -> F2 tid 1554 returned at  6.001 s  true
cat trace.txt
# -> 1548  futex(0x78b25847a7bc, FUTEX_WAKE_PRIVATE, 2147483647) = 0
# -> 1549  futex(0x62b76fa5f040, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 2, {tv_sec=1798054904, tv_nsec=924567725}, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 1550  futex(0x62b76fa5f040, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=93, tv_nsec=816718955}, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 1551  futex(0x62b76fa5f040, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=93, tv_nsec=816962399}, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 1552  futex(0x62b76fa5f040, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 2, {tv_sec=1798054904, tv_nsec=925713855}, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 1553  futex(0x62b76fa5f040, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=93, tv_nsec=817489917}, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 1554  futex(0x62b76fa5f040, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=93, tv_nsec=817653905}, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 1550  <... futex resumed>)              = -1 ETIMEDOUT (Connection timed out)
# -> 1551  <... futex resumed>)              = -1 ETIMEDOUT (Connection timed out)
# -> 1553  <... futex resumed>)              = -1 ETIMEDOUT (Connection timed out)
# -> 1554  <... futex resumed>)              = -1 ETIMEDOUT (Connection timed out)
# -> 1554  futex(0x62b76fa5f040, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=3693, tv_nsec=817821593}, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 1548  futex(0x62b76fa5f040, FUTEX_WAKE_PRIVATE, 1) = 1
# -> 1548  futex(0x78b257dff990, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 1549, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 1549  <... futex resumed>)              = 0
# -> 1549  futex(0x62b76fa5f040, FUTEX_WAKE_PRIVATE, 1 <unfinished ...>
# -> 1552  <... futex resumed>)              = 0
# -> 1549  <... futex resumed>)              = 1
# -> 1552  futex(0x62b76fa5f040, FUTEX_WAKE_PRIVATE, 1 <unfinished ...>
# -> 1554  <... futex resumed>)              = 0
# -> 1552  <... futex resumed>)              = 1
# -> 1554  futex(0x62b76fa5f040, FUTEX_WAKE_PRIVATE, 1) = 0
# -> 1548  <... futex resumed>)              = 0
sudo timedatectl set-ntp true && sleep 2 && timedatectl show -p NTP && systemctl is-active systemd-timesyncd
# -> NTP=yes
# -> active
cut -d' ' -f1-3 /proc/loadavg
# -> 0.00 0.00 0.00
```

</details>

Thời điểm trả về được đo bằng `steady_clock` từ lúc bắt đầu, là trung vị (min-max) của 5 lần chạy. Giá trị trả về giống nhau ở cả 5 lần, và thời điểm trả về lệch nhau nhiều nhất 1 ms:

<div align="center">

| Thread | Giờ nhanh thêm 1 giờ, hạn 10 s | Giờ lùi 1 giờ, hạn 3 s |
|:---|:---|:---|
| A | 1.000 s (1.000-1.001), `false` | 6.000 s (6.000-6.000), `true` |
| B | 10.000 s (10.000-10.001), `false` | 3.000 s (3.000-3.000), `false` |
| C | 10.000 s (10.000-10.001), `false` | 3.000 s (3.000-3.000), `false` |
| D | 1.001 s (1.000-1.001), `ETIMEDOUT` | 6.000 s (6.000-6.001), `0` |
| E | 10.000 s (10.000-10.001), `ETIMEDOUT` | 3.000 s (3.000-3.000), `ETIMEDOUT` |
| F | 10.000 s (10.000-10.001), `false` | 6.000 s (6.000-6.001), `true` |

</div>

Giải thích:

- **A và D đi theo giờ mới.** Khi giờ nhanh thêm 1 giờ, hạn chót 10 s của chúng đã qua gần một giờ, nên cả hai trả về ngay ở giây thứ 1. Khi giờ lùi 1 giờ, hạn chót của A2 và D2 xa thêm 1 giờ. Ở giây thứ 6, chúng vẫn chờ, như dòng `still waiting: A2 D2 F2` ở cả 5 lần. Chúng trả về lúc đó chỉ vì thread chính unlock mutex.
- **B, C và E không đổi.** Chúng trả về đúng hạn ở cả hai chế độ.
- **Cơ chế nằm ở gốc realtime của hrtimer.** Kernel giữ timer của mỗi đồng hồ trong một gốc (clock base) riêng. Gốc realtime có một độ lệch (offset) so với `CLOCK_MONOTONIC`. Kernel lấy giờ monotonic cộng offset này rồi so với mốc của từng timer ([`hrtimer.c`, dòng 1721-1758](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L1721-L1758)). `clock_settime` đi tới `do_settimeofday64`, hàm này đổi giờ thực rồi gọi `clock_was_set` ([`timekeeping.c`, dòng 1312-1345](https://github.com/torvalds/linux/blob/v6.8/kernel/time/timekeeping.c#L1312-L1345)). `clock_was_set` chọn các CPU có timer bị ảnh hưởng và gọi `retrigger_next_event` trên các CPU đó ([`hrtimer.c`, dòng 947-983](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L947-L983)). Hàm này cập nhật offset bằng `hrtimer_update_base`, rồi hẹn lại ngắt timer ([dòng 773-797](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L773-L797)). Timer có mốc nay đã qua thì chạy ngay. Timer có mốc xa thêm 1 giờ thì chờ thêm 1 giờ. Gốc monotonic không có offset nào bị đổi. Lab đo kết quả của cơ chế này, không đọc offset. Condvar có cùng cơ chế và cùng kết quả (mục 9.3 của [condition_variable.md](../../../condition_variable/condition_variable.md)).
- **F không theo giờ nhanh, nhưng theo giờ lùi.** Vòng lặp của overload cho đồng hồ khác đọc `wall_clock` ở đầu và ở cuối mỗi lượt chờ, còn mỗi lượt chờ đo bằng `CLOCK_MONOTONIC` ([`std/mutex`, dòng 200-206](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L200-L206)). Với giờ nhanh, lượt chờ đầu dài 10 s, và việc đặt giờ ở giây thứ 1 không rút ngắn nó. Hết lượt, `wall_clock` cho thấy hạn chót đã qua, nên vòng lặp trả `false` ở giây thứ 10. Với giờ lùi, lượt chờ đầu hết ở giây thứ 3. Lúc đó `wall_clock` còn cách hạn chót gần một giờ, nên vòng lặp chờ thêm một lượt. Trong lần chạy dưới strace, hai lời gọi futex của F2 (tid 1554) có hạn chót `tv_sec=93` rồi `tv_sec=3693`: lượt sau dài khoảng một giờ.
- **Với giờ nhanh, cả A, D và F đều đúng chuẩn C++.** Quy tắc thứ ba ở mục 4.1 cho hàm `_until` trả về trong một khoảng. Ở đây khoảng đó đi từ lúc đặt giờ, ở giây thứ 1, tới lúc một lần chờ 10 s trên đồng hồ ổn định trả về, ở giây thứ 10. A và D trả về ở đầu khoảng, F ở cuối khoảng.
- **Ba thread còn chờ lấy mutex lần lượt.** Trong lần chạy dưới strace, unlock của thread chính (tid 1548) đánh thức một thread (`= 1`). Thread đó lấy mutex, unlock, và đánh thức thread kế tiếp. Lần unlock cuối của F2 vẫn gọi `FUTEX_WAKE`, vì word là 2 (mục 3.4), và không đánh thức ai (`= 0`).
- **Mỗi lần đặt giờ làm `CLOCK_REALTIME` chậm đi vài µs.** `step()` đọc giờ, cộng 3600 s rồi mới đặt. Giờ mới không tính khoảng thời gian trôi qua giữa lúc đọc và lúc đặt, nên `CLOCK_REALTIME` chậm lại vài µs so với `CLOCK_MONOTONIC`. Vì vậy hiệu hai đồng hồ đổi 3599.999995 s ở `forward` và -3600.000008 s ở `back` (trung vị), không phải đúng 3600 s. Mỗi lần chạy đặt giờ hai lần, nên sau khi đặt về, hiệu hai đồng hồ nhỏ hơn lúc đầu 8.8 µs ở `forward` và 11.2 µs ở `back` (trung vị).
- **strace làm mọi mốc muộn thêm 1-2 ms.** strace dừng thread ở mỗi system call, nên lần chạy dưới strace in `1.002 s` và `3.002 s`.
- **Hai loại dòng futex còn lại không thuộc mutex `m`.** Cả hai khớp với code của glibc 2.35 được link dưới đây, dù máy ảo chạy glibc 2.39. Dòng `FUTEX_WAKE_PRIVATE, 2147483647` lúc chương trình bắt đầu là kiểu đánh thức của `pthread_once`. Sau khi hàm khởi tạo chạy xong, glibc đánh thức mọi thread đang chờ, với số lượng `INT_MAX`, tức 2147483647, kể cả khi không ai chờ ([`pthread_once.c`, dòng 124-127](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_once.c#L124-L127)). libstdc++ dùng `pthread_once` khi khởi tạo locale ([`locale_init.cc`, dòng 327-336](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/src/c++98/locale_init.cc#L327-L336)), nhưng trace không cho biết dòng này đến từ lần gọi nào. Các dòng `FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME` với giá trị mong đợi là một TID và hạn chót `NULL` là `pthread_join`. Nó chờ trên word chứa TID của thread kia, không có cờ private và với `CLOCK_REALTIME` mặc định ([`pthread_join_common.c`, dòng 97-106](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_join_common.c#L97-L106), [`pthread_join.c`, dòng 24-25](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_join.c#L24-L25)). Khi thread kết thúc, kernel ghi 0 vào word đó và gọi `FUTEX_WAKE` ([`fork.c`, dòng 1627-1636](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L1627-L1636)). glibc nhờ kernel làm việc này bằng cờ `CLONE_CHILD_CLEARTID` khi tạo thread ([`pthread_create.c`, dòng 270-281](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_create.c#L270-L281)).

> Hạn chót kiểu "chờ tối đa X" dùng `try_lock_for`, hay `try_lock_until` với `steady_clock`. `system_clock` chỉ hợp khi hạn chót là một giờ trên lịch, như "trước 2 giờ sáng". Phía POSIX, `pthread_mutex_clocklock` với `CLOCK_MONOTONIC` thay cho `pthread_mutex_timedlock`.

## 5. Thời điểm trả về

Một lần chờ hết hạn không trả về đúng ở hạn chót. Thời điểm trả về do hrtimer của futex quyết định, và hrtimer này có hai mốc. Mục 5.1 đọc hai mốc đó từ kernel. Mục 5.2 đo thời điểm trả về khi hạn chót đổi từ 1 ms trước tới 1 ms sau lúc gọi. Mục 5.3 xét khoảng chờ bằng 0, âm và quá lớn, mục 5.4 xét lần chờ lấy được mutex.

### 5.1. Hai mốc của hrtimer

Timer slack và hai mốc là cơ chế chung của các lần ngủ có hạn chót trong kernel, không riêng futex. `nanosleep` cũng lấy slack của thread làm độ rộng của timer ([`hrtimer.c`, dòng 2095-2100](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L2095-L2100)). `poll`, `select` và `epoll_wait` dùng độ rộng ít nhất bằng slack ([`select.c`, dòng 76-94](https://github.com/torvalds/linux/blob/v6.8/fs/select.c#L76-L94)). Cơ chế chung đó sẽ có note riêng ở `os/linux/timer/`. Mục này giữ phần của futex: độ rộng lấy từ đâu, mutex PI khác ở đâu, và hai mốc đo được ở chín lần gọi.

`futex_wait` truyền timer slack của thread làm độ rộng (range) của hrtimer ([`waitwake.c`, dòng 694-695](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L694-L695)). Từ độ rộng đó, timer có hai mốc: mốc sớm (soft) là hạn chót, mốc muộn (hard) là hạn chót cộng slack ([`core.c`, dòng 149](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/core.c#L149), [`hrtimer.h`, dòng 214-218](https://github.com/torvalds/linux/blob/v6.8/include/linux/hrtimer.h#L214-L218)). Kernel dùng hai mốc ở hai chỗ:

- **Ngắt được hẹn ở mốc muộn.** Khi timer vào hàng, kernel hẹn ngắt của thiết bị timer (clock event device) theo mốc muộn ([`hrtimer.c`, dòng 814](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L814)). Mốc muộn đã qua thì kernel hẹn ngắt sau khoảng ngắn nhất thiết bị cho phép ([`hrtimer.c`, dòng 683](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L683), [`clockevents.c`, dòng 326-328](https://github.com/torvalds/linux/blob/v6.8/kernel/time/clockevents.c#L326-L328)).
- **Timer chạy ở ngắt đầu tiên sau mốc sớm.** Trong ngắt, kernel chạy mọi timer đã qua mốc sớm, dù ngắt đó được hẹn cho timer nào ([`hrtimer.c`, dòng 1750](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L1750)). Một ngắt khác, như tick của scheduler, rơi vào giữa hai mốc thì timer chạy trước mốc muộn.

Timer slack mặc định là 50 µs, giá trị của thread init ([`init_task.c`, dòng 129](https://github.com/torvalds/linux/blob/v6.8/init/init_task.c#L129)). Thread mới nhận slack của thread tạo ra nó. Kernel chép cả `task_struct` của thread tạo sang thread mới ([`process.c`, dòng 93-95](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/process.c#L93-L95)), rồi lấy slack đó làm giá trị mặc định của thread mới ([`fork.c`, dòng 2409](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L2409)). `prctl(PR_SET_TIMERSLACK, ns)` đổi slack của riêng thread gọi, và đối số 0 trả slack về giá trị mặc định của thread ([`sys.c`, dòng 2547-2553](https://github.com/torvalds/linux/blob/v6.8/kernel/sys.c#L2547-L2553), [prctl(2)](https://manpages.ubuntu.com/manpages/jammy/man2/prctl.2.html)). Mutex PI là ngoại lệ: `futex_lock_pi` luôn truyền độ rộng 0 ([`pi.c`, dòng 933](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/pi.c#L933)).

Hình dưới cho thấy ba trường hợp, theo vị trí của hạn chót so với lúc timer được bật:

<p align="center">
  <img src="images/hrtimer_marks.svg" alt="Ba trường hợp của hrtimer futex: hạn chót sau lúc gọi, bằng lúc gọi, và trước lúc gọi quá một slack">
</p>

Lab dưới đây đọc hai mốc trực tiếp từ kernel, bằng các tracepoint của hrtimer trong tracefs. tracefs cần quyền root, nên lab chạy trong máy ảo. Khối Output đầu in phiên bản trong máy ảo, code `_M_try_lock_for` của libstdc++ 13, định dạng của bốn tracepoint, và thiết bị timer của CPU:

<details>
<summary>Output</summary>

```bash
uname -r; ldd --version | head -1; g++ --version | head -1
# -> 6.8.0-147-generic
# -> ldd (Ubuntu GLIBC 2.39-0ubuntu8.12) 2.39
# -> g++ (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0
grep -n -A12 '_M_try_lock_for(const' /usr/include/c++/13/mutex
# -> 156:	_M_try_lock_for(const chrono::duration<_Rep, _Period>& __rtime)
# -> 157-	{
# -> 158-#if _GLIBCXX_USE_PTHREAD_MUTEX_CLOCKLOCK
# -> 159-	  using __clock = chrono::steady_clock;
# -> 160-#else
# -> 161-	  using __clock = chrono::system_clock;
# -> 162-#endif
# -> 163-
# -> 164-	  auto __rt = chrono::duration_cast<__clock::duration>(__rtime);
# -> 165-	  if (ratio_greater<__clock::period, _Period>())
# -> 166-	    ++__rt;
# -> 167-	  return _M_try_lock_until(__clock::now() + __rt);
# -> 168-	}
for e in hrtimer_init hrtimer_start hrtimer_expire_entry hrtimer_cancel; do echo "$e: $(sudo grep -o '^print fmt: "[^"]*"' /sys/kernel/tracing/events/timer/$e/format)"; done
# -> hrtimer_init: print fmt: "hrtimer=%p clockid=%s mode=%s"
# -> hrtimer_start: print fmt: "hrtimer=%p function=%ps expires=%llu softexpires=%llu mode=%s was_armed=%d"
# -> hrtimer_expire_entry: print fmt: "hrtimer=%p function=%ps now=%llu"
# -> hrtimer_cancel: print fmt: "hrtimer=%p"
cat /sys/devices/system/clockevents/clockevent0/current_device; sudo grep -m1 -A2 'Device: lapic-deadline' /proc/timer_list | grep min_delta
# -> lapic-deadline
# ->  min_delta_ns:   1000
```

</details>

Trong `hrtimer_start`, `softexpires` là mốc sớm và `expires` là mốc muộn, tính bằng ns trên đồng hồ của timer. `now` của `hrtimer_expire_entry` là lúc ngắt chạy timer, trên cùng đồng hồ. Trường `was_armed` là của kernel Ubuntu: định dạng của `hrtimer_start` ở v6.8 không có trường này ([`timer.h`, dòng 244-245](https://github.com/torvalds/linux/blob/v6.8/include/trace/events/timer.h#L244-L245)). Thiết bị timer là `lapic-deadline`, với khoảng hẹn ngắn nhất 1000 ns.

Chương trình đo cho thread chính giữ một `std::timed_mutex` và một mutex PI. Thread thứ hai gọi chín lần khóa có hẹn giờ, T1 tới T9, và lần nào cũng hết hạn:

<div align="center">

| Lần gọi | Hàm | Hạn chót | Slack |
|:---|:---|:---|---:|
| T1 | `pthread_mutex_clocklock`, `CLOCK_MONOTONIC` | Lúc gọi cộng 1 ms | 50 µs |
| T2 | `pthread_mutex_clocklock`, `CLOCK_MONOTONIC` | Lúc gọi | 50 µs |
| T3 | `pthread_mutex_clocklock`, `CLOCK_MONOTONIC` | Lúc gọi trừ 1 ms | 50 µs |
| T4 | `pthread_mutex_timedlock` | Lúc gọi cộng 1 ms | 50 µs |
| T5 | `try_lock_for(0ms)` | Do libstdc++ tính | 50 µs |
| T6 | `try_lock_for(-1ms)` | Do libstdc++ tính | 50 µs |
| T7 | `pthread_mutex_clocklock`, `CLOCK_MONOTONIC` | Lúc gọi cộng 1 ms | 1 ns |
| T8 | `pthread_mutex_clocklock`, `CLOCK_MONOTONIC` | Lúc gọi | 1 ns |
| T9 | `pthread_mutex_clocklock` trên mutex PI | Lúc gọi cộng 1 ms | 50 µs |

</div>

Chương trình tự đọc giờ bằng `clock_gettime` để tính hạn chót cho T1-T4 và T7-T9. Ở T5 và T6, libstdc++ tính hạn chót từ `steady_clock::now()`. Vì vậy T5 là lần đầu tiên chương trình gọi `steady_clock::now()`.

Trước mỗi lần gọi, thread ghi một dòng đánh dấu vào `trace_marker`, kèm hạn chót và giờ lúc đó. Script chạy bật tracepoint `hrtimer_init`, `hrtimer_start` và system call `futex` của riêng thread này. Nó cũng bật `hrtimer_expire_entry` và `hrtimer_cancel` của mọi CPU, vì timer chạy trong ngắt của bất kỳ task nào đang chạy trên CPU. Script phân tích ghép dòng đánh dấu với timer của từng lần gọi, và in sáu cột:

<div align="center">

| Cột | Bằng | Đơn vị |
|:---|:---|:---|
| `soft-dl` | Mốc sớm trừ hạn chót | ns |
| `hard-soft` | Mốc muộn trừ mốc sớm | ns |
| `arm-soft` | Lúc bật timer trừ mốc sớm | µs |
| `fire-arm` | Lúc timer chạy trừ lúc bật timer | µs |
| `fire-soft` | Lúc timer chạy trừ mốc sớm | µs |
| `fire-hard` | Lúc timer chạy trừ mốc muộn | µs |

</div>

`arm-soft` và `fire-arm` dùng timestamp của trace, nên chỉ chính xác tới khoảng 1 µs. Ba lần chạy đầu dùng cấu hình mặc định. Ba lần sau đặt `LD_BIND_NOW=1`, và Output chỉ in dòng của T2, T5 và T6. Với biến này, dynamic linker tìm địa chỉ của mọi hàm ngay lúc nạp chương trình, thay vì ở lần gọi đầu của từng hàm ([`rtld.c`, dòng 2735-2741](https://github.com/bminor/glibc/blob/glibc-2.35/elf/rtld.c#L2735-L2741), [dòng 2438-2440](https://github.com/bminor/glibc/blob/glibc-2.35/elf/rtld.c#L2438-L2440)). So T5 giữa hai cấu hình cho biết lần gọi `steady_clock::now()` đầu tiên tốn bao lâu:

<details>
<summary>Code (hrtimer_probe.cpp)</summary>

```cpp
// Shows the hrtimer that a timed futex wait arms: before each call the worker
// writes a marker into the ftrace buffer, then it waits on a mutex that main holds.
// Build in the guest, then let run.sh start it (it needs root for trace_marker):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread hrtimer_probe.cpp -o /tmp/hrtimer_probe
//   sudo bash ./run.sh 1
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <pthread.h>
#include <sys/prctl.h>
#include <thread>
#include <time.h>
#include <unistd.h>

using namespace std::chrono_literals;

static std::timed_mutex m;
static pthread_mutex_t pi_m;
static int marker_fd;

static long long now_ns(clockid_t clock)
{
    timespec ts;
    clock_gettime(clock, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static timespec to_timespec(long long ns)
{
    return {static_cast<time_t>(ns / 1000000000), static_cast<long>(ns % 1000000000)};
}

static const char* name_of(int err)
{
    if (err == ETIMEDOUT)
        return "ETIMEDOUT";
    return strerror(err);
}

// library_deadline: the call computes its deadline itself, offset_ns only labels it.
template <typename Call>
static void run_case(const char* name, clockid_t clock, long long offset_ns,
                     bool library_deadline, Call call)
{
    const char* clock_name = clock == CLOCK_MONOTONIC ? "MONO" : "REAL";
    long long now = now_ns(clock);
    long long deadline = now + offset_ns;
    if (library_deadline)
        dprintf(marker_fd, "%s %s deadline=libstdc++(now%+lldms) now=%lld.%09lld\n", name,
                clock_name, offset_ns / 1000000, now / 1000000000, now % 1000000000);
    else
        dprintf(marker_fd, "%s %s deadline=%lld.%09lld now=%lld.%09lld\n", name, clock_name,
                deadline / 1000000000, deadline % 1000000000, now / 1000000000,
                now % 1000000000);
    long long t0 = now_ns(CLOCK_MONOTONIC);
    const char* result = call(to_timespec(deadline));
    long long t1 = now_ns(CLOCK_MONOTONIC);
    dprintf(1, "%s %s ret=%s elapsed_us=%lld\n", name, clock_name, result, (t1 - t0) / 1000);
}

static void worker()
{
    dprintf(1, "tid %d\n", gettid());
    std::getchar();

    auto mono = [](timespec ts) {
        return name_of(pthread_mutex_clocklock(m.native_handle(), CLOCK_MONOTONIC, &ts));
    };
    auto real = [](timespec ts) {
        return name_of(pthread_mutex_timedlock(m.native_handle(), &ts));
    };
    auto pi = [](timespec ts) {
        return name_of(pthread_mutex_clocklock(&pi_m, CLOCK_MONOTONIC, &ts));
    };

    dprintf(1, "slack_ns %d\n", prctl(PR_GET_TIMERSLACK));
    run_case("T1", CLOCK_MONOTONIC, 1000000, false, mono);
    run_case("T2", CLOCK_MONOTONIC, 0, false, mono);
    run_case("T3", CLOCK_MONOTONIC, -1000000, false, mono);
    run_case("T4", CLOCK_REALTIME, 1000000, false, real);
    run_case("T5", CLOCK_MONOTONIC, 0, true,
             [](timespec) { return m.try_lock_for(0ms) ? "true" : "false"; });
    run_case("T6", CLOCK_MONOTONIC, -1000000, true,
             [](timespec) { return m.try_lock_for(-1ms) ? "true" : "false"; });

    prctl(PR_SET_TIMERSLACK, 1);
    dprintf(1, "slack_ns %d\n", prctl(PR_GET_TIMERSLACK));
    run_case("T7", CLOCK_MONOTONIC, 1000000, false, mono);
    run_case("T8", CLOCK_MONOTONIC, 0, false, mono);

    prctl(PR_SET_TIMERSLACK, 0);
    dprintf(1, "slack_ns %d\n", prctl(PR_GET_TIMERSLACK));
    run_case("T9", CLOCK_MONOTONIC, 1000000, false, pi);
}

int main()
{
    marker_fd = open("/sys/kernel/tracing/trace_marker", O_WRONLY);

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
    pthread_mutex_init(&pi_m, &attr);

    m.lock();
    pthread_mutex_lock(&pi_m);
    std::thread t(worker);
    t.join();
    pthread_mutex_unlock(&pi_m);
    m.unlock();
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# One traced run of hrtimer_probe: the worker's hrtimer_init/start and futex
# syscalls (filtered by its TID), plus every hrtimer_expire_entry/cancel, because
# those run in interrupt context of whatever task the CPU was running.
# Run as root in the guest: sudo bash ./run.sh 1   (writes out.1 and trace.1)
set -eu
t=/sys/kernel/tracing
r=$1
mine="timer/hrtimer_init timer/hrtimer_start syscalls/sys_enter_futex syscalls/sys_exit_futex"
irq="timer/hrtimer_expire_entry timer/hrtimer_cancel"

echo 0 > $t/tracing_on
echo mono > $t/trace_clock
echo 0 > $t/options/irq-info
echo > $t/trace
rm -f go.fifo
mkfifo go.fifo
/tmp/hrtimer_probe < go.fifo > out.$r &
pid=$!
exec 3> go.fifo
until grep -q '^tid' out.$r; do sleep 0.1; done
tid=$(awk '/^tid/ {print $2}' out.$r)
for e in $mine; do echo "common_pid == $tid" > $t/events/$e/filter; done
for e in $mine $irq; do echo 1 > $t/events/$e/enable; done
echo 1 > $t/tracing_on
echo go >&3
exec 3>&-
wait $pid
echo 0 > $t/tracing_on
for e in $mine $irq; do echo 0 > $t/events/$e/enable; done
for e in $mine; do echo 0 > $t/events/$e/filter; done
cat $t/trace > trace.$r
rm go.fifo
```

</details>

<details>
<summary>Code (analyze.py)</summary>

```python
# For each case of hrtimer_probe in trace.N (from run.sh): where the two marks of
# the worker's hrtimer lie and when the timer fired, one line per case, runs side
# by side. Run: python3 analyze.py trace.1 trace.2 trace.3
import re
import sys

line_re = re.compile(r'\s(\d+)\.(\d{6}): (\w+):? ?(.*)')


def ns(text):
    sec, frac = text.split('.')
    return int(sec) * 10**9 + int(frac)


def parse(path):
    cases = []
    cur = None
    for line in open(path):
        m = line_re.search(line)
        if not m:
            continue
        ts = (int(m.group(1)) * 10**6 + int(m.group(2))) * 1000
        event, body = m.group(3), m.group(4)
        field = dict(re.findall(r'(\w+)=(\S+)', body))
        if event == 'tracing_mark_write':
            name, clock = body.split()[:2]
            dl = field['deadline']
            cur = {'name': name, 'clock': clock, 'now': ns(field['now']),
                   'deadline': None if dl.startswith('lib') else ns(dl)}
            cases.append(cur)
        elif cur is None:
            continue
        elif event == 'hrtimer_start' and 'hrtimer_probe-' in line:
            cur.update(ptr=field['hrtimer'], start=ts,
                       hard=int(field['expires']), soft=int(field['softexpires']))
        elif event == 'hrtimer_expire_entry' and field['hrtimer'] == cur.get('ptr'):
            cur['fire'] = int(field['now'])
        elif event == 'sys_futex' and '->' in body:
            cur['ret'] = int(body.split('-> ')[1], 16) - 2**64
    return cases


runs = [parse(p) for p in sys.argv[1:]]
print('case clk soft-dl(ns) hard-soft(ns) arm-soft(us) fire-arm(us) '
      'fire-soft(us) fire-hard(us) ret, each as run1/run2/run3')
for i, first in enumerate(runs[0]):
    row = [r[i] for r in runs]

    def col(fn):
        return '/'.join(fn(c) for c in row)

    if first['deadline'] is None:
        soft_dl = 'now' + col(lambda c: f"{c['soft'] - c['now']:+d}")
    else:
        soft_dl = col(lambda c: str(c['soft'] - c['deadline']))
    if first['clock'] == 'MONO':
        arm = col(lambda c: f"{(c['start'] - c['soft']) / 1000:.0f}")
        fire_arm = col(lambda c: f"{(c['fire'] - c['start']) / 1000:.0f}")
    else:
        arm = fire_arm = '-'
    print(first['name'], first['clock'], soft_dl,
          col(lambda c: str(c['hard'] - c['soft'])), arm, fire_arm,
          col(lambda c: f"{(c['fire'] - c['soft']) / 1000:.1f}"),
          col(lambda c: f"{(c['fire'] - c['hard']) / 1000:.1f}"),
          col(lambda c: str(c['ret'])))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread hrtimer_probe.cpp -o /tmp/hrtimer_probe
for r in 1 2 3; do sudo bash ./run.sh $r; done
cat out.1
# -> tid 1619
# -> slack_ns 50000
# -> T1 MONO ret=ETIMEDOUT elapsed_us=1057
# -> T2 MONO ret=ETIMEDOUT elapsed_us=58
# -> T3 MONO ret=ETIMEDOUT elapsed_us=7
# -> T4 REAL ret=ETIMEDOUT elapsed_us=1059
# -> T5 MONO ret=false elapsed_us=64
# -> T6 MONO ret=false elapsed_us=6
# -> slack_ns 1
# -> T7 MONO ret=ETIMEDOUT elapsed_us=1014
# -> T8 MONO ret=ETIMEDOUT elapsed_us=7
# -> slack_ns 50000
# -> T9 MONO ret=ETIMEDOUT elapsed_us=1014
ptrs=$(grep -o 'hrtimer_init: hrtimer=[0-9a-f]*' trace.1 | cut -d= -f2 | paste -sd'|'); grep -E "hrtimer_probe-.*(tracing_mark|sys_futex|hrtimer_init)|$ptrs" trace.1 | sed -E 's/^ +//; s/ +/ /g; s/hrtimer=0{8}/hrtimer=/g'
# -> hrtimer_probe-1619 [001] 12.869039: tracing_mark_write: T1 MONO deadline=12.870035257 now=12.869035257
# -> hrtimer_probe-1619 [001] 12.869045: sys_futex(uaddr: 5736ad8a60a0, op: 89, val: 2, utime: 778d643fedf0, uaddr2: 0, val3: ffffffff)
# -> hrtimer_probe-1619 [001] 12.869046: hrtimer_init: hrtimer=f6729c3f clockid=CLOCK_MONOTONIC mode=ABS
# -> hrtimer_probe-1619 [001] 12.869047: hrtimer_start: hrtimer=f6729c3f function=hrtimer_wakeup expires=12870085257 softexpires=12870035257 mode=ABS was_armed=0
# -> <idle>-0 [001] 12.870090: hrtimer_expire_entry: hrtimer=f6729c3f function=hrtimer_wakeup now=12870090002
# -> hrtimer_probe-1619 [001] 12.870097: sys_futex -> 0xffffffffffffff92
# -> hrtimer_probe-1619 [001] 12.870103: tracing_mark_write: T2 MONO deadline=12.870102152 now=12.870102152
# -> hrtimer_probe-1619 [001] 12.870104: sys_futex(uaddr: 5736ad8a60a0, op: 89, val: 2, utime: 778d643fedf0, uaddr2: 0, val3: ffffffff)
# -> hrtimer_probe-1619 [001] 12.870104: hrtimer_init: hrtimer=99844972 clockid=CLOCK_MONOTONIC mode=ABS
# -> hrtimer_probe-1619 [001] 12.870105: hrtimer_start: hrtimer=99844972 function=hrtimer_wakeup expires=12870152152 softexpires=12870102152 mode=ABS was_armed=0
# -> <idle>-0 [001] 12.870157: hrtimer_expire_entry: hrtimer=99844972 function=hrtimer_wakeup now=12870156936
# -> hrtimer_probe-1619 [001] 12.870162: sys_futex -> 0xffffffffffffff92
# -> hrtimer_probe-1619 [001] 12.870165: tracing_mark_write: T3 MONO deadline=12.869164383 now=12.870164383
# -> hrtimer_probe-1619 [001] 12.870166: sys_futex(uaddr: 5736ad8a60a0, op: 89, val: 2, utime: 778d643fedf0, uaddr2: 0, val3: ffffffff)
# -> hrtimer_probe-1619 [001] 12.870166: hrtimer_init: hrtimer=11dc3558 clockid=CLOCK_MONOTONIC mode=ABS
# -> hrtimer_probe-1619 [001] 12.870167: hrtimer_start: hrtimer=11dc3558 function=hrtimer_wakeup expires=12869214383 softexpires=12869164383 mode=ABS was_armed=0
# -> hrtimer_probe-1619 [001] 12.870170: hrtimer_expire_entry: hrtimer=11dc3558 function=hrtimer_wakeup now=12870169783
# -> hrtimer_probe-1619 [001] 12.870173: sys_futex -> 0xffffffffffffff92
# -> hrtimer_probe-1619 [001] 12.870175: tracing_mark_write: T4 REAL deadline=1798068131.981089672 now=1798068131.980089672
# -> hrtimer_probe-1619 [001] 12.870176: sys_futex(uaddr: 5736ad8a60a0, op: 189, val: 2, utime: 778d643fee50, uaddr2: 0, val3: ffffffff)
# -> hrtimer_probe-1619 [001] 12.870177: hrtimer_init: hrtimer=81e588a3 clockid=CLOCK_REALTIME mode=ABS
# -> hrtimer_probe-1619 [001] 12.870177: hrtimer_start: hrtimer=81e588a3 function=hrtimer_wakeup expires=1798068131981139672 softexpires=1798068131981089672 mode=ABS was_armed=0
# -> <idle>-0 [001] 12.871230: hrtimer_expire_entry: hrtimer=81e588a3 function=hrtimer_wakeup now=1798068131981144538
# -> hrtimer_probe-1619 [001] 12.871234: sys_futex -> 0xffffffffffffff92
# -> hrtimer_probe-1619 [001] 12.871240: tracing_mark_write: T5 MONO deadline=libstdc++(now+0ms) now=12.871238769
# -> hrtimer_probe-1619 [001] 12.871245: sys_futex(uaddr: 5736ad8a60a0, op: 89, val: 2, utime: 778d643fee50, uaddr2: 0, val3: ffffffff)
# -> hrtimer_probe-1619 [001] 12.871246: hrtimer_init: hrtimer=40e48501 clockid=CLOCK_MONOTONIC mode=ABS
# -> hrtimer_probe-1619 [001] 12.871246: hrtimer_start: hrtimer=40e48501 function=hrtimer_wakeup expires=12871294683 softexpires=12871244683 mode=ABS was_armed=0
# -> <idle>-0 [001] 12.871300: hrtimer_expire_entry: hrtimer=40e48501 function=hrtimer_wakeup now=12871299425
# -> hrtimer_probe-1619 [001] 12.871304: sys_futex -> 0xffffffffffffff92
# -> hrtimer_probe-1619 [001] 12.871307: tracing_mark_write: T6 MONO deadline=libstdc++(now-1ms) now=12.871306584
# -> hrtimer_probe-1619 [001] 12.871308: sys_futex(uaddr: 5736ad8a60a0, op: 89, val: 2, utime: 778d643fee50, uaddr2: 0, val3: ffffffff)
# -> hrtimer_probe-1619 [001] 12.871309: hrtimer_init: hrtimer=11c2abff clockid=CLOCK_MONOTONIC mode=ABS
# -> hrtimer_probe-1619 [001] 12.871309: hrtimer_start: hrtimer=11c2abff function=hrtimer_wakeup expires=12870357995 softexpires=12870307995 mode=ABS was_armed=0
# -> hrtimer_probe-1619 [001] 12.871312: hrtimer_expire_entry: hrtimer=11c2abff function=hrtimer_wakeup now=12871311895
# -> hrtimer_probe-1619 [001] 12.871314: sys_futex -> 0xffffffffffffff92
# -> hrtimer_probe-1619 [001] 12.871319: tracing_mark_write: T7 MONO deadline=12.872318257 now=12.871318257
# -> hrtimer_probe-1619 [001] 12.871320: sys_futex(uaddr: 5736ad8a60a0, op: 89, val: 2, utime: 778d643fedf0, uaddr2: 0, val3: ffffffff)
# -> hrtimer_probe-1619 [001] 12.871320: hrtimer_init: hrtimer=8bfeea10 clockid=CLOCK_MONOTONIC mode=ABS
# -> hrtimer_probe-1619 [001] 12.871320: hrtimer_start: hrtimer=8bfeea10 function=hrtimer_wakeup expires=12872318258 softexpires=12872318257 mode=ABS was_armed=0
# -> <idle>-0 [001] 12.872323: hrtimer_expire_entry: hrtimer=8bfeea10 function=hrtimer_wakeup now=12872322785
# -> hrtimer_probe-1619 [001] 12.872333: sys_futex -> 0xffffffffffffff92
# -> hrtimer_probe-1619 [001] 12.872339: tracing_mark_write: T8 MONO deadline=12.872337926 now=12.872337926
# -> hrtimer_probe-1619 [001] 12.872340: sys_futex(uaddr: 5736ad8a60a0, op: 89, val: 2, utime: 778d643fedf0, uaddr2: 0, val3: ffffffff)
# -> hrtimer_probe-1619 [001] 12.872340: hrtimer_init: hrtimer=2474931a clockid=CLOCK_MONOTONIC mode=ABS
# -> hrtimer_probe-1619 [001] 12.872341: hrtimer_start: hrtimer=2474931a function=hrtimer_wakeup expires=12872337927 softexpires=12872337926 mode=ABS was_armed=0
# -> hrtimer_probe-1619 [001] 12.872344: hrtimer_expire_entry: hrtimer=2474931a function=hrtimer_wakeup now=12872343569
# -> hrtimer_probe-1619 [001] 12.872346: sys_futex -> 0xffffffffffffff92
# -> hrtimer_probe-1619 [001] 12.872351: tracing_mark_write: T9 MONO deadline=12.873350285 now=12.872350285
# -> hrtimer_probe-1619 [001] 12.872352: sys_futex(uaddr: 5736ad8a6060, op: 8d, val: 0, utime: 778d643fee50, uaddr2: 0, val3: 0)
# -> hrtimer_probe-1619 [001] 12.872353: hrtimer_init: hrtimer=cbfcd58f clockid=CLOCK_MONOTONIC mode=ABS
# -> hrtimer_probe-1619 [001] 12.872356: hrtimer_start: hrtimer=cbfcd58f function=hrtimer_wakeup expires=12873350285 softexpires=12873350285 mode=ABS was_armed=0
# -> <idle>-0 [001] 12.873354: hrtimer_expire_entry: hrtimer=cbfcd58f function=hrtimer_wakeup now=12873353989
# -> hrtimer_probe-1619 [001] 12.873365: sys_futex -> 0xffffffffffffff92
for r in 1 2 3; do p=$(grep -o 'hrtimer_init: hrtimer=[0-9a-f]*' trace.$r | cut -d= -f2 | paste -sd'|'); echo "run $r: worker timers $(grep -c 'hrtimer_probe-.*hrtimer_init' trace.$r), their hrtimer_cancel lines $(grep -cE "hrtimer_cancel: hrtimer=($p)" trace.$r), all hrtimer_cancel lines $(grep -c hrtimer_cancel trace.$r)"; done
# -> run 1: worker timers 9, their hrtimer_cancel lines 0, all hrtimer_cancel lines 4
# -> run 2: worker timers 9, their hrtimer_cancel lines 0, all hrtimer_cancel lines 3
# -> run 3: worker timers 9, their hrtimer_cancel lines 0, all hrtimer_cancel lines 1
python3 analyze.py trace.1 trace.2 trace.3
# -> case clk soft-dl(ns) hard-soft(ns) arm-soft(us) fire-arm(us) fire-soft(us) fire-hard(us) ret, each as run1/run2/run3
# -> T1 MONO 0/0/0 50000/50000/50000 -988/-992/-990 1043/1047/1046 54.7/55.1/56.0 4.7/5.1/6.0 -110/-110/-110
# -> T2 MONO 0/0/0 50000/50000/50000 3/3/3 52/52/51 54.8/55.0/54.9 4.8/5.0/4.9 -110/-110/-110
# -> T3 MONO 0/0/0 50000/50000/50000 1003/1002/1003 3/3/3 1005.4/1005.7/1005.9 955.4/955.7/955.9 -110/-110/-110
# -> T4 REAL 0/0/0 50000/50000/50000 - - 54.9/56.2/55.5 4.9/6.2/5.5 -110/-110/-110
# -> T5 MONO now+5914/+6664/+6152 50000/50000/50000 1/1/2 53/54/53 54.7/55.6/54.9 4.7/5.6/4.9 -110/-110/-110
# -> T6 MONO now-998589/-998423/-998503 50000/50000/50000 1001/1001/1002 3/3/3 1003.9/1004.3/1004.1 953.9/954.3/954.1 -110/-110/-110
# -> T7 MONO 0/0/0 1/1/1 -998/-998/-998 1003/1005/1004 4.5/7.4/5.5 4.5/7.4/5.5 -110/-110/-110
# -> T8 MONO 0/0/0 1/1/1 3/3/3 3/4/3 5.6/6.8/6.0 5.6/6.8/6.0 -110/-110/-110
# -> T9 MONO 0/0/0 0/0/0 -994/-994/-995 998/1000/998 3.7/6.4/3.7 3.7/6.4/3.7 -110/-110/-110
for r in 4 5 6; do sudo LD_BIND_NOW=1 bash ./run.sh $r; done; python3 analyze.py trace.4 trace.5 trace.6 | grep -E "^T[256] "
# -> T2 MONO 0/0/0 50000/50000/50000 3/5/2 51/50/49 53.8/55.2/50.7 3.8/5.2/0.7 -110/-110/-110
# -> T5 MONO now+2625/+3452/+4070 50000/50000/50000 1/1/3 52/54/52 52.9/55.4/54.4 2.9/5.4/4.4 -110/-110/-110
# -> T6 MONO now-998619/-998559/-998546 50000/50000/50000 1001/1001/1001 3/3/3 1004.0/1004.3/1004.7 954.0/954.3/954.7 -110/-110/-110
```

</details>

Đọc trace của lần chạy 1 theo từng nhóm: dòng đánh dấu, system call `futex`, `hrtimer_init`, `hrtimer_start`, `hrtimer_expire_entry`, rồi kết quả `0xffffffffffffff92`, tức -110, là `-ETIMEDOUT`. Op `89` là `FUTEX_WAIT_BITSET_PRIVATE`, op `189` (T4) thêm `FUTEX_CLOCK_REALTIME`, và op `8d` (T9) là `FUTEX_LOCK_PI2_PRIVATE` (mục 3.5). Kết quả:

- **Mốc sớm đúng bằng hạn chót.** `soft-dl` là 0 ns ở cả 21 timer có hạn chót do chương trình tính: 7 lần gọi T1-T4 và T7-T9, nhân 3 lần chạy.
- **Mốc muộn bằng mốc sớm cộng slack.** `hard-soft` là 50000 ns với slack mặc định, 1 ns sau `prctl(PR_SET_TIMERSLACK, 1)`, và 0 với mutex PI (T9), dù slack của thread đã về lại 50000 ns.
- **Thread đã ngủ thì timer chạy sau mốc muộn.** Ở T1, T2, T4, T5, T7 và T9, dòng `hrtimer_expire_entry` thuộc `<idle>-0`: CPU đang nghỉ vì thread đã ngủ. Ở ba lần chạy đầu, timer của các lần gọi này chạy 3.7-7.4 µs sau mốc muộn (`fire-hard`), vì ngắt được hẹn ở mốc muộn. Với slack mặc định, đó là 54.7-56.2 µs sau hạn chót (`fire-soft` của T1, T2, T4, T5). Phần sau mốc muộn có lẽ là thời gian đưa ngắt tới trong máy ảo. Lab không đo riêng phần này.
- **Hạn chót bằng lúc gọi thì thread ngủ gần trọn một slack.** Ở T2 và T5, timer được bật 1-5 µs sau mốc sớm (`arm-soft`, sáu lần chạy). Mốc sớm đã qua, nhưng mốc muộn còn 45-49 µs nữa (50 µs trừ `arm-soft`), nên ngắt được hẹn ở mốc muộn. Không timer nào trong 12 timer của T2 và T5, ở cả sáu lần chạy, chạy trước mốc muộn: sớm nhất là 0.7 µs sau mốc muộn (T2, lần chạy 6). `try_lock_for(0ms)` (T5) đi đúng đường của T2.
- **Hạn chót đã qua quá một slack thì timer chạy ngay.** Ở T3, T6 và T8, cả hai mốc đã qua khi timer được bật. Timer chạy 3-4 µs sau khi được bật (`fire-arm`), và dòng `hrtimer_expire_entry` mang tên của chính thread (`hrtimer_probe-1619`): ngắt tới trước khi thread kịp ngủ. T8 cho thấy slack mới là điều quyết định: cùng hạn chót "lúc gọi" như T2, nhưng với slack 1 ns, mốc muộn đã qua khi timer được bật.
- **Hạn chót của T5 và T6 là giờ libstdc++ tự đọc.** Với hai lần gọi này, `soft-dl` so mốc sớm với giờ của dòng đánh dấu. T5 có `now+5914/+6664/+6152`: libstdc++ đọc giờ muộn hơn dòng đánh dấu 5.9-6.7 µs. T6 có `now-998589/-998423/-998503`: hạn chót là giờ libstdc++ đọc trừ 1 ms. Giờ đó muộn hơn dòng đánh dấu 1000000 - 998589 = 1411 ns ở lần chạy 1, và 1.4-1.6 µs ở cả sáu lần chạy.
- **Lần tìm địa chỉ đầu tiên chỉ giải thích một phần độ lệch của T5.** Với `LD_BIND_NOW=1`, độ lệch của T5 còn 2.6-4.1 µs (`now+2625/+3452/+4070`). Vậy một phần độ lệch đến từ lần gọi `steady_clock::now()` đầu tiên, khi dynamic linker phải tìm địa chỉ của hàm. Phần còn lại vẫn lớn hơn độ lệch 1.4-1.5 µs của T6 ở cùng ba lần chạy. Lab không giải thích phần này.
- **Thời gian của cả lời gọi theo cùng quy luật.** Lần chạy 1 in `elapsed_us` 1057 cho T1, 1014 cho T7, 58 cho T2, 7 cho T3. Hiệu T1 trừ T7 là 1057 - 1014 = 43 µs, trong khi hiệu của hai timer là 54.7 - 4.5 = 50.2 µs (`fire-soft`). Phần còn lại của lời gọi, từ ngắt tới lúc trở về user space, dao động vài µs giữa các lần trong máy ảo.
- **Không timer nào của thread bị hủy trước khi chạy.** Dòng `run N` đếm 9 timer của thread và 0 dòng `hrtimer_cancel` cho chúng. Mọi lần chờ đều kết thúc vì timer chạy, như dòng `hrtimer_expire_entry` cho thấy. Các dòng `hrtimer_cancel` còn lại, 4, 3 và 1 ở ba lần chạy, thuộc các timer khác của máy ảo.

Thời gian trong lab này là của máy ảo, chỉ so được giữa các dòng của cùng một lần chạy. Mục 5.2 đo thời gian trên máy thật.

### 5.2. Quét hạn chót

Chương trình dưới đây có ba phần, và mục 5.2 tới 5.4 mỗi mục đọc một phần. Thread chờ được ghim vào CPU 2, thread giữ mutex vào CPU 4, hai P-core khác nhau. Phần 1 gọi `pthread_mutex_clocklock` trên mutex đang bị giữ, với hạn chót từ 1 ms trước tới 1 ms sau lúc gọi, mỗi điểm 300 lần. Phần 2 đo các lời gọi C++: `try_lock_for(0ms)`, `try_lock_for(-1ms)`, `try_lock_until(steady_clock::now())`, `try_lock_for(1ms)`, và `try_lock()`. Phần 3 đo lần chờ lấy được mutex.

Trước và sau mỗi lời gọi, chương trình đọc số lần CPU 2 vào từng trạng thái nghỉ (idle state, hay C-state). Trạng thái nghỉ càng sâu thì CPU tốn càng ít điện, nhưng càng mất lâu mới chạy lại được (exit latency) ([`cpuidle.rst`, dòng 133-145](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/pm/cpuidle.rst#L133-L145)). Bảng của driver ở đầu Output ghi thời gian thoát tối đa của từng trạng thái: 1 µs với `C1E`, 140 µs với `C6`, 310 µs với `C10` ([`cpuidle.rst`, dòng 437-438](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/pm/cpuidle.rst#L437-L438)). Bộ đếm `usage` của mỗi trạng thái đếm số lần CPU yêu cầu phần cứng vào trạng thái đó ([`cpuidle.rst`, dòng 454-456](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/pm/cpuidle.rst#L454-L456)). Script chạy gọi chương trình 7 lần với slack mặc định và 7 lần với slack 1 ns, xen kẽ nhau. Script tổng hợp lấy trung vị của mỗi lần chạy, rồi in trung vị và min-max của 7 trung vị đó:

<details>
<summary>Code (return_time.cpp)</summary>

```cpp
// When does a timed lock on a held std::timed_mutex return? Part 1 sweeps the
// deadline of pthread_mutex_clocklock, part 2 times the C++ calls, part 3 times
// the return after the owner unlocks. Argument: the timer slack, "default" or
// a number of ns. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread return_time.cpp -o /tmp/return_time
//   /tmp/return_time default
//   /tmp/return_time 1
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono;

constexpr int wait_cpu = 2;
constexpr int hold_cpu = 4;
constexpr int p1_rounds = 300;
constexpr int p2_rounds = 2000;
constexpr int batch = 1000;
constexpr int p3_trials = 200;
const int offsets_us[] = {-1000, -100, -50, -25, 0, 25, 50, 100, 1000};
constexpr int n_offsets = sizeof offsets_us / sizeof offsets_us[0];

std::timed_mutex m;
std::atomic<int> held{0};
std::atomic<int> locked_trial{0};
std::atomic<int> done_trial{0};
int release_pipe[2];
long long t_unlock[p3_trials];

long long now_ns() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

void pin(int cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  pthread_setaffinity_np(pthread_self(), sizeof set, &set);
}

// Entry counters of the idle states of wait_cpu, read around every call.
struct idle_counters {
  std::vector<int> fds;
  idle_counters() {
    for (int s = 0;; ++s) {
      std::string path = "/sys/devices/system/cpu/cpu" + std::to_string(wait_cpu) +
                         "/cpuidle/state" + std::to_string(s) + "/usage";
      int fd = open(path.c_str(), O_RDONLY);
      if (fd < 0) break;
      fds.push_back(fd);
    }
  }
  std::vector<long long> read_all() const {
    std::vector<long long> v;
    for (int fd : fds) {
      char buf[32] = {};
      [[maybe_unused]] ssize_t n = pread(fd, buf, sizeof buf - 1, 0);
      v.push_back(atoll(buf));
    }
    return v;
  }
};

// Per call kind: elapsed times and the idle-state entries of wait_cpu summed
// over the calls.
struct sample_set {
  std::vector<double> us;
  std::vector<long long> entries;
  void add(double elapsed_us, const std::vector<long long>& a,
           const std::vector<long long>& b) {
    us.push_back(elapsed_us);
    if (entries.empty()) entries.assign(a.size(), 0);
    for (size_t i = 0; i < a.size(); ++i) entries[i] += b[i] - a[i];
  }
};

double pct(std::vector<double> v, double q) {
  std::sort(v.begin(), v.end());
  return v[(size_t)(q * (v.size() - 1) + 0.5)];
}

std::string stats(const std::vector<double>& v) {
  char buf[64];
  snprintf(buf, sizeof buf, "%.1f/%.1f/%.1f", pct(v, 0.5), pct(v, 0.1), pct(v, 0.9));
  return buf;
}

std::string idle_text(const sample_set& s) {
  std::string t;
  for (size_t i = 0; i < s.entries.size(); ++i)
    t += (i ? "/" : "") + std::to_string(s.entries[i]);
  return t;
}

void holder() {
  pin(hold_cpu);
  m.lock();
  held = 1;
  char c;
  [[maybe_unused]] ssize_t r = read(release_pipe[0], &c, 1);
  m.unlock();
  for (int i = 0; i < p3_trials; ++i) {
    m.lock();
    locked_trial = i + 1;
    std::this_thread::sleep_for(2ms);
    t_unlock[i] = now_ns();
    m.unlock();
    while (done_trial.load() != i + 1) {
    }
  }
}

int main(int argc, char** argv) {
  if (argc > 1 && strcmp(argv[1], "default") != 0)
    prctl(PR_SET_TIMERSLACK, atol(argv[1]));
  long slack_ns = prctl(PR_GET_TIMERSLACK);
  printf("slack_ns %ld", slack_ns);
  pin(wait_cpu);
  idle_counters ic;
  [[maybe_unused]] int r = pipe(release_pipe);
  std::thread h(holder);
  while (!held) {
  }

  pthread_mutex_t* mh = m.native_handle();
  sample_set p1[n_offsets];
  int other_rc = 0;
  for (int round = -20; round < p1_rounds; ++round) {
    for (int k = 0; k < n_offsets; ++k) {
      auto a = ic.read_all();
      long long t0 = now_ns();
      long long d = t0 + offsets_us[k] * 1000LL;
      timespec deadline{(time_t)(d / 1000000000), (long)(d % 1000000000)};
      int rc = pthread_mutex_clocklock(mh, CLOCK_MONOTONIC, &deadline);
      long long t1 = now_ns();
      auto b = ic.read_all();
      if (rc != ETIMEDOUT) ++other_rc;
      if (round >= 0) p1[k].add((t1 - t0) / 1000.0, a, b);
    }
  }
  for (int k = 0; k < n_offsets; ++k)
    printf("%s%d:%s", k % 5 ? " " : "\np1 us med/p10/p90 ", offsets_us[k],
           stats(p1[k].us).c_str());
  printf("\np1 early/%d", p1_rounds);
  for (int k = 4; k < 8; ++k) {
    double limit = offsets_us[k] + slack_ns / 1000.0 - 5;
    printf(" %d:%ld", offsets_us[k],
           std::count_if(p1[k].us.begin(), p1[k].us.end(),
                         [&](double x) { return x < limit; }));
  }
  printf(" | min_us");
  for (int k = 4; k < 8; ++k)
    printf(" %d:%.1f", offsets_us[k], *std::min_element(p1[k].us.begin(), p1[k].us.end()));
  printf(" | not ETIMEDOUT %d\np1 idle", other_rc);
  for (int k = 0; k < n_offsets; ++k) printf(" %d:%s", offsets_us[k], idle_text(p1[k]).c_str());
  printf("\n");

  const char* kinds[] = {"for(0ms)", "for(-1ms)", "until(now)", "for(1ms)"};
  sample_set p2[4];
  std::vector<double> trylock_ns;
  int trues = 0;
  for (int round = -20; round < p2_rounds; ++round) {
    long long t0 = now_ns();
    for (int i = 0; i < batch; ++i) trues += m.try_lock();
    long long t1 = now_ns();
    if (round >= 0) trylock_ns.push_back((t1 - t0) / (double)batch);
    for (int k = 0; k < 4; ++k) {
      auto a = ic.read_all();
      bool got = false;
      t0 = now_ns();
      if (k == 0) got = m.try_lock_for(0ms);
      if (k == 1) got = m.try_lock_for(-1ms);
      if (k == 2) got = m.try_lock_until(steady_clock::now());
      if (k == 3) got = m.try_lock_for(1ms);
      t1 = now_ns();
      auto b = ic.read_all();
      trues += got;
      if (round >= 0) p2[k].add((t1 - t0) / 1000.0, a, b);
    }
  }
  printf("p2 us med/p10/p90");
  for (int k = 0; k < 4; ++k) printf(" %s:%s", kinds[k], stats(p2[k].us).c_str());
  printf("\np2 try_lock ns/call %s | true %d | idle", stats(trylock_ns).c_str(), trues);
  for (int k = 0; k < 4; ++k) printf(" %s:%s", kinds[k], idle_text(p2[k]).c_str());
  printf("\n");

  [[maybe_unused]] ssize_t w = write(release_pipe[1], "x", 1);
  sample_set p3;
  std::vector<long long> t_ret(p3_trials);
  int got_true = 0;
  for (int i = 0; i < p3_trials; ++i) {
    while (locked_trial.load() != i + 1) {
    }
    auto a = ic.read_all();
    bool got = m.try_lock_for(1s);
    t_ret[i] = now_ns();
    auto b = ic.read_all();
    got_true += got;
    if (got) m.unlock();
    done_trial = i + 1;
    p3.add(0, a, b);
  }
  h.join();
  std::vector<double> lat;
  for (int i = 0; i < p3_trials; ++i) lat.push_back((t_ret[i] - t_unlock[i]) / 1000.0);
  printf("p3 us med/p10/p90/max %s/%.1f over50 %ld | true %d/%d | idle %s\n",
         stats(lat).c_str(), *std::max_element(lat.begin(), lat.end()),
         std::count_if(lat.begin(), lat.end(), [](double x) { return x > 50; }), got_true,
         p3_trials, idle_text(p3).c_str());
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs /tmp/return_time 7 times per slack mode, interleaved default/1, each run
# alone under /tmp/lab.lock, and prints the machine state around the series.
#   bash run.sh | tee runs.txt
for c in 2 4; do
  d=/sys/devices/system/cpu/cpu$c
  echo "cpu$c governor $(cat $d/cpufreq/scaling_governor)" \
    "epp $(cat $d/cpufreq/energy_performance_preference)" \
    "smt_siblings $(cat $d/topology/thread_siblings_list)"
done
for s in /sys/devices/system/cpu/cpu2/cpuidle/state*; do
  echo "cpu2 $(basename $s) $(cat $s/name) latency_us $(cat $s/latency)" \
    "residency_us $(cat $s/residency)"
done
echo "ac_online $(cat /sys/class/power_supply/AC/online)"
echo "loadavg before $(cut -d' ' -f1-3 /proc/loadavg)"
for i in 1 2 3 4 5 6 7; do
  for mode in default 1; do
    printf 'run %d avail_mib %s ' $i "$(free -m | awk '/^Mem/{print $7}')"
    flock /tmp/lab.lock /tmp/return_time $mode
  done
done
echo "loadavg after $(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (summary.py)</summary>

```python
# Summarizes runs.txt from run.sh: per slack mode, the median and min-max of
# the 7 run medians for every point, the prediction max(offset + slack, 0)
# and the excess over it, early fires, and idle entries per call.
#   python3 summary.py runs.txt
import re
import statistics
import sys

runs = {}
for line in open(sys.argv[1]):
    words = line.split()
    if line.startswith("run "):
        slack_ns = int(words[words.index("slack_ns") + 1])
        run = {"p1": {}, "p2": {}, "idle": {}, "early": {}}
        runs.setdefault(slack_ns, []).append(run)
    elif line.startswith("p1 us"):
        for off, med, p10, p90 in re.findall(r"(-?\d+):([\d.]+)/([\d.]+)/([\d.]+)", line):
            run["p1"][int(off)] = (float(med), float(p10), float(p90))
    elif line.startswith("p1 early"):
        part = line.split("|")[0]
        for off, n in re.findall(r"(-?\d+):(\d+)", part.split(None, 2)[2]):
            run["early"][int(off)] = int(n)
    elif line.startswith("p1 idle") or line.startswith("p2 try_lock"):
        part = line.split("|")[-1]
        for key, counts in re.findall(r"(\S+):(\d+/\d+/\d+/\d+)", part):
            run["idle"][key] = [int(x) for x in counts.split("/")]
        if line.startswith("p2"):
            m = re.search(r"ns/call ([\d.]+)/.*\| true (\d+)", line)
            run["try_lock_ns"], run["p2_true"] = float(m.group(1)), int(m.group(2))
    elif line.startswith("p2 us"):
        for kind, med, p10, p90 in re.findall(r"(\S+\)):([\d.]+)/([\d.]+)/([\d.]+)", line):
            run["p2"][kind] = (float(med), float(p10), float(p90))
    elif line.startswith("p3"):
        m = re.search(r"max ([\d.]+)/([\d.]+)/([\d.]+)/([\d.]+) over50 (\d+) "
                      r"\| true (\d+)/\d+ \| idle (\S+)", line)
        run["p3"] = [float(m.group(i)) for i in range(1, 5)]
        run["p3_over50"] = int(m.group(5))
        run["p3_true"] = int(m.group(6))
        run["p3_idle"] = [int(x) for x in m.group(7).split("/")]


def med_range(values):
    return "%.1f %.1f-%.1f" % (statistics.median(values), min(values), max(values))


def row(name, meds, pred, early, idle):
    med, span = med_range(meds).split()
    print("  %-10s %7s %15s %5.0f %7.1f  %-11s  %s" % (
        name, med, span, pred, float(med) - pred, early, idle))


def per_call(idle_lists, calls):
    total = [sum(col) for col in zip(*idle_lists)]
    return "/".join("%.2f" % (x / calls) for x in total)


p2_offsets = {"for(0ms)": 0, "for(-1ms)": -1000, "until(now)": 0, "for(1ms)": 1000}
for slack_ns, rs in runs.items():
    slack_us = slack_ns / 1000
    print("slack_ns %d, %d runs; medians of run medians, us" % (slack_ns, len(rs)))
    print("  point       median  min-max of runs  pred  excess  early/calls  idle P/C1E/C6/C10 per call")
    for off in sorted(rs[0]["p1"]):
        meds = [r["p1"][off][0] for r in rs]
        pred = max(off + slack_us, 0)
        early = ""
        if off in rs[0]["early"]:
            early = "%d/%d" % (sum(r["early"][off] for r in rs), 300 * len(rs))
        idle = per_call([r["idle"][str(off)] for r in rs], 300 * len(rs))
        row("off %+d" % off, meds, pred, early, idle)
    for kind, off in p2_offsets.items():
        meds = [r["p2"][kind][0] for r in rs]
        idle = per_call([r["idle"][kind] for r in rs], 2000 * len(rs))
        row(kind, meds, max(off + slack_us, 0), "", idle)
    print("  try_lock ns/call median, min-max %s; true returns %d" % (
        med_range([r["try_lock_ns"] for r in rs]), sum(r["p2_true"] for r in rs)))
    p3 = [r["p3"] for r in rs]
    print("  p3 t_ret-t_unlock us: median, min-max %s; medians of p10 %.1f, p90 %.1f;"
          " max %.1f; over 50 us %d" % (
              med_range([x[0] for x in p3]), statistics.median(x[1] for x in p3),
              statistics.median(x[2] for x in p3), max(x[3] for x in p3),
              sum(r["p3_over50"] for r in rs)))
    print("  p3 true %d/%d; idle P/C1E/C6/C10 per trial %s" % (
        sum(r["p3_true"] for r in rs), 200 * len(rs),
        per_call([r["p3_idle"] for r in rs], 200 * len(rs))))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread return_time.cpp -o /tmp/return_time
bash run.sh | tee runs.txt
# -> cpu2 governor powersave epp balance_performance smt_siblings 1-2
# -> cpu4 governor powersave epp balance_performance smt_siblings 3-4
# -> cpu2 state0 POLL latency_us 0 residency_us 0
# -> cpu2 state1 C1E latency_us 1 residency_us 1
# -> cpu2 state2 C6 latency_us 140 residency_us 420
# -> cpu2 state3 C10 latency_us 310 residency_us 930
# -> ac_online 1
# -> loadavg before 3.08 2.55 2.48
# -> run 1 avail_mib 8072 slack_ns 50000
# -> p1 us med/p10/p90 -1000:3.8/3.8/4.0 -100:3.8/3.7/3.8 -50:3.8/3.7/3.8 -25:28.1/28.0/28.3 0:53.1/53.0/53.2
# -> p1 us med/p10/p90 25:78.1/78.0/78.3 50:103.1/103.0/103.3 100:153.1/153.0/153.3 1000:1053.6/1053.4/1054.5
# -> p1 early/300 0:18 25:25 50:19 100:23 | min_us 0:3.8 25:27.7 50:53.0 100:103.0 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:1/0/0/0 -50:2/0/0/0 -25:0/300/0/0 0:4/290/0/0 25:0/306/0/0 50:0/308/0/0 100:2/316/0/0 1000:1/206/251/89
# -> p2 us med/p10/p90 for(0ms):53.2/53.1/53.4 for(-1ms):3.8/3.8/3.9 until(now):53.2/53.1/53.4 for(1ms):1053.7/1053.5/1054.6
# -> p2 try_lock ns/call 12.1/12.1/12.2 | true 0 | idle for(0ms):8/1987/0/0 for(-1ms):1/0/0/0 until(now):8/1989/0/0 for(1ms):38/1489/1687/502
# -> p3 us med/p10/p90/max 6.2/4.5/11.3/589.6 over50 1 | true 200/200 | idle 1/12/10/245
# -> run 1 avail_mib 8068 slack_ns 1
# -> p1 us med/p10/p90 -1000:3.8/3.7/4.1 -100:3.7/3.7/3.9 -50:3.7/3.7/3.8 -25:3.7/3.7/4.0 0:3.7/3.7/3.9
# -> p1 us med/p10/p90 25:28.1/28.0/28.3 50:53.1/53.0/53.3 100:103.1/103.0/103.3 1000:1003.6/1003.4/1004.4
# -> p1 early/300 0:0 25:0 50:0 100:0 | min_us 0:3.6 25:27.9 50:52.9 100:102.9 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:3/0/0/0 -50:4/0/0/0 -25:9/0/0/0 0:3/0/0/0 25:1/308/0/0 50:1/316/0/0 100:2/329/0/0 1000:0/398/253/0
# -> p2 us med/p10/p90 for(0ms):3.9/3.8/4.0 for(-1ms):3.8/3.7/3.9 until(now):3.8/3.7/3.9 for(1ms):1003.6/1003.5/1004.0
# -> p2 try_lock ns/call 12.1/12.1/12.1 | true 0 | idle for(0ms):13/0/0/0 for(-1ms):29/0/0/0 until(now):44/0/0/0 for(1ms):3/2261/1821/0
# -> p3 us med/p10/p90/max 6.1/4.5/11.0/12.4 over50 0 | true 200/200 | idle 0/57/65/232
# -> run 2 avail_mib 8109 slack_ns 50000
# -> p1 us med/p10/p90 -1000:3.8/3.8/4.7 -100:3.8/3.7/4.1 -50:3.8/3.7/4.1 -25:28.1/28.0/28.3 0:53.1/53.0/53.3
# -> p1 us med/p10/p90 25:78.1/78.0/78.3 50:103.1/102.9/103.4 100:153.1/153.0/153.4 1000:1053.7/1053.4/1054.6
# -> p1 early/300 0:18 25:7 50:20 100:13 | min_us 0:4.1 25:28.5 50:52.8 100:103.8 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:2/0/0/0 -50:12/0/0/0 -25:0/300/0/0 0:4/293/0/0 25:0/309/0/0 50:0/310/0/0 100:0/322/0/0 1000:3/209/248/90
# -> p2 us med/p10/p90 for(0ms):53.3/53.1/53.4 for(-1ms):3.8/3.8/3.9 until(now):53.2/53.1/53.4 for(1ms):1053.7/1053.5/1054.6
# -> p2 try_lock ns/call 12.1/12.1/12.1 | true 0 | idle for(0ms):7/1977/0/0 for(-1ms):0/0/0/0 until(now):6/1982/0/0 for(1ms):0/1512/1708/483
# -> p3 us med/p10/p90/max 5.5/4.4/10.4/20.0 over50 0 | true 200/200 | idle 0/67/101/217
# -> run 2 avail_mib 8089 slack_ns 1
# -> p1 us med/p10/p90 -1000:3.8/3.7/4.0 -100:3.7/3.7/3.8 -50:3.7/3.7/3.8 -25:3.7/3.7/3.8 0:3.7/3.7/3.8
# -> p1 us med/p10/p90 25:28.1/28.0/28.3 50:53.1/53.0/53.3 100:103.1/103.0/103.3 1000:1003.6/1003.4/1003.9
# -> p1 early/300 0:0 25:0 50:0 100:0 | min_us 0:3.6 25:27.5 50:52.9 100:102.9 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:4/0/0/0 -50:5/0/0/0 -25:8/0/0/0 0:8/0/0/0 25:4/311/0/0 50:0/304/0/0 100:0/327/0/0 1000:0/345/255/0
# -> p2 us med/p10/p90 for(0ms):3.9/3.8/4.1 for(-1ms):3.8/3.7/3.9 until(now):3.8/3.7/3.9 for(1ms):1003.7/1003.5/1004.0
# -> p2 try_lock ns/call 12.1/12.1/12.1 | true 0 | idle for(0ms):0/0/0/0 for(-1ms):3/0/0/0 until(now):12/0/0/0 for(1ms):1/2265/1826/0
# -> p3 us med/p10/p90/max 6.3/4.4/11.1/13.3 over50 0 | true 200/200 | idle 0/18/33/241
# -> run 3 avail_mib 8100 slack_ns 50000
# -> p1 us med/p10/p90 -1000:3.8/3.7/3.9 -100:3.7/3.7/3.9 -50:3.7/3.7/3.8 -25:28.1/28.0/28.2 0:53.1/53.0/53.3
# -> p1 us med/p10/p90 25:78.1/78.0/78.3 50:103.1/86.6/103.3 100:153.1/153.0/153.3 1000:1053.7/1053.5/1054.4
# -> p1 early/300 0:13 25:9 50:33 100:9 | min_us 0:4.2 25:28.1 50:53.0 100:104.7 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:1/0/0/0 -50:5/0/0/0 -25:0/300/0/0 0:1/297/0/0 25:0/311/0/0 50:0/311/0/0 100:0/321/0/0 1000:2/212/251/82
# -> p2 us med/p10/p90 for(0ms):53.2/53.1/53.4 for(-1ms):3.8/3.7/3.9 until(now):53.2/53.0/53.4 for(1ms):1053.7/1053.5/1054.7
# -> p2 try_lock ns/call 12.1/12.1/12.2 | true 0 | idle for(0ms):6/1984/0/0 for(-1ms):33/0/0/0 until(now):9/1990/0/0 for(1ms):1/1576/1692/494
# -> p3 us med/p10/p90/max 6.0/4.3/10.4/16.2 over50 0 | true 200/200 | idle 0/76/111/207
# -> run 3 avail_mib 8085 slack_ns 1
# -> p1 us med/p10/p90 -1000:3.8/3.7/4.0 -100:3.7/3.7/3.8 -50:3.7/3.7/3.8 -25:3.7/3.7/3.8 0:3.7/3.7/3.8
# -> p1 us med/p10/p90 25:28.2/28.0/28.3 50:53.2/53.0/53.3 100:103.2/103.0/103.3 1000:1003.6/1003.4/1003.9
# -> p1 early/300 0:0 25:0 50:0 100:0 | min_us 0:3.6 25:28.0 50:53.0 100:102.9 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:0/0/0/0 -50:0/0/0/0 -25:0/0/0/0 0:0/0/0/0 25:0/311/0/0 50:1/333/0/0 100:0/316/0/0 1000:0/330/271/0
# -> p2 us med/p10/p90 for(0ms):3.9/3.8/4.1 for(-1ms):3.8/3.7/3.9 until(now):3.8/3.7/3.9 for(1ms):1003.7/1003.5/1004.0
# -> p2 try_lock ns/call 12.1/12.1/12.1 | true 0 | idle for(0ms):2/0/0/0 for(-1ms):8/0/0/0 until(now):10/0/0/0 for(1ms):3/2206/1828/0
# -> p3 us med/p10/p90/max 6.2/4.5/11.1/17.9 over50 0 | true 200/200 | idle 0/8/16/262
# -> run 4 avail_mib 8092 slack_ns 50000
# -> p1 us med/p10/p90 -1000:3.8/3.7/4.4 -100:3.8/3.7/4.0 -50:3.8/3.7/3.9 -25:28.1/28.0/28.3 0:53.1/52.9/53.3
# -> p1 us med/p10/p90 25:78.1/77.9/78.3 50:103.1/102.9/103.3 100:153.1/153.0/153.3 1000:1053.7/1053.5/1054.5
# -> p1 early/300 0:14 25:15 50:21 100:13 | min_us 0:4.2 25:28.7 50:53.7 100:103.0 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:0/0/0/0 -50:0/0/0/0 -25:0/300/0/0 0:1/299/0/0 25:0/312/0/0 50:0/318/0/0 100:0/326/0/0 1000:2/275/262/72
# -> p2 us med/p10/p90 for(0ms):53.2/53.1/53.4 for(-1ms):3.8/3.8/4.0 until(now):53.2/53.1/53.4 for(1ms):1053.7/1053.5/1054.7
# -> p2 try_lock ns/call 12.1/12.1/13.2 | true 0 | idle for(0ms):3/1976/0/0 for(-1ms):0/0/0/0 until(now):6/1986/0/0 for(1ms):2/1505/1711/492
# -> p3 us med/p10/p90/max 5.8/4.4/11.1/1268.7 over50 2 | true 200/200 | idle 0/89/45/227
# -> run 4 avail_mib 8095 slack_ns 1
# -> p1 us med/p10/p90 -1000:3.8/3.7/4.0 -100:3.7/3.7/3.9 -50:3.7/3.7/3.9 -25:3.7/3.7/3.8 0:3.7/3.7/3.9
# -> p1 us med/p10/p90 25:28.1/28.0/28.3 50:53.1/53.0/53.3 100:103.1/103.0/103.3 1000:1003.6/1003.4/1003.9
# -> p1 early/300 0:0 25:0 50:0 100:0 | min_us 0:3.6 25:27.8 50:52.7 100:102.9 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:5/0/0/0 -50:4/0/0/0 -25:4/0/0/0 0:5/0/0/0 25:2/310/0/0 50:2/304/0/0 100:0/340/0/0 1000:1/370/243/0
# -> p2 us med/p10/p90 for(0ms):3.8/3.8/4.0 for(-1ms):3.8/3.7/3.9 until(now):3.8/3.7/3.9 for(1ms):1003.6/1003.4/1004.0
# -> p2 try_lock ns/call 12.1/12.1/12.1 | true 0 | idle for(0ms):0/0/0/0 for(-1ms):0/0/0/0 until(now):11/0/0/0 for(1ms):2/2198/1844/0
# -> p3 us med/p10/p90/max 5.9/4.5/10.2/14.5 over50 0 | true 200/200 | idle 0/22/16/256
# -> run 5 avail_mib 8089 slack_ns 50000
# -> p1 us med/p10/p90 -1000:3.8/3.8/4.2 -100:3.8/3.7/4.0 -50:3.8/3.7/3.9 -25:28.1/28.0/28.3 0:53.1/53.0/53.3
# -> p1 us med/p10/p90 25:78.1/78.0/78.3 50:103.1/103.0/103.3 100:153.1/152.9/153.3 1000:1053.6/1053.4/1054.6
# -> p1 early/300 0:15 25:15 50:15 100:28 | min_us 0:4.2 25:27.9 50:53.0 100:102.9 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:12/0/0/0 -50:16/0/0/0 -25:0/300/0/0 0:2/295/0/0 25:0/307/0/0 50:0/308/0/0 100:0/318/0/0 1000:3/195/257/95
# -> p2 us med/p10/p90 for(0ms):53.2/53.1/53.4 for(-1ms):3.8/3.8/3.9 until(now):53.2/53.1/53.4 for(1ms):1053.7/1053.5/1054.6
# -> p2 try_lock ns/call 12.1/12.1/12.3 | true 0 | idle for(0ms):8/1978/0/0 for(-1ms):0/0/0/0 until(now):5/1980/0/0 for(1ms):1/1471/1703/489
# -> p3 us med/p10/p90/max 5.7/4.4/11.0/12.2 over50 0 | true 200/200 | idle 0/11/9/252
# -> run 5 avail_mib 8105 slack_ns 1
# -> p1 us med/p10/p90 -1000:3.8/3.7/3.9 -100:3.7/3.7/3.8 -50:3.7/3.7/3.8 -25:3.7/3.7/3.8 0:3.7/3.7/3.8
# -> p1 us med/p10/p90 25:28.1/28.0/28.3 50:53.1/53.0/53.3 100:103.2/103.0/103.4 1000:1003.6/1003.3/1003.9
# -> p1 early/300 0:0 25:0 50:0 100:0 | min_us 0:3.6 25:27.9 50:52.9 100:103.0 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:0/0/0/0 -50:2/0/0/0 -25:0/0/0/0 0:1/0/0/0 25:0/304/0/0 50:0/302/0/0 100:0/349/0/0 1000:1/355/244/0
# -> p2 us med/p10/p90 for(0ms):3.8/3.8/4.1 for(-1ms):3.8/3.8/3.9 until(now):3.8/3.7/3.9 for(1ms):1003.6/1003.4/1004.1
# -> p2 try_lock ns/call 12.1/12.1/12.1 | true 0 | idle for(0ms):0/0/0/0 for(-1ms):0/0/0/0 until(now):5/0/0/0 for(1ms):3/2204/1843/0
# -> p3 us med/p10/p90/max 5.6/4.5/11.2/105.9 over50 1 | true 200/200 | idle 0/29/30/240
# -> run 6 avail_mib 8102 slack_ns 50000
# -> p1 us med/p10/p90 -1000:3.8/3.7/4.0 -100:3.8/3.7/3.9 -50:3.7/3.7/3.9 -25:28.1/28.0/28.3 0:53.1/53.0/53.3
# -> p1 us med/p10/p90 25:78.1/78.0/78.3 50:103.1/103.0/103.3 100:153.1/153.0/153.3 1000:1053.7/1053.4/1054.4
# -> p1 early/300 0:12 25:12 50:9 100:16 | min_us 0:6.1 25:27.8 50:54.7 100:102.8 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:4/0/0/0 -50:7/0/0/0 -25:0/300/0/0 0:1/298/0/0 25:0/312/0/0 50:0/312/0/0 100:0/322/0/0 1000:0/195/251/96
# -> p2 us med/p10/p90 for(0ms):53.2/53.1/53.4 for(-1ms):3.8/3.7/3.9 until(now):53.2/53.1/53.4 for(1ms):1053.7/1053.5/1054.5
# -> p2 try_lock ns/call 12.1/12.1/12.1 | true 0 | idle for(0ms):6/1986/0/0 for(-1ms):11/0/0/0 until(now):13/1983/0/0 for(1ms):0/1453/1711/501
# -> p3 us med/p10/p90/max 5.6/4.3/10.8/22.5 over50 0 | true 200/200 | idle 0/49/14/292
# -> run 6 avail_mib 8076 slack_ns 1
# -> p1 us med/p10/p90 -1000:3.8/3.7/3.9 -100:3.7/3.7/4.1 -50:3.7/3.7/3.8 -25:3.7/3.7/3.9 0:3.7/3.7/4.1
# -> p1 us med/p10/p90 25:28.2/28.0/28.3 50:53.2/53.0/53.3 100:103.2/103.0/103.3 1000:1003.6/1003.4/1003.9
# -> p1 early/300 0:0 25:0 50:0 100:0 | min_us 0:3.6 25:28.0 50:52.9 100:103.0 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:25/0/0/0 -50:16/0/0/0 -25:18/0/0/0 0:23/0/0/0 25:0/305/0/0 50:0/307/0/0 100:0/351/0/0 1000:0/361/246/0
# -> p2 us med/p10/p90 for(0ms):3.8/3.8/4.1 for(-1ms):3.8/3.7/3.9 until(now):3.8/3.7/4.1 for(1ms):1003.6/1003.4/1004.1
# -> p2 try_lock ns/call 12.1/12.1/12.2 | true 0 | idle for(0ms):0/0/0/0 for(-1ms):13/0/0/0 until(now):108/0/0/0 for(1ms):40/2257/1826/0
# -> p3 us med/p10/p90/max 6.0/4.4/11.2/20.2 over50 0 | true 200/200 | idle 0/10/21/261
# -> run 7 avail_mib 8072 slack_ns 50000
# -> p1 us med/p10/p90 -1000:3.8/3.7/4.4 -100:3.8/3.7/4.0 -50:3.8/3.7/3.9 -25:28.1/28.0/28.3 0:53.1/53.0/53.3
# -> p1 us med/p10/p90 25:78.1/78.0/78.3 50:103.1/102.9/103.4 100:153.2/153.0/153.4 1000:1053.7/1053.5/1054.6
# -> p1 early/300 0:15 25:15 50:24 100:14 | min_us 0:4.2 25:27.9 50:52.6 100:103.0 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:0/0/0/0 -50:0/0/0/0 -25:0/297/0/0 0:3/293/0/0 25:0/307/0/0 50:0/307/0/0 100:0/321/0/0 1000:1/239/240/85
# -> p2 us med/p10/p90 for(0ms):53.2/53.1/53.4 for(-1ms):3.8/3.7/3.9 until(now):53.2/53.1/53.3 for(1ms):1053.7/1053.5/1054.5
# -> p2 try_lock ns/call 12.1/12.1/12.2 | true 0 | idle for(0ms):6/1987/0/0 for(-1ms):0/0/0/0 until(now):7/1993/0/0 for(1ms):1/1644/1717/456
# -> p3 us med/p10/p90/max 5.9/4.4/10.5/12.0 over50 0 | true 200/200 | idle 0/36/42/254
# -> run 7 avail_mib 8089 slack_ns 1
# -> p1 us med/p10/p90 -1000:3.8/3.7/4.0 -100:3.7/3.7/3.8 -50:3.7/3.7/3.9 -25:3.7/3.7/3.8 0:3.7/3.7/3.8
# -> p1 us med/p10/p90 25:28.1/28.0/28.3 50:53.1/53.0/53.3 100:103.1/103.0/103.3 1000:1003.6/1003.4/1003.9
# -> p1 early/300 0:0 25:0 50:0 100:0 | min_us 0:3.6 25:28.0 50:52.9 100:102.5 | not ETIMEDOUT 0
# -> p1 idle -1000:0/0/0/0 -100:3/0/0/0 -50:10/0/0/0 -25:12/0/0/0 0:13/0/0/0 25:2/308/0/0 50:0/314/0/0 100:1/333/0/0 1000:0/343/263/0
# -> p2 us med/p10/p90 for(0ms):3.9/3.8/4.0 for(-1ms):3.8/3.7/3.9 until(now):3.8/3.7/3.9 for(1ms):1003.6/1003.4/1004.0
# -> p2 try_lock ns/call 12.1/12.1/12.1 | true 0 | idle for(0ms):0/0/0/0 for(-1ms):32/0/0/0 until(now):71/0/0/0 for(1ms):1/2234/1827/0
# -> p3 us med/p10/p90/max 5.8/4.4/10.7/14.7 over50 0 | true 200/200 | idle 0/5/8/245
# -> loadavg after 2.60 2.50 2.47
python3 summary.py runs.txt
# -> slack_ns 50000, 7 runs; medians of run medians, us
# ->   point       median  min-max of runs  pred  excess  early/calls  idle P/C1E/C6/C10 per call
# ->   off -1000      3.8         3.8-3.8     0     3.8               0.00/0.00/0.00/0.00
# ->   off -100       3.8         3.7-3.8     0     3.8               0.01/0.00/0.00/0.00
# ->   off -50        3.8         3.7-3.8     0     3.8               0.02/0.00/0.00/0.00
# ->   off -25       28.1       28.1-28.1    25     3.1               0.00/1.00/0.00/0.00
# ->   off +0        53.1       53.1-53.1    50     3.1  105/2100     0.01/0.98/0.00/0.00
# ->   off +25       78.1       78.1-78.1    75     3.1  98/2100      0.00/1.03/0.00/0.00
# ->   off +50      103.1     103.1-103.1   100     3.1  141/2100     0.00/1.04/0.00/0.00
# ->   off +100     153.1     153.1-153.2   150     3.1  116/2100     0.00/1.07/0.00/0.00
# ->   off +1000   1053.7   1053.6-1053.7  1050     3.7               0.01/0.73/0.84/0.29
# ->   for(0ms)      53.2       53.2-53.3    50     3.2               0.00/0.99/0.00/0.00
# ->   for(-1ms)      3.8         3.8-3.8     0     3.8               0.00/0.00/0.00/0.00
# ->   until(now)    53.2       53.2-53.2    50     3.2               0.00/0.99/0.00/0.00
# ->   for(1ms)    1053.7   1053.7-1053.7  1050     3.7               0.00/0.76/0.85/0.24
# ->   try_lock ns/call median, min-max 12.1 12.1-12.1; true returns 0
# ->   p3 t_ret-t_unlock us: median, min-max 5.8 5.5-6.2; medians of p10 4.4, p90 10.8; max 1268.7; over 50 us 3
# ->   p3 true 1400/1400; idle P/C1E/C6/C10 per trial 0.00/0.24/0.24/1.21
# -> slack_ns 1, 7 runs; medians of run medians, us
# ->   point       median  min-max of runs  pred  excess  early/calls  idle P/C1E/C6/C10 per call
# ->   off -1000      3.8         3.8-3.8     0     3.8               0.00/0.00/0.00/0.00
# ->   off -100       3.7         3.7-3.7     0     3.7               0.02/0.00/0.00/0.00
# ->   off -50        3.7         3.7-3.7     0     3.7               0.02/0.00/0.00/0.00
# ->   off -25        3.7         3.7-3.7     0     3.7               0.02/0.00/0.00/0.00
# ->   off +0         3.7         3.7-3.7     0     3.7  0/2100       0.03/0.00/0.00/0.00
# ->   off +25       28.1       28.1-28.2    25     3.1  0/2100       0.00/1.03/0.00/0.00
# ->   off +50       53.1       53.1-53.2    50     3.1  0/2100       0.00/1.04/0.00/0.00
# ->   off +100     103.1     103.1-103.2   100     3.1  0/2100       0.00/1.12/0.00/0.00
# ->   off +1000   1003.6   1003.6-1003.6  1000     3.6               0.00/1.19/0.85/0.00
# ->   for(0ms)       3.9         3.8-3.9     0     3.9               0.00/0.00/0.00/0.00
# ->   for(-1ms)      3.8         3.8-3.8     0     3.8               0.01/0.00/0.00/0.00
# ->   until(now)     3.8         3.8-3.8     0     3.8               0.02/0.00/0.00/0.00
# ->   for(1ms)    1003.6   1003.6-1003.7  1000     3.6               0.00/1.12/0.92/0.00
# ->   try_lock ns/call median, min-max 12.1 12.1-12.1; true returns 0
# ->   p3 t_ret-t_unlock us: median, min-max 6.0 5.6-6.3; medians of p10 4.5, p90 11.1; max 105.9; over 50 us 1
# ->   p3 true 1400/1400; idle P/C1E/C6/C10 per trial 0.00/0.11/0.14/1.24
```

</details>

Mọi lần gọi của phần 1 đều trả `ETIMEDOUT` (`not ETIMEDOUT 0` ở cả 14 lần chạy). Thời gian trả về, trung vị của 7 lần chạy, tính bằng µs:

<div align="center">

| Hạn chót so với lúc gọi | Slack 50 µs | Slack 1 ns |
|---:|---:|---:|
| -1000 µs | 3.8 | 3.8 |
| -100 µs | 3.8 | 3.7 |
| -50 µs | 3.8 | 3.7 |
| -25 µs | 28.1 | 3.7 |
| 0 | 53.1 | 3.7 |
| +25 µs | 78.1 | 28.1 |
| +50 µs | 103.1 | 53.1 |
| +100 µs | 153.1 | 103.1 |
| +1000 µs | 1053.7 | 1003.6 |

</div>

Trung vị của các lần chạy lệch nhau nhiều nhất 0.1 µs ở mỗi điểm. Mọi điểm khớp với một công thức: thời gian trả về bằng $\max(d + s, 0) + c$, với $d$ là hạn chót trừ lúc gọi và $s$ là slack. $\max(d + s, 0)$ là khoảng từ lúc gọi tới mốc muộn, hay 0 khi mốc muộn đã qua. Script tổng hợp in giá trị này ở cột `pred`, và phần dư ở cột `excess`. Phần dư $c$ phụ thuộc vào việc thread có ngủ không:

- **3.7-3.8 µs khi mốc muộn đã qua lúc bật timer.** Đó là các hạn chót -1000, -100 và -50 µs với slack mặc định, và mọi hạn chót từ 0 trở xuống với slack 1 ns. -50 µs là ranh giới: mốc muộn rơi đúng vào lúc gọi, và timer được bật sau đó. Cột `idle` cho thấy CPU 2 gần như không nghỉ trong các lần gọi này, nên thread không ngủ. $c$ là giá của cả lời gọi: glibc, vào kernel, xếp hàng, bật timer, ngắt, rồi trở về.
- **3.1 µs sau mốc muộn khi thread đã ngủ.** CPU 2 yêu cầu nghỉ ở `C1E` khoảng một lần mỗi lời gọi. $c$ khi đó là phần sau mốc muộn: ngắt, CPU ra khỏi trạng thái nghỉ, đánh thức thread, rồi trở về. Với các lần chờ 1 ms, CPU 2 yêu cầu nghỉ ở `C6` hay `C10`, và $c$ tăng lên 3.6-3.7 µs. Một core chỉ vào trạng thái nghỉ khi mọi hardware thread của nó đều yêu cầu ([`cpuidle.rst`, dòng 68-75](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/pm/cpuidle.rst#L68-L75)). Lab không đo CPU 1, thread kia của cùng core (`smt_siblings 1-2`), nên không biết core có thật sự vào `C6` hay `C10` không.

Slack 1 ns bỏ đúng 50 µs ở mọi điểm có ngủ: từ 78.1 xuống 28.1, từ 103.1 xuống 53.1, từ 1053.7 xuống 1003.6 µs. Các điểm -25 và 0 chuyển từ "ngủ tới mốc muộn" sang "chạy ngay".

Một số lần gọi trả về sớm hơn mốc muộn. Chương trình đếm một lần gọi là sớm khi nó trả về trước mốc muộn ít nhất 5 µs (`p1 early`). Với slack mặc định, số lần sớm là 105, 98, 141 và 116 trên 2100 lần gọi ở các điểm 0, +25, +50 và +100 µs. Với slack 1 ns thì không có lần sớm nào (`0/2100`), vì hai mốc chỉ cách nhau 1 ns. Không lần gọi nào trả về trước mốc sớm: `min_us` trừ hạn chót nhỏ nhất là 27.5 - 25 = 2.5 µs.

Lần gọi sớm đi theo nhánh "ngắt khác rơi vào giữa hai mốc" ở mục 5.1. Khi chế độ high resolution đang bật, timer của futex chỉ chạy trong `hrtimer_interrupt`, hàm xử lý ngắt timer cục bộ (local timer interrupt) của CPU ([`hrtimer.c`, dòng 1815](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L1815)). Đường của tick có gọi `hrtimer_run_queues`, nhưng hàm này trả về ngay ở chế độ đó ([`hrtimer.c`, dòng 1904-1905](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L1904-L1905)). Ngắt của thiết bị, như ổ đĩa hay card đồ họa, không đi qua hai hàm này. Vậy chỉ một ngắt timer cục bộ được hẹn cho timer khác mới làm lần gọi về sớm. Tick của scheduler là một ngắt như vậy, vì nó là một hrtimer riêng của mỗi CPU ([`tick-sched.c`, dòng 1554-1556](https://github.com/torvalds/linux/blob/v6.8/kernel/time/tick-sched.c#L1554-L1556)). `/proc/interrupts` đếm ngắt timer cục bộ của từng CPU ở dòng `LOC` ([`irq.c`, dòng 68-71](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/irq.c#L68-L71)).

Lab dưới đây đếm `LOC` của CPU 2 quanh một loạt lời gọi `pthread_mutex_clocklock` trên mutex đang bị giữ, với cùng cách ghim như trên. Timer của mỗi lần gọi hết hạn đúng một lần. Nó chạy ở ngắt hẹn cho chính nó tại mốc muộn, hay ở một ngắt khác rơi vào giữa hai mốc. Ngắt khác đằng nào cũng xảy ra, nên `LOC` bằng số ngắt của chính các lần gọi cộng số ngắt khác. Script tổng hợp tính tần số ngắt khác (`rate/s`) từ đó. Nếu ngắt khác rơi ngẫu nhiên so với lời gọi, tỉ lệ lần sớm bằng tần số nhân độ rộng cửa sổ (`pred%`). Cửa sổ (`window_us`) là slack trừ 5 µs trừ $c$, với $c$ đo trong cùng lần chạy. Sáu chế độ chạy xen kẽ, mỗi chế độ 7 lần:

<div align="center">

| Chế độ | Slack | Hạn chót so với lúc gọi | Trước mỗi lần gọi |
|:---|---:|:---|:---|
| `spin` | | Không gọi, CPU 2 chạy bận 1 s | |
| `default_4_0` | 50 µs | 0, +25, +50, +100 µs | Không có gì |
| `default_4_1000` | 50 µs | 0, +25, +50, +100 µs | Chạy bận ngẫu nhiên 0-1000 µs |
| `200000_4_1000` | 200 µs | 0, +25, +50, +100 µs | Chạy bận ngẫu nhiên 0-1000 µs |
| `1_4_0` | 1 ns | 0, +25, +50, +100 µs | Không có gì |
| `default_9_0` | 50 µs | Chín điểm của phần 1 ở trên | Đọc bộ đếm trạng thái nghỉ, như phần 1 |

</div>

Chu kỳ của tick là 1000 µs, nên khoảng chạy bận ngẫu nhiên 0-1000 µs làm pha của tick lúc bắt đầu mỗi lần gọi thành ngẫu nhiên. Chạy bận không bật timer nào:

<details>
<summary>Code (tick.cpp)</summary>

```cpp
// Counts the local timer interrupts (LOC) of CPU 2 around a series of
// pthread_mutex_clocklock calls on a held mutex, to check whether the other
// timer interrupts of CPU 2 explain the calls that return before the late
// mark. Arguments: the timer slack ("default" or a number of ns), the point
// set ("4": deadlines 0, +25, +50, +100 us after the call; "9": the loop of
// part 1 of section 5.2, nine points and the reads of the idle-state counters
// around every call) and the bound in us of a random busy wait before each
// call (0: none); or "spin": no calls, CPU 2 busy-waits 1 s. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread tick.cpp -o /tmp/tick
//   /tmp/tick default 4 0
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

constexpr int wait_cpu = 2;
constexpr int hold_cpu = 4;
constexpr int rounds = 3000;
constexpr long long spin_ns = 1000000000LL;
const std::vector<int> points4 = {0, 25, 50, 100};
const std::vector<int> points9 = {-1000, -100, -50, -25, 0, 25, 50, 100, 1000};

std::timed_mutex m;
std::atomic<int> held{0};
int release_pipe[2];

long long now_ns() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

void pin(int cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  pthread_setaffinity_np(pthread_self(), sizeof set, &set);
}

// Every line of /proc/interrupts: label -> count in the column of wait_cpu.
// A read of this file returns about one page, so it is read in a loop.
std::map<std::string, long long> read_irqs(int fd) {
  static char buf[1 << 18];
  size_t len = 0;
  for (ssize_t n; (n = pread(fd, buf + len, sizeof buf - 1 - len, len)) > 0;) len += n;
  buf[len] = 0;
  std::istringstream in(buf);
  std::string line;
  std::getline(in, line);
  std::istringstream header(line);
  std::string name;
  int column = 0;
  while (header >> name && name != "CPU" + std::to_string(wait_cpu)) ++column;
  std::map<std::string, long long> counts;
  while (std::getline(in, line)) {
    std::istringstream words(line);
    std::string label, word;
    words >> label;
    for (int i = 0; i <= column && words >> word; ++i)
      if (i == column) counts[label.substr(0, label.size() - 1)] = atoll(word.c_str());
  }
  return counts;
}

std::vector<int> open_idle_counters() {
  std::vector<int> fds;
  for (int s = 0;; ++s) {
    std::string path = "/sys/devices/system/cpu/cpu" + std::to_string(wait_cpu) +
                       "/cpuidle/state" + std::to_string(s) + "/usage";
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return fds;
    fds.push_back(fd);
  }
}

std::vector<long long> read_idle_counters(const std::vector<int>& fds) {
  std::vector<long long> v;
  for (int fd : fds) {
    char buf[32] = {};
    [[maybe_unused]] ssize_t n = pread(fd, buf, sizeof buf - 1, 0);
    v.push_back(atoll(buf));
  }
  return v;
}

long long voluntary_switches(long* involuntary) {
  rusage ru;
  getrusage(RUSAGE_THREAD, &ru);
  *involuntary = ru.ru_nivcsw;
  return ru.ru_nvcsw;
}

void holder() {
  pin(hold_cpu);
  m.lock();
  held = 1;
  char c;
  [[maybe_unused]] ssize_t r = read(release_pipe[0], &c, 1);
  m.unlock();
}

int main(int, char** argv) {
  bool spin = strcmp(argv[1], "spin") == 0;
  if (!spin && strcmp(argv[1], "default") != 0) prctl(PR_SET_TIMERSLACK, atol(argv[1]));
  long slack_ns = prctl(PR_GET_TIMERSLACK);
  std::vector<int> points;
  int jitter_us = 0;
  if (!spin) {
    points = argv[2][0] == '9' ? points9 : points4;
    jitter_us = atoi(argv[3]);
  }
  pin(wait_cpu);
  int irq_fd = open("/proc/interrupts", O_RDONLY);
  [[maybe_unused]] int r = pipe(release_pipe);
  std::thread h(holder);
  while (!held) {
  }

  pthread_mutex_t* mh = m.native_handle();
  std::mt19937 rng(1);
  std::uniform_int_distribution<long long> pause_ns(0, jitter_us * 1000LL);
  std::vector<std::vector<long long>> elapsed(points.size());
  bool idle_reads = points.size() == 9;
  std::vector<int> idle_fds = open_idle_counters();
  auto one_round = [&](bool keep) {
    for (size_t k = 0; k < points.size(); ++k) {
      if (jitter_us) {
        long long until = now_ns() + pause_ns(rng);
        while (now_ns() < until) {
        }
      }
      if (idle_reads) read_idle_counters(idle_fds);
      long long t0 = now_ns();
      long long d = t0 + points[k] * 1000LL;
      timespec deadline{(time_t)(d / 1000000000), (long)(d % 1000000000)};
      pthread_mutex_clocklock(mh, CLOCK_MONOTONIC, &deadline);
      long long t1 = now_ns();
      if (idle_reads) read_idle_counters(idle_fds);
      if (keep) elapsed[k].push_back(t1 - t0);
    }
  };
  for (int i = 0; i < 20; ++i) one_round(false);
  for (auto& v : elapsed) v.reserve(rounds);

  long ivcsw_a, ivcsw_b;
  auto irq_a = read_irqs(irq_fd);
  auto idle_a = read_idle_counters(idle_fds);
  long long start = now_ns();
  long long vcsw_a = voluntary_switches(&ivcsw_a);
  if (spin)
    while (now_ns() - start < spin_ns) {
    }
  for (int i = 0; i < rounds && !spin; ++i) one_round(true);
  long long vcsw_b = voluntary_switches(&ivcsw_b);
  long long end = now_ns();
  auto idle_b = read_idle_counters(idle_fds);
  auto irq_b = read_irqs(irq_fd);

  [[maybe_unused]] ssize_t w = write(release_pipe[1], "x", 1);
  h.join();

  long long calls = rounds * (long long)points.size();
  printf("slack_ns %ld points %zu jitter_us %d calls %lld wall_ms %.1f loc %lld vcsw %lld ivcsw %ld\n",
         slack_ns, points.size(), jitter_us, calls, (end - start) / 1e6,
         irq_b["LOC"] - irq_a["LOC"], vcsw_b - vcsw_a, ivcsw_b - ivcsw_a);
  printf("other_irqs");
  for (auto& [label, count] : irq_b)
    if (label != "LOC" && count != irq_a[label]) printf(" %s:%lld", label.c_str(), count - irq_a[label]);
  printf("\n");
  printf("idle entries POLL/C1E/C6/C10");
  for (size_t s = 0; s < idle_a.size(); ++s) printf("%s%lld", s ? "/" : " ", idle_b[s] - idle_a[s]);
  printf("\n");
  if (spin) return 0;
  // Per point, with x = elapsed - late mark (x = elapsed when the late mark is
  // already past at the call): early calls (x < -5 us), their mean x, near
  // calls (-5 <= x < 0 us), and the median x of the other calls.
  printf("point early/mean_x/near/c_med us");
  for (size_t k = 0; k < points.size(); ++k) {
    double late_us = std::max(points[k] + slack_ns / 1000.0, 0.0);
    int early = 0, near = 0;
    double early_sum = 0;
    std::vector<double> c;
    for (long long e : elapsed[k]) {
      double x = e / 1000.0 - late_us;
      if (x < -5) {
        ++early;
        early_sum += x;
      } else if (x < 0) {
        ++near;
      } else {
        c.push_back(x);
      }
    }
    std::nth_element(c.begin(), c.begin() + c.size() / 2, c.end());
    printf(" %d:%d/%.1f/%d/%.2f", points[k], early, early ? early_sum / early : 0, near,
           c[c.size() / 2]);
  }
  printf("\n");
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs /tmp/tick 7 times per mode, the six modes interleaved, each run alone
# under /tmp/lab.lock, and prints the kernel and machine state around them.
#   bash run.sh > runs.txt
grep -E '^CONFIG_HZ=|^CONFIG_NO_HZ|^CONFIG_HIGH_RES_TIMERS' /boot/config-$(uname -r)
echo "nohz_full $(cat /sys/devices/system/cpu/nohz_full)"
echo "cmdline nohz: $(grep -o 'nohz[^ ]*' /proc/cmdline || echo none)"
echo "cpuidle governor $(cat /sys/devices/system/cpu/cpuidle/current_governor_ro)"
for c in 2 4; do
  d=/sys/devices/system/cpu/cpu$c
  echo "cpu$c governor $(cat $d/cpufreq/scaling_governor)" \
    "epp $(cat $d/cpufreq/energy_performance_preference)" \
    "smt_siblings $(cat $d/topology/thread_siblings_list)"
done
echo "ac_online $(cat /sys/class/power_supply/AC/online)"
echo "loadavg before $(cut -d' ' -f1-3 /proc/loadavg)"
for i in 1 2 3 4 5 6 7; do
  for mode in spin "default 4 0" "default 4 1000" "200000 4 1000" "1 4 0" "default 9 0"; do
    printf 'run %d mode %s avail_mib %s\n' $i "${mode// /_}" "$(free -m | awk '/^Mem/{print $7}')"
    flock /tmp/lab.lock /tmp/tick $mode
  done
done
echo "loadavg after $(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (summary.py)</summary>

```python
# Summarizes runs.txt from run.sh. Per mode and run: the calls whose timer was
# run by another interrupt (early + near, all points), the calls woken by their
# own interrupt, the other local timer interrupts (LOC - own) and their rate,
# the wake cost c, the early window, the predicted and the measured early
# fraction at the points 0, +25, +50, +100 us; then the median and min-max
# over runs, and how many interrupts per second the accounting misses compared
# with the spin rate, as a band in us around each call.
#   python3 summary.py runs.txt
import re
import statistics
import sys

runs = {}
for line in open(sys.argv[1]):
    w = line.split()
    if line.startswith("run "):
        run = {"pt": {}}
        runs.setdefault(w[3], []).append(run)
    elif line.startswith("slack_ns"):
        run.update({w[i]: float(w[i + 1]) for i in range(0, len(w), 2)})
    elif line.startswith("idle entries"):
        run["idle"] = [int(x) for x in w[3].split("/")]
    elif line.startswith("point"):
        for p, e, mx, n, c in re.findall(r"(-?\d+):(\d+)/(-?[\d.]+)/(\d+)/([\d.]+)", line):
            run["pt"][int(p)] = (int(e), float(mx), int(n), float(c))


def mr(values, fmt):
    return (fmt + " (" + fmt + "-" + fmt + ")") % (
        statistics.median(values), min(values), max(values))


main = [0, 25, 50, 100]
for mode, rs in runs.items():
    print("mode %s, %d runs" % (mode, len(rs)))
    if mode == "spin":
        for i, r in enumerate(rs, 1):
            print("  run %d wall_ms %.1f LOC %d" % (i, r["wall_ms"], r["loc"]))
        spin_rate = statistics.median(r["loc"] / r["wall_ms"] * 1000 for r in rs)
        print("  median (min-max): LOC/s %s" % mr([r["loc"] / r["wall_ms"] * 1000 for r in rs], "%.0f"))
        continue
    slack_us = rs[0]["slack_ns"] / 1000
    for r in rs:
        run_by_other = sum(e + n for e, _, n, _ in r["pt"].values())
        r["own"] = r["calls"] - run_by_other
        r["others"] = r["loc"] - r["own"]
        r["rate"] = r["others"] / r["wall_ms"] * 1000
        r["c"] = statistics.median(r["pt"][p][3] for p in main)
        r["window"] = slack_us - 5 - r["c"]
        r["pred"] = max(r["rate"] * r["window"] / 1e6, 0)
        r["early"] = sum(r["pt"][p][0] for p in main)
        r["early_pt"] = [r["pt"][p][0] / 3000 for p in main]
        r["idle_per_call"] = [x / r["calls"] for x in r["idle"]]
        r["near"] = sum(r["pt"][p][2] for p in main)
        r["missing"] = spin_rate - r["rate"]
        r["call_rate"] = r["calls"] / r["wall_ms"] * 1000
        r["band"] = r["missing"] / (spin_rate * r["call_rate"]) * 1e6
    print("  run wall_ms   LOC  calls not_slept run_by_other   own others rate/s"
          "  c_us window_us pred% early early%")
    for i, r in enumerate(rs, 1):
        print("  %3d %7.1f %5d %6d %9d %12d %5d %6d %6.0f %5.2f %9.1f %5.2f %5d %6.2f" % (
            i, r["wall_ms"], r["loc"], r["calls"], r["calls"] - r["vcsw"],
            r["calls"] - r["own"], r["own"], r["others"], r["rate"], r["c"],
            r["window"], 100 * r["pred"], r["early"], 100 * r["early"] / 12000))
    print("  median (min-max): rate/s %s, c_us %s, pred%% %s, early%% %s" % (
        mr([r["rate"] for r in rs], "%.0f"), mr([r["c"] for r in rs], "%.2f"),
        mr([100 * r["pred"] for r in rs], "%.2f"),
        mr([100 * r["early"] / 12000 for r in rs], "%.2f")))
    print("  early total %d/%d, near total %d; idle entries per call POLL/C1E/C6/C10 %s" % (
        sum(r["early"] for r in rs), 12000 * len(rs), sum(r["near"] for r in rs), "/".join(
            "%.2f" % statistics.median(r["idle_per_call"][s] for r in rs) for s in range(4))))
    print("  vs spin %.0f/s: missing/s %s, calls/s %s, band_us %s" % (
        spin_rate, mr([r["missing"] for r in rs], "%.0f"), mr([r["call_rate"] for r in rs], "%.0f"),
        mr([r["band"] for r in rs], "%.1f")))
    if slack_us > 1:
        print("  early% per point: " + ", ".join(
            "%+d: %s" % (p, mr([100 * r["early_pt"][k] for r in rs], "%.1f"))
            for k, p in enumerate(main)))
    if rs[0]["jitter_us"] > 0:
        # Early calls at +25..+100 us have x uniform on [c_e - slack, -5) when
        # the tick phase is uniform, so the mean x gives c_e, the wake cost
        # after the interrupt that ran the timer.
        c_e = []
        for r in rs:
            n = sum(r["pt"][p][0] for p in main[1:])
            mean_x = sum(r["pt"][p][0] * r["pt"][p][1] for p in main[1:]) / n
            c_e.append(2 * mean_x + slack_us + 5)
        print("  c_e_us from the mean x of early calls: %s" % mr(c_e, "%.1f"))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread tick.cpp -o /tmp/tick
bash run.sh > runs.txt
cat runs.txt
# -> CONFIG_NO_HZ_COMMON=y
# -> CONFIG_NO_HZ_FULL=y
# -> CONFIG_NO_HZ=y
# -> CONFIG_HIGH_RES_TIMERS=y
# -> CONFIG_HZ=1000
# -> nohz_full                 (null)
# -> cmdline nohz: none
# -> cpuidle governor menu
# -> cpu2 governor powersave epp balance_performance smt_siblings 1-2
# -> cpu4 governor powersave epp balance_performance smt_siblings 3-4
# -> ac_online 1
# -> loadavg before 3.68 3.75 4.37
# -> run 1 mode spin avail_mib 4341
# -> slack_ns 50000 points 0 jitter_us 0 calls 0 wall_ms 1000.0 loc 1002 vcsw 0 ivcsw 44
# -> other_irqs 183:152 IWI:66 TRM:1406
# -> idle entries POLL/C1E/C6/C10 0/0/0/0
# -> run 1 mode default_4_0 avail_mib 4365
# -> slack_ns 50000 points 4 jitter_us 0 calls 12000 wall_ms 1248.0 loc 12655 vcsw 12000 ivcsw 1
# -> other_irqs 164:1 183:272 CAL:229 IWI:164 RES:62 TLB:178 TRM:71
# -> idle entries POLL/C1E/C6/C10 27/12499/0/0
# -> point early/mean_x/near/c_med us 0:32/-26.3/5/2.98 25:90/-22.5/13/3.00 50:137/-11.0/36/3.02 100:188/-25.4/12/3.08
# -> run 1 mode default_4_1000 avail_mib 4171
# -> slack_ns 50000 points 4 jitter_us 1000 calls 12000 wall_ms 7352.8 loc 18761 vcsw 12000 ivcsw 69
# -> other_irqs 164:3 183:1311 CAL:63 IWI:696 NMI:1 PMI:1 RES:35 TLB:17 TRM:9647
# -> idle entries POLL/C1E/C6/C10 29/13842/0/0
# -> point early/mean_x/near/c_med us 0:119/-24.4/14/1.45 25:140/-27.1/12/1.47 50:114/-25.3/20/1.47 100:109/-24.6/20/1.50
# -> run 1 mode 200000_4_1000 avail_mib 4410
# -> slack_ns 200000 points 4 jitter_us 1000 calls 12000 wall_ms 8778.5 loc 18365 vcsw 12002 ivcsw 21
# -> other_irqs 183:845 CAL:61 IWI:379 NMI:1 PMI:1 RES:19 TLB:25 TRM:12762
# -> idle entries POLL/C1E/C6/C10 29/15858/1/0
# -> point early/mean_x/near/c_med us 0:572/-103.1/14/1.50 25:587/-101.6/18/1.51 50:596/-101.0/18/1.51 100:562/-99.4/15/1.75
# -> run 1 mode 1_4_0 avail_mib 5205
# -> slack_ns 1 points 4 jitter_us 0 calls 12000 wall_ms 575.8 loc 12541 vcsw 11999 ivcsw 0
# -> other_irqs 183:6 CAL:13 IWI:5 RES:22 TRM:27
# -> idle entries POLL/C1E/C6/C10 817/9416/0/0
# -> point early/mean_x/near/c_med us 0:0/0.0/0/3.66 25:0/0.0/0/2.98 50:0/0.0/0/2.99 100:0/0.0/0/3.00
# -> run 1 mode default_9_0 avail_mib 5211
# -> slack_ns 50000 points 9 jitter_us 0 calls 27000 wall_ms 4582.2 loc 30274 vcsw 26996 ivcsw 2
# -> other_irqs 164:3 183:68 CAL:59 IWI:13 RES:13 TLB:10 TRM:29
# -> idle entries POLL/C1E/C6/C10 111/17645/2601/812
# -> point early/mean_x/near/c_med us -1000:0/0.0/0/3.87 -100:0/0.0/0/3.81 -50:0/0.0/0/3.80 -25:9/-13.3/6/3.09 0:125/-25.3/4/3.09 25:161/-39.7/11/3.10 50:145/-37.7/10/3.11 100:143/-38.4/8/3.13 1000:95/-36.9/3/3.68
# -> run 2 mode spin avail_mib 5277
# -> slack_ns 50000 points 0 jitter_us 0 calls 0 wall_ms 1000.0 loc 1000 vcsw 0 ivcsw 2
# -> other_irqs CAL:2 TRM:1409
# -> idle entries POLL/C1E/C6/C10 0/0/0/0
# -> run 2 mode default_4_0 avail_mib 5296
# -> slack_ns 50000 points 4 jitter_us 0 calls 12000 wall_ms 1156.1 loc 12583 vcsw 12000 ivcsw 1
# -> other_irqs 183:9 CAL:1 TLB:1
# -> idle entries POLL/C1E/C6/C10 27/12501/0/0
# -> point early/mean_x/near/c_med us 0:1/-38.1/1/3.03 25:15/-20.1/20/3.04 50:187/-8.0/37/3.05 100:225/-26.2/2/3.06
# -> run 2 mode default_4_1000 avail_mib 5290
# -> slack_ns 50000 points 4 jitter_us 1000 calls 12000 wall_ms 7174.1 loc 18569 vcsw 12000 ivcsw 10
# -> other_irqs 164:1 183:333 CAL:16 IWI:132 NMI:1 PMI:1 RES:7 TLB:7 TRM:10739
# -> idle entries POLL/C1E/C6/C10 21/13870/0/0
# -> point early/mean_x/near/c_med us 0:123/-25.2/16/1.50 25:118/-25.7/16/1.50 50:122/-26.4/17/1.51 100:138/-24.4/14/1.52
# -> run 2 mode 200000_4_1000 avail_mib 5280
# -> slack_ns 200000 points 4 jitter_us 1000 calls 12000 wall_ms 8785.5 loc 18355 vcsw 11999 ivcsw 31
# -> other_irqs 164:1 183:1110 CAL:227 IWI:431 NMI:1 PMI:1 RES:23 TLB:190 TRM:12651
# -> idle entries POLL/C1E/C6/C10 34/16143/0/0
# -> point early/mean_x/near/c_med us 0:593/-104.4/17/1.49 25:581/-103.1/20/1.50 50:613/-100.3/12/1.50 100:550/-96.9/17/1.66
# -> run 2 mode 1_4_0 avail_mib 5388
# -> slack_ns 1 points 4 jitter_us 0 calls 12000 wall_ms 579.8 loc 12535 vcsw 12000 ivcsw 0
# -> other_irqs 183:54 CAL:36 IWI:19 RES:22 TLB:19 TRM:2
# -> idle entries POLL/C1E/C6/C10 619/9441/0/0
# -> point early/mean_x/near/c_med us 0:0/0.0/0/3.70 25:0/0.0/0/2.99 50:0/0.0/0/3.00 100:0/0.0/0/3.03
# -> run 2 mode default_9_0 avail_mib 5389
# -> slack_ns 50000 points 9 jitter_us 0 calls 27000 wall_ms 4687.2 loc 30659 vcsw 26995 ivcsw 2
# -> other_irqs 164:1 183:355 CAL:53 IWI:88 RES:24 TLB:9 TRM:6
# -> idle entries POLL/C1E/C6/C10 43/18028/2740/625
# -> point early/mean_x/near/c_med us -1000:0/0.0/0/3.92 -100:0/0.0/0/3.85 -50:0/0.0/0/3.84 -25:16/-10.8/13/3.14 0:119/-22.2/7/3.11 25:68/-27.6/18/3.11 50:95/-28.0/13/3.13 100:105/-31.6/7/3.16 1000:65/-30.8/10/3.79
# -> run 3 mode spin avail_mib 5417
# -> slack_ns 50000 points 0 jitter_us 0 calls 0 wall_ms 1000.0 loc 1002 vcsw 0 ivcsw 9
# -> other_irqs 183:23 IWI:5 TRM:1466
# -> idle entries POLL/C1E/C6/C10 0/0/0/0
# -> run 3 mode default_4_0 avail_mib 5428
# -> slack_ns 50000 points 4 jitter_us 0 calls 12000 wall_ms 1242.8 loc 12649 vcsw 12000 ivcsw 0
# -> other_irqs 183:247 CAL:25 IWI:108 RES:29 TLB:10 TRM:6
# -> idle entries POLL/C1E/C6/C10 21/12113/0/0
# -> point early/mean_x/near/c_med us 0:28/-29.0/6/2.99 25:70/-23.3/15/3.00 50:142/-11.1/45/3.02 100:200/-26.0/8/3.05
# -> run 3 mode default_4_1000 avail_mib 5285
# -> slack_ns 50000 points 4 jitter_us 1000 calls 12000 wall_ms 7278.2 loc 18699 vcsw 12000 ivcsw 51
# -> other_irqs 183:1180 CAL:36 IWI:511 NMI:1 PMI:1 RES:26 TLB:6 TRM:10038
# -> idle entries POLL/C1E/C6/C10 27/13885/0/0
# -> point early/mean_x/near/c_med us 0:118/-25.3/16/1.48 25:132/-25.8/12/1.48 50:110/-26.7/12/1.49 100:121/-26.6/11/1.51
# -> run 3 mode 200000_4_1000 avail_mib 5332
# -> slack_ns 200000 points 4 jitter_us 1000 calls 12000 wall_ms 8857.4 loc 18483 vcsw 12000 ivcsw 29
# -> other_irqs 164:1 183:1263 CAL:151 IWI:703 NMI:1 PMI:1 RES:25 TLB:114 TRM:11919
# -> idle entries POLL/C1E/C6/C10 41/15859/0/0
# -> point early/mean_x/near/c_med us 0:572/-105.7/15/1.50 25:563/-103.7/10/1.50 50:588/-99.1/12/1.51 100:560/-97.2/12/1.75
# -> run 3 mode 1_4_0 avail_mib 5388
# -> slack_ns 1 points 4 jitter_us 0 calls 12000 wall_ms 577.8 loc 12547 vcsw 11998 ivcsw 0
# -> other_irqs 183:60 CAL:3 IWI:23 RES:4 TLB:1 TRM:2
# -> idle entries POLL/C1E/C6/C10 736/9421/0/0
# -> point early/mean_x/near/c_med us 0:0/0.0/0/3.68 25:0/0.0/0/2.98 50:0/0.0/0/2.98 100:0/0.0/0/3.01
# -> run 3 mode default_9_0 avail_mib 5396
# -> slack_ns 50000 points 9 jitter_us 0 calls 27000 wall_ms 4700.0 loc 30836 vcsw 26995 ivcsw 2
# -> other_irqs 164:10 183:528 CAL:123 IWI:249 RES:27 TLB:62 TRM:39
# -> idle entries POLL/C1E/C6/C10 155/18475/2910/457
# -> point early/mean_x/near/c_med us -1000:0/0.0/0/3.91 -100:0/0.0/0/3.83 -50:0/0.0/0/3.82 -25:19/-12.7/14/3.10 0:132/-24.6/4/3.08 25:72/-23.6/25/3.09 50:95/-23.0/25/3.10 100:61/-30.9/11/3.12 1000:66/-30.1/1/3.83
# -> run 4 mode spin avail_mib 5450
# -> slack_ns 50000 points 0 jitter_us 0 calls 0 wall_ms 1000.0 loc 1002 vcsw 0 ivcsw 42
# -> other_irqs 183:152 IWI:69 TRM:1398
# -> idle entries POLL/C1E/C6/C10 0/0/0/0
# -> run 4 mode default_4_0 avail_mib 5419
# -> slack_ns 50000 points 4 jitter_us 0 calls 12000 wall_ms 1166.3 loc 12579 vcsw 12000 ivcsw 0
# -> other_irqs 183:94 CAL:8 IWI:29 RES:11 TLB:2 TRM:3
# -> idle entries POLL/C1E/C6/C10 26/12585/0/0
# -> point early/mean_x/near/c_med us 0:11/-29.4/3/3.04 25:38/-21.8/12/3.05 50:180/-8.6/34/3.05 100:215/-26.6/2/3.07
# -> run 4 mode default_4_1000 avail_mib 5427
# -> slack_ns 50000 points 4 jitter_us 1000 calls 12000 wall_ms 7178.4 loc 18565 vcsw 12000 ivcsw 12
# -> other_irqs 164:1 183:293 CAL:20 IWI:76 NMI:1 PMI:1 RES:13 TLB:14 TRM:10487
# -> idle entries POLL/C1E/C6/C10 28/13783/0/0
# -> point early/mean_x/near/c_med us 0:128/-26.1/17/1.51 25:111/-25.5/10/1.51 50:143/-26.1/11/1.52 100:135/-27.4/13/1.52
# -> run 4 mode 200000_4_1000 avail_mib 5414
# -> slack_ns 200000 points 4 jitter_us 1000 calls 12000 wall_ms 8736.4 loc 18318 vcsw 11999 ivcsw 0
# -> other_irqs 183:35 CAL:3 IWI:10 NMI:1 PMI:1 RES:2 TRM:12526
# -> idle entries POLL/C1E/C6/C10 27/15540/0/0
# -> point early/mean_x/near/c_med us 0:579/-104.4/18/1.52 25:601/-103.4/20/1.52 50:589/-99.2/12/1.53 100:546/-100.3/17/2.22
# -> run 4 mode 1_4_0 avail_mib 5432
# -> slack_ns 1 points 4 jitter_us 0 calls 12000 wall_ms 594.4 loc 12552 vcsw 11999 ivcsw 0
# -> other_irqs 183:6 CAL:9 IWI:8 RES:14 TLB:2 TRM:2
# -> idle entries POLL/C1E/C6/C10 664/9344/0/0
# -> point early/mean_x/near/c_med us 0:0/0.0/0/3.69 25:0/0.0/0/3.01 50:0/0.0/0/3.02 100:0/0.0/0/3.05
# -> run 4 mode default_9_0 avail_mib 5430
# -> slack_ns 50000 points 9 jitter_us 0 calls 27000 wall_ms 4555.2 loc 30155 vcsw 26992 ivcsw 1
# -> other_irqs 164:1 CAL:8 IWI:2 RES:3 TRM:13
# -> idle entries POLL/C1E/C6/C10 726/17425/2491/923
# -> point early/mean_x/near/c_med us -1000:0/0.0/0/3.82 -100:0/0.0/0/3.76 -50:0/0.0/0/3.76 -25:7/-10.3/3/3.07 0:148/-26.6/0/3.08 25:125/-41.6/9/3.08 50:161/-39.5/11/3.09 100:173/-40.5/4/3.11 1000:80/-37.2/4/3.62
# -> run 5 mode spin avail_mib 5428
# -> slack_ns 50000 points 0 jitter_us 0 calls 0 wall_ms 1000.0 loc 1001 vcsw 0 ivcsw 5
# -> other_irqs TRM:1472
# -> idle entries POLL/C1E/C6/C10 0/0/0/0
# -> run 5 mode default_4_0 avail_mib 5427
# -> slack_ns 50000 points 4 jitter_us 0 calls 12000 wall_ms 1154.9 loc 12572 vcsw 11999 ivcsw 0
# -> other_irqs CAL:3
# -> idle entries POLL/C1E/C6/C10 21/12489/0/0
# -> point early/mean_x/near/c_med us 0:3/-43.5/1/3.05 25:11/-20.7/19/3.06 50:200/-7.7/25/3.06 100:225/-26.8/4/3.07
# -> run 5 mode default_4_1000 avail_mib 5438
# -> slack_ns 50000 points 4 jitter_us 1000 calls 12000 wall_ms 7168.0 loc 18538 vcsw 12000 ivcsw 13
# -> other_irqs 183:403 CAL:8 IWI:176 NMI:1 PMI:1 RES:11 TLB:1 TRM:10838
# -> idle entries POLL/C1E/C6/C10 22/13818/0/0
# -> point early/mean_x/near/c_med us 0:124/-25.9/16/1.50 25:130/-25.4/18/1.50 50:137/-25.2/14/1.50 100:123/-28.3/22/1.51
# -> run 5 mode 200000_4_1000 avail_mib 5380
# -> slack_ns 200000 points 4 jitter_us 1000 calls 12000 wall_ms 8730.2 loc 18309 vcsw 12000 ivcsw 8
# -> other_irqs 164:1 183:218 CAL:21 IWI:102 NMI:1 PMI:1 RES:5 TRM:12882
# -> idle entries POLL/C1E/C6/C10 18/15800/0/0
# -> point early/mean_x/near/c_med us 0:588/-104.5/11/1.50 25:580/-101.4/18/1.50 50:592/-102.6/19/1.51 100:565/-101.0/13/1.95
# -> run 5 mode 1_4_0 avail_mib 5410
# -> slack_ns 1 points 4 jitter_us 0 calls 12000 wall_ms 565.5 loc 12534 vcsw 12000 ivcsw 0
# -> other_irqs CAL:1 RES:3 TRM:2
# -> idle entries POLL/C1E/C6/C10 174/9494/0/0
# -> point early/mean_x/near/c_med us 0:0/0.0/0/3.67 25:0/0.0/0/3.03 50:0/0.0/0/3.04 100:0/0.0/0/3.05
# -> run 5 mode default_9_0 avail_mib 5416
# -> slack_ns 50000 points 9 jitter_us 0 calls 27000 wall_ms 4567.3 loc 30256 vcsw 26996 ivcsw 0
# -> other_irqs 183:7 CAL:17 IWI:1 RES:3 TLB:9 TRM:16
# -> idle entries POLL/C1E/C6/C10 49/17450/2508/924
# -> point early/mean_x/near/c_med us -1000:0/0.0/0/3.84 -100:0/0.0/0/3.78 -50:0/0.0/0/3.78 -25:5/-10.8/3/3.08 0:120/-23.4/1/3.08 25:127/-40.8/5/3.09 50:129/-40.0/14/3.10 100:175/-40.3/6/3.12 1000:76/-37.1/3/3.64
# -> run 6 mode spin avail_mib 5442
# -> slack_ns 50000 points 0 jitter_us 0 calls 0 wall_ms 1000.0 loc 1001 vcsw 0 ivcsw 4
# -> other_irqs 183:5 IWI:1 RES:1 TRM:1434
# -> idle entries POLL/C1E/C6/C10 0/0/0/0
# -> run 6 mode default_4_0 avail_mib 5443
# -> slack_ns 50000 points 4 jitter_us 0 calls 12000 wall_ms 1165.9 loc 12568 vcsw 12000 ivcsw 1
# -> other_irqs 183:100 CAL:6 IWI:54 RES:15
# -> idle entries POLL/C1E/C6/C10 21/12591/0/0
# -> point early/mean_x/near/c_med us 0:6/-17.9/3/3.05 25:41/-18.0/16/3.06 50:198/-8.1/23/3.06 100:219/-26.9/4/3.08
# -> run 6 mode default_4_1000 avail_mib 5420
# -> slack_ns 50000 points 4 jitter_us 1000 calls 12000 wall_ms 7173.6 loc 18592 vcsw 12000 ivcsw 17
# -> other_irqs 183:588 CAL:10 IWI:268 NMI:1 PMI:1 RES:13 TLB:1 TRM:10521
# -> idle entries POLL/C1E/C6/C10 25/13859/0/0
# -> point early/mean_x/near/c_med us 0:119/-25.5/15/1.49 25:120/-25.7/16/1.50 50:115/-24.4/15/1.50 100:126/-29.2/16/1.51
# -> run 6 mode 200000_4_1000 avail_mib 5436
# -> slack_ns 200000 points 4 jitter_us 1000 calls 12000 wall_ms 8750.3 loc 18309 vcsw 12000 ivcsw 20
# -> other_irqs 164:3 183:222 CAL:19 IWI:136 NMI:1 PMI:1 RES:8 TLB:1 TRM:12339
# -> idle entries POLL/C1E/C6/C10 20/15625/0/0
# -> point early/mean_x/near/c_med us 0:595/-105.6/11/1.49 25:596/-101.5/23/1.50 50:603/-102.1/14/1.50 100:560/-100.3/14/1.98
# -> run 6 mode 1_4_0 avail_mib 5456
# -> slack_ns 1 points 4 jitter_us 0 calls 12000 wall_ms 564.2 loc 12532 vcsw 12000 ivcsw 0
# -> other_irqs
# -> idle entries POLL/C1E/C6/C10 250/9465/0/0
# -> point early/mean_x/near/c_med us 0:0/0.0/0/3.65 25:0/0.0/0/3.02 50:0/0.0/0/3.03 100:0/0.0/0/3.04
# -> run 6 mode default_9_0 avail_mib 5458
# -> slack_ns 50000 points 9 jitter_us 0 calls 27000 wall_ms 4620.3 loc 30517 vcsw 26991 ivcsw 1
# -> other_irqs 164:2 183:502 CAL:70 IWI:273 RES:24 TLB:38 TRM:6
# -> idle entries POLL/C1E/C6/C10 22/18295/2816/601
# -> point early/mean_x/near/c_med us -1000:0/0.0/0/3.86 -100:0/0.0/0/3.80 -50:0/0.0/0/3.79 -25:16/-11.2/11/3.08 0:135/-26.7/4/3.06 25:138/-37.4/8/3.07 50:113/-34.2/12/3.08 100:120/-35.1/6/3.10 1000:79/-35.3/2/3.70
# -> run 7 mode spin avail_mib 5392
# -> slack_ns 50000 points 0 jitter_us 0 calls 0 wall_ms 1000.0 loc 1002 vcsw 0 ivcsw 3
# -> other_irqs 183:5 TRM:1437
# -> idle entries POLL/C1E/C6/C10 0/0/0/0
# -> run 7 mode default_4_0 avail_mib 5390
# -> slack_ns 50000 points 4 jitter_us 0 calls 12000 wall_ms 1155.6 loc 12560 vcsw 12000 ivcsw 0
# -> other_irqs 183:1 CAL:1 TRM:2
# -> idle entries POLL/C1E/C6/C10 22/12474/0/0
# -> point early/mean_x/near/c_med us 0:1/-29.1/0/3.03 25:20/-20.8/20/3.04 50:190/-8.1/37/3.05 100:228/-26.6/1/3.07
# -> run 7 mode default_4_1000 avail_mib 5415
# -> slack_ns 50000 points 4 jitter_us 1000 calls 12000 wall_ms 7164.2 loc 18549 vcsw 12000 ivcsw 6
# -> other_irqs 183:289 CAL:6 IWI:165 NMI:1 PMI:1 RES:13 TRM:10641
# -> idle entries POLL/C1E/C6/C10 27/13795/0/0
# -> point early/mean_x/near/c_med us 0:134/-24.9/17/1.50 25:133/-26.3/16/1.50 50:131/-25.9/12/1.51 100:121/-26.9/23/1.52
# -> run 7 mode 200000_4_1000 avail_mib 5437
# -> slack_ns 200000 points 4 jitter_us 1000 calls 12000 wall_ms 8734.3 loc 18312 vcsw 11999 ivcsw 2
# -> other_irqs 164:2 183:9 CAL:9 IWI:4 NMI:1 PMI:1 RES:3 TLB:2 TRM:12846
# -> idle entries POLL/C1E/C6/C10 23/15687/0/0
# -> point early/mean_x/near/c_med us 0:574/-103.9/16/1.50 25:594/-102.5/23/1.50 50:600/-102.6/15/1.51 100:562/-101.3/17/2.58
# -> run 7 mode 1_4_0 avail_mib 5425
# -> slack_ns 1 points 4 jitter_us 0 calls 12000 wall_ms 564.6 loc 12539 vcsw 12000 ivcsw 0
# -> other_irqs CAL:1
# -> idle entries POLL/C1E/C6/C10 232/9481/0/0
# -> point early/mean_x/near/c_med us 0:0/0.0/0/3.66 25:0/0.0/0/3.00 50:0/0.0/0/3.00 100:0/0.0/0/3.03
# -> run 7 mode default_9_0 avail_mib 5419
# -> slack_ns 50000 points 9 jitter_us 0 calls 27000 wall_ms 4614.0 loc 30503 vcsw 26994 ivcsw 2
# -> other_irqs 164:17 183:500 CAL:74 IWI:216 RES:36 TLB:21 TRM:34
# -> idle entries POLL/C1E/C6/C10 126/18434/2767/592
# -> point early/mean_x/near/c_med us -1000:0/0.0/0/3.84 -100:0/0.0/0/3.78 -50:0/0.0/0/3.77 -25:11/-11.1/8/3.04 0:116/-26.3/0/3.03 25:149/-36.3/14/3.05 50:202/-36.7/10/3.06 100:138/-39.5/12/3.09 1000:94/-33.6/4/3.70
# -> loadavg after 3.53 3.65 4.23
python3 summary.py runs.txt
# -> mode spin, 7 runs
# ->   run 1 wall_ms 1000.0 LOC 1002
# ->   run 2 wall_ms 1000.0 LOC 1000
# ->   run 3 wall_ms 1000.0 LOC 1002
# ->   run 4 wall_ms 1000.0 LOC 1002
# ->   run 5 wall_ms 1000.0 LOC 1001
# ->   run 6 wall_ms 1000.0 LOC 1001
# ->   run 7 wall_ms 1000.0 LOC 1002
# ->   median (min-max): LOC/s 1002 (1000-1002)
# -> mode default_4_0, 7 runs
# ->   run wall_ms   LOC  calls not_slept run_by_other   own others rate/s  c_us window_us pred% early early%
# ->     1  1248.0 12655  12000         0          513 11487   1168    936  3.01      42.0  3.93   447   3.73
# ->     2  1156.1 12583  12000         0          488 11512   1071    926  3.04      42.0  3.89   428   3.57
# ->     3  1242.8 12649  12000         0          514 11486   1163    936  3.01      42.0  3.93   440   3.67
# ->     4  1166.3 12579  12000         0          495 11505   1074    921  3.05      42.0  3.86   444   3.70
# ->     5  1154.9 12572  12000         1          488 11512   1060    918  3.06      41.9  3.85   439   3.66
# ->     6  1165.9 12568  12000         0          510 11490   1078    925  3.06      41.9  3.88   464   3.87
# ->     7  1155.6 12560  12000         0          497 11503   1057    915  3.04      42.0  3.84   439   3.66
# ->   median (min-max): rate/s 925 (915-936), c_us 3.04 (3.01-3.06), pred% 3.88 (3.84-3.93), early% 3.67 (3.57-3.87)
# ->   early total 3101/84000, near total 404; idle entries per call POLL/C1E/C6/C10 0.00/1.04/0.00/0.00
# ->   vs spin 1002/s: missing/s 77 (66-87), calls/s 10292 (9615-10391), band_us 7.5 (6.8-8.4)
# ->   early% per point: +0: 0.2 (0.0-1.1), +25: 1.3 (0.4-3.0), +50: 6.2 (4.6-6.7), +100: 7.3 (6.3-7.6)
# -> mode default_4_1000, 7 runs
# ->   run wall_ms   LOC  calls not_slept run_by_other   own others rate/s  c_us window_us pred% early early%
# ->     1  7352.8 18761  12000         0          548 11452   7309    994  1.47      43.5  4.33   482   4.02
# ->     2  7174.1 18569  12000         0          564 11436   7133    994  1.50      43.5  4.32   501   4.17
# ->     3  7278.2 18699  12000         0          532 11468   7231    994  1.48      43.5  4.32   481   4.01
# ->     4  7178.4 18565  12000         0          568 11432   7133    994  1.52      43.5  4.32   517   4.31
# ->     5  7168.0 18538  12000         0          584 11416   7122    994  1.50      43.5  4.32   514   4.28
# ->     6  7173.6 18592  12000         0          542 11458   7134    994  1.50      43.5  4.33   480   4.00
# ->     7  7164.2 18549  12000         0          587 11413   7136    996  1.50      43.5  4.33   519   4.33
# ->   median (min-max): rate/s 994 (994-996), c_us 1.50 (1.47-1.52), pred% 4.32 (4.32-4.33), early% 4.17 (4.00-4.33)
# ->   early total 3494/84000, near total 431; idle entries per call POLL/C1E/C6/C10 0.00/1.15/0.00/0.00
# ->   vs spin 1002/s: missing/s 8 (6-8), calls/s 1673 (1632-1675), band_us 4.9 (3.5-5.1)
# ->   early% per point: +0: 4.1 (3.9-4.5), +25: 4.3 (3.7-4.7), +50: 4.1 (3.7-4.8), +100: 4.1 (3.6-4.6)
# ->   c_e_us from the mean x of early calls: 2.3 (2.0-4.1)
# -> mode 200000_4_1000, 7 runs
# ->   run wall_ms   LOC  calls not_slept run_by_other   own others rate/s  c_us window_us pred% early early%
# ->     1  8778.5 18365  12000        -2         2382  9618   8747    996  1.51     193.5 19.28  2317  19.31
# ->     2  8785.5 18355  12000         1         2403  9597   8758    997  1.50     193.5 19.29  2337  19.48
# ->     3  8857.4 18483  12000         0         2332  9668   8815    995  1.50     193.5 19.26  2283  19.02
# ->     4  8736.4 18318  12000         1         2382  9618   8700    996  1.52     193.5 19.27  2315  19.29
# ->     5  8730.2 18309  12000         0         2386  9614   8695    996  1.50     193.5 19.27  2325  19.38
# ->     6  8750.3 18309  12000         0         2416  9584   8725    997  1.50     193.5 19.29  2354  19.62
# ->     7  8734.3 18312  12000         1         2401  9599   8713    998  1.50     193.5 19.30  2330  19.42
# ->   median (min-max): rate/s 996 (995-998), c_us 1.50 (1.50-1.52), pred% 19.28 (19.26-19.30), early% 19.38 (19.02-19.62)
# ->   early total 16261/84000, near total 441; idle entries per call POLL/C1E/C6/C10 0.00/1.32/0.00/0.00
# ->   vs spin 1002/s: missing/s 6 (4-7), calls/s 1371 (1355-1375), band_us 4.1 (3.2-5.0)
# ->   early% per point: +0: 19.3 (19.1-19.8), +25: 19.6 (18.8-20.0), +50: 19.9 (19.6-20.4), +100: 18.7 (18.2-18.8)
# ->   c_e_us from the mean x of early calls: 3.0 (0.7-5.0)
# -> mode 1_4_0, 7 runs
# ->   run wall_ms   LOC  calls not_slept run_by_other   own others rate/s  c_us window_us pred% early early%
# ->     1   575.8 12541  12000         1            0 12000    541    940  3.00      -8.0  0.00     0   0.00
# ->     2   579.8 12535  12000         0            0 12000    535    923  3.01      -8.0  0.00     0   0.00
# ->     3   577.8 12547  12000         2            0 12000    547    947  3.00      -8.0  0.00     0   0.00
# ->     4   594.4 12552  12000         1            0 12000    552    929  3.04      -8.0  0.00     0   0.00
# ->     5   565.5 12534  12000         0            0 12000    534    944  3.04      -8.0  0.00     0   0.00
# ->     6   564.2 12532  12000         0            0 12000    532    943  3.04      -8.0  0.00     0   0.00
# ->     7   564.6 12539  12000         0            0 12000    539    955  3.01      -8.0  0.00     0   0.00
# ->   median (min-max): rate/s 943 (923-955), c_us 3.01 (3.00-3.04), pred% 0.00 (0.00-0.00), early% 0.00 (0.00-0.00)
# ->   early total 0/84000, near total 0; idle entries per call POLL/C1E/C6/C10 0.05/0.79/0.00/0.00
# ->   vs spin 1002/s: missing/s 59 (47-79), calls/s 20841 (20188-21269), band_us 2.8 (2.2-3.8)
# -> mode default_9_0, 7 runs
# ->   run wall_ms   LOC  calls not_slept run_by_other   own others rate/s  c_us window_us pred% early early%
# ->     1  4582.2 30274  27000         4          720 26280   3994    872  3.10      41.9  3.65   574   4.78
# ->     2  4687.2 30659  27000         5          536 26464   4195    895  3.12      41.9  3.75   387   3.23
# ->     3  4700.0 30836  27000         5          525 26475   4361    928  3.09      41.9  3.89   360   3.00
# ->     4  4555.2 30155  27000         8          725 26275   3880    852  3.08      41.9  3.57   607   5.06
# ->     5  4567.3 30256  27000         4          664 26336   3920    858  3.09      41.9  3.60   551   4.59
# ->     6  4620.3 30517  27000         9          644 26356   4161    901  3.08      41.9  3.78   506   4.22
# ->     7  4614.0 30503  27000         6          758 26242   4261    923  3.05      41.9  3.87   605   5.04
# ->   median (min-max): rate/s 895 (852-928), c_us 3.09 (3.05-3.12), pred% 3.75 (3.57-3.89), early% 4.59 (3.00-5.06)
# ->   early total 3590/84000, near total 259; idle entries per call POLL/C1E/C6/C10 0.00/0.67/0.10/0.02
# ->   vs spin 1002/s: missing/s 107 (74-150), calls/s 5852 (5745-5927), band_us 18.5 (12.9-25.3)
# ->   early% per point: +0: 4.2 (3.9-4.9), +25: 4.2 (2.3-5.4), +50: 4.3 (3.2-6.7), +100: 4.6 (2.0-5.8)
```

</details>

Kết quả:

- **Tick chạy 1000 lần mỗi giây, và gần như không có ngắt timer nào khác.** Kernel có `CONFIG_HZ=1000`. Khi CPU 2 chạy bận, `LOC` là 1000-1002 mỗi giây (`spin`). Mọi hrtimer khác trên CPU 2 vì vậy thêm nhiều nhất 1002 - 1000 = 2 ngắt mỗi giây.
- **Mỗi lần gọi có một ngắt của riêng nó.** Với slack 1 ns, không lần nào về sớm (`early total 0/84000`). `LOC` trừ số lần gọi còn 943 (923-955) ngắt mỗi giây, gần tần số của tick.
- **Tick vẫn chạy trong các lần ngủ ngắn.** Khi có timer sắp chạy trong vòng một chu kỳ tick, hay governor của cpuidle chờ CPU thức dậy trong khoảng đó, tick được để chạy ([`cpuidle.rst`, dòng 221-239](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/pm/cpuidle.rst#L221-L239)). Các lần ngủ ở bốn điểm đều ngắn hơn một chu kỳ tick, và CPU 2 chỉ yêu cầu `POLL` hay `C1E`. Ở hai chế độ chạy bận ngẫu nhiên, tần số ngắt khác là 994 (994-996) và 996 (995-998) mỗi giây, gần 1002 của CPU bận.
- **Khi pha của tick ngẫu nhiên, mô hình khớp với số đo.** Với slack 50 µs, mô hình dự đoán 4.32% (4.32-4.33) lần sớm, và lab đo được 4.17% (4.00-4.33). Bốn điểm có trung vị 4.1-4.3%. Với slack 200 µs, mô hình dự đoán 19.28% (19.26-19.30), lab đo được 19.38% (19.02-19.62). Cửa sổ rộng gấp 193.5 / 43.5 = 4.4 lần thì tỉ lệ lần sớm lớn gấp 19.38 / 4.17 = 4.6 lần, ở cùng tần số tick.
- **Không có khoảng chạy bận, tỉ lệ ở từng điểm phụ thuộc vào nhịp của vòng lặp.** `default_4_0` cho tổng 3.67% (3.57-3.87), gần mô hình. Từng điểm thì khác hẳn nhau: 0.2% ở điểm 0, 1.3% ở +25, 6.2% ở +50, 7.3% ở +100 µs. Vòng lặp và tick đều tuần hoàn, nên tick không rơi ngẫu nhiên trong mỗi lần gọi. Lab không trace vị trí của tick, nên đây là suy luận. Khoảng chạy bận ngẫu nhiên chỉ đổi điều này, và nó làm bốn điểm bằng nhau.
- **Số lần sớm ở phần 1 là giá trị của pha.** Vòng của phần 1, chạy lại ở chế độ `default_9_0`, cho 4.59% (3.00-5.06) mỗi lần chạy, và 2.0-5.8% ở điểm +100 µs. Ở phần 1, số lần sớm của điểm +50 µs đi từ 9 tới 33 trên 300 lần gọi giữa các lần chạy. Bốn số 105, 98, 141 và 116 vì vậy không đo một xác suất chung. Các ngắt timer khác cũng không giải thích được điểm nào cao hơn mô hình: chúng chỉ có nhiều nhất 2 mỗi giây, và ngắt thiết bị không chạy hrtimer.

Hai điều lab không giải thích. Ở các chế độ không có khoảng chạy bận, `LOC` thiếu 77 (66-87) và 107 (74-150) ngắt mỗi giây so với 1002 của CPU bận (`missing/s`). Phần dư $c$ là 3.04 µs (3.01-3.06) khi không có khoảng chạy bận, như 3.1 µs ở bảng trên, nhưng chỉ 1.50 µs (1.47-1.52) khi có. CPU 2 ở cả hai chế độ đều yêu cầu `C1E`, và lab không đo nguyên nhân.

### 5.3. Khoảng chờ bằng 0, âm và quá lớn

Phần 2 của chương trình ở mục 5.2 cho kết quả sau, trung vị của 7 lần chạy:

<div align="center">

| Lời gọi | Slack 50 µs | Slack 1 ns |
|:---|---:|---:|
| `try_lock()` | 12.1 ns | 12.1 ns |
| `try_lock_for(0ms)` | 53.2 µs | 3.9 µs |
| `try_lock_until(steady_clock::now())` | 53.2 µs | 3.8 µs |
| `try_lock_for(-1ms)` | 3.8 µs | 3.8 µs |
| `try_lock_for(1ms)` | 1053.7 µs | 1003.6 µs |

</div>

Mọi lời gọi đều trả `false` (`true returns 0`). Cả ba lời gọi giữa có cùng kết quả với `try_lock()`, nhưng giá khác hẳn:

- **`try_lock_for(0ms)` ngủ gần trọn một slack.** libstdc++ không có nhánh riêng cho khoảng chờ 0 (mục 3.1), nên hạn chót là giờ `steady_clock` lúc đó. Đó là T5 ở mục 5.1: mốc sớm đã qua khi timer được bật, mốc muộn còn khoảng 50 µs. Lời gọi mất 53.2 µs, so với 12.1 ns của `try_lock()`. `try_lock_until(steady_clock::now())` cũng vậy.
- **`try_lock_for(-1ms)` chỉ là một lần vào kernel.** Hạn chót đã qua 1 ms, nên cả mốc muộn cũng đã qua, và timer chạy ngay. Lời gọi mất 3.8 µs, như điểm -1000 µs ở mục 5.2, bất kể slack.
- **Slack 1 ns đưa `try_lock_for(0ms)` về 3.9 µs.** Mốc muộn khi đó đã qua lúc bật timer.

> `try_lock_for(0ms)` không phải `try_lock()`. Hai lời gọi trả cùng kết quả, nhưng trên mutex đang bị giữ, `try_lock_for(0ms)` vào kernel và ngủ tới mốc muộn của timer.

Chuẩn C++ đòi khoảng chờ nhỏ hơn hay bằng 0 thì hàm thử lấy mutex "without blocking (as if by calling try_lock())" (mục 2.1). Kết quả trả về đúng như vậy, nhưng libstdc++ 11 vẫn gọi futex, và với slack mặc định thì thread ngủ trên timer. Code cần thử lấy mutex mà không chờ thì gọi `try_lock()`. Khi khoảng chờ là phần còn lại của một hạn chót lớn hơn, nên kiểm trước:

```cpp
bool lock_with_budget(std::timed_mutex& m, std::chrono::nanoseconds left) {
  if (left <= left.zero())
    return m.try_lock();
  return m.try_lock_for(left);
}
```

Con số 12.1 ns của `try_lock()` phụ thuộc vào tần số của core. Một lần `try_lock()` thất bại tốn khoảng 24.3 chu kỳ, và 12.1 ns là giá đó ở 2.01 GHz, tần số của core khi thread ngủ 1 ms giữa các lô. Chương trình dưới đây đo điều này bằng chu kỳ của core, qua bộ đếm PMU của chính thread. Nó lặp lại các lô 1000 lời gọi `try_lock()` của phần 2, và đổi đúng một biến: khoảng ngủ giữa hai lô, 0 hay 1000 µs. Mỗi kiểu chạy 7 lần, xen kẽ nhau:

<details>
<summary>Code (trylock_rate.cpp)</summary>

```cpp
// Cost of try_lock() on a held std::timed_mutex in ns and in core cycles, with
// and without a sleep between batches. Argument: the sleep between batches in
// us. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread trylock_rate.cpp -o /tmp/trylock_rate
//   /tmp/trylock_rate 0
//   /tmp/trylock_rate 1000
#include <linux/perf_event.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

constexpr int wait_cpu = 2;
constexpr int hold_cpu = 4;
constexpr int batches = 2000;
constexpr int batch = 1000;

std::timed_mutex m;

long long now_ns() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

void pin(int cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  pthread_setaffinity_np(pthread_self(), sizeof set, &set);
}

// User-mode core cycles of the calling thread, counted by the P-core PMU.
int open_cycles() {
  int pmu_type = 0;
  std::ifstream("/sys/bus/event_source/devices/cpu_core/type") >> pmu_type;
  perf_event_attr attr;
  memset(&attr, 0, sizeof attr);
  attr.size = sizeof attr;
  attr.type = PERF_TYPE_HARDWARE;
  attr.config = ((unsigned long long)pmu_type << 32) | PERF_COUNT_HW_CPU_CYCLES;
  attr.exclude_kernel = 1;
  attr.exclude_hv = 1;
  return syscall(SYS_perf_event_open, &attr, 0, -1, -1, 0);
}

long long read_cycles(int fd) {
  long long v = 0;
  [[maybe_unused]] ssize_t n = read(fd, &v, sizeof v);
  return v;
}

double pct(std::vector<double> v, double q) {
  std::sort(v.begin(), v.end());
  return v[(size_t)(q * (v.size() - 1) + 0.5)];
}

int main(int, char** argv) {
  long sleep_us = atol(argv[1]);
  pin(wait_cpu);
  std::thread h([] {
    pin(hold_cpu);
    m.lock();
    std::this_thread::sleep_for(std::chrono::seconds(10));
    m.unlock();
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  int fd = open_cycles();
  std::vector<double> ns_per_call, cycles_per_call, ghz;
  int trues = 0;
  for (int b = -20; b < batches; ++b) {
    long long c0 = read_cycles(fd);
    long long t0 = now_ns();
    for (int i = 0; i < batch; ++i) trues += m.try_lock();
    long long t1 = now_ns();
    long long c1 = read_cycles(fd);
    if (b >= 0) {
      ns_per_call.push_back((t1 - t0) / (double)batch);
      cycles_per_call.push_back((c1 - c0) / (double)batch);
      ghz.push_back((c1 - c0) / (double)(t1 - t0));
    }
    if (sleep_us) {
      timespec d{0, sleep_us * 1000};
      clock_nanosleep(CLOCK_MONOTONIC, 0, &d, nullptr);
    }
  }
  printf("sleep_us %ld | ns/call %.1f/%.1f/%.1f | cycles/call %.1f/%.1f/%.1f |"
         " GHz %.2f/%.2f/%.2f | true %d\n",
         sleep_us, pct(ns_per_call, 0.5), pct(ns_per_call, 0.1), pct(ns_per_call, 0.9),
         pct(cycles_per_call, 0.5), pct(cycles_per_call, 0.1), pct(cycles_per_call, 0.9),
         pct(ghz, 0.5), pct(ghz, 0.1), pct(ghz, 0.9), trues);
  h.detach();
}
```

</details>

<details>
<summary>Code (rate_summary.py)</summary>

```python
# Median and min-max over runs of the per-run medians printed by trylock_rate.
#   python3 rate_summary.py rate.txt
import re
import statistics
import sys

rows = {}
for line in open(sys.argv[1]):
    sleep_us = int(line.split()[1])
    meds = [float(x) for x in re.findall(r" ([\d.]+)/[\d.]+/[\d.]+", line)]
    rows.setdefault(sleep_us, []).append(meds)
for sleep_us, rs in rows.items():
    print("sleep_us %d, %d runs:" % (sleep_us, len(rs)), end="")
    for i, (name, fmt) in enumerate([("ns/call", "%.1f"), ("cycles/call", "%.1f"),
                                     ("GHz", "%.2f")]):
        col = [r[i] for r in rs]
        print((" %s " + fmt + " (" + fmt + "-" + fmt + ")") % (
            name, statistics.median(col), min(col), max(col)), end=";" if i < 2 else "\n")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread trylock_rate.cpp -o /tmp/trylock_rate
for c in 2 4; do d=/sys/devices/system/cpu/cpu$c; echo cpu$c $(cat $d/cpufreq/scaling_governor $d/cpufreq/energy_performance_preference $d/topology/thread_siblings_list); done
# -> cpu2 powersave balance_performance 1-2
# -> cpu4 powersave balance_performance 3-4
cat /sys/class/power_supply/AC/online /proc/sys/kernel/perf_event_paranoid
# -> 1
# -> 1
cut -d' ' -f1-3 /proc/loadavg
# -> 2.25 2.35 2.41
for i in 1 2 3 4 5 6 7; do for s in 0 1000; do flock /tmp/lab.lock /tmp/trylock_rate $s; done; done | tee rate.txt
# -> sleep_us 0 | ns/call 5.6/5.1/9.3 | cycles/call 24.2/24.2/24.3 | GHz 4.31/2.61/4.73 | true 0
# -> sleep_us 1000 | ns/call 12.1/12.1/12.8 | cycles/call 24.4/24.3/24.5 | GHz 2.01/1.91/2.02 | true 0
# -> sleep_us 0 | ns/call 12.0/6.2/12.1 | cycles/call 24.2/24.2/24.3 | GHz 2.01/2.01/3.92 | true 0
# -> sleep_us 1000 | ns/call 12.1/12.1/12.7 | cycles/call 24.3/24.3/24.5 | GHz 2.01/1.91/2.02 | true 0
# -> sleep_us 0 | ns/call 11.5/6.0/12.1 | cycles/call 24.2/24.2/24.3 | GHz 2.11/2.01/4.02 | true 0
# -> sleep_us 1000 | ns/call 12.1/12.1/12.8 | cycles/call 24.4/24.3/24.6 | GHz 2.02/1.91/2.03 | true 0
# -> sleep_us 0 | ns/call 13.0/7.0/17.6 | cycles/call 35.2/35.2/35.3 | GHz 2.71/2.00/5.01 | true 0
# -> sleep_us 1000 | ns/call 12.1/12.1/12.8 | cycles/call 24.3/24.3/24.5 | GHz 2.01/1.91/2.02 | true 0
# -> sleep_us 0 | ns/call 11.5/6.0/12.1 | cycles/call 24.2/24.2/24.3 | GHz 2.11/2.01/4.02 | true 0
# -> sleep_us 1000 | ns/call 12.1/12.1/12.8 | cycles/call 24.3/24.3/24.5 | GHz 2.01/1.91/2.02 | true 0
# -> sleep_us 0 | ns/call 12.0/6.5/12.1 | cycles/call 24.2/24.2/24.3 | GHz 2.01/2.01/3.71 | true 0
# -> sleep_us 1000 | ns/call 12.1/12.1/12.8 | cycles/call 24.4/24.3/24.5 | GHz 2.01/1.91/2.02 | true 0
# -> sleep_us 0 | ns/call 12.0/5.9/12.1 | cycles/call 24.2/24.2/24.3 | GHz 2.01/2.01/4.11 | true 0
# -> sleep_us 1000 | ns/call 12.1/12.1/12.7 | cycles/call 24.3/24.3/24.5 | GHz 2.01/1.91/2.02 | true 0
cut -d' ' -f1-3 /proc/loadavg
# -> 2.20 2.34 2.41
python3 rate_summary.py rate.txt
# -> sleep_us 0, 7 runs: ns/call 12.0 (5.6-13.0); cycles/call 24.2 (24.2-35.2); GHz 2.11 (2.01-4.31)
# -> sleep_us 1000, 7 runs: ns/call 12.1 (12.1-12.1); cycles/call 24.3 (24.3-24.4); GHz 2.01 (2.01-2.02)
```

</details>

Một lần `try_lock()` thất bại tốn 24.2-24.4 chu kỳ ở 13 trong 14 lần chạy, dù có ngủ giữa các lô hay không. Khi có ngủ 1 ms giữa các lô, như ở phần 2 của mục 5.2, core chạy ở 2.01-2.02 GHz, và 24.3 chu kỳ chia 2.01 GHz là 12.1 ns. Khi không ngủ, tần số không ổn định, với trung vị từng lần chạy từ 2.01 tới 4.31 GHz, nên số ns mỗi lời gọi dao động từ 5.6 tới 13.0. Một lần chạy không ngủ tốn 35.2 chu kỳ (p10 35.2, p90 35.3). Lab không tìm ra lý do của lần chạy này.

Khoảng chờ quá lớn hỏng theo cách khác. `try_lock_for` đổi khoảng chờ sang `steady_clock::duration`, tức nanosecond, bằng `duration_cast` ([`mutex`, dòng 149](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L149)). Với `milliseconds`, phép đổi là một phép nhân với 1000000 trên số nguyên 64 bit có dấu ([`chrono`, dòng 231-242](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/chrono#L231-L242)). Chuẩn định nghĩa phép đổi đúng như vậy: khi "CF::num != 1 and CF::den == 1", kết quả là `static_cast<CR>(d.count()) * static_cast<CR>(CF::num)` ([[time.duration.cast]/2](https://timsong-cpp.github.io/cppwp/n4861/time.duration.cast#2)). Kết quả của một phép tính không vừa kiểu của nó thì hành vi không xác định ([[expr.pre]/4](https://timsong-cpp.github.io/cppwp/n4861/expr.pre#4)). Chuẩn viết: "the result is not mathematically defined or not in the range of representable values for its type, the behavior is undefined".

`milliseconds::max()` là $2^{63} - 1$ ms ([`chrono`, dòng 631-632](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/chrono#L631-L632), [dòng 435-437](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/chrono#L435-L437)), nên phép nhân tràn. Chương trình dưới đây gọi ba lời gọi trên mutex đang bị giữ: `try_lock_for(milliseconds::max())`, `try_lock_for(hours(300000))` và `try_lock_until(steady_clock::time_point::max())`. Thread chính giữ mutex 300 ms trước mỗi lời gọi, nên lời gọi nào chờ thì chỉ lấy được mutex ở lần unlock đó. Script ghép đặt giờ `now` của chương trình cạnh hạn chót trong strace. Lab chỉ phân biệt trả ngay với chờ 300 ms, nên không ghim thread:

<details>
<summary>Code (overflow_waits.cpp)</summary>

```cpp
// Shows what std::timed_mutex::try_lock_for and try_lock_until do with very
// large waits: milliseconds::max(), hours(300000) and time_point::max().
// The main thread holds the mutex for 300 ms before each call; a call that
// waits can only succeed at that unlock.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread overflow_waits.cpp -o /tmp/overflow_waits
//   /tmp/overflow_waits
#include <semaphore.h>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

using std::chrono::steady_clock;

static std::timed_mutex mtx;
static sem_t go, done;

static bool call_case(int n) {
  switch (n) {
    case 1: return mtx.try_lock_for(std::chrono::milliseconds::max());
    case 2: return mtx.try_lock_for(std::chrono::hours(300000));
    default: return mtx.try_lock_until(steady_clock::time_point::max());
  }
}

static const char* case_name(int n) {
  switch (n) {
    case 1: return "try_lock_for(milliseconds::max())";
    case 2: return "try_lock_for(hours(300000))";
    default: return "try_lock_until(time_point::max())";
  }
}

static void waiter() {
  for (int n = 1; n <= 3; ++n) {
    sem_wait(&go);
    steady_clock::time_point before = steady_clock::now();
    bool ok = call_case(n);
    steady_clock::time_point after = steady_clock::now();
    if (ok) mtx.unlock();
    long long ns = before.time_since_epoch().count();
    std::chrono::duration<double, std::milli> ms = after - before;
    std::printf("case %d %-34s now %lld.%09lld s  result %-5s  elapsed %.1f ms\n", n,
                case_name(n), ns / 1000000000, ns % 1000000000, ok ? "true" : "false",
                ms.count());
    sem_post(&done);
  }
}

int main() {
  std::printf("ns of milliseconds::max(): %lld\n",
              static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::milliseconds::max())
                                         .count()));
  std::printf("ns of hours(300000):       %lld\n",
              static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::hours(300000))
                                         .count()));
  std::printf("time_point::max() ns:      %lld\n",
              static_cast<long long>(steady_clock::time_point::max().time_since_epoch().count()));
  std::fflush(stdout);
  sem_init(&go, 0, 0);
  sem_init(&done, 0, 0);
  std::thread t(waiter);
  for (int n = 1; n <= 3; ++n) {
    mtx.lock();
    sem_post(&go);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    mtx.unlock();
    sem_wait(&done);
  }
  t.join();
}
```

</details>

<details>
<summary>Code (deadline_delta.py)</summary>

```python
# Pairs each case's "now" (program output) with the deadline of the futex
# wait that the same case made (strace file of the waiting thread), and prints
# deadline - now in seconds, computed in integer nanoseconds.
# Run: python3 deadline_delta.py run.txt trace.<pid of the waiting thread>
import re
import sys


def to_ns(sec, nsec):
    return int(sec) * 10**9 + int(nsec)


nows = re.findall(r"^case (\d) \S+ +now (\d+)\.(\d{9}) s", open(sys.argv[1]).read(), re.M)
waits = re.findall(r"tv_sec=(\d+), tv_nsec=(\d+)\}.*= (.*)$", open(sys.argv[2]).read(), re.M)
for (case, now_s, now_ns), (dl_s, dl_ns, result) in zip(nows, waits):
    delta = to_ns(dl_s, dl_ns) - to_ns(now_s, now_ns)
    sign = "-" if delta < 0 else ""
    sec, nsec = divmod(abs(delta), 10**9)
    print(f"case {case} deadline - now = {sign}{sec}.{nsec:09d} s  futex {result}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ --version | head -1
# -> g++ (Ubuntu 11.4.0-1ubuntu1~22.04.5) 11.4.0
strace -V | head -1
# -> strace -- version 5.16
g++ -std=c++17 -O2 -Wall -Wextra -pthread overflow_waits.cpp -o /tmp/overflow_waits
/tmp/overflow_waits
# -> ns of milliseconds::max(): -1000000
# -> ns of hours(300000):       1080000000000000000
# -> time_point::max() ns:      9223372036854775807
# -> case 1 try_lock_for(milliseconds::max())  now 46813.492835719 s  result false  elapsed 0.0 ms
# -> case 2 try_lock_for(hours(300000))        now 46813.793273393 s  result true   elapsed 300.0 ms
# -> case 3 try_lock_until(time_point::max())  now 46814.093508371 s  result true   elapsed 300.1 ms
for i in 1 2 3; do /tmp/overflow_waits; done | awk '/^case/ {printf "case %s %s result %s elapsed %d ms\n", $2, $3, $8, int($10 / 10 + 0.5) * 10}' | sort | uniq -c
# ->       3 case 1 try_lock_for(milliseconds::max()) result false elapsed 0 ms
# ->       3 case 2 try_lock_for(hours(300000)) result true elapsed 300 ms
# ->       3 case 3 try_lock_until(time_point::max()) result true elapsed 300 ms
LC_ALL=C strace -ff -qq -e trace=futex -o trace /tmp/overflow_waits > run.txt; cat run.txt
# -> ns of milliseconds::max(): -1000000
# -> ns of hours(300000):       1080000000000000000
# -> time_point::max() ns:      9223372036854775807
# -> case 1 try_lock_for(milliseconds::max())  now 46817.119220049 s  result false  elapsed 0.1 ms
# -> case 2 try_lock_for(hours(300000))        now 46817.419753785 s  result true   elapsed 300.7 ms
# -> case 3 try_lock_until(time_point::max())  now 46817.721859952 s  result true   elapsed 301.1 ms
grep -l tv_sec trace.* | wc -l
# -> 1
cat $(grep -l tv_sec trace.*)
# -> futex(0x5b392937c080, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=46817, tv_nsec=118220355}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> futex(0x5b392937c060, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY) = 0
# -> futex(0x5b392937c080, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=1080046817, tv_nsec=419753888}, FUTEX_BITSET_MATCH_ANY) = 0
# -> futex(0x5b392937c080, FUTEX_WAKE_PRIVATE, 1) = 0
# -> futex(0x5b392937c040, FUTEX_WAKE_PRIVATE, 1) = 1
# -> futex(0x5b392937c060, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY) = -1 EAGAIN (Resource temporarily unavailable)
# -> futex(0x5b392937c080, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=9223372036, tv_nsec=854775807}, FUTEX_BITSET_MATCH_ANY) = 0
# -> futex(0x5b392937c080, FUTEX_WAKE_PRIVATE, 1) = 0
# -> futex(0x5b392937c040, FUTEX_WAKE_PRIVATE, 1) = 1
cat $(grep -L tv_sec trace.*)
# -> futex(0x5b392937c080, FUTEX_WAKE_PRIVATE, 1) = 0
# -> futex(0x5b392937c060, FUTEX_WAKE_PRIVATE, 1) = 1
# -> futex(0x5b392937c080, FUTEX_WAKE_PRIVATE, 1) = 1
# -> futex(0x5b392937c040, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY) = 0
# -> futex(0x5b392937c060, FUTEX_WAKE_PRIVATE, 1) = 0
# -> futex(0x5b392937c080, FUTEX_WAKE_PRIVATE, 1) = 1
# -> futex(0x5b392937c040, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY) = 0
# -> futex(0x703e38600910, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 1271226, NULL, FUTEX_BITSET_MATCH_ANY) = 0
python3 deadline_delta.py run.txt $(grep -l tv_sec trace.*)
# -> case 1 deadline - now = -0.000999694 s  futex -1 ETIMEDOUT (Connection timed out)
# -> case 2 deadline - now = 1080000000.000000103 s  futex 0
# -> case 3 deadline - now = 9223325219.132915855 s  futex 0
python3 -c "v = (2**63 - 1) * 10**6 % 2**64; print(v - 2**64 if v >= 2**63 else v)"
# -> -1000000
python3 -c "print(300000 * 3600, 300000 * 3600 * 10**9, 2**63 - 1, divmod(2**63 - 1, 10**9), (2**63 - 1) // 10**6, (2**63 - 1) // (3600 * 10**9))"
# -> 1080000000 1080000000000000000 9223372036854775807 (9223372036, 854775807) 9223372036854 2562047
python3 -c "print(9223372036 * 10**9 + 854775807 == 2**63 - 1, round(1080000000 / (365.25 * 86400), 1), round(9223372036 / (365.25 * 86400), 1))"
# -> True 34.2 292.3
objdump -d --no-show-raw-insn -C /tmp/overflow_waits | awk '/<waiter\(\)>:/,/^$/' | grep -E "<(go|done|mtx)>|jmp +(1773|161e) |steady_clock::now|0xf4240|0xefcee47256c0000|0x225c17d04|0x32f2d7ff|clocklock"
# ->     15a6:	lea    0x2ab3(%rip),%r15        # 4060 <go>
# ->     15b1:	lea    0x2ac8(%rip),%r13        # 4080 <mtx>
# ->     15c1:	lea    0x2a78(%rip),%rbp        # 4040 <done>
# ->     15ea:	call   1260 <std::chrono::_V2::steady_clock::now()@plt>
# ->     1606:	movabs $0x225c17d04,%rax
# ->     1610:	movq   $0x32f2d7ff,0x18(%rsp)
# ->     1629:	call   1280 <pthread_mutex_clocklock@plt>
# ->     1635:	call   1260 <std::chrono::_V2::steady_clock::now()@plt>
# ->     1760:	call   1260 <std::chrono::_V2::steady_clock::now()@plt>
# ->     1765:	movabs $0xefcee47256c0000,%rsi
# ->     17a2:	jmp    161e <waiter()+0x7e>
# ->     17b0:	call   1260 <std::chrono::_V2::steady_clock::now()@plt>
# ->     17b5:	lea    -0xf4240(%rax),%rcx
# ->     17bc:	jmp    1773 <waiter()+0x1d3>
python3 -c "print(-0xf4240, 0xefcee47256c0000, 0x225c17d04, 0x32f2d7ff)"
# -> -1000000 1080000000000000000 9223372036 854775807
g++ -std=c++17 -O2 -Wall -Wextra -pthread -fsanitize=undefined overflow_waits.cpp -o /tmp/overflow_waits_ubsan
/tmp/overflow_waits_ubsan
# -> /usr/include/c++/11/chrono:240:38: runtime error: signed integer overflow: 9223372036854775807 * 1000000 cannot be represented in type 'long int'
# -> ns of milliseconds::max(): -1000000
# -> ns of hours(300000):       1080000000000000000
# -> time_point::max() ns:      9223372036854775807
# -> /usr/include/c++/11/chrono:240:38: runtime error: signed integer overflow: 9223372036854775807 * 1000000 cannot be represented in type 'long int'
# -> case 1 try_lock_for(milliseconds::max())  now 46818.437426491 s  result false  elapsed 0.3 ms
# -> case 2 try_lock_for(hours(300000))        now 46818.737664073 s  result true   elapsed 300.0 ms
# -> case 3 try_lock_until(time_point::max())  now 46819.037884191 s  result true   elapsed 300.2 ms
```

</details>

- **`milliseconds::max()` thành -1 ms.** Dòng đầu chương trình in ra là giá trị đổi được: -1000000 ns. Bản build có UBSan báo tràn số đúng ở `chrono:240:38`, dòng của phép nhân. `objdump` cho thấy GCC tính sẵn kết quả lúc compile: code gọi `steady_clock::now()` rồi trừ `0xf4240`, tức 1000000 (địa chỉ `17b5`). Hạn chót trong strace sớm hơn `now` của chương trình 0.000999694 s, và futex trả `ETIMEDOUT`. Lời gọi trả `false` sau 0.0 ms, ở cả 3 lần chạy lặp lại. Đó chính là `try_lock_for(-1ms)` ở bảng trên.
- **Giá trị -1 ms chỉ là của bản build này.** Lab chạy GCC 11.4 với `-O2`. Undefined behavior không hứa kết quả nào, nên compiler hay cờ khác có thể cho một hạn chót khác.
- **`hours(300000)` không tràn.** 300000 giờ là 1080000000000000000 ns, nhỏ hơn $2^{63} - 1$. Hạn chót trong strace là `tv_sec=1080046817`, sau `now` 1080000000 s, tức 34.2 năm. Lời gọi chờ và lấy được mutex ở lần unlock sau 300 ms.
- **`time_point::max()` không qua phép nhân nào.** `try_lock_until` với `steady_clock` chỉ tách hạn chót thành giây và nanosecond ([`mutex`, dòng 172-187](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L172-L187)). Hạn chót trong strace là `{tv_sec=9223372036, tv_nsec=854775807}`, đúng $2^{63} - 1$ ns (`True` trong Output). Kernel kẹp mọi số giây từ `KTIME_SEC_MAX` trở lên về `KTIME_MAX` ([`ktime.h`, dòng 36-42](https://github.com/torvalds/linux/blob/v6.8/include/linux/ktime.h#L36-L42), [`time64.h`, dòng 30-32](https://github.com/torvalds/linux/blob/v6.8/include/linux/time64.h#L30-L32)). Ở đây hạn chót đã bằng đúng `KTIME_MAX`. Lời gọi cũng lấy được mutex ở lần unlock.

Số lớn nhất còn đổi được sang nanosecond là 9223372036854 ms, hay 2562047 giờ. Muốn chờ không giới hạn thì gọi `lock()`, không truyền `duration::max()`.

### 5.4. Lần chờ lấy được mutex

Phần 3 của chương trình ở mục 5.2 cho thread giữ mutex trong 2 ms rồi unlock, 200 lần mỗi lần chạy. Thread chờ gọi `try_lock_for(1s)`. Chương trình đo từ lúc thread giữ bắt đầu unlock tới lúc `try_lock_for` trả về:

- **Mọi lần đều lấy được mutex** (`p3 true 1400/1400` với cả hai slack).
- **Thread chờ trả về khoảng 6 µs sau lúc unlock.** Trung vị của 7 lần chạy là 5.8 µs (5.5-6.2) với slack mặc định, và 6.0 µs (5.6-6.3) với slack 1 ns. Trung vị của p10 là 4.4 và 4.5 µs, của p90 là 10.8 và 11.1 µs.
- **Slack không có tác dụng ở đây.** Lần thức đến từ `FUTEX_WAKE` của unlock, vì word là 2 (mục 3.2), không đến từ timer. Timer bị hủy khi còn gần 1 s nữa mới tới hạn.
- **Có vài lần trả về rất muộn.** 3 trên 1400 lần chờ quá 50 µs với slack mặc định, lâu nhất 1268.7 µs, và 1 trên 1400 lần với slack 1 ns, lâu nhất 105.9 µs. Lab không tìm nguyên nhân. CPU không được tách riêng cho lab, và phần còn lại của máy giữ loadavg khoảng 2.5.

Trong các lần chờ 2 ms này, CPU 2 yêu cầu nghỉ ở `C10` khoảng 1.2 lần mỗi lần chờ. Thời gian thoát khỏi `C10` trong bảng của driver là 310 µs (dòng `state3` của Output), nhưng trung vị đo được chỉ khoảng 6 µs. Như ở mục 5.2, bộ đếm chỉ ghi số lần CPU 2 yêu cầu. Core chỉ vào `C10` khi CPU 1 cũng yêu cầu ([`cpuidle.rst`, dòng 68-75](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/pm/cpuidle.rst#L68-L75)), và lab không đo CPU 1.

Tóm lại, slack chỉ làm muộn lần chờ hết hạn, không làm muộn lần chờ lấy được mutex. Thread cần hạn chót sát hơn có thể hạ slack của riêng nó bằng `prctl(PR_SET_TIMERSLACK, ...)`. Mục 9.2 của [condition_variable.md](../../../condition_variable/condition_variable.md) đo cùng cơ chế cho condvar.

## 6. Lỗi và ca biên

Mục này xét ba ca biên: thread chủ gọi khóa có hẹn giờ trên chính mutex của nó, signal tới trong lúc chờ, và thread chủ kết thúc khi đang giữ mutex.

### 6.1. Khóa lại từ thread chủ

Chương trình dưới đây cho thread chủ gọi `pthread_mutex_clocklock` với hạn chót 100 ms trên mutex nó đang giữ, với ba loại mutex POSIX: `NORMAL`, `ERRORCHECK` và `RECURSIVE`. Sau đó nó dùng `std::recursive_timed_mutex`. Thread chủ khóa thêm một cấp bằng `try_lock_for(50ms)`. Một thread khác gọi `try_lock_for(50ms)` ba lần: khi chủ giữ hai cấp, một cấp, và khi chủ đã unlock hết. Lệnh thứ hai chạy chương trình thêm ba lần và đếm các dòng giống nhau, với thời gian làm tròn tới 10 ms:

<details>
<summary>Code</summary>

```cpp
// Shows what a timed lock returns when the calling thread already holds the
// mutex: POSIX NORMAL, ERRORCHECK and RECURSIVE mutexes, then
// std::recursive_timed_mutex with a second thread. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread owner_relock.cpp -o /tmp/owner_relock && /tmp/owner_relock
#include <pthread.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <thread>

using steady = std::chrono::steady_clock;

static double ms_since(steady::time_point t0) {
  return std::chrono::duration<double, std::milli>(steady::now() - t0).count();
}

static const char* code_name(int rc) { return rc == 0 ? "0" : strerrorname_np(rc); }

static void posix_row(int type, const char* type_name) {
  pthread_mutexattr_t attr;
  pthread_mutexattr_init(&attr);
  pthread_mutexattr_settype(&attr, type);
  pthread_mutex_t m;
  pthread_mutex_init(&m, &attr);
  pthread_mutex_lock(&m);
  timespec deadline;
  clock_gettime(CLOCK_MONOTONIC, &deadline);
  deadline.tv_nsec += 100000000;
  if (deadline.tv_nsec >= 1000000000) {
    deadline.tv_sec += 1;
    deadline.tv_nsec -= 1000000000;
  }
  auto t0 = steady::now();
  int rc = pthread_mutex_clocklock(&m, CLOCK_MONOTONIC, &deadline);
  double ms = ms_since(t0);
  std::printf("%-10s owner clocklock(+100ms) = %-9s %6.1f ms  count %u  word %d\n", type_name,
              code_name(rc), ms, m.__data.__count, m.__data.__lock);
  if (rc == 0) pthread_mutex_unlock(&m);
  pthread_mutex_unlock(&m);
}

int main() {
  posix_row(PTHREAD_MUTEX_NORMAL, "NORMAL");
  posix_row(PTHREAD_MUTEX_ERRORCHECK, "ERRORCHECK");
  posix_row(PTHREAD_MUTEX_RECURSIVE, "RECURSIVE");

  std::recursive_timed_mutex rm;
  auto count = [&] { return rm.native_handle()->__data.__count; };
  auto other_try = [&] {
    bool got = false;
    double ms = 0;
    std::thread other([&] {
      auto t0 = steady::now();
      got = rm.try_lock_for(std::chrono::milliseconds(50));
      ms = ms_since(t0);
      if (got) rm.unlock();
    });
    other.join();
    std::printf("other try_lock_for(50ms) = %-5s %6.1f ms\n", got ? "true" : "false", ms);
  };
  rm.lock();
  auto t0 = steady::now();
  bool again = rm.try_lock_for(std::chrono::milliseconds(50));
  double ms = ms_since(t0);
  std::printf("owner try_lock_for(50ms) = %-5s %6.1f ms  count %u\n", again ? "true" : "false", ms,
              count());
  other_try();
  rm.unlock();
  std::printf("owner unlock                         count %u\n", count());
  other_try();
  rm.unlock();
  std::printf("owner unlock                         count %u\n", count());
  other_try();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread owner_relock.cpp -o /tmp/owner_relock && /tmp/owner_relock
# -> NORMAL     owner clocklock(+100ms) = ETIMEDOUT  100.1 ms  count 0  word 2
# -> ERRORCHECK owner clocklock(+100ms) = EDEADLK      0.0 ms  count 0  word 1
# -> RECURSIVE  owner clocklock(+100ms) = 0            0.0 ms  count 2  word 1
# -> owner try_lock_for(50ms) = true     0.0 ms  count 2
# -> other try_lock_for(50ms) = false   50.2 ms
# -> owner unlock                         count 1
# -> other try_lock_for(50ms) = false   50.1 ms
# -> owner unlock                         count 0
# -> other try_lock_for(50ms) = true     0.0 ms
for i in 1 2 3; do /tmp/owner_relock | awk '{for (f = 1; f <= NF; f++) if ($f ~ /^[0-9]+\.[0-9]$/) $f = "about " int($f / 10 + 0.5) * 10; print}'; done | sort | uniq -c
# ->       3 ERRORCHECK owner clocklock(+100ms) = EDEADLK about 0 ms count 0 word 1
# ->       3 NORMAL owner clocklock(+100ms) = ETIMEDOUT about 100 ms count 0 word 2
# ->       6 other try_lock_for(50ms) = false about 50 ms
# ->       3 other try_lock_for(50ms) = true about 0 ms
# ->       3 owner try_lock_for(50ms) = true about 0 ms count 2
# ->       3 owner unlock                         count 0
# ->       3 owner unlock                         count 1
# ->       3 RECURSIVE owner clocklock(+100ms) = 0 about 0 ms count 2 word 1
```

</details>

Kết quả của ba loại mutex POSIX, giống nhau ở cả bốn lần chạy:

<div align="center">

| Loại mutex | Thread chủ gọi khóa có hẹn giờ | Futex word sau đó |
|:---|:---|---:|
| `NORMAL` | `ETIMEDOUT` sau 100.1 ms | 2 |
| `ERRORCHECK` | `EDEADLK` ngay | 1 |
| `RECURSIVE` | `0` ngay, `__count` lên 2 | 1 |

</div>

Giải thích:

- **`NORMAL` không kiểm chủ.** glibc đi thẳng vào `__futex_clocklock64` ([`pthread_mutex_timedlock.c`, dòng 84-90](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L84-L90)). CAS thất bại vì word đang là 1, thread đổi word thành 2 rồi ngủ, chờ chính nó unlock. Chỉ hạn chót kết thúc lần chờ này. Với `pthread_mutex_lock`, thread sẽ chờ mãi. `std::timed_mutex` có cùng loại mutex, nhưng với nó lời gọi này là undefined behavior (mục 2.1), nên chương trình không gọi.
- **`ERRORCHECK` trả `EDEADLK` trước khi đụng tới futex word.** glibc so `__owner` với TID của thread gọi ([dòng 76-79](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L76-L79)). Word giữ nguyên 1. Mục 4.1 của [errorcheck.md](../errorcheck/errorcheck.md) đo cùng kết quả với hạn chót 200 ms.
- **`RECURSIVE` chỉ tăng bộ đếm.** Thread chủ được tăng `__count` rồi trả 0, không đụng futex và không đọc hạn chót ([dòng 50-61](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L50-L61)).
- **`std::recursive_timed_mutex` đi đúng nhánh `RECURSIVE`.** `try_lock_for(50ms)` của thread chủ trả `true` ngay, với `__count` là 2. Thread khác thì không phải chủ, nên chờ trên futex tới hạn chót: `false` sau 50.2 ms khi chủ giữ hai cấp, và sau 50.1 ms khi chủ giữ một cấp. Lần unlock đầu chỉ giảm `__count` ([`pthread_mutex_unlock.c`, dòng 87-89](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L87-L89)). Chỉ khi `__count` về 0, mutex mới thật sự được unlock, và thread khác lấy được nó ngay.

### 6.2. Signal trong lúc chờ

Signal tới trong lúc thread ngủ trên futex cắt lần ngủ đó. Lần chờ đi tiếp theo một trong hai đường, tùy signal có handler hay không (mục 3.3). Hai chương trình dưới đây chạy hai đường đó.

Chương trình đầu cho một thread chờ 200 ms trên một `std::timed_mutex` đang bị giữ, rồi gửi `SIGUSR1` cho thread đó hai lần, cách nhau 50 ms. Handler được cài không có cờ `SA_RESTART`. strace ghi lời gọi futex và signal của mỗi thread vào một file riêng. Lệnh `sed` bỏ trường `si_uid` khỏi dòng signal. Lệnh `awk` cuối đếm các lần chờ và các hạn chót khác nhau, rồi cộng thời gian của các lần chờ:

<details>
<summary>Code</summary>

```cpp
// Shows that signals do not end try_lock_for early: a thread waits 200 ms on a
// held std::timed_mutex and gets SIGUSR1 twice. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread signal_wait.cpp -o /tmp/signal_wait && /tmp/signal_wait
#include <pthread.h>
#include <signal.h>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

static volatile sig_atomic_t handled = 0;

static void on_usr1(int) { handled = handled + 1; }

int main() {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  struct sigaction sa {};
  sa.sa_handler = on_usr1;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;  // no SA_RESTART
  sigaction(SIGUSR1, &sa, nullptr);

  std::timed_mutex m;
  m.lock();
  std::printf("mutex %p\n", (void*)m.native_handle());
  bool got = false;
  double ms = 0;
  std::thread waiter([&] {
    auto t0 = std::chrono::steady_clock::now();
    got = m.try_lock_for(std::chrono::milliseconds(200));
    ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  });
  for (int i = 0; i < 2; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    pthread_kill(waiter.native_handle(), SIGUSR1);
  }
  waiter.join();
  m.unlock();
  std::printf("try_lock_for(200ms) = %s after %.1f ms, handler ran %d times\n", got ? "true" : "false",
              ms, (int)handled);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread signal_wait.cpp -o /tmp/signal_wait && /tmp/signal_wait
# -> mutex 0x7ffe8dbee470
# -> try_lock_for(200ms) = false after 200.1 ms, handler ran 2 times
for i in 1 2 3; do /tmp/signal_wait | awk '/^try/ {print $3, "after about", int($5 / 10 + 0.5) * 10, "ms, handler ran", $9, "times"}'; done | sort | uniq -c
# ->       3 false after about 200 ms, handler ran 2 times
strace -V | head -1
# -> strace -- version 5.16
rm -f signal_wait.st.*; LC_ALL=C strace -ff -T -qq -e trace=futex -e signal=SIGUSR1 -o signal_wait.st /tmp/signal_wait
# -> mutex 0x7ffebe21ce00
# -> try_lock_for(200ms) = false after 200.4 ms, handler ran 2 times
sed -E 's/, si_uid=[0-9]+//' $(grep -l SIGUSR1 signal_wait.st.*)
# -> futex(0x7ffebe21ce00, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=46679, tv_nsec=685291571}, FUTEX_BITSET_MATCH_ANY) = ? ERESTART_RESTARTBLOCK (Interrupted by signal) <0.050251>
# -> --- SIGUSR1 {si_signo=SIGUSR1, si_code=SI_TKILL, si_pid=1267502} ---
# -> futex(0x7ffebe21ce00, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=46679, tv_nsec=685291571}, FUTEX_BITSET_MATCH_ANY) = ? ERESTART_RESTARTBLOCK (Interrupted by signal) <0.049303>
# -> --- SIGUSR1 {si_signo=SIGUSR1, si_code=SI_TKILL, si_pid=1267502} ---
# -> futex(0x7ffebe21ce00, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=46679, tv_nsec=685291571}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out) <0.098617>
LC_ALL=C awk '/FUTEX_WAIT/ {n++; match($0, /\{tv_sec=[0-9]+, tv_nsec=[0-9]+\}/); d = substr($0, RSTART, RLENGTH); if (!(d in seen)) {seen[d]; k++}; match($0, /<[0-9.]+>$/); s += substr($0, RSTART + 1, RLENGTH - 2)} END {printf "%d futex waits, %d distinct deadline %s, time in them %.6f s\n", n, k, d, s}' $(grep -l SIGUSR1 signal_wait.st.*)
# -> 3 futex waits, 1 distinct deadline {tv_sec=46679, tv_nsec=685291571}, time in them 0.198171 s
```

</details>

- **Signal không kết thúc lần chờ.** `try_lock_for(200ms)` trả `false` sau 200.1 ms, và handler chạy 2 lần. Ba lần chạy thêm cho cùng kết quả. Đúng như POSIX đòi: "These functions shall not return an error code of [EINTR]".
- **Kernel cắt lần ngủ.** Lời gọi futex đầu kết thúc sau 0.050251 s với `ERESTART_RESTARTBLOCK`. Đó là mã nội bộ mà `futex_wait` trả khi signal cắt một lần chờ có hạn chót (mục 3.3). strace in mã này lúc system call kết thúc. Vì signal có handler, kernel đổi mã đó thành `EINTR` trước khi chạy handler ([`signal.c`, dòng 240-243](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/signal.c#L240-L243)). Cờ `SA_RESTART` không đổi được điều này, vì nó chỉ áp dụng cho `ERESTARTSYS` ([dòng 245-249](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/signal.c#L245-L249)).
- **glibc ngủ lại với cùng hạn chót.** `EINTR` không nằm trong ba mã kết thúc vòng lặp của `__futex_clocklock64` (bước 4 ở mục 3.2). Vì vậy glibc đổi word thành 2 lần nữa, rồi gọi futex với đúng con trỏ hạn chót cũ. Dòng `awk` đếm 3 lần chờ với 1 hạn chót duy nhất, `{tv_sec=46679, tv_nsec=685291571}`, và lần thứ ba trả `ETIMEDOUT`. Tổng thời gian trong ba lần chờ là 0.198171 s, gần đúng 200 ms đã yêu cầu. Hạn chót tuyệt đối làm tổng thời gian chờ không dài thêm sau mỗi signal.

Chương trình thứ hai dùng signal không có handler. Nó fork một process con. Thread chính của process con giữ mutex, thread thứ hai gọi `try_lock_for(200ms)`. Khoảng 50 ms sau khi lần chờ bắt đầu, process cha gửi `SIGSTOP` cho process con, và 50 ms sau nữa gửi `SIGCONT`. Process con không cài handler nào. Mọi thời điểm in ra là giây của `CLOCK_MONOTONIC`, đồng hồ của hạn chót. Lệnh `awk` cuối đọc hạn chót từ dòng futex và so với thời điểm trả về:

<details>
<summary>Code</summary>

```cpp
// Shows a try_lock_for(200ms) wait stopped by SIGSTOP and continued by SIGCONT
// (signals without a handler): the parent forks the waiting process, stops it
// about 50 ms into the wait and continues it about 50 ms later. Times are
// CLOCK_MONOTONIC seconds, the clock of the futex deadline. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread signal_stop.cpp -o /tmp/signal_stop && /tmp/signal_stop
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <thread>

static double mono_now() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void child(int ready_fd) {
  std::timed_mutex m;
  m.lock();
  std::thread waiter([&] {
    std::printf("waiter tid %d, mutex %p\n", (int)gettid(), (void*)m.native_handle());
    char c = 'w';
    if (write(ready_fd, &c, 1) != 1) return;
    double start = mono_now();
    bool got = m.try_lock_for(std::chrono::milliseconds(200));
    double end = mono_now();
    std::printf("wait start %.3f, returned %s at %.3f, after %.1f ms\n", start, got ? "true" : "false",
                end, (end - start) * 1e3);
  });
  waiter.join();
  m.unlock();
}

int main() {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  int fds[2];
  if (pipe(fds) != 0) return 1;
  pid_t pid = fork();
  if (pid == 0) {
    child(fds[1]);
    return 0;
  }
  char c;
  if (read(fds[0], &c, 1) != 1) return 1;
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  kill(pid, SIGSTOP);
  std::printf("SIGSTOP at %.3f\n", mono_now());
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  kill(pid, SIGCONT);
  std::printf("SIGCONT at %.3f\n", mono_now());
  waitpid(pid, nullptr, 0);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread signal_stop.cpp -o /tmp/signal_stop && /tmp/signal_stop
# -> waiter tid 1267556, mutex 0x7ffe604a3cf0
# -> SIGSTOP at 46680.039
# -> SIGCONT at 46680.089
# -> wait start 46679.989, returned false at 46680.189, after 200.1 ms
for i in 1 2 3; do /tmp/signal_stop | awk '/^wait start/ {print "returned", $5, "after about", int($9 / 10 + 0.5) * 10, "ms"}'; done | sort | uniq -c
# ->       3 returned false after about 200 ms
rm -f signal_stop.st.*; LC_ALL=C strace -ff -T -qq -e trace=futex,restart_syscall -o signal_stop.st /tmp/signal_stop | tee signal_stop.out
# -> waiter tid 1267584, mutex 0x7ffd188e8880
# -> SIGSTOP at 46680.872
# -> SIGCONT at 46680.922
# -> wait start 46680.822, returned false at 46681.022, after 200.3 ms
sed -E 's/, si_uid=[0-9]+//' signal_stop.st.$(awk '/^waiter tid/ {print $3 + 0}' signal_stop.out)
# -> futex(0x7ffd188e8880, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=46681, tv_nsec=21622260}, FUTEX_BITSET_MATCH_ANY) = ? ERESTART_RESTARTBLOCK (Interrupted by signal) <0.050609>
# -> --- stopped by SIGSTOP ---
# -> restart_syscall(<... resuming interrupted futex ...>) = -1 ETIMEDOUT (Connection timed out) <0.098788>
LC_ALL=C awk '/^SIGCONT/ {c = $3} /^wait start/ {r = $7} /^futex/ {n++; match($0, /tv_sec=[0-9]+/); s = substr($0, RSTART + 7, RLENGTH - 7); match($0, /tv_nsec=[0-9]+/); d = s + substr($0, RSTART + 8, RLENGTH - 8) / 1e9} END {printf "%d futex call, deadline %.3f, returned %.3f: %.0f ms after the deadline, %.0f ms after SIGCONT\n", n, d, r, (r - d) * 1e3, (r - c) * 1e3}' signal_stop.out signal_stop.st.$(awk '/^waiter tid/ {print $3 + 0}' signal_stop.out)
# -> 1 futex call, deadline 46681.022, returned 46681.022: 0 ms after the deadline, 100 ms after SIGCONT
```

</details>

- **Lần chờ vẫn kết thúc ở hạn chót ban đầu.** Lần chờ bắt đầu ở 46679.989 và trả `false` ở 46680.189, sau 200.1 ms, dù process bị dừng 50 ms ở giữa. Ba lần chạy thêm cho cùng kết quả.
- **Kernel tự gọi lại lần chờ.** File strace của thread chờ có một dòng `futex` kết thúc bằng `ERESTART_RESTARTBLOCK` sau 0.050609 s, rồi dòng `--- stopped by SIGSTOP ---`. Dòng cuối là `restart_syscall(<... resuming interrupted futex ...>)`, trả `ETIMEDOUT` sau 0.098788 s. Không có dòng `futex` thứ hai: glibc không biết lần chờ từng bị cắt.
- **Restart block giữ hạn chót.** `SIGSTOP` dừng mọi thread của process ([`signal.c`, dòng 2823-2847](https://github.com/torvalds/linux/blob/v6.8/kernel/signal.c#L2823-L2847)). Sau `SIGCONT`, không có handler nào để chạy, nên kernel không đổi mã thành `EINTR`. Nó đặt số system call thành `restart_syscall` và lùi con trỏ lệnh về lệnh `syscall` ([`signal.c`, dòng 316-330](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/signal.c#L316-L330)). Thread vào lại kernel mà không về user space. `restart_syscall` gọi hàm đã lưu trong restart block ([`signal.c`, dòng 3034-3038](https://github.com/torvalds/linux/blob/v6.8/kernel/signal.c#L3034-L3038)). Hàm đó là `futex_wait_restart`, và nó gọi lại `futex_wait` với cùng địa chỉ, giá trị và hạn chót ([`waitwake.c`, dòng 720-733](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L720-L733)).
- **Thời gian bị dừng nằm ngoài mọi lời gọi.** Dòng `awk` cuối cho thấy lời gọi trả về đúng ở hạn chót (`0 ms after the deadline`), 100 ms sau `SIGCONT`. 0.098788 s của lần gọi lại là khoảng từ lúc process chạy tiếp tới hạn chót.

Hai đường cho cùng kết quả: lần chờ kết thúc ở hạn chót tuyệt đối ban đầu. Có handler thì glibc gọi lại futex, và strace in ba dòng `futex`. Không có handler thì kernel tự gọi lại qua restart block, và strace in một dòng `futex` cùng một dòng `restart_syscall`.

### 6.3. Mutex có chủ đã kết thúc

Chương trình dưới đây cho một thread lock mutex rồi kết thúc mà không unlock. Sau đó thread chính gọi `pthread_mutex_timedlock` với hạn chót 100 ms. Chương trình làm việc này hai lượt, một lượt với mutex robust và một lượt với mutex `NORMAL`, và in futex word sau mỗi bước. Lệnh thứ hai chạy chương trình thêm ba lần và đếm các dòng giống nhau, với thời gian làm tròn tới 10 ms:

<details>
<summary>Code</summary>

```cpp
// Shows pthread_mutex_timedlock on a mutex whose owner thread exited without
// unlocking: a robust mutex, then a NORMAL one. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread owner_died.cpp -o /tmp/owner_died && /tmp/owner_died
#include <pthread.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>

static pid_t owner_tid;

static void* lock_and_exit(void* arg) {
  auto* m = static_cast<pthread_mutex_t*>(arg);
  pthread_mutex_lock(m);
  owner_tid = gettid();
  std::printf("  thread %d locked it, word 0x%08x, exits\n", (int)owner_tid, (unsigned)m->__data.__lock);
  return nullptr;
}

static const char* code_name(int rc) { return rc == 0 ? "0" : strerrorname_np(rc); }

static int timedlock_100ms(pthread_mutex_t* m) {
  timespec deadline;
  clock_gettime(CLOCK_REALTIME, &deadline);
  deadline.tv_nsec += 100000000;
  if (deadline.tv_nsec >= 1000000000) {
    deadline.tv_sec += 1;
    deadline.tv_nsec -= 1000000000;
  }
  auto t0 = std::chrono::steady_clock::now();
  int rc = pthread_mutex_timedlock(m, &deadline);
  std::chrono::duration<double, std::milli> ms = std::chrono::steady_clock::now() - t0;
  std::printf("  main timedlock(+100ms) = %-10s %6.1f ms, word 0x%08x\n", code_name(rc), ms.count(),
              (unsigned)m->__data.__lock);
  return rc;
}

static void row(pthread_mutex_t* m, bool robust) {
  pthread_mutexattr_t attr;
  pthread_mutexattr_init(&attr);
  if (robust) pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
  pthread_mutex_init(m, &attr);
  std::printf("%s mutex, main tid %d (0x%x)\n", robust ? "robust" : "NORMAL", (int)gettid(),
              (unsigned)gettid());
  pthread_t t;
  pthread_create(&t, nullptr, lock_and_exit, m);
  pthread_join(t, nullptr);
  std::printf("  after exit of %d: word 0x%08x\n", (int)owner_tid, (unsigned)m->__data.__lock);
  if (timedlock_100ms(m) == EOWNERDEAD) {
    pthread_mutex_consistent(m);
    pthread_mutex_unlock(m);
    std::printf("  consistent + unlock: word 0x%08x\n", (unsigned)m->__data.__lock);
    timedlock_100ms(m);
    pthread_mutex_unlock(m);
  }
}

int main() {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  static pthread_mutex_t robust_m, normal_m;
  row(&robust_m, true);
  row(&normal_m, false);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread owner_died.cpp -o /tmp/owner_died && /tmp/owner_died
# -> robust mutex, main tid 1267595 (0x13578b)
# ->   thread 1267602 locked it, word 0x00135792, exits
# ->   after exit of 1267602: word 0x40000000
# ->   main timedlock(+100ms) = EOWNERDEAD    0.0 ms, word 0x0013578b
# ->   consistent + unlock: word 0x00000000
# ->   main timedlock(+100ms) = 0             0.0 ms, word 0x0013578b
# -> NORMAL mutex, main tid 1267595 (0x13578b)
# ->   thread 1267603 locked it, word 0x00000001, exits
# ->   after exit of 1267603: word 0x00000001
# ->   main timedlock(+100ms) = ETIMEDOUT   100.1 ms, word 0x00000002
for i in 1 2 3; do /tmp/owner_died | awk '/mutex,/ {m = $1} /after exit/ {print m, "after exit:", $NF} /timedlock/ {print m, "timedlock =", $4, "after about", int($5 / 10 + 0.5) * 10, "ms"}'; done | sort | uniq -c
# ->       3 NORMAL after exit: 0x00000001
# ->       3 NORMAL timedlock = ETIMEDOUT after about 100 ms
# ->       3 robust after exit: 0x40000000
# ->       3 robust timedlock = 0 after about 0 ms
# ->       3 robust timedlock = EOWNERDEAD after about 0 ms
```

</details>

- **Mutex robust: `EOWNERDEAD` ngay.** Futex word của mutex robust chứa TID của chủ ([`pthread_mutex_lock.c`, dòng 213-215](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L213-L215)): `0x00135792` là 1267602, TID của thread đã lock. Khi thread chủ kết thúc, kernel duyệt danh sách robust của nó và ghi word mới: bỏ TID, bật bit `FUTEX_OWNER_DIED` ([`core.c`, dòng 731](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/core.c#L731)). Vì vậy word thành `0x40000000`. `pthread_mutex_timedlock` thấy bit này, CAS TID của thread chính vào word, và trả `EOWNERDEAD` ngay, không chờ và không đọc hạn chót ([`pthread_mutex_timedlock.c`, dòng 153-185](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L153-L185)). Word thành `0x0013578b`, TID 1267595 của thread chính: thread chính đã giữ mutex. Nó gọi `pthread_mutex_consistent` rồi unlock, và lần `timedlock` sau trả 0. Cách kernel dọn danh sách robust có ở mục 5.3 của [robust.md](../robust/robust.md).
- **Mutex `NORMAL`: `ETIMEDOUT` sau 100.1 ms.** Word của mutex thường chỉ có 0, 1 hay 2, không có TID, và mutex không nằm trong danh sách nào của kernel. Khi chủ kết thúc, không ai đổi word, nên nó vẫn là 1. `timedlock` chờ tới hạn chót rồi trả `ETIMEDOUT`, với word 2.

> `ETIMEDOUT` không cho biết chủ còn sống hay đã chết. Với mutex thường, hai trường hợp cho cùng một kết quả.

Hạn chót chỉ giúp thread chờ thoát ra, không cho biết lý do. `std::timed_mutex` là mutex thường, và C++ không có bản robust. Khi cần phân biệt hai trường hợp, phải dùng mutex robust của POSIX.

## 7. Giá

Mục này đo phần mà khóa có hẹn giờ thêm vào giá của một cặp lock và unlock. Giá của chính cặp đó, và lý do của nó, có ở mục 3.4 và 3.5 của [mutex.md](../../mutex.md). Ở đây chỉ so các biến thể với nhau, trên cùng máy và cùng cách ghim CPU.

### 7.1. Không tranh chấp

Chương trình dưới đây chạy 10 triệu cặp lock và unlock trên một mutex rảnh, trên một thread ghim vào CPU 2, cho bảy biến thể:

- a: `std::mutex::lock`.
- b: `std::timed_mutex::lock`.
- c: `try_lock`.
- d: `try_lock_for(100ms)`.
- e: `try_lock_until(d0)`, với `d0` là một hạn chót cố định trên `steady_clock`.
- f: `pthread_mutex_clocklock` gọi thẳng, với `CLOCK_MONOTONIC`.
- g: chỉ gọi `steady_clock::now()`, không khóa.

Quanh mỗi vòng lặp, chương trình đọc thời gian thực và ba bộ đếm PMU của chính thread: số chu kỳ, số lệnh, và số lệnh ở user mode. Ở trạng thái `two_threads`, nó tạo trước một thread thứ hai chỉ ngủ tới cuối. Ở trạng thái `one_thread`, nó không tạo thread nào, nên glibc thấy process chỉ có một thread. Script chạy gọi chương trình 7 lần cho mỗi trạng thái, xen kẽ nhau. Script tổng hợp tính median, min-max và hiệu giữa các biến thể theo từng lần chạy:

<details>
<summary>Code (uncontended.cpp)</summary>

```cpp
// Cost of one lock + unlock pair on a free mutex, plain and timed, on one thread
// pinned to CPU 2. Every variant runs 10 million pairs; the program reads wall
// time and the thread's own cpu_core counters around each loop: cycles and
// instructions (user + kernel), and instructions in user mode only (ins_u).
// "two_threads" first starts a second thread that sleeps until the end;
// "one_thread" starts none, so glibc still sees a single-threaded process.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread uncontended.cpp -o /tmp/uncontended
//   /tmp/uncontended two_threads; /tmp/uncontended one_thread
#include <linux/perf_event.h>
#include <pthread.h>
#include <sched.h>
#include <sys/single_threaded.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <future>
#include <mutex>
#include <string>
#include <thread>

using namespace std::chrono_literals;

static std::mutex plain;
static std::timed_mutex timed;
static int group_fd;

struct sample {
    long long ns;
    uint64_t enabled, running, cycles, instructions, user_instructions;
};

static long long now_ns()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int open_counter(int pmu_type, uint64_t hw_event, bool user_only, int leader)
{
    perf_event_attr attr;
    std::memset(&attr, 0, sizeof(attr));
    attr.size = sizeof(attr);
    attr.type = PERF_TYPE_HARDWARE;
    // Hybrid CPU: the PMU type in bits 32-63 selects cpu_core/<event>/.
    attr.config = (static_cast<uint64_t>(pmu_type) << 32) | hw_event;
    attr.exclude_kernel = user_only;
    attr.read_format = PERF_FORMAT_GROUP | PERF_FORMAT_TOTAL_TIME_ENABLED |
                       PERF_FORMAT_TOTAL_TIME_RUNNING;
    return syscall(SYS_perf_event_open, &attr, 0, -1, leader, 0);
}

static sample read_sample()
{
    uint64_t buf[6];
    sample s;
    s.ns = now_ns();
    if (read(group_fd, buf, sizeof(buf)) != sizeof(buf))
        std::perror("read counters");
    s.enabled = buf[1];
    s.running = buf[2];
    s.cycles = buf[3];
    s.instructions = buf[4];
    s.user_instructions = buf[5];
    return s;
}

template <typename Pair>
static void measure(const char* name, long pairs, Pair pair)
{
    sample a = read_sample();
    for (long i = 0; i < pairs; ++i)
        pair();
    sample b = read_sample();
    double ns = b.ns - a.ns;
    double cycles = b.cycles - a.cycles;
    std::printf("%s ns %6.2f cyc %6.2f ins %6.2f ins_u %6.2f ghz %.2f run %.3f\n", name,
                ns / pairs, cycles / pairs, double(b.instructions - a.instructions) / pairs,
                double(b.user_instructions - a.user_instructions) / pairs, cycles / ns,
                double(b.running - a.running) / (b.enabled - a.enabled));
}

static int threads_in_status()
{
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line))
        if (line.rfind("Threads:", 0) == 0)
            return std::stoi(line.substr(8));
    return -1;
}

int main(int argc, char** argv)
{
    bool two_threads = argc > 1 && std::strcmp(argv[1], "two_threads") == 0;
    std::promise<void> finish;
    std::thread sleeper;
    if (two_threads)
        sleeper = std::thread([f = finish.get_future()] { f.wait(); });

    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(2, &set);
    sched_setaffinity(0, sizeof(set), &set);

    int pmu_type;
    std::ifstream("/sys/bus/event_source/devices/cpu_core/type") >> pmu_type;
    group_fd = open_counter(pmu_type, PERF_COUNT_HW_CPU_CYCLES, false, -1);
    open_counter(pmu_type, PERF_COUNT_HW_INSTRUCTIONS, false, group_fd);
    open_counter(pmu_type, PERF_COUNT_HW_INSTRUCTIONS, true, group_fd);
    std::printf("state %s threads %d __libc_single_threaded %d cpu %d\n", argv[1],
                threads_in_status(), __libc_single_threaded, sched_getcpu());

    long long warm_end = now_ns() + 300000000;
    while (now_ns() < warm_end)
        for (int i = 0; i < 1000; ++i) {
            plain.lock();
            plain.unlock();
        }

    const long n = 10000000;
    const auto d0 = std::chrono::steady_clock::now() + 1h;
    timespec ts0;
    clock_gettime(CLOCK_MONOTONIC, &ts0);
    ts0.tv_sec += 3600;

    measure("a mutex lock", n, [] { plain.lock(); plain.unlock(); });
    measure("b timed lock", n, [] { timed.lock(); timed.unlock(); });
    measure("c try_lock  ", n, [] { timed.try_lock(); timed.unlock(); });
    measure("d lock_for  ", n, [] { timed.try_lock_for(100ms); timed.unlock(); });
    measure("e lock_until", n, [&] { timed.try_lock_until(d0); timed.unlock(); });
    measure("f clocklock ", n, [&] {
        pthread_mutex_clocklock(timed.native_handle(), CLOCK_MONOTONIC, &ts0);
        pthread_mutex_unlock(timed.native_handle());
    });
    measure("g now       ", n, [] { std::chrono::steady_clock::now(); });

    if (two_threads) {
        finish.set_value();
        sleeper.join();
    }
}
```

</details>

<details>
<summary>Code (run_a.sh)</summary>

```bash
#!/bin/bash
# Runs /tmp/uncontended 7 times per process state, interleaved two_threads /
# one_thread, each run alone under /tmp/lab.lock, and prints the machine state.
#   bash run_a.sh | tee runs_a.txt
d=/sys/devices/system/cpu/cpu2
echo "cpu2 governor $(cat $d/cpufreq/scaling_governor)" \
  "epp $(cat $d/cpufreq/energy_performance_preference)" \
  "smt_siblings $(cat $d/topology/thread_siblings_list)"
echo "ac_online $(cat /sys/class/power_supply/AC/online)" \
  "perf_event_paranoid $(cat /proc/sys/kernel/perf_event_paranoid)"
echo "loadavg before $(cut -d' ' -f1-3 /proc/loadavg)"
for i in 1 2 3 4 5 6 7; do
  for state in two_threads one_thread; do
    printf 'run %d avail_mib %s ' $i "$(free -m | awk '/^Mem/{print $7}')"
    flock /tmp/lab.lock /tmp/uncontended $state
  done
done
echo "loadavg after $(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum_a.py)</summary>

```python
# Summarizes runs_a.txt from run_a.sh: per process state and variant, the median
# and min-max over the runs of ns, cycles and user instructions per pair, then
# the differences between variants, computed per run and summarized the same way.
#   python3 sum_a.py runs_a.txt
import statistics
import sys

runs = {}
for line in open(sys.argv[1]):
    words = line.split()
    if line.startswith("run "):
        state = words[words.index("state") + 1]
        run = {}
        runs.setdefault(state, []).append(run)
    elif words and words[0] in list("abcdefg") and "ns" in words:
        run[words[0]] = {k: float(words[words.index(k) + 1])
                         for k in ("ns", "cyc", "ins_u", "ghz", "run")}


def stat(values, fmt):
    return (fmt + " [" + fmt + ", " + fmt + "]") % (statistics.median(values), min(values), max(values))


diffs = [("c-b", "c", "b"), ("f-b", "f", "b"), ("e-f", "e", "f"), ("d-e", "d", "e"),
         ("d-e-g", "d", "e", "g")]
for state, rs in runs.items():
    print("%s, %d runs: median [min, max]" % (state, len(rs)))
    print("  var  ns per pair            cycles per pair        ins_u values GHz   run ratio min")
    for v in "abcdefg":
        ins = sorted({r[v]["ins_u"] for r in rs})
        print("  %s    %-22s %-22s %-12s %.2f  %.3f" % (
            v, stat([r[v]["ns"] for r in rs], "%.2f"), stat([r[v]["cyc"] for r in rs], "%.1f"),
            "/".join("%g" % round(x, 2) for x in ins), statistics.median(r[v]["ghz"] for r in rs),
            min(r[v]["run"] for r in rs)))
    for name, *vs in diffs:
        def delta(r, key):
            return r[vs[0]][key] - sum(r[v][key] for v in vs[1:])
        print("  %-6s ns %-22s cycles %-22s ins_u %s" % (
            name, stat([delta(r, "ns") for r in rs], "%.2f"),
            stat([delta(r, "cyc") for r in rs], "%.1f"),
            "/".join("%g" % x for x in sorted({round(delta(r, "ins_u"), 2) for r in rs}))))
two, one = runs["two_threads"], runs["one_thread"]
print("two_threads - one_thread, paired by run: median [min, max]")
for v in "abcdefg":
    print("  %s      ns %-22s cycles %-22s ins_u %s" % (
        v, stat([t[v]["ns"] - o[v]["ns"] for t, o in zip(two, one)], "%.2f"),
        stat([t[v]["cyc"] - o[v]["cyc"] for t, o in zip(two, one)], "%.1f"),
        "/".join("%g" % x for x in sorted({round(t[v]["ins_u"] - o[v]["ins_u"], 2)
                                           for t, o in zip(two, one)}))))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread uncontended.cpp -o /tmp/uncontended
bash run_a.sh | tee runs_a.txt
# -> cpu2 governor powersave epp balance_performance smt_siblings 1-2
# -> ac_online 1 perf_event_paranoid 1
# -> loadavg before 2.91 2.83 2.62
# -> run 1 avail_mib 8145 state two_threads threads 2 __libc_single_threaded 0 cpu 2
# -> a mutex lock ns  11.01 cyc  52.71 ins  71.12 ins_u  71.00 ghz 4.79 run 1.000
# -> b timed lock ns  11.03 cyc  52.82 ins  71.12 ins_u  71.00 ghz 4.79 run 1.000
# -> c try_lock   ns  11.14 cyc  52.67 ins  73.11 ins_u  73.00 ghz 4.73 run 1.000
# -> d lock_for   ns  24.93 cyc 118.01 ins 198.29 ins_u 198.02 ghz 4.73 run 1.000
# -> e lock_until ns  10.84 cyc  50.38 ins  95.12 ins_u  95.00 ghz 4.65 run 1.000
# -> f clocklock  ns  10.67 cyc  50.25 ins  91.11 ins_u  91.00 ghz 4.71 run 1.000
# -> g now        ns  12.20 cyc  57.74 ins  98.13 ins_u  98.00 ghz 4.73 run 1.000
# -> run 1 avail_mib 8148 state one_thread threads 1 __libc_single_threaded 1 cpu 2
# -> a mutex lock ns   2.55 cyc  11.21 ins  70.03 ins_u  70.00 ghz 4.40 run 1.000
# -> b timed lock ns   2.59 cyc  11.47 ins  70.03 ins_u  70.00 ghz 4.43 run 1.000
# -> c try_lock   ns   7.28 cyc  34.23 ins  71.08 ins_u  71.00 ghz 4.70 run 1.000
# -> d lock_for   ns  20.43 cyc  96.12 ins 196.25 ins_u 196.03 ghz 4.70 run 1.000
# -> e lock_until ns   7.43 cyc  34.34 ins  93.08 ins_u  93.00 ghz 4.62 run 1.000
# -> f clocklock  ns   7.44 cyc  34.50 ins  89.08 ins_u  89.00 ghz 4.64 run 1.000
# -> g now        ns  12.23 cyc  57.75 ins  98.13 ins_u  98.00 ghz 4.72 run 1.000
# -> run 2 avail_mib 8159 state two_threads threads 2 __libc_single_threaded 0 cpu 2
# -> a mutex lock ns  11.13 cyc  52.87 ins  71.12 ins_u  71.00 ghz 4.75 run 1.000
# -> b timed lock ns  11.13 cyc  52.80 ins  71.12 ins_u  71.00 ghz 4.74 run 1.000
# -> c try_lock   ns  11.16 cyc  52.76 ins  73.11 ins_u  73.00 ghz 4.73 run 1.000
# -> d lock_for   ns  24.95 cyc 117.76 ins 198.30 ins_u 198.02 ghz 4.72 run 1.000
# -> e lock_until ns  10.79 cyc  50.68 ins  95.11 ins_u  95.00 ghz 4.70 run 1.000
# -> f clocklock  ns  10.74 cyc  50.47 ins  91.12 ins_u  91.00 ghz 4.70 run 1.000
# -> g now        ns  12.23 cyc  57.69 ins  98.13 ins_u  98.00 ghz 4.72 run 1.000
# -> run 2 avail_mib 8170 state one_thread threads 1 __libc_single_threaded 1 cpu 2
# -> a mutex lock ns   2.53 cyc  11.11 ins  70.03 ins_u  70.00 ghz 4.40 run 1.000
# -> b timed lock ns   2.52 cyc  11.10 ins  70.03 ins_u  70.00 ghz 4.40 run 1.000
# -> c try_lock   ns   7.33 cyc  34.39 ins  71.08 ins_u  71.00 ghz 4.69 run 1.000
# -> d lock_for   ns  20.43 cyc  95.94 ins 196.25 ins_u 196.03 ghz 4.70 run 1.000
# -> e lock_until ns   7.46 cyc  34.39 ins  93.08 ins_u  93.00 ghz 4.61 run 1.000
# -> f clocklock  ns   7.42 cyc  34.24 ins  89.08 ins_u  89.00 ghz 4.62 run 1.000
# -> g now        ns  12.25 cyc  57.74 ins  98.13 ins_u  98.00 ghz 4.72 run 1.000
# -> run 3 avail_mib 8174 state two_threads threads 2 __libc_single_threaded 0 cpu 2
# -> a mutex lock ns  11.13 cyc  52.64 ins  71.12 ins_u  71.00 ghz 4.73 run 1.000
# -> b timed lock ns  11.18 cyc  52.81 ins  71.11 ins_u  71.00 ghz 4.72 run 1.000
# -> c try_lock   ns  11.18 cyc  52.79 ins  73.12 ins_u  73.00 ghz 4.72 run 1.000
# -> d lock_for   ns  25.31 cyc 119.38 ins 198.28 ins_u 198.00 ghz 4.72 run 1.000
# -> e lock_until ns  10.98 cyc  51.53 ins  95.12 ins_u  95.00 ghz 4.69 run 1.000
# -> f clocklock  ns  10.98 cyc  51.56 ins  91.12 ins_u  91.00 ghz 4.69 run 1.000
# -> g now        ns  12.25 cyc  57.69 ins  98.13 ins_u  98.00 ghz 4.71 run 1.000
# -> run 3 avail_mib 8179 state one_thread threads 1 __libc_single_threaded 1 cpu 2
# -> a mutex lock ns   2.74 cyc  12.20 ins  70.03 ins_u  70.00 ghz 4.45 run 1.000
# -> b timed lock ns   2.63 cyc  11.61 ins  70.03 ins_u  70.00 ghz 4.41 run 1.000
# -> c try_lock   ns   7.31 cyc  34.20 ins  71.08 ins_u  71.00 ghz 4.68 run 1.000
# -> d lock_for   ns  20.49 cyc  96.06 ins 196.22 ins_u 196.00 ghz 4.69 run 1.000
# -> e lock_until ns   7.51 cyc  34.59 ins  93.08 ins_u  93.00 ghz 4.60 run 1.000
# -> f clocklock  ns   7.43 cyc  34.24 ins  89.08 ins_u  89.00 ghz 4.61 run 1.000
# -> g now        ns  12.22 cyc  57.45 ins  98.13 ins_u  98.00 ghz 4.70 run 1.000
# -> run 4 avail_mib 8185 state two_threads threads 2 __libc_single_threaded 0 cpu 2
# -> a mutex lock ns  11.20 cyc  52.86 ins  71.11 ins_u  71.00 ghz 4.72 run 1.000
# -> b timed lock ns  11.19 cyc  52.92 ins  71.12 ins_u  71.00 ghz 4.73 run 1.000
# -> c try_lock   ns  11.19 cyc  52.72 ins  73.12 ins_u  73.00 ghz 4.71 run 1.000
# -> d lock_for   ns  25.13 cyc 117.36 ins 198.28 ins_u 198.00 ghz 4.67 run 1.000
# -> e lock_until ns  11.04 cyc  51.56 ins  95.12 ins_u  95.00 ghz 4.67 run 1.000
# -> f clocklock  ns  10.98 cyc  51.40 ins  91.12 ins_u  91.00 ghz 4.68 run 1.000
# -> g now        ns  12.22 cyc  56.92 ins  98.13 ins_u  98.00 ghz 4.66 run 1.000
# -> run 4 avail_mib 8180 state one_thread threads 1 __libc_single_threaded 1 cpu 2
# -> a mutex lock ns   2.60 cyc  11.33 ins  70.03 ins_u  70.00 ghz 4.36 run 1.000
# -> b timed lock ns   2.63 cyc  11.54 ins  70.03 ins_u  70.00 ghz 4.38 run 1.000
# -> c try_lock   ns   7.33 cyc  34.17 ins  71.08 ins_u  71.00 ghz 4.66 run 1.000
# -> d lock_for   ns  20.52 cyc  95.81 ins 196.22 ins_u 196.00 ghz 4.67 run 1.000
# -> e lock_until ns   7.46 cyc  34.33 ins  93.08 ins_u  93.00 ghz 4.60 run 1.000
# -> f clocklock  ns   7.52 cyc  34.65 ins  89.08 ins_u  89.00 ghz 4.61 run 1.000
# -> g now        ns  12.23 cyc  57.45 ins  98.13 ins_u  98.00 ghz 4.70 run 1.000
# -> run 5 avail_mib 8185 state two_threads threads 2 __libc_single_threaded 0 cpu 2
# -> a mutex lock ns  11.20 cyc  52.75 ins  71.12 ins_u  71.00 ghz 4.71 run 1.000
# -> b timed lock ns  11.20 cyc  52.92 ins  71.12 ins_u  71.00 ghz 4.72 run 1.000
# -> c try_lock   ns  11.23 cyc  52.83 ins  73.12 ins_u  73.00 ghz 4.71 run 1.000
# -> d lock_for   ns  25.15 cyc 118.04 ins 198.27 ins_u 198.00 ghz 4.69 run 1.000
# -> e lock_until ns  10.84 cyc  50.58 ins  95.12 ins_u  95.00 ghz 4.67 run 1.000
# -> f clocklock  ns  10.85 cyc  50.54 ins  91.12 ins_u  91.00 ghz 4.66 run 1.000
# -> g now        ns  12.29 cyc  57.58 ins  98.13 ins_u  98.00 ghz 4.69 run 1.000
# -> run 5 avail_mib 8199 state one_thread threads 1 __libc_single_threaded 1 cpu 2
# -> a mutex lock ns   2.60 cyc  11.28 ins  70.03 ins_u  70.00 ghz 4.34 run 1.000
# -> b timed lock ns   2.57 cyc  11.08 ins  70.03 ins_u  70.00 ghz 4.32 run 1.000
# -> c try_lock   ns   7.37 cyc  34.26 ins  71.08 ins_u  71.00 ghz 4.65 run 1.000
# -> d lock_for   ns  20.66 cyc  96.26 ins 196.23 ins_u 196.00 ghz 4.66 run 1.000
# -> e lock_until ns   7.54 cyc  34.62 ins  93.08 ins_u  93.00 ghz 4.59 run 1.000
# -> f clocklock  ns   7.48 cyc  34.42 ins  89.08 ins_u  89.00 ghz 4.60 run 1.000
# -> g now        ns  12.32 cyc  57.63 ins  98.13 ins_u  98.00 ghz 4.68 run 1.000
# -> run 6 avail_mib 8211 state two_threads threads 2 __libc_single_threaded 0 cpu 2
# -> a mutex lock ns  11.26 cyc  52.57 ins  71.12 ins_u  71.00 ghz 4.67 run 1.000
# -> b timed lock ns  11.22 cyc  52.87 ins  71.12 ins_u  71.00 ghz 4.71 run 1.000
# -> c try_lock   ns  11.24 cyc  52.84 ins  73.12 ins_u  73.00 ghz 4.70 run 1.000
# -> d lock_for   ns  25.19 cyc 118.23 ins 198.28 ins_u 198.00 ghz 4.69 run 1.000
# -> e lock_until ns  10.85 cyc  50.35 ins  95.12 ins_u  95.00 ghz 4.64 run 1.000
# -> f clocklock  ns  10.87 cyc  50.57 ins  91.12 ins_u  91.00 ghz 4.65 run 1.000
# -> g now        ns  12.33 cyc  57.75 ins  98.14 ins_u  98.00 ghz 4.68 run 1.000
# -> run 6 avail_mib 8197 state one_thread threads 1 __libc_single_threaded 1 cpu 2
# -> a mutex lock ns   2.58 cyc  11.10 ins  70.03 ins_u  70.00 ghz 4.30 run 1.000
# -> b timed lock ns   2.58 cyc  11.11 ins  70.03 ins_u  70.00 ghz 4.31 run 1.000
# -> c try_lock   ns   7.38 cyc  34.25 ins  71.08 ins_u  71.00 ghz 4.64 run 1.000
# -> d lock_for   ns  20.61 cyc  95.81 ins 196.22 ins_u 196.00 ghz 4.65 run 1.000
# -> e lock_until ns   7.58 cyc  34.65 ins  93.08 ins_u  93.00 ghz 4.57 run 1.000
# -> f clocklock  ns   7.48 cyc  34.29 ins  89.08 ins_u  89.00 ghz 4.59 run 1.000
# -> g now        ns  12.43 cyc  58.02 ins  98.17 ins_u  98.05 ghz 4.67 run 1.000
# -> run 7 avail_mib 8205 state two_threads threads 2 __libc_single_threaded 0 cpu 2
# -> a mutex lock ns  11.22 cyc  52.73 ins  71.12 ins_u  71.00 ghz 4.70 run 1.000
# -> b timed lock ns  11.30 cyc  53.16 ins  71.12 ins_u  71.00 ghz 4.70 run 1.000
# -> c try_lock   ns  11.85 cyc  55.68 ins  73.13 ins_u  73.00 ghz 4.70 run 1.000
# -> d lock_for   ns  25.23 cyc 118.07 ins 198.28 ins_u 198.00 ghz 4.68 run 1.000
# -> e lock_until ns  12.30 cyc  57.57 ins  95.13 ins_u  95.00 ghz 4.68 run 1.000
# -> f clocklock  ns  12.74 cyc  59.80 ins  91.14 ins_u  91.00 ghz 4.69 run 1.000
# -> g now        ns  12.41 cyc  57.84 ins  98.14 ins_u  98.00 ghz 4.66 run 1.000
# -> run 7 avail_mib 8205 state one_thread threads 1 __libc_single_threaded 1 cpu 2
# -> a mutex lock ns   2.59 cyc  11.11 ins  70.03 ins_u  70.00 ghz 4.29 run 1.000
# -> b timed lock ns   2.67 cyc  11.37 ins  70.03 ins_u  70.00 ghz 4.25 run 1.000
# -> c try_lock   ns   7.41 cyc  34.31 ins  71.07 ins_u  71.00 ghz 4.63 run 1.000
# -> d lock_for   ns  20.84 cyc  96.46 ins 196.24 ins_u 196.00 ghz 4.63 run 1.000
# -> e lock_until ns   7.77 cyc  35.11 ins  93.07 ins_u  93.00 ghz 4.52 run 1.000
# -> f clocklock  ns   7.57 cyc  34.30 ins  89.08 ins_u  89.00 ghz 4.53 run 1.000
# -> g now        ns  12.47 cyc  58.01 ins  98.14 ins_u  98.00 ghz 4.65 run 1.000
# -> loadavg after 2.93 2.84 2.62
python3 sum_a.py runs_a.txt
# -> two_threads, 7 runs: median [min, max]
# ->   var  ns per pair            cycles per pair        ins_u values GHz   run ratio min
# ->   a    11.20 [11.01, 11.26]   52.7 [52.6, 52.9]      71           4.72  1.000
# ->   b    11.19 [11.03, 11.30]   52.9 [52.8, 53.2]      71           4.72  1.000
# ->   c    11.19 [11.14, 11.85]   52.8 [52.7, 55.7]      73           4.71  1.000
# ->   d    25.15 [24.93, 25.31]   118.0 [117.4, 119.4]   198/198.02   4.69  1.000
# ->   e    10.85 [10.79, 12.30]   50.7 [50.4, 57.6]      95           4.67  1.000
# ->   f    10.87 [10.67, 12.74]   50.6 [50.2, 59.8]      91           4.69  1.000
# ->   g    12.25 [12.20, 12.41]   57.7 [56.9, 57.8]      98           4.69  1.000
# ->   c-b    ns 0.03 [0.00, 0.55]      cycles -0.0 [-0.2, 2.5]       ins_u 2
# ->   f-b    ns -0.35 [-0.39, 1.44]    cycles -2.3 [-2.6, 6.6]       ins_u 20
# ->   e-f    ns 0.00 [-0.44, 0.17]     cycles 0.0 [-2.2, 0.2]        ins_u 4
# ->   d-e    ns 14.16 [12.93, 14.34]   cycles 67.5 [60.5, 67.9]      ins_u 103/103.02
# ->   d-e-g  ns 1.93 [0.52, 2.08]      cycles 9.9 [2.7, 10.2]        ins_u 5/5.02
# -> one_thread, 7 runs: median [min, max]
# ->   var  ns per pair            cycles per pair        ins_u values GHz   run ratio min
# ->   a    2.59 [2.53, 2.74]      11.2 [11.1, 12.2]      70           4.36  1.000
# ->   b    2.59 [2.52, 2.67]      11.4 [11.1, 11.6]      70           4.38  1.000
# ->   c    7.33 [7.28, 7.41]      34.2 [34.2, 34.4]      71           4.66  1.000
# ->   d    20.52 [20.43, 20.84]   96.1 [95.8, 96.5]      196/196.03   4.67  1.000
# ->   e    7.51 [7.43, 7.77]      34.6 [34.3, 35.1]      93           4.60  1.000
# ->   f    7.48 [7.42, 7.57]      34.3 [34.2, 34.6]      89           4.61  1.000
# ->   g    12.25 [12.22, 12.47]   57.7 [57.5, 58.0]      98/98.05     4.70  1.000
# ->   c-b    ns 4.74 [4.68, 4.81]      cycles 22.9 [22.6, 23.3]      ins_u 1
# ->   f-b    ns 4.90 [4.80, 4.91]      cycles 23.1 [22.6, 23.3]      ins_u 19
# ->   e-f    ns 0.06 [-0.06, 0.20]     cycles 0.2 [-0.3, 0.8]        ins_u 4
# ->   d-e    ns 13.03 [12.97, 13.12]   cycles 61.5 [61.2, 61.8]      ins_u 103/103.03
# ->   d-e-g  ns 0.76 [0.60, 0.83]      cycles 4.0 [3.1, 4.0]         ins_u 4.95/5/5.03
# -> two_threads - one_thread, paired by run: median [min, max]
# ->   a      ns 8.60 [8.39, 8.68]      cycles 41.5 [40.4, 41.8]      ins_u 1
# ->   b      ns 8.61 [8.44, 8.64]      cycles 41.7 [41.2, 41.8]      ins_u 1
# ->   c      ns 3.86 [3.83, 4.44]      cycles 18.6 [18.4, 21.4]      ins_u 2
# ->   d      ns 4.52 [4.39, 4.82]      cycles 21.8 [21.5, 23.3]      ins_u 1.99/2
# ->   e      ns 3.41 [3.27, 4.53]      cycles 16.3 [15.7, 22.5]      ins_u 2
# ->   f      ns 3.39 [3.23, 5.17]      cycles 16.3 [15.8, 25.5]      ins_u 2
# ->   g      ns -0.03 [-0.10, 0.03]    cycles -0.1 [-0.5, 0.2]       ins_u -0.05/0
```

</details>

Chương trình thứ hai cho gdb chạy từng lệnh một lời gọi của mỗi hàm glibc, đếm số lệnh trong từng hàm và in các lệnh atomic. Các lệnh `objdump` sau đó đếm số lệnh trong vòng lặp của mỗi biến thể, và in vòng lặp của d và e:

<details>
<summary>Code (trace.py)</summary>

```python
# Single-steps one call of each glibc mutex function in /tmp/uncontended and
# prints how many instructions ran in each function and which of them were
# atomic read-modify-writes. It first stops at the second printf (the end of
# loop a), so the next call of each function is one on the timed mutex, in
# loops b, c and d. Breakpoints are on the entry address (*), not after the
# prologue. Needs libc6-dbg for the function names.
#   gdb -batch -x trace.py --args /tmp/uncontended two_threads
import gdb

gdb.execute("set pagination off")
arch = None


def trace_one_call(label):
    sp_at_entry = int(gdb.parse_and_eval("$sp"))
    per_function = {}
    atomic = []
    total = 0
    while int(gdb.parse_and_eval("$sp")) <= sp_at_entry:
        pc = int(gdb.parse_and_eval("$pc"))
        asm = arch.disassemble(pc)[0]["asm"]
        name = gdb.selected_frame().name() or "vdso"
        per_function[name] = per_function.get(name, 0) + 1
        if asm.startswith("lock ") or asm.startswith("xchg"):
            atomic.append("%s: %s" % (name, " ".join(asm.split())))
        total += 1
        gdb.execute("stepi", to_string=True)
    parts = ", ".join("%s %d" % kv for kv in per_function.items())
    print("%-22s %3d instructions: %s" % (label, total, parts))
    for line in atomic:
        print("%22s atomic %s" % ("", line))


def stop_at(location):
    bp = gdb.Breakpoint(location, internal=True)
    gdb.execute("continue", to_string=True)
    bp.delete()


after_loop_a = gdb.Breakpoint("__printf_chk", internal=True)
after_loop_a.ignore_count = 1
gdb.execute("run", to_string=True)
after_loop_a.delete()
arch = gdb.selected_frame().architecture()
for label, location in [("pthread_mutex_lock", "*___pthread_mutex_lock"),
                        ("pthread_mutex_unlock", "*___pthread_mutex_unlock"),
                        ("pthread_mutex_trylock", "*___pthread_mutex_trylock"),
                        ("pthread_mutex_clocklock", "*___pthread_mutex_clocklock64")]:
    stop_at(location)
    trace_one_call(label)
gdb.execute("kill")
```

</details>

<details>
<summary>Output</summary>

```bash
gdb -batch -x trace.py --args /tmp/uncontended two_threads 2>/dev/null | grep -E '^(pthread| +atomic)'
# -> pthread_mutex_lock      35 instructions: ___pthread_mutex_lock 25, lll_mutex_lock_optimized 10
# ->                        atomic lll_mutex_lock_optimized: lock cmpxchg %edx,(%rdi)
# -> pthread_mutex_unlock    24 instructions: ___pthread_mutex_unlock 4, __GI___pthread_mutex_unlock_usercnt 10, lll_mutex_unlock_optimized 10
# ->                        atomic lll_mutex_unlock_optimized: xchg %edx,(%rdi)
# -> pthread_mutex_trylock   39 instructions: ___pthread_mutex_trylock 39
# ->                        atomic ___pthread_mutex_trylock: lock cmpxchg %edx,0x0(%rbp)
# -> pthread_mutex_clocklock  55 instructions: ___pthread_mutex_clocklock64 5, __pthread_mutex_clocklock_common 46, __futex_clocklock64 4
# ->                        atomic __futex_clocklock64: lock cmpxchg %edx,0x0(%rbp)
gdb -batch -x trace.py --args /tmp/uncontended one_thread 2>/dev/null | grep -E '^(pthread| +atomic)'
# -> pthread_mutex_lock      36 instructions: ___pthread_mutex_lock 25, lll_mutex_lock_optimized 11
# -> pthread_mutex_unlock    22 instructions: ___pthread_mutex_unlock 4, __GI___pthread_mutex_unlock_usercnt 10, lll_mutex_unlock_optimized 8
# -> pthread_mutex_trylock   39 instructions: ___pthread_mutex_trylock 39
# ->                        atomic ___pthread_mutex_trylock: lock cmpxchg %edx,0x0(%rbp)
# -> pthread_mutex_clocklock  55 instructions: ___pthread_mutex_clocklock64 5, __pthread_mutex_clocklock_common 46, __futex_clocklock64 4
# ->                        atomic __futex_clocklock64: lock cmpxchg %edx,0x0(%rbp)
objdump -d --no-show-raw-insn -C /tmp/uncontended > main.dis; grep -A2 '^[0-9a-f]* <pthread_mutex_clocklock@plt>:' main.dis
# -> 0000000000002600 <pthread_mutex_clocklock@plt>:
# ->     2600:	endbr64 
# ->     2604:	bnd jmp *0x595d(%rip)        # 7f68 <pthread_mutex_clocklock@GLIBC_2.34>
for r in a,2af0,2b0c b,2c38,2c54 c,2d78,2d8c d,2eb8,2f15 e,3070,30a5 f,31d0,31ec g,3310,3319; do set -- ${r//,/ }; echo "$1 loop $2-$3: $(awk -v s=$2: -v e=$3: '$1==s{p=1} p{n++} $1==e{p=0} END{print n}' main.dis) instructions"; done
# -> a loop 2af0-2b0c: 8 instructions
# -> b loop 2c38-2c54: 8 instructions
# -> c loop 2d78-2d8c: 6 instructions
# -> d loop 2eb8-2f15: 20 instructions
# -> e loop 3070-30a5: 12 instructions
# -> f loop 31d0-31ec: 8 instructions
# -> g loop 3310-3319: 3 instructions
awk '$1=="2eb8:",$1=="2f15:"' main.dis
# ->     2eb8:	call   2580 <std::chrono::_V2::steady_clock::now()@plt>
# ->     2ebd:	mov    %rbx,%rdi
# ->     2ec0:	mov    $0x1,%esi
# ->     2ec5:	lea    0x5f5e100(%rax),%rcx
# ->     2ecc:	movabs $0x112e0be826d694b3,%rax
# ->     2ed6:	imul   %rcx
# ->     2ed9:	mov    %rcx,%rax
# ->     2edc:	sar    $0x3f,%rax
# ->     2ee0:	sar    $0x1a,%rdx
# ->     2ee4:	sub    %rax,%rdx
# ->     2ee7:	mov    %rdx,0x160(%rsp)
# ->     2eef:	imul   $0x3b9aca00,%rdx,%rdx
# ->     2ef6:	sub    %rdx,%rcx
# ->     2ef9:	mov    %r13,%rdx
# ->     2efc:	mov    %rcx,0x168(%rsp)
# ->     2f04:	call   2600 <pthread_mutex_clocklock@plt>
# ->     2f09:	mov    %rbx,%rdi
# ->     2f0c:	call   2470 <pthread_mutex_unlock@plt>
# ->     2f11:	sub    $0x1,%rbp
# ->     2f15:	jne    2eb8 <main+0x798>
awk '$1=="3031:",$1=="30a5:"' main.dis
# ->     3031:	mov    (%rsp),%rax
# ->     3035:	mov    (%rsp),%rcx
# ->     3039:	mov    $0x989680,%ebp
# ->     303e:	movabs $0x112e0be826d694b3,%rdx
# ->     3048:	imul   %rdx
# ->     304b:	mov    %rcx,%rax
# ->     304e:	sar    $0x3f,%rax
# ->     3052:	sar    $0x1a,%rdx
# ->     3056:	sub    %rax,%rdx
# ->     3059:	imul   $0x3b9aca00,%rdx,%rax
# ->     3060:	mov    %rdx,0x8(%rsp)
# ->     3065:	sub    %rax,%rcx
# ->     3068:	mov    %rcx,(%rsp)
# ->     306c:	nopl   0x0(%rax)
# ->     3070:	mov    0x8(%rsp),%rax
# ->     3075:	mov    %rbx,%rdi
# ->     3078:	mov    %r13,%rdx
# ->     307b:	mov    $0x1,%esi
# ->     3080:	mov    %rax,0x160(%rsp)
# ->     3088:	mov    (%rsp),%rax
# ->     308c:	mov    %rax,0x168(%rsp)
# ->     3094:	call   2600 <pthread_mutex_clocklock@plt>
# ->     3099:	mov    %rbx,%rdi
# ->     309c:	call   2470 <pthread_mutex_unlock@plt>
# ->     30a1:	sub    $0x1,%rbp
# ->     30a5:	jne    3070 <main+0x950>
```

</details>

Median của 7 lần chạy:

<div align="center">

| Biến thể | Hai thread, ns | Hai thread, chu kỳ | Một thread, chu kỳ | Lệnh user, hai và một thread |
|:---|---:|---:|---:|---:|
| a `std::mutex::lock` | 11.2 | 52.7 | 11.2 | 71 / 70 |
| b `timed_mutex::lock` | 11.2 | 52.9 | 11.4 | 71 / 70 |
| c `try_lock` | 11.2 | 52.8 | 34.2 | 73 / 71 |
| d `try_lock_for(100ms)` | 25.2 | 118.0 | 96.1 | 198 / 196 |
| e `try_lock_until(d0)` | 10.9 | 50.7 | 34.6 | 95 / 93 |
| f `pthread_mutex_clocklock` | 10.9 | 50.6 | 34.3 | 91 / 89 |
| g `steady_clock::now()` | 12.3 | 57.7 | 57.7 | 98 / 98 |

</div>

Bảng so bằng chu kỳ, vì tần số của core không giống nhau ở mọi vòng lặp. Cột GHz cho 4.60-4.72 GHz ở mọi hàng, trừ a và b ở trạng thái một thread, 4.36 và 4.38 GHz. Lab không đo nguyên nhân của chỗ chênh này.

Số lệnh user của PMU khớp từng lệnh với đường đi mà gdb đếm. Mỗi cặp gồm các lệnh của vòng lặp, 2 lệnh cho mỗi lời gọi qua PLT (`endbr64` và `bnd jmp`), và các lệnh trong glibc. Với hai thread, a và b có 8 lệnh của vòng lặp, 4 lệnh PLT, 35 lệnh của `pthread_mutex_lock` và 24 lệnh của `pthread_mutex_unlock`: 8 + 4 + 35 + 24 = 71 lệnh. Các tổng sau chỉ đổi số hạng. c có 6 + 4 + 39 + 24 = 73 lệnh, với 39 lệnh của `pthread_mutex_trylock`. f có 8 + 4 + 55 + 24 = 91 lệnh, với 55 lệnh của `pthread_mutex_clocklock`. e có 12 + 4 + 55 + 24 = 95 lệnh. Số lệnh của `steady_clock::now()` lấy từ g: vòng lặp có 3 lệnh và một lời gọi qua PLT, nên `now()` chạy 98 - 3 - 2 = 93 lệnh. Con số đó khớp cả với d: 20 + 3 × 2 + 55 + 24 + 93 = 198.

Giải thích:

- **`timed_mutex::lock` là `std::mutex::lock`.** b và a cùng 71 lệnh, và tốn 52.9 và 52.7 chu kỳ. Cả hai gọi `pthread_mutex_lock` trên cùng loại mutex (mục 3.1).
- **`pthread_mutex_clocklock` thêm 20 lệnh nhưng không thêm thời gian.** gdb đếm 55 lệnh trong `pthread_mutex_clocklock` và 35 lệnh trong `pthread_mutex_lock`. Hiệu 55 - 35 = 20 lệnh đúng bằng hiệu f - b ở cột Lệnh user (91 - 71). Trong 55 lệnh, 5 lệnh ở `___pthread_mutex_clocklock64` kiểm đồng hồ ([`pthread_mutex_timedlock.c`, dòng 570](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L570)), 46 lệnh ở `__pthread_mutex_clocklock_common` rẽ nhánh theo loại mutex và ghi chủ, và 4 lệnh là CAS của `__futex_clocklock64` ([`futex-internal.h`, dòng 320](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h#L320)). Hiệu chu kỳ f - b là -2.3 (từ -2.6 đến 6.6). Mục 3.4 của mutex.md cho thấy hai lệnh atomic gần như là toàn bộ giá của một cặp, và các lệnh thường đặt cạnh chúng không làm chậm thêm. 20 lệnh này cũng vậy.
- **Hạn chót cố định gần như không tốn gì.** e chỉ hơn f 4 lệnh, và hiệu chu kỳ là 0.0 (từ -2.2 đến 0.2). `try_lock_until` phải tách hạn chót thành giây và nanosecond (mục 3.1). Vì `d0` không đổi, GCC đã đưa phép tách ra ngoài vòng lặp. Listing thứ hai có phép nhân với `0x112e0be826d694b3` ở địa chỉ 303e-3068, trước đầu vòng lặp ở 3070. Mỗi cặp chỉ chép hai word đã tính sẵn vào `timespec`. Chương trình tính hạn chót mới cho mỗi lần gọi thì trả thêm phép tách, như d.
- **`try_lock_for` thêm đúng một lần đọc đồng hồ.** d - e là 103 lệnh và 67.5 chu kỳ (14.2 ns). Listing thứ nhất là vòng lặp của d. Nó gọi `steady_clock::now()`, cộng 100 ms (`lea 0x5f5e100`, 0x5f5e100 = 100000000 ns), rồi chia cho $10^{9}$ bằng phép nhân với `0x112e0be826d694b3` và hai lệnh dịch. Phần dư tính bằng `imul $0x3b9aca00` (0x3b9aca00 = $10^{9}$) và một phép trừ, rồi hai lệnh ghi `timespec`. Riêng g, lần đọc đồng hồ, tốn 57.7 chu kỳ. Phần còn lại, d - e - g, là 5 lệnh và 9.9 chu kỳ (từ 2.7 đến 10.2): một chuỗi phép tính phụ thuộc nhau, từ giá trị đồng hồ tới `timespec`. Vậy với hai thread, d tốn hơn b 118.0 - 52.9 = 65.1 chu kỳ, trong đó 57.7 chu kỳ là lần đọc đồng hồ.
- **Một thread: lối tắt chỉ có ở `lock` và `unlock`.** Theo từng lần chạy, a và b giảm 41.5 và 41.7 chu kỳ khi process chỉ có một thread. glibc ghi thẳng 1 vào futex word khi lock ([`pthread_mutex_lock.c`, dòng 45-48](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L45-L48)), và ghi thẳng 0 khi unlock ([`pthread_mutex_unlock.c`, dòng 40-43](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L40-L43)). Ở trạng thái này, gdb không thấy lệnh atomic nào trong hai hàm đó. c, e và f chỉ giảm 18.6, 16.3 và 16.3 chu kỳ, vì chỉ lệnh `xchg` của unlock biến mất. Phía lock của chúng vẫn giữ `lock cmpxchg`. `pthread_mutex_trylock` đi thẳng vào `lll_trylock` ([`pthread_mutex_trylock.c`, dòng 69-75](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L69-L75)). `pthread_mutex_clocklock` vào `__futex_clocklock64`, có lệnh đầu là CAS. Hai đường này không kiểm process có một thread hay không. Vì vậy, với một thread, c - b là 22.9 chu kỳ và f - b là 23.1 chu kỳ: giá của một lệnh `lock cmpxchg`. Lối tắt của `std::mutex` có ở mục 3.4 của mutex.md.

### 7.2. Có tranh chấp

Chương trình dưới đây cho 2 thread, rồi 4 thread, tranh nhau một mutex trong 300 ms. Mỗi thread ghim vào một P-core riêng: CPU 2 và 4, rồi thêm CPU 6 và 8. Mỗi vòng, thread lấy mutex, cộng 1 vào bộ đếm chung, đếm một lần đổi chủ khi lần giữ trước là của thread khác, rồi unlock. Mỗi thread đếm số lần nó ngủ, tức số context switch tự nguyện mà `getrusage` báo, và số chu kỳ nó chạy ở kernel. Có năm biến thể:

- `mutex`: `std::mutex::lock`.
- `timed`: `std::timed_mutex::lock`.
- `lock_for`: `try_lock_for(1s)`.
- `until`: `try_lock_until(d0)`, với `d0` cố định, một giờ sau lúc bắt đầu. Biến thể này đi đường có hẹn giờ của glibc và ngủ trên futex có hạn chót, nhưng không đọc đồng hồ ở mỗi vòng.
- `now+lock`: gọi `steady_clock::now()` rồi `lock()`. Biến thể này đọc đồng hồ như `try_lock_for`, nhưng khóa và ngủ như `lock()`.

Mỗi mutex và dữ liệu chung nằm trên một cache line riêng, nên mọi biến thể có cùng bố cục bộ nhớ. Cột `ns` là thời gian thực của lần chạy chia cho tổng số cặp, như ở mục 3.5 của mutex.md. Script chạy gọi chương trình 7 lần. Script tổng hợp tính median và min-max, rồi hiệu giữa hai biến thể theo từng lần chạy. Một hiệu được coi là phân biệt được khi khoảng min-max của nó không chứa 0:

<details>
<summary>Code (contended.cpp)</summary>

```cpp
// Cost of a contended lock + unlock pair, plain and timed. Threads pinned to
// distinct P-cores loop for 300 ms: acquire, add 1 to a shared counter, count an
// owner change when the previous holder was another thread, release. Each thread
// reads its own voluntary context switches (getrusage RUSAGE_THREAD), i.e. the
// times it fell asleep, and its cpu_core cycles in user + kernel mode and in
// kernel mode only (mostly futex calls), before the start and after its loop.
// Two extra variants split try_lock_for into its parts: try_lock_until a fixed
// deadline (no clock read per pair), and steady_clock::now() then a plain lock().
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread contended.cpp -o /tmp/contended && /tmp/contended
#include <linux/perf_event.h>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

// Each mutex and the shared data get a cache line of their own, so that all
// variants have the same memory layout.
template <typename Mutex>
struct alignas(64) own_line {
    Mutex m;
};
static own_line<std::mutex> plain;
static own_line<std::timed_mutex> timed;
static struct alignas(64) {
    long counter;
    long owner_changes;
    int last_owner;
} shared;
static int pmu_type;

static long voluntary_switches()
{
    rusage usage;
    getrusage(RUSAGE_THREAD, &usage);
    return usage.ru_nvcsw;
}

static int open_cycles(bool kernel_only, int leader)
{
    perf_event_attr attr;
    std::memset(&attr, 0, sizeof(attr));
    attr.size = sizeof(attr);
    attr.type = PERF_TYPE_HARDWARE;
    attr.config = (static_cast<uint64_t>(pmu_type) << 32) | PERF_COUNT_HW_CPU_CYCLES;
    attr.exclude_user = kernel_only;
    attr.read_format = PERF_FORMAT_GROUP;
    return syscall(SYS_perf_event_open, &attr, 0, -1, leader, 0);
}

template <typename Acquire, typename Release>
static void run(const char* name, const std::vector<int>& cpus, Acquire acquire, Release release)
{
    int n = cpus.size();
    shared.counter = 0;
    shared.last_owner = -1;
    shared.owner_changes = 0;
    std::atomic<int> ready{0};
    std::atomic<bool> go{false}, stop{false};
    std::vector<long> pairs(n), sleeps(n), timeouts(n);
    std::vector<uint64_t> cycles(n), kernel_cycles(n);
    std::vector<std::thread> pool;
    for (int i = 0; i < n; ++i)
        pool.emplace_back([&, i] {
            cpu_set_t set;
            CPU_ZERO(&set);
            CPU_SET(cpus[i], &set);
            pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
            int fd = open_cycles(false, -1);
            open_cycles(true, fd);
            uint64_t before[3], after[3];
            if (read(fd, before, sizeof(before)) != sizeof(before))
                std::perror("read counters");
            long sleeps_before = voluntary_switches();
            ready.fetch_add(1);
            while (!go.load())
                ;
            long mine = 0, failed = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                if (!acquire()) {
                    ++failed;
                    continue;
                }
                ++shared.counter;
                if (shared.last_owner != i) {
                    ++shared.owner_changes;
                    shared.last_owner = i;
                }
                release();
                ++mine;
            }
            pairs[i] = mine;
            timeouts[i] = failed;
            sleeps[i] = voluntary_switches() - sleeps_before;
            if (read(fd, after, sizeof(after)) != sizeof(after))
                std::perror("read counters");
            cycles[i] = after[1] - before[1];
            kernel_cycles[i] = after[2] - before[2];
            close(fd);
        });
    while (ready.load() < n)
        ;
    auto t0 = std::chrono::steady_clock::now();
    go = true;
    std::this_thread::sleep_for(300ms);
    stop = true;
    auto t1 = std::chrono::steady_clock::now();
    for (auto& t : pool)
        t.join();

    double ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / shared.counter;
    auto [least, most] = std::minmax_element(pairs.begin(), pairs.end());
    long sleeps_total = 0, timeouts_total = 0;
    double cycles_total = 0, kernel_total = 0;
    for (int i = 0; i < n; ++i) {
        sleeps_total += sleeps[i];
        timeouts_total += timeouts[i];
        cycles_total += cycles[i];
        kernel_total += kernel_cycles[i];
    }
    std::printf("%dt %-9s ns %6.1f pairs %8ld owner %4.1f%% share %4.1f-%4.1f%% sleeps %6ld"
                " per_thread %6.0f kernel %4.1f%% timeouts %ld\n",
                n, name, ns, shared.counter, 100.0 * shared.owner_changes / shared.counter,
                100.0 * *least / shared.counter, 100.0 * *most / shared.counter, sleeps_total,
                double(sleeps_total) / n, 100 * kernel_total / cycles_total, timeouts_total);
}

int main()
{
    std::ifstream("/sys/bus/event_source/devices/cpu_core/type") >> pmu_type;
    const auto d0 = std::chrono::steady_clock::now() + 1h;
    for (const auto& cpus : {std::vector<int>{2, 4}, std::vector<int>{2, 4, 6, 8}}) {
        run("mutex", cpus, [] { plain.m.lock(); return true; }, [] { plain.m.unlock(); });
        run("timed", cpus, [] { timed.m.lock(); return true; }, [] { timed.m.unlock(); });
        run("lock_for", cpus, [] { return timed.m.try_lock_for(1s); }, [] { timed.m.unlock(); });
        run("until", cpus, [&] { return timed.m.try_lock_until(d0); }, [] { timed.m.unlock(); });
        run("now+lock", cpus, [] {
            std::chrono::steady_clock::now();
            timed.m.lock();
            return true;
        }, [] { timed.m.unlock(); });
    }
}
```

</details>

<details>
<summary>Code (run_b.sh)</summary>

```bash
#!/bin/bash
# Runs /tmp/contended 7 times, each run alone under /tmp/lab.lock, and prints
# the machine state of the four CPUs it pins.
#   bash run_b.sh | tee runs_b.txt
for c in 2 4 6 8; do
  d=/sys/devices/system/cpu/cpu$c
  echo "cpu$c governor $(cat $d/cpufreq/scaling_governor)" \
    "epp $(cat $d/cpufreq/energy_performance_preference)" \
    "smt_siblings $(cat $d/topology/thread_siblings_list)"
done
echo "ac_online $(cat /sys/class/power_supply/AC/online)" \
  "perf_event_paranoid $(cat /proc/sys/kernel/perf_event_paranoid)"
echo "loadavg before $(cut -d' ' -f1-3 /proc/loadavg)"
for i in 1 2 3 4 5 6 7; do
  echo "run $i avail_mib $(free -m | awk '/^Mem/{print $7}')"
  flock /tmp/lab.lock /tmp/contended
done
echo "loadavg after $(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum_b.py)</summary>

```python
# Summarizes runs_b.txt from run_b.sh: per thread count and variant, the median
# and min-max over the runs of ns per pair (wall time / total pairs), owner
# changes, sleeps and kernel share, the extreme per-thread shares, then the
# differences between variants, paired by run. A difference counts as
# distinguishable only when its min-max range over the runs does not contain 0.
#   python3 sum_b.py runs_b.txt
import re
import statistics
import sys

rows = {}
pattern = re.compile(r"^(\d)t (\S+) +ns +([\d.]+) pairs +(\d+) owner +([\d.]+)% share +([\d.]+)-"
                     r"([\d.]+)% sleeps +(\d+) per_thread +\d+ kernel +([\d.]+)% timeouts (\d+)")
for line in open(sys.argv[1]):
    m = pattern.match(line)
    if m:
        n, var = int(m.group(1)), m.group(2)
        rows.setdefault((n, var), []).append({
            "ns": float(m.group(3)), "pairs": int(m.group(4)), "owner": float(m.group(5)),
            "least": float(m.group(6)), "most": float(m.group(7)), "sleeps": int(m.group(8)),
            "kernel": float(m.group(9)), "timeouts": int(m.group(10))})


def stat(values, fmt):
    return (fmt + " [" + fmt + ", " + fmt + "]") % (statistics.median(values), min(values), max(values))


variants = ["mutex", "timed", "lock_for", "until", "now+lock"]
for n in (2, 4):
    print("%d threads, %d runs: median [min, max]" % (n, len(rows[(n, "mutex")])))
    print("  variant   ns per pair          owner changes %    sleeps per thread     kernel %"
          "           share      timeouts")
    for v in variants:
        rs = rows[(n, v)]
        print("  %-9s %-20s %-18s %-21s %-18s %4.1f-%4.1f  %d" % (
            v, stat([r["ns"] for r in rs], "%.1f"), stat([r["owner"] for r in rs], "%.1f"),
            stat([r["sleeps"] / n for r in rs], "%.0f"), stat([r["kernel"] for r in rs], "%.1f"),
            min(r["least"] for r in rs), max(r["most"] for r in rs),
            sum(r["timeouts"] for r in rs)))
    for v, w in [("mutex", "timed"), ("lock_for", "timed"), ("until", "timed"),
                 ("now+lock", "timed"), ("lock_for", "now+lock")]:
        d = [r["ns"] - b["ns"] for r, b in zip(rows[(n, v)], rows[(n, w)])]
        verdict = "yes" if min(d) > 0 or max(d) < 0 else "no"
        print("  %-19s ns per pair %-20s distinguishable %s" % (
            v + " - " + w, stat(d, "%.1f"), verdict))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread contended.cpp -o /tmp/contended
bash run_b.sh | tee runs_b.txt
# -> cpu2 governor powersave epp balance_performance smt_siblings 1-2
# -> cpu4 governor powersave epp balance_performance smt_siblings 3-4
# -> cpu6 governor powersave epp balance_performance smt_siblings 6-7
# -> cpu8 governor powersave epp balance_performance smt_siblings 8-9
# -> ac_online 1 perf_event_paranoid 1
# -> loadavg before 2.92 2.88 2.66
# -> run 1 avail_mib 8194
# -> 2t mutex     ns   44.6 pairs  6730058 owner 26.0% share 47.0-53.0% sleeps   1246 per_thread    623 kernel 47.0% timeouts 0
# -> 2t timed     ns   49.0 pairs  6123812 owner 27.6% share 45.1-54.9% sleeps   1310 per_thread    655 kernel 45.8% timeouts 0
# -> 2t lock_for  ns   65.8 pairs  4558657 owner 68.0% share 46.8-53.2% sleeps    169 per_thread     84 kernel 37.5% timeouts 0
# -> 2t until     ns   53.5 pairs  5609660 owner 24.2% share 43.5-56.5% sleeps    175 per_thread     88 kernel 50.4% timeouts 0
# -> 2t now+lock  ns   77.1 pairs  3892830 owner 49.4% share 49.4-50.6% sleeps    498 per_thread    249 kernel 41.5% timeouts 0
# -> 4t mutex     ns   73.9 pairs  4058554 owner 27.6% share 22.2-27.1% sleeps 149096 per_thread  37274 kernel 64.4% timeouts 0
# -> 4t timed     ns   74.1 pairs  4051721 owner 27.8% share 23.1-26.2% sleeps 153394 per_thread  38348 kernel 64.5% timeouts 0
# -> 4t lock_for  ns  120.7 pairs  2486053 owner 51.0% share 22.1-26.1% sleeps 131624 per_thread  32906 kernel 64.9% timeouts 0
# -> 4t until     ns   74.4 pairs  4031910 owner 26.1% share 20.7-28.2% sleeps 147568 per_thread  36892 kernel 66.8% timeouts 0
# -> 4t now+lock  ns  111.0 pairs  2702715 owner 49.0% share 24.0-26.1% sleeps 146399 per_thread  36600 kernel 61.6% timeouts 0
# -> run 2 avail_mib 8207
# -> 2t mutex     ns   50.2 pairs  5982423 owner 26.7% share 46.0-54.0% sleeps    842 per_thread    421 kernel 44.3% timeouts 0
# -> 2t timed     ns   46.6 pairs  6436368 owner 26.2% share 48.7-51.3% sleeps    573 per_thread    286 kernel 45.0% timeouts 0
# -> 2t lock_for  ns   84.6 pairs  3547664 owner 45.1% share 47.5-52.5% sleeps    131 per_thread     66 kernel 48.8% timeouts 0
# -> 2t until     ns   53.2 pairs  5636153 owner 23.7% share 38.2-61.8% sleeps    234 per_thread    117 kernel 50.8% timeouts 0
# -> 2t now+lock  ns   77.9 pairs  3852338 owner 48.7% share 45.4-54.6% sleeps    368 per_thread    184 kernel 45.5% timeouts 0
# -> 4t mutex     ns   77.1 pairs  3894258 owner 29.3% share 23.4-27.5% sleeps 145110 per_thread  36278 kernel 64.5% timeouts 0
# -> 4t timed     ns   75.9 pairs  3953118 owner 29.1% share 24.3-26.2% sleeps 142081 per_thread  35520 kernel 65.5% timeouts 0
# -> 4t lock_for  ns  122.4 pairs  2451693 owner 53.4% share 23.5-26.8% sleeps 118774 per_thread  29694 kernel 66.7% timeouts 0
# -> 4t until     ns   75.5 pairs  3972240 owner 27.9% share 20.9-27.6% sleeps 131019 per_thread  32755 kernel 67.6% timeouts 0
# -> 4t now+lock  ns  112.3 pairs  2671998 owner 50.2% share 22.4-26.3% sleeps 133620 per_thread  33405 kernel 63.9% timeouts 0
# -> run 3 avail_mib 8232
# -> 2t mutex     ns   48.1 pairs  6244531 owner 27.2% share 42.8-57.2% sleeps   3105 per_thread   1552 kernel 45.8% timeouts 0
# -> 2t timed     ns   54.6 pairs  5497962 owner 28.9% share 44.2-55.8% sleeps   1961 per_thread    980 kernel 46.9% timeouts 0
# -> 2t lock_for  ns   90.5 pairs  3315412 owner 47.1% share 48.8-51.2% sleeps    190 per_thread     95 kernel 47.3% timeouts 0
# -> 2t until     ns   60.4 pairs  4967386 owner 25.2% share 47.0-53.0% sleeps    179 per_thread     90 kernel 51.3% timeouts 0
# -> 2t now+lock  ns   75.6 pairs  3967662 owner 49.3% share 49.6-50.4% sleeps    671 per_thread    336 kernel 40.3% timeouts 0
# -> 4t mutex     ns   73.7 pairs  4071340 owner 28.0% share 21.5-26.7% sleeps 147690 per_thread  36922 kernel 64.8% timeouts 0
# -> 4t timed     ns   74.7 pairs  4016773 owner 28.1% share 21.6-26.7% sleeps 150873 per_thread  37718 kernel 64.8% timeouts 0
# -> 4t lock_for  ns  121.4 pairs  2470872 owner 52.0% share 22.0-26.7% sleeps 130753 per_thread  32688 kernel 64.8% timeouts 0
# -> 4t until     ns   74.3 pairs  4037860 owner 26.8% share 18.0-28.7% sleeps 141068 per_thread  35267 kernel 66.4% timeouts 0
# -> 4t now+lock  ns  108.2 pairs  2773607 owner 48.1% share 22.0-26.7% sleeps 144026 per_thread  36006 kernel 63.0% timeouts 0
# -> run 4 avail_mib 8263
# -> 2t mutex     ns   50.6 pairs  5934569 owner 27.9% share 45.3-54.7% sleeps   1205 per_thread    602 kernel 45.8% timeouts 0
# -> 2t timed     ns   51.5 pairs  5822248 owner 28.4% share 44.0-56.0% sleeps   1677 per_thread    838 kernel 46.4% timeouts 0
# -> 2t lock_for  ns   91.6 pairs  3275886 owner 47.9% share 48.5-51.5% sleeps    121 per_thread     60 kernel 47.1% timeouts 0
# -> 2t until     ns   59.3 pairs  5061114 owner 25.4% share 43.0-57.0% sleeps    161 per_thread     80 kernel 51.2% timeouts 0
# -> 2t now+lock  ns   78.4 pairs  3828469 owner 50.1% share 49.7-50.3% sleeps    563 per_thread    282 kernel 39.9% timeouts 0
# -> 4t mutex     ns   79.2 pairs  3786648 owner 28.4% share 22.9-27.2% sleeps 145488 per_thread  36372 kernel 64.8% timeouts 0
# -> 4t timed     ns   77.0 pairs  3897711 owner 27.8% share 21.1-27.5% sleeps 155319 per_thread  38830 kernel 64.3% timeouts 0
# -> 4t lock_for  ns  128.7 pairs  2331453 owner 51.0% share 20.9-27.4% sleeps 136088 per_thread  34022 kernel 65.2% timeouts 0
# -> 4t until     ns   76.9 pairs  3903265 owner 26.3% share 16.9-29.3% sleeps 146697 per_thread  36674 kernel 66.2% timeouts 0
# -> 4t now+lock  ns  116.3 pairs  2579101 owner 48.6% share 22.1-26.4% sleeps 143286 per_thread  35822 kernel 61.9% timeouts 0
# -> run 5 avail_mib 8283
# -> 2t mutex     ns   45.3 pairs  6619715 owner 24.2% share 39.2-60.8% sleeps   1447 per_thread    724 kernel 45.8% timeouts 0
# -> 2t timed     ns   55.3 pairs  5429397 owner 29.2% share 42.4-57.6% sleeps   1026 per_thread    513 kernel 45.1% timeouts 0
# -> 2t lock_for  ns   90.4 pairs  3319607 owner 48.6% share 43.9-56.1% sleeps    138 per_thread     69 kernel 47.1% timeouts 0
# -> 2t until     ns   63.7 pairs  4709526 owner 25.9% share 39.1-60.9% sleeps    292 per_thread    146 kernel 52.2% timeouts 0
# -> 2t now+lock  ns   79.3 pairs  3786142 owner 47.6% share 45.6-54.4% sleeps    837 per_thread    418 kernel 40.3% timeouts 0
# -> 4t mutex     ns   77.0 pairs  3898000 owner 28.5% share 24.2-26.3% sleeps 143131 per_thread  35783 kernel 64.8% timeouts 0
# -> 4t timed     ns   78.3 pairs  3830574 owner 29.3% share 20.1-27.2% sleeps 140662 per_thread  35166 kernel 65.1% timeouts 0
# -> 4t lock_for  ns  125.9 pairs  2383451 owner 51.2% share 20.2-27.3% sleeps 127066 per_thread  31766 kernel 65.7% timeouts 0
# -> 4t until     ns   75.6 pairs  3971803 owner 26.5% share 16.1-28.4% sleeps 137124 per_thread  34281 kernel 66.9% timeouts 0
# -> 4t now+lock  ns  114.3 pairs  2625259 owner 49.3% share 21.8-27.7% sleeps 134208 per_thread  33552 kernel 62.8% timeouts 0
# -> run 6 avail_mib 8282
# -> 2t mutex     ns   47.8 pairs  6282939 owner 26.0% share 40.6-59.4% sleeps   1601 per_thread    800 kernel 44.8% timeouts 0
# -> 2t timed     ns   55.6 pairs  5397005 owner 28.8% share 45.0-55.0% sleeps    896 per_thread    448 kernel 44.7% timeouts 0
# -> 2t lock_for  ns   91.5 pairs  3280785 owner 47.9% share 44.9-55.1% sleeps    141 per_thread     70 kernel 47.4% timeouts 0
# -> 2t until     ns   62.6 pairs  4793845 owner 25.4% share 41.0-59.0% sleeps    186 per_thread     93 kernel 52.2% timeouts 0
# -> 2t now+lock  ns   80.9 pairs  3709823 owner 47.6% share 46.5-53.5% sleeps    769 per_thread    384 kernel 39.8% timeouts 0
# -> 4t mutex     ns   75.8 pairs  3960464 owner 27.9% share 23.6-26.4% sleeps 146073 per_thread  36518 kernel 64.3% timeouts 0
# -> 4t timed     ns   77.9 pairs  3853909 owner 29.0% share 20.4-26.7% sleeps 140514 per_thread  35128 kernel 65.2% timeouts 0
# -> 4t lock_for  ns  126.7 pairs  2367973 owner 51.0% share 20.3-27.2% sleeps 126722 per_thread  31680 kernel 65.9% timeouts 0
# -> 4t until     ns   75.3 pairs  3983232 owner 26.2% share 16.1-28.9% sleeps 135872 per_thread  33968 kernel 66.9% timeouts 0
# -> 4t now+lock  ns  114.2 pairs  2626985 owner 48.5% share 21.7-27.6% sleeps 133606 per_thread  33402 kernel 63.0% timeouts 0
# -> run 7 avail_mib 8287
# -> 2t mutex     ns   55.4 pairs  5415170 owner 29.0% share 45.4-54.6% sleeps   1055 per_thread    528 kernel 45.8% timeouts 0
# -> 2t timed     ns   49.6 pairs  6044995 owner 26.2% share 49.0-51.0% sleeps    795 per_thread    398 kernel 45.7% timeouts 0
# -> 2t lock_for  ns   91.3 pairs  3286375 owner 47.7% share 49.6-50.4% sleeps    124 per_thread     62 kernel 47.6% timeouts 0
# -> 2t until     ns   56.4 pairs  5318716 owner 23.6% share 43.6-56.4% sleeps    127 per_thread     64 kernel 50.8% timeouts 0
# -> 2t now+lock  ns   81.8 pairs  3669369 owner 48.9% share 49.3-50.7% sleeps    595 per_thread    298 kernel 40.6% timeouts 0
# -> 4t mutex     ns   79.1 pairs  3792897 owner 28.1% share 21.9-26.6% sleeps 148928 per_thread  37232 kernel 64.1% timeouts 0
# -> 4t timed     ns   79.0 pairs  3796918 owner 28.5% share 19.5-27.5% sleeps 142970 per_thread  35742 kernel 64.5% timeouts 0
# -> 4t lock_for  ns  127.1 pairs  2361484 owner 51.3% share 21.4-27.4% sleeps 128566 per_thread  32142 kernel 65.0% timeouts 0
# -> 4t until     ns   77.3 pairs  3881631 owner 26.5% share 16.0-29.9% sleeps 137324 per_thread  34331 kernel 66.4% timeouts 0
# -> 4t now+lock  ns  117.0 pairs  2564014 owner 49.5% share 21.0-27.2% sleeps 134118 per_thread  33530 kernel 61.9% timeouts 0
# -> loadavg after 4.01 3.13 2.75
python3 sum_b.py runs_b.txt
# -> 2 threads, 7 runs: median [min, max]
# ->   variant   ns per pair          owner changes %    sleeps per thread     kernel %           share      timeouts
# ->   mutex     48.1 [44.6, 55.4]    26.7 [24.2, 29.0]  623 [421, 1552]       45.8 [44.3, 47.0]  39.2-60.8  0
# ->   timed     51.5 [46.6, 55.6]    28.4 [26.2, 29.2]  513 [286, 980]        45.7 [44.7, 46.9]  42.4-57.6  0
# ->   lock_for  90.5 [65.8, 91.6]    47.9 [45.1, 68.0]  69 [60, 95]           47.3 [37.5, 48.8]  43.9-56.1  0
# ->   until     59.3 [53.2, 63.7]    25.2 [23.6, 25.9]  90 [64, 146]          51.2 [50.4, 52.2]  38.2-61.8  0
# ->   now+lock  78.4 [75.6, 81.8]    48.9 [47.6, 50.1]  298 [184, 418]        40.3 [39.8, 45.5]  45.4-54.6  0
# ->   mutex - timed       ns per pair -4.4 [-10.0, 5.8]    distinguishable no
# ->   lock_for - timed    ns per pair 35.9 [16.8, 41.7]    distinguishable yes
# ->   until - timed       ns per pair 6.8 [4.5, 8.4]       distinguishable yes
# ->   now+lock - timed    ns per pair 26.9 [21.0, 32.2]    distinguishable yes
# ->   lock_for - now+lock ns per pair 10.6 [-11.3, 14.9]   distinguishable no
# -> 4 threads, 7 runs: median [min, max]
# ->   variant   ns per pair          owner changes %    sleeps per thread     kernel %           share      timeouts
# ->   mutex     77.0 [73.7, 79.2]    28.1 [27.6, 29.3]  36518 [35783, 37274]  64.5 [64.1, 64.8]  21.5-27.5  0
# ->   timed     77.0 [74.1, 79.0]    28.5 [27.8, 29.3]  35742 [35128, 38830]  64.8 [64.3, 65.5]  19.5-27.5  0
# ->   lock_for  125.9 [120.7, 128.7] 51.2 [51.0, 53.4]  32142 [29694, 34022]  65.2 [64.8, 66.7]  20.2-27.4  0
# ->   until     75.5 [74.3, 77.3]    26.5 [26.1, 27.9]  34331 [32755, 36892]  66.8 [66.2, 67.6]  16.0-29.9  0
# ->   now+lock  114.2 [108.2, 117.0] 49.0 [48.1, 50.2]  33552 [33402, 36600]  62.8 [61.6, 63.9]  21.0-27.7  0
# ->   mutex - timed       ns per pair -0.2 [-2.1, 2.2]     distinguishable no
# ->   lock_for - timed    ns per pair 47.6 [46.5, 51.7]    distinguishable yes
# ->   until - timed       ns per pair -0.4 [-2.7, 0.3]     distinguishable no
# ->   now+lock - timed    ns per pair 36.4 [33.5, 39.3]    distinguishable yes
# ->   lock_for - now+lock ns per pair 11.6 [9.7, 13.2]     distinguishable yes
```

</details>

Không lần gọi nào hết hạn (cột `timeouts` là 0), nên mọi số dưới đây là của lần khóa thành công. Median (min-max) của 7 lần chạy:

<div align="center">

| Biến thể | 2 thread, ns mỗi cặp | Đổi chủ, 2 thread | 4 thread, ns mỗi cặp | Đổi chủ, 4 thread |
|:---|---:|---:|---:|---:|
| `mutex` | 48.1 (44.6-55.4) | 26.7% | 77.0 (73.7-79.2) | 28.1% |
| `timed` | 51.5 (46.6-55.6) | 28.4% | 77.0 (74.1-79.0) | 28.5% |
| `lock_for` | 90.5 (65.8-91.6) | 47.9% | 125.9 (120.7-128.7) | 51.2% |
| `until` | 59.3 (53.2-63.7) | 25.2% | 75.5 (74.3-77.3) | 26.5% |
| `now+lock` | 78.4 (75.6-81.8) | 48.9% | 114.2 (108.2-117.0) | 49.0% |

</div>

Giải thích:

- **`try_lock_for` đắt hơn `lock()` rõ rệt.** Hiệu `lock_for - timed` là 35.9 ns mỗi cặp (16.8-41.7) với 2 thread, và 47.6 ns (46.5-51.7) với 4 thread. Phần thêm này không đến từ việc ngủ. Với 2 thread, `lock_for` ngủ ít hơn `timed`: 69 so với 513 lần mỗi thread. Với 4 thread cũng ít hơn: 32142 so với 35742 lần mỗi thread. Phần chu kỳ ở kernel gần như bằng nhau: 47.3% so với 45.7% với 2 thread, 65.2% so với 64.8% với 4 thread.
- **Lần đọc đồng hồ gây ra phần lớn chênh lệch.** `now+lock` chỉ khác `timed` ở một lời gọi `steady_clock::now()`, tốn 12.3 ns ở mục 7.1. Riêng lời gọi đó đã thêm 26.9 ns (21.0-32.2) với 2 thread và 36.4 ns (33.5-39.3) với 4 thread. Tỉ lệ đổi chủ tăng từ 28.4% lên 48.9% với 2 thread, và từ 28.5% lên 49.0% với 4 thread.
- **Cơ chế: thread vừa unlock mất lợi thế lock lại.** Trong vòng lặp thường, thread vừa unlock lock lại chỉ vài ns sau, lúc cache line của futex word còn ở L1 của nó. Đó là bước 6 trong bảng ở mục 3.5 của mutex.md. Vì vậy chỉ 26.7-28.5% lần lock là đổi chủ. Lần đọc đồng hồ chen khoảng 12 ns vào giữa unlock và CAS kế tiếp. Trong khoảng đó, thread đang chờ lấy được mutex khoảng một nửa số lần, và tỉ lệ đổi chủ lên 47.9-51.2%. Mỗi lần đổi chủ chuyển cache line của futex word và của dữ liệu sang core khác. Lab cho thấy tỉ lệ đổi chủ và giá đi cùng nhau, và một lời gọi `now()` gây ra cả hai. Lab không đo giá của một lần đổi chủ.
- **Phần còn lại của `try_lock_for` nhỏ hơn.** Hiệu `lock_for - now+lock` gồm phép tính hạn chót, đường có hẹn giờ của glibc và lần ngủ có hạn chót. Nó là 11.6 ns (9.7-13.2) với 4 thread. Với 2 thread, hiệu này không phân biệt được: 10.6 ns (từ -11.3 đến 14.9).
- **Lần ngủ có hạn chót không làm chậm thấy được với 4 thread.** `until` khác `timed` ở kiểu ngủ: mỗi lần chờ vào hàng chờ của futex đều bật một hrtimer (mục 3.3). Với 4 thread, mỗi thread ngủ 34331 lần trong 300 ms (median), nhưng `until - timed` chỉ là -0.4 ns (từ -2.7 đến 0.3), không phân biệt được. Tỉ lệ đổi chủ của `until` vẫn là 26.5%.
- **Với 2 thread, `until` chậm hơn `timed` 6.8 ns (4.5-8.4).** Nó ngủ ít hơn (90 so với 513 lần mỗi thread), có phần kernel cao hơn (51.2% so với 45.7%) và ít đổi chủ hơn (25.2% so với 28.4%). Các cột này không cho biết kernel làm gì trong phần thời gian đó. Lab ở cuối mục này đếm lời gọi futex và timer của từng biến thể để tìm nguyên nhân.
- **`lock_for` với 2 thread không ổn định.** Sáu lần chạy cho 84.6-91.6 ns với 45.1-48.6% đổi chủ, còn lần 1 cho 65.8 ns với 68.0% đổi chủ. Con số này phụ thuộc vào nhịp giữa hai thread, nên chỉ nên dùng như một khoảng.

Đếm lời gọi futex cần tracepoint của kernel, và tracefs cần quyền root, nên lab này chạy trong máy ảo. Máy ảo không có bộ đếm hiệu năng (PMU), nên chương trình tranh chấp là chương trình ở trên, bỏ phần đếm chu kỳ. Cột phần kernel của nó là thời gian hệ thống chia cho tổng thời gian user và hệ thống mà `getrusage` báo. Cột này chỉ so được giữa các biến thể trong máy ảo. Hai thread ghim vào vCPU 1 và 2, bốn thread ghim vào vCPU 0-3. Script chạy làm ba việc trong máy ảo:

- Chạy chương trình tranh chấp 7 lần, không trace.
- Chạy chương trình đó thêm 5 lần dưới script đếm. Script đếm bật các histogram trong kernel (hist trigger) và đếm theo từng thread bốn thứ. Đó là lời gọi futex theo op và mã trả về, lần `hrtimer_init`, lần `futex_wait_queue` gọi `schedule()`, và lần thread rời CPU ở trạng thái ngủ `S`. Script đếm cũng ghi lại các sự kiện `hrtimer_start`, `hrtimer_cancel` và `hrtimer_expire_entry` của timer chờ. Script tổng hợp ghép ba sự kiện này theo địa chỉ timer.
- Chạy chương trình đo giá. Chương trình này gọi futex với giá trị mong đợi khác futex word, nên mọi lời gọi trả `EAGAIN` ngay. Nó đo ba kiểu lời gọi, là `FUTEX_WAIT`, `FUTEX_WAIT_BITSET` không hạn chót, và `FUTEX_WAIT_BITSET` có hạn chót như lời gọi của `pthread_mutex_clocklock`. Mỗi kiểu được gọi một triệu lần trong mỗi vòng, và chương trình chạy 7 vòng.

Ba script tổng hợp in median và min-max, các hiệu tính theo từng lần chạy, và mọi phép tính mà phần giải thích dùng:

<details>
<summary>Code (lab.sh)</summary>

```bash
#!/bin/bash
# The whole futex-count lab, run inside the guest from the directory that holds
# contended_vm.cpp, eagain_cost.cpp, trace_run.sh, sum_vm.py, count_sum.py and
# eagain_sum.py. Prints each command, then its output with "# -> " in front.
# trace_run.sh needs root (sudo).
#   bash lab.sh
run() {
  echo "$1"
  bash -c "$1" 2>&1 | sed 's/^/# -> /'
}
run 'grep PRETTY_NAME /etc/os-release'
run 'uname -r'
run 'ldd --version | head -1'
run 'g++ --version | head -1'
run 'dpkg-query -W libc6 libstdc++6'
run 'nproc'
run 'cat /proc/sys/kernel/perf_event_paranoid'
run 'ls /sys/bus/event_source/devices | tr "\n" " "; echo'
run 'sudo dmesg | grep -o "Performance Events: .*"'
run 'grep -E "^# CONFIG_DEBUG_OBJECTS is|^CONFIG_RANDOMIZE_KSTACK_OFFSET_DEFAULT|^CONFIG_HZ=" /boot/config-$(uname -r)'
run 'echo "nohz_full [$(cat /sys/devices/system/cpu/nohz_full)] clocksource $(cat /sys/devices/system/clocksource/clocksource0/current_clocksource)"'
run 'sudo cat /sys/kernel/tracing/set_event /sys/kernel/tracing/kprobe_events /sys/kernel/tracing/synthetic_events | wc -l'
run 'g++ -std=c++17 -O2 -Wall -Wextra -pthread contended_vm.cpp -o /tmp/contended_vm'
run 'g++ -std=c++17 -O2 -Wall -Wextra eagain_cost.cpp -o /tmp/eagain_cost'
run 'cut -d" " -f1-3 /proc/loadavg'
run 'for i in 1 2 3 4 5 6 7; do echo "run $i"; /tmp/contended_vm; done | tee runs_vm.txt'
run 'for i in 1 2 3 4 5; do echo "run $i"; sudo bash trace_run.sh counts_$i.txt; done | tee runs_count.txt'
run '/tmp/eagain_cost | tee eagain.txt'
run 'cut -d" " -f1-3 /proc/loadavg'
run 'python3 sum_vm.py runs_vm.txt'
run 'python3 sum_vm.py runs_count.txt'
run 'python3 count_sum.py runs_vm.txt runs_count.txt eagain.txt counts_1.txt counts_2.txt counts_3.txt counts_4.txt counts_5.txt'
run 'python3 eagain_sum.py eagain.txt'
```

</details>

<details>
<summary>Code (contended_vm.cpp)</summary>

```cpp
// Cost of a contended lock + unlock pair, plain and timed, in the lab VM. This is
// contended.cpp without the cpu_core cycle counters: the guest has no PMU, so the
// kernel share is the thread's system time over user + system time (getrusage
// RUSAGE_THREAD, sampled at the 1 ms tick). Threads pinned to distinct vCPUs loop
// for 300 ms: acquire, add 1 to a shared counter, count an owner change when the
// previous holder was another thread, release. Each thread counts its voluntary
// context switches, i.e. the times it fell asleep. Worker threads are named
// "<threads>t-<variant>" so that a kernel trace can be split by variant.
// Build and run (in the guest):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread contended_vm.cpp -o /tmp/contended_vm && /tmp/contended_vm
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

template <typename Mutex>
struct alignas(64) own_line {
    Mutex m;
};
static own_line<std::mutex> plain;
static own_line<std::timed_mutex> timed;
static struct alignas(64) {
    long counter;
    long owner_changes;
    int last_owner;
} shared;

static double seconds(const timeval& t)
{
    return t.tv_sec + t.tv_usec / 1e6;
}

template <typename Acquire, typename Release>
static void run(const char* name, const std::vector<int>& cpus, Acquire acquire, Release release)
{
    int n = cpus.size();
    shared.counter = 0;
    shared.last_owner = -1;
    shared.owner_changes = 0;
    std::atomic<int> ready{0};
    std::atomic<bool> go{false}, stop{false};
    std::vector<long> pairs(n), sleeps(n), timeouts(n);
    std::vector<double> user_s(n), system_s(n);
    std::vector<std::thread> pool;
    for (int i = 0; i < n; ++i)
        pool.emplace_back([&, i] {
            cpu_set_t set;
            CPU_ZERO(&set);
            CPU_SET(cpus[i], &set);
            pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
            pthread_setname_np(pthread_self(), (std::to_string(n) + "t-" + name).c_str());
            rusage before, after;
            getrusage(RUSAGE_THREAD, &before);
            ready.fetch_add(1);
            while (!go.load())
                ;
            long mine = 0, failed = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                if (!acquire()) {
                    ++failed;
                    continue;
                }
                ++shared.counter;
                if (shared.last_owner != i) {
                    ++shared.owner_changes;
                    shared.last_owner = i;
                }
                release();
                ++mine;
            }
            getrusage(RUSAGE_THREAD, &after);
            pairs[i] = mine;
            timeouts[i] = failed;
            sleeps[i] = after.ru_nvcsw - before.ru_nvcsw;
            user_s[i] = seconds(after.ru_utime) - seconds(before.ru_utime);
            system_s[i] = seconds(after.ru_stime) - seconds(before.ru_stime);
        });
    while (ready.load() < n)
        ;
    auto t0 = std::chrono::steady_clock::now();
    go = true;
    std::this_thread::sleep_for(300ms);
    stop = true;
    auto t1 = std::chrono::steady_clock::now();
    for (auto& t : pool)
        t.join();

    double ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / shared.counter;
    auto [least, most] = std::minmax_element(pairs.begin(), pairs.end());
    long sleeps_total = 0, timeouts_total = 0;
    double user_total = 0, system_total = 0;
    for (int i = 0; i < n; ++i) {
        sleeps_total += sleeps[i];
        timeouts_total += timeouts[i];
        user_total += user_s[i];
        system_total += system_s[i];
    }
    std::printf("%dt %-9s ns %6.1f pairs %8ld owner %4.1f%% share %4.1f-%4.1f%% sleeps %6ld"
                " per_thread %6.0f kernel %4.1f%% timeouts %ld\n",
                n, name, ns, shared.counter, 100.0 * shared.owner_changes / shared.counter,
                100.0 * *least / shared.counter, 100.0 * *most / shared.counter, sleeps_total,
                double(sleeps_total) / n, 100 * system_total / (user_total + system_total),
                timeouts_total);
}

int main()
{
    const auto d0 = std::chrono::steady_clock::now() + 1h;
    for (const auto& cpus : {std::vector<int>{1, 2}, std::vector<int>{0, 1, 2, 3}}) {
        run("mutex", cpus, [] { plain.m.lock(); return true; }, [] { plain.m.unlock(); });
        run("timed", cpus, [] { timed.m.lock(); return true; }, [] { timed.m.unlock(); });
        run("lock_for", cpus, [] { return timed.m.try_lock_for(1s); }, [] { timed.m.unlock(); });
        run("until", cpus, [&] { return timed.m.try_lock_until(d0); }, [] { timed.m.unlock(); });
        run("now+lock", cpus, [] {
            std::chrono::steady_clock::now();
            timed.m.lock();
            return true;
        }, [] { timed.m.unlock(); });
    }
}
```

</details>

<details>
<summary>Code (eagain_cost.cpp)</summary>

```cpp
// Cost of one futex wait call that returns EAGAIN at once (the futex word is 0,
// the call expects 1), in one thread pinned to vCPU 1: FUTEX_WAIT_PRIVATE and
// FUTEX_WAIT_BITSET_PRIVATE without a timeout, and FUTEX_WAIT_BITSET_PRIVATE
// with an absolute CLOCK_MONOTONIC deadline one hour ahead, the call that
// pthread_mutex_clocklock makes. 1,000,000 calls per variant, 7 rounds, the
// variants interleaved within each round.
// Build and run (in the guest):
//   g++ -std=c++17 -O2 -Wall -Wextra eagain_cost.cpp -o /tmp/eagain_cost && /tmp/eagain_cost
#include <linux/futex.h>
#include <sched.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>

static unsigned word;

static void measure(int round, const char* name, int op, const timespec* deadline)
{
    const long calls = 1000000;
    long eagain = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (long i = 0; i < calls; ++i)
        if (syscall(SYS_futex, &word, op, 1, deadline, nullptr, FUTEX_BITSET_MATCH_ANY) == -1 &&
            errno == EAGAIN)
            ++eagain;
    auto t1 = std::chrono::steady_clock::now();
    std::printf("round %d %-14s ns %6.1f eagain %ld\n", round, name,
                std::chrono::duration<double, std::nano>(t1 - t0).count() / calls, eagain);
}

int main()
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(1, &set);
    sched_setaffinity(0, sizeof(set), &set);
    timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += 3600;
    for (int round = 1; round <= 7; ++round) {
        measure(round, "wait", FUTEX_WAIT_PRIVATE, nullptr);
        measure(round, "bitset", FUTEX_WAIT_BITSET_PRIVATE, nullptr);
        measure(round, "bitset+timer", FUTEX_WAIT_BITSET_PRIVATE, &deadline);
    }
}
```

</details>

<details>
<summary>Code (trace_run.sh)</summary>

```bash
#!/bin/bash
# One counting run, as root in the guest, while /tmp/contended_vm runs as user
# lab. In-kernel histograms (hist triggers) count per thread id: the futex calls
# by op and result (sys_enter_futex paired with sys_exit_futex through the
# synthetic event futex_call), hrtimer_init by clock, the calls of schedule() by
# caller, and sched_switch by the state of the thread leaving. The ring buffer
# records task_rename (thread id -> "<n>t-<variant>") and the hrtimer_start,
# hrtimer_cancel and hrtimer_expire_entry events that a script pairs by timer
# address. Prints the program's lines and the events lost, writes the rest to $1.
#   sudo bash trace_run.sh counts_1.txt
T=/sys/kernel/tracing
E=$T/events
wakeup=0x$(grep -w hrtimer_wakeup /proc/kallsyms | cut -d' ' -f1)
hists=(
  "syscalls/sys_enter_futex|hist:keys=common_pid:op_v=op"
  "synthetic/futex_call|hist:keys=tid,op,ret"
  "syscalls/sys_exit_futex|hist:keys=common_pid:opx=\$op_v:onmatch(syscalls.sys_enter_futex).trace(futex_call,common_pid,\$opx,ret)"
  "timer/hrtimer_init|hist:keys=common_pid,clockid"
  "futex_lab/schedule_call|hist:keys=common_pid,caller.sym"
  "sched/sched_switch|hist:keys=prev_pid,prev_state"
)
recorded=(task/task_rename timer/hrtimer_start timer/hrtimer_cancel timer/hrtimer_expire_entry)
echo 0 > $T/tracing_on
echo 16384 > $T/buffer_size_kb
echo > $T/trace
echo 'futex_call int tid; int op; long ret' > $T/synthetic_events
echo 'p:futex_lab/schedule_call schedule caller=$stack0' > $T/kprobe_events
for h in "${hists[@]}"; do
  echo "${h#*|}" > "$E/${h%%|*}/trigger"
done
for e in syscalls/sys_enter_futex syscalls/sys_exit_futex timer/hrtimer_init \
         timer/hrtimer_cancel sched/sched_switch task/task_rename; do
  echo 0 > $E/$e/filter
done
echo "function == $wakeup" > $E/timer/hrtimer_start/filter
echo "function == $wakeup" > $E/timer/hrtimer_expire_entry/filter
for e in "${recorded[@]}"; do
  echo 1 > $E/$e/enable
done
echo 1 > $T/tracing_on
sudo -u lab /tmp/contended_vm
echo 0 > $T/tracing_on
for e in "${recorded[@]}"; do
  echo 0 > $E/$e/enable
done
echo "lost events: $(cat $T/per_cpu/cpu*/stats | awk '/^(overrun|dropped events):/{s += $NF} END {print s}')"
{
  grep -v '^#' $T/trace
  for h in "${hists[@]}"; do
    echo "== ${h%%|*}"
    grep -E '^\{|^ *Dropped' "$E/${h%%|*}/hist"
  done
} > "$1"
for ((i = ${#hists[@]} - 1; i >= 0; i--)); do
  h=${hists[i]}
  [[ ${h%%|*} == synthetic/futex_call ]] || echo "!${h#*|}" >> "$E/${h%%|*}/trigger"
done
echo '!hist:keys=tid,op,ret' >> $E/synthetic/futex_call/trigger
echo '!futex_call' >> $T/synthetic_events
echo > $T/kprobe_events
echo 0 > $E/timer/hrtimer_start/filter
echo 0 > $E/timer/hrtimer_expire_entry/filter
echo > $T/trace
```

</details>

<details>
<summary>Code (sum_vm.py)</summary>

```python
# Summarizes the /tmp/contended_vm lines of runs_vm.txt (untraced runs) or
# runs_count.txt (traced runs): per thread count and variant, the median and
# min-max over the runs of ns per lock/unlock pair (wall time / total pairs),
# owner changes, sleeps per thread and kernel share (system / (user + system)
# time); then until - timed and lock_for - timed, paired by run. A difference
# counts as distinguishable only when its min-max range over the runs does not
# contain 0.
#   python3 sum_vm.py runs_vm.txt
import re
import statistics
import sys

rows = {}
pattern = re.compile(r"^(\d)t (\S+) +ns +([\d.]+) pairs +(\d+) owner +([\d.]+)% share +[\d.]+-"
                     r"[\d.]+% sleeps +(\d+) per_thread +\d+ kernel +([\d.]+)% timeouts (\d+)")
for line in open(sys.argv[1]):
    m = pattern.match(line)
    if m:
        n, var = int(m.group(1)), m.group(2)
        rows.setdefault((n, var), []).append({
            "ns": float(m.group(3)), "owner": float(m.group(5)), "sleeps": int(m.group(6)) / n,
            "kernel": float(m.group(7)), "timeouts": int(m.group(8))})


def stat(values, fmt):
    return (fmt + " [" + fmt + ", " + fmt + "]") % (statistics.median(values), min(values), max(values))


variants = ["mutex", "timed", "lock_for", "until", "now+lock"]
for n in (2, 4):
    print("%d threads, %d runs: median [min, max]" % (n, len(rows[(n, "mutex")])))
    print("  variant   ns per pair          owner changes %    sleeps per thread     kernel %"
          "           timeouts")
    for v in variants:
        rs = rows[(n, v)]
        print("  %-9s %-20s %-18s %-21s %-18s %d" % (
            v, stat([r["ns"] for r in rs], "%.1f"), stat([r["owner"] for r in rs], "%.1f"),
            stat([r["sleeps"] for r in rs], "%.0f"), stat([r["kernel"] for r in rs], "%.1f"),
            sum(r["timeouts"] for r in rs)))
    for v in ("until", "lock_for"):
        for key, unit in [("ns", "ns per pair"), ("sleeps", "sleeps per thread"),
                          ("kernel", "kernel % points"), ("owner", "owner % points")]:
            d = [r[key] - b[key] for r, b in zip(rows[(n, v)], rows[(n, "timed")])]
            verdict = "yes" if min(d) > 0 or max(d) < 0 else "no"
            print("  %-16s %-17s %-24s distinguishable %s" % (
                v + " - timed", unit, stat(d, "%.1f"), verdict))
```

</details>

<details>
<summary>Code (count_sum.py)</summary>

```python
# Summarizes the counting runs, with the untraced runs and the EAGAIN cost for
# the cross-checks at the end. Inputs: runs_vm.txt (untraced program lines),
# runs_count.txt (traced program lines), eagain.txt, counts_<i>.txt from
# trace_run.sh. Per counting run and variant it sums the worker threads'
# counts, then prints per thread and per lock/unlock pair the median and
# min-max over the runs. Timers are paired by address in trace order:
# hrtimer_start of a worker, then hrtimer_cancel (removed while still queued)
# or hrtimer_cancel + hrtimer_expire_entry (fired).
#   python3 count_sum.py runs_vm.txt runs_count.txt eagain.txt counts_*.txt
import re
import statistics
import sys
from collections import Counter, defaultdict

OPS = {128: "WAIT_PRIVATE", 137: "WAIT_BITSET_PRIVATE", 129: "WAKE_PRIVATE"}
RESULTS = {0: "0", -11: "EAGAIN", -110: "ETIMEDOUT"}
VARIANTS = ["mutex", "timed", "lock_for", "until", "now+lock"]
program_line = re.compile(r"^(\d)t (\S+) +ns +([\d.]+) pairs +(\d+)")
event = re.compile(r"^\s*(.+)-(\d+)\s+\[\d+\]\s+\S+\s+[\d.]+: (\w+): (.*)$")
key = re.compile(r"(\w+):\s+(?:\[[0-9a-f]+\] )?([^,\s]+)")


def program_runs(path):
    runs = []
    for line in open(path):
        if line.startswith("run "):
            runs.append({})
        m = program_line.match(line)
        if m:
            runs[-1][m.group(1) + "t-" + m.group(2)] = (float(m.group(3)), int(m.group(4)))
    return runs


untraced = program_runs(sys.argv[1])
traced = program_runs(sys.argv[2])
eagain_ns = defaultdict(list)
for line in open(sys.argv[3]):
    f = line.split()
    if f and f[0] == "round":
        eagain_ns[f[2]].append(float(f[4]))

runs = []
dropped = 0
for path in sys.argv[4:]:
    name = {}
    counts = defaultdict(Counter)
    armed, fired = {}, {}
    section = None
    for line in open(path):
        if line.startswith("== "):
            section = line[3:].strip()
            continue
        if section is None:
            m = event.match(line)
            if not m:
                continue
            pid, ev, rest = int(m.group(2)), m.group(3), m.group(4)
            fields = dict(kv.split("=", 1) for kv in rest.split() if "=" in kv)
            if ev == "task_rename" and re.match(r"\dt-", fields["newcomm"]):
                name[int(fields["pid"])] = fields["newcomm"]
            elif ev == "hrtimer_start" and pid in name:
                armed[fields["hrtimer"]] = pid
                counts[pid]["start"] += 1
            elif ev == "hrtimer_cancel" and fields["hrtimer"] in armed:
                owner = armed.pop(fields["hrtimer"])
                counts[owner]["cancel"] += 1
                fired[fields["hrtimer"]] = owner
            elif ev == "hrtimer_expire_entry" and fields["hrtimer"] in fired:
                owner = fired.pop(fields["hrtimer"])
                counts[owner]["cancel"] -= 1
                counts[owner]["expire"] += 1
            continue
        if "Dropped:" in line:
            dropped += int(line.split()[-1])
        if not line.startswith("{"):
            continue
        keys = dict(key.findall(line.split("}")[0]))
        hits = int(line.split("hitcount:")[1])
        if section == "synthetic/futex_call":
            ret = int(keys["ret"])
            ret = ret - 2**64 if ret >= 2**63 else ret
            op = OPS.get(int(keys["op"]), "op_" + keys["op"])
            if op == "WAKE_PRIVATE":
                res = "woke_%d" % ret if ret in (0, 1) else "other"
            else:
                res = RESULTS.get(ret, "other")
            counts[int(keys["tid"])][(op, res)] += hits
        elif section == "timer/hrtimer_init":
            counts[int(keys["common_pid"])]["init"] += hits
        elif section == "futex_lab/schedule_call" and keys["caller"] == "futex_wait_queue":
            counts[int(keys["common_pid"])]["schedule"] += hits
        elif section == "sched/sched_switch":
            state = "sleep_S" if keys["prev_state"] == "1" else "switch_other"
            counts[int(keys["prev_pid"])][state] += hits
    totals = defaultdict(Counter)
    for pid, comm in name.items():
        totals[comm].update(counts[pid])
    runs.append(totals)


def stat(values, fmt="%.0f"):
    return (fmt + " [" + fmt + ", " + fmt + "]") % (statistics.median(values), min(values), max(values))


def metrics(n, v):
    comm = "%dt-%s" % (n, v)
    wait_op = "WAIT_BITSET_PRIVATE" if v in ("lock_for", "until") else "WAIT_PRIVATE"
    out = defaultdict(list)
    for totals, program in zip(runs, traced):
        t = totals[comm]
        pairs = program[comm][1]
        ops = {x: val for x, val in t.items() if isinstance(x, tuple)}
        row = {
            "waits": sum(val for x, val in ops.items() if x[0] == wait_op),
            "waits_0": t[(wait_op, "0")], "eagain": t[(wait_op, "EAGAIN")],
            "etimedout": t[(wait_op, "ETIMEDOUT")], "waits_other": t[(wait_op, "other")],
            "woke_0": t[("WAKE_PRIVATE", "woke_0")], "woke_1": t[("WAKE_PRIVATE", "woke_1")],
            "wake_other": t[("WAKE_PRIVATE", "other")],
            "queued": sum(val for x, val in ops.items() if x[0] != "WAKE_PRIVATE" and x[1] != "EAGAIN"),
            "schedule": t["schedule"], "sleeps": t["sleep_S"], "switch_other": t["switch_other"],
            "init": t["init"], "start": t["start"], "cancel": t["cancel"], "expire": t["expire"],
            "other_ops": sum(val for x, val in ops.items() if x[0] not in (wait_op, "WAKE_PRIVATE")),
        }
        row["wakes"] = row["woke_0"] + row["woke_1"] + row["wake_other"]
        row["not_slept"] = row["queued"] - row["sleeps"]
        row["no_schedule"] = row["queued"] - row["schedule"]
        row["futex"] = row["waits"] + row["wakes"]
        for x, val in row.items():
            out[x].append(val / n)
            out["pair_" + x].append(val / pairs)
        out["eagain_share"].append(row["eagain"] / row["waits"])
        out["pairs"].append(pairs)
    return wait_op, out


print("histogram entries dropped: %d" % dropped)
m = {}
for n in (2, 4):
    print("%d threads, %d counting runs: median [min, max]" % (n, len(runs)))
    for v in VARIANTS:
        wait_op, r = m[(n, v)] = metrics(n, v)
        print("  %dt-%s" % (n, v))
        print("    per thread: %s calls %s -> 0 %s, EAGAIN %s, ETIMEDOUT %s, other %s" % (
            wait_op, stat(r["waits"]), stat(r["waits_0"]), stat(r["eagain"]),
            stat(r["etimedout"]), stat(r["waits_other"])))
        print("    per thread: WAKE_PRIVATE calls %s -> woke 0 %s, woke 1 %s, other %s;"
              " other wait ops %s" % (stat(r["wakes"]), stat(r["woke_0"]), stat(r["woke_1"]),
                                      stat(r["wake_other"]), stat(r["other_ops"], "%.1f")))
        print("    per thread: queued waits %s, schedule() from futex_wait_queue %s, sleeps (S) %s,"
              " queued but not slept %s, of which without schedule() %s" % (
                  stat(r["queued"]), stat(r["schedule"]), stat(r["sleeps"]),
                  stat(r["not_slept"]), stat(r["no_schedule"])))
        print("    per thread: hrtimer init %s, start %s, cancel %s, expire %s" % (
            stat(r["init"]), stat(r["start"]), stat(r["cancel"]), stat(r["expire"])))
        print("    per pair: wait calls %s, wake calls %s, futex calls %s, EAGAIN share of waits %s,"
              " wakes that woke nobody %s" % (
                  stat(r["pair_waits"], "%.3g"), stat(r["pair_wakes"], "%.3g"),
                  stat(r["pair_futex"], "%.3g"), stat(r["eagain_share"], "%.4f"),
                  stat(r["pair_woke_0"], "%.3g")))
        print("    per pair: hrtimer init %s, start %s, cancel %s, expire %s,"
              " queued waits not slept %s, of which without schedule() %s" % (
                  stat(r["pair_init"], "%.3g"), stat(r["pair_start"], "%.3g"),
                  stat(r["pair_cancel"], "%.3g"), stat(r["pair_expire"], "%.3g"),
                  stat(r["pair_not_slept"], "%.3g"), stat(r["pair_no_schedule"], "%.3g")))
    for v in ("until", "lock_for"):
        a, b = m[(n, v)][1], m[(n, "timed")][1]
        print("  %s / timed per pair, paired by run: wait calls %s, futex calls %s" % (
            v, stat([x / y for x, y in zip(a["pair_waits"], b["pair_waits"])], "%.2f"),
            stat([x / y for x, y in zip(a["pair_futex"], b["pair_futex"])], "%.2f")))

wait_cost = statistics.median(eagain_ns["bitset"])
timer_cost = statistics.median([x - y for x, y in zip(eagain_ns["bitset+timer"], eagain_ns["bitset"])])
print("EAGAIN call %.1f ns, deadline adds %.1f ns (medians from eagain.txt)" % (wait_cost, timer_cost))
for n in (2, 4):
    until, timed = m[(n, "until")][1], m[(n, "timed")][1]
    diff = [r["%dt-until" % n][0] - r["%dt-timed" % n][0] for r in untraced]
    extra_ms = [(r["%dt-until" % n][0] - r["%dt-timed" % n][0]) * r["%dt-until" % n][1] / 1e6
                for r in untraced]
    armed = [x * n for x in until["start"]]
    not_slept = [x * n for x in until["not_slept"]]
    print("%d threads, until - timed:" % n)
    print("  untraced: %s ns per pair, extra time per run %s ms (difference x until pairs, by run)" % (
        stat(diff, "%.1f"), stat(extra_ms, "%.1f")))
    print("  traced: armed timers per run %s, of them in waits that did not sleep %s" % (
        stat(armed), stat(not_slept)))
    print("  time each armed timer would need to cost to explain the extra time: %.1f us"
          " (%.1f us per not-slept wait)" % (
              1000 * statistics.median(extra_ms) / statistics.median(armed),
              1000 * statistics.median(extra_ms) / statistics.median(not_slept)))
    setup = statistics.median(until["pair_waits"]) * timer_cost
    extra_calls = statistics.median([u - t for u, t in zip(until["pair_futex"], timed["pair_futex"])])
    print("  per pair: timer setup %.4f timed wait calls x %.1f ns = %.1f ns; extra futex calls"
          " %.4f x %.1f ns = %.1f ns; sum %.1f ns vs untraced difference %.1f ns" % (
              statistics.median(until["pair_waits"]), timer_cost, setup, extra_calls, wait_cost,
              extra_calls * wait_cost, setup + extra_calls * wait_cost, statistics.median(diff)))
```

</details>

<details>
<summary>Code (eagain_sum.py)</summary>

```python
# Median and min-max over the rounds of eagain_cost's ns per call, and the
# differences between variants, paired by round.
#   python3 eagain_sum.py eagain.txt
import statistics
import sys

ns = {}
for line in open(sys.argv[1]):
    f = line.split()
    if f[0] == "round":
        ns.setdefault(f[2], []).append(float(f[4]))


def stat(values):
    return "%.1f [%.1f, %.1f]" % (statistics.median(values), min(values), max(values))


for v in ns:
    print("%-20s ns per call %s" % (v, stat(ns[v])))
for a, b in [("bitset", "wait"), ("bitset+timer", "bitset")]:
    print("%-20s ns per call %s" % (a + " - " + b, stat([x - y for x, y in zip(ns[a], ns[b])])))
```

</details>

<details>
<summary>Output</summary>

```bash
grep PRETTY_NAME /etc/os-release
# -> PRETTY_NAME="Ubuntu 24.04.5 LTS"
uname -r
# -> 6.8.0-147-generic
ldd --version | head -1
# -> ldd (Ubuntu GLIBC 2.39-0ubuntu8.12) 2.39
g++ --version | head -1
# -> g++ (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0
dpkg-query -W libc6 libstdc++6
# -> libc6:amd64	2.39-0ubuntu8.12
# -> libstdc++6:amd64	14.2.0-4ubuntu2~24.04.1
nproc
# -> 4
cat /proc/sys/kernel/perf_event_paranoid
# -> 4
ls /sys/bus/event_source/devices | tr "\n" " "; echo
# -> breakpoint kprobe msr software tracepoint uprobe 
sudo dmesg | grep -o "Performance Events: .*"
# -> Performance Events: unsupported p6 CPU model 170 no PMU driver, software events only.
grep -E "^# CONFIG_DEBUG_OBJECTS is|^CONFIG_RANDOMIZE_KSTACK_OFFSET_DEFAULT|^CONFIG_HZ=" /boot/config-$(uname -r)
# -> CONFIG_HZ=1000
# -> CONFIG_RANDOMIZE_KSTACK_OFFSET_DEFAULT=y
# -> # CONFIG_DEBUG_OBJECTS is not set
echo "nohz_full [$(cat /sys/devices/system/cpu/nohz_full)] clocksource $(cat /sys/devices/system/clocksource/clocksource0/current_clocksource)"
# -> nohz_full [(null)] clocksource kvm-clock
sudo cat /sys/kernel/tracing/set_event /sys/kernel/tracing/kprobe_events /sys/kernel/tracing/synthetic_events | wc -l
# -> 0
g++ -std=c++17 -O2 -Wall -Wextra -pthread contended_vm.cpp -o /tmp/contended_vm
g++ -std=c++17 -O2 -Wall -Wextra eagain_cost.cpp -o /tmp/eagain_cost
cut -d" " -f1-3 /proc/loadavg
# -> 0.00 0.10 0.07
for i in 1 2 3 4 5 6 7; do echo "run $i"; /tmp/contended_vm; done | tee runs_vm.txt
# -> run 1
# -> 2t mutex     ns   46.0 pairs  6528548 owner 21.0% share 46.9-53.1% sleeps    502 per_thread    251 kernel 36.5% timeouts 0
# -> 2t timed     ns   46.1 pairs  6503485 owner 21.8% share 49.2-50.8% sleeps    449 per_thread    224 kernel 43.7% timeouts 0
# -> 2t lock_for  ns   99.9 pairs  3004819 owner 53.2% share 49.0-51.0% sleeps    118 per_thread     59 kernel 44.9% timeouts 0
# -> 2t until     ns   53.6 pairs  5597592 owner 20.2% share 47.5-52.5% sleeps    169 per_thread     84 kernel 45.3% timeouts 0
# -> 2t now+lock  ns   84.1 pairs  3570292 owner 61.5% share 48.9-51.1% sleeps    216 per_thread    108 kernel 39.6% timeouts 0
# -> 4t mutex     ns   56.4 pairs  5321299 owner 17.7% share 23.3-27.1% sleeps  80990 per_thread  20248 kernel 61.0% timeouts 0
# -> 4t timed     ns   56.9 pairs  5269078 owner 18.2% share 22.5-28.1% sleeps  81404 per_thread  20351 kernel 61.8% timeouts 0
# -> 4t lock_for  ns  132.2 pairs  2269599 owner 50.1% share 19.8-27.6% sleeps  74167 per_thread  18542 kernel 63.7% timeouts 0
# -> 4t until     ns   57.3 pairs  5235770 owner 16.8% share 15.4-31.4% sleeps  82469 per_thread  20617 kernel 63.6% timeouts 0
# -> 4t now+lock  ns  118.7 pairs  2527619 owner 47.2% share 22.2-27.6% sleeps  79156 per_thread  19789 kernel 58.8% timeouts 0
# -> run 2
# -> 2t mutex     ns   45.4 pairs  6607065 owner 23.0% share 45.7-54.3% sleeps    266 per_thread    133 kernel 43.0% timeouts 0
# -> 2t timed     ns   45.8 pairs  6553573 owner 21.1% share 46.3-53.7% sleeps    403 per_thread    202 kernel 40.6% timeouts 0
# -> 2t lock_for  ns   74.3 pairs  4038393 owner 72.9% share 49.8-50.2% sleeps    136 per_thread     68 kernel 37.0% timeouts 0
# -> 2t until     ns   52.0 pairs  5768145 owner 20.6% share 46.5-53.5% sleeps    213 per_thread    106 kernel 43.1% timeouts 0
# -> 2t now+lock  ns   78.2 pairs  3835408 owner 64.8% share 47.6-52.4% sleeps    203 per_thread    102 kernel 29.1% timeouts 0
# -> 4t mutex     ns   56.5 pairs  5307249 owner 17.9% share 22.6-26.9% sleeps  79359 per_thread  19840 kernel 63.5% timeouts 0
# -> 4t timed     ns   57.5 pairs  5217993 owner 18.1% share 21.6-26.4% sleeps  78887 per_thread  19722 kernel 64.3% timeouts 0
# -> 4t lock_for  ns  126.7 pairs  2368456 owner 50.0% share 22.5-27.0% sleeps  70831 per_thread  17708 kernel 62.8% timeouts 0
# -> 4t until     ns   57.6 pairs  5210556 owner 17.3% share 20.0-29.6% sleeps  80992 per_thread  20248 kernel 64.3% timeouts 0
# -> 4t now+lock  ns  119.5 pairs  2511231 owner 47.8% share 23.4-26.8% sleeps  75588 per_thread  18897 kernel 60.9% timeouts 0
# -> run 3
# -> 2t mutex     ns   46.7 pairs  6433346 owner 21.6% share 48.2-51.8% sleeps    434 per_thread    217 kernel 43.3% timeouts 0
# -> 2t timed     ns   47.3 pairs  6344114 owner 21.5% share 48.0-52.0% sleeps    389 per_thread    194 kernel 37.6% timeouts 0
# -> 2t lock_for  ns   83.5 pairs  3596250 owner 75.4% share 47.9-52.1% sleeps    165 per_thread     82 kernel 31.3% timeouts 0
# -> 2t until     ns   55.8 pairs  5375086 owner 21.3% share 46.3-53.7% sleeps    191 per_thread     96 kernel 49.8% timeouts 0
# -> 2t now+lock  ns   94.3 pairs  3183190 owner 53.9% share 48.9-51.1% sleeps    213 per_thread    106 kernel 41.6% timeouts 0
# -> 4t mutex     ns   57.6 pairs  5211350 owner 17.5% share 20.9-29.0% sleeps  75493 per_thread  18873 kernel 59.8% timeouts 0
# -> 4t timed     ns   58.5 pairs  5129281 owner 18.6% share 21.8-27.2% sleeps  79127 per_thread  19782 kernel 60.9% timeouts 0
# -> 4t lock_for  ns  135.7 pairs  2210740 owner 51.4% share 19.1-29.2% sleeps  70453 per_thread  17613 kernel 61.8% timeouts 0
# -> 4t until     ns   60.1 pairs  4990352 owner 17.4% share 14.8-34.0% sleeps  78399 per_thread  19600 kernel 63.9% timeouts 0
# -> 4t now+lock  ns  122.7 pairs  2445246 owner 48.8% share 22.1-26.4% sleeps  73502 per_thread  18376 kernel 57.0% timeouts 0
# -> run 4
# -> 2t mutex     ns   50.8 pairs  5905607 owner 21.6% share 46.1-53.9% sleeps    429 per_thread    214 kernel 40.1% timeouts 0
# -> 2t timed     ns   49.9 pairs  6013431 owner 21.6% share 45.5-54.5% sleeps    466 per_thread    233 kernel 38.1% timeouts 0
# -> 2t lock_for  ns  112.0 pairs  2679010 owner 55.0% share 49.7-50.3% sleeps    130 per_thread     65 kernel 47.8% timeouts 0
# -> 2t until     ns   56.0 pairs  5357765 owner 21.1% share 47.6-52.4% sleeps    161 per_thread     80 kernel 42.5% timeouts 0
# -> 2t now+lock  ns   99.1 pairs  3029044 owner 53.2% share 49.1-50.9% sleeps    207 per_thread    104 kernel 38.4% timeouts 0
# -> 4t mutex     ns   57.0 pairs  5261572 owner 18.2% share 21.0-27.6% sleeps  78885 per_thread  19721 kernel 63.0% timeouts 0
# -> 4t timed     ns   58.5 pairs  5130491 owner 18.1% share 23.8-26.4% sleeps  77306 per_thread  19326 kernel 64.8% timeouts 0
# -> 4t lock_for  ns  134.2 pairs  2235255 owner 48.7% share 22.5-27.0% sleeps  70708 per_thread  17677 kernel 64.1% timeouts 0
# -> 4t until     ns   60.8 pairs  4934454 owner 16.6% share 21.7-29.6% sleeps  74465 per_thread  18616 kernel 63.7% timeouts 0
# -> 4t now+lock  ns  123.8 pairs  2424080 owner 48.1% share 23.2-28.0% sleeps  74742 per_thread  18686 kernel 57.5% timeouts 0
# -> run 5
# -> 2t mutex     ns   47.4 pairs  6335532 owner 21.2% share 46.2-53.8% sleeps    413 per_thread    206 kernel 42.4% timeouts 0
# -> 2t timed     ns   49.9 pairs  6017610 owner 22.0% share 49.5-50.5% sleeps    439 per_thread    220 kernel 43.8% timeouts 0
# -> 2t lock_for  ns  105.3 pairs  2849780 owner 55.1% share 45.6-54.4% sleeps    145 per_thread     72 kernel 43.7% timeouts 0
# -> 2t until     ns   56.6 pairs  5304283 owner 20.9% share 48.7-51.3% sleeps    178 per_thread     89 kernel 46.7% timeouts 0
# -> 2t now+lock  ns   94.4 pairs  3178926 owner 53.2% share 49.0-51.0% sleeps    232 per_thread    116 kernel 40.1% timeouts 0
# -> 4t mutex     ns   57.3 pairs  5234033 owner 18.2% share 18.7-29.8% sleeps  73296 per_thread  18324 kernel 62.5% timeouts 0
# -> 4t timed     ns   60.0 pairs  5000920 owner 19.1% share 18.7-28.9% sleeps  74413 per_thread  18603 kernel 65.4% timeouts 0
# -> 4t lock_for  ns  128.6 pairs  2332741 owner 51.2% share 17.9-28.1% sleeps  68553 per_thread  17138 kernel 60.5% timeouts 0
# -> 4t until     ns   59.5 pairs  5043425 owner 17.0% share 16.9-31.4% sleeps  74732 per_thread  18683 kernel 65.0% timeouts 0
# -> 4t now+lock  ns  118.9 pairs  2522826 owner 49.7% share 20.8-27.4% sleeps  72616 per_thread  18154 kernel 61.9% timeouts 0
# -> run 6
# -> 2t mutex     ns   52.4 pairs  5726482 owner 22.8% share 47.8-52.2% sleeps    279 per_thread    140 kernel 40.8% timeouts 0
# -> 2t timed     ns   48.3 pairs  6208192 owner 22.1% share 44.9-55.1% sleeps    370 per_thread    185 kernel 42.0% timeouts 0
# -> 2t lock_for  ns  113.6 pairs  2641618 owner 52.8% share 44.7-55.3% sleeps    107 per_thread     54 kernel 45.2% timeouts 0
# -> 2t until     ns   56.1 pairs  5346616 owner 20.3% share 45.5-54.5% sleeps    166 per_thread     83 kernel 46.8% timeouts 0
# -> 2t now+lock  ns  100.5 pairs  2985690 owner 53.3% share 46.7-53.3% sleeps    270 per_thread    135 kernel 34.8% timeouts 0
# -> 4t mutex     ns   60.8 pairs  4933890 owner 18.7% share 20.5-31.2% sleeps  74249 per_thread  18562 kernel 59.6% timeouts 0
# -> 4t timed     ns   57.1 pairs  5258290 owner 18.2% share 19.4-28.9% sleeps  80767 per_thread  20192 kernel 63.7% timeouts 0
# -> 4t lock_for  ns  135.1 pairs  2220589 owner 49.6% share 20.2-28.1% sleeps  72533 per_thread  18133 kernel 61.9% timeouts 0
# -> 4t until     ns   58.3 pairs  5149792 owner 16.6% share 13.0-31.5% sleeps  79414 per_thread  19854 kernel 62.0% timeouts 0
# -> 4t now+lock  ns  123.7 pairs  2424722 owner 48.5% share 20.7-27.2% sleeps  74565 per_thread  18641 kernel 61.0% timeouts 0
# -> run 7
# -> 2t mutex     ns   50.3 pairs  5969071 owner 22.7% share 48.7-51.3% sleeps    283 per_thread    142 kernel 37.0% timeouts 0
# -> 2t timed     ns   46.5 pairs  6460121 owner 21.8% share 46.6-53.4% sleeps    267 per_thread    134 kernel 43.0% timeouts 0
# -> 2t lock_for  ns  114.2 pairs  2628646 owner 55.8% share 47.4-52.6% sleeps    129 per_thread     64 kernel 39.5% timeouts 0
# -> 2t until     ns   59.5 pairs  5039466 owner 20.5% share 47.4-52.6% sleeps    222 per_thread    111 kernel 47.3% timeouts 0
# -> 2t now+lock  ns   95.6 pairs  3140097 owner 54.4% share 49.1-50.9% sleeps    212 per_thread    106 kernel 42.0% timeouts 0
# -> 4t mutex     ns   58.5 pairs  5127172 owner 18.2% share 23.3-26.5% sleeps  75808 per_thread  18952 kernel 65.1% timeouts 0
# -> 4t timed     ns   59.5 pairs  5042662 owner 17.9% share 19.3-27.9% sleeps  73674 per_thread  18418 kernel 64.3% timeouts 0
# -> 4t lock_for  ns  132.8 pairs  2259981 owner 49.6% share 18.5-28.6% sleeps  66739 per_thread  16685 kernel 61.3% timeouts 0
# -> 4t until     ns   58.0 pairs  5171934 owner 16.3% share 13.1-32.8% sleeps  77912 per_thread  19478 kernel 64.1% timeouts 0
# -> 4t now+lock  ns  118.4 pairs  2534756 owner 48.7% share 18.9-28.6% sleeps  69525 per_thread  17381 kernel 62.3% timeouts 0
for i in 1 2 3 4 5; do echo "run $i"; sudo bash trace_run.sh counts_$i.txt; done | tee runs_count.txt
# -> run 1
# -> 2t mutex     ns   41.2 pairs  7276986 owner  7.5% share 37.9-62.1% sleeps    129 per_thread     64 kernel 60.8% timeouts 0
# -> 2t timed     ns   39.8 pairs  7533149 owner  7.4% share 41.9-58.1% sleeps    156 per_thread     78 kernel 62.0% timeouts 0
# -> 2t lock_for  ns  174.2 pairs  1722970 owner 19.1% share 43.2-56.8% sleeps     51 per_thread     26 kernel 65.5% timeouts 0
# -> 2t until     ns   67.6 pairs  4438400 owner  5.4% share 43.5-56.5% sleeps     70 per_thread     35 kernel 67.2% timeouts 0
# -> 2t now+lock  ns   90.3 pairs  3323817 owner 19.6% share 46.3-53.7% sleeps     60 per_thread     30 kernel 55.9% timeouts 0
# -> 4t mutex     ns   51.3 pairs  5850579 owner 11.7% share 21.2-32.2% sleeps  23810 per_thread   5952 kernel 72.2% timeouts 0
# -> 4t timed     ns   51.3 pairs  5852734 owner 11.3% share 21.2-29.0% sleeps  27247 per_thread   6812 kernel 70.5% timeouts 0
# -> 4t lock_for  ns  129.7 pairs  2313484 owner 38.4% share 23.4-25.8% sleeps  14531 per_thread   3633 kernel 71.4% timeouts 0
# -> 4t until     ns   56.3 pairs  5333237 owner 13.1% share 24.1-26.3% sleeps  16871 per_thread   4218 kernel 72.1% timeouts 0
# -> 4t now+lock  ns  112.6 pairs  2665558 owner 29.7% share 21.7-27.8% sleeps  23688 per_thread   5922 kernel 69.1% timeouts 0
# -> lost events: 0
# -> run 2
# -> 2t mutex     ns   38.6 pairs  7773960 owner  7.4% share 49.7-50.3% sleeps    129 per_thread     64 kernel 62.1% timeouts 0
# -> 2t timed     ns   36.2 pairs  8286373 owner  6.6% share 39.5-60.5% sleeps    134 per_thread     67 kernel 62.5% timeouts 0
# -> 2t lock_for  ns  130.7 pairs  2295256 owner 18.0% share 28.1-71.9% sleeps     62 per_thread     31 kernel 64.5% timeouts 0
# -> 2t until     ns   62.0 pairs  4836617 owner  4.5% share 37.6-62.4% sleeps     61 per_thread     30 kernel 66.8% timeouts 0
# -> 2t now+lock  ns   87.5 pairs  3430024 owner 19.0% share 47.4-52.6% sleeps     52 per_thread     26 kernel 58.0% timeouts 0
# -> 4t mutex     ns   50.3 pairs  5969269 owner 11.4% share 22.9-27.7% sleeps  21129 per_thread   5282 kernel 69.0% timeouts 0
# -> 4t timed     ns   50.2 pairs  5971949 owner 10.9% share 23.1-28.9% sleeps  21258 per_thread   5314 kernel 71.6% timeouts 0
# -> 4t lock_for  ns  135.3 pairs  2217926 owner 35.5% share 21.5-28.4% sleeps  17199 per_thread   4300 kernel 68.7% timeouts 0
# -> 4t until     ns   55.7 pairs  5386797 owner 11.5% share 15.5-32.5% sleeps  22219 per_thread   5555 kernel 71.1% timeouts 0
# -> 4t now+lock  ns  113.6 pairs  2641927 owner 30.7% share 21.0-29.3% sleeps  23986 per_thread   5996 kernel 69.2% timeouts 0
# -> lost events: 0
# -> run 3
# -> 2t mutex     ns   42.1 pairs  7128365 owner  7.2% share 37.0-63.0% sleeps    126 per_thread     63 kernel 56.5% timeouts 0
# -> 2t timed     ns   39.1 pairs  7677421 owner  7.4% share 39.0-61.0% sleeps    123 per_thread     62 kernel 62.7% timeouts 0
# -> 2t lock_for  ns  168.9 pairs  1776315 owner 17.2% share 43.3-56.7% sleeps     60 per_thread     30 kernel 66.9% timeouts 0
# -> 2t until     ns   65.9 pairs  4553222 owner  5.0% share 38.6-61.4% sleeps     75 per_thread     38 kernel 66.5% timeouts 0
# -> 2t now+lock  ns   92.0 pairs  3260381 owner 19.8% share 47.4-52.6% sleeps     81 per_thread     40 kernel 59.8% timeouts 0
# -> 4t mutex     ns   55.5 pairs  5410793 owner 11.6% share 23.4-26.7% sleeps  25120 per_thread   6280 kernel 73.1% timeouts 0
# -> 4t timed     ns   55.4 pairs  5413852 owner 11.6% share 23.6-26.0% sleeps  24896 per_thread   6224 kernel 71.8% timeouts 0
# -> 4t lock_for  ns  141.4 pairs  2122364 owner 35.5% share 22.3-27.8% sleeps  17777 per_thread   4444 kernel 68.7% timeouts 0
# -> 4t until     ns   58.1 pairs  5162797 owner 12.0% share 17.1-29.6% sleeps  20980 per_thread   5245 kernel 68.5% timeouts 0
# -> 4t now+lock  ns  120.4 pairs  2492424 owner 30.3% share 22.0-26.9% sleeps  23026 per_thread   5756 kernel 69.0% timeouts 0
# -> lost events: 0
# -> run 4
# -> 2t mutex     ns   42.8 pairs  7014083 owner  7.2% share 45.1-54.9% sleeps    143 per_thread     72 kernel 57.3% timeouts 0
# -> 2t timed     ns   42.0 pairs  7143371 owner  7.4% share 43.6-56.4% sleeps    119 per_thread     60 kernel 60.3% timeouts 0
# -> 2t lock_for  ns  177.8 pairs  1687423 owner 18.7% share 43.2-56.8% sleeps     68 per_thread     34 kernel 68.0% timeouts 0
# -> 2t until     ns   65.0 pairs  4615157 owner  5.4% share 41.9-58.1% sleeps     81 per_thread     40 kernel 69.0% timeouts 0
# -> 2t now+lock  ns   98.0 pairs  3062723 owner 21.7% share 44.6-55.4% sleeps     80 per_thread     40 kernel 63.1% timeouts 0
# -> 4t mutex     ns   49.4 pairs  6074512 owner 11.4% share 20.4-30.8% sleeps  22790 per_thread   5698 kernel 71.9% timeouts 0
# -> 4t timed     ns   46.9 pairs  6400009 owner 11.2% share 21.8-31.2% sleeps  21510 per_thread   5378 kernel 70.9% timeouts 0
# -> 4t lock_for  ns  131.5 pairs  2282178 owner 37.3% share 24.1-25.7% sleeps  14114 per_thread   3528 kernel 70.8% timeouts 0
# -> 4t until     ns   56.8 pairs  5280575 owner 12.7% share 22.7-28.1% sleeps  16939 per_thread   4235 kernel 72.4% timeouts 0
# -> 4t now+lock  ns  121.8 pairs  2464327 owner 31.2% share 22.7-26.1% sleeps  21970 per_thread   5492 kernel 68.6% timeouts 0
# -> lost events: 0
# -> run 5
# -> 2t mutex     ns   44.1 pairs  6803502 owner  7.0% share 47.0-53.0% sleeps    139 per_thread     70 kernel 62.9% timeouts 0
# -> 2t timed     ns   43.2 pairs  6943752 owner  7.9% share 27.6-72.4% sleeps    113 per_thread     56 kernel 60.8% timeouts 0
# -> 2t lock_for  ns  149.9 pairs  2001737 owner 17.4% share 48.0-52.0% sleeps     57 per_thread     28 kernel 62.4% timeouts 0
# -> 2t until     ns   63.5 pairs  4726842 owner  5.2% share 47.2-52.8% sleeps     84 per_thread     42 kernel 65.8% timeouts 0
# -> 2t now+lock  ns   94.1 pairs  3189563 owner 20.4% share 46.6-53.4% sleeps     85 per_thread     42 kernel 55.5% timeouts 0
# -> 4t mutex     ns   53.2 pairs  5637453 owner 11.5% share 20.1-28.6% sleeps  24974 per_thread   6244 kernel 68.2% timeouts 0
# -> 4t timed     ns   53.8 pairs  5575494 owner 11.3% share 18.4-29.8% sleeps  24418 per_thread   6104 kernel 72.1% timeouts 0
# -> 4t lock_for  ns  145.5 pairs  2062768 owner 35.0% share 17.8-29.1% sleeps  20486 per_thread   5122 kernel 70.9% timeouts 0
# -> 4t until     ns   59.1 pairs  5075275 owner 11.9% share 19.3-30.1% sleeps  20192 per_thread   5048 kernel 70.4% timeouts 0
# -> 4t now+lock  ns  115.5 pairs  2597390 owner 29.9% share 22.8-26.5% sleeps  21775 per_thread   5444 kernel 69.2% timeouts 0
# -> lost events: 0
/tmp/eagain_cost | tee eagain.txt
# -> round 1 wait           ns  188.1 eagain 1000000
# -> round 1 bitset         ns  188.6 eagain 1000000
# -> round 1 bitset+timer   ns  223.3 eagain 1000000
# -> round 2 wait           ns  173.1 eagain 1000000
# -> round 2 bitset         ns  173.7 eagain 1000000
# -> round 2 bitset+timer   ns  217.0 eagain 1000000
# -> round 3 wait           ns  167.0 eagain 1000000
# -> round 3 bitset         ns  166.8 eagain 1000000
# -> round 3 bitset+timer   ns  207.5 eagain 1000000
# -> round 4 wait           ns  165.5 eagain 1000000
# -> round 4 bitset         ns  166.0 eagain 1000000
# -> round 4 bitset+timer   ns  219.7 eagain 1000000
# -> round 5 wait           ns  180.1 eagain 1000000
# -> round 5 bitset         ns  166.7 eagain 1000000
# -> round 5 bitset+timer   ns  208.1 eagain 1000000
# -> round 6 wait           ns  167.9 eagain 1000000
# -> round 6 bitset         ns  166.4 eagain 1000000
# -> round 6 bitset+timer   ns  208.3 eagain 1000000
# -> round 7 wait           ns  164.9 eagain 1000000
# -> round 7 bitset         ns  167.1 eagain 1000000
# -> round 7 bitset+timer   ns  208.2 eagain 1000000
cut -d" " -f1-3 /proc/loadavg
# -> 1.21 0.42 0.19
python3 sum_vm.py runs_vm.txt
# -> 2 threads, 7 runs: median [min, max]
# ->   variant   ns per pair          owner changes %    sleeps per thread     kernel %           timeouts
# ->   mutex     47.4 [45.4, 52.4]    21.6 [21.0, 23.0]  206 [133, 251]        40.8 [36.5, 43.3]  0
# ->   timed     47.3 [45.8, 49.9]    21.8 [21.1, 22.1]  202 [134, 233]        42.0 [37.6, 43.8]  0
# ->   lock_for  105.3 [74.3, 114.2]  55.1 [52.8, 75.4]  65 [54, 82]           43.7 [31.3, 47.8]  0
# ->   until     56.0 [52.0, 59.5]    20.6 [20.2, 21.3]  89 [80, 111]          46.7 [42.5, 49.8]  0
# ->   now+lock  94.4 [78.2, 100.5]   53.9 [53.2, 64.8]  106 [102, 135]        39.6 [29.1, 42.0]  0
# ->   until - timed    ns per pair       7.5 [6.1, 13.0]          distinguishable yes
# ->   until - timed    sleeps per thread -102.0 [-152.5, -22.5]   distinguishable yes
# ->   until - timed    kernel % points   4.3 [1.6, 12.2]          distinguishable yes
# ->   until - timed    owner % points    -1.1 [-1.8, -0.2]        distinguishable yes
# ->   lock_for - timed ns per pair       55.4 [28.5, 67.7]        distinguishable yes
# ->   lock_for - timed sleeps per thread -133.5 [-168.0, -69.0]   distinguishable yes
# ->   lock_for - timed kernel % points   -0.1 [-6.3, 9.7]         distinguishable no
# ->   lock_for - timed owner % points    33.4 [30.7, 53.9]        distinguishable yes
# -> 4 threads, 7 runs: median [min, max]
# ->   variant   ns per pair          owner changes %    sleeps per thread     kernel %           timeouts
# ->   mutex     57.3 [56.4, 60.8]    18.2 [17.5, 18.7]  18952 [18324, 20248]  62.5 [59.6, 65.1]  0
# ->   timed     58.5 [56.9, 60.0]    18.2 [17.9, 19.1]  19722 [18418, 20351]  64.3 [60.9, 65.4]  0
# ->   lock_for  132.8 [126.7, 135.7] 50.0 [48.7, 51.4]  17677 [16685, 18542]  61.9 [60.5, 64.1]  0
# ->   until     58.3 [57.3, 60.8]    16.8 [16.3, 17.4]  19600 [18616, 20617]  63.9 [62.0, 65.0]  0
# ->   now+lock  119.5 [118.4, 123.8] 48.5 [47.2, 49.7]  18641 [17381, 19789]  60.9 [57.0, 62.3]  0
# ->   until - timed    ns per pair       0.4 [-1.5, 2.3]          distinguishable no
# ->   until - timed    sleeps per thread 79.8 [-710.2, 1059.5]    distinguishable no
# ->   until - timed    kernel % points   -0.2 [-1.7, 3.0]         distinguishable no
# ->   until - timed    owner % points    -1.5 [-2.1, -0.8]        distinguishable yes
# ->   lock_for - timed ns per pair       75.3 [68.6, 78.0]        distinguishable yes
# ->   lock_for - timed sleeps per thread -1809.2 [-2168.5, -1465.0] distinguishable yes
# ->   lock_for - timed kernel % points   -1.5 [-4.9, 1.9]         distinguishable no
# ->   lock_for - timed owner % points    31.9 [30.6, 32.8]        distinguishable yes
python3 sum_vm.py runs_count.txt
# -> 2 threads, 5 runs: median [min, max]
# ->   variant   ns per pair          owner changes %    sleeps per thread     kernel %           timeouts
# ->   mutex     42.1 [38.6, 44.1]    7.2 [7.0, 7.5]     64 [63, 72]           60.8 [56.5, 62.9]  0
# ->   timed     39.8 [36.2, 43.2]    7.4 [6.6, 7.9]     62 [56, 78]           62.0 [60.3, 62.7]  0
# ->   lock_for  168.9 [130.7, 177.8] 18.0 [17.2, 19.1]  30 [26, 34]           65.5 [62.4, 68.0]  0
# ->   until     65.0 [62.0, 67.6]    5.2 [4.5, 5.4]     38 [30, 42]           66.8 [65.8, 69.0]  0
# ->   now+lock  92.0 [87.5, 98.0]    19.8 [19.0, 21.7]  40 [26, 42]           58.0 [55.5, 63.1]  0
# ->   until - timed    ns per pair       25.8 [20.3, 27.8]        distinguishable yes
# ->   until - timed    sleeps per thread -24.0 [-43.0, -14.5]     distinguishable yes
# ->   until - timed    kernel % points   5.0 [3.8, 8.7]           distinguishable yes
# ->   until - timed    owner % points    -2.1 [-2.7, -2.0]        distinguishable yes
# ->   lock_for - timed ns per pair       129.8 [94.5, 135.8]      distinguishable yes
# ->   lock_for - timed sleeps per thread -31.5 [-52.5, -25.5]     distinguishable yes
# ->   lock_for - timed kernel % points   3.5 [1.6, 7.7]           distinguishable yes
# ->   lock_for - timed owner % points    11.3 [9.5, 11.7]         distinguishable yes
# -> 4 threads, 5 runs: median [min, max]
# ->   variant   ns per pair          owner changes %    sleeps per thread     kernel %           timeouts
# ->   mutex     51.3 [49.4, 55.5]    11.5 [11.4, 11.7]  5952 [5282, 6280]     71.9 [68.2, 73.1]  0
# ->   timed     51.3 [46.9, 55.4]    11.3 [10.9, 11.6]  6104 [5314, 6812]     71.6 [70.5, 72.1]  0
# ->   lock_for  135.3 [129.7, 145.5] 35.5 [35.0, 38.4]  4300 [3528, 5122]     70.8 [68.7, 71.4]  0
# ->   until     56.8 [55.7, 59.1]    12.0 [11.5, 13.1]  5048 [4218, 5555]     71.1 [68.5, 72.4]  0
# ->   now+lock  115.5 [112.6, 121.8] 30.3 [29.7, 31.2]  5756 [5444, 5996]     69.1 [68.6, 69.2]  0
# ->   until - timed    ns per pair       5.3 [2.7, 9.9]           distinguishable yes
# ->   until - timed    sleeps per thread -1056.5 [-2594.0, 240.2] distinguishable no
# ->   until - timed    kernel % points   -0.5 [-3.3, 1.6]         distinguishable no
# ->   until - timed    owner % points    0.6 [0.4, 1.8]           distinguishable yes
# ->   lock_for - timed ns per pair       85.1 [78.4, 91.7]        distinguishable yes
# ->   lock_for - timed sleeps per thread -1779.8 [-3179.0, -983.0] distinguishable yes
# ->   lock_for - timed kernel % points   -1.2 [-3.1, 0.9]         distinguishable no
# ->   lock_for - timed owner % points    24.6 [23.7, 27.1]        distinguishable yes
python3 count_sum.py runs_vm.txt runs_count.txt eagain.txt counts_1.txt counts_2.txt counts_3.txt counts_4.txt counts_5.txt
# -> histogram entries dropped: 0
# -> 2 threads, 5 counting runs: median [min, max]
# ->   2t-mutex
# ->     per thread: WAIT_PRIVATE calls 93612 [90598, 95960] -> 0 69 [64, 74], EAGAIN 93548 [90524, 95888], ETIMEDOUT 0 [0, 0], other 0 [0, 0]
# ->     per thread: WAKE_PRIVATE calls 178408 [175640, 187520] -> woke 0 178343 [175566, 187454], woke 1 69 [64, 74], other 0 [0, 0]; other wait ops 0.0 [0.0, 0.0]
# ->     per thread: queued waits 69 [64, 74], schedule() from futex_wait_queue 69 [64, 74], sleeps (S) 64 [63, 72], queued but not slept 2 [2, 4], of which without schedule() 0 [0, 0]
# ->     per thread: hrtimer init 0 [0, 0], start 0 [0, 0], cancel 0 [0, 0], expire 0 [0, 0]
# ->     per pair: wait calls 0.0258 [0.0234, 0.0282], wake calls 0.0501 [0.0475, 0.0523], futex calls 0.0763 [0.0709, 0.0805], EAGAIN share of waits 0.9992 [0.9992, 0.9993], wakes that woke nobody 0.0501 [0.0474, 0.0523]
# ->     per pair: hrtimer init 0 [0, 0], start 0 [0, 0], cancel 0 [0, 0], expire 0 [0, 0], queued waits not slept 6.87e-07 [4.21e-07, 1.16e-06], of which without schedule() 0 [0, 0]
# ->   2t-timed
# ->     per thread: WAIT_PRIVATE calls 94430 [92406, 100513] -> 0 64 [60, 82], EAGAIN 94366 [92325, 100453], ETIMEDOUT 0 [0, 0], other 0 [0, 0]
# ->     per thread: WAKE_PRIVATE calls 187566 [184388, 193292] -> woke 0 187484 [184328, 193232], woke 1 64 [60, 82], other 0 [0, 0]; other wait ops 0.0 [0.0, 0.0]
# ->     per thread: queued waits 64 [60, 82], schedule() from futex_wait_queue 64 [60, 82], sleeps (S) 62 [56, 78], queued but not slept 2 [1, 4], of which without schedule() 0 [0, 0]
# ->     per thread: hrtimer init 0 [0, 0], start 0 [0, 0], cancel 0 [0, 0], expire 0 [0, 0]
# ->     per pair: wait calls 0.0246 [0.024, 0.029], wake calls 0.0498 [0.0463, 0.0557], futex calls 0.0743 [0.0703, 0.0846], EAGAIN share of waits 0.9993 [0.9991, 0.9994], wakes that woke nobody 0.0498 [0.0463, 0.0557]
# ->     per pair: hrtimer init 0 [0, 0], start 0 [0, 0], cancel 0 [0, 0], expire 0 [0, 0], queued waits not slept 6.51e-07 [2.41e-07, 1.01e-06], of which without schedule() 0 [0, 1.3e-07]
# ->   2t-lock_for
# ->     per thread: WAIT_BITSET_PRIVATE calls 134083 [128511, 145136] -> 0 32 [28, 34], EAGAIN 134054 [128478, 145102], ETIMEDOUT 0 [0, 0], other 0 [0, 0]
# ->     per thread: WAKE_PRIVATE calls 163297 [160248, 168359] -> woke 0 163262 [160220, 168326], woke 1 33 [28, 34], other 0 [0, 0]; other wait ops 0.5 [0.0, 1.0]
# ->     per thread: queued waits 33 [28, 34], schedule() from futex_wait_queue 32 [28, 34], sleeps (S) 30 [26, 34], queued but not slept 2 [0, 4], of which without schedule() 0 [0, 1]
# ->     per thread: hrtimer init 134083 [128511, 145136], start 32 [28, 34], cancel 32 [28, 34], expire 0 [0, 0]
# ->     per pair: wait calls 0.152 [0.112, 0.165], wake calls 0.183 [0.147, 0.194], futex calls 0.338 [0.259, 0.359], EAGAIN share of waits 0.9998 [0.9997, 0.9998], wakes that woke nobody 0.183 [0.147, 0.194]
# ->     per pair: hrtimer init 0.152 [0.112, 0.165], start 3.31e-05 [2.83e-05, 4.09e-05], cancel 3.31e-05 [2.83e-05, 4.09e-05], expire 0 [0, 0], queued waits not slept 1.31e-06 [5.93e-07, 3.94e-06], of which without schedule() 0 [0, 1.13e-06]
# ->   2t-until
# ->     per thread: WAIT_BITSET_PRIVATE calls 131568 [121636, 139265] -> 0 42 [33, 44], EAGAIN 131528 [121592, 139232], ETIMEDOUT 0 [0, 0], other 0 [0, 0]
# ->     per thread: WAKE_PRIVATE calls 166138 [159818, 171624] -> woke 0 166104 [159774, 171582], woke 1 42 [34, 44], other 0 [0, 0]; other wait ops 0.5 [0.5, 0.5]
# ->     per thread: queued waits 42 [34, 44], schedule() from futex_wait_queue 42 [32, 44], sleeps (S) 38 [31, 42], queued but not slept 2 [2, 5], of which without schedule() 0 [0, 1]
# ->     per thread: hrtimer init 131568 [121636, 139265], start 42 [33, 44], cancel 42 [33, 44], expire 0 [0, 0]
# ->     per pair: wait calls 0.0576 [0.0515, 0.0593], wake calls 0.0714 [0.0676, 0.0751], futex calls 0.128 [0.119, 0.134], EAGAIN share of waits 0.9997 [0.9996, 0.9998], wakes that woke nobody 0.0714 [0.0676, 0.075]
# ->     per pair: hrtimer init 0.0576 [0.0515, 0.0593], start 1.82e-05 [1.36e-05, 1.87e-05], cancel 1.82e-05 [1.36e-05, 1.87e-05], expire 0 [0, 0], queued waits not slept 1.03e-06 [6.5e-07, 2.2e-06], of which without schedule() 2.2e-07 [0, 4.51e-07]
# ->   2t-now+lock
# ->     per thread: WAIT_PRIVATE calls 87424 [84600, 96590] -> 0 42 [28, 47], EAGAIN 87392 [84553, 96562], ETIMEDOUT 0 [0, 0], other 0 [0, 0]
# ->     per thread: WAKE_PRIVATE calls 181514 [178998, 190912] -> woke 0 181482 [178955, 190884], woke 1 42 [28, 47], other 0 [0, 0]; other wait ops 0.0 [0.0, 0.0]
# ->     per thread: queued waits 42 [28, 47], schedule() from futex_wait_queue 42 [28, 47], sleeps (S) 40 [26, 42], queued but not slept 2 [2, 4], of which without schedule() 0 [0, 0]
# ->     per thread: hrtimer init 0 [0, 0], start 0 [0, 0], cancel 0 [0, 0], expire 0 [0, 0]
# ->     per pair: wait calls 0.0535 [0.0526, 0.0579], wake calls 0.111 [0.109, 0.12], futex calls 0.165 [0.162, 0.178], EAGAIN share of waits 0.9995 [0.9994, 0.9997], wakes that woke nobody 0.111 [0.109, 0.12]
# ->     per pair: hrtimer init 0 [0, 0], start 0 [0, 0], cancel 0 [0, 0], expire 0 [0, 0], queued waits not slept 1.23e-06 [1.17e-06, 2.82e-06], of which without schedule() 0 [0, 0]
# ->   until / timed per pair, paired by run: wait calls 2.30 [1.78, 2.42], futex calls 1.76 [1.41, 1.81]
# ->   lock_for / timed per pair, paired by run: wait calls 6.19 [4.63, 6.64], futex calls 4.55 [3.55, 4.76]
# -> 4 threads, 5 counting runs: median [min, max]
# ->   4t-mutex
# ->     per thread: WAIT_PRIVATE calls 94402 [92908, 99695] -> 0 8144 [7609, 9172], EAGAIN 86696 [83736, 91550], ETIMEDOUT 0 [0, 0], other 0 [0, 0]
# ->     per thread: WAKE_PRIVATE calls 129286 [122487, 132807] -> woke 0 121676 [113315, 124663], woke 1 8144 [7609, 9172], other 0 [0, 0]; other wait ops 0.0 [0.0, 0.0]
# ->     per thread: queued waits 8144 [7609, 9172], schedule() from futex_wait_queue 8144 [7609, 9172], sleeps (S) 5953 [5282, 6280], queued but not slept 2336 [2192, 2892], of which without schedule() 0 [0, 0]
# ->     per thread: hrtimer init 0 [0, 0], start 0 [0, 0], cancel 0 [0, 0], expire 0 [0, 0]
# ->     per pair: wait calls 0.067 [0.0632, 0.0687], wake calls 0.0892 [0.0866, 0.0908], futex calls 0.156 [0.15, 0.159], EAGAIN share of waits 0.9172 [0.9013, 0.9193], wakes that woke nobody 0.0831 [0.0815, 0.0852]
# ->     per pair: hrtimer init 0 [0, 0], start 0 [0, 0], cancel 0 [0, 0], expire 0 [0, 0], queued waits not slept 0.00156 [0.0015, 0.00214], of which without schedule() 3.29e-07 [0, 3.55e-07]
# ->   4t-timed
# ->     per thread: WAIT_PRIVATE calls 93424 [90769, 101299] -> 0 8630 [7420, 10690], EAGAIN 85914 [82089, 92110], ETIMEDOUT 0 [0, 0], other 0 [0, 0]
# ->     per thread: WAKE_PRIVATE calls 124212 [119276, 136633] -> woke 0 116703 [110595, 129213], woke 1 8630 [7420, 10690], other 0 [0, 0]; other wait ops 0.0 [0.0, 0.0]
# ->     per thread: queued waits 8630 [7420, 10690], schedule() from futex_wait_queue 8630 [7420, 10690], sleeps (S) 6104 [5314, 6812], queued but not slept 2456 [2042, 3878], of which without schedule() 0 [0, 1]
# ->     per thread: hrtimer init 0 [0, 0], start 0 [0, 0], cancel 0 [0, 0], expire 0 [0, 0]
# ->     per pair: wait calls 0.0663 [0.0622, 0.0692], wake calls 0.0877 [0.0832, 0.0888], futex calls 0.154 [0.146, 0.158], EAGAIN share of waits 0.9067 [0.8945, 0.9255], wakes that woke nobody 0.0815 [0.0782, 0.0817]
# ->     per pair: hrtimer init 0 [0, 0], start 0 [0, 0], cancel 0 [0, 0], expire 0 [0, 0], queued waits not slept 0.00181 [0.00128, 0.00265], of which without schedule() 1.67e-07 [0, 5.54e-07]
# ->   4t-lock_for
# ->     per thread: WAIT_BITSET_PRIVATE calls 102041 [90907, 111711] -> 0 5752 [4462, 6957], EAGAIN 96289 [83950, 107248], ETIMEDOUT 0 [0, 0], other 0 [0, 0]
# ->     per thread: WAKE_PRIVATE calls 126780 [123290, 141766] -> woke 0 121028 [116333, 136905], woke 1 5752 [4462, 6958], other 0 [0, 0]; other wait ops 0.8 [0.0, 1.0]
# ->     per thread: queued waits 5752 [4462, 6958], schedule() from futex_wait_queue 5065 [4054, 6072], sleeps (S) 4300 [3528, 5122], queued but not slept 1452 [934, 1836], of which without schedule() 636 [408, 886]
# ->     per thread: hrtimer init 102041 [90907, 111711], start 5752 [4462, 6957], cancel 5752 [4462, 6957], expire 0 [0, 0]
# ->     per pair: wait calls 0.184 [0.176, 0.196], wake calls 0.239 [0.229, 0.245], futex calls 0.415 [0.413, 0.436], EAGAIN share of waits 0.9436 [0.9235, 0.9601], wakes that woke nobody 0.227 [0.218, 0.237]
# ->     per pair: hrtimer init 0.184 [0.176, 0.196], start 0.0104 [0.00782, 0.0135], cancel 0.0104 [0.00782, 0.0135], expire 0 [0, 0], queued waits not slept 0.00262 [0.00164, 0.00356], of which without schedule() 0.0012 [0.000716, 0.00172]
# ->   4t-until
# ->     per thread: WAIT_BITSET_PRIVATE calls 98858 [94292, 109436] -> 0 6816 [5390, 7322], EAGAIN 91537 [87476, 103959], ETIMEDOUT 0 [0, 0], other 0 [0, 0]
# ->     per thread: WAKE_PRIVATE calls 126564 [122908, 138242] -> woke 0 119242 [116092, 132765], woke 1 6816 [5390, 7322], other 0 [0, 0]; other wait ops 0.8 [0.2, 0.8]
# ->     per thread: queued waits 6816 [5390, 7322], schedule() from futex_wait_queue 6036 [4858, 6398], sleeps (S) 5048 [4218, 5555], queued but not slept 1664 [1155, 1768], of which without schedule() 780 [531, 924]
# ->     per thread: hrtimer init 98858 [94292, 109436], start 6816 [5390, 7322], cancel 6816 [5390, 7322], expire 0 [0, 0]
# ->     per pair: wait calls 0.0743 [0.0732, 0.0821], wake calls 0.0969 [0.094, 0.104], futex calls 0.171 [0.167, 0.186], EAGAIN share of waits 0.9277 [0.9259, 0.9500], wakes that woke nobody 0.0915 [0.0885, 0.0996]
# ->     per pair: hrtimer init 0.0743 [0.0732, 0.0821], start 0.00535 [0.00408, 0.00544], cancel 0.00535 [0.00408, 0.00544], expire 0 [0, 0], queued waits not slept 0.00129 [0.000875, 0.00139], of which without schedule() 0.000608 [0.000402, 0.000686]
# ->   4t-now+lock
# ->     per thread: WAIT_PRIVATE calls 92822 [89522, 95357] -> 0 8677 [8159, 9141], EAGAIN 84144 [81362, 86216], ETIMEDOUT 0 [0, 0], other 0 [0, 0]
# ->     per thread: WAKE_PRIVATE calls 124779 [121212, 126604] -> woke 0 116100 [112766, 117462], woke 1 8677 [8159, 9141], other 0 [0, 0]; other wait ops 0.0 [0.0, 0.0]
# ->     per thread: queued waits 8677 [8159, 9141], schedule() from futex_wait_queue 8677 [8159, 9140], sleeps (S) 5757 [5444, 5997], queued but not slept 2689 [2666, 3561], of which without schedule() 0 [0, 1]
# ->     per thread: hrtimer init 0 [0, 0], start 0 [0, 0], cancel 0 [0, 0], expire 0 [0, 0]
# ->     per pair: wait calls 0.145 [0.141, 0.146], wake calls 0.192 [0.189, 0.202], futex calls 0.338 [0.33, 0.347], EAGAIN share of waits 0.9063 [0.9041, 0.9089], wakes that woke nobody 0.178 [0.176, 0.188]
# ->     per pair: hrtimer init 0 [0, 0], start 0 [0, 0], cancel 0 [0, 0], expire 0 [0, 0], queued waits not slept 0.00433 [0.00406, 0.00548], of which without schedule() 4.06e-07 [0, 1.13e-06]
# ->   until / timed per pair, paired by run: wait calls 1.17 [1.09, 1.31], futex calls 1.15 [1.09, 1.23]
# ->   lock_for / timed per pair, paired by run: wait calls 2.73 [2.65, 3.15], futex calls 2.75 [2.68, 2.95]
# -> EAGAIN call 166.8 ns, deadline adds 41.4 ns (medians from eagain.txt)
# -> 2 threads, until - timed:
# ->   untraced: 7.5 [6.1, 13.0] ns per pair, extra time per run 41.7 [32.7, 65.5] ms (difference x until pairs, by run)
# ->   traced: armed timers per run 84 [66, 88], of them in waits that did not sleep 5 [3, 10]
# ->   time each armed timer would need to cost to explain the extra time: 496.5 us (8340.7 us per not-slept wait)
# ->   per pair: timer setup 0.0576 timed wait calls x 41.4 ns = 2.4 ns; extra futex calls 0.0551 x 166.8 ns = 9.2 ns; sum 11.6 ns vs untraced difference 7.5 ns
# -> 4 threads, until - timed:
# ->   untraced: 0.4 [-1.5, 2.3] ns per pair, extra time per run 2.1 [-7.8, 11.3] ms (difference x until pairs, by run)
# ->   traced: armed timers per run 27264 [21558, 29286], of them in waits that did not sleep 6656 [4619, 7072]
# ->   time each armed timer would need to cost to explain the extra time: 0.1 us (0.3 us per not-slept wait)
# ->   per pair: timer setup 0.0743 timed wait calls x 41.4 ns = 3.1 ns; extra futex calls 0.0216 x 166.8 ns = 3.6 ns; sum 6.7 ns vs untraced difference 0.4 ns
python3 eagain_sum.py eagain.txt
# -> wait                 ns per call 167.9 [164.9, 188.1]
# -> bitset               ns per call 166.8 [166.0, 188.6]
# -> bitset+timer         ns per call 208.3 [207.5, 223.3]
# -> bitset - wait        ns per call 0.5 [-13.4, 2.2]
# -> bitset+timer - bitset ns per call 41.4 [34.7, 53.7]
```

</details>

Median (min-max) của 7 lần chạy không trace với 2 thread:

<div align="center">

| Số đo | `timed` | `until` | Hiệu `until - timed` |
|:---|---:|---:|---:|
| ns mỗi cặp | 47.3 (45.8-49.9) | 56.0 (52.0-59.5) | 7.5 (6.1-13.0) |
| Lần ngủ mỗi thread | 202 (134-233) | 89 (80-111) | -102.0 (từ -152.5 đến -22.5) |
| Phần kernel | 42.0% (37.6-43.8) | 46.7% (42.5-49.8) | 4.3 điểm (1.6-12.2) |
| Đổi chủ | 21.8% (21.1-22.1) | 20.6% (20.2-21.3) | -1.1 điểm (từ -1.8 đến -0.2) |

</div>

Trong máy ảo:

- **Máy ảo cho cùng chiều với máy thật.** Với 2 thread, `until` chậm hơn `timed`, ngủ ít hơn, có phần kernel cao hơn và đổi chủ ít hơn. Cả bốn hiệu nằm về cùng một phía của 0 trong cả 7 lần chạy. Với 4 thread, `until - timed` là 0.4 ns (từ -1.5 đến 2.3), không phân biệt được, như trên máy thật. `lock_for - timed` là 55.4 ns (28.5-67.7) với 2 thread và 75.3 ns (68.6-78.0) với 4 thread, cũng cùng chiều với máy thật.
- **Trace làm đổi nhịp tranh chấp.** Dưới trace, mỗi lời gọi futex còn cập nhật histogram và phát thêm một sự kiện. Với 2 thread, tỉ lệ đổi chủ giảm còn 7.4% với `timed` và 5.2% với `until`, so với 21.8% và 20.6% khi không trace. Hiệu `until - timed` tăng lên 25.8 ns (20.3-27.8). Với 4 thread, trace còn tạo ra một hiệu mà lần chạy không trace không có, 5.3 ns (2.7-9.9). Vì vậy các số đếm dưới đây cho biết kernel làm những việc gì, nhưng số lần của từng việc là của lần chạy dưới trace.
- **Gần như mọi lời gọi futex trả về ngay.** Các số đếm ở đây là median của 5 lần chạy dưới trace. Với 2 thread, mỗi thread `timed` gọi chờ 94430 lần, và 94366 lần trả `EAGAIN`. Kernel trả mã này khi futex word đã khác giá trị mong đợi 2 lúc nó đọc word, trước khi thread vào hàng chờ ([`waitwake.c`, dòng 639-641](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L639-L641)). Code kernel viết `EWOULDBLOCK`, cùng giá trị với `EAGAIN` ([`errno.h`, dòng 22](https://github.com/torvalds/linux/blob/v6.8/include/uapi/asm-generic/errno.h#L22)). Thread đó cũng gọi đánh thức 187566 lần, và chỉ 64 lần có thread được đánh thức. Trước mỗi lần chờ, thread chờ đã đổi word thành 2, hay thấy word đã bằng 2. Khi phép đổi đó lấy được mutex, word vẫn là 2 (bước 2 ở mục 3.2). Vì vậy lần unlock kế tiếp thấy 2 và gọi `FUTEX_WAKE` ([`lowlevellock.h`, dòng 150-156](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h#L150-L156)), kể cả khi không ai nằm trong hàng chờ. Máy ảo chạy glibc 2.39, có đoạn này ở cùng số dòng, chỉ khác tên macro của phép đổi. `until` cũng vậy. 131528 trong 131568 lần chờ của nó trả `EAGAIN`, và chỉ 42 trong 166138 lần đánh thức có thread được đánh thức.
- **Timer được dựng ở mọi lời gọi, nhưng chỉ được bật khi thread vào hàng chờ.** Với 2 thread, mỗi thread `until` có 131568 lần `hrtimer_init`, bằng số lời gọi chờ, kể cả 131528 lời gọi trả `EAGAIN`. `futex_wait` dựng timer trước khi đọc futex word, và gọi `hrtimer_cancel` sau mọi lời gọi có hạn chót ([`waitwake.c`, dòng 694-703](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L694-L703)). `hrtimer_start` chỉ có 42 lần, bằng số lần chờ trả 0, tức số lần thread đã vào hàng chờ. Sự kiện `hrtimer_cancel` chỉ phát khi timer đang nằm trong hàng timer ([`hrtimer.c`, dòng 1332-1333](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L1332-L1333), [dòng 1144-1155](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L1144-L1155), [dòng 481-485](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L481-L485)). Nó cũng có 42 lần, nên mọi timer đã bật đều bị hủy. `hrtimer_expire_entry` là 0, tức không timer nào hết hạn.
- **Timer bật mà không ngủ quá hiếm để gây ra hiệu.** Lần chờ có hạn chót bật timer ngay sau khi vào hàng chờ, và hủy nó khi trả về ([`waitwake.c`, dòng 353-357](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L353-L357), [dòng 703](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L703)). Việc này xảy ra cả khi bên đánh thức tới trước `schedule()` và thread không ngủ ([dòng 363-371](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L363-L371)). Với 2 thread, mỗi thread `until` chỉ có 2 (2-5) lần vào hàng chờ mà không ngủ. Script tổng hợp đổi hiệu 7.5 ns mỗi cặp ra thời gian, bằng cách nhân với số cặp của `until` trong cùng lần chạy. Kết quả là 41.7 ms (32.7-65.5) trong mỗi lần chạy 300 ms. Mỗi lần chạy dưới trace chỉ bật 84 (66-88) timer, và 5 (3-10) trong số đó ở lần chờ không ngủ. Để tạo ra 41.7 ms, mỗi timer được bật phải tốn 496.5 µs, trong khi cả một lời gọi futex có hạn chót chỉ tốn 208.3 ns. Lần chạy không trace ngủ nhiều hơn (89 so với 38 lần mỗi thread), nhưng chênh lệch đó quá nhỏ để thu hẹp khoảng cách này.
- **Với 4 thread, timer bật mà không ngủ không còn hiếm.** Mỗi thread `until` bật 6816 (5390-7322) timer trong mỗi lần chạy dưới trace, và 1664 (1155-1768) lần trong đó thread không ngủ. Dù vậy, hiệu `until - timed` khi không trace vẫn không phân biệt được. Trong 1664 lần đó, 780 (531-924) lần bỏ qua hẳn `schedule()`, vì bên đánh thức đã gỡ thread khỏi hàng chờ. Với lần chờ không hạn chót, số lần bỏ qua là 0 hay 1 mỗi thread. Lab không đo vì sao có chênh lệch này.
- **Lời gọi `EAGAIN` nhiều hơn và đắt hơn là ứng viên.** Mỗi cặp của `until` có 0.0576 lời gọi chờ, so với 0.0246 của `timed`. Tính cả lời gọi đánh thức, `until` có 0.128 lời gọi futex mỗi cặp, so với 0.0743. Script tổng hợp tính tỉ lệ và hiệu theo từng lần chạy rồi lấy median. Theo cách đó, `until` gọi chờ gấp 2.30 (1.78-2.42) lần và gọi futex gấp 1.76 (1.41-1.81) lần `timed`, với 0.0551 lời gọi futex thêm mỗi cặp. Theo chương trình đo giá, một lời gọi `FUTEX_WAIT_BITSET` trả `EAGAIN` tốn 166.8 ns (166.0-188.6) khi không có hạn chót. Hạn chót thêm 41.4 ns (34.7-53.7) vào lời gọi đó, dù timer không được bật. Lab không đo riêng từng phần của 41.4 ns. Script tổng hợp cộng hai phần cho mỗi cặp. Phần dựng timer ở mọi lời gọi chờ là 0.0576 x 41.4 = 2.4 ns. Phần lời gọi futex thêm của `until` là 0.0551 x 166.8 = 9.2 ns. Tổng 2.4 + 9.2 = 11.6 ns cùng bậc với hiệu 7.5 ns đo được.
- **Hai phần này chưa giải thích được hiệu.** Số lời gọi đến từ lần chạy dưới trace, với tỉ lệ đổi chủ khác hẳn lần chạy không trace. Giá một lời gọi đánh thức không được đo, nên phép tính dùng giá lời gọi chờ cho mọi lời gọi thêm. Với 4 thread, cùng phép tính cho 3.1 + 3.6 = 6.7 ns, trong khi hiệu đo được là 0.4 ns (từ -1.5 đến 2.3). Lab cũng không giải thích được vì sao `until` gọi chờ nhiều gấp 2.30 lần `timed` với 2 thread.

Tóm lại, khi không tranh chấp, `try_lock_for` đắt hơn `lock()` khoảng 14 ns (25.2 - 11.2), trong đó khoảng 12 ns là lần đọc đồng hồ. Khi có tranh chấp, lần đọc đó còn làm mutex đổi chủ thường hơn, và mỗi cặp đắt thêm 35.9 ns (16.8-41.7) với 2 thread, 47.6 ns (46.5-51.7) với 4 thread. Với hạn chót tính sẵn, biến thể `until` có giá như `lock()` khi có 4 thread. Với 2 thread, nó chậm hơn 6.8 ns (4.5-8.4) trên máy thật. Lab đếm trong máy ảo loại trừ việc bật timer mà không ngủ, còn nguyên nhân chưa được xác lập.

> Trong vòng lặp nóng có tranh chấp, đọc đồng hồ một lần ngoài vòng lặp rồi gọi `try_lock_until` với hạn chót đó. `try_lock_for` đọc đồng hồ ở mỗi lần gọi, và lần đọc đó làm mutex đổi chủ thường hơn.

## 8. Đối chiếu trên Windows

Mục này dựa trên tài liệu của Microsoft và source của MSVC STL, không chạy lab.

Trong ba loại khóa của Windows ở mục 9 của [mutex.md](../../mutex.md), chỉ mutex object chờ được có hạn. `CRITICAL_SECTION` chỉ có `EnterCriticalSection`, chờ không hạn, và `TryEnterCriticalSection`, không chờ. Tài liệu viết: "If the critical section object is currently owned by another thread, EnterCriticalSection waits indefinitely for ownership. In contrast, when a mutex object is used for mutual exclusion, the wait functions accept a specified time-out interval." SRW lock cũng chỉ có `AcquireSRWLockExclusive` và `TryAcquireSRWLockExclusive`. Với mutex object, các hàm tương ứng là:

<div align="center">

| Linux | Windows | Khác biệt |
|:---|:---|:---|
| `pthread_mutex_timedlock`, `pthread_mutex_clocklock` | `WaitForSingleObject(mutex, ms)` | Timeout tương đối, tính bằng ms. Từ Windows 8, timeout không đếm thời gian máy ở trạng thái tiết kiệm điện, giống `CLOCK_MONOTONIC` (mục 4.1) |
| `try_lock_for(0ms)` trên mutex bị giữ | `WaitForSingleObject(mutex, 0)` | Windows không vào trạng thái chờ và trả ngay. libstdc++ 11 chờ hết timer slack (mục 5.3) |
| `ETIMEDOUT` | `WAIT_TIMEOUT` | Hết hạn mà mutex vẫn bị giữ |
| `EOWNERDEAD` của mutex robust | `WAIT_ABANDONED` | Chủ đã kết thúc mà không release. Thread gọi nhận quyền sở hữu và nên kiểm lại dữ liệu |

</div>

Nguồn của bảng: [WaitForSingleObject](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject), [Critical Section Objects](https://learn.microsoft.com/en-us/windows/win32/sync/critical-section-objects) và [Slim Reader/Writer (SRW) Locks](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks).

MSVC STL không dùng mutex object cho `std::timed_mutex`. Nó dựng lớp này từ một `std::mutex` `_My_mutex`, một `std::condition_variable` `_My_cond` và một biến `unsigned int` `_My_locked` ([`stl/inc/mutex`, dòng 640-698](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L640-L698)). `_My_locked` khác 0 nghĩa là mutex đang bị giữ. `_My_mutex` chỉ được giữ trong lúc đọc hay ghi biến này, không phải suốt critical section của người dùng. Phần unlock và khóa có hẹn giờ ([dòng 666-692](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L666-L692)):

```cpp
    void unlock() { // unlock the mutex
        {
            // The lock here is necessary
            lock_guard<mutex> _Lock(_My_mutex);
            _My_locked = 0;
        }
        _My_cond.notify_one();
    }

    template <class _Rep, class _Period>
    _NODISCARD_TRY_CHANGE_STATE bool try_lock_for(
        const chrono::duration<_Rep, _Period>& _Rel_time) { // try to lock for duration
        return try_lock_until(_To_absolute_time(_Rel_time));
    }

    template <class _Clock, class _Duration>
    _NODISCARD_TRY_CHANGE_STATE bool try_lock_until(const chrono::time_point<_Clock, _Duration>& _Abs_time) {
        // try to lock the mutex with timeout
        static_assert(chrono::_Is_clock_v<_Clock>, "Clock type required");
        unique_lock<mutex> _Lock(_My_mutex);
        if (!_My_cond.wait_until(_Lock, _Abs_time, _UInt_is_zero{_My_locked})) {
            return false;
        }

        _My_locked = UINT_MAX;
        return true;
    }
```

Cách dựng này khác libstdc++ ở bốn điểm:

- **Mutex rảnh luôn khóa được, kể cả khi hạn chót đã qua.** Overload `wait_until(lock, t, pred)` gọi `pred()` trước khi chờ ([dòng 600-612](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L600-L612)). `_My_locked` là 0 thì nó trả `true` ngay, và hạn chót không được đọc. glibc cũng vậy (mục 3.2, bước 1).
- **Hạn chót đã qua thì trả ngay.** `try_lock_for` đổi khoảng chờ thành hạn chót trên `steady_clock`, và khoảng chờ bằng 0 hay âm cho ra đúng `now()` ([`stl/inc/thread`, dòng 166-180](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/thread#L166-L180)). `wait_until` đọc lại đồng hồ và trả `timeout` khi hạn chót không còn ở tương lai, trước khi gọi Windows ([`stl/inc/mutex`, dòng 584-589](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L584-L589)). Vì vậy `try_lock_for(0ms)` trên mutex bị giữ trả `false` ngay, không chờ trên `_My_cond`. Với libstdc++ 11, cùng lời gọi đó vào kernel và chờ hết timer slack (mục 5.3).
- **Hạn chót được so trong user space, theo đồng hồ của người gọi.** Windows chỉ nhận timeout tương đối. Mỗi vòng, `wait_until` chờ phần còn lại, làm tròn lên ms và tối đa 24 giờ, rồi đọc lại đồng hồ của hạn chót. Cơ chế này có ở mục 14 của [condition_variable.md](../../../condition_variable/condition_variable.md). Hạn chót trên `system_clock` vì vậy được so với giờ hệ thống mỗi lần thread thức. Không có cờ nào giống `FUTEX_CLOCK_REALTIME` để kernel đi theo giờ mới (mục 4.3).
- **Một cặp lock và unlock của `timed_mutex` gồm hai cặp lock và unlock trên `_My_mutex`.** `lock()` giữ `_My_mutex` để đặt `_My_locked` thành `UINT_MAX` ([dòng 647-654](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L647-L654)). `unlock()` giữ nó lần nữa để ghi 0, rồi luôn gọi `notify_one`, dù không ai chờ. Trên Linux, `timed_mutex::lock` chính là `pthread_mutex_lock` (mục 7.1).

`recursive_timed_mutex` thêm `thread::id _My_owner`, và `_My_locked` thành bộ đếm số cấp ([dòng 700-805](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L700-L805)). Khi bộ đếm đã là `UINT_MAX`, `lock()` ném `system_error` với mã `resource_unavailable_try_again`, còn `try_lock_for` và `try_lock_until` trả `false`. Comment ở đó dẫn đúng mã `EAGAIN` của POSIX ở mục 2.2: "POSIX specifies EAGAIN in the corresponding situation".

DTK build bằng MSVC. File project của nó chọn toolset `v143` của MSVC ([`NewMetaDefender-Drive-Creator.vcxproj`, dòng 25](code/dtk/NewMetaDefender-Drive-Creator.vcxproj#L25), [dòng 32](code/dtk/NewMetaDefender-Drive-Creator.vcxproj#L32)) và biên dịch `FusionReports.cpp` ([dòng 192](code/dtk/NewMetaDefender-Drive-Creator.vcxproj#L192)). Vì vậy `try_lock_for` ở mục 10.1 đi đúng đường này.

## 9. Ứng dụng trên Linux (MDD)

### 9.1. Câu hỏi khi chép file

**Bài toán.** Trong lúc chép file, một lần chuyển (transfer) của MDD có thể phải hỏi người vận hành. File đích đã có thì hỏi có ghi đè không (`OverWriteExistedFiles`, [`usb.cpp`, dòng 220-222](code/mdd/usb.cpp#L220-L222)). Chép một file thất bại thì hỏi cách xử lý tiếp (`FailedToCopyFile`, [`transfer_file_v2.h`, dòng 543-544](code/mdd/transfer_file_v2.h#L543-L544)). UI hiện câu hỏi trong một modal giữ một `msg_id`. Câu hỏi thứ hai gửi tới khi câu đầu còn mở sẽ thay câu đầu trong modal. Câu đầu không bao giờ được trả lời, nên thread chép của nó chờ mãi. Thread đó đang chạy trong một request `Process` của state machine (FSM) điều khiển lần chuyển. Pause và Cancel đều đổi trạng thái của FSM, và FSM chỉ đổi trạng thái khi không còn request `Process` nào đang chạy (mục 9 của [drive_fsm.md](../../../../fsm/drive_fsm/drive_fsm.md)). Comment ở [`transfer_file_v2.h`, dòng 507-509](code/mdd/transfer_file_v2.h#L507-L509) viết điều này cho Cancel: "That request waits for every copy thread to leave its "process" request". Vì vậy câu hỏi không được trả lời chặn mọi lệnh Pause và Cancel ([`transfer_prompt.h`, dòng 14-19](code/mdd/transfer_prompt.h#L14-L19)). Từ đó có hai yêu cầu:

- Mỗi lúc chỉ mở một câu hỏi. Các câu khác xếp hàng.
- Câu đang xếp hàng phải bỏ cuộc ngay khi lần chuyển của nó bị hủy. Câu đang mở chờ tới khi người vận hành trả lời hoặc lần chuyển bị hủy, không giới hạn thời gian. Vì vậy lần chờ để được mở không được chặn lệnh hủy.

**Cách làm.** `TransferPrompt` giữ một `std::timed_mutex _open` trong suốt thời gian một câu hỏi mở ([dòng 52](code/mdd/transfer_prompt.h#L52)). Mọi câu hỏi đi qua `Ask` ([dòng 38-47](code/mdd/transfer_prompt.h#L38-L47)):

```cpp
    std::optional<json11::Json::object> Ask(const std::string &type, json11::Json::object data, const Cancelled &cancelled) {
        std::unique_lock open(_open, std::defer_lock);
        while (!open.try_lock_for(kCancelPoll)) {
            if (cancelled())
                return std::nullopt;
        }
        if (cancelled())
            return std::nullopt;
        return _asker(type, std::move(data), cancelled);
    }
```

- **Chờ mutex theo từng lát 200 ms.** `kCancelPoll` là 200 ms ([dòng 50](code/mdd/transfer_prompt.h#L50)). Sau mỗi lát hết hạn, câu hỏi kiểm `cancelled()`. Lần chuyển bị hủy thì câu đang xếp hàng trả `nullopt` ở cuối lát hiện tại. Không ai phải đánh thức nó, vì lệnh hủy chỉ bật cờ. `CancelQuestions` bật `isCanceled`, cờ của câu hỏi chép lỗi, rồi gọi `Interrupt()` để bật cờ mà `Interrupted()` của câu hỏi ghi đè đọc ([`transfer_file_v2.h`, dòng 510-513](code/mdd/transfer_file_v2.h#L510-L513), [`usb.cpp`, dòng 90-93](code/mdd/usb.cpp#L90-L93), [`storage_v2.h`, dòng 275-279](code/mdd/storage_v2.h#L275-L279)).
- **Kiểm lại sau khi lấy được mutex.** Lần chuyển có thể bị hủy trong lúc chờ, nên `Ask` kiểm `cancelled()` thêm một lần trước khi hỏi ([dòng 44-45](code/mdd/transfer_prompt.h#L44-L45)). Trả `nullopt` ở đây thì `unique_lock` unlock ngay, và câu kế tiếp được mở.
- **Câu đang mở cũng dừng được.** Asker thật của `Instance()` là `WaitingUntil` ([dòng 27-32](code/mdd/transfer_prompt.h#L27-L32)). Hàm này gửi lại câu hỏi mỗi 15 s với cùng `msg_id`, và kiểm `abort`, tức `cancelled`, sau mỗi lần chờ câu trả lời 1 s ([`WaitingResponse.h`, dòng 71-95](code/mdd/WaitingResponse.h#L71-L95)).
- **Nơi gọi xử lý `nullopt`.** Với câu hỏi ghi đè, `nullopt` nghĩa là giữ nguyên file đang có ([`usb.cpp`, dòng 223-224](code/mdd/usb.cpp#L223-L224)). Với câu hỏi chép lỗi, hàm trả về luôn ([`transfer_file_v2.h`, dòng 545-546](code/mdd/transfer_file_v2.h#L545-L546)).

Nơi gọi thêm một tầng chờ trước `_open`. Mỗi nơi gọi giữ `std::mutex` của đối tượng mình suốt lời gọi `Ask`. `Usb2` giữ `_lock` với câu hỏi ghi đè ([`usb.cpp`, dòng 214-232](code/mdd/usb.cpp#L214-L232), lock ở [dòng 217](code/mdd/usb.cpp#L217)). `TransferLocalFileV2` giữ `_lock_mutex` với câu hỏi chép lỗi ([`transfer_file_v2.h`, dòng 539-546](code/mdd/transfer_file_v2.h#L539-L546)). Câu thứ hai của cùng một đối tượng chờ mutex đó bằng `lock()`, không có hạn chót và không kiểm cờ hủy. Nó chỉ tới `Ask` sau khi câu trước trả về. Câu hỏi chép lỗi còn kiểm `isCanceled` thêm một lần sau khi lấy mutex ([dòng 542](code/mdd/transfer_file_v2.h#L542)). Hai đối tượng hỏi qua cùng một `TransferPrompt::Instance()`: câu hỏi chép lỗi gọi thẳng, còn `Usb2` nhận nó làm giá trị mặc định ([`storage_v2.h`, dòng 502](code/mdd/storage_v2.h#L502)).

Một lần chuyển tới USB có đúng hai đối tượng hỏi. Nó là một `TransferLocalFileV2`, và nó tạo một `Usb2` làm đích ([`transfer_file_observer.cpp`, dòng 40-43](code/mdd/transfer_file_observer.cpp#L40-L43)). `TransferToUsb` từ chối lần chuyển mới khi đã có một lần ([dòng 26](code/mdd/transfer_file_observer.cpp#L26)). Lần chuyển chép trên tối đa năm thread ([`transfer_process_v2.h`, dòng 337-339](code/mdd/transfer_process_v2.h#L337-L339)), và thread nào cũng có thể tới cả hai câu hỏi ([`transfer_file_v2.h`, dòng 419](code/mdd/transfer_file_v2.h#L419), [dòng 503](code/mdd/transfer_file_v2.h#L503)). Vậy trong một lần chuyển, tối đa hai câu dùng `_open` cùng lúc: một câu mở và một câu chờ. Các thread hỏi còn lại chờ mutex của đối tượng.

Mỗi lát là một lần `FUTEX_WAIT_BITSET` hết hạn (mục 3.4), nên thread đang xếp hàng thức khoảng 5 lần mỗi giây. Chương trình dưới đây đo giá đó, đo câu hỏi nào được mở kế tiếp, và đo cách các câu kết thúc sau lệnh hủy. Nó dùng đúng file `transfer_prompt.h` ở `code/mdd/`, với md5 in ở đầu Output. Một header thay thế chỉ khai báo phần của `WaitingResponse` mà `transfer_prompt.h` cần. Mỗi lần thử tạo một `TransferPrompt` với asker của lab, và asker ghi lúc câu hỏi mở và lúc đóng. Mỗi câu hỏi chạy trên một thread riêng, như thread chép. Thread đó lấy mutex của đối tượng mình rồi mới gọi `Ask`, như nơi gọi thật. Hàm `cancelled` của mỗi câu ghi lại mỗi lần được gọi, tức cuối mỗi lát. Chương trình có ba phần:

- **Phần A**, 200 lần thử mỗi lần chạy. Bốn đối tượng, mỗi đối tượng một câu. Câu 0 hỏi lúc 0 và mở ngay. Ba câu khác hỏi ở các thời điểm ngẫu nhiên trong khoảng 5-195 ms, nên cả ba cùng chờ `_open`. Mỗi câu mở trong H ms, với H ngẫu nhiên trong khoảng 150-650 ms. Phần này ghi thứ tự mở các câu. Một lần chuyển của MDD không có ba câu cùng chờ `_open`, nên phần A chỉ cho thấy thứ tự mà vòng `try_lock_for` tạo ra.
- **Phần B**, 200 lần thử mỗi lần chạy. Một lần chuyển với hai đối tượng như của MDD: U thay cho `Usb2`, F thay cho `TransferLocalFileV2`. Năm thread chép Q0-Q4 hỏi: Q0, Q3 và Q4 qua U, Q1 và Q2 qua F. Q0 mở lúc 0 và không ai trả lời. Bốn câu kia hỏi ở các thời điểm ngẫu nhiên trong khoảng 5-195 ms. Asker của phần này chạy vòng của `WaitingUntil`: kiểm `cancelled`, rồi chờ câu trả lời 1 s. Lần chuyển bị hủy ở một thời điểm ngẫu nhiên trong khoảng 300-1300 ms. Chương trình bật cờ của F rồi cờ của U, theo thứ tự của `CancelQuestions`.
- **Phần C**. Một câu xếp hàng sau một câu đang mở, và câu đang mở đóng sau khoảng 10 s. Phần này chạy một lần dưới strace. Sau đó nó chạy không strace, 7 lần cho mỗi chế độ trong bốn chế độ. Hai chế độ đầu là thread không ghim và mọi thread ghim vào CPU 1. Hai chế độ sau ghim vào CPU 1 và thêm một vòng lặp bận, ở CPU 3 hay ở CPU 2, SMT sibling của CPU 1. Trước và sau lần chờ, chương trình đọc bộ đếm trạng thái nghỉ của CPU 1 và CPU 2, như mục 5.2.

Script chạy gọi phần A và B 7 lần, với seed 1 tới 7. Script của phần C chạy bốn chế độ xen kẽ nhau. Script tổng hợp cộng các bộ đếm, và in median của các lần chạy kèm khoảng (min-max). Với giá trị lớn nhất và nhỏ nhất, nó lấy cực trị trên mọi lần chạy (`max-all`, `min-all`). Hai script nhỏ đọc strace: một script trừ các hạn chót liên tiếp, script kia đếm system call của thread chờ:

<details>
<summary>Code (WaitingResponse.h)</summary>

```cpp
// Stand-in for the product's WaitingResponse.h: only the declaration that
// TransferFiles/transfer_prompt.h (code/mdd/transfer_prompt.h, unchanged)
// needs to compile. The lab never calls it: it builds TransferPrompt with its
// own asker, so WaitingUntil has no definition.
#pragma once

#include "json11.hpp"

#include <chrono>
#include <functional>
#include <optional>
#include <string>

class WaitingResponse {
public:
    static WaitingResponse &Instance();
    std::optional<json11::Json::object> WaitingUntil(const std::string &message_type, json11::Json::object data,
            const std::function<bool()> &abort, std::chrono::seconds resend = std::chrono::seconds(15));
};
```

</details>

<details>
<summary>Code (prompt_lab.cpp)</summary>

```cpp
// TransferPrompt (TransferFiles/transfer_prompt.h, the product header
// unchanged) asked by copy threads that, as in the product, hold their asking
// object's std::mutex around Ask. Test askers record when each question opens
// and closes; cancel predicates record each call. Mode "ab": part A (four
// asking objects, which queued question is shown next) and part B (one
// transfer: its Usb2 and TransferLocalFileV2 objects, five copy threads,
// cancelled). Mode "c": one question queued for 10 s, with the cpuidle
// counters of CPUs 1 and 2. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread prompt_lab.cpp json11.cpp -o prompt_lab
//   ./prompt_lab ab 1
//   ./prompt_lab c
#include "TransferFiles/transfer_prompt.h"

#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <future>
#include <map>
#include <random>
#include <thread>
#include <vector>

using clk = std::chrono::steady_clock;
using json_object = json11::Json::object;
using TransferFiles::TransferPrompt;
using ms_double = std::chrono::duration<double, std::milli>;

constexpr double poll_ms = 200.0;  // kCancelPoll, transfer_prompt.h:50
constexpr double margin_ms = 1.0;

// An object that asks with its own mutex held: Usb2 (usb.cpp:214-232) or
// TransferLocalFileV2 (transfer_file_v2.h:539-546, which re-checks the cancel
// flag after taking the mutex, line 542).
struct asking_object {
    std::mutex lock;
    std::atomic_bool cancel{ false };
    bool rechecks = false;
};

struct question {
    asking_object *object = nullptr;
    double plan_ms = 0;
    double hold_ms = 0;
    double ask_ms = 0;
    double locked_ms = 0;
    double ret_ms = 0;
    double open_ms = -1;
    double close_ms = -1;
    bool answered = false;
    bool skipped = false;
    std::vector<double> polls;  // predicate calls before the question opened
};

struct trial {
    clk::time_point t0;
    std::mutex m;
    int open_now = 0;
    int max_open = 0;
    asking_object objects[4];
    std::vector<question> q;
    std::promise<json_object> answer;
    std::shared_future<json_object> answer_future = answer.get_future().share();
    double cancel_ms = -1;
    double ms() const { return ms_double(clk::now() - t0).count(); }
};

void mark_open(trial &t, question &q) {
    std::lock_guard<std::mutex> g(t.m);
    q.open_ms = t.ms();
    t.max_open = std::max(t.max_open, ++t.open_now);
}

void mark_close(trial &t, question &q) {
    std::lock_guard<std::mutex> g(t.m);
    q.close_ms = t.ms();
    --t.open_now;
}

// The operator answers after hold_ms.
TransferPrompt::Asker hold_asker(trial &t) {
    return [&t](const std::string &, json_object data, const TransferPrompt::Cancelled &) -> std::optional<json_object> {
        question &q = t.q[data["q"].int_value()];
        mark_open(t, q);
        std::this_thread::sleep_until(t.t0 + std::chrono::duration_cast<clk::duration>(ms_double(q.open_ms + q.hold_ms)));
        mark_close(t, q);
        return json_object{ { "overwrite", true } };
    };
}

// The loop of WaitingUntil (WaitingResponse.h:80-94) without the UI.
TransferPrompt::Asker ui_asker(trial &t) {
    return [&t](const std::string &, json_object data, const TransferPrompt::Cancelled &cancelled) -> std::optional<json_object> {
        question &q = t.q[data["q"].int_value()];
        mark_open(t, q);
        for (;;) {
            if (cancelled()) {
                mark_close(t, q);
                return std::nullopt;
            }
            if (t.answer_future.wait_for(std::chrono::seconds(1)) == std::future_status::ready) {
                mark_close(t, q);
                return t.answer_future.get();
            }
        }
    };
}

// A copy thread reaching a question: the caller's lock_guard, the
// re-check, then Ask with the object's cancel flag as predicate.
void ask_at(trial &t, TransferPrompt &prompt, int i) {
    question &q = t.q[i];
    asking_object &o = *q.object;
    std::this_thread::sleep_until(t.t0 + std::chrono::duration_cast<clk::duration>(ms_double(q.plan_ms)));
    q.ask_ms = t.ms();
    {
        std::lock_guard<std::mutex> guard(o.lock);
        q.locked_ms = t.ms();
        if (o.rechecks && o.cancel) {
            q.skipped = true;
        } else {
            auto r = prompt.Ask("FailedToCopyFile", json_object{ { "q", i } }, [&t, &q, &o] {
                if (q.open_ms < 0)
                    q.polls.push_back(t.ms());
                return o.cancel.load();
            });
            q.answered = r.has_value();
        }
    }
    q.ret_ms = t.ms();
}

std::vector<double> arrivals(std::mt19937 &rng, int n) {
    std::uniform_real_distribution<double> u(5, 195);
    for (;;) {
        std::vector<double> a(n);
        for (auto &x : a)
            x = u(rng);
        std::vector<double> s = a;
        std::sort(s.begin(), s.end());
        bool distinct = true;
        for (int k = 1; k < n; ++k)
            distinct = distinct && s[k] - s[k - 1] >= 2;
        if (distinct)
            return a;
    }
}

double pct(std::vector<double> v, double p) {
    std::sort(v.begin(), v.end());
    return v[static_cast<size_t>(std::lround(p * (v.size() - 1)))];
}

// Start of the slice running at time x for a waiter that called Ask at ask.
double slice_start(double ask, double x, double period) {
    return ask + std::floor((x - ask) / period) * period;
}

// Four objects, one question each: Q0 opens at 0 ms, Q1-Q3 queue on _open.
void run_part_a(std::deque<trial> &trials, std::mt19937 &rng) {
    std::uniform_int_distribution<int> hold(150, 650);
    for (auto &t : trials) {
        double h = hold(rng);
        auto a = arrivals(rng, 3);
        t.q.resize(4);
        for (int i = 0; i < 4; ++i) {
            t.q[i].object = &t.objects[i];
            t.q[i].hold_ms = h;
            t.q[i].plan_ms = i == 0 ? 0 : a[i - 1];
        }
        TransferPrompt prompt(hold_asker(t));
        t.t0 = clk::now() + std::chrono::milliseconds(20);
        std::vector<std::thread> th;
        for (int i = 0; i < 4; ++i)
            th.emplace_back(ask_at, std::ref(t), std::ref(prompt), i);
        for (auto &x : th)
            x.join();
    }
}

double measure_d(const std::deque<trial> &trials) {
    std::vector<double> len;
    for (auto &t : trials)
        for (size_t i = 1; i < t.q.size(); ++i) {
            const question &q = t.q[i];
            size_t n = q.polls.size() - (q.open_ms >= 0 ? 1 : 0);
            for (size_t k = 1; k < n; ++k)
                len.push_back(q.polls[k] - q.polls[k - 1]);
        }
    double mean = 0;
    for (double x : len)
        mean += x / len.size();
    double d = mean - poll_ms;
    std::printf("A slices=%zu d_us_mean=%.1f d_us_min=%.1f d_us_p10=%.1f d_us_med=%.1f d_us_p90=%.1f d_us_max=%.1f\n",
            len.size(), d * 1000, (pct(len, 0) - poll_ms) * 1000, (pct(len, 0.1) - poll_ms) * 1000,
            (pct(len, 0.5) - poll_ms) * 1000, (pct(len, 0.9) - poll_ms) * 1000, (pct(len, 1.0) - poll_ms) * 1000);
    return d;
}

void report_part_a(const std::deque<trial> &trials, double d) {
    double period = poll_ms + d;
    int max_open = 0, amb = 0, pred_ok = 0, amb_pred_ok = 0, obs_ok = 0, fifo = 0, free_handoffs = 0, fresh = 0;
    int obs_amb = 0, obs_amb_ok = 0, obs_miss_fresh = 0;
    std::vector<double> gap;
    std::map<std::string, int> orders;
    for (auto &t : trials) {
        max_open = std::max(max_open, t.max_open);
        std::vector<int> served = {1, 2, 3}, by_arrival = {1, 2, 3};
        std::sort(served.begin(), served.end(), [&](int x, int y) { return t.q[x].open_ms < t.q[y].open_ms; });
        std::sort(by_arrival.begin(), by_arrival.end(), [&](int x, int y) { return t.q[x].ask_ms < t.q[y].ask_ms; });
        std::string order;
        for (int s : served)
            order += char('1' + (std::find(by_arrival.begin(), by_arrival.end(), s) - by_arrival.begin()));
        ++orders[order];
        fifo += served == by_arrival;
        std::vector<int> left = {1, 2, 3};
        double unlock = t.q[0].close_ms;
        double unlock_returned = t.q[0].ret_ms;
        bool is_amb = false, p_ok = true, o_ok = true, is_fresh = false, is_obs_amb = false;
        for (int s = 0; s < 2; ++s) {
            std::vector<std::pair<double, int>> start, observed;
            for (int i : left) {
                double ask = t.q[i].ask_ms;
                is_amb = is_amb || std::fabs(ask - unlock) < margin_ms;
                is_obs_amb = is_obs_amb || (ask >= unlock && ask <= unlock_returned);
                if (ask > unlock)
                    continue;
                double st = slice_start(ask, unlock, period);
                is_amb = is_amb || unlock - st < margin_ms || st + period - unlock < margin_ms;
                start.push_back({ st, i });
                double seen = ask;
                for (double p : t.q[i].polls) {
                    if (p < unlock)
                        seen = p;
                    // the unlock itself happens between close_ms and ret_ms of the closing question
                    is_obs_amb = is_obs_amb || (p >= unlock && p <= unlock_returned);
                }
                observed.push_back({ seen, i });
            }
            if (start.empty()) {
                for (int i : left)
                    start.push_back({ t.q[i].ask_ms, i });
                observed = start;
                ++free_handoffs;
            }
            std::sort(start.begin(), start.end());
            std::sort(observed.begin(), observed.end());
            is_amb = is_amb || (start.size() > 1 && start[1].first - start[0].first < margin_ms);
            p_ok = p_ok && start[0].second == served[s];
            o_ok = o_ok && observed[0].second == served[s];
            const question &w = t.q[served[s]];
            if (w.polls.size() >= 2 && w.open_ms - w.polls[w.polls.size() - 2] < margin_ms) {
                ++fresh;
                is_fresh = true;
            }
            left.erase(std::find(left.begin(), left.end(), served[s]));
            unlock = t.q[served[s]].close_ms;
            unlock_returned = t.q[served[s]].ret_ms;
        }
        for (int s = 0; s < 3; ++s) {
            double prev_close = s == 0 ? t.q[0].close_ms : t.q[served[s - 1]].close_ms;
            if (t.q[served[s]].ask_ms < prev_close)
                gap.push_back((t.q[served[s]].open_ms - prev_close) * 1000);
        }
        amb += is_amb;
        pred_ok += !is_amb && p_ok;
        amb_pred_ok += is_amb && p_ok;
        obs_amb += is_obs_amb;
        obs_ok += !is_obs_amb && o_ok;
        obs_amb_ok += is_obs_amb && o_ok;
        obs_miss_fresh += !o_ok && is_fresh;
    }
    int n = trials.size();
    std::printf("A trials=%d max_open=%d handoffs=%zu gap_us_min=%.1f gap_us_med=%.1f gap_us_p90=%.1f gap_us_max=%.1f "
                "free=%d\n",
            n, max_open, gap.size(), pct(gap, 0), pct(gap, 0.5), pct(gap, 0.9), pct(gap, 1.0), free_handoffs);
    std::printf("A pred_ok=%d/%d amb=%d amb_pred_ok=%d/%d obs_ok=%d/%d obs_amb=%d obs_amb_ok=%d/%d fresh=%d "
                "obs_miss_fresh=%d\n",
            pred_ok, n - amb, amb, amb_pred_ok, amb, obs_ok, n - obs_amb, obs_amb, obs_amb_ok, obs_amb, fresh,
            obs_miss_fresh);
    std::printf("A fifo=%d/%d orders", fifo, n);
    for (auto &o : orders)
        std::printf(" %s:%d", o.first.c_str(), o.second);
    std::printf("\n");
}

// Next poll of a waiter at or after time x, and whether x is within the
// margin of a slice boundary.
double next_poll(double ask, double x, double period, bool &amb) {
    double st = slice_start(ask, x, period);
    amb = x - st < margin_ms || st + period - x < margin_ms;
    return st + period;
}

// One transfer: object U (Usb2, overwrite question) and object F
// (TransferLocalFileV2, failed-copy question). Q0 (U) is open from 0 ms;
// Q1, Q2 (F) and Q3, Q4 (U) come from the other four copy threads. The
// transfer is cancelled at t_c: F's flag, then U's (transfer_file_v2.h:510-513).
void run_part_b(std::deque<trial> &trials, std::mt19937 &rng) {
    std::uniform_real_distribution<double> cancel_at(300, 1300);
    for (auto &t : trials) {
        auto a = arrivals(rng, 4);
        double tc = cancel_at(rng);
        asking_object &u = t.objects[0], &f = t.objects[1];
        f.rechecks = true;
        t.q.resize(5);
        for (int i = 0; i < 5; ++i) {
            t.q[i].object = i == 1 || i == 2 ? &f : &u;
            t.q[i].plan_ms = i == 0 ? 0 : a[i - 1];
        }
        TransferPrompt prompt(ui_asker(t));
        t.t0 = clk::now() + std::chrono::milliseconds(20);
        std::vector<std::thread> th;
        for (int i = 0; i < 5; ++i)
            th.emplace_back(ask_at, std::ref(t), std::ref(prompt), i);
        std::this_thread::sleep_until(t.t0 + std::chrono::duration_cast<clk::duration>(ms_double(tc)));
        t.cancel_ms = t.ms();
        f.cancel = true;
        u.cancel = true;
        for (auto &x : th)
            x.join();
    }
}

void report_part_b(const std::deque<trial> &trials, double d) {
    double period = poll_ms + d;
    int max_open = 0, queued_asked = 0, slice = 0, open_chain = 0, other = 0, amb = 0, agree = 0;
    int f_chain = 0, u_chain = 0;
    std::vector<double> notice, slice_delay, err, c_us, chain_delay, chain_gap, f_handoff, f_delay, u_handoff, u_end,
            u_delay;
    for (auto &t : trials) {
        max_open = std::max(max_open, t.max_open);
        for (int i = 1; i < 5; ++i)
            queued_asked += t.q[i].open_ms >= 0;
        const question &q0 = t.q[0];
        notice.push_back(q0.close_ms - t.cancel_ms);
        int first = t.q[1].locked_ms < t.q[2].locked_ms ? 1 : 2;
        const question &w = t.q[first], &s = t.q[3 - first];
        bool amb_slice;
        double own = next_poll(w.ask_ms, t.cancel_ms, period, amb_slice);
        bool is_amb = amb_slice || std::fabs(own - q0.close_ms) < margin_ms;
        double last = w.polls.back();
        double before_last = w.polls.size() >= 2 ? w.polls[w.polls.size() - 2] : w.ask_ms;
        bool obs_slice = last - before_last >= poll_ms;
        if (obs_slice) {
            ++slice;
            slice_delay.push_back(w.ret_ms - t.cancel_ms);
            c_us.push_back((w.ret_ms - last) * 1000);
            if (!amb_slice)
                err.push_back((w.ret_ms - own) * 1000);
        } else if (last >= q0.close_ms && last - q0.close_ms < margin_ms) {
            ++open_chain;
            chain_delay.push_back(w.ret_ms - t.cancel_ms);
            chain_gap.push_back((last - q0.close_ms) * 1000);
        } else {
            ++other;
        }
        amb += is_amb;
        agree += !is_amb && (own < q0.close_ms) == obs_slice;
        f_chain += s.skipped && std::fabs(s.locked_ms - w.ret_ms) < margin_ms;
        f_handoff.push_back((s.locked_ms - w.ret_ms) * 1000);
        f_delay.push_back(s.ret_ms - t.cancel_ms);
        int u1 = t.q[3].locked_ms < t.q[4].locked_ms ? 3 : 4;
        const question *prev = &q0;
        for (int i : { u1, 7 - u1 }) {
            const question &x = t.q[i];
            bool chained = std::fabs(x.locked_ms - prev->ret_ms) < margin_ms && x.ret_ms - x.locked_ms < margin_ms;
            u_chain += chained && !x.answered;
            u_handoff.push_back((x.locked_ms - prev->ret_ms) * 1000);
            u_end.push_back((x.ret_ms - x.locked_ms) * 1000);
            u_delay.push_back(x.ret_ms - t.cancel_ms);
            prev = &x;
        }
    }
    int n = trials.size();
    std::printf("B trials=%d max_open=%d queued_asked=%d notice_ms_min=%.1f notice_ms_med=%.1f notice_ms_max=%.1f\n", n,
            max_open, queued_asked, pct(notice, 0), pct(notice, 0.5), pct(notice, 1.0));
    std::printf("B f_open slice=%d open_chain=%d other=%d amb=%d agree=%d/%d\n", slice, open_chain, other, amb, agree,
            n - amb);
    std::printf("B f_open slice_ms_min=%.1f slice_ms_p10=%.1f slice_ms_med=%.1f slice_ms_p90=%.1f slice_ms_max=%.1f "
                "err_us_min=%.1f err_us_p10=%.1f err_us_med=%.1f err_us_p90=%.1f err_us_max=%.1f c_us_med=%.1f "
                "c_us_max=%.1f\n",
            pct(slice_delay, 0), pct(slice_delay, 0.1), pct(slice_delay, 0.5), pct(slice_delay, 0.9),
            pct(slice_delay, 1.0), pct(err, 0), pct(err, 0.1), pct(err, 0.5), pct(err, 0.9), pct(err, 1.0),
            pct(c_us, 0.5), pct(c_us, 1.0));
    std::printf("B f_open chain_ms_min=%.1f chain_ms_med=%.1f chain_ms_max=%.1f chain_gap_us_min=%.1f "
                "chain_gap_us_med=%.1f chain_gap_us_max=%.1f\n",
            pct(chain_delay, 0), pct(chain_delay, 0.5), pct(chain_delay, 1.0), pct(chain_gap, 0), pct(chain_gap, 0.5),
            pct(chain_gap, 1.0));
    std::printf("B f_mutex chain=%d/%d handoff_us_min=%.1f handoff_us_med=%.1f handoff_us_max=%.1f delay_ms_min=%.1f "
                "delay_ms_med=%.1f delay_ms_max=%.1f\n",
            f_chain, n, pct(f_handoff, 0), pct(f_handoff, 0.5), pct(f_handoff, 1.0), pct(f_delay, 0),
            pct(f_delay, 0.5), pct(f_delay, 1.0));
    std::printf("B u_mutex chain=%d/%d handoff_us_min=%.1f handoff_us_med=%.1f handoff_us_max=%.1f end_us_med=%.1f "
                "end_us_max=%.1f delay_ms_min=%.1f delay_ms_med=%.1f delay_ms_max=%.1f\n",
            u_chain, 2 * n, pct(u_handoff, 0), pct(u_handoff, 0.5), pct(u_handoff, 1.0), pct(u_end, 0.5),
            pct(u_end, 1.0), pct(u_delay, 0), pct(u_delay, 0.5), pct(u_delay, 1.0));
}

struct thread_stats {
    long long cpu_ns = 0;
    long voluntary = 0;
    long involuntary = 0;
};

thread_stats read_stats() {
    thread_stats s;
    std::ifstream("/proc/thread-self/schedstat") >> s.cpu_ns;
    std::ifstream f("/proc/thread-self/status");
    std::string key;
    long value;
    while (f >> key)
        if (key == "voluntary_ctxt_switches:" && f >> value)
            s.voluntary = value;
        else if (key == "nonvoluntary_ctxt_switches:" && f >> value)
            s.involuntary = value;
    return s;
}

const char *idle_fields[] = { "usage", "time", "above", "below" };

// usage, time (us), above, below of the 4 cpuidle states of one CPU.
std::vector<long long> read_idle(int cpu) {
    std::vector<long long> v;
    for (const char *field : idle_fields)
        for (int s = 0; s < 4; ++s) {
            long long x = 0;
            std::ifstream("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpuidle/state" + std::to_string(s) +
                    "/" + field) >> x;
            v.push_back(x);
        }
    return v;
}

void run_part_c() {
    trial t;
    t.q.resize(2);
    for (int i = 0; i < 2; ++i)
        t.q[i].object = &t.objects[i];
    t.q[0].hold_ms = 10050;
    t.q[1].plan_ms = 50;
    TransferPrompt prompt(hold_asker(t));
    t.t0 = clk::now() + std::chrono::milliseconds(20);
    thread_stats before, after;
    std::vector<long long> idle_before[3], idle_after[3];
    std::thread holder(ask_at, std::ref(t), std::ref(prompt), 0);
    std::thread waiter([&] {
        std::printf("waiter_tid %ld\n", static_cast<long>(syscall(SYS_gettid)));
        std::fflush(stdout);
        std::this_thread::sleep_until(t.t0 + std::chrono::milliseconds(50));
        idle_before[1] = read_idle(1);
        idle_before[2] = read_idle(2);
        before = read_stats();
        ask_at(t, prompt, 1);
        after = read_stats();
        idle_after[1] = read_idle(1);
        idle_after[2] = read_idle(2);
    });
    holder.join();
    waiter.join();
    const question &q = t.q[1];
    std::vector<double> len;
    for (size_t k = 1; k + 1 < q.polls.size(); ++k)
        len.push_back((q.polls[k] - q.polls[k - 1] - poll_ms) * 1000);
    std::printf("C max_open=%d waited_ms=%.1f timeouts=%zu d_us_min=%.1f d_us_p10=%.1f d_us_med=%.1f d_us_p90=%.1f "
                "d_us_max=%.1f\n",
            t.max_open, q.open_ms - q.ask_ms, q.polls.size() - 1, pct(len, 0), pct(len, 0.1), pct(len, 0.5),
            pct(len, 0.9), pct(len, 1.0));
    std::printf("C cpu_us=%.1f voluntary=%ld involuntary=%ld\n", (after.cpu_ns - before.cpu_ns) / 1000.0,
            after.voluntary - before.voluntary, after.involuntary - before.involuntary);
    for (int cpu = 1; cpu <= 2; ++cpu) {
        std::printf("C");
        for (int f = 0; f < 4; ++f) {
            std::printf(" cpu%d_%s=", cpu, idle_fields[f]);
            for (int s = 0; s < 4; ++s)
                std::printf("%s%lld", s ? "/" : "", idle_after[cpu][f * 4 + s] - idle_before[cpu][f * 4 + s]);
        }
        std::printf("\n");
    }
}

int main(int argc, char **argv) {
    std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "c") {
        run_part_c();
        return 0;
    }
    unsigned seed = argc > 2 ? std::strtoul(argv[2], nullptr, 10) : 1;
    std::mt19937 rng(seed);
    std::deque<trial> a(200), b(200);
    run_part_a(a, rng);
    run_part_b(b, rng);
    double d = measure_d(a);
    report_part_a(a, d);
    report_part_b(b, d);
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Seven runs of parts A and B, one at a time under the lab lock. Run: bash run.sh
: > runs.txt
echo "ac_online $(cat /sys/class/power_supply/AC/online) timer_slack_ns $(cat /proc/self/timerslack_ns)"
sort /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor | uniq -c
sort /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference | uniq -c
echo "loadavg before $(cut -d' ' -f1-3 /proc/loadavg)"
for run in 1 2 3 4 5 6 7; do
    echo "run $run avail_mib $(free -m | awk '/^Mem/ {print $7}') loadavg $(cut -d' ' -f1-3 /proc/loadavg)"
    flock /tmp/lab.lock ./prompt_lab ab "$run" | tee -a runs.txt
done
echo "loadavg after $(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (summary.py)</summary>

```python
# Summary over runs of the key=value lines of runs.txt (parts A, B) or
# c_runs.txt (part C). Labels: "min-all"/"max-all" = extreme over all runs,
# "med-runs X [a, b]" = median of the per-run values, and their range,
# "total" = sum over runs. Run: python3 summary.py runs.txt c_runs.txt
import statistics
import sys
from collections import defaultdict

TOTAL = {"trials", "slices", "handoffs", "free", "fresh", "amb", "obs_amb", "obs_miss_fresh", "queued_asked",
         "slice", "open_chain", "other"}
STATES = ["POLL", "C1E", "C6", "C10"]


def med_runs(x, digits=1):
    return f"{statistics.median(x):.{digits}f} [{min(x):.{digits}f}, {max(x):.{digits}f}]"


def parse(path):
    groups = defaultdict(lambda: defaultdict(list))
    for line in open(path):
        words = line.split()
        prefix = ""
        for word in words[1:]:
            if word == "orders":
                prefix = "orders"
            elif ":" in word and prefix == "orders":
                groups[words[0]]["orders"].append(word)
            elif "=" not in word:
                prefix = word + "."
            else:
                key, value = word.split("=")
                groups[words[0]][prefix + key].append(value)
    return groups


def generic(label, keys):
    items = []
    for key, values in keys.items():
        name = key.split(".")[-1]
        if key == "orders":
            count = defaultdict(int)
            for v in values:
                order, n = v.split(":")
                count[order] += int(n)
            items.append("orders total " + " ".join(f"{o}:{count[o]}" for o in sorted(count)))
        elif values[0].count("/") == 1:
            num = sum(int(v.split("/")[0]) for v in values)
            den = sum(int(v.split("/")[1]) for v in values)
            items.append(f"{key} total {num}/{den}")
        elif values[0].count("/") > 1:
            continue
        elif name in TOTAL:
            items.append(f"{key} total {sum(int(v) for v in values)}")
        elif name == "max_open" or name.endswith("_max"):
            items.append(f"{key} max-all {max(float(v) for v in values):.1f}")
        elif name.endswith("_min"):
            items.append(f"{key} min-all {min(float(v) for v in values):.1f}")
        else:
            items.append(f"{key} med-runs {med_runs([float(v) for v in values])}")
    for i in range(0, len(items), 3):
        print(f"{label} | " + " | ".join(items[i:i + 3]))


def vec(values):
    return [[float(x) for x in v.split("/")] for v in values]


for path in sys.argv[1:]:
    groups = parse(path)
    for label, keys in groups.items():
        print(f"{label} runs {len(next(iter(keys.values())))}")
        generic(label, keys)
    if "B" in groups:
        b = groups["B"]
        d_ms = statistics.median(float(v) for v in groups["A"]["d_us_mean"]) / 1000
        chain = sum(int(v) for v in b["f_open.open_chain"])
        n = sum(int(v) for v in b["trials"])
        print(f"B derived | open_chain fraction {chain}/{n} = {chain / n:.3f} | model E[r]/1000 ms = "
              f"({200 + d_ms:.3f}/2)/1000 = {(200 + d_ms) / 2 / 1000:.3f}")
    modes = {label: keys for label, keys in groups.items() if label.startswith("C-")}
    if modes:
        base = statistics.median(float(v) for v in modes["C-cpu1+spin2"]["d_us_med"])
        for label, k in modes.items():
            cpu = [float(v) for v in k["cpu_us"]]
            wait_us = [float(v) * 1000 for v in k["waited_ms"]]
            wakes = [float(v) for v in k["voluntary"]]
            slices = [float(v) + 1 for v in k["timeouts"]]
            d_med = statistics.median(float(v) for v in k["d_us_med"])
            print(f"{label} derived | cpu share % med-runs {med_runs([100 * c / w for c, w in zip(cpu, wait_us)], 3)} | "
                  f"cpu_us per wake med-runs {med_runs([c / n for c, n in zip(cpu, wakes)])} | "
                  f"d_us_med minus cpu1+spin2 {d_med - base:.1f}")
            for c in ("cpu1", "cpu2"):
                usage, time = vec(k[c + "_usage"]), vec(k[c + "_time"])
                above, below = vec(k[c + "_above"]), vec(k[c + "_below"])
                per_slice = [statistics.median(u[s] / n for u, n in zip(usage, slices)) for s in range(4)]
                resid = [statistics.median(100 * t[s] / w for t, w in zip(time, wait_us)) for s in range(4)]
                ab = [sum(a[s] for a in above) / max(1, sum(u[s] for u in usage)) * 100 for s in range(4)]
                be = [sum(x[s] for x in below) / max(1, sum(u[s] for u in usage)) * 100 for s in range(4)]
                print(f"{label} {c} med-runs requests/slice " +
                      " ".join(f"{STATES[s]}:{per_slice[s]:.1f}" for s in range(4)) +
                      " | residency % " + " ".join(f"{STATES[s]}:{resid[s]:.1f}" for s in range(4)))
                print(f"{label} {c} total above % of requests " +
                      " ".join(f"{STATES[s]}:{ab[s]:.0f}" for s in range(4)) +
                      " | below % " + " ".join(f"{STATES[s]}:{be[s]:.0f}" for s in range(4)))
```

</details>

<details>
<summary>Code (deadlines.py)</summary>

```python
# Reads the waiter's FUTEX_WAIT_BITSET lines of an strace -T log and prints
# the step between consecutive absolute deadlines minus 200 ms, and the time
# each timed-out wait spent in the kernel.
# Run: grep ... trace.txt | python3 deadlines.py
import re
import statistics
import sys

deadline, spent = [], []
for line in sys.stdin:
    m = re.search(r"tv_sec=(\d+), tv_nsec=(\d+)", line)
    deadline.append(int(m.group(1)) * 10**9 + int(m.group(2)))
    if "ETIMEDOUT" in line:
        spent.append(float(re.search(r"<([\d.]+)>$", line.strip()).group(1)) * 1e6)
step = [(b - a) / 1000 - 200000 for a, b in zip(deadline, deadline[1:])]
print(f"waits {len(deadline)} steps {len(step)} first3_d_us {' '.join(f'{s:.1f}' for s in step[:3])}")
print(f"d_us min {min(step):.1f} med {statistics.median(step):.1f} max {max(step):.1f}")
print(f"timedout_wait_us min {min(spent):.1f} med {statistics.median(spent):.1f} max {max(spent):.1f}")
```

</details>

<details>
<summary>Code (switches.py)</summary>

```python
# Reads one thread's lines of an strace log and counts the syscalls between
# the two reads of /proc/thread-self/status (the before/after snapshots of
# its context-switch counters), then predicts the voluntary switches under
# ptrace: one per syscall-entry and syscall-exit stop, plus one per futex
# wait that slept. Run: grep "^$tid " trace.txt | python3 switches.py
import sys

lines = [line.split(None, 1)[1] for line in sys.stdin]
opens = [i for i, s in enumerate(lines) if '"/proc/thread-self/status"' in s]
reads = [next(i for i in range(o + 1, len(lines)) if lines[i].startswith("read(")) for o in opens]
between = [s for s in lines[reads[0] + 1:reads[1]] if not s.startswith("<...")]
waits = [s for s in between if "FUTEX_WAIT_BITSET" in s]
names = {}
for s in between:
    name = s.split("(")[0]
    names[name] = names.get(name, 0) + 1
print("syscalls between the two status reads", len(between), names)
print(f"futex waits that slept {len(waits)}")
print(f"predicted voluntary = 1 + 2 x {len(between)} + 1 + {len(waits)} = {2 + 2 * len(between) + len(waits)}")
```

</details>

<details>
<summary>Code (run_c.sh)</summary>

```bash
#!/bin/bash
# Part C without strace, 7 runs of 4 modes, interleaved: threads not pinned
# (free), all threads on CPU 1 (cpu1), the same with a busy loop on CPU 3, a
# different P-core (cpu1+spin3), or on CPU 2, the SMT sibling of CPU 1
# (cpu1+spin2). Run: bash run_c.sh
: > c_runs.txt
echo "smt_siblings cpu1 $(cat /sys/devices/system/cpu/cpu1/topology/thread_siblings_list)" \
    "cpu3 $(cat /sys/devices/system/cpu/cpu3/topology/thread_siblings_list)"
echo "cpuidle $(cat /sys/devices/system/cpu/cpuidle/current_driver) $(cat /sys/devices/system/cpu/cpuidle/current_governor_ro)"
for s in /sys/devices/system/cpu/cpu1/cpuidle/state*; do
    echo "${s##*/} $(cat "$s/name") latency_us $(cat "$s/latency") residency_us $(cat "$s/residency")"
done
echo "loadavg before $(cut -d' ' -f1-3 /proc/loadavg) avail_mib $(free -m | awk '/^Mem/ {print $7}')"
part_c() {
    echo "C-$1 $(flock /tmp/lab.lock "${@:2}" ./prompt_lab c | grep '^C' | sed 's/^C //' | paste -sd' ')" | tee -a c_runs.txt
}
for run in 1 2 3 4 5 6 7; do
    part_c free
    part_c cpu1 taskset -c 1
    taskset -c 3 bash -c 'while :; do :; done' &
    spin=$!
    part_c cpu1+spin3 taskset -c 1
    kill "$spin"
    taskset -c 2 bash -c 'while :; do :; done' &
    spin=$!
    part_c cpu1+spin2 taskset -c 1
    kill "$spin"
done
echo "loadavg after $(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Output</summary>

```bash
grep PRETTY_NAME /etc/os-release
# -> PRETTY_NAME="Ubuntu 22.04.5 LTS"
uname -r
# -> 6.8.0-40-generic
ldd --version | head -1
# -> ldd (Ubuntu GLIBC 2.35-0ubuntu3.20) 2.35
g++ --version | head -1
# -> g++ (Ubuntu 11.4.0-1ubuntu1~22.04.5) 11.4.0
grep -m1 'model name' /proc/cpuinfo
# -> model name	: Intel(R) Core(TM) Ultra 7 165H
nproc
# -> 22
lab=$(mktemp -d)
mkdir "$lab/TransferFiles"
cp code/mdd/transfer_prompt.h "$lab/TransferFiles/"
cd "$lab"
# the Code blocks above are saved in $lab under their names
md5sum TransferFiles/transfer_prompt.h
# -> 6c2ac62da5021625bced84824563b74a  TransferFiles/transfer_prompt.h
curl -sSfLO https://raw.githubusercontent.com/dropbox/json11/2df9473fb3605980db55ecddf34392a2e832ad35/json11.hpp
curl -sSfLO https://raw.githubusercontent.com/dropbox/json11/2df9473fb3605980db55ecddf34392a2e832ad35/json11.cpp
md5sum json11.hpp json11.cpp
# -> cfdf0537f0defbff5e676de5f154bd32  json11.hpp
# -> eff2a130528001d43c7f1c5768283aa5  json11.cpp
g++ -std=c++17 -O2 -Wall -Wextra -pthread prompt_lab.cpp json11.cpp -o prompt_lab
bash run.sh
# -> ac_online 1 timer_slack_ns 50000
# ->      22 powersave
# ->      22 balance_performance
# -> loadavg before 3.56 3.72 3.77
# -> run 1 avail_mib 2666 loadavg 3.56 3.72 3.77
# -> A slices=1224 d_us_mean=111.4 d_us_min=28.5 d_us_p10=70.4 d_us_med=87.1 d_us_p90=189.2 d_us_max=405.8
# -> A trials=200 max_open=1 handoffs=600 gap_us_min=15.7 gap_us_med=97.8 gap_us_p90=141.9 gap_us_max=257.6 free=0
# -> A pred_ok=195/195 amb=5 amb_pred_ok=5/5 obs_ok=199/199 obs_amb=1 obs_amb_ok=1/1 fresh=0 obs_miss_fresh=0
# -> A fifo=87/200 orders 123:87 132:29 213:18 231:27 312:28 321:11
# -> B trials=200 max_open=1 queued_asked=0 notice_ms_min=13.5 notice_ms_med=455.0 notice_ms_max=999.5
# -> B f_open slice=178 open_chain=22 other=0 amb=3 agree=197/197
# -> B f_open slice_ms_min=0.1 slice_ms_p10=19.3 slice_ms_med=91.6 slice_ms_p90=175.9 slice_ms_max=199.6 err_us_min=-209.3 err_us_p10=-144.1 err_us_med=-40.6 err_us_p90=289.8 err_us_max=767.4 c_us_med=8.9 c_us_max=22.5
# -> B f_open chain_ms_min=13.6 chain_ms_med=71.9 chain_ms_max=175.3 chain_gap_us_min=13.3 chain_gap_us_med=120.2 chain_gap_us_max=163.6
# -> B f_mutex chain=200/200 handoff_us_min=7.7 handoff_us_med=97.6 handoff_us_max=184.2 delay_ms_min=0.2 delay_ms_med=84.8 delay_ms_max=199.7
# -> B u_mutex chain=400/400 handoff_us_min=5.7 handoff_us_med=86.5 handoff_us_max=536.2 end_us_med=9.7 end_us_max=134.5 delay_ms_min=13.6 delay_ms_med=455.1 delay_ms_max=999.6
# -> run 2 avail_mib 2694 loadavg 2.55 2.94 3.36
# -> A slices=1075 d_us_mean=149.3 d_us_min=34.4 d_us_p10=69.9 d_us_med=89.5 d_us_p90=318.4 d_us_max=15527.9
# -> A trials=200 max_open=1 handoffs=600 gap_us_min=12.3 gap_us_med=103.0 gap_us_p90=145.7 gap_us_max=456.3 free=0
# -> A pred_ok=195/195 amb=5 amb_pred_ok=5/5 obs_ok=199/199 obs_amb=1 obs_amb_ok=1/1 fresh=0 obs_miss_fresh=0
# -> A fifo=87/200 orders 123:87 132:28 213:15 231:27 312:31 321:12
# -> B trials=200 max_open=1 queued_asked=0 notice_ms_min=3.7 notice_ms_med=531.1 notice_ms_max=1000.0
# -> B f_open slice=177 open_chain=23 other=0 amb=3 agree=197/197
# -> B f_open slice_ms_min=0.6 slice_ms_p10=23.2 slice_ms_med=99.0 slice_ms_p90=179.4 slice_ms_max=200.0 err_us_min=-567.7 err_us_p10=-381.4 err_us_med=-203.5 err_us_p90=-51.7 err_us_max=313.3 c_us_med=8.4 c_us_max=82.5
# -> B f_open chain_ms_min=3.9 chain_ms_med=83.8 chain_ms_max=168.0 chain_gap_us_min=16.5 chain_gap_us_med=102.8 chain_gap_us_max=173.2
# -> B f_mutex chain=200/200 handoff_us_min=5.5 handoff_us_med=84.4 handoff_us_max=244.1 delay_ms_min=0.6 delay_ms_med=98.6 delay_ms_max=200.0
# -> B u_mutex chain=400/400 handoff_us_min=3.8 handoff_us_med=83.9 handoff_us_max=190.6 end_us_med=9.4 end_us_max=52.5 delay_ms_min=3.9 delay_ms_med=531.2 delay_ms_max=1000.1
# -> run 3 avail_mib 2295 loadavg 4.63 4.21 3.77
# -> A slices=1270 d_us_mean=98.3 d_us_min=33.3 d_us_p10=69.3 d_us_med=85.7 d_us_p90=131.2 d_us_max=394.4
# -> A trials=200 max_open=1 handoffs=600 gap_us_min=15.7 gap_us_med=102.3 gap_us_p90=143.4 gap_us_max=207.1 free=0
# -> A pred_ok=193/193 amb=7 amb_pred_ok=7/7 obs_ok=200/200 obs_amb=0 obs_amb_ok=0/0 fresh=0 obs_miss_fresh=0
# -> A fifo=89/200 orders 123:89 132:22 213:18 231:31 312:29 321:11
# -> B trials=200 max_open=1 queued_asked=0 notice_ms_min=11.2 notice_ms_med=504.6 notice_ms_max=997.4
# -> B f_open slice=178 open_chain=22 other=0 amb=4 agree=196/196
# -> B f_open slice_ms_min=0.7 slice_ms_p10=15.5 slice_ms_med=100.6 slice_ms_p90=180.2 slice_ms_max=198.9 err_us_min=-164.1 err_us_p10=-93.9 err_us_med=-22.2 err_us_p90=192.2 err_us_max=542.9 c_us_med=9.2 c_us_max=35.6
# -> B f_open chain_ms_min=11.3 chain_ms_med=107.0 chain_ms_max=179.7 chain_gap_us_min=15.3 chain_gap_us_med=78.9 chain_gap_us_max=178.4
# -> B f_mutex chain=200/200 handoff_us_min=6.7 handoff_us_med=91.3 handoff_us_max=199.8 delay_ms_min=0.7 delay_ms_med=101.4 delay_ms_max=198.9
# -> B u_mutex chain=400/400 handoff_us_min=5.6 handoff_us_med=80.3 handoff_us_max=171.7 end_us_med=9.3 end_us_max=220.7 delay_ms_min=11.3 delay_ms_med=504.6 delay_ms_max=997.6
# -> run 4 avail_mib 3192 loadavg 3.41 3.53 3.61
# -> A slices=1227 d_us_mean=92.9 d_us_min=32.4 d_us_p10=70.2 d_us_med=84.3 d_us_p90=118.4 d_us_max=397.2
# -> A trials=200 max_open=1 handoffs=599 gap_us_min=17.5 gap_us_med=102.4 gap_us_p90=144.5 gap_us_max=295.6 free=1
# -> A pred_ok=189/189 amb=11 amb_pred_ok=11/11 obs_ok=200/200 obs_amb=0 obs_amb_ok=0/0 fresh=0 obs_miss_fresh=0
# -> A fifo=80/200 orders 123:80 132:26 213:21 231:32 312:31 321:10
# -> B trials=200 max_open=1 queued_asked=0 notice_ms_min=7.8 notice_ms_med=483.5 notice_ms_max=999.7
# -> B f_open slice=165 open_chain=35 other=0 amb=1 agree=199/199
# -> B f_open slice_ms_min=0.4 slice_ms_p10=18.6 slice_ms_med=98.0 slice_ms_p90=178.4 slice_ms_max=198.0 err_us_min=-161.2 err_us_p10=-57.5 err_us_med=0.6 err_us_p90=203.3 err_us_max=483.3 c_us_med=8.7 c_us_max=15.3
# -> B f_open chain_ms_min=7.9 chain_ms_med=65.6 chain_ms_max=173.1 chain_gap_us_min=17.5 chain_gap_us_med=115.7 chain_gap_us_max=172.4
# -> B f_mutex chain=200/200 handoff_us_min=7.4 handoff_us_med=95.3 handoff_us_max=194.5 delay_ms_min=0.5 delay_ms_med=86.8 delay_ms_max=198.1
# -> B u_mutex chain=400/400 handoff_us_min=5.6 handoff_us_med=81.6 handoff_us_max=211.6 end_us_med=9.0 end_us_max=51.4 delay_ms_min=7.9 delay_ms_med=483.6 delay_ms_max=999.8
# -> run 5 avail_mib 2383 loadavg 2.87 2.95 3.24
# -> A slices=1245 d_us_mean=104.8 d_us_min=30.2 d_us_p10=70.3 d_us_med=87.1 d_us_p90=146.1 d_us_max=346.7
# -> A trials=200 max_open=1 handoffs=600 gap_us_min=12.7 gap_us_med=106.5 gap_us_p90=143.8 gap_us_max=194.6 free=0
# -> A pred_ok=190/190 amb=10 amb_pred_ok=10/10 obs_ok=200/200 obs_amb=0 obs_amb_ok=0/0 fresh=0 obs_miss_fresh=0
# -> A fifo=93/200 orders 123:93 132:23 213:16 231:34 312:29 321:5
# -> B trials=200 max_open=1 queued_asked=0 notice_ms_min=8.5 notice_ms_med=534.6 notice_ms_max=999.5
# -> B f_open slice=177 open_chain=23 other=0 amb=1 agree=199/199
# -> B f_open slice_ms_min=2.4 slice_ms_p10=14.1 slice_ms_med=90.5 slice_ms_p90=177.8 slice_ms_max=199.6 err_us_min=-180.9 err_us_p10=-111.4 err_us_med=-34.4 err_us_p90=102.7 err_us_max=453.6 c_us_med=8.3 c_us_max=32.7
# -> B f_open chain_ms_min=8.7 chain_ms_med=81.6 chain_ms_max=175.5 chain_gap_us_min=16.2 chain_gap_us_med=116.4 chain_gap_us_max=170.3
# -> B f_mutex chain=200/200 handoff_us_min=7.3 handoff_us_med=90.8 handoff_us_max=173.1 delay_ms_min=2.6 delay_ms_med=90.6 delay_ms_max=199.7
# -> B u_mutex chain=400/400 handoff_us_min=4.7 handoff_us_med=81.4 handoff_us_max=187.2 end_us_med=9.3 end_us_max=45.9 delay_ms_min=8.7 delay_ms_med=534.7 delay_ms_max=999.7
# -> run 6 avail_mib 2440 loadavg 3.36 3.48 3.40
# -> A slices=1178 d_us_mean=90.6 d_us_min=34.0 d_us_p10=71.0 d_us_med=85.1 d_us_p90=110.6 d_us_max=327.1
# -> A trials=200 max_open=1 handoffs=600 gap_us_min=17.4 gap_us_med=95.0 gap_us_p90=139.1 gap_us_max=324.6 free=0
# -> A pred_ok=190/190 amb=10 amb_pred_ok=10/10 obs_ok=199/199 obs_amb=1 obs_amb_ok=1/1 fresh=0 obs_miss_fresh=0
# -> A fifo=95/200 orders 123:95 132:22 213:11 231:30 312:33 321:9
# -> B trials=200 max_open=1 queued_asked=0 notice_ms_min=4.1 notice_ms_med=514.5 notice_ms_max=994.1
# -> B f_open slice=180 open_chain=20 other=0 amb=2 agree=198/198
# -> B f_open slice_ms_min=0.5 slice_ms_p10=14.9 slice_ms_med=88.0 slice_ms_p90=173.1 slice_ms_max=199.2 err_us_min=-90.1 err_us_p10=-41.6 err_us_med=14.2 err_us_p90=209.7 err_us_max=494.8 c_us_med=8.9 c_us_max=42.6
# -> B f_open chain_ms_min=4.2 chain_ms_med=91.3 chain_ms_max=170.4 chain_gap_us_min=13.4 chain_gap_us_med=91.4 chain_gap_us_max=160.3
# -> B f_mutex chain=200/200 handoff_us_min=6.4 handoff_us_med=87.7 handoff_us_max=192.6 delay_ms_min=0.6 delay_ms_med=88.1 delay_ms_max=199.4
# -> B u_mutex chain=400/400 handoff_us_min=5.4 handoff_us_med=79.3 handoff_us_max=188.3 end_us_med=9.2 end_us_max=23.7 delay_ms_min=4.3 delay_ms_med=514.6 delay_ms_max=994.3
# -> run 7 avail_mib 2834 loadavg 3.72 3.23 3.25
# -> A slices=1206 d_us_mean=92.8 d_us_min=30.1 d_us_p10=69.6 d_us_med=84.9 d_us_p90=116.6 d_us_max=362.8
# -> A trials=200 max_open=1 handoffs=600 gap_us_min=16.5 gap_us_med=101.9 gap_us_p90=143.4 gap_us_max=213.4 free=0
# -> A pred_ok=192/192 amb=8 amb_pred_ok=8/8 obs_ok=200/200 obs_amb=0 obs_amb_ok=0/0 fresh=0 obs_miss_fresh=0
# -> A fifo=92/200 orders 123:92 132:23 213:15 231:27 312:33 321:10
# -> B trials=200 max_open=1 queued_asked=0 notice_ms_min=9.2 notice_ms_med=543.6 notice_ms_max=999.6
# -> B f_open slice=179 open_chain=21 other=0 amb=3 agree=197/197
# -> B f_open slice_ms_min=1.4 slice_ms_p10=28.4 slice_ms_med=108.1 slice_ms_p90=183.0 slice_ms_max=199.6 err_us_min=-211.3 err_us_p10=-46.2 err_us_med=9.9 err_us_p90=164.4 err_us_max=685.1 c_us_med=8.6 c_us_max=47.7
# -> B f_open chain_ms_min=9.3 chain_ms_med=64.7 chain_ms_max=184.4 chain_gap_us_min=16.2 chain_gap_us_med=105.5 chain_gap_us_max=140.3
# -> B f_mutex chain=200/200 handoff_us_min=6.8 handoff_us_med=91.4 handoff_us_max=222.8 delay_ms_min=1.4 delay_ms_med=102.0 delay_ms_max=199.7
# -> B u_mutex chain=400/400 handoff_us_min=-6.7 handoff_us_med=87.1 handoff_us_max=198.9 end_us_med=9.0 end_us_max=54.7 delay_ms_min=9.3 delay_ms_med=543.7 delay_ms_max=999.7
# -> loadavg after 2.94 3.51 3.50
python3 summary.py runs.txt
# -> A runs 7
# -> A | slices total 8425 | d_us_mean med-runs 98.3 [90.6, 149.3] | d_us_min min-all 28.5
# -> A | d_us_p10 med-runs 70.2 [69.3, 71.0] | d_us_med med-runs 85.7 [84.3, 89.5] | d_us_p90 med-runs 131.2 [110.6, 318.4]
# -> A | d_us_max max-all 15527.9 | trials total 1400 | max_open max-all 1.0
# -> A | handoffs total 4199 | gap_us_min min-all 12.3 | gap_us_med med-runs 102.3 [95.0, 106.5]
# -> A | gap_us_p90 med-runs 143.4 [139.1, 145.7] | gap_us_max max-all 456.3 | free total 1
# -> A | pred_ok total 1344/1344 | amb total 56 | amb_pred_ok total 56/56
# -> A | obs_ok total 1397/1397 | obs_amb total 3 | obs_amb_ok total 3/3
# -> A | fresh total 0 | obs_miss_fresh total 0 | fifo total 623/1400
# -> A | orders total 123:623 132:173 213:114 231:208 312:214 321:68
# -> B runs 7
# -> B | trials total 1400 | max_open max-all 1.0 | queued_asked total 0
# -> B | notice_ms_min min-all 3.7 | notice_ms_med med-runs 514.5 [455.0, 543.6] | notice_ms_max max-all 1000.0
# -> B | f_open.slice total 1234 | f_open.open_chain total 166 | f_open.other total 0
# -> B | f_open.amb total 17 | f_open.agree total 1383/1383 | f_open.slice_ms_min min-all 0.1
# -> B | f_open.slice_ms_p10 med-runs 18.6 [14.1, 28.4] | f_open.slice_ms_med med-runs 98.0 [88.0, 108.1] | f_open.slice_ms_p90 med-runs 178.4 [173.1, 183.0]
# -> B | f_open.slice_ms_max max-all 200.0 | f_open.err_us_min min-all -567.7 | f_open.err_us_p10 med-runs -93.9 [-381.4, -41.6]
# -> B | f_open.err_us_med med-runs -22.2 [-203.5, 14.2] | f_open.err_us_p90 med-runs 192.2 [-51.7, 289.8] | f_open.err_us_max max-all 767.4
# -> B | f_open.c_us_med med-runs 8.7 [8.3, 9.2] | f_open.c_us_max max-all 82.5 | f_open.chain_ms_min min-all 3.9
# -> B | f_open.chain_ms_med med-runs 81.6 [64.7, 107.0] | f_open.chain_ms_max max-all 184.4 | f_open.chain_gap_us_min min-all 13.3
# -> B | f_open.chain_gap_us_med med-runs 105.5 [78.9, 120.2] | f_open.chain_gap_us_max max-all 178.4 | f_mutex.chain total 1400/1400
# -> B | f_mutex.handoff_us_min min-all 5.5 | f_mutex.handoff_us_med med-runs 91.3 [84.4, 97.6] | f_mutex.handoff_us_max max-all 244.1
# -> B | f_mutex.delay_ms_min min-all 0.2 | f_mutex.delay_ms_med med-runs 90.6 [84.8, 102.0] | f_mutex.delay_ms_max max-all 200.0
# -> B | u_mutex.chain total 2800/2800 | u_mutex.handoff_us_min min-all -6.7 | u_mutex.handoff_us_med med-runs 81.6 [79.3, 87.1]
# -> B | u_mutex.handoff_us_max max-all 536.2 | u_mutex.end_us_med med-runs 9.3 [9.0, 9.7] | u_mutex.end_us_max max-all 220.7
# -> B | u_mutex.delay_ms_min min-all 3.9 | u_mutex.delay_ms_med med-runs 514.6 [455.1, 543.7] | u_mutex.delay_ms_max max-all 1000.1
# -> B derived | open_chain fraction 166/1400 = 0.119 | model E[r]/1000 ms = (200.098/2)/1000 = 0.100
flock /tmp/lab.lock strace -f -qq -T -o trace.txt ./prompt_lab c | tee c_strace.txt
# -> waiter_tid 1523634
# -> C max_open=1 waited_ms=9995.3 timeouts=49 d_us_min=145.8 d_us_p10=254.9 d_us_med=331.0 d_us_p90=414.4 d_us_max=482.2
# -> C cpu_us=2195.5 voluntary=166 involuntary=1
# -> C cpu1_usage=9/1716/1212/3819 cpu1_time=149/338853/688635/8240015 cpu1_above=0/13/490/1941 cpu1_below=6/264/0/0
# -> C cpu2_usage=13/1025/1199/3501 cpu2_time=780/233957/795313/8321266 cpu2_above=0/6/299/1703 cpu2_below=12/176/6/0
tid=$(awk '/waiter_tid/ {print $2}' c_strace.txt)
grep "^$tid " trace.txt | grep -c FUTEX_WAIT_BITSET
# -> 50
grep "^$tid " trace.txt | grep -c ETIMEDOUT
# -> 49
grep "^$tid " trace.txt | grep FUTEX_WAIT_BITSET | head -3
# -> 1523634 futex(0x7ffc7313f260, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=54915, tv_nsec=574338135}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out) <0.200122>
# -> 1523634 futex(0x7ffc7313f260, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=54915, tv_nsec=774704067}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out) <0.200047>
# -> 1523634 futex(0x7ffc7313f260, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=54915, tv_nsec=975129183}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out) <0.200004>
grep "^$tid " trace.txt | grep futex | tail -4
# -> 1523634 futex(0x7ffc7313f260, FUTEX_WAIT_BITSET_PRIVATE, 2, {tv_sec=54925, tv_nsec=390727601}, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 1523634 <... futex resumed>)            = 0 <0.178644>
# -> 1523634 futex(0x7ffc7313f260, FUTEX_WAKE_PRIVATE, 1 <unfinished ...>
# -> 1523634 <... futex resumed>)            = 0 <0.000203>
grep "^$tid " trace.txt | grep FUTEX_WAIT_BITSET | python3 deadlines.py
# -> waits 50 steps 49 first3_d_us 365.9 425.1 377.6
# -> d_us min 145.7 med 331.0 max 482.2
# -> timedout_wait_us min 199895.0 med 200039.0 max 200154.0
grep -v "^$tid " trace.txt | grep futex
# -> 1523627 futex(0x767f6e600910, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 1523633, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 1523633 futex(0x7ffc7313f260, FUTEX_WAKE_PRIVATE, 1 <unfinished ...>
# -> 1523633 <... futex resumed>)            = 1 <0.000217>
# -> 1523627 <... futex resumed>)            = 0 <10.071116>
# -> 1523627 futex(0x767f6dc00910, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 1523634, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 1523627 <... futex resumed>)            = 0 <0.008159>
grep 2147483647 trace.txt
# -> 1523634 futex(0x767f6ec0a77c, FUTEX_WAKE_PRIVATE, 2147483647) = 0 <0.000006>
# -> 1523634 futex(0x767f6ec0a788, FUTEX_WAKE_PRIVATE, 2147483647) = 0 <0.000006>
grep "^$tid " trace.txt | python3 switches.py
# -> syscalls between the two status reads 57 {'read': 2, 'close': 2, 'futex': 51, 'openat': 2}
# -> futex waits that slept 50
# -> predicted voluntary = 1 + 2 x 57 + 1 + 50 = 166
bash run_c.sh
# -> smt_siblings cpu1 1-2 cpu3 3-4
# -> cpuidle intel_idle menu
# -> state0 POLL latency_us 0 residency_us 0
# -> state1 C1E latency_us 1 residency_us 1
# -> state2 C6 latency_us 140 residency_us 420
# -> state3 C10 latency_us 310 residency_us 930
# -> loadavg before 2.88 3.48 3.49 avail_mib 2338
# -> C-free max_open=1 waited_ms=10000.1 timeouts=49 d_us_min=62.2 d_us_p10=74.4 d_us_med=88.4 d_us_p90=320.2 d_us_max=590.8 cpu_us=2258.8 voluntary=50 involuntary=1 cpu1_usage=0/1545/983/2587 cpu1_time=0/332819/597727/8496335 cpu1_above=0/2/344/1109 cpu1_below=0/249/2/0 cpu2_usage=0/712/674/2739 cpu2_time=0/151791/454606/8954413 cpu2_above=0/2/133/1179 cpu2_below=0/88/5/0
# -> C-cpu1 max_open=1 waited_ms=9999.6 timeouts=49 d_us_min=35.7 d_us_p10=64.4 d_us_med=73.6 d_us_p90=302.9 d_us_max=2169.2 cpu_us=1449.0 voluntary=50 involuntary=0 cpu1_usage=0/840/644/2388 cpu1_time=0/138534/418388/8866642 cpu1_above=0/1/209/1055 cpu1_below=0/94/3/0 cpu2_usage=0/844/829/2420 cpu2_time=0/188913/537638/8727893 cpu2_above=0/0/183/1047 cpu2_below=0/97/10/0
# -> C-cpu1+spin3 max_open=1 waited_ms=9999.7 timeouts=49 d_us_min=28.5 d_us_p10=61.8 d_us_med=67.7 d_us_p90=76.6 d_us_max=101.3 cpu_us=1406.4 voluntary=50 involuntary=0 cpu1_usage=2/2545/1025/3041 cpu1_time=76/272141/640964/8271595 cpu1_above=0/16/356/1515 cpu1_below=2/189/1/0 cpu2_usage=45/959/883/3027 cpu2_time=193/223278/558024/8716594 cpu2_above=0/6/245/1472 cpu2_below=21/167/0/0
# -> C-cpu1+spin2 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=55.1 d_us_p10=56.6 d_us_med=59.9 d_us_p90=66.2 d_us_max=71.1 cpu_us=788.7 voluntary=50 involuntary=0 cpu1_usage=4/3451/2076/16085 cpu1_time=202/684960/759387/8449746 cpu1_above=0/16/1287/13648 cpu1_below=4/400/0/0 cpu2_usage=0/0/0/0 cpu2_time=0/0/0/0 cpu2_above=0/0/0/0 cpu2_below=0/0/0/0
# -> C-free max_open=1 waited_ms=9999.6 timeouts=49 d_us_min=61.5 d_us_p10=67.3 d_us_med=75.4 d_us_p90=83.3 d_us_max=247.5 cpu_us=1333.6 voluntary=50 involuntary=0 cpu1_usage=11/1464/1179/3617 cpu1_time=594/241997/694446/8050956 cpu1_above=0/11/434/1938 cpu1_below=11/159/2/0 cpu2_usage=5/1149/1220/3453 cpu2_time=78/274501/773030/8110760 cpu2_above=0/4/352/1624 cpu2_below=3/210/1/0
# -> C-cpu1 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=21.6 d_us_p10=62.2 d_us_med=65.0 d_us_p90=75.1 d_us_max=969.1 cpu_us=1304.2 voluntary=50 involuntary=0 cpu1_usage=2/2413/2206/4649 cpu1_time=68/485188/1283754/7310865 cpu1_above=0/7/825/2521 cpu1_below=2/334/0/0 cpu2_usage=8/4267/4328/4204 cpu2_time=421/890937/2828706/5228837 cpu2_above=0/2/1372/2701 cpu2_below=8/699/1/0
# -> C-cpu1+spin3 max_open=1 waited_ms=10001.1 timeouts=49 d_us_min=33.4 d_us_p10=61.6 d_us_med=63.9 d_us_p90=67.1 d_us_max=1109.1 cpu_us=900.0 voluntary=50 involuntary=0 cpu1_usage=6/1611/1817/3395 cpu1_time=288/354994/1166735/7896367 cpu1_above=0/2/573/1528 cpu1_below=6/277/0/0 cpu2_usage=4/2621/3102/4677 cpu2_time=263/536187/2101272/6499885 cpu2_above=0/1/884/3113 cpu2_below=4/429/0/0
# -> C-cpu1+spin2 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=43.9 d_us_p10=55.8 d_us_med=59.5 d_us_p90=65.0 d_us_max=68.4 cpu_us=897.2 voluntary=50 involuntary=0 cpu1_usage=3/2952/2161/15320 cpu1_time=140/669124/820826/8427255 cpu1_above=0/40/1307/12833 cpu1_below=3/420/0/0 cpu2_usage=0/0/0/0 cpu2_time=0/0/0/0 cpu2_above=0/0/0/0 cpu2_below=0/0/0/0
# -> C-free max_open=1 waited_ms=9999.6 timeouts=49 d_us_min=65.0 d_us_p10=69.4 d_us_med=85.4 d_us_p90=111.5 d_us_max=165.0 cpu_us=2008.7 voluntary=50 involuntary=0 cpu1_usage=5/2114/1545/3118 cpu1_time=161/401062/968645/8159163 cpu1_above=0/2/511/1335 cpu1_below=5/299/2/0 cpu2_usage=1/810/2553/2241 cpu2_time=78/166594/2174535/7400122 cpu2_above=0/0/331/1092 cpu2_below=1/85/9/0
# -> C-cpu1 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=61.4 d_us_p10=62.8 d_us_med=67.0 d_us_p90=77.9 d_us_max=283.3 cpu_us=1152.7 voluntary=50 involuntary=0 cpu1_usage=2/1482/1628/2587 cpu1_time=103/311333/1060671/8037129 cpu1_above=0/4/519/1039 cpu1_below=2/242/3/0 cpu2_usage=1/727/2228/2232 cpu2_time=80/166592/1905988/7686240 cpu2_above=0/1/277/1083 cpu2_below=1/87/8/0
# -> C-cpu1+spin3 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=62.4 d_us_p10=65.1 d_us_med=70.0 d_us_p90=78.4 d_us_max=2073.7 cpu_us=1209.9 voluntary=50 involuntary=0 cpu1_usage=2/1241/1395/2855 cpu1_time=67/252074/930645/8179296 cpu1_above=0/9/412/1207 cpu1_below=2/175/0/0 cpu2_usage=0/1001/2430/2377 cpu2_time=0/211906/2023338/7360176 cpu2_above=0/3/347/1147 cpu2_below=0/163/0/0
# -> C-cpu1+spin2 max_open=1 waited_ms=9999.7 timeouts=49 d_us_min=54.6 d_us_p10=55.1 d_us_med=59.5 d_us_p90=66.8 d_us_max=72.5 cpu_us=1021.8 voluntary=50 involuntary=0 cpu1_usage=7/1504/1109/16282 cpu1_time=407/333894/424720/9152089 cpu1_above=0/9/672/13651 cpu1_below=7/197/0/0 cpu2_usage=0/0/0/0 cpu2_time=0/0/0/0 cpu2_above=0/0/0/0 cpu2_below=0/0/0/0
# -> C-free max_open=1 waited_ms=9999.6 timeouts=49 d_us_min=68.2 d_us_p10=74.7 d_us_med=85.0 d_us_p90=97.6 d_us_max=188.1 cpu_us=1831.8 voluntary=50 involuntary=0 cpu1_usage=0/786/906/2472 cpu1_time=0/170580/605640/8807381 cpu1_above=0/4/266/990 cpu1_below=0/114/0/0 cpu2_usage=3/949/1921/2192 cpu2_time=171/201524/1576556/7924361 cpu2_above=0/0/288/1127 cpu2_below=3/139/14/0
# -> C-cpu1 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=61.0 d_us_p10=62.3 d_us_med=69.9 d_us_p90=105.6 d_us_max=3263.9 cpu_us=1186.2 voluntary=50 involuntary=0 cpu1_usage=6/1662/1368/3194 cpu1_time=422/318135/878558/8169824 cpu1_above=0/12/419/1382 cpu1_below=6/220/2/0 cpu2_usage=3/930/2522/2264 cpu2_time=219/191396/2098780/7389035 cpu2_above=0/1/331/1159 cpu2_below=3/132/12/0
# -> C-cpu1+spin3 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=57.5 d_us_p10=62.1 d_us_med=67.9 d_us_p90=72.7 d_us_max=2700.1 cpu_us=1129.8 voluntary=50 involuntary=0 cpu1_usage=3/1641/1974/2827 cpu1_time=40/316643/1316017/7590640 cpu1_above=0/6/600/1260 cpu1_below=3/241/0/0 cpu2_usage=0/1296/2432/2896 cpu2_time=0/269088/1884173/7383592 cpu2_above=0/8/456/1499 cpu2_below=0/202/0/0
# -> C-cpu1+spin2 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=43.5 d_us_p10=57.0 d_us_med=59.2 d_us_p90=63.0 d_us_max=67.8 cpu_us=857.2 voluntary=50 involuntary=0 cpu1_usage=4/2684/1213/17602 cpu1_time=275/417446/451675/9022483 cpu1_above=0/9/747/15050 cpu1_below=4/227/0/0 cpu2_usage=0/0/0/0 cpu2_time=0/0/0/0 cpu2_above=0/0/0/0 cpu2_below=0/0/0/0
# -> C-free max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=62.4 d_us_p10=64.2 d_us_med=72.8 d_us_p90=81.3 d_us_max=215.6 cpu_us=1463.5 voluntary=50 involuntary=0 cpu1_usage=12/830/740/2664 cpu1_time=656/152264/523016/8842845 cpu1_above=0/2/190/1024 cpu1_below=12/103/4/0 cpu2_usage=14/842/2202/2464 cpu2_time=166/181648/1713331/7767740 cpu2_above=0/1/434/1318 cpu2_below=12/141/24/0
# -> C-cpu1 max_open=1 waited_ms=9999.7 timeouts=49 d_us_min=62.4 d_us_p10=63.4 d_us_med=69.0 d_us_p90=83.2 d_us_max=301.3 cpu_us=1522.1 voluntary=50 involuntary=0 cpu1_usage=20/1171/955/2764 cpu1_time=148/228239/625804/8709321 cpu1_above=0/4/293/1204 cpu1_below=19/166/2/0 cpu2_usage=1/1280/2204/2715 cpu2_time=28/246586/1723942/7545823 cpu2_above=0/3/391/1290 cpu2_below=1/174/7/0
# -> C-cpu1+spin3 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=60.3 d_us_p10=64.5 d_us_med=69.1 d_us_p90=80.1 d_us_max=3288.2 cpu_us=1410.2 voluntary=50 involuntary=0 cpu1_usage=3/2092/2139/2785 cpu1_time=153/440880/1344342/7443729 cpu1_above=0/3/708/1265 cpu1_below=3/329/0/0 cpu2_usage=5/1385/1830/2885 cpu2_time=320/266294/1418967/7902535 cpu2_above=0/1/320/1546 cpu2_below=5/143/2/0
# -> C-cpu1+spin2 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=21.9 d_us_p10=58.3 d_us_med=61.2 d_us_p90=66.1 d_us_max=132.6 cpu_us=817.5 voluntary=50 involuntary=0 cpu1_usage=4/2743/2048/16204 cpu1_time=263/617055/753200/8506798 cpu1_above=0/15/1286/13778 cpu1_below=4/369/0/0 cpu2_usage=0/0/0/0 cpu2_time=0/0/0/0 cpu2_above=0/0/0/0 cpu2_below=0/0/0/0
# -> C-free max_open=1 waited_ms=9999.6 timeouts=49 d_us_min=62.1 d_us_p10=64.9 d_us_med=76.1 d_us_p90=103.9 d_us_max=303.7 cpu_us=1567.6 voluntary=50 involuntary=1 cpu1_usage=17/1528/993/3039 cpu1_time=369/222088/617185/8397685 cpu1_above=0/15/347/1528 cpu1_below=13/168/4/0 cpu2_usage=1/800/1006/2918 cpu2_time=63/200520/676479/8547913 cpu2_above=0/4/271/1206 cpu2_below=1/162/2/0
# -> C-cpu1 max_open=1 waited_ms=9999.7 timeouts=49 d_us_min=62.4 d_us_p10=64.2 d_us_med=71.2 d_us_p90=303.2 d_us_max=3453.9 cpu_us=1506.1 voluntary=50 involuntary=0 cpu1_usage=2/1224/855/2991 cpu1_time=103/231499/492706/8779512 cpu1_above=0/1/332/1383 cpu1_below=2/156/1/0 cpu2_usage=1/574/704/2722 cpu2_time=79/119192/474707/8818370 cpu2_above=0/0/166/1313 cpu2_below=1/74/3/0
# -> C-cpu1+spin3 max_open=1 waited_ms=9996.6 timeouts=49 d_us_min=48.5 d_us_p10=62.8 d_us_med=65.4 d_us_p90=77.7 d_us_max=3298.5 cpu_us=1438.5 voluntary=50 involuntary=0 cpu1_usage=0/1400/1325/3357 cpu1_time=0/279671/835287/8022168 cpu1_above=0/7/421/1676 cpu1_below=0/198/0/0 cpu2_usage=2/932/1208/2897 cpu2_time=95/221323/852694/8247868 cpu2_above=0/1/292/1387 cpu2_below=2/201/1/0
# -> C-cpu1+spin2 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=20.8 d_us_p10=55.7 d_us_med=61.0 d_us_p90=66.7 d_us_max=72.5 cpu_us=988.9 voluntary=50 involuntary=0 cpu1_usage=54/3282/1557/17396 cpu1_time=1693/585111/545674/8706624 cpu1_above=0/21/1007/14944 cpu1_below=51/347/0/0 cpu2_usage=0/0/0/0 cpu2_time=0/0/0/0 cpu2_above=0/0/0/0 cpu2_below=0/0/0/0
# -> C-free max_open=1 waited_ms=9999.5 timeouts=49 d_us_min=62.2 d_us_p10=64.2 d_us_med=83.3 d_us_p90=116.3 d_us_max=301.7 cpu_us=1800.7 voluntary=50 involuntary=1 cpu1_usage=29/2602/2126/3572 cpu1_time=832/520021/1324645/7056151 cpu1_above=0/11/761/1962 cpu1_below=29/402/1/0 cpu2_usage=14/3170/1757/3450 cpu2_time=544/534215/1106010/6682716 cpu2_above=0/15/553/1876 cpu2_below=13/386/3/0
# -> C-cpu1 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=59.8 d_us_p10=62.2 d_us_med=65.3 d_us_p90=350.5 d_us_max=3646.4 cpu_us=1075.9 voluntary=50 involuntary=0 cpu1_usage=49/6695/2389/5515 cpu1_time=1487/880736/1216948/5949913 cpu1_above=0/72/1109/3695 cpu1_below=45/578/0/0 cpu2_usage=84/3748/1730/3479 cpu2_time=2810/566987/982311/3897647 cpu2_above=0/28/680/2264 cpu2_below=74/390/0/0
# -> C-cpu1+spin3 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=61.5 d_us_p10=62.7 d_us_med=68.8 d_us_p90=86.9 d_us_max=2392.7 cpu_us=1301.9 voluntary=50 involuntary=0 cpu1_usage=11/2304/1822/3699 cpu1_time=408/425996/1181854/7206771 cpu1_above=0/10/597/2017 cpu1_below=11/340/1/0 cpu2_usage=17/2470/1698/3711 cpu2_time=390/444833/1068003/7272377 cpu2_above=0/21/526/2084 cpu2_below=10/318/0/0
# -> C-cpu1+spin2 max_open=1 waited_ms=9999.8 timeouts=49 d_us_min=54.7 d_us_p10=55.6 d_us_med=59.6 d_us_p90=64.0 d_us_max=99.1 cpu_us=898.1 voluntary=50 involuntary=0 cpu1_usage=5/2253/1538/15580 cpu1_time=181/480298/578781/8833711 cpu1_above=0/23/945/13075 cpu1_below=4/290/0/0 cpu2_usage=0/0/0/0 cpu2_time=0/0/0/0 cpu2_above=0/0/0/0 cpu2_below=0/0/0/0
# -> loadavg after 3.89 3.52 3.49
python3 summary.py c_runs.txt
# -> C-free runs 7
# -> C-free | max_open max-all 1.0 | waited_ms med-runs 9999.6 [9999.5, 10000.1] | timeouts med-runs 49.0 [49.0, 49.0]
# -> C-free | d_us_min min-all 61.5 | d_us_p10 med-runs 67.3 [64.2, 74.7] | d_us_med med-runs 83.3 [72.8, 88.4]
# -> C-free | d_us_p90 med-runs 103.9 [81.3, 320.2] | d_us_max max-all 590.8 | cpu_us med-runs 1800.7 [1333.6, 2258.8]
# -> C-free | voluntary med-runs 50.0 [50.0, 50.0] | involuntary med-runs 0.0 [0.0, 1.0]
# -> C-cpu1 runs 7
# -> C-cpu1 | max_open max-all 1.0 | waited_ms med-runs 9999.8 [9999.6, 9999.8] | timeouts med-runs 49.0 [49.0, 49.0]
# -> C-cpu1 | d_us_min min-all 21.6 | d_us_p10 med-runs 62.8 [62.2, 64.4] | d_us_med med-runs 69.0 [65.0, 73.6]
# -> C-cpu1 | d_us_p90 med-runs 105.6 [75.1, 350.5] | d_us_max max-all 3646.4 | cpu_us med-runs 1304.2 [1075.9, 1522.1]
# -> C-cpu1 | voluntary med-runs 50.0 [50.0, 50.0] | involuntary med-runs 0.0 [0.0, 0.0]
# -> C-cpu1+spin3 runs 7
# -> C-cpu1+spin3 | max_open max-all 1.0 | waited_ms med-runs 9999.8 [9996.6, 10001.1] | timeouts med-runs 49.0 [49.0, 49.0]
# -> C-cpu1+spin3 | d_us_min min-all 28.5 | d_us_p10 med-runs 62.7 [61.6, 65.1] | d_us_med med-runs 67.9 [63.9, 70.0]
# -> C-cpu1+spin3 | d_us_p90 med-runs 77.7 [67.1, 86.9] | d_us_max max-all 3298.5 | cpu_us med-runs 1301.9 [900.0, 1438.5]
# -> C-cpu1+spin3 | voluntary med-runs 50.0 [50.0, 50.0] | involuntary med-runs 0.0 [0.0, 0.0]
# -> C-cpu1+spin2 runs 7
# -> C-cpu1+spin2 | max_open max-all 1.0 | waited_ms med-runs 9999.8 [9999.7, 9999.8] | timeouts med-runs 49.0 [49.0, 49.0]
# -> C-cpu1+spin2 | d_us_min min-all 20.8 | d_us_p10 med-runs 55.8 [55.1, 58.3] | d_us_med med-runs 59.6 [59.2, 61.2]
# -> C-cpu1+spin2 | d_us_p90 med-runs 66.1 [63.0, 66.8] | d_us_max max-all 132.6 | cpu_us med-runs 897.2 [788.7, 1021.8]
# -> C-cpu1+spin2 | voluntary med-runs 50.0 [50.0, 50.0] | involuntary med-runs 0.0 [0.0, 0.0]
# -> C-free derived | cpu share % med-runs 0.018 [0.013, 0.023] | cpu_us per wake med-runs 36.0 [26.7, 45.2] | d_us_med minus cpu1+spin2 23.7
# -> C-free cpu1 med-runs requests/slice POLL:0.2 C1E:30.6 C6:19.9 C10:60.8 | residency % POLL:0.0 C1E:2.4 C6:6.2 C10:84.0
# -> C-free cpu1 total above % of requests POLL:0 C1E:0 C6:34 C10:47 | below % POLL:95 C1E:14 C6:0 C10:0
# -> C-free cpu2 med-runs requests/slice POLL:0.1 C1E:16.8 C6:35.1 C10:54.8 | residency % POLL:0.0 C1E:2.0 C6:11.1 C10:79.2
# -> C-free cpu2 total above % of requests POLL:0 C1E:0 C6:21 C10:48 | below % POLL:87 C1E:14 C6:1 C10:0
# -> C-cpu1 derived | cpu share % med-runs 0.013 [0.011, 0.015] | cpu_us per wake med-runs 26.1 [21.5, 30.4] | d_us_med minus cpu1+spin2 9.4
# -> C-cpu1 cpu1 med-runs requests/slice POLL:0.0 C1E:29.6 C6:27.4 C10:59.8 | residency % POLL:0.0 C1E:3.1 C6:8.8 C10:81.7
# -> C-cpu1 cpu1 total above % of requests POLL:0 C1E:1 C6:37 C10:51 | below % POLL:94 C1E:12 C6:0 C10:0
# -> C-cpu1 cpu2 med-runs requests/slice POLL:0.0 C1E:18.6 C6:44.1 C10:54.3 | residency % POLL:0.0 C1E:1.9 C6:17.2 C10:75.5
# -> C-cpu1 cpu2 total above % of requests POLL:0 C1E:0 C6:23 C10:54 | below % POLL:90 C1E:13 C6:0 C10:0
# -> C-cpu1+spin3 derived | cpu share % med-runs 0.013 [0.009, 0.014] | cpu_us per wake med-runs 26.0 [18.0, 28.8] | d_us_med minus cpu1+spin2 8.3
# -> C-cpu1+spin3 cpu1 med-runs requests/slice POLL:0.1 C1E:32.8 C6:36.3 C10:60.8 | residency % POLL:0.0 C1E:3.2 C6:11.7 C10:79.0
# -> C-cpu1+spin3 cpu1 total above % of requests POLL:0 C1E:0 C6:32 C10:48 | below % POLL:100 C1E:14 C6:0 C10:0
# -> C-cpu1+spin3 cpu2 med-runs requests/slice POLL:0.1 C1E:25.9 C6:36.6 C10:57.9 | residency % POLL:0.0 C1E:2.7 C6:14.2 C10:73.8
# -> C-cpu1+spin3 cpu2 total above % of requests POLL:0 C1E:0 C6:23 C10:55 | below % POLL:58 C1E:15 C6:0 C10:0
# -> C-cpu1+spin2 derived | cpu share % med-runs 0.009 [0.008, 0.010] | cpu_us per wake med-runs 17.9 [15.8, 20.4] | d_us_med minus cpu1+spin2 0.0
# -> C-cpu1+spin2 cpu1 med-runs requests/slice POLL:0.1 C1E:54.9 C6:31.1 C10:324.1 | residency % POLL:0.0 C1E:5.9 C6:5.8 C10:87.1
# -> C-cpu1+spin2 cpu1 total above % of requests POLL:0 C1E:1 C6:62 C10:85 | below % POLL:95 C1E:12 C6:0 C10:0
# -> C-cpu1+spin2 cpu2 med-runs requests/slice POLL:0.0 C1E:0.0 C6:0.0 C10:0.0 | residency % POLL:0.0 C1E:0.0 C6:0.0 C10:0.0
# -> C-cpu1+spin2 cpu2 total above % of requests POLL:0 C1E:0 C6:0 C10:0 | below % POLL:0 C1E:0 C6:0 C10:0
```

</details>

Không lần thử nào có hai câu mở cùng lúc: `max_open` là 1 ở cả ba phần.

Kết quả phần A, 1400 lần thử:

- **Câu hỏi không được mở theo thứ tự hỏi.** Chỉ 623/1400 lần thử mở ba câu xếp hàng theo đúng thứ tự hỏi. Cả sáu thứ tự đều xuất hiện: `123:623 132:173 213:114 231:208 312:214 321:68`. Chữ số thứ k là hạng theo thời điểm hỏi của câu được mở thứ k.
- **Mỗi lát dài 200 ms cộng một phần dư d.** Khoảng giữa hai lần gọi `cancelled` liên tiếp của một câu là một lát, và d là phần dài hơn 200 ms. d có median 85.7 µs (84.3-89.5) và p90 131.2 µs (110.6-318.4). 50 µs trong đó là timer slack (mục 5.1). d nhỏ nhất là 28.5 µs, nhỏ hơn slack, vì timer có thể chạy ở bất kỳ lúc nào giữa hai mốc khi có một ngắt khác (mục 5.1). Một lát dài thêm tới 15.5 ms (`d_us_max max-all 15527.9`). Lab không đo nguyên nhân của lát này.
- **Thứ tự do lát chờ quyết định.** Câu hỏi hết lát thì ra khỏi hàng của futex ([`waitwake.c`, dòng 671-676](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L671-L676)), kiểm `cancelled()`, rồi gọi `try_lock_for` với hạn chót mới. Nó vào lại hàng ở cuối, vì thread thường xếp hàng FIFO ([`core.c`, dòng 560-571](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/core.c#L560-L571)). `FUTEX_WAKE` đánh thức thread đầu hàng ([`waitwake.c`, dòng 181-194](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L181-L194)). Vậy khi câu đang mở đóng lại, câu được mở kế tiếp là câu có lát hiện tại bắt đầu sớm nhất.
- **Quy tắc này đoán đúng mọi lần trao.** Chương trình áp quy tắc cho hai lần trao mutex đầu của mỗi lần thử. Tính từ thời điểm hỏi, lúc đóng của câu trước và d trung bình của lần chạy, quy tắc đúng 1344/1344 lần thử. 56 lần thử còn lại có một thời điểm cách lúc unlock dưới 1 ms (`amb`), và quy tắc vẫn đúng 56/56. Khi lấy điểm đầu lát từ chính các lần gọi `cancelled`, quy tắc đúng 1397/1397 lần thử. 3 lần thử còn lại có một lần gọi rơi vào giữa lúc asker đóng và lúc unlock thật (`obs_amb`), và quy tắc vẫn đúng 3/3. `fresh` là 0: không câu nào lấy `_open` bằng lần `try_lock_for` mới ngay sau khi hết lát.
- **Lần trao mutex là một lần đánh thức.** Từ lúc câu trước đóng tới lúc câu sau mở mất median 102.3 µs (95.0-106.5), p90 143.4 µs, lâu nhất 456.3 µs trên mọi lần chạy. Không lần nào gần 200 ms, nên câu kế tiếp không phải chờ hết lát của nó. Unlock thấy futex word là 2 nên gọi `FUTEX_WAKE` (mục 3.4). Lần đánh thức ở mục 5.4 chỉ mất 5.8 µs, với thread ghim vào P-core và mỗi lần chờ 2 ms. Ở đây thread không ghim, và có thể đã ngủ tới 200 ms. Lab không ghi CPU nào chạy thread được đánh thức, nên không tách được 102.3 µs thành từng phần.
- **Một lần trao không có ai chờ.** Mỗi lần thử có ba lần trao mutex, tức 3 x 1400 = 4200 lần. Lab chỉ đếm một lần trao khi câu sau đã hỏi trước lúc câu trước đóng, và đếm được 4199 (`handoffs`). `free` đếm 1 lần unlock không có câu nào trong hàng, khi câu sau tới sau lúc unlock và thấy `_open` rảnh. Hai số khớp nhau, nhưng lab không đối chiếu từng lần thử.

Hình dưới đây vẽ quy tắc trên một ví dụ. Mỗi câu mở 250 ms, và ba câu xếp hàng hỏi lúc 20, 90 và 170 ms. Lúc 250 ms, câu 1 vừa vào lại cuối hàng ở 220 ms, nên câu 2 được mở trước. Thứ tự mở là 2, 3, 1, tức `231`:

<p align="center">
  <img src="images/transfer_prompt_slices.svg" alt="Ba câu hỏi chờ _open theo lát 200 ms; mỗi lần câu đang mở đóng lại, câu có lát hiện tại bắt đầu sớm nhất được mở">
</p>

Thứ tự mở vì vậy không phải thứ tự hỏi, dù hàng của futex là FIFO. Mỗi lần hết lát, câu hỏi mất chỗ trong hàng. Mutex thường cũng không giữ thứ tự đến vì lý do khác, như mục 3.6 của [mutex.md](../../mutex.md). Trong một lần chuyển của MDD, hàng của `_open` có tối đa một câu, nên quy tắc này không xuất hiện ở đó.

> Thread chờ theo lát mất chỗ trong hàng của futex sau mỗi lát. Khi cần thứ tự đến, phải tự xếp hàng.

Kết quả phần B, 1400 lần thử:

- **Câu của lần chuyển bị hủy không bao giờ được mở.** Không câu xếp hàng nào tới được asker (`queued_asked total 0`). Q0 đang mở thấy lệnh hủy ở lần kiểm kế tiếp, sau mỗi lần chờ câu trả lời 1 s. Từ lúc hủy tới lúc Q0 đóng mất 3.7-1000.0 ms, median 514.5 ms (455.0-543.6).
- **Câu F đang chờ `_open` kết thúc theo một trong hai cách.** Ở 1234/1400 lần thử, nó thấy lệnh hủy ở cuối lát của chính nó. Thời gian từ lúc hủy là 0.1-200.0 ms, median 98.0 ms (88.0-108.1), p10 18.6 ms và p90 178.4 ms. Lệnh hủy rơi vào một điểm ngẫu nhiên của lát 200 ms, nên thời gian này phân bố đều trên một lát. Ở 166 lần thử còn lại, câu F kết thúc theo chuỗi. Q0 thấy lệnh hủy trước, đóng, và unlock `_open`. Unlock đó đánh thức câu F. Câu F lấy `_open`, thấy `cancelled()` ở [dòng 44](code/mdd/transfer_prompt.h#L44) và trả `nullopt`.
- **Cách kết thúc đoán được trước.** Chương trình so cuối lát dự đoán của câu F với lúc Q0 đóng, và đoán đúng cách kết thúc ở 1383/1383 lần thử. 17 lần thử còn lại có hai thời điểm này cách nhau dưới 1 ms.
- **Tỉ lệ kết thúc theo chuỗi lớn hơn mô hình.** Câu F kết thúc theo chuỗi khi phần còn lại r của lát nó dài hơn thời gian Q0 thấy lệnh hủy. Thời gian đó phân bố đều trong khoảng 0-1000 ms, nên với một r cho trước, xác suất là r/1000. r phân bố đều trên một lát, nên xác suất chung là độ dài trung bình của r chia 1000. Script tổng hợp in giá trị này: (200.098/2)/1000 = 0.100, với 200.098 ms là độ dài trung bình của một lát. Lab đếm được 166/1400 = 0.119. Lab không tìm ra nguyên nhân của khoảng chênh.
- **Câu chờ mutex của đối tượng kết thúc theo chuỗi.** Câu F thứ hai chờ `_lock_mutex`. Ở 1400/1400 lần thử (`f_mutex.chain`), nó lấy được mutex trong vòng 1 ms sau khi câu F đầu trả về, sau median 91.3 µs (84.4-97.6). Lần kiểm `isCanceled` ở [dòng 542](code/mdd/transfer_file_v2.h#L542) cho nó bỏ qua `Ask`. Hai câu U còn lại chờ `_lock` của U, mà thread của Q0 giữ suốt lúc Q0 mở ([`usb.cpp`, dòng 217](code/mdd/usb.cpp#L217)). Ở 2800/2800 lần (`u_mutex.chain`), mỗi câu U lấy mutex trong vòng 1 ms sau câu U trước. Nó gọi `Ask`, thấy `cancelled()` là `true`, và trả về sau median 9.3 µs (`end_us`).
- **Câu U kết thúc theo Q0.** Từ lúc hủy tới lúc câu U trả về mất 3.9-1000.1 ms, median 514.6 ms (455.1-543.7). Đó là thời gian Q0 thấy lệnh hủy, cộng một chuỗi ngắn. Lần chờ `lock()` trên mutex của đối tượng không có lát, nên câu U không kiểm cờ hủy khi Q0 còn mở.

Kết quả phần C. Dưới strace, thread chờ gọi `FUTEX_WAIT_BITSET_PRIVATE` 50 lần. 49 lần hết hạn với `ETIMEDOUT`. Lần thứ 50 trả 0 sau 0.178644 s, khi thread giữ unlock: `FUTEX_WAKE_PRIVATE, 1` của nó trả 1, tức đánh thức một thread. Mỗi lời gọi chờ mang giá trị mong đợi 2 và một hạn chót tuyệt đối trên `CLOCK_MONOTONIC` (`tv_sec=54915`), như mục 3.4. Dòng `FUTEX_WAKE_PRIVATE, 1` cuối cùng của thread chờ là unlock của chính nó sau khi hỏi xong. Nó trả 0 vì không ai chờ. Hai dòng `FUTEX_WAKE_PRIVATE, 2147483647` của thread chờ là `pthread_once`, và hai dòng `FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME` của thread chính với một TID và hạn chót `NULL` là `pthread_join`, như ở mục 4.3.

strace dừng thread ở mỗi system call, nên các số của lần chạy này không dùng được cho d:

- **d dưới strace lớn hơn nhiều.** Khoảng giữa hai hạn chót liên tiếp trừ 200 ms có median 331.0 µs. Chương trình tự đo d từ các lần gọi `cancelled` và cũng in `d_us_med=331.0`.
- **Lần chuyển ngữ cảnh tăng theo số system call.** Thread chờ có 166 lần chuyển tự nguyện (`voluntary=166`), không phải 50. Mỗi system call dừng thread hai lần cho strace, lúc vào và lúc ra. Script đếm thấy 57 system call giữa hai lần đọc bộ đếm. Nó in 1 + 2 x 57 + 1 + 50 = 166. Các số hạng là một lần dừng khi ra khỏi lần đọc đầu, hai lần cho mỗi system call ở giữa, một lần dừng khi vào lần đọc sau, và 50 lần ngủ của futex. Số này đúng bằng số đo. `involuntary=1` là một lần thread bị lấy CPU, và lab không ghi thread nào lấy.

Vì vậy lab lấy d từ các lần chạy không strace. Median (min-max) của 7 lần chạy cho mỗi chế độ:

<div align="center">

| Chế độ | d median | d p90 | d lớn nhất, mọi lần chạy | CPU mỗi lần thức | Lần ngủ |
|:---|---:|---:|---:|---:|---:|
| Không ghim | 83.3 µs (72.8-88.4) | 103.9 µs (81.3-320.2) | 590.8 µs | 36.0 µs (26.7-45.2) | 50 |
| Ghim vào CPU 1 | 69.0 µs (65.0-73.6) | 105.6 µs (75.1-350.5) | 3646.4 µs | 26.1 µs (21.5-30.4) | 50 |
| CPU 1, vòng bận ở CPU 3 | 67.9 µs (63.9-70.0) | 77.7 µs (67.1-86.9) | 3298.5 µs | 26.0 µs (18.0-28.8) | 50 |
| CPU 1, vòng bận ở CPU 2 | 59.6 µs (59.2-61.2) | 66.1 µs (63.0-66.8) | 132.6 µs | 17.9 µs (15.8-20.4) | 50 |

</div>

- **Một lần ngủ cho mỗi lần gọi futex.** Không strace, thread chờ ngủ đúng 50 lần ở mọi lần chạy (`voluntary 50`): 49 lát hết hạn và lần được đánh thức.
- **Chờ 10 s tốn rất ít CPU.** Median của CPU mỗi lần thức là 17.9-36.0 µs tùy chế độ. Cả 10 s chờ tốn 0.009-0.018% của một CPU (`cpu share %`).
- **d nhỏ nhất khi core của thread chờ không nghỉ.** Ở chế độ cuối, CPU 2 chạy vòng bận và không yêu cầu trạng thái nghỉ nào trong cả 7 lần chạy (`cpu2_usage=0/0/0/0`). Một core chỉ vào trạng thái nghỉ khi mọi hardware thread của nó đều yêu cầu ([`cpuidle.rst`, dòng 68-75](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/pm/cpuidle.rst#L68-L75)), nên core của CPU 1 không nghỉ lần nào. d khi đó có median 59.6 µs, tức timer slack cộng 59.6 - 50 = 9.6 µs, và lớn nhất 132.6 µs. Ba chế độ còn lại có d median lớn hơn 8.3-23.7 µs (`d_us_med minus cpu1+spin2`).
- **Bộ đếm không tách được ba chế độ còn lại.** `usage` chỉ đếm số lần CPU yêu cầu một trạng thái nghỉ ([`cpuidle.rst`, dòng 454-456](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/pm/cpuidle.rst#L454-L456)). Ở ba chế độ đó, CPU 1 yêu cầu `C10` khoảng 60 lần mỗi lát 200 ms (`requests/slice`: 60.8, 59.8 và 60.8). Thread chờ chỉ thức một lần mỗi lát, nên phần lớn các lần nghỉ đó không liên quan tới nó. Bộ đếm cũng không cho biết core ở trạng thái nào lúc timer của thread chờ chạy. Vì vậy lab không giải thích được phần d thêm vào ở ba chế độ này.
- **d của phần A và phần C khớp nhau.** Phần A cho d median 85.7 µs, chế độ không ghim của phần C cho 83.3 µs. Hai phần đo cùng một kiểu chờ, với thread không ghim.

Backend của SMC (`smc-be`) dùng cùng khuôn cho `Init`. Mỗi kết nối của UI gửi một `Init` trên thread riêng, và mỗi lúc chỉ một `Init` được chạy ([`OtgManager.h`, dòng 130-144](code/mdd/smc/OtgManager.h#L130-L144)). Mỗi `Init` giữ một đối tượng `OtgManager::InitScope` từ trước các bước cài đặt tới khi kết thúc. Constructor của `InitScope` chờ `std::timed_mutex initMutex_` theo từng lát 200 ms, và giữa hai lát kiểm `Utils::shutdownStarted` ([`OtgManager.cpp`, dòng 380-393](code/mdd/smc/OtgManager.cpp#L380-L393)). Comment ở [dòng 382](code/mdd/smc/OtgManager.cpp#L382) nêu lý do: `Init` đang chạy có thể kéo dài nhiều phút, khi nó flash lại image. Sau khi lấy được mutex, constructor kiểm cờ dừng thêm một lần ([dòng 394-401](code/mdd/smc/OtgManager.cpp#L394-L401)), như `Ask` kiểm `cancelled()` ở [dòng 44](code/mdd/transfer_prompt.h#L44).

### 9.2. Cổng cập nhật image của SMC

**Bài toán.** `smc-be` nhận các lệnh với image của MDD từ UI, mỗi message trên một thread. Lệnh đang giữ image có ba loại. Lệnh `CHECK` chỉ đọc, và vài giây là xong. Một lệnh thay đổi image không phải flash, như một lần resolve với Central Management hay một lần tải về, cũng giữ image. Comment ở [`ResetMddImage.cpp`, dòng 42-47](code/mdd/smc/ResetMddImage.cpp#L42-L47) ghi lần resolve mất khoảng 20 s. Một lần flash giữ image nhiều phút ([`ResetMddImage.h`, dòng 32-34](code/mdd/smc/ResetMddImage.h#L32-L34)). Lệnh thay đổi tới khi đang có lệnh khác chạy thì phải bị từ chối ngay, vì người vận hành cần câu trả lời lúc đó. Lệnh `CHECK` tới khi một `CHECK` khác đang chạy thì nên chờ nó xong, thay vì báo lỗi trên màn hình vừa mở ([`ResetMddImage.cpp`, dòng 59-60](code/mdd/smc/ResetMddImage.cpp#L59-L60)).

**Cách làm.** Một `std::timed_mutex busyMutex_` làm cổng chung, và mỗi loại lệnh lấy nó theo một cách:

- **Lệnh thay đổi dùng `try_to_lock`.** Không lấy được thì trả lời ngay ([dòng 37-54](code/mdd/smc/ResetMddImage.cpp#L37-L54)). Khi đang flash, câu trả lời là "MetaDefender Drive is busy". Khi lệnh khác đang chạy, câu trả lời là trạng thái của chính lệnh đó, như thanh tiến trình của lần tải về.
- **`CHECK` chờ tối đa 20 s.** `std::unique_lock lock(busyMutex_, CHECK_GATE_WAIT)` gọi `try_lock_for(20s)` ([dòng 58-68](code/mdd/smc/ResetMddImage.cpp#L58-L68), [`unique_lock.h`, dòng 94-99](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/unique_lock.h#L94-L99)). Hết hạn thì `owns_lock()` là `false`, và `CHECK` gửi trạng thái đang chạy bằng `sendUpdateInfoToUI` ([dòng 62-65](code/mdd/smc/ResetMddImage.cpp#L62-L65)). Màn hình thấy đúng lệnh đang chạy, dù đó là một lần flash hay một lần tải về.

Độ dài hạn chót là chỗ quyết định. Comment của hằng số viết: "long enough to outlast a peer check (seconds), far short of a flash (minutes)" ([dòng 22-23](code/mdd/smc/ResetMddImage.cpp#L22-L23)). 20 s đủ để một `CHECK` khác chạy xong, nên `CHECK` tới sau chỉ chờ chứ không báo lỗi. Hết 20 s mà cổng vẫn bị giữ thì `CHECK` không đoán chủ là lệnh nào. Như `ETIMEDOUT` ở mục 6.3, kết quả hết hạn không mang thông tin về chủ. Thông tin đó đến từ trạng thái mà `CHECK` gửi đi.

## 10. Ứng dụng trên Windows (DTK)

### 10.1. Dừng lần gửi báo cáo

**Bài toán.** DTK gửi báo cáo quét lên Central Management (CM) trên pool `USBProcess`. Khi gỡ đăng ký drive khỏi CM (unenroll), DTK đổi dữ liệu mà lần gửi báo cáo đọc. Comment của `HoldReports` viết: "The unenrollment holds it while it replaces the drive and clears its credentials, which a send running on the USBProcess pool would otherwise read at the same time" ([`Fusion.h`, dòng 179-182](code/dtk/Fusion.h#L179-L182)). Unenroll vì vậy phải dừng lần gửi đang chạy, chờ nó kết thúc hẳn, rồi giữ mọi lần gửi sau chờ cho tới khi unenroll xong. Lần gửi dừng nhờ cờ `_stopSendReport`. Vòng gửi kiểm cờ trước mỗi báo cáo ([`FusionReports.cpp`, dòng 459-464](code/dtk/FusionReports.cpp#L459-L464)), và lần upload đang chạy cũng đọc nó qua callback tiến độ của curl ([dòng 735-746](code/dtk/FusionReports.cpp#L735-L746)). Nhưng mỗi lần gửi xóa cờ đó khi bắt đầu ([dòng 477-481](code/dtk/FusionReports.cpp#L477-L481)). Một lần gửi đang chờ tới lượt sẽ xóa mất lệnh dừng dành cho lần gửi trước nó.

**Cách làm.** `SendReport` giữ `std::timed_mutex _mReportRun` suốt lần gửi ([dòng 479](code/dtk/FusionReports.cpp#L479), [`Fusion.h`, dòng 95-96](code/dtk/Fusion.h#L95-L96)). `HoldReports` lấy chính mutex đó, theo từng lát 100 ms, và bật lại cờ dừng trước mỗi lát ([`FusionReports.cpp`, dòng 295-302](code/dtk/FusionReports.cpp#L295-L302)):

```cpp
std::unique_lock<std::timed_mutex> ProcessReport::HoldReports() {
	std::unique_lock<std::timed_mutex> hold(_mReportRun, std::defer_lock);
	// Stopped again on every wait: a send that was waiting for the lock re-arms the signal when it starts.
	do {
		_stopSendReport = true;
	} while (!hold.try_lock_for(std::chrono::milliseconds(100)));
	return hold;
}
```

- **Lần gửi đang chạy dừng giữa lần upload.** Callback tiến độ của curl, `AbortUploadIfStopped`, đọc chính cờ đó và hủy lần upload đang chạy. Cả hai hàm upload đều gắn callback này ([dòng 782-785](code/dtk/FusionReports.cpp#L782-L785), [dòng 911-914](code/dtk/FusionReports.cpp#L911-L914)). Comment của callback ghi rằng lần upload bị hủy trong khoảng 1 s: "an active PUT/POST is cancelled within ~1s instead of blocking up to the 900s request timeout". Sau đó lần gửi thấy cờ trước file đi kèm kế tiếp ([dòng 329-333](code/dtk/FusionReports.cpp#L329-L333)) hay báo cáo kế tiếp, và vòng thử lại không thử thêm ([dòng 349-350](code/dtk/FusionReports.cpp#L349-L350)). `_mReportRun` được unlock khi `SendReport` ra khỏi hàm.
- **Lần gửi chen vào cũng bị dừng.** Một lần gửi khác đang chờ `_mReportRun` có thể lấy mutex trước `HoldReports`, rồi xóa cờ. Trong vòng 100 ms, `HoldReports` bật lại cờ, và lần gửi đó dừng theo cùng cách. Với `lock()` thường, `HoldReports` chỉ bật cờ một lần rồi ngủ. Lần gửi vừa xóa cờ khi đó sẽ gửi hết mọi báo cáo trong lúc unenroll chờ.
- **Nơi gọi giữ mutex tới khi xong.** `HoldReports` trả `unique_lock` cho nơi gọi. Mọi lần gửi mới chờ ở [dòng 479](code/dtk/FusionReports.cpp#L479) tới khi `unique_lock` đó unlock.

Đây cũng là khuôn chờ theo lát của mục 9.1, nhưng việc làm giữa hai lát ngược lại. `TransferPrompt` đọc một cờ để biết có nên bỏ cuộc không. `HoldReports` ghi một cờ để thread đang giữ mutex unlock sớm. DTK build bằng MSVC ([`NewMetaDefender-Drive-Creator.vcxproj`, dòng 25](code/dtk/NewMetaDefender-Drive-Creator.vcxproj#L25), mục 8), nên mỗi lát là một lần chờ trên condition variable. Mục này không có lab, vì DTK chỉ chạy trên Windows.

## 11. Sai lầm thường gặp

- **Nghĩ `try_lock_for(0ms)` là `try_lock()`.** Trên libstdc++ 11, với mutex đang bị giữ, nó vào kernel và trả `false` sau 53.2 µs, so với 12.1 ns của `try_lock()` (mục 5.3). Muốn thử mà không chờ thì gọi `try_lock()`. Khi khoảng chờ còn lại có thể về 0, rẽ nhánh như `lock_with_budget` ở mục 5.3.
- **Dùng `duration::max()` làm khoảng chờ vô hạn.** `try_lock_for(milliseconds::max())` tràn số khi đổi sang nanosecond, và đó là undefined behavior. Với GCC 11.4 `-O2`, khoảng chờ thành -1 ms, nên lời gọi trả `false` ngay trên mutex đang bị giữ (mục 5.3). Muốn chờ không giới hạn thì gọi `lock()`.
- **Dùng `system_clock` hay `pthread_mutex_timedlock` cho hạn chót kiểu "chờ tối đa X".** Giờ chỉnh tới thì hết hạn ngay, chỉnh lùi thì chờ thêm đúng khoảng giờ bị lùi (mục 4.3). Dùng `try_lock_for`, `steady_clock`, hoặc `pthread_mutex_clocklock` với `CLOCK_MONOTONIC`.
- **Nghĩ lần chờ hết hạn trả về đúng lúc hạn chót.** Nó trễ khoảng một timer slack, mặc định 50 µs, trừ khi một ngắt timer khác rơi vào giữa hạn chót và mốc muộn (mục 5.1, 5.2). Với thread ghim vào một P-core, phần trễ thêm sau mốc muộn chỉ 3.1-3.7 µs (mục 5.2). Với thread không ghim chờ từng lát 200 ms, phần trễ có median 85.7 µs, và một lát trễ tới 15.5 ms (mục 9.1). Cần sát hơn thì hạ slack của thread bằng `prctl(PR_SET_TIMERSLACK, ...)`.
- **Tin rằng hạn chót sai sẽ bị báo ngay.** Với mutex rảnh, `pthread_mutex_timedlock` lấy mutex và trả 0 dù `tv_nsec` sai (mục 4.2). Lỗi chỉ hiện ra khi thread phải chờ. Chuẩn hóa `tv_nsec` về khoảng 0 tới 999999999, và kiểm code với mutex đang bị giữ.
- **Gọi khóa có hẹn giờ trên mutex mình đang giữ.** Với `std::timed_mutex`, đó là undefined behavior. Với mutex `NORMAL` của POSIX, thread chờ chính nó tới hạn chót rồi nhận `ETIMEDOUT` (mục 6.1). Cần khóa nhiều cấp thì dùng `std::recursive_timed_mutex`.
- **Coi `ETIMEDOUT` là dấu hiệu chủ đã chết.** Chủ chết và chủ bận cho cùng một kết quả (mục 6.3). Cần phân biệt thì dùng mutex robust của POSIX, nhận `EOWNERDEAD`.
- **Chờ `EINTR` để biết có signal.** Khóa có hẹn giờ không bao giờ trả `EINTR`. Khi signal có handler, glibc ngủ lại với cùng hạn chót. Khi thread bị dừng rồi chạy tiếp, kernel tự chạy lại lời gọi (mục 6.2).
- **Gọi `try_lock_for` trong vòng lặp nóng có tranh chấp.** Mỗi lần gọi đọc đồng hồ một lần. Khi có tranh chấp, mỗi cặp lock và unlock đắt thêm 35.9 ns (16.8-41.7) với 2 thread và 47.6 ns (46.5-51.7) với 4 thread (mục 7.2). Tính hạn chót một lần, rồi dùng `try_lock_until`.
- **Nghĩ thread chờ trước sẽ được mutex trước.** Khi các thread chờ theo lát ngắn, mỗi lần hết lát chúng mất chỗ trong hàng. Ở lab của mục 9.1, chỉ 623/1400 lần thử mở các câu hỏi theo đúng thứ tự hỏi. Cần thứ tự thì phải tự xếp hàng.
- **Nghĩ `try_lock_for` trên Windows đi cùng đường với Linux.** MSVC dựng `std::timed_mutex` từ mutex, condition variable và một bộ đếm. Hạn chót đã qua thì trả ngay, và hạn chót được so trong user space (mục 8).

## 12. Tóm tắt nhanh (cheat sheet)

- **API.** C++: `try_lock_for(d)` và `try_lock_until(t)`, trả `false` khi hết hạn. POSIX: `pthread_mutex_timedlock` đo bằng `CLOCK_REALTIME`, `pthread_mutex_clocklock` đo bằng `CLOCK_REALTIME` hay `CLOCK_MONOTONIC`, trả `ETIMEDOUT` khi hết hạn.
- **Trên Linux**, `std::timed_mutex` là `pthread_mutex_t` 40 byte của `std::mutex`. Một lần khóa có hẹn giờ phải chờ là một lời gọi `FUTEX_WAIT_BITSET`, với giá trị mong đợi 2 và hạn chót tuyệt đối. Mutex PI dùng `FUTEX_LOCK_PI` hay `FUTEX_LOCK_PI2`.
- **Đồng hồ.** `try_lock_for`, `steady_clock` và `clocklock(CLOCK_MONOTONIC)` không đổi theo giờ hệ thống. `system_clock` và `timedlock` thêm cờ `FUTEX_CLOCK_REALTIME`, nên đi theo mỗi lần chỉnh giờ. Đồng hồ khác thì libstdc++ chờ từng lượt trên `steady_clock`.
- **Lúc trả về.** Hết hạn thì trễ khoảng một timer slack, mặc định 50 µs, trừ khi một ngắt timer khác rơi vào giữa hạn chót và mốc muộn (mục 5.2). Với hạn chót bằng lúc gọi và thread ghim vào P-core, lần chờ mất 53.1 µs (mục 5.2). Với thread không ghim, mỗi lát 200 ms trễ median 85.7 µs (mục 9.1). Lấy được mutex thì trả về 5.8 µs sau unlock khi thread ghim (mục 5.4), median 102.3 µs khi không ghim (mục 9.1). Trên mutex bị giữ, `try_lock_for(0ms)` mất 53.2 µs, `try_lock()` 12.1 ns.
- **Lỗi.** Chủ gọi lại: `NORMAL` chờ tới hạn chót, `ERRORCHECK` trả `EDEADLK`, `RECURSIVE` tăng bộ đếm. Chủ chết: mutex robust trả `EOWNERDEAD`, mutex thường trả `ETIMEDOUT`. Không có `EINTR`. `tv_nsec` sai chỉ thành `EINVAL` khi phải chờ.
- **Giá.** Không tranh chấp: `try_lock_for` đắt hơn `lock()` khoảng 14 ns, trong đó khoảng 12 ns là lần đọc đồng hồ. Có tranh chấp: thêm 35.9 ns (16.8-41.7) mỗi cặp với 2 thread, 47.6 ns (46.5-51.7) với 4 thread. `try_lock_until` với hạn chót tính sẵn có giá như `lock()` khi có 4 thread.
- **Chờ theo lát** để làm việc khác giữa hai lần chờ: kiểm cờ hủy (`TransferPrompt`, `InitScope`) hay bật lại cờ dừng (`HoldReports`). Mỗi lần thức sau một lát 200 ms tốn 17.9-36.0 µs CPU (median theo chế độ, mục 9.1). Thứ tự lấy mutex không theo thứ tự đến.
- **Windows.** `std::timed_mutex` của MSVC là mutex, condition variable và một bộ đếm, chờ theo ms. Trong ba loại khóa của Win32, chỉ mutex object chờ được có hạn, bằng `WaitForSingleObject(h, ms)`.

## 13. Nguồn tham khảo

- The Open Group, *POSIX.1-2024 (IEEE Std 1003.1-2024)*, 2024: [`pthread_mutex_clocklock`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_clocklock.html) (hạn chót tuyệt đối, mã lỗi, không có `EINTR`), [`clock_getres`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/clock_getres.html) (hạn chót trên `CLOCK_REALTIME` khi giờ bị đặt lại).
- R. Smith (biên tập), N4861, *Working Draft, Standard for Programming Language C++*, 2020: [[thread.timedmutex.requirements]](https://timsong-cpp.github.io/cppwp/n4861/thread.timedmutex.requirements) (hạn chót đã qua, thất bại giả), [[thread.timedmutex.class]](https://timsong-cpp.github.io/cppwp/n4861/thread.timedmutex.class) và [[thread.timedmutex.recursive]](https://timsong-cpp.github.io/cppwp/n4861/thread.timedmutex.recursive), [[thread.req.timing]](https://timsong-cpp.github.io/cppwp/n4861/thread.req.timing) (đồng hồ khi giờ bị chỉnh), [[thread.lock.unique.cons]](https://timsong-cpp.github.io/cppwp/n4861/thread.lock.unique.cons) (constructor có khoảng chờ), [[time.duration.cast]](https://timsong-cpp.github.io/cppwp/n4861/time.duration.cast) (phép đổi đơn vị của `duration_cast`), [[expr.pre]](https://timsong-cpp.github.io/cppwp/n4861/expr.pre) (kết quả ngoài miền của kiểu là undefined behavior).
- GNU C Library, *glibc 2.35*, 2022: [`nptl/pthread_mutex_timedlock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c) (timedlock, clocklock, nhánh theo loại mutex), [`nptl/pthread_mutex_lock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c), [`nptl/pthread_mutex_trylock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c), [`nptl/pthread_mutex_unlock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c), [`nptl/pthread_mutex_init.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c) (dò hỗ trợ PI), [`nptl/futex-internal.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c) (system call futex có hạn chót), [`sysdeps/nptl/futex-internal.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h) (`__futex_clocklock64`), [`sysdeps/nptl/lowlevellock.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h) (`__lll_unlock`), [`sysdeps/nptl/lowlevellock-futex.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock-futex.h) (đồng hồ được hỗ trợ), [`sysdeps/unix/sysv/linux/kernel-features.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/kernel-features.h) (`FUTEX_LOCK_PI2`), [`sysdeps/nptl/pthreadP.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h) (các bit của `kind`), [`sysdeps/unix/sysv/linux/x86_64/sysdep.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/x86_64/sysdep.h) (thanh ghi của system call), [`nptl/pthread_once.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_once.c), [`nptl/pthread_join.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_join.c), [`nptl/pthread_join_common.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_join_common.c) và [`nptl/pthread_create.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_create.c) (các dòng futex không thuộc mutex), [`elf/rtld.c`](https://github.com/bminor/glibc/blob/glibc-2.35/elf/rtld.c) (`LD_BIND_NOW`).
- GNU C Library, *NEWS* của glibc 2.30, 2019: [NEWS](https://github.com/bminor/glibc/blob/glibc-2.30/NEWS#L43-L50) (`pthread_mutex_clocklock` mới).
- GCC 11.4, *libstdc++*, 2023: [`include/std/mutex`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex) (`__timed_mutex_impl`, ba overload của `try_lock_until`), [`include/bits/unique_lock.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/unique_lock.h) (constructor có hạn chót), [`include/std/chrono`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/chrono) (`duration_cast`, `duration::max()`), [`src/c++98/locale_init.cc`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/src/c++98/locale_init.cc) (`pthread_once` khi khởi tạo locale).
- GCC 13.3, 14.2 và 16.2, *libstdc++*, 2024-2026: `include/std/mutex` của [13.3](https://github.com/gcc-mirror/gcc/blob/releases/gcc-13.3.0/libstdc++-v3/include/std/mutex#L154-L168), [14.2](https://github.com/gcc-mirror/gcc/blob/releases/gcc-14.2.0/libstdc++-v3/include/std/mutex#L159-L173) và [16.2](https://github.com/gcc-mirror/gcc/blob/releases/gcc-16.2.0/libstdc++-v3/include/std/mutex#L161-L175) (`_M_try_lock_for` không đổi).
- Linux kernel, *Linux v6.8*, 2024, futex: [`kernel/futex/syscalls.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/syscalls.c) (kiểm và đổi timeout), [`kernel/futex/waitwake.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c) (`futex_wait`, `futex_wait_setup`, `futex_wait_queue`, `futex_wake`, restart block), [`kernel/futex/core.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/core.c) (timer của futex, hàng chờ, robust list), [`kernel/futex/pi.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/pi.c) (timer của mutex PI), [`include/linux/time64.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/time64.h) (`timespec64_valid`, `KTIME_SEC_MAX`), [`include/linux/ktime.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/ktime.h) (`ktime_set` kẹp số giây), [`include/uapi/asm-generic/errno.h`](https://github.com/torvalds/linux/blob/v6.8/include/uapi/asm-generic/errno.h) (`EWOULDBLOCK` là `EAGAIN`).
- Linux kernel, *Linux v6.8*, 2024, timer và signal: [`include/linux/hrtimer.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/hrtimer.h) (hai mốc của hrtimer), [`kernel/time/hrtimer.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c) (hẹn ngắt, chạy timer trong ngắt timer cục bộ, `clock_was_set`, slack của `nanosleep`, `hrtimer_try_to_cancel`), [`kernel/time/clockevents.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/time/clockevents.c) (mốc đã qua), [`kernel/time/timekeeping.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/time/timekeeping.c) (`do_settimeofday64`), [`kernel/sys.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/sys.c) (`PR_SET_TIMERSLACK`), [`init/init_task.c`](https://github.com/torvalds/linux/blob/v6.8/init/init_task.c) (slack mặc định), [`arch/x86/kernel/signal.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/signal.c) (chạy lại system call sau signal), [`kernel/signal.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/signal.c) (dừng thread, `restart_syscall`), [`kernel/fork.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c) (slack của thread mới, xóa TID khi thread kết thúc), [`arch/x86/kernel/process.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/process.c) (chép `task_struct`), [`kernel/time/tick-sched.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/time/tick-sched.c) (tick là một hrtimer), [`arch/x86/kernel/irq.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/irq.c) (dòng `LOC`), [`fs/select.c`](https://github.com/torvalds/linux/blob/v6.8/fs/select.c) (slack của `select` và `poll`), [`include/trace/events/timer.h`](https://github.com/torvalds/linux/blob/v6.8/include/trace/events/timer.h) (tracepoint `hrtimer_start`).
- Linux kernel, *Linux v6.8*, 2024, tài liệu: [`Documentation/admin-guide/pm/cpuidle.rst`](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/pm/cpuidle.rst) (trạng thái nghỉ của CPU, bộ đếm `usage`, tick khi CPU nghỉ).
- Linux man-pages project, *Linux man-pages 5.10*, 2020, bản trong Ubuntu 22.04: [clock_gettime(2)](https://manpages.ubuntu.com/manpages/jammy/man2/clock_gettime.2.html), [prctl(2)](https://manpages.ubuntu.com/manpages/jammy/man2/prctl.2.html) (`PR_SET_TIMERSLACK`).
- Microsoft, *Win32 documentation*, truy cập 2026: [*WaitForSingleObject*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject), [*Critical Section Objects*](https://learn.microsoft.com/en-us/windows/win32/sync/critical-section-objects), [*Slim Reader/Writer (SRW) Locks*](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks).
- Microsoft, *MSVC STL*, tag vs-2022-17.14, 2025: [`stl/inc/mutex`](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L584-L805) (`condition_variable::wait_until`, `timed_mutex`, `recursive_timed_mutex`), [`stl/inc/thread`](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/thread#L166-L180) (`_To_absolute_time`).
- Dropbox, *json11*, commit [2df9473f](https://github.com/dropbox/json11/tree/2df9473fb3605980db55ecddf34392a2e832ad35), 2020: thư viện JSON mà `transfer_prompt.h` dùng, được tải vào thư mục của lab ở mục 9.1.
- OPSWAT, *MetaDefender Drive*, mã nguồn, 2026: `mdd-drive-backend` ở commit `499b6256` (`TransferFiles/transfer_prompt.h`, `WaitingResponse.h`, `TransferFiles/usb.cpp`, `TransferFiles/transfer_file_v2.h`, `TransferFiles/storage_v2.h`, `TransferFiles/transfer_process_v2.h`, `FSM/transfer_file_observer.cpp`), chép nguyên file vào [`code/mdd/`](code/mdd/). Mật khẩu mặc định ở [dòng 212](code/mdd/transfer_file_v2.h#L212) của `transfer_file_v2.h` được thay bằng `"<redacted>"`.
- OPSWAT, *MetaDefender Drive*, SMC, 2026: `mdd-drive-smc` ở commit `caab6396d` (`backend/src/OtgManager/OtgManager.cpp`, `OtgManager.h`, `backend/src/Update/ResetMddImage.cpp`, `ResetMddImage.h`), chép nguyên file vào [`code/mdd/smc/`](code/mdd/smc/).
- OPSWAT, *MetaDefender Drive Toolkit* (DTK), 2026: repo `mdd-drive-toolkit` commit `2c166fc6`: `NewMetaDefender-Drive-Creator/Fusion/FusionReports.cpp`, `Fusion.h` và `NewMetaDefender-Drive-Creator/NewMetaDefender-Drive-Creator.vcxproj` (toolset của MSVC), chép ở [`code/dtk/`](code/dtk/).
