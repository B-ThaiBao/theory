# Mutex bền vững (robust mutex)

> Note này đọc sau mục 2 (mutex hứa gì) và mục 3 (futex word bên dưới) của [mutex.md](../../mutex.md); ở đây là chuyện xảy ra khi chủ của mutex chết trong lúc đang giữ khóa. Điều đáng ngạc nhiên nhất: người dọn khóa là kernel, và kernel biết một thread đang giữ những robust mutex nào chỉ nhờ một danh sách liên kết nằm trong bộ nhớ user space, nối xuyên qua chính các `pthread_mutex_t`. glibc đăng ký danh sách đó bằng `set_robust_list` cho **mọi** thread, kể cả thread duy nhất của `/bin/true` (mục 5.2).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), 22 CPU. Chương trình đo nằm trong [`code/`](code/).

## 1. Ý chính cần nắm

**Mutex bền vững** (robust mutex) là mutex POSIX có thêm một lời hứa: nếu chủ của nó chết trong lúc giữ khóa, thread lock kế tiếp không bị treo mà lấy được khóa, kèm mã `EOWNERDEAD` báo rằng dữ liệu có thể đang sửa dở.

> `EOWNERDEAD` không phải thất bại mà là "đã khóa được, nhưng chủ cũ chết giữa chừng". Thread nhận nó **đang giữ** mutex: sửa dữ liệu xong thì gọi `pthread_mutex_consistent()`; còn unlock mà không gọi thì mutex hỏng vĩnh viễn, mọi lần lock sau đều trả `ENOTRECOVERABLE`.

Ba điều quan trọng nhất:

- **Là gì**: một thuộc tính của `pthread_mutex_t`, bật bằng `pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST)` trước `pthread_mutex_init()`. Nó không phải một loại mutex riêng mà ghép được với type normal, errorcheck, recursive và với `PTHREAD_PROCESS_SHARED`. Thư viện chuẩn C++ không có nó (mục 3.1).
- **Để làm gì**: khi một process bị `kill -9`, bị OOM killer giết hay segfault đúng lúc giữ mutex trong bộ nhớ dùng chung, các process còn lại không treo theo. Người đến sau được báo, sửa phần dữ liệu dở dang, rồi dùng tiếp.
- **Vì sao gần như chỉ đáng dùng giữa các process**: trong một process, thread chỉ chết riêng lẻ khi tự return, gọi `pthread_exit()` hay bị cancel lúc đang giữ khóa, đều là lỗi mà RAII đã chặn (mục 4 của [mutex.md](../../mutex.md)). Còn `SIGSEGV` hay `SIGKILL` giết cả process, nên không còn thread nào của process đó đứng chờ mutex nữa (mục 7).

## 2. Định nghĩa

Thuật ngữ dùng trong note này:

| Tiếng Việt | Tiếng Anh | Nghĩa |
|---|---|---|
| mutex bền vững | **robust mutex** | mutex báo cho người lock kế tiếp biết chủ cũ đã chết khi đang giữ khóa |
| mutex thường | **normal mutex** | mutex dùng thuộc tính mặc định (type NORMAL hay DEFAULT, không robust), như `std::mutex` |
| khóa, giữ khóa | **lock**, **hold the lock** | mutex, và trạng thái đang sở hữu nó |
| lấy, nhả | **acquire**, **release** | lock thành công là lấy được khóa; unlock là nhả khóa cho thread khác |
| tự do | **unlocked** | trạng thái không ai giữ mutex |
| chủ | **owner** | thread đang giữ mutex |
| lock lại | **relock** | chủ gọi lock thêm lần nữa trên mutex nó đang giữ |
| thuộc tính | **attribute** | tùy chọn đặt qua `pthread_mutexattr_t` trước khi khởi tạo mutex |
| khởi tạo | **initialize** | đưa mutex về trạng thái dùng được, bằng `pthread_mutex_init()` |
| trạng thái | **state** | tình trạng hiện tại của mutex hay của dữ liệu |
| kẹt | **stalled** | robustness mặc định: chủ chết thì mutex bị giữ mãi |
| treo | **hang** | thread chờ mãi không chạy tiếp, không có lỗi nào được báo |
| nhất quán, không nhất quán | **consistent**, **inconsistent** | dữ liệu mutex bảo vệ đang đúng, hoặc có thể đang sửa dở |
| sửa | **repair** | đưa dữ liệu đang dở dang về trạng thái nhất quán |
| khôi phục, không khôi phục được | **recover**, **not recoverable** | dùng lại được sau khi chủ chết, hoặc trạng thái cuối mà không ai lock được nữa |
| bất biến | **invariant** | điều kiện dữ liệu luôn phải thỏa, ví dụ A + B = 100 |
| ngữ nghĩa | **semantics** | hàm trả về gì, làm gì trong từng trạng thái |
| vòng đời | **lifecycle** | chuỗi trạng thái của mutex từ lúc khởi tạo tới lúc hủy |
| chuẩn, thư viện chuẩn | **standard**, **standard library** | bản quy định API như POSIX.1-2008; thư viện đi kèm ngôn ngữ C++ (`std::mutex`, `std::thread`) |
| lớp | **class** | kiểu C++ có hàm thành viên, ví dụ `RobustLockGuard` |
| ném | **throw** | phát ra một exception: hàm đang chạy dừng ngay, chỉ object đã dựng xong mới được gọi destructor |
| cấu trúc | **struct** | kiểu gom nhiều field, ví dụ `struct robust_list_head` |
| bộ nhớ dùng chung | **shared memory** | vùng nhớ mà nhiều process cùng map |
| vùng nhớ | **memory area**, VMA | dải địa chỉ ảo liền nhau mà process map, ví dụ một vùng `mmap` |
| bộ nhớ ẩn danh | **anonymous memory** | vùng nhớ không gắn với file nào: heap, stack, `MAP_ANONYMOUS` |
| giải phóng | **free** | trả vùng nhớ lại cho hệ thống (`free`, `munmap`) |
| process cha, process con | **parent process**, **child process** | process gọi `fork()` và process mới được tạo ra |
| thoát | **exit** | thread hay process kết thúc, bình thường hay bị giết |
| dọn | **clean up** | xử lý các mutex mà thread đã chết còn giữ |
| đăng ký | **register** | báo cho kernel địa chỉ đầu danh sách robust, bằng `set_robust_list` |
| con trỏ | **pointer** | biến chứa địa chỉ |
| danh sách liên kết | **linked list** | các phần tử nối với nhau bằng con trỏ |
| danh sách liên kết hai chiều | **doubly linked list** | mỗi phần tử có con trỏ tới cả phần tử trước lẫn phần tử sau |
| danh sách vòng tròn | **circular list** | con trỏ quay lại một phần tử ở giữa, nên đi theo mãi không về tới đầu danh sách |
| danh sách robust | **robust list** | danh sách liên kết các robust mutex mà một thread đang giữ, nằm trong user space |
| đầu danh sách | **list head** | điểm vào của danh sách, địa chỉ được báo cho kernel |
| phần tử | **entry** | một nút trong danh sách; ở đây là field `__list` bên trong mỗi `pthread_mutex_t` |
| chèn, gỡ | **insert**, **remove** | thêm phần tử vào danh sách, hoặc bỏ phần tử ra |
| khối quản lý thread | **thread control block**, TCB | cấu trúc glibc quản lý một thread (`struct pthread`) |
| khe hở | **race window** | khoảng rất ngắn mà nếu thread chết đúng lúc đó thì trạng thái bị sai |
| ngủ | **sleep**, **block** | thread nằm trong kernel chờ, không dùng CPU |
| thread đang chờ | **waiter** | thread đang ngủ trong `futex_wait` để chờ mutex |
| giá trị chờ | **expected value** | đối số của `FUTEX_WAIT`: kernel chỉ cho ngủ nếu futex word còn bằng giá trị này |
| đánh thức | **wake** | kernel cho một thread đang chờ futex chạy tiếp |
| cờ | **flag** | bit đánh dấu một tùy chọn, ví dụ `FUT_OFF_MMSHARED` trong futex key |
| địa chỉ ảo | **virtual address** | địa chỉ mà process nhìn thấy, chưa đổi sang bộ nhớ vật lý |
| trang nhớ | **page** | đơn vị bộ nhớ vật lý mà kernel quản lý |
| hằng | **constant** | giá trị cố định đặt tên bằng `#define` hay `constexpr` |
| giao diện | **interface** | các hàm và kiểu mà một lớp hay thư viện cho dùng |
| đường nhanh | **fast path** | đoạn code xử lý trường hợp thường gặp, không gọi hàm phụ |
| tranh chấp | **contention** | thread muốn lấy mutex trong lúc thread khác đang giữ |
| khóa chết | **deadlock** | thread chờ một thứ không bao giờ xảy ra, ở đây là chờ chính mình |
| vòng chờ | **circular wait** | các thread chờ nhau thành vòng (A chờ B, B chờ A), một trong bốn điều kiện của deadlock |
| quay chờ | **spin** | chờ bằng cách lặp kiểm tra liên tục thay vì ngủ |
| kiểm lỗi | **error checking** | type `PTHREAD_MUTEX_ERRORCHECK`: dùng sai thì trả mã lỗi thay vì treo |
| đệ quy | **recursive** | type `PTHREAD_MUTEX_RECURSIVE`: chủ lock lại được, unlock đủ số lần mới nhả |
| bộ đếm khóa | **lock count** | số lần mutex recursive đang bị chủ lock chồng lên nhau |
| có hẹn giờ | **timed** | lock có giới hạn thời gian chờ, như `pthread_mutex_timedlock` |
| đọc-ghi | **reader-writer** | khóa cho nhiều thread cùng đọc, hoặc một thread ghi (`pthread_rwlock_t`) |
| dùng chung giữa process | **process-shared** | `PTHREAD_PROCESS_SHARED`: mutex đặt trong bộ nhớ dùng chung, khóa được từ nhiều process |
| thích nghi | **adaptive** | `PTHREAD_MUTEX_ADAPTIVE_NP` của glibc: quay chờ một lúc rồi mới ngủ |
| giao thức ưu tiên | **priority protocol** | cách mutex đổi ưu tiên của chủ: kế thừa ưu tiên hoặc trần ưu tiên |
| kế thừa ưu tiên | **priority inheritance** | `PTHREAD_PRIO_INHERIT`: chủ được nâng ưu tiên lên bằng thread chờ cao nhất |
| trần ưu tiên | **priority ceiling** | `PTHREAD_PRIO_PROTECT`: chủ chạy ở một mức ưu tiên cố định của mutex |
| nhật ký | **log** | bản ghi các bước đang làm dở, để làm tiếp hoặc hoàn tác sau sự cố |
| số thứ tự | **sequence number** | số tăng dần ghi kèm mỗi lần sửa, để biết lần sửa nào đã xong |
| hoàn tác | **rollback** | đưa dữ liệu về trạng thái trước khi bắt đầu sửa |
| mã lỗi | **error code** | số khác 0 mà hàm `pthread_*` trả về |
| mã nguồn | **source code** | code của glibc, kernel, libstdc++ được trích dẫn trong note |
| bản vá | **patch** | thay đổi code đề xuất để sửa một bug |
| nhánh | **branch** | dòng phát triển trong git (nhánh master), hoặc một đường rẽ trong code như một nhóm `case` của `switch` |
| ca thực tế | **real-world case** | đoạn code thật của một dự án đang được dùng, đối chiếu đúng phiên bản; xem mục 9 |
| giao dịch | **transaction** | nhóm thao tác đọc hoặc ghi database, được commit trọn vẹn hoặc không có hiệu lực gì |
| bản ghi | **record** | khối dữ liệu có định dạng cố định, như khối 4096 byte trong `boot/md-drive.ctl` |
| phân vùng | **partition** | một phần của ổ đĩa mang file system riêng, như phân vùng FAT chứa `boot/md-drive.ctl` |

Mutex có chủ (mục 2 của [mutex.md](../../mutex.md)): thread nào lock thì thread đó unlock. Vậy nếu chủ chết khi đang giữ khóa thì không còn ai có quyền unlock nữa. POSIX cho chọn cách xử lý qua thuộc tính robustness:

| Giá trị | Chủ chết khi đang giữ khóa thì |
|---|---|
| `PTHREAD_MUTEX_STALLED` (mặc định) | Mutex kẹt ở trạng thái bị giữ; mọi lần `pthread_mutex_lock` sau đó chờ mãi |
| `PTHREAD_MUTEX_ROBUST` | Lần lock kế tiếp lấy được khóa và trả `EOWNERDEAD`; dữ liệu bị coi là không nhất quán cho tới khi có người gọi `pthread_mutex_consistent()` |

```mermaid
flowchart TD
    A["Chủ đang giữ mutex thì chết<br/>return, pthread_exit, process bị SIGKILL"] --> Q{"Thuộc tính robustness"}
    Q -->|"PTHREAD_MUTEX_STALLED"| S["Thread sau gọi lock:<br/>chờ mãi"]
    Q -->|"PTHREAD_MUTEX_ROBUST"| R["Thread sau gọi lock:<br/>được khóa, trả EOWNERDEAD"]
    R --> F{"Sửa được dữ liệu?"}
    F -->|"được"| C["pthread_mutex_consistent rồi unlock:<br/>mutex dùng tiếp bình thường"]
    F -->|"không"| N["unlock luôn:<br/>mọi lần lock sau trả ENOTRECOVERABLE"]
```

Chuyện này không phải lý thuyết. Tài liệu kernel `Documentation/locking/robust-futexes.rst` (dòng 30-52) kể: yum segfault hay bị `kill -9` trong lúc giữ một `pthread_mutex_t` dùng chung với process khác, và cách duy nhất để nhả khóa đó là reboot máy. Lời giải là robust mutex, nay có ở cả ba tầng:

| Thành phần | Từ phiên bản | Nội dung |
|---|---|---|
| Linux | 2.6.17 | System call `set_robust_list`, `get_robust_list` |
| Linux | 2.6.28 | Chủ gọi `execve()` khi đang giữ khóa cũng được xử lý như chủ chết |
| glibc | 2.4 | API riêng của GNU: `pthread_mutexattr_setrobust_np`, `pthread_mutex_consistent_np` |
| glibc | 2.12 | Tên chuẩn `pthread_mutexattr_setrobust`, `pthread_mutex_consistent` |
| glibc | 2.34 | Tên `_np` bị đánh dấu deprecated |
| POSIX | POSIX.1-2008 (Issue 7) | `pthread_mutexattr_setrobust`, `pthread_mutex_consistent` vào chuẩn |

POSIX nói hai mức khác nhau (trang `pthread_mutex_lock`): nếu **process** chứa chủ kết thúc thì lần lock sau "shall" trả `EOWNERDEAD`; nếu chỉ **thread** chủ kết thúc còn process vẫn sống thì "may". Trên Linux mỗi thread là một task tự dọn danh sách robust của mình khi thoát, nên cả hai trường hợp đều nhận `EOWNERDEAD` (đo ở mục 6.1 và 6.4).

## 3. API

### 3.1. Thư viện chuẩn C++

`std::mutex`, `std::timed_mutex`, `std::recursive_mutex`, `std::shared_mutex` không có cách nào đặt robustness. Trong libstdc++ của GCC 11, `std::mutex` chỉ là một `pthread_mutex_t` khởi tạo cứng bằng `PTHREAD_MUTEX_INITIALIZER`:

| File của GCC 11 đã cài | Dòng | Nội dung |
|---|---:|---|
| `/usr/include/c++/11/bits/std_mutex.h` | 63 | `_M_mutex = __GTHREAD_MUTEX_INIT;` |
| `/usr/include/x86_64-linux-gnu/c++/11/bits/gthr-default.h` | 59 | `#define __GTHREAD_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER` |
| `/usr/include/c++/11/bits/std_mutex.h` | 98-105 | `lock()`: mọi mã khác 0 đều thành `__throw_system_error(__e)` |
| `/usr/include/c++/11/bits/std_mutex.h` | 108-112 | `try_lock()`: `return !__gthread_mutex_trylock(&_M_mutex);` |

Vậy mọi `std::mutex` đều là mutex kẹt. Quan trọng hơn, giao diện của nó không có chỗ cho `EOWNERDEAD`: `lock()` trả `void`, `try_lock()` trả `bool`, trong khi `EOWNERDEAD` nghĩa là "lấy được khóa, nhưng có chuyện". [`code/std_mutex_hack.cpp`](code/std_mutex_hack.cpp) thử ép một `std::mutex` thành robust bằng cách gọi `pthread_mutex_init()` lên `native_handle()` (về hình thức là undefined behavior, vì khởi tạo lại một mutex đã khởi tạo), rồi cho một thread chết trong lúc giữ nó:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/std_mutex_hack.cpp -o /tmp/std_mutex_hack && /tmp/std_mutex_hack
# -> lock_guard threw std::system_error: "Owner died", code 130
# -> pthread_mutex_consistent -> 0
# -> try_lock -> false
# -> pthread_mutex_consistent -> 0
```

`pthread_mutex_consistent()` trả `0` nghĩa là mutex đang không nhất quán: có thread đã nhận `EOWNERDEAD` và đang giữ nó. glibc không kiểm tra thread gọi `consistent` có giữ mutex hay không (mục 5.4), nhưng ở đây thread kia đã thoát, chỉ còn main. Tức là `std::lock_guard` ném exception **trong khi đã giữ khóa**, và vì constructor ném nên destructor không chạy, không ai unlock. Còn `try_lock()` báo "không lấy được" trong khi đã lấy được. Muốn robust trong C++ thì gọi thẳng pthread và tự bọc RAII như mục 3.2.

### 3.2. POSIX

| Hàm | Việc |
|---|---|
| `pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST)` | Bật robust trên attr, trước `pthread_mutex_init()`; giá trị khác `PTHREAD_MUTEX_STALLED` và `PTHREAD_MUTEX_ROBUST` trả `EINVAL` |
| `pthread_mutexattr_getrobust(&attr, &value)` | Đọc lại; attr mới khởi tạo có giá trị `PTHREAD_MUTEX_STALLED` |
| `pthread_mutex_lock`, `pthread_mutex_trylock`, `pthread_mutex_timedlock` | Thêm hai kết quả: `EOWNERDEAD` (đã giữ khóa) và `ENOTRECOVERABLE` (không giữ khóa) |
| `pthread_cond_wait`, `pthread_cond_timedwait` | Cũng trả `EOWNERDEAD` khi lấy lại mutex sau lúc chờ |
| `pthread_mutex_consistent(&mutex)` | Báo "dữ liệu đã sửa xong"; chỉ hợp lệ khi đang giữ mutex sau `EOWNERDEAD` |
| `pthread_mutex_unlock(&mutex)` | Gọi khi chưa consistent nghĩa là "không sửa được": mutex chuyển sang không khôi phục được |
| `pthread_mutex_destroy(&mutex)` | Việc duy nhất POSIX cho làm với một mutex không khôi phục được |

Khởi tạo một robust mutex:

```cpp
#include <pthread.h>

int InitRobustMutex(pthread_mutex_t* mutex) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    const int rc = pthread_mutex_init(mutex, &attr);
    pthread_mutexattr_destroy(&attr);
    return rc;
}
```

Mọi chỗ lock, kể cả `pthread_cond_wait`, đều phải xử lý `EOWNERDEAD`, nên trong C++ đáng gom về một lớp RAII duy nhất (mục 4 của [mutex.md](../../mutex.md)). Lớp dưới đây chỉ trả về bình thường khi thread đã giữ khóa **và** dữ liệu nhất quán; `repair()` chỉ chạy sau `EOWNERDEAD`:

```cpp
#include <pthread.h>

#include <cerrno>
#include <system_error>

// RAII lock for a robust mutex. repair() runs only after EOWNERDEAD; it
// must make the protected data consistent and return true, or return
// false to give the mutex up for good (ENOTRECOVERABLE for everyone).
class RobustLockGuard {
public:
    template <typename Repair>
    RobustLockGuard(pthread_mutex_t& target, Repair repair) : mutex(target) {
        int rc = pthread_mutex_lock(&mutex);
        if (rc == EOWNERDEAD) {
            bool repaired = false;
            try {
                repaired = repair();
            } catch (...) {
                pthread_mutex_unlock(&mutex);
                throw;
            }
            if (repaired)
                rc = pthread_mutex_consistent(&mutex);
            else
                rc = ENOTRECOVERABLE;
            if (rc != 0)
                pthread_mutex_unlock(&mutex);
        }
        if (rc != 0)
            throw std::system_error(rc, std::generic_category(), "robust mutex");
    }

    ~RobustLockGuard() { pthread_mutex_unlock(&mutex); }

    RobustLockGuard(const RobustLockGuard&) = delete;
    RobustLockGuard& operator=(const RobustLockGuard&) = delete;

private:
    pthread_mutex_t& mutex;
};
```

Ba điểm cố ý:

- `repair()` trả `false` hay ném exception đều dẫn tới unlock mà không consistent: thà mọi người nhận `ENOTRECOVERABLE` còn hơn chạy tiếp trên dữ liệu hỏng.
- Mọi đường ném exception sau khi đã giữ khóa đều unlock trước, vì destructor không chạy khi constructor ném (đúng cái bẫy của `std::lock_guard` ở mục 3.1).
- Dùng `pthread_mutex_lock`, không dùng `pthread_mutex_trylock`: `trylock` của glibc 2.35 có bug với mutex không khôi phục được (mục 6.5).

Chạy thử các đường đó bằng [`code/robust_guard.cpp`](code/robust_guard.cpp) (cùng lớp trên, thêm `main`):

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/robust_guard.cpp -o /tmp/robust_guard && /tmp/robust_guard
# -> nobody died               : locked, data consistent
# ->   repair() runs, returns true
# -> owner died, repaired      : locked, data consistent
# -> next lock                 : locked, data consistent
# ->   repair() runs, returns false
# -> owner died, repair gave up: exception "robust mutex: State not recoverable"
# -> next lock                 : exception "robust mutex: State not recoverable"
# ->   repair() runs, throws
# -> owner died, repair threw  : exception "disk full"
# -> next lock                 : exception "robust mutex: State not recoverable"
```

`repair()` không chạy khi không ai chết; sau khi bỏ cuộc thì lần lock sau nhận `ENOTRECOVERABLE` chứ không nhận dữ liệu hỏng.

### 3.3. Phần riêng của glibc và Linux

| Điểm | Chi tiết | Kiểm ở đâu |
|---|---|---|
| Tên `_np` cũ | `pthread_mutexattr_setrobust_np`, `pthread_mutexattr_getrobust_np`, `pthread_mutex_consistent_np` và hai hằng `PTHREAD_MUTEX_ROBUST_NP`, `PTHREAD_MUTEX_STALLED_NP` có từ glibc 2.4. Từ 2.34 ba hàm mang `__attribute_deprecated_msg__`; hai hằng chỉ còn là alias trong enum, không bị đánh dấu | `/usr/include/pthread.h` dòng 72, 74, 861, 938, 954; `pthread_mutexattr_setrobust(3)` |
| `execve()` | Chủ gọi `execve()` khi đang giữ khóa thì người sau cũng nhận `EOWNERDEAD`; POSIX không nói tới trường hợp này | `get_robust_list(2)`, `pthread_mutexattr_setrobust(3)`, đo ở mục 6.4 |
| Ghép với trần ưu tiên | Robust + `PTHREAD_PRIO_PROTECT`: `pthread_mutex_init` trả `ENOTSUP`; robust + `PTHREAD_PRIO_INHERIT` thì được | `nptl/pthread_mutex_init.c` dòng 81-84, đo ở mục 4 |
| futex luôn là loại shared | Kể cả khi không đặt `PTHREAD_PROCESS_SHARED` | mục 5.5 |
| Giới hạn 2048 | Kernel chỉ dọn 2048 robust mutex mới nhất của một thread | mục 5.3 |
| `destroy` không kiểm tra | `pthread_mutex_destroy` trên robust mutex đang bị giữ trả `0`; mutex thường trả `EBUSY` | `nptl/pthread_mutex_destroy.c` dòng 31-34, đo ở mục 4 |
| Bug của `trylock` | `pthread_mutex_trylock` trên mutex không khôi phục được để lại mutex bị khóa | mục 6.5 |

## 4. Ngữ nghĩa chính xác

Mọi ô của bảng dưới đây đều đo được, không chép từ manual. Phần lớn từ [`code/semantics.cpp`](code/semantics.cpp); lần lock lại sẽ tự khóa chết được đo bằng `pthread_mutex_timedlock` 100 ms để chương trình không treo:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/semantics.cpp -o /tmp/semantics && /tmp/semantics
# -> default robustness                                   -> 0 (PTHREAD_MUTEX_STALLED = 0)
# -> setrobust(attr, 2)                                   -> EINVAL
# -> init robust + PTHREAD_PRIO_INHERIT                   -> 0
# -> init robust + PTHREAD_PRIO_PROTECT                   -> EOPNOTSUPP
# -> robust NORMAL: unlock while unlocked                 -> EPERM
# -> robust NORMAL: unlock from a non-owner thread        -> EPERM
# -> robust NORMAL: consistent while consistent           -> EINVAL
# -> robust NORMAL: relock by owner (timedlock 100 ms)    -> ETIMEDOUT
# -> robust ERRORCHECK: unlock while unlocked             -> EPERM
# -> robust ERRORCHECK: unlock from a non-owner thread    -> EPERM
# -> robust ERRORCHECK: relock by owner                   -> EDEADLK
# -> robust RECURSIVE: unlock while unlocked              -> EPERM
# -> robust RECURSIVE: unlock from a non-owner thread     -> EPERM
# -> robust RECURSIVE: relock by owner                    -> 0
# -> robust RECURSIVE: owner died 3 levels deep: lock     -> EOWNERDEAD
# -> robust RECURSIVE: unlock once, other thread trylock  -> 0
# -> owner died: trylock                                  -> EOWNERDEAD
# -> owner died: timedlock                                -> EOWNERDEAD
# -> owner died, next owner died before consistent: lock  -> EOWNERDEAD
# -> cond_wait, signaler exited holding the mutex         -> EOWNERDEAD
# -> non-robust: consistent                               -> EINVAL
# -> non-robust: destroy while locked                     -> EBUSY
# -> robust: destroy while locked                         -> 0
```

Chạy 3 lần, output giống hệt nhau. `EOPNOTSUPP` là tên mà `strerrorname_np` in cho `ENOTSUP`: trên Linux hai tên cùng giá trị 95 (`/usr/include/x86_64-linux-gnu/bits/errno.h` dòng 30 định nghĩa `ENOTSUP` là `EOPNOTSUPP`, `/usr/include/asm-generic/errno.h` dòng 78 cho nó giá trị 95).

Vòng đời của một robust mutex:

```mermaid
flowchart LR
    U["Tự do"] -->|"lock: 0"| H["Đang giữ, nhất quán"]
    H -->|"unlock: 0"| U
    H -->|"chủ chết hoặc execve"| D["Chủ đã chết<br/>kernel bật FUTEX_OWNER_DIED"]
    D -->|"lock, trylock, timedlock, cond_wait:<br/>EOWNERDEAD"| I["Đang giữ, không nhất quán"]
    I -->|"chủ mới cũng chết"| D
    I -->|"pthread_mutex_consistent: 0"| H
    I -->|"unlock khi chưa consistent"| N["Không khôi phục được"]
    N -->|"destroy rồi init lại"| U
```

| Tình huống | Gọi | Kết quả đo được | Giữ khóa sau đó |
|---|---|---|:---:|
| Chủ chết khi đang giữ, dù mình đang chờ sẵn hay mới tới | `lock`, `trylock`, `timedlock` | `EOWNERDEAD` (mục 6.1, 6.4) | Có |
| Đang chờ trong `pthread_cond_wait`; thread kia signal rồi chết khi giữ mutex | `pthread_cond_wait` | `EOWNERDEAD` | Có |
| Người nhận `EOWNERDEAD` cũng chết trước khi consistent | `lock` | `EOWNERDEAD` lần nữa | Có |
| Chủ là process khác và gọi `execve` khi đang giữ | `lock` | `EOWNERDEAD`, dù process đó vẫn sống (mục 6.4) | Có |
| Sau `EOWNERDEAD`, dữ liệu đã sửa | `pthread_mutex_consistent` | `0` (mục 6.1) | Có |
| Sau `EOWNERDEAD`, không sửa được | `unlock` khi chưa consistent | `0`, mutex thành không khôi phục được (mục 6.2) | Không |
| Mutex không khôi phục được | `lock`, `timedlock` | `ENOTRECOVERABLE` (mục 6.2, 6.5) | Không |
| Mutex không khôi phục được | `trylock` | `ENOTRECOVERABLE`, nhưng mutex **vẫn bị khóa** (mục 6.5) | Có |
| Mutex không khôi phục được | `destroy` rồi `init` lại | `0`, dùng lại được (mục 6.2) | Không |
| Mutex đang nhất quán, hoặc mutex không robust | `pthread_mutex_consistent` | `EINVAL` | - |
| Mutex tự do, hoặc thread khác đang giữ | `unlock` | `EPERM`, với mọi type kể cả NORMAL | - |
| Chủ lock lại, type NORMAL / ERRORCHECK / RECURSIVE | `lock` | Tự khóa chết (`timedlock` hết giờ: `ETIMEDOUT`) / `EDEADLK` / `0` | - |
| Type RECURSIVE, chủ chết khi đang lock chồng 3 lần | `lock`, `consistent`, rồi `unlock` một lần | Mutex được nhả ngay: thread khác `trylock` được `0` | Không |
| Robust mutex đang bị giữ | `pthread_mutex_destroy` | `0`; mutex thường thì `EBUSY` | - |
| Thread chết khi giữ 2100 robust mutex | `trylock` từng cái | 2048 cái `EOWNERDEAD`, 52 cái `EBUSY` mãi mãi (mục 5.3) | - |
| Ghép với `PTHREAD_PRIO_PROTECT` / `PTHREAD_PRIO_INHERIT` | `pthread_mutex_init` | `ENOTSUP` / `0` | - |

So với mutex kẹt, robust đổi đúng một cột trong bảng của POSIX (trang `pthread_mutex_lock`): unlock khi không phải chủ luôn là lỗi có mã, kể cả với type NORMAL. glibc làm được vậy vì futex word của robust mutex chứa TID của chủ, nên unlock chỉ cần so TID đó với TID của thread gọi (`nptl/pthread_mutex_unlock.c` dòng 139-145).

| Type | Chủ lock lại | Unlock khi không phải chủ, mutex kẹt | Unlock khi không phải chủ, robust |
|---|---|---|---|
| NORMAL | Khóa chết | Undefined behavior | Báo lỗi (`EPERM`) |
| ERRORCHECK | Báo lỗi (`EDEADLK`) | Báo lỗi | Báo lỗi |
| RECURSIVE | Tăng bộ đếm khóa | Báo lỗi | Báo lỗi |
| DEFAULT | Undefined behavior | Undefined behavior | Báo lỗi |

## 5. Cài đặt trên Linux

Ba bên cùng làm: glibc giữ futex word và danh sách robust của từng thread, kernel dọn khi thread chết, rồi glibc ở lần lock kế tiếp biến dấu vết kernel để lại thành `EOWNERDEAD`. libstdc++ không tham gia (mục 3.1). Code glibc trích ở đây là bản upstream 2.35; mọi hành vi đo trên bản Ubuntu `2.35-0ubuntu3.15` đều khớp với nó.

### 5.1. Futex word của robust mutex

Futex word của robust mutex chứa TID của chủ. Với mutex thường, futex word chỉ có ba giá trị 0, 1, 2, còn TID của chủ nằm riêng ở field `__owner` (mục 3 của [mutex.md](../../mutex.md)). Robust mutex thì lock bằng một lệnh CAS đổi 0 thành **TID của chính thread lock** (`nptl/pthread_mutex_lock.c` dòng 211-217), nên bản thân futex word cho biết ai đang giữ:

$$
\texttt{word} = b_{31} \cdot 2^{31} + b_{30} \cdot 2^{30} + \texttt{TID}, \qquad 0 \le \texttt{TID} < 2^{30}
$$

| Bit | Hằng trong `include/uapi/linux/futex.h` (kernel v6.8) | Ai đặt, khi nào |
|---:|---|---|
| 31 | `FUTEX_WAITERS` = `0x80000000` (dòng 152) | Thread sắp ngủ chờ, ngay trước `futex_wait` |
| 30 | `FUTEX_OWNER_DIED` = `0x40000000` (dòng 160) | Kernel, khi chủ chết mà chưa unlock |
| 0-29 | `FUTEX_TID_MASK` = `0x3fffffff` (dòng 165) | Thread lock, ghi TID của nó |

Đo ở mục 6.1 và 6.3 thấy rõ khác biệt:

| Lúc | Robust | Mutex thường |
|---|---|---|
| Worker vừa lock | `0x0011307b`, đúng TID 1126523 của worker | `0x00000001` |
| Main đang chờ | `0x8011307b`: thêm bit `FUTEX_WAITERS` | `0x00000002` |
| TID của chủ nằm ở đâu | Trong futex word | Chỉ trong field `__owner` |

Kernel chỉ đọc futex word, không biết gì về `__owner`. Đó là lý do kernel giúp được robust mutex mà không giúp được mutex thường: nhìn vào số 1 hay 2, không ai biết chủ là ai.

### 5.2. Danh sách robust của từng thread

Lúc thread chết, kernel không thể quét mọi mutex trong bộ nhớ để tìm cái nào đang bị giữ. Thiết kế cũ quét mọi vùng nhớ của process ở mỗi lần thread thoát và bị bỏ vì quá chậm (`robust-futexes.rst` dòng 54-84). Thiết kế đang dùng: mỗi thread tự giữ một danh sách liên kết các robust mutex mà nó đang giữ, ngay trong user space, và chỉ báo cho kernel **đầu danh sách**, một lần trong đời thread, bằng system call `set_robust_list`.

Đầu danh sách là ABI giữa glibc và kernel (`struct robust_list_head`, `include/uapi/linux/futex.h` dòng 122-147):

| Field | Nghĩa |
|---|---|
| `list` | Con trỏ tới phần tử đầu tiên; danh sách rỗng thì trỏ về chính đầu danh sách |
| `futex_offset` | Khoảng cách từ một phần tử tới futex word của mutex chứa phần tử đó |
| `list_op_pending` | Mutex đang được lock hay unlock dở dang, để kernel vẫn xử lý được nếu thread chết đúng lúc đó |

glibc đặt cấu trúc này ngay trong khối quản lý thread (`robust_head` trong `struct pthread`, `nptl/descr.h` dòng 180-181), gọi `set_robust_list` cho main thread trong `__tls_init_tp` (`sysdeps/nptl/dl-tls_init_tp.c` dòng 84-101) và cho mỗi thread mới trong `start_thread` (`nptl/pthread_create.c` dòng 377-385). Trên Linux x86-64 lời gọi này vô điều kiện (`__ASSUME_SET_ROBUST_LIST` bằng 1, `sysdeps/unix/sysv/linux/kernel-features.h` dòng 55; `kernel-features.h` riêng của ARM, RISC-V, m68k, SPARC 32 bit và MIPS I có thể `#undef` hằng này), nên chương trình không dùng robust mutex nào cũng có nó:

```bash
strace -e trace=set_robust_list /bin/true
# -> set_robust_list(0x774190060a20, 24)     = 0
# -> +++ exited with 0 +++
```

24 là kích thước của `struct robust_list_head`: ba word 8 byte.

Phần tử của danh sách nằm ngay trong `pthread_mutex_t`: field `__list` (`/usr/include/x86_64-linux-gnu/bits/struct_mutex.h` dòng 36). [`code/robust_list.cpp`](code/robust_list.cpp) lấy lại đầu danh sách bằng `get_robust_list` rồi tự đi theo nó, đúng như kernel sẽ làm khi thread chết. Thread lock lần lượt `robustA`, một mutex thường `normal`, rồi `robustB`:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/robust_list.cpp -o /tmp/robust_list && /tmp/robust_list
# -> head = 0x78bb53cdba20, length = 24, head - pthread_self() = 736
# -> futex_offset = -32, list_op_pending = (nil)
# -> &robustA = 0x614b9ee590c0, &robustB = 0x614b9ee59080, &normal = 0x614b9ee59040
# -> nothing held     : head -> head
# -> A, normal, B held: head -> 0x614b9ee590a0 (robustB) -> 0x614b9ee590e0 (robustA) -> head
# -> A unlocked       : head -> 0x614b9ee590a0 (robustB) -> head
# -> all unlocked     : head -> head
strace -e trace=set_robust_list /tmp/robust_list 2>&1 | head -2
# -> set_robust_list(0x7e17bbb7ba20, 24)     = 0
# -> head = 0x7e17bbb7ba20, length = 24, head - pthread_self() = 736
```

Đọc kết quả:

- Địa chỉ glibc truyền cho `set_robust_list` chính là `head` mà chương trình đọc lại (lần chạy thứ hai, dưới `strace`). Nó cách `pthread_self()` 736 byte: đầu danh sách nằm ngay trong khối quản lý thread, vì trên glibc `pthread_t` là địa chỉ của khối đó (mục 7 của [posix_thread.md](../../../thread/posix_thread/posix_thread.md)).
- `futex_offset = -32`: futex word (`__lock`, offset 0 của `pthread_mutex_t`) nằm trước phần tử (`__list.__next`, offset 32) đúng 32 byte. Phần tử của `robustB` ở `...0a0`, bằng `&robustB` (`...080`) cộng 32.
- Mutex lock sau đứng đầu danh sách (B trước A). Mutex thường `normal` không có trong danh sách dù đang bị giữ.
- Unlock thì phần tử được gỡ ra; không giữ gì thì danh sách trỏ về `head`.

```mermaid
flowchart LR
    H["robust_head<br/>trong struct pthread"] -->|"list"| B["robustB.__list.__next"]
    B -->|"next"| A["robustA.__list.__next"]
    A -->|"next"| H
    B -.->|"futex_offset = -32"| BW["robustB.__lock = TID"]
    A -.->|"futex_offset = -32"| AW["robustA.__lock = TID"]
```

Còn một khe hở: giữa lúc CAS thành công và lúc phần tử được chèn vào danh sách, thread có thể bị giết. `list_op_pending` lấp khe đó. glibc ghi địa chỉ phần tử vào `list_op_pending` **trước** khi lock (`nptl/pthread_mutex_lock.c` dòng 192-193) và chỉ xóa sau khi chèn xong (dòng 346-349); unlock làm ngược lại (`nptl/pthread_mutex_unlock.c` dòng 157-162 và 186). Thread chết ở giữa thì kernel vẫn thấy mutex qua `list_op_pending`.

### 5.3. Dọn dẹp trong kernel

Khi thread chết, kernel dọn các robust mutex mà thread đó còn giữ. Mọi task khi thoát đều đi qua đường này trong kernel v6.8:

| Bước | Hàm | Vị trí |
|---:|---|---|
| 1 | `do_exit` | `kernel/exit.c` dòng 811, gọi `exit_mm()` ở dòng 858 |
| 2 | `exit_mm` -> `exit_mm_release` | `kernel/exit.c` dòng 542, `kernel/fork.c` dòng 1648 |
| 3 | `futex_exit_release` -> `futex_cleanup` | `kernel/futex/core.c` dòng 1141, 1040 |
| 4 | `exit_robust_list` | `kernel/futex/core.c` dòng 798 |
| 5 | `handle_futex_death`, cho từng phần tử và cho `list_op_pending` | `kernel/futex/core.c` dòng 659 |

Với mỗi phần tử, `handle_futex_death` làm ba việc:

1. Nếu 30 bit thấp của futex word không phải TID của thread đang chết thì bỏ qua phần tử đó (dòng 710 và 718).
2. Tính futex word mới (dòng 731) rồi ghi bằng cmpxchg (dòng 742): giữ bit `FUTEX_WAITERS`, bật bit `FUTEX_OWNER_DIED`, **xóa TID**:

$$
w_{\text{new}} = \left( w \mathbin{\&} \texttt{FUTEX\_WAITERS} \right) \mid \texttt{FUTEX\_OWNER\_DIED}
$$

3. Nếu bit `FUTEX_WAITERS` đang bật thì đánh thức đúng một thread đang chờ (dòng 766-768). Điều kiện ở dòng 766 bỏ qua mutex kế thừa ưu tiên: thread chờ của mutex đó được đánh thức qua `exit_pi_state_list` (dòng 968).

Có một trường hợp riêng cho phần tử lấy từ `list_op_pending`: nếu phần TID của futex word đã là 0, ví dụ thread chết ngay sau khi nhả khóa mà chưa kịp gọi `FUTEX_WAKE`, kernel không sửa futex word mà chỉ đánh thức một thread đang chờ (dòng 674-716). Không có lần đánh thức đó, thread đang chờ sẽ ngủ mãi dù mutex đã tự do.

Phần còn lại kernel không biết gì: `robust-futexes.rst` (dòng 196) viết *"User-space does the rest of the cleanup"*. Cũng ở bước 2 (`exit_mm_release`), ngay sau robust list, kernel xóa TID ở địa chỉ `CLONE_CHILD_CLEARTID` và đánh thức futex mà `pthread_join` đang chờ (`kernel/fork.c` dòng 1627; mục 4 của [posix_thread.md](../../../thread/posix_thread/posix_thread.md)): cùng một ý tưởng, kernel ghi vào bộ nhớ user space lúc thread chết.

```mermaid
sequenceDiagram
    participant W as Worker
    participant M as Main
    participant K as Kernel
    W->>W: CAS futex word từ 0 thành TID, chèn mutex vào robust list
    M->>M: lock thấy word là TID của worker, bật FUTEX_WAITERS
    M->>K: futex FUTEX_WAIT
    W->>K: return từ hàm thread, do_exit
    K->>K: exit_robust_list thấy word mang TID của worker
    K->>K: word = FUTEX_WAITERS + FUTEX_OWNER_DIED, TID bị xóa
    K->>M: đánh thức một thread đang chờ
    M->>M: thấy FUTEX_OWNER_DIED, CAS word thành TID của main
    M->>M: __owner = INT_MAX, trả EOWNERDEAD
```

**Giới hạn 2048.** Kernel không tin danh sách ở user space: gặp địa chỉ hỏng thì dừng âm thầm, và đi quá `ROBUST_LIST_LIMIT` phần tử thì cũng dừng (`kernel/futex/core.c` dòng 802 và 848), để một danh sách vòng tròn không giữ kernel mãi. `robust-futex-ABI.rst` (dòng 179) ghi giới hạn là "1 million", nhưng hằng trong code là 2048 (`include/uapi/linux/futex.h` dòng 171). Đo bằng [`code/list_limit.cpp`](code/list_limit.cpp): một thread lock 2100 robust mutex rồi thoát:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/list_limit.cpp -o /tmp/list_limit && /tmp/list_limit
# -> ROBUST_LIST_LIMIT = 2048, mutexes held at exit = 2100
# -> trylock -> EOWNERDEAD: 2048 (index 52 to 2099)
# -> trylock -> EBUSY:      52 (locked forever by a dead thread)
```

Code đúng: danh sách xếp mutex mới nhất ở đầu, kernel dọn 2048 cái đầu, còn $2100 - 2048 = 52$ mutex lock sớm nhất bị giữ mãi bởi một thread đã chết.

**`execve()` cũng dọn.** `begin_new_exec` gọi `exec_mmap` (`fs/exec.c` dòng 1310), và `exec_mmap` gọi `exec_mm_release` (dòng 1004), hàm này gọi `futex_exec_release` (`kernel/futex/core.c` dòng 1123): robust list được xử lý trước khi chương trình mới chạy, vì vùng nhớ chứa danh sách sắp bị bỏ. Đo ở mục 6.4.

### 5.4. glibc ở lần lock kế tiếp

"Không nhất quán" và "không khôi phục được" chỉ tồn tại trong field `__owner` của glibc, dưới dạng hai giá trị đặc biệt (`sysdeps/nptl/pthreadP.h` dòng 62 và 64): `PTHREAD_MUTEX_INCONSISTENT` là `INT_MAX` $= 2^{31} - 1 = 2147483647$, `PTHREAD_MUTEX_NOTRECOVERABLE` là $2^{31} - 2 = 2147483646$. Kernel chỉ biết bit `FUTEX_OWNER_DIED`.

| Bước | Code glibc 2.35 | `__owner` đo được (mục 6.1, 6.2) |
|---|---|---:|
| Lock thấy `FUTEX_OWNER_DIED`: CAS futex word thành TID của mình (giữ bit `FUTEX_WAITERS`), chèn vào danh sách robust, đặt `__owner`, trả `EOWNERDEAD` | `nptl/pthread_mutex_lock.c` dòng 220-265 | 2147483647 |
| `pthread_mutex_consistent`: nếu `__owner` là `INT_MAX` thì đổi thành TID của thread gọi, không thì `EINVAL` | `nptl/pthread_mutex_consistent.c` dòng 28-33 | 1126522 |
| Unlock khi `__owner` vẫn là `INT_MAX`: đổi thành `INT_MAX - 1` | `nptl/pthread_mutex_unlock.c` dòng 150-153 | 2147483646 |
| Lock thấy `__owner` là `INT_MAX - 1`: nhả futex word, trả `ENOTRECOVERABLE` | `nptl/pthread_mutex_lock.c` dòng 329-340 | - |

Bảng này cho thấy `pthread_mutex_consistent()` không kiểm tra gì về dữ liệu: nó chỉ đổi một field. Dữ liệu đã đúng hay chưa là lời hứa của người gọi.

### 5.5. Loại futex của robust mutex

Futex của robust mutex luôn là loại shared. Khi đánh thức thread chờ lúc dọn robust list, kernel luôn dùng futex wake loại shared (`FLAGS_SHARED`, `kernel/futex/core.c` dòng 767). Với cùng một địa chỉ trong bộ nhớ ẩn danh, futex key của loại shared có thêm cờ `FUT_OFF_MMSHARED` (dòng 364) còn của loại private thì không (dòng 255-269), nên một thread chờ bằng futex private sẽ không khớp với lần wake đó. Vì vậy glibc cho mọi robust mutex dùng futex shared, kể cả khi không đặt `PTHREAD_PROCESS_SHARED`. Comment ở `nptl/pthread_mutex_init.c` dòng 132-133 nói đúng lý do này (*"The kernel when waking robust mutexes on exit never uses FUTEX_PRIVATE_FLAG FUTEX_WAKE"*), dòng 134-136 bật bit pshared cho robust mutex, và `PTHREAD_ROBUST_MUTEX_PSHARED(m)` luôn là `LLL_SHARED` (`sysdeps/nptl/pthreadP.h` dòng 139). `strace` thấy được điều đó, cùng với việc kernel tự đánh thức thread chờ:

```bash
strace -f -e trace=set_robust_list,futex /tmp/owner_died recover 2>&1 >/dev/null
# -> set_robust_list(0x79515ffaf6a0, 24)     = 0
# -> strace: Process 1126737 attached
# -> [pid 1126737] set_robust_list(0x79515fe00920, 24) = 0
# -> [pid 1126736] futex(0x64d882f1a060, FUTEX_WAIT, 2148610385, NULL) = 0
# -> [pid 1126737] +++ exited with 0 +++
# -> futex(0x64d882f1a060, FUTEX_WAKE, 1)    = 0
# -> strace: Process 1126738 attached
# -> [pid 1126736] futex(0x79515fe00910, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 1126738, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> [pid 1126738] set_robust_list(0x79515fe00920, 24) = 0
# -> [pid 1126736] <... futex resumed>)      = 0
# -> [pid 1126738] +++ exited with 0 +++
# -> +++ exited with 0 +++
timeout 2 strace -f -e trace=futex /tmp/owner_died stalled 2>&1 >/dev/null; echo "exit status: $?"
# -> strace: Process 1126745 attached
# -> [pid 1126744] futex(0x6347fa070060, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> [pid 1126745] +++ exited with 0 +++
# -> strace: Process 1126744 detached
# -> exit status: 124
```

Đọc kết quả:

- Main, worker và thread thứ ba đều gọi `set_robust_list` một lần lúc bắt đầu.
- Main chờ robust mutex bằng `FUTEX_WAIT`, không có `_PRIVATE`. Giá trị chờ $2148610385 = 2^{31} + 1126737$, tức bit `FUTEX_WAITERS` cộng TID của worker. Mutex thường thì chờ bằng `FUTEX_WAIT_PRIVATE` với giá trị 2.
- `FUTEX_WAIT` của main trả `0` mà **không thread nào gọi `FUTEX_WAKE` trước đó**: người đánh thức là kernel, trong lúc dọn worker. `FUTEX_WAKE` duy nhất là của main khi unlock sau này, vì bit `FUTEX_WAITERS` còn nằm trong futex word (glibc giữ bit đó khi lấy lại khóa).
- `FUTEX_WAIT_BITSET` trên địa chỉ `...910` là `pthread_join` chờ thread thứ ba qua `CLONE_CHILD_CLEARTID`, cũng được kernel đánh thức lúc thread đó thoát.
- Với mutex thường, worker thoát xong thì `FUTEX_WAIT_PRIVATE` của main không bao giờ trả về, tới khi `timeout` giết cả hai.

Futex shared cũng đắt hơn một chút ở phía kernel: với futex private, kernel chỉ cần địa chỉ ảo để dựng futex key (*"PROCESS_PRIVATE futexes are fast"*, `kernel/futex/core.c` dòng 248-269), còn futex shared phải gọi `get_user_pages_fast` để tìm trang nhớ thật (dòng 276).

## 6. Kết quả đo

Các chương trình trong mục này in thêm futex word (`__data.__lock`) và field `__owner` (`__data.__owner`). Đây là field nội bộ của glibc, đọc ra chỉ để thấy cơ chế; code thật không được đụng vào.

### 6.1. Thread chết khi giữ khóa

Thread đang chờ nhận `EOWNERDEAD`, rồi khôi phục mutex bằng `pthread_mutex_consistent()`. [`code/owner_died.cpp`](code/owner_died.cpp): worker lock mutex, đợi tới khi thấy main đã vào chờ (bit `FUTEX_WAITERS` bật), rồi return mà không unlock.

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/owner_died.cpp -o /tmp/owner_died
/tmp/owner_died recover
# -> worker: tid = 1126523 (0x0011307b), locked, lock word = 0x0011307b, owner field = 1126523
# -> main:   tid = 1126522, calling pthread_mutex_lock
# -> worker: main is waiting, lock word = 0x8011307b, exiting without unlock
# -> main:   pthread_mutex_lock -> EOWNERDEAD, lock word = 0x8011307a, owner field = 2147483647
# -> main:   pthread_mutex_consistent -> 0, owner field = 1126522
# -> main:   pthread_mutex_unlock -> 0, owner field = 0
# -> main:   pthread_mutex_lock again -> 0
# -> thread: tid = 1126524, pthread_mutex_lock -> 0
```

Đọc kết quả:

- Futex word lúc worker giữ đúng bằng TID của worker; khi main vào chờ thì thêm bit 31.
- Main đang ngủ trong `pthread_mutex_lock` thì được đánh thức, nhận `EOWNERDEAD` và **đã giữ khóa**: futex word giờ là TID của main (`0x11307a`) cộng bit 31.
- `__owner` là `INT_MAX`, dấu "không nhất quán" của glibc. `pthread_mutex_consistent` đổi nó thành TID của main; từ đó mutex dùng như thường, kể cả từ thread khác.
- Đây là trường hợp chỉ thread chết còn process vẫn sống, trường hợp POSIX chỉ nói "may". Linux vẫn báo.

### 6.2. Unlock mà không consistent

Unlock mà không consistent làm mọi lần lock sau trả `ENOTRECOVERABLE`.

```bash
/tmp/owner_died giveup
# -> worker: tid = 1126527 (0x0011307f), locked, lock word = 0x0011307f, owner field = 1126527
# -> main:   tid = 1126526, calling pthread_mutex_lock
# -> worker: main is waiting, lock word = 0x8011307f, exiting without unlock
# -> main:   pthread_mutex_lock -> EOWNERDEAD, lock word = 0x8011307e, owner field = 2147483647
# -> main:   pthread_mutex_unlock -> 0, owner field = 2147483646
# -> main:   pthread_mutex_lock again -> ENOTRECOVERABLE
# -> thread: tid = 1126528, pthread_mutex_lock -> ENOTRECOVERABLE
# -> main:   pthread_mutex_destroy -> 0
# -> main:   after init again, pthread_mutex_lock -> 0
```

Đọc kết quả:

- Unlock vẫn trả `0`, nhưng `__owner` thành `INT_MAX - 1`: mutex không khôi phục được.
- Từ đó mọi `pthread_mutex_lock`, của main hay của thread khác, đều trả `ENOTRECOVERABLE` và không giữ khóa.
- Chỉ còn cách `pthread_mutex_destroy` rồi `pthread_mutex_init` lại. Trong chương trình thật, việc đó chỉ an toàn khi chắc chắn không thread hay process nào đang dùng hay đang chờ mutex (POSIX `pthread_mutexattr_getrobust`, phần APPLICATION USAGE).

### 6.3. Mutex không robust

Với mutex không robust, thread đang chờ treo mãi. Cùng kịch bản, mutex mặc định:

```bash
timeout 2 /tmp/owner_died stalled; echo "exit status: $?"
# -> worker: tid = 1126532 (0x00113084), locked, lock word = 0x00000001, owner field = 1126532
# -> main:   tid = 1126531, calling pthread_mutex_lock
# -> worker: main is waiting, lock word = 0x00000002, exiting without unlock
# -> exit status: 124
```

`124` là mã của `timeout`: main không bao giờ ra khỏi `pthread_mutex_lock`. Futex word chỉ là 1 rồi 2; TID của worker nằm ở `__owner`, field mà kernel không biết, và mutex này không có trong danh sách robust nào. Không lỗi, không cảnh báo, chỉ có một thread ngủ mãi: giống deadlock (mục 5 của [mutex.md](../../mutex.md)) mà không cần vòng chờ nào.

### 6.4. Giữa hai process

Process con giữ khóa rồi bị `SIGKILL` hoặc gọi `execve`. Đây là chỗ robust mutex thật sự có ích. [`code/process_died.cpp`](code/process_died.cpp) đặt mutex trong một vùng `mmap(MAP_SHARED | MAP_ANONYMOUS)` tạo trước `fork()`, vừa `PTHREAD_PROCESS_SHARED` vừa robust (cách đặt mutex vào bộ nhớ dùng chung xem [note process_shared_mutex](../process_shared_mutex/process_shared_mutex.md)). Mutex bảo vệ hai tài khoản với bất biến A + B = 100. Process con lock, trừ 30 ở A, rồi bị process cha giết bằng `SIGKILL` trước khi kịp cộng vào B:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/process_died.cpp -o /tmp/process_died
/tmp/process_died kill
# -> child:  pid = 1126680 (0x00113118), locked, lock word = 0x00113118, A = 70, B = 0
# -> parent: pthread_mutex_trylock -> EBUSY
# -> parent: child killed by signal 9, lock word = 0x40000000
# -> parent: pthread_mutex_lock -> EOWNERDEAD, A = 70, B = 0, A + B = 70
# -> parent: repaired, A = 70, B = 30
# -> parent: pthread_mutex_consistent -> 0
# -> parent: pthread_mutex_unlock -> 0
# -> parent: pthread_mutex_lock again -> 0
```

Đọc kết quả:

- Futex word lúc con giữ là PID của con (process một thread nên TID bằng PID). `trylock` của cha trả `EBUSY` vì chủ còn sống.
- Sau `SIGKILL`, futex word đúng bằng `0x40000000`: kernel đã xóa TID và bật `FUTEX_OWNER_DIED`; không ai đang chờ nên bit 31 tắt.
- Cha nhận `EOWNERDEAD` và thấy A + B = 70: dữ liệu đúng là đang dở. Ở đây sửa được vì có bất biến để kiểm: B = 100 - A. Không có bất biến hay nhật ký thì không có gì để sửa (mục 7).
- `SIGKILL` không cho process con chạy handler hay destructor nào; chỉ còn kernel dọn được.

Chế độ thứ hai: con gọi `execve("/bin/sleep", "1")` trong lúc giữ mutex:

```bash
/tmp/process_died exec
# -> child:  pid = 1126683 (0x0011311b), locked, lock word = 0x0011311b, A = 70, B = 0
# -> parent: pthread_mutex_lock -> EOWNERDEAD, A = 70, B = 0, A + B = 70
# -> parent: child 1126683 still exists: yes
# -> parent: repaired, A = 70, B = 30
# -> parent: pthread_mutex_consistent -> 0
# -> parent: pthread_mutex_unlock -> 0
# -> parent: pthread_mutex_lock again -> 0
# -> parent: child exited normally, status 0
```

Cha đang chờ trong `pthread_mutex_lock` thì nhận `EOWNERDEAD`, trong khi con **vẫn sống**: kernel xử lý robust list ở đầu `execve` (mục 5.3), sau đó con chạy `sleep 1` và thoát bình thường với status 0.

### 6.5. Bug của trylock trong glibc

Bản đầu của demo mục 6.2 có thêm một bước `pthread_mutex_trylock` sau `pthread_mutex_lock`, và chương trình treo. Nguyên nhân là [bug 27458](https://sourceware.org/bugzilla/show_bug.cgi?id=27458) của glibc, tới lúc viết note vẫn chưa sửa trên nhánh master. Trong `nptl/pthread_mutex_trylock.c` (glibc 2.35), lệnh CAS ở dòng 163-164 trả về giá trị **cũ** của futex word, tức `0` khi lấy được khóa; nhưng dòng 180 lại so `oldval == id` để quyết định có nhả khóa hay không. Điều kiện đó không bao giờ đúng, nên `trylock` trả `ENOTRECOVERABLE` mà futex word vẫn mang TID của thread gọi. [`code/trylock_bug.cpp`](code/trylock_bug.cpp) cho thấy cả hai hậu quả:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/trylock_bug.cpp -o /tmp/trylock_bug && /tmp/trylock_bug
# -> main:   pthread_mutex_lock -> EOWNERDEAD
# -> main:   pthread_mutex_unlock without consistent -> 0
# -> main:   tid = 1126629 (0x001130e5)
# -> main:   pthread_mutex_lock -> ENOTRECOVERABLE, lock word = 0x00000000
# -> thread: pthread_mutex_timedlock (200 ms) -> ENOTRECOVERABLE
# -> main:   pthread_mutex_trylock -> ENOTRECOVERABLE, lock word = 0x001130e5
# -> thread: pthread_mutex_timedlock (200 ms) -> ETIMEDOUT
/tmp/trylock_bug unlock | tail -1; echo "exit status: ${PIPESTATUS[0]}"
# -> main:   calling pthread_mutex_unlock
# -> exit status: 139
```

Đọc kết quả:

- `pthread_mutex_lock` trên mutex không khôi phục được làm đúng: trả `ENOTRECOVERABLE`, futex word về 0, thread khác cũng nhận `ENOTRECOVERABLE`.
- `pthread_mutex_trylock` trả cùng mã đó, nhưng futex word thành TID của main: mutex bị khóa bởi một thread tin rằng mình không giữ nó. Thread khác giờ phải chờ (`timedlock` hết 200 ms, `ETIMEDOUT`) thay vì nhận `ENOTRECOVERABLE`; với `pthread_mutex_lock` thì là chờ mãi.
- Mutex đó cũng không được chèn vào danh sách robust. Nếu thread gọi `unlock`, glibc gỡ một phần tử không có trong danh sách và process chết vì `SIGSEGV`: $139 = 128 + 11$.

Cách tránh: với robust mutex có thể đã không khôi phục được, dùng `pthread_mutex_lock` hoặc `pthread_mutex_timedlock`, không dùng `pthread_mutex_trylock`.

### 6.6. Chi phí so với mutex thường

[`code/robust_cost.cpp`](code/robust_cost.cpp) đo cùng cách với chương trình `lock_cost` ở mục 3.5 của [mutex.md](../../mutex.md): 10 triệu lần lock + tăng biến + unlock, chia cho 1 hoặc 4 thread, mutex pthread mặc định so với robust:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/robust_cost.cpp -o /tmp/robust_cost && /tmp/robust_cost
```

Chạy 10 lần liền. Lúc đo, máy có việc khác chạy song song (load average khoảng 5 trên 22 CPU), nên số tuyệt đối chỉ để tham khảo; phần đáng tin là chênh lệch giữa hai cột trong cùng một lần chạy:

| Lần chạy | 1 thread, mặc định (ns) | 1 thread, robust (ns) | 4 thread, mặc định (ns) | 4 thread, robust (ns) |
|---:|---:|---:|---:|---:|
| 1 | 14.3 | 19.8 | 83.3 | 106.4 |
| 2 | 13.3 | 18.0 | 79.3 | 108.4 |
| 3 | 13.0 | 16.8 | 70.1 | 113.6 |
| 4 | 12.4 | 18.4 | 85.2 | 114.5 |
| 5 | 13.4 | 19.7 | 73.0 | 120.1 |
| 6 | 12.5 | 19.1 | 92.8 | 116.3 |
| 7 | 13.6 | 18.9 | 81.9 | 118.9 |
| 8 | 13.8 | 17.6 | 87.4 | 143.1 |
| 9 | 15.1 | 18.6 | 76.8 | 123.7 |
| 10 | 15.6 | 22.1 | 95.7 | 114.1 |

Không tranh chấp, robust tốn thêm 3,5-6,6 ns mỗi cặp lock + unlock, chừng 1,2-1,5 lần. Con số này dao động theo tải máy: hai loạt 5 lần chạy khác trong cùng buổi cho chênh lệch từ 3,0 tới 8,3 ns. Phần làm thêm đọc được từ mã nguồn: robust không đi đường nhanh mà vào hàm riêng `__pthread_mutex_lock_full` (`nptl/pthread_mutex_lock.c` dòng 84-86), mỗi lần lock và mỗi lần unlock đều ghi `list_op_pending` hai lần và sửa danh sách liên kết hai chiều. Có tranh chấp thì cả hai đều đắt (mục 6 của [mutex.md](../../mutex.md)), robust đắt hơn ở cả 10 lần chạy (thêm 18-56 ns), và futex của nó là loại shared (mục 5.5). Với critical section bình thường, vài ns này không đáng kể; cái giá thật của robust là mọi chỗ lock phải xử lý thêm `EOWNERDEAD`, không phải tốc độ.

## 7. Phạm vi áp dụng

Dùng khi:

| Tình huống | Vì sao |
|---|---|
| Mutex nằm trong bộ nhớ dùng chung giữa nhiều process, và process nào cũng có thể chết bất ngờ: `kill -9`, OOM killer, segfault, watchdog khởi động lại | Đây là trường hợp POSIX bắt buộc báo ("shall"), và là lý do robust futex ra đời (mục 2). Không robust thì một process chết là cả hệ thống treo (mục 6.3) |
| Có cách đưa dữ liệu về trạng thái đúng | Kiểm được bất biến (A + B = 100 ở mục 6.4), có nhật ký để làm tiếp hay hoàn tác, hoặc dựng lại được dữ liệu từ nguồn khác |
| Không sửa được, nhưng muốn báo lỗi thay vì treo | Nhận `EOWNERDEAD` rồi unlock mà không consistent: mọi process khác nhận `ENOTRECOVERABLE` và thoát có kiểm soát, thay vì treo mà không ai biết |

Không dùng khi:

| Tình huống | Vì sao |
|---|---|
| Mutex chỉ dùng trong một process | Thread chết khi giữ khóa là bug, sửa bằng RAII (mục 4 của [mutex.md](../../mutex.md)). `SIGSEGV`, `SIGKILL` giết cả process nên không còn ai chờ. Robust chỉ đổi treo thành mã lỗi, đổi lại mọi chỗ lock phải xử lý `EOWNERDEAD` và tốn thêm vài ns mỗi cặp lock + unlock (mục 6.6) |
| Định gọi `pthread_mutex_consistent()` mà không thật sự sửa | Tệ hơn treo: chương trình chạy tiếp trên dữ liệu hỏng mà không ai biết (mục 5.4) |
| Cần trần ưu tiên (`PTHREAD_PRIO_PROTECT`) | glibc trả `ENOTSUP` (mục 4) |
| Cần reader-writer lock hay spinlock giữa các process | Không có bản robust (mục 8) |
| Đang dùng `std::mutex` | Không có, và không ép được (mục 3.1) |

Một số quy tắc khi đã dùng:

- Mọi chỗ lock, kể cả `pthread_cond_wait`, đi qua một hàm hay một lớp duy nhất xử lý `EOWNERDEAD`, như `RobustLockGuard` ở mục 3.2.
- Thiết kế dữ liệu sao cho kiểm được và sửa được ngay từ đầu: có bất biến, có số thứ tự hay nhật ký, hoặc ghi vào bản sao rồi mới đổi một con trỏ.
- Không dùng `pthread_mutex_trylock` trên glibc 2.35 nếu mutex có thể đã không khôi phục được (mục 6.5).
- Một thread không giữ quá 2048 robust mutex cùng lúc (mục 5.3).
- Không destroy hay giải phóng vùng nhớ chứa robust mutex khi có thể còn thread giữ nó: glibc không báo `EBUSY` (mục 4), trong khi danh sách robust của thread kia vẫn trỏ vào vùng nhớ đó và kernel sẽ đi theo nó lúc thread chết. Chính glibc cũng ghi nhận một khe hở loại này trong `nptl/pthread_mutex_unlock.c` (comment FIXME, dòng 178-184).

## 8. Quan hệ với các loại mutex khác

Robust là một thuộc tính, không phải một type, nên câu hỏi với mỗi loại khác là "ghép được không":

| Loại | Ghép với robust | Ghi chú |
|---|---|---|
| [Thường](../../mutex.md) | Được, là type mặc định khi chỉ bật robust | Chủ lock lại vẫn tự khóa chết; nhưng unlock sai chủ thành `EPERM` thay vì undefined behavior (mục 4) |
| [Kiểm lỗi](../errorcheck_mutex/errorcheck_mutex.md) | Được | Chủ lock lại trả `EDEADLK` (mục 4) |
| [Đệ quy](../recursive_mutex/recursive_mutex.md) | Được | Chủ lock lại trả `0`. Sau `EOWNERDEAD`, bộ đếm khóa đặt lại về 1 (`nptl/pthread_mutex_lock.c` dòng 243), không kế thừa số lần lock của chủ cũ: unlock một lần là nhả (mục 4) |
| [Có hẹn giờ](../timed_mutex/timed_mutex.md) | Được | `pthread_mutex_timedlock` cũng trả `EOWNERDEAD` (mục 4); `std::timed_mutex` thì không có robust |
| [Đọc-ghi](../shared_mutex/shared_mutex.md) | Không | `pthread_rwlockattr_t` chỉ có `setpshared` và `setkind_np` (`/usr/include/pthread.h` dòng 1078-1103): rwlock trong bộ nhớ dùng chung mà chủ chết là treo |
| [Dùng chung giữa process](../process_shared_mutex/process_shared_mutex.md) | Được, và là chỗ robust có ý nghĩa nhất | Mục 6.4; robust mutex vốn đã dùng futex shared (mục 5.5) |
| [Giao thức ưu tiên](../priority/priority.md) | Kế thừa ưu tiên: được. Trần ưu tiên: không | `PTHREAD_PRIO_INHERIT` + robust: `pthread_mutex_init` trả `0`; `PTHREAD_PRIO_PROTECT` + robust: `ENOTSUP` (mục 4) |
| [Thích nghi](../adaptive/adaptive.md) | glibc nhận, nhưng mất phần thích nghi | `PTHREAD_MUTEX_ADAPTIVE_NP` + robust thành `PTHREAD_MUTEX_ROBUST_ADAPTIVE_NP`, đi chung một nhánh với ba type robust kia (`nptl/pthread_mutex_lock.c` dòng 188-191), nhánh này không có vòng quay chờ |
| [Spinlock](../spinlock/spinlock.md) | Không | `pthread_spin_init(lock, pshared)` không có thuộc tính nào khác (`/usr/include/pthread.h` dòng 1230): chủ chết thì thread chờ quay mãi, tốn trọn một CPU |

Trên Windows, mutex object của kernel có sẵn hành vi tương đương: chủ chết thì thread chờ nhận `WAIT_ABANDONED` (mục 9 của [mutex.md](../../mutex.md)).

## 9. Ca thực tế

Các ca dưới đây là code thật, đã đối chiếu lại từng đoạn trích đúng phiên bản ghi trong bảng. Robust mutex hiếm gặp vì nó chỉ có nghĩa khi mutex nằm trong bộ nhớ dùng chung giữa các process, và người đến sau biết cách sửa dữ liệu hoặc ít nhất muốn báo lỗi thay vì treo (mục 7): code first-party của Chromium 155.0.8059.39 chỉ có đúng một file đặt `PTHREAD_MUTEX_ROBUST`, còn có hệ thống lớn chọn đường thô hơn, như PostgreSQL ở cuối bảng. Code của MDD và Toolkit không dùng robust mutex; hai ca của chúng là bản tương đương trên Windows (`WAIT_ABANDONED`) và một khóa `flock` gặp cùng bài toán chủ chết.

| Dự án | Chỗ dùng | Giải quyết việc gì |
|---|---|---|
| LMDB 0.9.31 | [`liblmdb/mdb.c` dòng 10276-10325](https://github.com/LMDB/lmdb/blob/LMDB_0.9.31/libraries/liblmdb/mdb.c#L10276-L10325), `mdb_mutex_failed` | Mutex của writer và của reader table nằm trong lock file mà mọi process mở database dùng chung. Writer bị giết giữa giao dịch thì người lock sau đặt lại `mti_txnid`, dọn reader đã chết, rồi mới `consistent` (mục 9.1) |
| Boost.Interprocess 1.92.0 | [`sync/posix/mutex.hpp` dòng 102-119](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/posix/mutex.hpp#L102-L119), `posix_mutex::lock` | Từ Boost 1.78, `interprocess_mutex` trên Linux là robust. Nhận `EOWNERDEAD` thì unlock mà không `consistent` rồi ném `lock_exception(not_recoverable)`: mutex hỏng hẳn với mọi process (mục 9.2) |
| ros-controls/realtime_tools 5.4.0 | [`realtime_tools/mutex.hpp` dòng 150-176](https://github.com/ros-controls/realtime_tools/blob/5.4.0/realtime_tools/include/realtime_tools/mutex.hpp#L150-L176), `mutex::lock` | `prio_inherit_mutex` cho code real-time của ros2_control: trên Linux vừa ERRORCHECK, vừa `PTHREAD_PRIO_INHERIT`, vừa robust (tổ hợp hợp lệ, mục 4); bản `prio_inherit_recursive_mutex` thay ERRORCHECK bằng RECURSIVE (dòng 221-223). Nhận `EOWNERDEAD` thì `consistent` ngay, in *"This shouldn't happen!"* rồi chạy tiếp như đã lock bình thường. Mutex không đặt `PTHREAD_PROCESS_SHARED`, nên chỉ một thread chết khi đang giữ khóa mới gây ra chuyện này (mục 7) |
| Chromium 155.0.8059.39 | [`components/named_system_lock/lock_linux.cc` dòng 104-115](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock_linux.cc#L104-L115) | Khóa dùng chung cho cả máy giữa các process updater: một robust mutex, process-shared, trong bộ nhớ dùng chung. `pthread_mutex_trylock` được gọi lặp lại tới khi hết `timeout`; nhận `EOWNERDEAD` thì `consistent` ngay, không kiểm gì, chấp nhận được vì khóa này chỉ để các process updater lần lượt dùng file prefs. Nếu `consistent` thất bại, hàm trả `nullptr` mà vẫn giữ mutex |
| Toolkit, commit `e335913d` | `MetaDefenderDriveLiveScan/main.cpp` dòng 73-81, `NewMetaDefender-Drive-Creator/utils.cpp` dòng 2245-2254 | DTK và LiveScan dùng named mutex `OpswatDtkStatusFile` để không ghi chồng lên nhau vào `boot/md-drive.ctl`. `WAIT_ABANDONED` được tính là lấy được khóa; việc sửa nằm trong cách ghi dữ liệu: file `.tmp` mới, `MoveFileEx` đè lên, kiểm MD5 (mục 9.3) |
| Boost.Interprocess 1.92.0 | [`sync/windows/winapi_wrapper_common.hpp` dòng 34-51](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/windows/winapi_wrapper_common.hpp#L34-L51), `do_winapi_wait` | Bản Windows: nhận `WAIT_ABANDONED` thì `ReleaseMutex` rồi ném `interprocess_exception(owner_dead_error)`. Windows không giữ lại trạng thái này như `ENOTRECOVERABLE`: người chờ kế tiếp nhận `WAIT_OBJECT_0`, nên chỉ một người được báo. Mặc định Boost dùng generic emulation trên Windows ([`detail/workaround.hpp` dòng 28-32](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/detail/workaround.hpp#L28-L32)), nên `named_mutex` chỉ đi qua đây khi định nghĩa `BOOST_INTERPROCESS_FORCE_NATIVE_EMULATION` |
| Chromium 155.0.8059.39 | [`sandbox/win/src/app_container_base.cc` dòng 151-162](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/win/src/app_container_base.cc#L151-L162), `ProfileLock` | Named mutex để các process Chrome lần lượt tạo profile AppContainer. Chỉ `WAIT_OBJECT_0` được tính là thành công, nên chủ cũ chết giữa chừng thì `CreateProfile` thất bại thay vì chạy tiếp trên trạng thái tạo dở. Nhưng `WAIT_ABANDONED` vẫn trao mutex cho thread gọi: `locked_` là `false` nên destructor bỏ qua `ReleaseMutex`, và process khác chờ `INFINITE` tới khi thread này thoát, rồi lại nhận `WAIT_ABANDONED` |
| LMDB 0.9.31 | [`liblmdb/mdb.c` dòng 10223-10274](https://github.com/LMDB/lmdb/blob/LMDB_0.9.31/libraries/liblmdb/mdb.c#L10223-L10274), `mdb_reader_check0`; [dòng 2644-2696](https://github.com/LMDB/lmdb/blob/LMDB_0.9.31/libraries/liblmdb/mdb.c#L2644-L2696), `mdb_reader_pid` | Reader không giữ mutex nào suốt giao dịch đọc, nên robust mutex không báo được reader chết, trong khi slot của reader chết giữ các trang cũ mãi và làm file phình ra. Mỗi process reader giữ một khóa `fcntl` một byte trong lock file, ở offset bằng PID của nó; kernel nhả khóa này khi process chết, và `mdb_reader_check0` dùng `F_GETLK` để tìm slot của PID đã chết rồi xóa. Trước khi xóa, kiểm lại dưới mutex của reader table, vì PID có thể đã được một process mới dùng lại |
| MDD, commit `b12976a8` | `scripts/prod-scripts/gen-mdcore-spp.sh` dòng 23-33 (lấy khóa), 43-49 (dọn) | Không phải mutex mà là `flock`: kernel nhả khóa khi chủ chết, nhưng không có gì giống `EOWNERDEAD` báo cho người sau. Chủ có thể chết thật (`scripts/prod-scripts/gen-support-package.sh` dòng 38-43 gửi `SIGTERM` cho process group đang giữ khóa), nên ai lấy được khóa cũng dọn những gì lần thu thập trước bỏ lại và thư mục staging, không cần biết chủ trước đã xong chưa. `flock` gắn với file đang mở chứ không với process: process con còn giữ fd 9 thì khóa sống tiếp sau khi chủ chết, nên collector được chạy với `9>&-` (dòng 57) |
| PostgreSQL 16.2 | [`src/backend/postmaster/postmaster.c` dòng 3943-3970](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/postmaster/postmaster.c#L3943-L3970) | Không dùng robust: spinlock và LWLock trong bộ nhớ dùng chung đều không robust. Một backend thoát với exit status khác 0 và 1 là postmaster gửi `SIGQUIT` cho mọi backend khác, chờ tất cả thoát, tạo lại bộ nhớ dùng chung và semaphore, rồi chạy crash recovery bằng WAL (write-ahead log). Đúng nhưng thô: một backend crash là mọi session bị ngắt |

### 9.1. LMDB

LMDB sửa dữ liệu xong mới gọi `consistent`. LMDB đặt hai mutex trong lock file mà mọi process mở cùng database dùng chung: một cho writer, một cho reader table. Mọi chỗ lock đều chuyển lỗi cho `mdb_mutex_failed`, phần lớn qua macro `LOCK_MUTEX`. Với `MDB_OWNERDEAD`, tức `EOWNERDEAD` trên POSIX và `WAIT_ABANDONED` trên Windows, hàm này dọn như sau:

```c
	if (rc == MDB_OWNERDEAD) {
		/* We own the mutex. Clean up after dead previous owner. */
		rc = MDB_SUCCESS;
		rlocked = (mutex == env->me_rmutex);
		if (!rlocked) {
			/* Keep mti_txnid updated, otherwise next writer can
			 * overwrite data which latest meta page refers to.
			 */
			meta = mdb_env_pick_meta(env);
			env->me_txns->mti_txnid = meta->mm_txnid;
			/* env is hosed if the dead thread was ours */
			if (env->me_txn) {
				env->me_flags |= MDB_FATAL_ERROR;
				env->me_txn = NULL;
				rc = MDB_PANIC;
			}
		}
		DPRINTF(("%cmutex owner died, %s", (rlocked ? 'r' : 'w'),
			(rc ? "this process' env is hosed" : "recovering")));
		rc2 = mdb_reader_check0(env, rlocked, NULL);
		if (rc2 == 0)
			rc2 = mdb_mutex_consistent(mutex);
		if (rc || (rc = rc2)) {
			DPRINTF(("LOCK_MUTEX recovery failed, %s", mdb_strerror(rc)));
			UNLOCK_MUTEX(mutex);
		}
```

Đây là nhánh "sửa được" của sơ đồ ở mục 2, đúng thứ tự mà `RobustLockGuard` ở mục 3.2 đòi hỏi: sửa xong mới `consistent`, sửa không xong thì unlock mà không `consistent`. Việc sửa rẻ vì LMDB là copy-on-write: giao dịch ghi bị cắt ngang chưa đụng tới các trang mà meta page đã commit trỏ tới, nên chỉ cần đặt lại `mti_txnid` theo meta page mới nhất để writer sau không ghi đè lên chúng, rồi `mdb_reader_check0` xóa slot của reader đã chết (hàng `mdb_reader_pid` trong bảng). Nếu thread chết là thread của chính process này (`env->me_txn` khác `NULL`), LMDB vẫn `consistent` rồi nhả mutex cho các process khác, nhưng đánh dấu env của mình `MDB_FATAL_ERROR` và trả `MDB_PANIC`: robust giúp sống sót khi process khác chết, còn thread của chính mình chết khi đang giữ khóa là bug (mục 7).

### 9.2. Boost.Interprocess

Boost là thư viện đứng giữa ứng dụng và mutex, không có cách nào báo cho ứng dụng rằng dữ liệu có thể đang dở, nên đi nhánh còn lại của sơ đồ mục 2:

```cpp
   int res = pthread_mutex_lock(&m_mut);
   #ifdef BOOST_INTERPROCESS_POSIX_ROBUST_MUTEXES
   if (res == EOWNERDEAD)
   {
      //We can't inform the application and data might
      //corrupted, so be safe and mark the mutex as not recoverable
      //so applications can act accordingly.
      pthread_mutex_unlock(&m_mut);
      throw lock_exception(not_recoverable);
   }
   else if (res == ENOTRECOVERABLE)
      throw lock_exception(not_recoverable);
```

Unlock mà không `consistent` làm mutex không khôi phục được (mục 6.2): mọi `lock()` sau đó, của mọi process, đều ném exception, và `interprocess_mutex` không có hàm `consistent()`, nên muốn dùng lại phải destroy rồi tạo lại cả vùng nhớ dùng chung. Đổi lại, không ai chạy tiếp trên dữ liệu hỏng, đúng hàng cuối của bảng "Dùng khi" ở mục 7. Ghép với mục 6.5 thì thấy một bẫy: [`try_lock()`](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/posix/mutex.hpp#L121-L139) gọi `pthread_mutex_trylock`, nên trên glibc 2.35, gọi nó trên mutex đã không khôi phục được sẽ để mutex bị khóa bởi chính thread vừa nhận exception, và mọi lần `lock()` khác sẽ treo thay vì ném exception.

Hai ca robust mutex còn lại trong bảng đi nhánh "sửa được" mà không sửa gì: realtime_tools và Chromium gọi `consistent` ngay (sai lầm thứ hai ở mục 10). Với Chromium thì chấp nhận được, vì khóa chỉ để các process updater lần lượt dùng file prefs, không bảo vệ bất biến nào trong bộ nhớ dùng chung; với realtime_tools thì phần dữ liệu thread chết đang sửa dở được dùng nguyên như vậy.

### 9.3. Toolkit

Toolkit tính `WAIT_ABANDONED` là lấy được khóa. DTK và LiveScan là hai chương trình riêng, chạy cùng lúc được, cùng ghi bản ghi 4096 byte `boot/md-drive.ctl` trên phân vùng FAT của ổ, và dùng named mutex `OpswatDtkStatusFile` để không ghi chồng lên nhau. Lớp RAII của LiveScan, `MetaDefenderDriveLiveScan/main.cpp` dòng 73-81 (bản của DTK ở `NewMetaDefender-Drive-Creator/utils.cpp` dòng 2245-2254 chỉ khác tên biến `_handle` và từ khóa `explicit`):

```cpp
	NamedMutexLock(const wchar_t *name, DWORD timeout_ms) {
		_h = CreateMutexW(nullptr, FALSE, name);
		if (!_h) return;
		const DWORD r = WaitForSingleObject(_h, timeout_ms);
		_locked = (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED);
	}
	~NamedMutexLock() {
		if (_locked) ReleaseMutex(_h);
		if (_h) CloseHandle(_h);
```

`WAIT_ABANDONED` là bản Windows của `EOWNERDEAD`: chủ cũ chết khi đang giữ, thread chờ kế tiếp trở thành chủ (mục 9 của [mutex.md](../../mutex.md)). Windows không có bước `pthread_mutex_consistent`, nên tính nó là lấy được khóa chỉ an toàn khi chính dữ liệu tự sửa được. Ở đây đúng vậy, theo quy tắc thứ hai trong danh sách cuối mục 7 (có số thứ tự, ghi vào bản sao rồi mới đổi): mỗi lần ghi tạo một file `.tmp` mới, đè lên cả `.tmp` mà lần ghi bị crash bỏ lại (`NewMetaDefender-Drive-Creator/utils.cpp` dòng 2166-2171), flush, rồi `MoveFileEx` với `MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH` đè lên file cũ (dòng 2206-2211); người ghi sau kiểm MD5, bản ghi hỏng thì đếm lại `sequence` từ 1 (dòng 2289-2297).

Còn hai chỗ hở: `WAIT_ABANDONED` không được ghi vào log, nên một writer chết không để lại dấu vết nào; và comment của `WriteCommCluster` dựa vào việc rename trong một volume NTFS là atomic, trong khi `MetaDefenderDriveLiveScan/comm_record.h` dòng 12-13 đặt bản ghi trên phân vùng FAT (chuyển sang FAT ở FD-7408), nơi lập luận đó chưa được chứng minh. `ProfileLock` của Chromium (bảng trên) làm ngược lại: coi `WAIT_ABANDONED` là thất bại mà không `ReleaseMutex`, đúng sai lầm đầu tiên ở mục 10, chỉ khác là trên Windows.

## 10. Sai lầm thường gặp

- **Coi `EOWNERDEAD` là lỗi rồi return.** Lúc đó thread đang giữ khóa; return mà không unlock là giữ mãi, và nếu thread này chết thì người sau lại nhận `EOWNERDEAD` (mục 4, mục 6.1).
- **Gọi `pthread_mutex_consistent()` ngay mà không sửa gì.** Nó chỉ đổi một field của glibc, không kiểm tra dữ liệu; chương trình chạy tiếp trên dữ liệu hỏng (mục 5.4).
- **Unlock sau `EOWNERDEAD` mà quên consistent.** Mutex hỏng vĩnh viễn với mọi thread, mọi process; chỉ còn cách destroy rồi init lại (mục 6.2).
- **Quên rằng `pthread_cond_wait` cũng trả `EOWNERDEAD`.** Mọi chỗ chờ condition variable trên robust mutex phải xử lý như một lần lock (mục 4).
- **Dùng `pthread_mutex_trylock` trên mutex có thể đã `ENOTRECOVERABLE`.** glibc 2.35 trả đúng mã nhưng để mutex bị khóa: thread khác treo, unlock thì segfault (mục 6.5).
- **Ép `std::mutex` thành robust qua `native_handle()`.** `lock()` ném exception và `try_lock()` trả `false` trong khi đã giữ khóa (mục 3.1).
- **Dùng robust mutex trong một process để "chống crash".** Crash giết cả process; thread chết riêng lẻ khi giữ khóa là bug mà RAII giải quyết rẻ hơn (mục 7).
- **Nghĩ kernel biết mutex nào đang bị giữ.** Kernel chỉ biết đầu danh sách robust của mỗi thread; mutex thường không có trong danh sách nào và futex word của nó không có TID (mục 5.2, mục 6.3).
- **Một thread giữ hàng nghìn robust mutex cùng lúc.** Kernel chỉ dọn 2048 cái mới nhất, phần còn lại bị giữ mãi (mục 5.3).
- **Destroy robust mutex trong lúc có thể còn người giữ, chờ `EBUSY` báo lỗi.** Với robust mutex, glibc trả `0` (mục 4, mục 7).
- **Tìm robust cho rwlock hay spinlock.** Không có; cần bền vững giữa các process thì dùng robust mutex (mục 8).
- **Ghép robust với `PTHREAD_PRIO_PROTECT`.** `pthread_mutex_init` trả `ENOTSUP` (mục 4).

## 11. Tóm tắt nhanh (cheat sheet)

- **Robust = thuộc tính của `pthread_mutex_t`**, bật bằng `pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST)`. Mặc định là `PTHREAD_MUTEX_STALLED`: chủ chết là treo mãi. C++ chuẩn không có.
- **`EOWNERDEAD` = đã giữ khóa, dữ liệu có thể dở dang.** Sửa xong gọi `pthread_mutex_consistent()`, rồi unlock như thường.
- **Unlock khi chưa consistent = bỏ cuộc**: mọi lần lock sau trả `ENOTRECOVERABLE`, chỉ còn destroy rồi init lại.
- **Mọi hàm lấy khóa đều có thể trả `EOWNERDEAD`**: `lock`, `trylock`, `timedlock`, `pthread_cond_wait`. Gom xử lý vào một lớp RAII.
- **Trên Linux, chủ chết = thread thoát, process bị giết, hoặc `execve`.** POSIX chỉ bắt buộc với process chết.
- **Futex word của robust mutex = TID của chủ** + bit `FUTEX_WAITERS` (31) + bit `FUTEX_OWNER_DIED` (30).
- **Mỗi thread một danh sách robust trong user space**, nối qua field `__list` của từng mutex; glibc báo đầu danh sách cho kernel bằng `set_robust_list` khi thread bắt đầu, với mọi thread.
- **Thread chết: kernel đi theo danh sách** (tối đa 2048 phần tử), xóa TID, bật `FUTEX_OWNER_DIED`, đánh thức một thread chờ. Phần còn lại do glibc làm qua field `__owner`.
- **Tốn thêm khoảng 3,5-6,6 ns mỗi cặp lock + unlock** khi không tranh chấp, dao động theo tải máy; futex luôn là loại shared.
- **Dùng cho mutex trong bộ nhớ dùng chung giữa các process**, khi có cách sửa dữ liệu hoặc ít nhất muốn báo lỗi thay vì treo. Không cần trong một process.
- **glibc 2.35**: đừng `trylock` mutex có thể đã `ENOTRECOVERABLE`; `destroy` robust mutex đang bị giữ không báo `EBUSY`; không ghép được với `PTHREAD_PRIO_PROTECT`.

Một câu tóm gọn:

> Robust mutex không làm chương trình đúng hơn; nó biến "treo mãi vì chủ đã chết" thành một mã trả về, và trao cho người đến sau quyền cũng như trách nhiệm sửa dữ liệu dở dang.

## 12. Nguồn tham khảo

- POSIX: [`pthread_mutexattr_getrobust`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutexattr_getrobust.html), [`pthread_mutex_consistent`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_consistent.html), [`pthread_mutex_lock`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_lock.html) (bảng lock lại và unlock sai chủ, "shall" và "may"), [`pthread_cond_wait`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_cond_wait.html) (`EOWNERDEAD` khi chờ condition variable).
- Linux man-pages: [`pthread_mutexattr_setrobust(3)`](https://man7.org/linux/man-pages/man3/pthread_mutexattr_setrobust.3.html) (lịch sử API `_np`, hành vi khi `execve`), [`pthread_mutex_consistent(3)`](https://man7.org/linux/man-pages/man3/pthread_mutex_consistent.3.html), [`get_robust_list(2)`](https://man7.org/linux/man-pages/man2/get_robust_list.2.html) (cả `set_robust_list`, Linux 2.6.17 và 2.6.28), [`futex(2)`](https://man7.org/linux/man-pages/man2/futex.2.html).
- Kernel v6.8, tài liệu: [`Documentation/locking/robust-futexes.rst`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/locking/robust-futexes.rst) (Ingo Molnar: vì sao cần, vì sao danh sách nằm ở user space), [`Documentation/locking/robust-futex-ABI.rst`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/locking/robust-futex-ABI.rst) (Paul Jackson: cấu trúc đầu danh sách, giao thức `list_op_pending`).
- Kernel v6.8, mã nguồn: [`include/uapi/linux/futex.h`](https://elixir.bootlin.com/linux/v6.8/source/include/uapi/linux/futex.h), [`kernel/futex/core.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/core.c) (`handle_futex_death`, `exit_robust_list`, `get_futex_key`), [`kernel/futex/syscalls.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/syscalls.c) (`set_robust_list`), [`kernel/exit.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/exit.c), [`kernel/fork.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/fork.c), [`fs/exec.c`](https://elixir.bootlin.com/linux/v6.8/source/fs/exec.c).
- glibc 2.35: [`nptl/pthread_mutex_lock.c`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/nptl/pthread_mutex_lock.c), [`nptl/pthread_mutex_unlock.c`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/nptl/pthread_mutex_unlock.c), [`nptl/pthread_mutex_trylock.c`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/nptl/pthread_mutex_trylock.c), [`nptl/pthread_mutex_consistent.c`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/nptl/pthread_mutex_consistent.c), [`nptl/pthread_mutex_init.c`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/nptl/pthread_mutex_init.c), [`nptl/pthread_mutex_destroy.c`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/nptl/pthread_mutex_destroy.c), [`nptl/descr.h`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/nptl/descr.h), [`nptl/pthread_create.c`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/nptl/pthread_create.c), [`nptl/pthread_cond_wait.c`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/nptl/pthread_cond_wait.c), [`sysdeps/nptl/dl-tls_init_tp.c`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/sysdeps/nptl/dl-tls_init_tp.c), [`sysdeps/nptl/pthreadP.h`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/sysdeps/nptl/pthreadP.h), [`sysdeps/unix/sysv/linux/kernel-features.h`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/sysdeps/unix/sysv/linux/kernel-features.h).
- glibc Bugzilla: [Bug 27458 - pthread_mutex_trylock ENOTRECOVERABLE](https://sourceware.org/bugzilla/show_bug.cgi?id=27458): `trylock` để lại mutex bị khóa, kèm bản vá đề xuất.
- GCC 11.4, libstdc++: [`libstdc++-v3/include/bits/std_mutex.h`](https://raw.githubusercontent.com/gcc-mirror/gcc/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h), [`libgcc/gthr-posix.h`](https://raw.githubusercontent.com/gcc-mirror/gcc/releases/gcc-11.4.0/libgcc/gthr-posix.h) (bản gốc của `gthr-default.h` đã cài).
- LMDB 0.9.31 (mục 9): [`libraries/liblmdb/mdb.c` dòng 10276-10325](https://github.com/LMDB/lmdb/blob/LMDB_0.9.31/libraries/liblmdb/mdb.c#L10276-L10325) (`mdb_mutex_failed`), [dòng 10223-10274](https://github.com/LMDB/lmdb/blob/LMDB_0.9.31/libraries/liblmdb/mdb.c#L10223-L10274) (`mdb_reader_check0`), [dòng 2644-2696](https://github.com/LMDB/lmdb/blob/LMDB_0.9.31/libraries/liblmdb/mdb.c#L2644-L2696) (`mdb_reader_pid`).
- Boost.Interprocess 1.92.0 (mục 9): [`sync/posix/mutex.hpp` dòng 102-119](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/posix/mutex.hpp#L102-L119) (`lock`), [dòng 121-139](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/posix/mutex.hpp#L121-L139) (`try_lock`), [`sync/windows/winapi_wrapper_common.hpp` dòng 34-51](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/windows/winapi_wrapper_common.hpp#L34-L51) (`do_winapi_wait`), [`detail/workaround.hpp` dòng 28-32](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/detail/workaround.hpp#L28-L32) (generic emulation mặc định trên Windows).
- ros-controls/realtime_tools 5.4.0 (mục 9): [`realtime_tools/include/realtime_tools/mutex.hpp` dòng 150-176](https://github.com/ros-controls/realtime_tools/blob/5.4.0/realtime_tools/include/realtime_tools/mutex.hpp#L150-L176) (`mutex::lock`).
- Chromium 155.0.8059.39 (mục 9): [`components/named_system_lock/lock_linux.cc` dòng 104-115](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock_linux.cc#L104-L115), [`sandbox/win/src/app_container_base.cc` dòng 151-162](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/win/src/app_container_base.cc#L151-L162) (`ProfileLock`).
- PostgreSQL 16.2 (mục 9): [`src/backend/postmaster/postmaster.c` dòng 3943-3970](https://github.com/postgres/postgres/blob/REL_16_2/src/backend/postmaster/postmaster.c#L3943-L3970) (dựng lại bộ nhớ dùng chung sau khi một backend crash).
