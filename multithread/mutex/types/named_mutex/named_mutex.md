# Mutex có tên (named mutex)

> Note này đọc sau [process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md), nơi giải thích mutex nằm trong vùng nhớ mà nhiều process cùng map, và [robust.md](../robust/robust.md), nơi giải thích `EOWNERDEAD` khi chủ của mutex chết. Điều đáng ngạc nhiên nhất: trên Windows, kernel tạo hay mở mutex có tên trong một lời gọi, còn trên Linux chương trình phải tự ghép cái tên với mutex qua nhiều bước. Hai process cùng mở một tên chưa có theo kiểu "mở, gặp `ENOENT` thì tạo rồi init" đã cùng init mutex ở 942 trên 1000 lượt khởi động cùng lúc, và cùng vào critical section ở 699 lượt (mục 4.2).
>
> Mọi số đo trên Linux là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4`, util-linux `2.37.2`, Boost `1.74`, x86-64, CPU Intel Core Ultra 7 165H. Lab phụ thuộc thời gian ghi điều kiện đo trong khối Output của nó. Phần Windows trích tài liệu Microsoft và đọc code của DTK, MDD, Chromium và Electron, không có số đo. Code DTK và MDD được chép nguyên văn vào [`code/dtk/`](code/dtk/) và [`code/mdd/`](code/mdd/), giữ đúng số dòng.

## 1. Ý chính cần nắm

**Named mutex** (mutex có tên) là khóa giữa các process, trong đó các process tìm ra nhau bằng một cái tên. Chúng không cần là cha con, cũng không cần nhận handle hay fd từ nhau.

> Phần khóa của named mutex không có gì mới. Cái khó nằm ở cái tên: ai tạo và init object đứng sau tên, tên sống bao lâu, và process nào khác thấy hay chiếm được tên.

Ba điều quan trọng nhất:

- **Là gì**: trên Windows là mutex object của kernel, và `CreateMutexW` vừa tạo vừa mở theo tên trong một lời gọi (mục 3). POSIX không có loại này, và C++ chuẩn không có mutex nào dùng được giữa các process (mục 3.1 của [process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md)). Trên Linux phải ghép từ một trong ba thứ: pthread mutex robust trong object `shm_open()`, semaphore có tên, hay `flock()` trên một file (mục 4).
- **Để làm gì**: khóa giữa hai chương trình khác nhau cùng sửa một tài nguyên, như DTK (MetaDefender Drive Toolkit, ứng dụng Windows chuẩn bị ổ USB) và LiveScan (launcher nằm trên ổ) cùng ghi một file trạng thái trên ổ (mục 5.2). Hoặc làm cờ "đã có bản đang chạy": chỉ hỏi tên đã có người giữ chưa, không chờ (mục 2.2, 5.1, 7.1).
- **Vì sao phải hiểu kỹ**: tên là tài nguyên của cả máy và có vòng đời riêng. Windows hủy object khi handle cuối cùng đóng. Linux giữ tên trong `/dev/shm` tới khi có người xóa hay tới khi tắt máy. Init hai lần, xóa tên khi còn người dùng, hay để process con giữ fd khóa đều làm hai process cùng vào critical section hoặc làm khóa kẹt (mục 4.2 tới 4.5).

## 2. Định nghĩa

Named mutex là mutex dùng chung giữa process cộng thêm một tên, nằm trong một không gian tên mà các process không họ hàng cùng thấy. Process biết tên và có quyền thì mở được mutex, không cần ai đưa vùng nhớ hay handle cho nó.

### 2.1. So sánh với mutex dùng chung giữa process

[process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md) giải thích mutex không tên. Process con thấy nó qua mapping thừa hưởng từ `fork()`, process không họ hàng nhận fd của một memfd qua Unix socket (mục 3.3 và 3.4 của note đó). Named mutex thay bước đưa vùng nhớ bằng một cái tên, và cái tên kéo theo ba câu hỏi mới:

<div align="center">

| Khía cạnh | Mutex dùng chung giữa process | Named mutex |
|:---|:---|:---|
| Process khác tìm ra mutex qua | Mapping thừa hưởng, fd hay handle được đưa sang | Tên: đường dẫn trong `/dev/shm`, đường dẫn file, tên kernel object |
| Ai init | Process tạo vùng nhớ, trước khi đưa nó đi | Process tạo ra tên. Trên Linux, hai process có thể cùng tưởng mình là người tạo (mục 4.2) |
| Sống tới khi | Không còn process nào giữ mapping hay handle | Windows: handle cuối cùng đóng. Linux: tới khi xóa tên hay tắt máy (mục 3.3, 4.1) |
| Ai khác dùng được | Chỉ process được đưa vùng nhớ hay handle | Mọi process biết tên và có quyền, kể cả process tạo tên trước để chiếm (mục 3.4, 8) |

</div>

### 2.2. Khóa và cờ

Named mutex được dùng theo hai cách rất khác nhau. Hình dưới cho thấy chuỗi lời gọi của mỗi cách, với hàm Windows và hàm Linux tương ứng:

<p align="center">
  <img src="images/two_uses.svg" alt="Hai luồng: khóa gồm mở tên, chờ, sửa tài nguyên, release; cờ gồm mở tên, hỏi tên đã có người giữ chưa, có thì thoát, không thì giữ handle tới khi thoát">
</p>

- **Khóa**: process chờ lấy tên, sửa tài nguyên chung, rồi release. Nhiều process lần lượt giữ cùng một tên. Ví dụ DTK và LiveScan cùng ghi `boot\md-drive.ctl` (mục 5.2), process C++ `mdd` và gateway Rust `mdd-rs` của MetaDefender Drive cùng ghi `settings.json` (mục 7.2).
- **Cờ**: process chỉ hỏi tên đã có người giữ chưa. Tên đã có người giữ nghĩa là một bản khác đang chạy, và process thoát. Chưa có thì process giữ handle hay fd tới khi thoát, không ai wait hay release. Trên Windows, câu trả lời là `ERROR_ALREADY_EXISTS` từ `CreateMutexW` (mục 3.1). Trên Linux với `flock()`, câu trả lời là `flock(fd, LOCK_EX | LOCK_NB)` thất bại với `EWOULDBLOCK` ([flock(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/flock.2.html#EWOULDBLOCK)).

Cờ tự mất khi process chết, vì kernel đóng mọi handle và fd của process đó (mục 3.3, 4.4). File đánh dấu kiểu PID file thì khác: file nằm lại sau khi process crash, và lần chạy sau phải đoán xem nó còn đúng không.

## 3. Named mutex trên Windows

Mục này trích tài liệu Microsoft. Máy đo chạy Linux nên không có lab.

### 3.1. API và quy tắc

<div align="center">

| Hàm | Làm gì |
|:---|:---|
| `CreateMutexW(sa, bInitialOwner, name)` | Tạo mutex có tên, hay mở mutex đã có tên đó. Đã có thì `GetLastError()` trả `ERROR_ALREADY_EXISTS` |
| `OpenMutexW(access, inherit, name)` | Chỉ mở. Tên chưa có thì lỗi `ERROR_FILE_NOT_FOUND` |
| `WaitForSingleObject(h, ms)` | Lock, chờ tối đa `ms` mili giây. Trả `WAIT_OBJECT_0`, `WAIT_ABANDONED`, `WAIT_TIMEOUT` hay `WAIT_FAILED` |
| `ReleaseMutex(h)` | Unlock. Thất bại nếu thread gọi không giữ mutex |
| `CloseHandle(h)` | Đóng handle. Handle cuối cùng đóng thì mutex bị hủy |

</div>

Nguồn của bảng: [CreateMutexW](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw#return-value), [OpenMutexW](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-openmutexw#return-value), [WaitForSingleObject](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject#return-value), [ReleaseMutex](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-releasemutex#remarks), và mục Remarks của CreateMutexW. Các quy tắc cần nhớ:

- **Tạo hay mở trong một lời gọi.** Nhiều process cùng gọi `CreateMutex` với một tên thì process đầu tiên tạo, các process sau chỉ mở object đã có ([CreateMutexW, Remarks](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw#remarks)). Kernel làm cả hai việc, nên không có bước init nào để hai process tranh nhau như trên Linux (mục 4.2).
- **Mở tên đã có cần quyền.** Tên đã có thì `CreateMutexW` xin quyền `MUTEX_ALL_ACCESS` trên object đó ([CreateMutexW, Parameters](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw#parameters)), và chỉ process có đủ quyền mới mở được ([Remarks](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw#remarks)). Không đủ quyền thì lời gọi thất bại và trả NULL, nên process không nhận được `ERROR_ALREADY_EXISTS` ([Return value](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw#return-value)). `OpenMutexW` cũng thất bại khi security descriptor của object không cho quyền được xin ([OpenMutexW, Parameters](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-openmutexw#parameters)).
- **`bInitialOwner` chỉ có tác dụng với process tạo ra mutex.** Tên đã có thì tham số này bị bỏ qua ([CreateMutexW, Parameters](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw#parameters)). Ví dụ process gọi `CreateMutexW(nullptr, TRUE, name)` khi tên đã có thì không giữ mutex, dù đã truyền `TRUE`. Microsoft khuyên truyền `FALSE` rồi mới wait ([Remarks](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw#remarks)), và Chromium làm đúng như vậy (mục 6.1).
- **Tên.** Tên dài tối đa `MAX_PATH` ký tự và phân biệt hoa thường. Mutex dùng chung không gian tên với event, semaphore, waitable timer, job và file mapping, nên tạo mutex trùng tên một object loại khác thì thất bại với `ERROR_INVALID_HANDLE` ([Parameters](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw#parameters)).
- **Thread là chủ.** Chỉ thread đã wait được mutex mới release được nó ([ReleaseMutex](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-releasemutex#remarks)). Thread đang giữ wait lại lần nữa thì không bị chặn, nhưng phải release đủ bấy nhiêu lần ([Mutex Objects](https://learn.microsoft.com/en-us/windows/win32/sync/mutex-objects)).
- **Timeout có sẵn.** `dwMilliseconds` bằng 0 thì hàm trả về ngay, `INFINITE` thì chỉ trả về khi lấy được ([WaitForSingleObject, Parameters](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject#parameters)).

### 3.2. Mutex bị bỏ rơi

Thread giữ mutex mà kết thúc trước khi release thì mutex bị bỏ rơi (abandoned). Thread chờ kế tiếp vẫn lấy được mutex, nhưng hàm wait trả `WAIT_ABANDONED` thay vì `WAIT_OBJECT_0`. Microsoft ghi rằng lúc đó tài nguyên mutex bảo vệ ở trạng thái không xác định, và nên kiểm tra tính nhất quán của nó ([Mutex Objects](https://learn.microsoft.com/en-us/windows/win32/sync/mutex-objects), [WaitForSingleObject, Return value](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject#return-value)). Thread nhận `WAIT_ABANDONED` release xong thì mutex trở lại bình thường.

Đây là bản Windows của `EOWNERDEAD` (mục 4 của [robust.md](../robust/robust.md)). Hai điểm khác: Windows luôn báo, không cần bật thuộc tính nào, và không có bước `pthread_mutex_consistent()`. Code nhận `WAIT_ABANDONED` phải tự chọn đi tiếp hay bỏ cuộc:

<div align="center">

| Code | Xử lý `WAIT_ABANDONED` |
|:---|:---|
| DTK `NamedMutexLock` (mục 5.2) | Coi là lấy được |
| Chromium `setup.exe` (mục 6.2) | Coi là lấy được |
| Chromium `named_system_lock` trên Windows (mục 8) | Coi là lấy được |
| Chromium `ProfileLock` của AppContainer ([`app_container_base.cc`, dòng 148-171](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/win/src/app_container_base.cc#L148-L171)) | Coi là thất bại, `CreateProfile()` trả `nullptr` ([dòng 184-187](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/win/src/app_container_base.cc#L184-L187)) |

</div>

### 3.3. Vòng đời của tên

- **Tên sống theo handle.** Hệ thống tự đóng handle khi process kết thúc, và mutex bị hủy khi handle cuối cùng đóng ([CreateMutexW, Remarks](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw#remarks), [Terminating a Process](https://learn.microsoft.com/en-us/windows/win32/procthread/terminating-a-process)). Vì vậy cờ trên Windows không nằm lại sau khi process chết, kể cả khi crash.
- **Process không chết ngay khi bị kill.** Với process khác, `TerminateProcess` là bất đồng bộ: hàm bắt đầu việc kết thúc rồi trả về ngay. Muốn chắc process đã kết thúc thì phải `WaitForSingleObject` trên handle của process ([TerminateProcess, Remarks](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-terminateprocess#remarks)). Kill bản cũ rồi kiểm cờ ngay có thể vẫn thấy `ERROR_ALREADY_EXISTS`. Lab ở mục 4.4 cho thấy hiện tượng tương tự trên Linux: ngay sau `kill(SIGKILL)`, khóa vẫn bị giữ ở 200 trên 200 lần thử.
- **Tìm process đang giữ tên.** Muốn biết process nào còn giữ handle tới một tên, chạy `handle -a <đoạn tên>` của Sysinternals. Tham số `-a` liệt kê mọi loại handle, kể cả các đối tượng đồng bộ, còn tham số cuối tìm object có tên chứa đoạn đó ([Handle, Usage](https://learn.microsoft.com/en-us/sysinternals/downloads/handle#usage)).
- **Linux thì ngược lại.** Tên trong `/dev/shm` sống tới khi có người xóa hay tới khi tắt máy, dù không còn process nào mở nó (mục 4.1).

### 3.4. Không gian tên và bảo mật

Mỗi tên nằm trong một không gian tên (namespace), và tiền tố của tên quyết định namespace nào ([Kernel Object Namespaces](https://learn.microsoft.com/en-us/windows/win32/termserv/kernel-object-namespaces)):

<div align="center">

| Tên | Nằm trong | Ai thấy |
|:---|:---|:---|
| `Global\X` | Namespace toàn cục | Mọi session, kể cả service ở session 0 |
| `Local\X` | Namespace của session | Chỉ process cùng session |
| `X`, không tiền tố | Process trong session của người dùng: namespace của session. Service: namespace toàn cục | Tùy process tạo |

</div>

Session 0 chỉ dùng cho service. Mỗi user đăng nhập dùng một session riêng: user đầu tiên dùng session 1, user kế tiếp dùng session 2. Trang [*Kernel Object Namespaces*](https://learn.microsoft.com/en-us/windows/win32/termserv/kernel-object-namespaces) còn ghi rằng namespace toàn cục dùng để phát hiện ứng dụng đã chạy ở bất kỳ session nào, và tiền tố `Session\` dành cho hệ thống. Cũng trang đó ghi rằng chỉ file mapping và symbolic link cần quyền `SeCreateGlobalPrivilege` khi được tạo trong namespace toàn cục từ một session khác session 0. Mutex không thuộc hai loại đó. Phần tên sau tiền tố không được chứa dấu `\` ([CreateMutexW, Parameters](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw#parameters)). Hình dưới cho thấy hai bản backend của DTK (mục 5.1) ở hai session: tên `Global\` trỏ tới một object, tên không tiền tố trỏ tới hai object khác nhau.

<p align="center">
  <img src="images/namespaces.svg" alt="Hai DTK backend ở session 1 và session 2: tên Global trỏ tới một object trong namespace toàn cục, tên không tiền tố nằm trong namespace riêng của từng session">
</p>

Ba điểm về bảo mật:

- **Ai mở được.** Process tạo tên quyết định ai mở được, vì security descriptor mà process mở sau truyền vào bị bỏ qua. Truyền `lpMutexAttributes` là NULL thì mutex nhận security descriptor mặc định, với ACL lấy từ token của process tạo ([CreateMutexW, Parameters](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw#parameters)). NULL DACL thì khác hẳn: security descriptor không có DACL nào, nên mọi user có toàn quyền trên object, kể cả quyền đổi DACL và owner ([SetSecurityDescriptorDacl, Remarks](https://learn.microsoft.com/en-us/windows/win32/api/securitybaseapi/nf-securitybaseapi-setsecuritydescriptordacl#remarks), [Null DACLs and Empty DACLs](https://learn.microsoft.com/en-us/windows/win32/secauthz/null-dacls-and-empty-dacls)). DTK dùng NULL DACL cho cờ toàn máy (mục 5.1).
- **Integrity level.** Object nhận integrity level của process tạo: medium với user thường, high với process elevated ([Mandatory Integrity Control](https://learn.microsoft.com/en-us/windows/win32/secauthz/mandatory-integrity-control)). Mặc định, process có integrity thấp hơn object không ghi được object đó, kể cả khi DACL cho phép ([Mandatory Integrity Control, Mandatory Policy](https://learn.microsoft.com/en-us/windows/win32/secauthz/mandatory-integrity-control#mandatory-policy)).
- **Bị chiếm tên trước (name squatting).** Microsoft cảnh báo: người dùng xấu có thể tạo trước mutex trùng tên, khiến ứng dụng dùng cờ không khởi động được. Lời khuyên là dùng tên ngẫu nhiên và cất tên ở chỗ chỉ người được phép mới đọc được, hoặc dùng file. Muốn mỗi user một bản thì khóa một file trong thư mục profile của user đó ([CreateMutexW, Remarks](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw#remarks)). Windows còn có private namespace, mà Microsoft giới thiệu là cách bảo vệ object có tên khỏi truy cập trái phép: process tạo namespace phải nằm trong boundary do nó chỉ định ([Object Namespaces](https://learn.microsoft.com/en-us/windows/win32/sync/object-namespaces)). Updater của Chromium ghép SID của user vào tên với scope user, và chỉ cho admin và system quyền trên khóa với scope system ([`win_util.cc`, dòng 337-354](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/updater/util/win_util.cc#L337-L354)).

## 4. Named mutex trên Linux

POSIX không có named mutex: `pthread_mutex_init()` chỉ nhận mutex và attribute, không nhận tên ([POSIX `pthread_mutex_init()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_destroy.html#tag_16_437_02)). Ba cách ghép hay gặp:

<div align="center">

| Cách | Tên nằm ở | Chủ chết khi đang giữ | Sau khi mọi process thoát | Ví dụ |
|:---|:---|:---|:---|:---|
| pthread mutex robust, `PTHREAD_PROCESS_SHARED`, trong object `shm_open()` | `/dev/shm/<tên>` | Người sau nhận `EOWNERDEAD` | Object còn, mutex dùng tiếp được | Chromium `named_system_lock` (mục 8) |
| Semaphore có tên, giá trị 1, tạo bằng `sem_open()` | `/dev/shm/sem.<tên>` | Giá trị kẹt ở 0, mọi người sau chờ mãi | Object còn, vẫn kẹt | Boost.Interprocess `named_mutex` (mục 4.1) |
| `flock()` trên một file | Đường dẫn file | Kernel mở khóa, người sau không được báo | File còn, khóa không còn | MDD (mục 7) |

</div>

Các mục dưới đi theo vòng đời của tên: tên nằm ở đâu (4.1), ai init (4.2), ai xóa (4.3), rồi chuyện gì xảy ra khi chủ chết (4.4) và khi process con thừa hưởng khóa (4.5).

### 4.1. Tên trong `/dev/shm` và trên file

`shm_open()` và `sem_open()` của glibc chỉ là thao tác file trong `/dev/shm`, một filesystem tmpfs ([shm_overview(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/shm_overview.7.html#Accessing_shared_memory_objects_via_the_filesystem), [sem_overview(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/sem_overview.7.html#Accessing_named_semaphores_via_the_filesystem)). glibc 2.35 dựng đường dẫn bằng `__shm_get_name()`. Hàm này bỏ mọi dấu `/` ở đầu tên, ghép `"/dev/shm/"`, thêm `sem.` nếu là semaphore, và từ chối tên rỗng, tên còn `/` ở giữa hay tên không vừa bộ đệm ([`shm-directory.c`, dòng 27-44](https://github.com/bminor/glibc/blob/glibc-2.35/posix/shm-directory.c#L27-L44)). `shm_open()` thêm `O_NOFOLLOW | O_CLOEXEC` rồi gọi `open()` trên đường dẫn đó ([`shm_open.c`, dòng 28-48](https://github.com/bminor/glibc/blob/glibc-2.35/rt/shm_open.c#L28-L48)).

Với `shm_open()`, tên xuất hiện ngay khi file được tạo, trước khi nội dung được ghi. Process khác mở tên trong khoảng đó sẽ dùng một object chưa init (mục 4.2 đo hậu quả của chuyện này với mutex). `sem_open()` tránh khoảng đó: khi phải tạo, nó ghi cả `sem_t` vào một file tạm `sem.XXXXXX`, `mmap` file đó, rồi mới `link()` file tạm sang tên thật ([`sem_open.c`, dòng 119-167](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/sem_open.c#L119-L167)). `link()` không ghi đè tên đã có ([link(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/link.2.html#description)). Thua thì `sem_open()` xóa file tạm rồi quay lại mở semaphore của process thắng ([dòng 168-186](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/sem_open.c#L168-L186)). Cuối cùng tên tạm luôn bị xóa ([dòng 195-197](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/sem_open.c#L195-L197)).

Chương trình dưới đây tạo một object shm 40 byte, một semaphore có tên giá trị 1 và một file khóa, rồi đọc lại chúng từ bên ngoài sau khi process tạo đã thoát. Lệnh con `take`, `give` đổi giá trị semaphore, và `dump` đọc 32 byte của nó như một file thường. Lệnh con `rules` thử các tên lạ. Chương trình thứ hai tạo một `boost::interprocess::named_mutex`:

<details>
<summary>Code</summary>

```cpp
// names: where named sync objects live on Linux and how glibc creates them.
//   create  - shm_open + ftruncate a pthread_mutex_t, sem_open value 1, exit
//   dump    - read /dev/shm/sem.nmlab_names_sem as a plain file, print fields
//   take    - sem_wait on the named semaphore, exit without sem_post
//   give    - sem_post on the named semaphore
//   lock    - flock(LOCK_EX) a relative lock file, print the kernel lock lines
//   rules   - try glibc name rules for shm_open and sem_open
//   clean   - shm_unlink + sem_unlink the objects made by create
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread names.cpp -o names
// Run:   ./names create; ./names dump; ./names take; ./names rules; ...
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

static const char *shm_name = "/nmlab_names_shm";
static const char *sem_name = "/nmlab_names_sem";
static const char *sem_file = "/dev/shm/sem.nmlab_names_sem";
static const char *lock_path = "nmlab_names.lock";

static std::string err_text(int e)
{
    const char *n = strerrorname_np(e);
    return std::string(n ? n : "?") + " (" + std::to_string(e) + ")";
}

static int cmd_create()
{
    int fd = shm_open(shm_name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        printf("shm_open: %s\n", err_text(errno).c_str());
        return 1;
    }
    if (ftruncate(fd, sizeof(pthread_mutex_t)) != 0)
        return 1;
    void *p = mmap(nullptr, sizeof(pthread_mutex_t), PROT_READ | PROT_WRITE,
                   MAP_SHARED, fd, 0);
    if (p == MAP_FAILED)
        return 1;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    pthread_mutex_init(static_cast<pthread_mutex_t *>(p), &attr);
    munmap(p, sizeof(pthread_mutex_t));
    close(fd);

    sem_t *s = sem_open(sem_name, O_CREAT | O_EXCL, 0600, 1);
    if (s == SEM_FAILED) {
        printf("sem_open: %s\n", err_text(errno).c_str());
        return 1;
    }
    sem_close(s);
    printf("created %s (%zu bytes) and %s (sizeof(sem_t) = %zu)\n", shm_name,
           sizeof(pthread_mutex_t), sem_name, sizeof(sem_t));
    return 0;
}

// Layout of struct new_sem in glibc 2.35 on x86-64 (__HAVE_64B_ATOMICS).
static int cmd_dump()
{
    int fd = open(sem_file, O_RDONLY);
    if (fd < 0) {
        printf("open: %s\n", err_text(errno).c_str());
        return 1;
    }
    struct stat st;
    fstat(fd, &st);
    unsigned char buf[32] = {};
    ssize_t n = read(fd, buf, sizeof buf);
    close(fd);
    uint64_t data;
    int priv, pad;
    memcpy(&data, buf, 8);
    memcpy(&priv, buf + 8, 4);
    memcpy(&pad, buf + 12, 4);
    int rest_nonzero = 0;
    for (int i = 16; i < 32; i++)
        rest_nonzero += buf[i] != 0;
    printf("file size %lld, read %zd bytes\n", (long long)st.st_size, n);
    printf("data     = 0x%016llx\n", (unsigned long long)data);
    printf("value    = %u   (data & 0xffffffff)\n", (unsigned)(data & 0xffffffffu));
    printf("nwaiters = %u   (data >> 32)\n", (unsigned)(data >> 32));
    printf("private  = %d\n", priv);
    printf("pad      = %d\n", pad);
    printf("bytes 16..31 nonzero: %d\n", rest_nonzero);
    return 0;
}

static int cmd_take()
{
    sem_t *s = sem_open(sem_name, 0);
    if (s == SEM_FAILED)
        return 1;
    printf("pid %d: sem_wait ...\n", (int)getpid());
    fflush(stdout);
    sem_wait(s);
    printf("pid %d: got it, exit without sem_post\n", (int)getpid());
    return 0;
}

static int cmd_give()
{
    sem_t *s = sem_open(sem_name, 0);
    if (s == SEM_FAILED)
        return 1;
    sem_post(s);
    printf("pid %d: sem_post\n", (int)getpid());
    return 0;
}

static void print_matching(const char *path, const char *prefix,
                           const std::string &needle)
{
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line))
        if (line.rfind(prefix, 0) == 0 && line.find(needle) != std::string::npos)
            printf("%s: %s\n", path, line.c_str());
}

static int cmd_lock()
{
    int fd = open(lock_path, O_RDWR | O_CREAT, 0644);
    if (fd < 0 || flock(fd, LOCK_EX) != 0)
        return 1;
    struct stat st;
    fstat(fd, &st);
    printf("pid %d holds flock(LOCK_EX) on fd %d, inode %llu\n", (int)getpid(),
           fd, (unsigned long long)st.st_ino);
    std::string needle = ":" + std::to_string(st.st_ino) + " ";
    std::string fdinfo = "/proc/self/fdinfo/" + std::to_string(fd);
    print_matching(fdinfo.c_str(), "lock:", "");
    print_matching("/proc/locks", "", needle);
    printf("exit without LOCK_UN\n");
    return 0;
}

// Long names: print a prefix and the length after the first '/'.
static std::string show(const std::string &s)
{
    if (s.size() <= 40)
        return "\"" + s + "\"";
    size_t n = s[0] == '/' ? s.size() - 1 : s.size();
    return "\"" + s.substr(0, 16) + "...\" (" + std::to_string(n) + " chars)";
}

static void list_shm()
{
    DIR *d = opendir("/dev/shm");
    int found = 0;
    while (dirent *e = readdir(d)) {
        std::string n = e->d_name;
        if (n.rfind("nmlab_names", 0) == 0 || n.rfind("sem.nmlab_names", 0) == 0) {
            printf("    in /dev/shm: %s\n", show(n).c_str());
            found++;
        }
    }
    closedir(d);
    if (!found)
        printf("    in /dev/shm: (nothing)\n");
}

static std::string long_name(size_t len)
{
    std::string s = "/nmlab_names_";
    s.resize(len + 1, 'x');
    return s;
}

static void try_shm(const std::string &name, bool excl = true)
{
    int flags = O_RDWR | O_CREAT | (excl ? O_EXCL : 0);
    int fd = shm_open(name.c_str(), flags, 0600);
    int e = errno;
    printf("shm_open %s%s -> %s\n", show(name).c_str(), excl ? "" : " without O_EXCL",
           fd >= 0 ? "ok" : err_text(e).c_str());
    list_shm();
    if (fd >= 0) {
        close(fd);
        shm_unlink(name.c_str());
    }
}

static void try_sem(const std::string &name)
{
    sem_t *s = sem_open(name.c_str(), O_CREAT | O_EXCL, 0600, 1);
    int e = errno;
    printf("sem_open %s -> %s\n", show(name).c_str(),
           s != SEM_FAILED ? "ok" : err_text(e).c_str());
    list_shm();
    if (s != SEM_FAILED) {
        sem_close(s);
        sem_unlink(name.c_str());
    }
}

static int cmd_rules()
{
    try_shm("nmlab_names_noslash");
    try_shm("//nmlab_names_two");
    try_shm("/nmlab_names_a/b");
    try_shm("/");
    try_shm("/.");
    try_shm("/.", false);
    try_shm(long_name(255));
    try_shm(long_name(256));
    try_shm(long_name(259));
    try_shm(long_name(260));
    try_sem("/nmlab_names_a/b");
    try_sem(long_name(251));
    try_sem(long_name(252));
    try_sem(long_name(255));
    try_sem(long_name(256));
    printf("after all cases:\n");
    list_shm();
    return 0;
}

static int cmd_clean()
{
    std::string a = shm_unlink(shm_name) == 0 ? "ok" : err_text(errno);
    std::string b = sem_unlink(sem_name) == 0 ? "ok" : err_text(errno);
    printf("shm_unlink %s, sem_unlink %s\n", a.c_str(), b.c_str());
    return 0;
}

int main(int argc, char **argv)
{
    std::string c = argc > 1 ? argv[1] : "";
    if (c == "create") return cmd_create();
    if (c == "dump") return cmd_dump();
    if (c == "take") return cmd_take();
    if (c == "give") return cmd_give();
    if (c == "lock") return cmd_lock();
    if (c == "rules") return cmd_rules();
    if (c == "clean") return cmd_clean();
    fprintf(stderr, "usage: names create|dump|take|give|lock|rules|clean\n");
    return 2;
}
```

</details>

<details>
<summary>Code</summary>

```cpp
// boost_nm: show that boost::interprocess::named_mutex 1.74 on Linux is a
// POSIX named semaphore in /dev/shm.
//   create - named_mutex(create_only, "nmlab_names_boost"), lock, unlock, exit
//   remove - named_mutex::remove("nmlab_names_boost")
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread boost_nm.cpp -o boost_nm
// Run:   ./boost_nm create; ls -n /dev/shm; ./boost_nm remove
#include <boost/interprocess/sync/named_mutex.hpp>

#include <cstdio>
#include <string>

namespace bip = boost::interprocess;

static const char *name = "nmlab_names_boost";

int main(int argc, char **argv)
{
    std::string c = argc > 1 ? argv[1] : "";
#ifdef BOOST_INTERPROCESS_NAMED_MUTEX_USES_POSIX_SEMAPHORES
    printf("BOOST_INTERPROCESS_NAMED_MUTEX_USES_POSIX_SEMAPHORES defined\n");
#endif
    if (c == "create") {
        bip::named_mutex m(bip::create_only, name);
        m.lock();
        m.unlock();
        printf("created named_mutex \"%s\", sizeof(named_mutex) = %zu\n", name,
               sizeof(m));
        return 0;
    }
    if (c == "remove") {
        printf("named_mutex::remove -> %s\n",
               bip::named_mutex::remove(name) ? "true" : "false");
        return 0;
    }
    fprintf(stderr, "usage: boost_nm create|remove\n");
    return 2;
}
```

</details>

<details>
<summary>Output</summary>

```bash
findmnt -n -o FSTYPE,TARGET /dev/shm
# -> tmpfs  /dev/shm
g++ -std=c++17 -O2 -Wall -Wextra -pthread names.cpp -o names
g++ -std=c++17 -O2 -Wall -Wextra -pthread boost_nm.cpp -o boost_nm
strace -o trace_create.txt ./names create
# -> created /nmlab_names_shm (40 bytes) and /nmlab_names_sem (sizeof(sem_t) = 32)
sed -n '/nmlab_names_shm/,/^unlink/p; /^unlink/{n;p;q}' trace_create.txt
# -> openat(AT_FDCWD, "/dev/shm/nmlab_names_shm", O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0600) = 4
# -> ftruncate(4, 40)                        = 0
# -> mmap(NULL, 40, PROT_READ|PROT_WRITE, MAP_SHARED, 4, 0) = 0x70968946a000
# -> munmap(0x70968946a000, 40)              = 0
# -> close(4)                                = 0
# -> getrandom("\x85\x19\x15\xaa\x5a\xe4\x62\xf2", 8, GRND_NONBLOCK) = 8
# -> newfstatat(AT_FDCWD, "/dev/shm/sem.1MZqJ3", 0x7ffe7a3b08e0, AT_SYMLINK_NOFOLLOW) = -1 ENOENT (No such file or directory)
# -> openat(AT_FDCWD, "/dev/shm/sem.1MZqJ3", O_RDWR|O_CREAT|O_EXCL, 0600) = 4
# -> write(4, "\1\0\0\0\0\0\0\0\200\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 32) = 32
# -> mmap(NULL, 32, PROT_READ|PROT_WRITE, MAP_SHARED, 4, 0) = 0x70968946a000
# -> link("/dev/shm/sem.1MZqJ3", "/dev/shm/sem.nmlab_names_sem") = 0
# -> newfstatat(4, "", {st_mode=S_IFREG|0600, st_size=32, ...}, AT_EMPTY_PATH) = 0
# -> unlink("/dev/shm/sem.1MZqJ3")           = 0
# -> close(4)                                = 0
stat -c '%n %s %a %F' /dev/shm/nmlab_names_shm /dev/shm/sem.nmlab_names_sem
# -> /dev/shm/nmlab_names_shm 40 600 regular file
# -> /dev/shm/sem.nmlab_names_sem 32 600 regular file
./names dump
# -> file size 32, read 32 bytes
# -> data     = 0x0000000000000001
# -> value    = 1   (data & 0xffffffff)
# -> nwaiters = 0   (data >> 32)
# -> private  = 128
# -> pad      = 0
# -> bytes 16..31 nonzero: 0
od -A d -t x1 /dev/shm/sem.nmlab_names_sem
# -> 0000000 01 00 00 00 00 00 00 00 80 00 00 00 00 00 00 00
# -> 0000016 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> 0000032
./names take
# -> pid 888051: sem_wait ...
# -> pid 888051: got it, exit without sem_post
./names dump
# -> file size 32, read 32 bytes
# -> data     = 0x0000000000000000
# -> value    = 0   (data & 0xffffffff)
# -> nwaiters = 0   (data >> 32)
# -> private  = 128
# -> pad      = 0
# -> bytes 16..31 nonzero: 0
od -A d -t x1 /dev/shm/sem.nmlab_names_sem
# -> 0000000 00 00 00 00 00 00 00 00 80 00 00 00 00 00 00 00
# -> 0000016 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> 0000032
./names take > take3.txt &
pid=$!
for i in $(seq 500); do [ "$(od -A n -t u4 -j 4 -N 4 /dev/shm/sem.nmlab_names_sem)" -eq 1 ] && break; sleep 0.01; done; echo "polls: $i"
# -> polls: 1
grep State /proc/$pid/status; cat /proc/$pid/wchan; echo
# -> State:	S (sleeping)
# -> futex_wait_queue
./names dump
# -> file size 32, read 32 bytes
# -> data     = 0x0000000100000000
# -> value    = 0   (data & 0xffffffff)
# -> nwaiters = 1   (data >> 32)
# -> private  = 128
# -> pad      = 0
# -> bytes 16..31 nonzero: 0
od -A d -t x1 /dev/shm/sem.nmlab_names_sem
# -> 0000000 00 00 00 00 01 00 00 00 80 00 00 00 00 00 00 00
# -> 0000016 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> 0000032
./names give
# -> pid 888075: sem_post
wait $pid; echo "exit $?"
# -> exit 0
cat take3.txt
# -> pid 888058: sem_wait ...
# -> pid 888058: got it, exit without sem_post
./names dump
# -> file size 32, read 32 bytes
# -> data     = 0x0000000000000000
# -> value    = 0   (data & 0xffffffff)
# -> nwaiters = 0   (data >> 32)
# -> private  = 128
# -> pad      = 0
# -> bytes 16..31 nonzero: 0
./names lock
# -> pid 888086 holds flock(LOCK_EX) on fd 4, inode 1255012
# -> /proc/self/fdinfo/4: lock:	1: FLOCK  ADVISORY  WRITE 888086 00:1c:1255012 0 EOF
# -> /proc/locks: 96: FLOCK  ADVISORY  WRITE 888086 00:1c:1255012 0 EOF
# -> exit without LOCK_UN
stat -c '%n %s %a %F %i' nmlab_names.lock
# -> nmlab_names.lock 0 644 regular empty file 1255012
grep -c ":$(stat -c %i nmlab_names.lock) " /proc/locks
# -> 0
./names clean
# -> shm_unlink ok, sem_unlink ok
strace -e trace=openat,link,unlink -o trace_rules.txt ./names rules
# -> shm_open "nmlab_names_noslash" -> ok
# ->     in /dev/shm: "nmlab_names_noslash"
# -> shm_open "//nmlab_names_two" -> ok
# ->     in /dev/shm: "nmlab_names_two"
# -> shm_open "/nmlab_names_a/b" -> EINVAL (22)
# ->     in /dev/shm: (nothing)
# -> shm_open "/" -> EINVAL (22)
# ->     in /dev/shm: (nothing)
# -> shm_open "/." -> EEXIST (17)
# ->     in /dev/shm: (nothing)
# -> shm_open "/." without O_EXCL -> EINVAL (22)
# ->     in /dev/shm: (nothing)
# -> shm_open "/nmlab_names_xxx..." (255 chars) -> ok
# ->     in /dev/shm: "nmlab_names_xxxx..." (255 chars)
# -> shm_open "/nmlab_names_xxx..." (256 chars) -> ENAMETOOLONG (36)
# ->     in /dev/shm: (nothing)
# -> shm_open "/nmlab_names_xxx..." (259 chars) -> ENAMETOOLONG (36)
# ->     in /dev/shm: (nothing)
# -> shm_open "/nmlab_names_xxx..." (260 chars) -> EINVAL (22)
# ->     in /dev/shm: (nothing)
# -> sem_open "/nmlab_names_a/b" -> EINVAL (22)
# ->     in /dev/shm: (nothing)
# -> sem_open "/nmlab_names_xxx..." (251 chars) -> ok
# ->     in /dev/shm: "sem.nmlab_names_..." (255 chars)
# -> sem_open "/nmlab_names_xxx..." (252 chars) -> ENAMETOOLONG (36)
# ->     in /dev/shm: (nothing)
# -> sem_open "/nmlab_names_xxx..." (255 chars) -> ENAMETOOLONG (36)
# ->     in /dev/shm: (nothing)
# -> sem_open "/nmlab_names_xxx..." (256 chars) -> EINVAL (22)
# ->     in /dev/shm: (nothing)
# -> after all cases:
# ->     in /dev/shm: (nothing)
grep '/dev/shm/' trace_rules.txt | perl -pe 's/(x{20,})/"x{".length($1)."}"/ge'
# -> openat(AT_FDCWD, "/dev/shm/nmlab_names_noslash", O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0600) = 4
# -> unlink("/dev/shm/nmlab_names_noslash")  = 0
# -> openat(AT_FDCWD, "/dev/shm/nmlab_names_two", O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0600) = 4
# -> unlink("/dev/shm/nmlab_names_two")      = 0
# -> openat(AT_FDCWD, "/dev/shm/.", O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0600) = -1 EEXIST (File exists)
# -> openat(AT_FDCWD, "/dev/shm/.", O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC, 0600) = -1 EISDIR (Is a directory)
# -> openat(AT_FDCWD, "/dev/shm/nmlab_names_x{243}", O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0600) = 4
# -> unlink("/dev/shm/nmlab_names_x{243}") = 0
# -> openat(AT_FDCWD, "/dev/shm/nmlab_names_x{244}", O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0600) = -1 ENAMETOOLONG (File name too long)
# -> openat(AT_FDCWD, "/dev/shm/nmlab_names_x{247}", O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0600) = -1 ENAMETOOLONG (File name too long)
# -> openat(AT_FDCWD, "/dev/shm/sem.Gnge2O", O_RDWR|O_CREAT|O_EXCL, 0600) = 4
# -> link("/dev/shm/sem.Gnge2O", "/dev/shm/sem.nmlab_names_x{239}") = 0
# -> unlink("/dev/shm/sem.Gnge2O")           = 0
# -> unlink("/dev/shm/sem.nmlab_names_x{239}") = 0
# -> openat(AT_FDCWD, "/dev/shm/sem.qsD3IX", O_RDWR|O_CREAT|O_EXCL, 0600) = 4
# -> link("/dev/shm/sem.qsD3IX", "/dev/shm/sem.nmlab_names_x{240}") = -1 ENAMETOOLONG (File name too long)
# -> unlink("/dev/shm/sem.qsD3IX")           = 0
# -> openat(AT_FDCWD, "/dev/shm/sem.lUkC93", O_RDWR|O_CREAT|O_EXCL, 0600) = 4
# -> link("/dev/shm/sem.lUkC93", "/dev/shm/sem.nmlab_names_x{243}") = -1 ENAMETOOLONG (File name too long)
# -> unlink("/dev/shm/sem.lUkC93")           = 0
strace -o trace_boost.txt ./boost_nm create
# -> BOOST_INTERPROCESS_NAMED_MUTEX_USES_POSIX_SEMAPHORES defined
# -> created named_mutex "nmlab_names_boost", sizeof(named_mutex) = 8
grep '/dev/shm' trace_boost.txt
# -> newfstatat(AT_FDCWD, "/dev/shm/sem.tnQI6K", 0x7fffe6c79ad0, AT_SYMLINK_NOFOLLOW) = -1 ENOENT (No such file or directory)
# -> openat(AT_FDCWD, "/dev/shm/sem.tnQI6K", O_RDWR|O_CREAT|O_EXCL, 0644) = 4
# -> link("/dev/shm/sem.tnQI6K", "/dev/shm/sem.nmlab_names_boost") = 0
# -> unlink("/dev/shm/sem.tnQI6K")           = 0
LC_ALL=C ls -n /dev/shm | grep nmlab_names_boost
# -> -rw-r--r-- 1 1001 1001      32 Nov 26 16:04 sem.nmlab_names_boost
stat -c '%n %s %a' /dev/shm/sem.nmlab_names_boost
# -> /dev/shm/sem.nmlab_names_boost 32 644
od -A d -t x1 /dev/shm/sem.nmlab_names_boost
# -> 0000000 01 00 00 00 00 00 00 00 80 00 00 00 00 00 00 00
# -> 0000016 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> 0000032
./boost_nm remove
# -> BOOST_INTERPROCESS_NAMED_MUTEX_USES_POSIX_SEMAPHORES defined
# -> named_mutex::remove -> true
rm nmlab_names.lock
ls /dev/shm | grep -c nmlab_names
# -> 0
ls nmlab_names.lock
# -> ls: cannot access 'nmlab_names.lock': No such file or directory
```

</details>

Đọc output theo thứ tự:

- **`shm_open()`.** Một `openat` duy nhất trên `/dev/shm/nmlab_names_shm`, với `O_NOFOLLOW|O_CLOEXEC` do glibc thêm. `ftruncate(4, 40)` đặt kích thước bằng `sizeof(pthread_mutex_t)`, 40 byte trên x86-64 (mục 4 của [process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md)).
- **`sem_open()`.** `getrandom` rồi `newfstatat` trả `ENOENT` là bước `__mktemp()` sinh tên tạm `sem.1MZqJ3` và kiểm tên đó chưa có ([`sem_open.c`, dòng 119-153](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/sem_open.c#L119-L153)). Tiếp theo là `openat` file tạm với `O_EXCL`, `write` 32 byte, `mmap`, rồi `link` sang `sem.nmlab_names_sem`. `newfstatat(4, "")` lấy `st_dev`, `st_ino` của file cho bảng các semaphore mà process đã map ([`sem_open.c`, dòng 189-192](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/sem_open.c#L189-L192), [`sem_routines.c`, dòng 79-90](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/sem_routines.c#L79-L90)). Cuối cùng `unlink` xóa tên tạm.

Ý cần nhớ về 32 byte của `sem_t`: không trường nào ghi process hay thread nào đang giữ semaphore, nên process giữ nó chết thì không ai biết (mục 4.4). Trên x86-64, `sem_t` dài 32 byte ([`bits/semaphore.h`, dòng 25-39](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/bits/semaphore.h#L25-L39)), và glibc 2.35 chỉ dùng 16 byte đầu: `uint64_t data`, rồi `int private`, rồi `int pad` ([`internaltypes.h`, dòng 160-176](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/internaltypes.h#L160-L176)). x86-64 là little-endian, nên 32 bit thấp của `data` nằm ở byte 0-3. Bảng dưới ghép từng trường với các byte mà `od` in ra ở ba lúc: ngay sau `create`, sau khi `take` lấy giá trị rồi thoát, và trong lúc process thứ ba bị chặn trong `sem_wait()`:

<div align="center">

| Offset | Độ dài (byte) | Trường | Sau `create` | Sau `take` | Có process chờ | Ý nghĩa |
|---:|---:|:---|---:|---:|---:|:---|
| 0 | 4 | 32 bit thấp của `data` | 1 | 0 | 0 | Giá trị (value) |
| 4 | 4 | 32 bit cao của `data` | 0 | 0 | 1 | Số thread đang chờ (nwaiters) |
| 8 | 4 | `private` | 128 | 128 | 128 | Giá trị XOR vào op của futex |
| 12 | 4 | `pad` | 0 | 0 | 0 | Không dùng trên x86-64 |
| 16 | 16 | Phần còn lại của `sem_t` | 0 | 0 | 0 | Không dùng |

</div>

**`private` = 128.** Semaphore có tên luôn được tạo với `private = FUTEX_SHARED` ([`semaphoreP.h`, dòng 25-38](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/semaphoreP.h#L25-L38)). Khi gọi futex, glibc luôn bật `FUTEX_PRIVATE_FLAG` (128) trong op, rồi XOR op với `private` ([`lowlevellock-futex.h`, dòng 42-55](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock-futex.h#L42-L55)). `private` = 0 giữ bit đó, nên futex là private. `private` = 128 xóa bit đó, nên futex là shared và dùng được giữa các process. Vì vậy glibc định nghĩa `FUTEX_SHARED` bằng đúng `FUTEX_PRIVATE_FLAG` ([`futex-internal.h`, dòng 68-73](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h#L68-L73)).

**Giá trị sau mỗi bước.** Process `take` gọi `sem_wait()` rồi thoát mà không `sem_post()`, nên value còn 0. Process thứ ba bị chặn trong `sem_wait()` thì nwaiters thành 1, vì glibc cộng `1 << 32` vào `data` trước khi ngủ trong futex ([`sem_waitcommon.c`, dòng 164-183](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/sem_waitcommon.c#L164-L183)). `wchan` của nó là `futex_wait_queue`. `give` gọi `sem_post()`, và process đang chờ tỉnh dậy lấy đơn vị vừa được thêm vào. Nó trừ cùng lúc 1 ở value và 1 ở nwaiters bằng một lệnh CAS, nên cả hai về 0 ([dòng 214-219](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/sem_waitcommon.c#L214-L219)). Bản thân semaphore là chủ đề riêng, sẽ viết ở `multithread/semaphore/`.

Phần còn lại của output:

- **File khóa.** Lúc process `lock` giữ `flock(LOCK_EX)`, `/proc/locks` có một dòng. Các cột lần lượt là số thứ tự trong danh sách khóa (96), loại `FLOCK`, `ADVISORY`, `WRITE` (khóa riêng), PID, rồi thiết bị `00:1c` và inode 1255012 của file, và khoảng `0 EOF` ([proc(5), mục `/proc/locks`](https://manpages.ubuntu.com/manpages/jammy/en/man5/proc.5.html#Files_and_directories), [`locks.c`, dòng 2744-2763](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L2744-L2763)). Dòng `lock:` trong `/proc/self/fdinfo/4` cho biết khóa gắn với fd 4 ([`locks.c`, dòng 2828-2846](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L2828-L2846)). Process thoát thì không còn dòng nào cho inode đó, nhưng file vẫn còn.
- **Tên sống sau process.** `stat` sau khi `create` đã thoát vẫn thấy object shm 40 byte và semaphore 32 byte, mode 600. Object có tên của POSIX tồn tại tới khi bị unlink hay tới khi tắt máy ([shm_overview(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/shm_overview.7.html#Persistence), [sem_overview(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/sem_overview.7.html#Persistence)). Phải có lệnh `clean` gọi `shm_unlink()`, `sem_unlink()` thì chúng mới mất.

Lệnh `rules` cho thấy luật đặt tên của glibc 2.35 và của kernel. Độ dài trong bảng đếm sau dấu `/` đầu, như hàm `show()` trong code:

<div align="center">

| Tên truyền vào | Kết quả | Vì sao |
|:---|:---|:---|
| `nmlab_names_noslash` | Tạo `/dev/shm/nmlab_names_noslash` | glibc không đòi `/` ở đầu. POSIX chỉ hứa rằng tên có `/` ở đầu thì trỏ cùng object ([POSIX `shm_open()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/shm_open.html#tag_16_533_03)) |
| `//nmlab_names_two` | Tạo `/dev/shm/nmlab_names_two` | Mọi `/` ở đầu bị bỏ |
| `/nmlab_names_a/b` và `/` | `EINVAL`, không có syscall nào | Còn `/` ở giữa, hay rỗng sau khi bỏ `/` |
| `/.` với `O_EXCL` | `EEXIST` | `/dev/shm/.` là thư mục đã có ([open(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/open.2.html#O_EXCL)) |
| `/.` không có `O_EXCL` | `EINVAL` | Kernel trả `EISDIR`, glibc đổi thành `EINVAL` |
| Tên shm dài 255 ký tự | Tạo được | |
| Tên shm dài 256 và 259 ký tự | `ENAMETOOLONG` từ kernel | Một thành phần đường dẫn dài quá `NAME_MAX` = 255 ([`limits.h`, dòng 12](https://elixir.bootlin.com/linux/v6.8/source/include/uapi/linux/limits.h#L12)) |
| Tên shm dài 260 ký tự | `EINVAL`, không có syscall nào | Không vừa bộ đệm của glibc |
| Tên semaphore dài 251 ký tự | Tạo được, tên file dài 255 ký tự | `sem.` chiếm 4 ký tự |
| Tên semaphore dài 252 và 255 ký tự | `ENAMETOOLONG` ở bước `link` | Tên file dài quá 255 |
| Tên semaphore dài 256 ký tự | `EINVAL` | Không vừa bộ đệm của glibc |

</div>

Bộ đệm `struct shmdir_name` dài `sizeof(SHMDIR) + 4 + NAME_MAX` byte ([`shm-directory.h`, dòng 25-33](https://github.com/bminor/glibc/blob/glibc-2.35/include/shm-directory.h#L25-L33)), tức $10 + 4 + 255 = 269$ byte kể cả NUL. Trừ 9 ký tự của `/dev/shm/` và 1 byte NUL, tên shm dài tối đa $269 - 9 - 1 = 259$ ký tự. Trừ thêm 4 ký tự `sem.`, tên semaphore dài tối đa 255 ký tự. Trong giới hạn đó, kernel vẫn từ chối tên file dài quá 255, nên tên semaphore dài tối đa 251 ký tự sau `/`. Man page ghi giới hạn tính cả dấu `/` đầu: 255 ký tự cho tên shm ([shm_open(3)](https://manpages.ubuntu.com/manpages/jammy/en/man3/shm_open.3.html#description)) và 251 ký tự cho tên semaphore ([sem_overview(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/sem_overview.7.html#Named)). glibc 2.35 cho mỗi loại dài hơn đúng một ký tự, vì nó bỏ dấu `/` trước khi ghép đường dẫn. Trên Linux, tên còn tuân theo quyền của file: mode 600 nghĩa là chỉ owner của file đọc ghi được.

Boost.Interprocess là thư viện C++ hay dùng cho named mutex. Trên Linux, `named_mutex` của nó chính là semaphore có tên. Boost chọn cài đặt bằng POSIX semaphore khi hệ có `_POSIX_SEMAPHORES` ([`workaround.hpp`, dòng 95-106](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/detail/workaround.hpp#L95-L106) và [dòng 157-160](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/detail/workaround.hpp#L157-L160), [`named_mutex.hpp`, dòng 30-38](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/sync/named_mutex.hpp#L30-L38)). `lock()` là wait và `unlock()` là post trên một semaphore có giá trị đầu 1 ([`posix/named_mutex.hpp`, dòng 67-95](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/sync/posix/named_mutex.hpp#L67-L95)). Lab cho thấy đúng như vậy:

- `named_mutex(create_only, "nmlab_names_boost")` tạo file `sem.nmlab_names_boost` 32 byte, cũng qua file tạm và `link`. Boost tự thêm `/` vào đầu tên ([`semaphore_wrapper.hpp`, dòng 56-81](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/sync/posix/semaphore_wrapper.hpp#L56-L81)).
- Mode 644 là quyền mặc định của Boost trên UNIX ([`permissions.hpp`, dòng 86-102](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/permissions.hpp#L86-L102)).
- `sizeof(named_mutex)` là 8 byte. Object C++ chỉ giữ một con trỏ `sem_t *`, còn trạng thái nằm trong file ([`named_mutex.hpp`, dòng 116-128](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/sync/named_mutex.hpp#L116-L128), [`posix/named_semaphore.hpp`, dòng 79](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/sync/posix/named_semaphore.hpp#L79)).

Vì vậy `named_mutex` của Boost trên Linux mang mọi tính chất của semaphore ở mục 4.4: không ghi process nào đang giữ, nên process giữ nó chết thì mọi process đến sau chờ mãi.

### 4.2. Khởi tạo mutex

Trên Windows, kernel tạo và init mutex trong cùng lời gọi tạo tên (mục 3.1). Với cách `shm_open()` trên Linux, tên và mutex ra đời ở các bước khác nhau: tạo file, đặt kích thước, rồi `pthread_mutex_init()`. Process khác thấy tên ngay sau bước đầu. Hai lỗi có thể xảy ra trong khoảng giữa:

- **Hai process cùng init.** Cả hai mở tên, cùng gặp `ENOENT`, cùng tạo bằng `O_CREAT` không có `O_EXCL`, rồi cùng gọi `pthread_mutex_init()`. POSIX coi việc init lại một mutex đã init là undefined ([POSIX `pthread_mutex_destroy()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_destroy.html#tag_16_437_03)). glibc 2.35 không kiểm gì: nó `memset` cả 40 byte về 0 rồi ghi `__kind` ([`pthread_mutex_init.c`, dòng 81-92](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c#L81-L92) và [dòng 132-147](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c#L132-L147)). Nếu process kia đang giữ mutex thì lần init này xóa mất trạng thái khóa đó, và hai process cùng giữ mutex (mục 3.5 của [process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md) đo hậu quả này giữa process cha và con).
- **Dùng mutex chưa init.** Process mở được tên sau bước tạo file nhưng trước bước init thì thấy 40 byte 0. Với glibc, 40 byte 0 là một mutex thường hợp lệ (mục 3.2 của [process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md)). `trylock` trên nó ghi 1 vào `__lock` thay vì TID như robust mutex, rồi ghi TID vào `__owner` ([`pthread_mutex_trylock.c`, dòng 69-81](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L69-L81), [`lowlevellock.h`, dòng 65-71](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h#L65-L71)). Lần init đến sau lại xóa trạng thái đó.

Chương trình dưới đây cho hai process mở cùng một tên theo ba giao thức:

- `racy` là mẫu "mở, gặp `ENOENT` thì tạo và init", chép đúng thứ tự của Chromium `lock_linux.cc` (mục 8).
- `excl` dùng `O_CREAT | O_EXCL`. Bước kiểm tên đã có chưa và bước tạo là nguyên tử với các process khác cùng dùng `O_CREAT | O_EXCL` ([POSIX `shm_open()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/shm_open.html#tag_16_533_03)). Process tạo được tên thì init rồi đặt biến `ready` = 1, process kia chờ biến đó.
- `link` init dưới một tên tạm rồi `link()` sang tên thật, như `sem_open()` ở mục 4.1.

Một object shm riêng, tên `witness` trong code, đếm số process đang ở trong critical section. Lệnh `demo` cho B chạy trước A 100 ms. Ở `racy`, nó còn chèn 300 ms giữa bước gặp `ENOENT` và bước tạo của B, để thấy hậu quả một cách tất định. Lệnh `rate` cho hai process chạy cùng lúc 1000 lượt, không chèn gì, và in nhật ký của các lượt bất thường:

<details>
<summary>Code</summary>

```cpp
// init_race: two processes open a named POSIX shared memory object that holds a
// process-shared robust pthread mutex, and both may try to initialize it.
// Three protocols:
//   racy - Chromium 155 lock_linux.cc order: shm_open(O_RDWR); on ENOENT
//          shm_open(O_RDWR|O_CREAT) and pthread_mutex_init
//   excl - shm_open(O_CREAT|O_EXCL); the creator inits, then sets a ready flag
//   link - glibc 2.35 sem_open style: init under a temp name, then link() it
// A separate named witness object counts processes inside the critical section.
// Each process keeps a log of key events (mutex state after init, after a
// successful trylock, before unlock, unlock result, timeout) in its own memory
// and copies it into the witness object when it exits.
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread init_race.cpp -o init_race
// Run:   ./init_race demo racy|excl|link       one timed run, every event printed
//        ./init_race runs racy|excl|link N     N timed runs, one line per run
//        ./init_race rate racy|excl|link N     N barrier rounds, one line per round
//                                              on stdout; logs of abnormal rounds
//                                              (at most 2 per outcome) on stderr
// Trylock timeout: 5000 ms for demo and runs, 1000 ms for rate.

#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <linux/futex.h>
#include <map>
#include <pthread.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

struct event {
  int64_t t_ns;
  char role;
  int pid;
  int tid;
  char text[160];
};

static const int max_events = 16;

struct witness {
  int64_t t0_ns;
  std::atomic<int> inside;
  std::atomic<int> overlaps;
  std::atomic<int> inits;
  std::atomic<int> enoents;
  std::atomic<int> not_ready;
  std::atomic<int> link_lost;
  std::atomic<int> unlock_errors;
  std::atomic<int> timeouts;
  int n_events[2];
  event events[2][max_events];
};

struct excl_obj {
  std::atomic<int> ready;
  pthread_mutex_t m;
};

static const char* witness_name = "/nmlab_ir_witness";
static const int poll_us = 1000;

static int timeout_ms = 5000;
static witness* wit = nullptr;
static bool verbose = false;
static char role = '?';
static int slot = 0;
static std::string mode;
static event local_events[max_events];
static int local_n = 0;

static int64_t now_ns() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static pid_t tid() { return (pid_t)syscall(SYS_gettid); }

static void sleep_us(int64_t us) {
  timespec ts{(time_t)(us / 1000000), (long)(us % 1000000) * 1000};
  while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
  }
}

static void sleep_until(int64_t t_ns) {
  timespec ts{(time_t)(t_ns / 1000000000), (long)(t_ns % 1000000000)};
  while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
  }
}

static void print_event(FILE* f, const event& e) {
  fprintf(f, "%9.3f ms  %c pid=%d tid=%d  %s\n", (e.t_ns - wit->t0_ns) / 1e6, e.role,
          e.pid, e.tid, e.text);
}

// key events go to the local log; every event is printed at once in demo mode
static void vsay(bool key, const char* fmt, va_list ap) {
  if (!verbose && (!key || local_n == max_events)) return;
  event e;
  e.t_ns = now_ns();
  e.role = role;
  e.pid = getpid();
  e.tid = tid();
  vsnprintf(e.text, sizeof e.text, fmt, ap);
  if (verbose) {
    print_event(stdout, e);
    fflush(stdout);
  } else {
    local_events[local_n++] = e;
  }
}

static void say(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsay(false, fmt, ap);
  va_end(ap);
}

static void note(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsay(true, fmt, ap);
  va_end(ap);
}

[[noreturn]] static void die(const char* what) {
  fprintf(stderr, "%c: %s: %s\n", role, what, strerrorname_np(errno));
  _exit(2);
}

static std::string state(pthread_mutex_t* m) {
  char buf[96];
  snprintf(buf, sizeof buf, "__lock=0x%x __owner=%d __kind=0x%x", (unsigned)m->__data.__lock,
           m->__data.__owner, (unsigned)m->__data.__kind);
  return buf;
}

static void init_mutex(pthread_mutex_t* m) {
  pthread_mutexattr_t attr;
  pthread_mutexattr_init(&attr);
  pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
  pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
  say("before init: %s __list.__prev=%p __list.__next=%p", state(m).c_str(),
      (void*)m->__data.__list.__prev, (void*)m->__data.__list.__next);
  int rc = pthread_mutex_init(m, &attr);
  note("after  init: %s __list.__prev=%p __list.__next=%p", state(m).c_str(),
       (void*)m->__data.__list.__prev, (void*)m->__data.__list.__next);
  pthread_mutexattr_destroy(&attr);
  wit->inits.fetch_add(1);
  say("pthread_mutex_init -> %d", rc);
}

static void check_owner(int fd) {
  struct stat st;
  if (fstat(fd, &st) != 0) die("fstat");
  if (st.st_uid != getuid() || (st.st_mode & 0777) != 0600) {
    errno = EACCES;
    die("refuse object");
  }
  say("fstat: owner ok, mode %03o, size %lld", (unsigned)(st.st_mode & 0777),
      (long long)st.st_size);
}

static void* map_fd(int fd, size_t size) {
  void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) die("mmap");
  say("mmap %zu bytes at %p", size, p);
  return p;
}

static pthread_mutex_t* open_racy(int pause_ms) {
  const char* name = "/nmlab_ir_racy";
  bool should_init = false;
  int fd = shm_open(name, O_RDWR, S_IRUSR | S_IWUSR);
  if (fd < 0 && errno == ENOENT) {
    wit->enoents.fetch_add(1);
    note("shm_open(O_RDWR) -> ENOENT");
    if (pause_ms > 0) {
      say("pause %d ms", pause_ms);
      sleep_us(pause_ms * 1000LL);
    }
    fd = shm_open(name, O_RDWR | O_CREAT, S_IRUSR | S_IWUSR);
    should_init = true;
    note("shm_open(O_RDWR|O_CREAT) -> %s, should_init_mutex = true", fd >= 0 ? "ok" : "-1");
  } else {
    note("shm_open(O_RDWR) -> %s", fd >= 0 ? "ok" : "-1");
  }
  if (fd < 0) die("shm_open");
  check_owner(fd);
  if (ftruncate(fd, sizeof(pthread_mutex_t)) != 0) die("ftruncate");
  auto* m = (pthread_mutex_t*)map_fd(fd, sizeof(pthread_mutex_t));
  close(fd);
  if (should_init) init_mutex(m);
  return m;
}

static pthread_mutex_t* open_excl() {
  const char* name = "/nmlab_ir_excl";
  int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
  bool creator = fd >= 0;
  if (creator) {
    note("shm_open(O_RDWR|O_CREAT|O_EXCL) -> ok, creator");
  } else {
    if (errno != EEXIST) die("shm_open excl");
    note("shm_open(O_RDWR|O_CREAT|O_EXCL) -> EEXIST");
    fd = shm_open(name, O_RDWR, S_IRUSR | S_IWUSR);
    if (fd < 0) die("shm_open existing");
    say("shm_open(O_RDWR) -> ok");
  }
  check_owner(fd);
  if (ftruncate(fd, sizeof(excl_obj)) != 0) die("ftruncate");
  auto* o = (excl_obj*)map_fd(fd, sizeof(excl_obj));
  close(fd);
  if (creator) {
    init_mutex(&o->m);
    o->ready.store(1, std::memory_order_release);
    say("ready.store(1, release)");
    return &o->m;
  }
  if (o->ready.load(std::memory_order_acquire) == 0) {
    wit->not_ready.fetch_add(1);
    note("ready == 0, waiting");
    int64_t deadline = now_ns() + timeout_ms * 1000000LL;
    while (o->ready.load(std::memory_order_acquire) == 0) {
      if (now_ns() > deadline) {
        errno = ETIMEDOUT;
        die("wait ready");
      }
      sleep_us(100);
    }
  }
  say("ready.load(acquire) == 1");
  return &o->m;
}

static pthread_mutex_t* open_link() {
  const char* name = "/nmlab_ir_link";
  for (;;) {
    int fd = shm_open(name, O_RDWR, S_IRUSR | S_IWUSR);
    if (fd >= 0) {
      note("shm_open(O_RDWR) -> ok");
      check_owner(fd);
      auto* m = (pthread_mutex_t*)map_fd(fd, sizeof(pthread_mutex_t));
      close(fd);
      return m;
    }
    if (errno != ENOENT) die("shm_open");
    wit->enoents.fetch_add(1);
    note("shm_open(O_RDWR) -> ENOENT");
    char tmp[64];
    snprintf(tmp, sizeof tmp, "/nmlab_ir_tmp_%d", getpid());
    int tfd = shm_open(tmp, O_RDWR | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
    if (tfd < 0) die("shm_open tmp");
    say("shm_open(%s, O_RDWR|O_CREAT|O_EXCL) -> ok", tmp);
    if (ftruncate(tfd, sizeof(pthread_mutex_t)) != 0) die("ftruncate");
    auto* m = (pthread_mutex_t*)map_fd(tfd, sizeof(pthread_mutex_t));
    close(tfd);
    init_mutex(m);
    std::string from = std::string("/dev/shm") + tmp;
    std::string to = std::string("/dev/shm") + name;
    int rc = link(from.c_str(), to.c_str());
    int err = errno;
    shm_unlink(tmp);
    if (rc == 0) {
      note("link(tmp, real) -> 0, published; shm_unlink(tmp)");
      return m;
    }
    if (err != EEXIST) {
      errno = err;
      die("link");
    }
    wit->link_lost.fetch_add(1);
    note("link(tmp, real) -> EEXIST, drop temp object; shm_unlink(tmp)");
    munmap(m, sizeof(pthread_mutex_t));
  }
}

static void critical(pthread_mutex_t* m, int64_t hold_us) {
  int64_t deadline = now_ns() + timeout_ms * 1000000LL;
  bool reported_busy = false;
  for (;;) {
    int rc = pthread_mutex_trylock(m);
    if (rc == EOWNERDEAD) {
      int crc = pthread_mutex_consistent(m);
      note("pthread_mutex_trylock -> EOWNERDEAD, pthread_mutex_consistent -> %d", crc);
      rc = 0;
    }
    if (rc == 0) break;
    if (!reported_busy) {
      note("pthread_mutex_trylock -> %s, %s, polling every %d us", strerrorname_np(rc),
           state(m).c_str(), poll_us);
      reported_busy = true;
    }
    if (now_ns() > deadline) {
      wit->timeouts.fetch_add(1);
      note("timeout after %d ms: %s", timeout_ms, state(m).c_str());
      return;
    }
    sleep_us(poll_us);
  }
  std::string after_lock = state(m);
  int before = wit->inside.fetch_add(1);
  if (before != 0) wit->overlaps.fetch_add(1);
  note("trylock -> 0: %s, inside before = %d -> %s", after_lock.c_str(), before,
       before != 0 ? "OVERLAP" : "no overlap");
  sleep_us(hold_us);
  wit->inside.fetch_sub(1);
  note("before unlock: %s", state(m).c_str());
  int rc = pthread_mutex_unlock(m);
  if (rc != 0) wit->unlock_errors.fetch_add(1);
  note("pthread_mutex_unlock -> %d (%s)", rc, rc != 0 ? strerrorname_np(rc) : "ok");
}

static pthread_mutex_t* open_mode(int pause_ms) {
  if (mode == "racy") return open_racy(pause_ms);
  if (mode == "excl") return open_excl();
  return open_link();
}

static const char* mode_name() {
  if (mode == "racy") return "/nmlab_ir_racy";
  if (mode == "excl") return "/nmlab_ir_excl";
  return "/nmlab_ir_link";
}

[[noreturn]] static void child(char r, int s, int pause_ms, int64_t hold_us) {
  role = r;
  slot = s;
  robust_list_head* head = nullptr;
  size_t len = 0;
  syscall(SYS_get_robust_list, 0, &head, &len);
  say("start, robust_list head (TLS) at %p", (void*)head);
  pthread_mutex_t* m = open_mode(pause_ms);
  critical(m, hold_us);
  say("exit");
  memcpy(wit->events[slot], local_events, sizeof(event) * local_n);
  wit->n_events[slot] = local_n;
  _exit(0);
}

static void new_witness() {
  shm_unlink(mode_name());
  shm_unlink(witness_name);
  int fd = shm_open(witness_name, O_RDWR | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
  if (fd < 0) die("witness");
  if (ftruncate(fd, sizeof(witness)) != 0) die("witness ftruncate");
  wit = (witness*)mmap(nullptr, sizeof(witness), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (wit == MAP_FAILED) die("witness mmap");
  close(fd);
}

static void end_round() {
  munmap(wit, sizeof(witness));
  shm_unlink(witness_name);
  shm_unlink(mode_name());
}

static void wait_child(pid_t pid) {
  int st = 0;
  waitpid(pid, &st, 0);
  if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
    if (WIFSIGNALED(st)) printf("child %d killed by signal %d\n", pid, WTERMSIG(st));
    else printf("child %d exit status %d\n", pid, WEXITSTATUS(st));
  }
}

static void timed_run() {
  int pause_b = mode == "racy" ? 300 : 0;
  new_witness();
  fflush(stdout);
  wit->t0_ns = now_ns();
  pid_t b = fork();
  if (b == 0) child('B', 0, pause_b, 1500000);
  sleep_until(wit->t0_ns + 100000000LL);
  pid_t a = fork();
  if (a == 0) child('A', 1, 0, 1500000);
  wait_child(b);
  wait_child(a);
  fflush(stdout);
}

static void print_result() {
  printf("overlap=%s inits=%d unlock_err=%d timeouts=%d\n",
         wit->overlaps.load() ? "yes" : "no", wit->inits.load(),
         wit->unlock_errors.load(), wit->timeouts.load());
}

static void print_merged_log() {
  int i = 0, j = 0;
  while (i < wit->n_events[0] || j < wit->n_events[1]) {
    bool take_p = j >= wit->n_events[1] ||
                  (i < wit->n_events[0] && wit->events[0][i].t_ns <= wit->events[1][j].t_ns);
    if (take_p) print_event(stderr, wit->events[0][i++]);
    else print_event(stderr, wit->events[1][j++]);
  }
}

static void rate_round(int round, std::map<std::string, int>& logged) {
  new_witness();
  int p[2];
  if (pipe(p) != 0) die("pipe");
  fflush(stdout);
  pid_t kids[2];
  for (int i = 0; i < 2; i++) {
    kids[i] = fork();
    if (kids[i] == 0) {
      close(p[1]);
      char c;
      ssize_t r = read(p[0], &c, 1);
      (void)r;
      child(i == 0 ? 'P' : 'Q', i, 0, 1000);
    }
  }
  close(p[0]);
  wit->t0_ns = now_ns();
  close(p[1]);
  wait_child(kids[0]);
  wait_child(kids[1]);
  char line[160];
  int n = snprintf(line, sizeof line, "inits=%d overlap=%s", wit->inits.load(),
                   wit->overlaps.load() ? "yes" : "no");
  if (mode == "excl")
    n += snprintf(line + n, sizeof line - n, " waiter_saw_ready0=%d", wit->not_ready.load());
  if (mode == "link")
    n += snprintf(line + n, sizeof line - n, " enoent=%d link_eexist=%d", wit->enoents.load(),
                  wit->link_lost.load());
  snprintf(line + n, sizeof line - n, " unlock_err=%d timeouts=%d", wit->unlock_errors.load(),
           wit->timeouts.load());
  printf("%s\n", line);
  bool abnormal = wit->overlaps.load() || wit->unlock_errors.load() || wit->timeouts.load();
  if (abnormal && logged[line]++ < 2) {
    fprintf(stderr, "round %d: %s\n", round, line);
    print_merged_log();
  }
}

int main(int argc, char** argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: init_race demo|runs|rate racy|excl|link [n]\n");
    return 1;
  }
  std::string cmd = argv[1];
  mode = argv[2];
  int n = argc > 3 ? atoi(argv[3]) : 1;
  if (mode != "racy" && mode != "excl" && mode != "link") return 1;
  if (cmd == "demo") {
    verbose = true;
    printf("mode=%s: B starts at 0 ms, A at 100 ms, each holds 1500 ms; pause_ms B=%s A=%s\n",
           mode.c_str(), mode == "racy" ? "300" : "n/a", mode == "racy" ? "0" : "n/a");
    timed_run();
    print_result();
    end_round();
  } else if (cmd == "runs") {
    for (int i = 0; i < n; i++) {
      timed_run();
      print_result();
      end_round();
    }
  } else if (cmd == "rate") {
    timeout_ms = 1000;
    std::map<std::string, int> logged;
    for (int i = 0; i < n; i++) {
      rate_round(i + 1, logged);
      end_round();
    }
  } else {
    return 1;
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
cut -d' ' -f1-3 /proc/loadavg
# -> 2.52 2.43 2.45
cat /sys/class/power_supply/AC/online
# -> 1
cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
# -> powersave
cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference
# -> balance_performance
cat /sys/devices/system/cpu/intel_pstate/no_turbo
# -> 0
g++ -std=c++17 -O2 -Wall -Wextra -pthread init_race.cpp -o init_race
./init_race demo racy
# -> mode=racy: B starts at 0 ms, A at 100 ms, each holds 1500 ms; pause_ms B=300 A=0
# ->     0.223 ms  B pid=902338 tid=902338  start, robust_list head (TLS) at 0x7993bb72f6a0
# ->     0.346 ms  B pid=902338 tid=902338  shm_open(O_RDWR) -> ENOENT
# ->     0.360 ms  B pid=902338 tid=902338  pause 300 ms
# ->   100.545 ms  A pid=902339 tid=902339  start, robust_list head (TLS) at 0x7993bb72f6a0
# ->   100.761 ms  A pid=902339 tid=902339  shm_open(O_RDWR) -> ENOENT
# ->   100.807 ms  A pid=902339 tid=902339  shm_open(O_RDWR|O_CREAT) -> ok, should_init_mutex = true
# ->   100.827 ms  A pid=902339 tid=902339  fstat: owner ok, mode 600, size 0
# ->   100.863 ms  A pid=902339 tid=902339  mmap 40 bytes at 0x7993bbcd8000
# ->   100.966 ms  A pid=902339 tid=902339  before init: __lock=0x0 __owner=0 __kind=0x0 __list.__prev=(nil) __list.__next=(nil)
# ->   101.017 ms  A pid=902339 tid=902339  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->   101.031 ms  A pid=902339 tid=902339  pthread_mutex_init -> 0
# ->   101.046 ms  A pid=902339 tid=902339  trylock -> 0: __lock=0xdc4c3 __owner=902339 __kind=0x90, inside before = 0 -> no overlap
# ->   300.480 ms  B pid=902338 tid=902338  shm_open(O_RDWR|O_CREAT) -> ok, should_init_mutex = true
# ->   300.575 ms  B pid=902338 tid=902338  fstat: owner ok, mode 600, size 40
# ->   300.619 ms  B pid=902338 tid=902338  mmap 40 bytes at 0x7993bbcd8000
# ->   300.720 ms  B pid=902338 tid=902338  before init: __lock=0xdc4c3 __owner=902339 __kind=0x90 __list.__prev=0x7993bb72f6a0 __list.__next=0x7993bb72f6a0
# ->   300.768 ms  B pid=902338 tid=902338  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->   300.781 ms  B pid=902338 tid=902338  pthread_mutex_init -> 0
# ->   300.794 ms  B pid=902338 tid=902338  trylock -> 0: __lock=0xdc4c2 __owner=902338 __kind=0x90, inside before = 1 -> OVERLAP
# ->  1601.158 ms  A pid=902339 tid=902339  before unlock: __lock=0xdc4c2 __owner=902338 __kind=0x90
# ->  1601.263 ms  A pid=902339 tid=902339  pthread_mutex_unlock -> 1 (EPERM)
# ->  1601.285 ms  A pid=902339 tid=902339  exit
# ->  1800.900 ms  B pid=902338 tid=902338  before unlock: __lock=0xdc4c2 __owner=902338 __kind=0x90
# ->  1800.975 ms  B pid=902338 tid=902338  pthread_mutex_unlock -> 0 (ok)
# ->  1800.987 ms  B pid=902338 tid=902338  exit
# -> overlap=yes inits=2 unlock_err=1 timeouts=0
./init_race runs racy 5 | sort | uniq -c
# ->       5 overlap=yes inits=2 unlock_err=1 timeouts=0
./init_race demo excl
# -> mode=excl: B starts at 0 ms, A at 100 ms, each holds 1500 ms; pause_ms B=n/a A=n/a
# ->     0.166 ms  B pid=902579 tid=902579  start, robust_list head (TLS) at 0x75e436b606a0
# ->     0.255 ms  B pid=902579 tid=902579  shm_open(O_RDWR|O_CREAT|O_EXCL) -> ok, creator
# ->     0.264 ms  B pid=902579 tid=902579  fstat: owner ok, mode 600, size 0
# ->     0.277 ms  B pid=902579 tid=902579  mmap 48 bytes at 0x75e437109000
# ->     0.324 ms  B pid=902579 tid=902579  before init: __lock=0x0 __owner=0 __kind=0x0 __list.__prev=(nil) __list.__next=(nil)
# ->     0.347 ms  B pid=902579 tid=902579  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->     0.354 ms  B pid=902579 tid=902579  pthread_mutex_init -> 0
# ->     0.360 ms  B pid=902579 tid=902579  ready.store(1, release)
# ->     0.366 ms  B pid=902579 tid=902579  trylock -> 0: __lock=0xdc5b3 __owner=902579 __kind=0x90, inside before = 0 -> no overlap
# ->   100.515 ms  A pid=902580 tid=902580  start, robust_list head (TLS) at 0x75e436b606a0
# ->   100.690 ms  A pid=902580 tid=902580  shm_open(O_RDWR|O_CREAT|O_EXCL) -> EEXIST
# ->   100.709 ms  A pid=902580 tid=902580  shm_open(O_RDWR) -> ok
# ->   100.723 ms  A pid=902580 tid=902580  fstat: owner ok, mode 600, size 48
# ->   100.760 ms  A pid=902580 tid=902580  mmap 48 bytes at 0x75e437109000
# ->   100.774 ms  A pid=902580 tid=902580  ready.load(acquire) == 1
# ->   100.854 ms  A pid=902580 tid=902580  pthread_mutex_trylock -> EBUSY, __lock=0xdc5b3 __owner=902579 __kind=0x90, polling every 1000 us
# ->  1500.447 ms  B pid=902579 tid=902579  before unlock: __lock=0xdc5b3 __owner=902579 __kind=0x90
# ->  1500.486 ms  B pid=902579 tid=902579  pthread_mutex_unlock -> 0 (ok)
# ->  1500.494 ms  B pid=902579 tid=902579  exit
# ->  1501.140 ms  A pid=902580 tid=902580  trylock -> 0: __lock=0xdc5b4 __owner=902580 __kind=0x90, inside before = 0 -> no overlap
# ->  3001.236 ms  A pid=902580 tid=902580  before unlock: __lock=0xdc5b4 __owner=902580 __kind=0x90
# ->  3001.269 ms  A pid=902580 tid=902580  pthread_mutex_unlock -> 0 (ok)
# ->  3001.277 ms  A pid=902580 tid=902580  exit
# -> overlap=no inits=1 unlock_err=0 timeouts=0
./init_race runs excl 5 | sort | uniq -c
# ->       5 overlap=no inits=1 unlock_err=0 timeouts=0
./init_race demo link
# -> mode=link: B starts at 0 ms, A at 100 ms, each holds 1500 ms; pause_ms B=n/a A=n/a
# ->     0.264 ms  B pid=903004 tid=903004  start, robust_list head (TLS) at 0x75f2869786a0
# ->     0.420 ms  B pid=903004 tid=903004  shm_open(O_RDWR) -> ENOENT
# ->     0.455 ms  B pid=903004 tid=903004  shm_open(/nmlab_ir_tmp_903004, O_RDWR|O_CREAT|O_EXCL) -> ok
# ->     0.485 ms  B pid=903004 tid=903004  mmap 40 bytes at 0x75f286f21000
# ->     0.564 ms  B pid=903004 tid=903004  before init: __lock=0x0 __owner=0 __kind=0x0 __list.__prev=(nil) __list.__next=(nil)
# ->     0.600 ms  B pid=903004 tid=903004  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->     0.613 ms  B pid=903004 tid=903004  pthread_mutex_init -> 0
# ->     0.670 ms  B pid=903004 tid=903004  link(tmp, real) -> 0, published; shm_unlink(tmp)
# ->     0.688 ms  B pid=903004 tid=903004  trylock -> 0: __lock=0xdc75c __owner=903004 __kind=0x90, inside before = 0 -> no overlap
# ->   100.591 ms  A pid=903005 tid=903005  start, robust_list head (TLS) at 0x75f2869786a0
# ->   100.798 ms  A pid=903005 tid=903005  shm_open(O_RDWR) -> ok
# ->   100.820 ms  A pid=903005 tid=903005  fstat: owner ok, mode 600, size 40
# ->   100.852 ms  A pid=903005 tid=903005  mmap 40 bytes at 0x75f286f21000
# ->   100.961 ms  A pid=903005 tid=903005  pthread_mutex_trylock -> EBUSY, __lock=0xdc75c __owner=903004 __kind=0x90, polling every 1000 us
# ->  1500.808 ms  B pid=903004 tid=903004  before unlock: __lock=0xdc75c __owner=903004 __kind=0x90
# ->  1500.867 ms  B pid=903004 tid=903004  pthread_mutex_unlock -> 0 (ok)
# ->  1500.879 ms  B pid=903004 tid=903004  exit
# ->  1501.252 ms  A pid=903005 tid=903005  trylock -> 0: __lock=0xdc75d __owner=903005 __kind=0x90, inside before = 0 -> no overlap
# ->  3001.374 ms  A pid=903005 tid=903005  before unlock: __lock=0xdc75d __owner=903005 __kind=0x90
# ->  3001.431 ms  A pid=903005 tid=903005  pthread_mutex_unlock -> 0 (ok)
# ->  3001.444 ms  A pid=903005 tid=903005  exit
# -> overlap=no inits=1 unlock_err=0 timeouts=0
./init_race runs link 5 | sort | uniq -c
# ->       5 overlap=no inits=1 unlock_err=0 timeouts=0
./init_race rate racy 1000 2>log_racy.txt | sort | uniq -c
# ->      55 inits=1 overlap=no unlock_err=0 timeouts=0
# ->       3 inits=1 overlap=yes unlock_err=1 timeouts=0
# ->     242 inits=2 overlap=no unlock_err=0 timeouts=0
# ->       4 inits=2 overlap=no unlock_err=1 timeouts=1
# ->     696 inits=2 overlap=yes unlock_err=1 timeouts=0
cat log_racy.txt
# -> round 2: inits=2 overlap=yes unlock_err=1 timeouts=0
# ->     0.075 ms  Q pid=903399 tid=903399  shm_open(O_RDWR) -> ENOENT
# ->     0.083 ms  P pid=903398 tid=903398  shm_open(O_RDWR) -> ENOENT
# ->     0.101 ms  Q pid=903399 tid=903399  shm_open(O_RDWR|O_CREAT) -> ok, should_init_mutex = true
# ->     0.104 ms  P pid=903398 tid=903398  shm_open(O_RDWR|O_CREAT) -> ok, should_init_mutex = true
# ->     0.206 ms  P pid=903398 tid=903398  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->     0.211 ms  P pid=903398 tid=903398  trylock -> 0: __lock=0xdc8e6 __owner=903398 __kind=0x90, inside before = 0 -> no overlap
# ->     0.254 ms  Q pid=903399 tid=903399  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->     0.257 ms  Q pid=903399 tid=903399  trylock -> 0: __lock=0xdc8e7 __owner=903399 __kind=0x90, inside before = 1 -> OVERLAP
# ->     1.272 ms  P pid=903398 tid=903398  before unlock: __lock=0xdc8e7 __owner=903399 __kind=0x90
# ->     1.278 ms  P pid=903398 tid=903398  pthread_mutex_unlock -> 1 (EPERM)
# ->     1.317 ms  Q pid=903399 tid=903399  before unlock: __lock=0xdc8e7 __owner=903399 __kind=0x90
# ->     1.319 ms  Q pid=903399 tid=903399  pthread_mutex_unlock -> 0 (ok)
# -> round 3: inits=2 overlap=yes unlock_err=1 timeouts=0
# ->     0.104 ms  Q pid=903401 tid=903401  shm_open(O_RDWR) -> ENOENT
# ->     0.116 ms  P pid=903400 tid=903400  shm_open(O_RDWR) -> ENOENT
# ->     0.132 ms  Q pid=903401 tid=903401  shm_open(O_RDWR|O_CREAT) -> ok, should_init_mutex = true
# ->     0.143 ms  P pid=903400 tid=903400  shm_open(O_RDWR|O_CREAT) -> ok, should_init_mutex = true
# ->     0.213 ms  Q pid=903401 tid=903401  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->     0.215 ms  Q pid=903401 tid=903401  trylock -> 0: __lock=0xdc8e9 __owner=903401 __kind=0x90, inside before = 0 -> no overlap
# ->     0.220 ms  P pid=903400 tid=903400  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->     0.222 ms  P pid=903400 tid=903400  trylock -> 0: __lock=0xdc8e8 __owner=903400 __kind=0x90, inside before = 1 -> OVERLAP
# ->     1.274 ms  Q pid=903401 tid=903401  before unlock: __lock=0xdc8e8 __owner=903400 __kind=0x90
# ->     1.278 ms  Q pid=903401 tid=903401  pthread_mutex_unlock -> 1 (EPERM)
# ->     1.280 ms  P pid=903400 tid=903400  before unlock: __lock=0xdc8e8 __owner=903400 __kind=0x90
# ->     1.281 ms  P pid=903400 tid=903400  pthread_mutex_unlock -> 0 (ok)
# -> round 19: inits=1 overlap=yes unlock_err=1 timeouts=0
# ->     0.074 ms  Q pid=903433 tid=903433  shm_open(O_RDWR) -> ENOENT
# ->     0.094 ms  Q pid=903433 tid=903433  shm_open(O_RDWR|O_CREAT) -> ok, should_init_mutex = true
# ->     0.102 ms  P pid=903432 tid=903432  shm_open(O_RDWR) -> ok
# ->     0.124 ms  Q pid=903433 tid=903433  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->     0.125 ms  Q pid=903433 tid=903433  trylock -> 0: __lock=0xdc909 __owner=903433 __kind=0x90, inside before = 0 -> no overlap
# ->     0.133 ms  P pid=903432 tid=903432  trylock -> 0: __lock=0x1 __owner=903432 __kind=0x0, inside before = 1 -> OVERLAP
# ->     1.186 ms  Q pid=903433 tid=903433  before unlock: __lock=0xdc909 __owner=903433 __kind=0x90
# ->     1.187 ms  Q pid=903433 tid=903433  pthread_mutex_unlock -> 0 (ok)
# ->     1.195 ms  P pid=903432 tid=903432  before unlock: __lock=0x0 __owner=0 __kind=0x90
# ->     1.207 ms  P pid=903432 tid=903432  pthread_mutex_unlock -> 1 (EPERM)
# -> round 285: inits=2 overlap=no unlock_err=1 timeouts=1
# ->     0.045 ms  Q pid=903987 tid=903987  shm_open(O_RDWR) -> ENOENT
# ->     0.055 ms  P pid=903986 tid=903986  shm_open(O_RDWR) -> ENOENT
# ->     0.065 ms  Q pid=903987 tid=903987  shm_open(O_RDWR|O_CREAT) -> ok, should_init_mutex = true
# ->     0.074 ms  P pid=903986 tid=903986  shm_open(O_RDWR|O_CREAT) -> ok, should_init_mutex = true
# ->     0.093 ms  Q pid=903987 tid=903987  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->     0.095 ms  Q pid=903987 tid=903987  trylock -> 0: __lock=0x1 __owner=903987 __kind=0x0, inside before = 0 -> no overlap
# ->     0.095 ms  P pid=903986 tid=903986  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->     0.098 ms  P pid=903986 tid=903986  pthread_mutex_trylock -> EBUSY, __lock=0x1 __owner=903987 __kind=0x90, polling every 1000 us
# ->     1.149 ms  Q pid=903987 tid=903987  before unlock: __lock=0x1 __owner=903987 __kind=0x90
# ->     1.152 ms  Q pid=903987 tid=903987  pthread_mutex_unlock -> 1 (EPERM)
# ->  1000.130 ms  P pid=903986 tid=903986  timeout after 1000 ms: __lock=0x1 __owner=903987 __kind=0x90
# -> round 436: inits=2 overlap=no unlock_err=1 timeouts=1
# ->     0.052 ms  Q pid=904317 tid=904317  shm_open(O_RDWR) -> ENOENT
# ->     0.054 ms  P pid=904316 tid=904316  shm_open(O_RDWR) -> ENOENT
# ->     0.071 ms  Q pid=904317 tid=904317  shm_open(O_RDWR|O_CREAT) -> ok, should_init_mutex = true
# ->     0.071 ms  P pid=904316 tid=904316  shm_open(O_RDWR|O_CREAT) -> ok, should_init_mutex = true
# ->     0.097 ms  P pid=904316 tid=904316  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->     0.098 ms  P pid=904316 tid=904316  trylock -> 0: __lock=0x1 __owner=904316 __kind=0x90, inside before = 0 -> no overlap
# ->     0.098 ms  Q pid=904317 tid=904317  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->     0.102 ms  Q pid=904317 tid=904317  pthread_mutex_trylock -> EBUSY, __lock=0x1 __owner=904316 __kind=0x90, polling every 1000 us
# ->     1.154 ms  P pid=904316 tid=904316  before unlock: __lock=0x1 __owner=904316 __kind=0x90
# ->     1.157 ms  P pid=904316 tid=904316  pthread_mutex_unlock -> 1 (EPERM)
# ->  1000.301 ms  Q pid=904317 tid=904317  timeout after 1000 ms: __lock=0x1 __owner=904316 __kind=0x90
# -> round 439: inits=1 overlap=yes unlock_err=1 timeouts=0
# ->     0.067 ms  Q pid=904334 tid=904334  shm_open(O_RDWR) -> ENOENT
# ->     0.089 ms  Q pid=904334 tid=904334  shm_open(O_RDWR|O_CREAT) -> ok, should_init_mutex = true
# ->     0.092 ms  P pid=904333 tid=904333  shm_open(O_RDWR) -> ok
# ->     0.121 ms  Q pid=904334 tid=904334  after  init: __lock=0x0 __owner=0 __kind=0x90 __list.__prev=(nil) __list.__next=(nil)
# ->     0.123 ms  Q pid=904334 tid=904334  trylock -> 0: __lock=0xdcc8e __owner=904334 __kind=0x90, inside before = 0 -> no overlap
# ->     0.131 ms  P pid=904333 tid=904333  trylock -> 0: __lock=0x1 __owner=904333 __kind=0x0, inside before = 1 -> OVERLAP
# ->     1.192 ms  Q pid=904334 tid=904334  before unlock: __lock=0xdcc8e __owner=904334 __kind=0x90
# ->     1.196 ms  Q pid=904334 tid=904334  pthread_mutex_unlock -> 0 (ok)
# ->     1.211 ms  P pid=904333 tid=904333  before unlock: __lock=0xdcc8e __owner=904334 __kind=0x90
# ->     1.222 ms  P pid=904333 tid=904333  pthread_mutex_unlock -> 1 (EPERM)
./init_race rate excl 1000 2>log_excl.txt | sort | uniq -c
# ->      19 inits=1 overlap=no waiter_saw_ready0=0 unlock_err=0 timeouts=0
# ->     981 inits=1 overlap=no waiter_saw_ready0=1 unlock_err=0 timeouts=0
cat log_excl.txt
./init_race rate link 1000 2>log_link.txt | sort | uniq -c
# ->       5 inits=1 overlap=no enoent=1 link_eexist=0 unlock_err=0 timeouts=0
# ->     995 inits=2 overlap=no enoent=2 link_eexist=1 unlock_err=0 timeouts=0
cat log_link.txt
ls /dev/shm | grep -c nmlab_ir
# -> 0
```

</details>

**Init lần hai xóa khóa đang giữ.** Ở `demo racy`:

- A có TID 902339, tức `0xdc4c3`. A init rồi lock, và `__lock` nhận đúng TID đó, vì robust mutex ghi TID của chủ vào futex word ([`pthread_mutex_trylock.c`, dòng 163-173](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L163-L173)). `__kind=0x90` là `PTHREAD_MUTEX_ROBUST_NORMAL_NP` (16) cộng bit pshared (128) ([`pthreadP.h`, dòng 67-75](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L67-L75), [dòng 116](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L116)).
- Lúc 300 ms, B mở với `O_CREAT`. Tên đã có nên B chỉ mở object của A, nhưng B vẫn tưởng mình là người tạo. Ngay trước init, B thấy khóa của A: `__lock=0xdc4c3`, `__owner=902339`.
- `__list.__prev` và `__list.__next` cùng bằng `0x7993bb72f6a0`, địa chỉ đầu robust list của A. Khi lock, glibc móc mutex vào robust list của thread ([`descr.h`, dòng 199-213](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/descr.h#L199-L213), [`pthread_mutex_trylock.c`, dòng 191-201](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L191-L201)). Trước khi lock, robust list của A rỗng: đầu list trỏ về chính nó ([`dl-tls_init_tp.c`, dòng 86-94](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/dl-tls_init_tp.c#L86-L94)). Lock chèn mutex vào làm phần tử duy nhất, nên cả `__prev` lẫn `__next` của mutex đều trỏ về đầu list (mục 5.2 của [robust.md](../robust/robust.md)). A và B in cùng địa chỉ đầu list vì cả hai được fork từ cùng một thread của chương trình chạy lab: process con có đúng thread đã gọi `fork()` và bản sao của cả không gian địa chỉ của cha ([fork(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/fork.2.html#description)).
- Sau `pthread_mutex_init()` của B, mọi trường về 0 trừ `__kind`. B lock được ngay với TID của nó (`0xdc4c2`) trong khi A vẫn ở trong critical section: hai bên chồng nhau (`OVERLAP`).
- Lúc 1601 ms, A unlock và nhận `EPERM` (1). Unlock của robust mutex đòi phần TID của `__lock` bằng TID của thread gọi ([`pthread_mutex_unlock.c`, dòng 139-145](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L139-L145)), mà `__lock` giờ là TID của B.
- Năm lần chạy `runs racy 5` đều ra cùng kết quả.

**`O_EXCL` và `link` không bị chồng.** Ở `excl`, A gặp `EEXIST`, mở object có sẵn và thấy `ready == 1`. A nhận `EBUSY` cho tới khi B unlock lúc 1500.486 ms, rồi lock được lúc 1501.140 ms. Ở `link`, A mở thẳng được tên thật, vì tên chỉ xuất hiện sau khi mutex đã init xong. Năm lần chạy mỗi chế độ đều không chồng.

**Khi hai process khởi động cùng lúc.** Lệnh `rate` chạy với điều kiện ghi ở đầu Output: máy cắm sạc, governor `powersave`, EPP `balance_performance`, turbo bật, load khoảng 2.5. Ở `racy`:

- $242 + 4 + 696 = 942$ lượt có cả hai process cùng init.
- $696 + 3 = 699$ lượt có cả hai cùng ở trong critical section, mỗi lượt kèm một lần unlock trả `EPERM`.
- 4 lượt mutex bị kẹt: một process chờ hết hạn 1000 ms dù không ai giữ khóa nữa.

Nhật ký các lượt bất thường cho thấy ba kịch bản:

- **Lượt 2 và 3** (`inits=2 overlap=yes`): đúng kịch bản của `demo`. Lần init thứ hai xóa khóa của process đầu.
- **Lượt 19 và 439** (`inits=1 overlap=yes`): P mở object trước khi Q init xong. Trylock của P trả 0 với `__lock=0x1 __kind=0x0`, tức đi nhánh mutex thường trên 40 byte 0. Init của Q xóa khóa đó, Q lock với TID của mình, và hai bên chồng nhau. Lúc P unlock, `__kind` đã là `0x90`, nên unlock đi nhánh robust và trả `EPERM`.
- **Lượt 285 và 436** (`timeouts=1`): cùng một kịch bản, với P và Q đổi vai. Lấy lượt 285. Q init xong lúc 0.093 ms, rồi trylock được với `__lock=0x1`. Giá trị 1 cho thấy trylock đã đi nhánh mutex thường, tức nó đọc `__kind` bằng 0: `memset` trong init của P đã xóa `__kind`, còn lần ghi `0x90` của P chưa tới. Lúc Q unlock, `__kind` đã là `0x90`, nên unlock đi nhánh robust, trả `EPERM`, và `__lock` kẹt ở 1. P nhận `EBUSY` tới hết hạn 1000 ms.

Suy ra từ source: không process nào unlock được mutex kẹt này nữa. Unlock của robust mutex đòi TID trong `__lock` (dòng 139-145 ở trên), mà 1 không phải TID của ai. Kernel cũng không gỡ khi process thoát, vì `handle_futex_death()` chỉ xử lý futex mang TID của thread đang chết ([`core.c`, dòng 710-719](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/core.c#L710-L719)).

Ở lượt 285, bốn giá trị sau không xếp được thành một thứ tự tuần tự. P ghi `__kind=0x90` rồi đọc `__lock` và thấy 0. Q ghi `__lock=1` rồi đọc `__kind` và thấy 0. Nếu mọi lần ghi và lần đọc xếp được thành một hàng, lần đọc đứng cuối hàng phải thấy lần ghi của process kia. Kết quả này khớp với kiểu đổi thứ tự "ghi rồi đọc" mà x86 cho phép: lần ghi của P còn nằm trong store buffer của core khi P đọc `__lock` (mục 2.2 của [memory-order.md](../../../memory-order/memory-order.md)). Lab không đọc được store buffer, nên chỉ khẳng định kết cục: `__lock` kẹt ở 1. Các giá trị của lượt 436 thì xếp được thành một hàng.

Ở `excl` không lượt nào chồng. Ở 981 lượt, bên chờ mở object khi `ready` còn 0, tức lúc đó mutex chưa init xong. Không có biến `ready`, các lượt đó có thể đã trylock trên mutex chưa init. Ở `link` cũng không lượt nào chồng. Có 995 lượt cả hai process cùng init, nhưng lần init thứ hai nằm trên object tạm của riêng process thua, `link()` trả `EEXIST` và object đó bị bỏ. Kết quả không tất định và phụ thuộc thời điểm hai process chạy, nên các con số chỉ đúng cho lần đo này.

**Khi process tạo chết giữa chừng.** Hai giao thức `excl` và `link` khác nhau khi process tạo chết sau khi tạo tên mà trước khi init xong. Chương trình dưới đây cho process tạo tự `raise(SIGKILL)` đúng lúc đó. Với `excl`, nó chết sau `shm_open(O_CREAT | O_EXCL)`, `ftruncate` và `mmap`, trước khi init và đặt `ready`. Với `link`, nó chết sau khi tạo object tạm, trước khi init và `link()`. Hai process đến sau chạy cùng lúc theo đúng giao thức, chờ `ready` tối đa 1000 ms. Lệnh `ls` liệt kê các tên còn lại trong `/dev/shm`:

<details>
<summary>Code</summary>

```cpp
// init_crash: the process that creates a named POSIX shared memory object holding a
// process-shared robust pthread mutex dies before pthread_mutex_init. Two protocols:
//   excl - shm_open(O_CREAT|O_EXCL); the creator inits, then sets a ready flag.
//          The creator dies after mmap: the name stays with ready == 0, and every
//          later process waits for ready until its deadline.
//   link - glibc 2.35 sem_open style: init under /nmlab_ic_tmp_<pid>, then link()
//          it to the real name. The creator dies before init and link(): the real
//          name never appears, later processes publish their own object, and only
//          the dead process's temp object is left behind.
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread init_crash.cpp -o init_crash
// Run:   ./init_crash crash excl|link   creator role, killed by SIGKILL before init
//        ./init_crash open excl|link    full protocol of a later process, then lock
//                                       and unlock; exit 1 if ready times out
//        ./init_crash ls                /dev/shm entries named nmlab_ic*
//        ./init_crash clean             shm_unlink every nmlab_ic* name

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

struct excl_obj {
  std::atomic<int> ready;
  pthread_mutex_t m;
};

static const char* excl_name = "/nmlab_ic_excl";
static const char* link_name = "/nmlab_ic_link";
static const char* prefix = "nmlab_ic";
static const int timeout_ms = 1000;
static const int poll_us = 100;

static int64_t now_ns() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

[[noreturn]] static void die(const char* what) {
  fprintf(stderr, "pid %d: %s: %s\n", getpid(), what, strerrorname_np(errno));
  _exit(2);
}

static std::string tmp_name() { return "/nmlab_ic_tmp_" + std::to_string(getpid()); }

static void init_mutex(pthread_mutex_t* m) {
  pthread_mutexattr_t attr;
  pthread_mutexattr_init(&attr);
  pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
  pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
  int rc = pthread_mutex_init(m, &attr);
  pthread_mutexattr_destroy(&attr);
  printf("pid %d: pthread_mutex_init -> %d\n", getpid(), rc);
}

static void check_owner(int fd) {
  struct stat st;
  if (fstat(fd, &st) != 0) die("fstat");
  if (st.st_uid != getuid() || (st.st_mode & 0777) != 0600) {
    errno = EACCES;
    die("refuse object");
  }
  printf("pid %d: fstat: owner ok, mode %03o, size %lld\n", getpid(),
         (unsigned)(st.st_mode & 0777), (long long)st.st_size);
}

static void* map_fd(int fd, size_t size) {
  void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) die("mmap");
  return p;
}

static void* create_mapped(const char* name, size_t size) {
  int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
  if (fd < 0) die("shm_open create");
  if (ftruncate(fd, size) != 0) die("ftruncate");
  void* p = map_fd(fd, size);
  close(fd);
  return p;
}

static void crash_excl() {
  create_mapped(excl_name, sizeof(excl_obj));
  printf("pid %d: created %s, %zu bytes, dying before init\n", getpid(), excl_name,
         sizeof(excl_obj));
  raise(SIGKILL);
}

static void crash_link() {
  std::string tmp = tmp_name();
  create_mapped(tmp.c_str(), sizeof(pthread_mutex_t));
  printf("pid %d: created %s, %zu bytes, dying before init and link()\n", getpid(),
         tmp.c_str(), sizeof(pthread_mutex_t));
  raise(SIGKILL);
}

static pthread_mutex_t* open_excl() {
  int fd = shm_open(excl_name, O_RDWR | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
  bool creator = fd >= 0;
  if (creator) {
    printf("pid %d: shm_open(%s, O_RDWR|O_CREAT|O_EXCL) -> ok, creator\n", getpid(), excl_name);
  } else {
    if (errno != EEXIST) die("shm_open excl");
    printf("pid %d: shm_open(%s, O_RDWR|O_CREAT|O_EXCL) -> EEXIST\n", getpid(), excl_name);
    fd = shm_open(excl_name, O_RDWR, S_IRUSR | S_IWUSR);
    if (fd < 0) die("shm_open existing");
    printf("pid %d: shm_open(%s, O_RDWR) -> ok\n", getpid(), excl_name);
  }
  check_owner(fd);
  if (ftruncate(fd, sizeof(excl_obj)) != 0) die("ftruncate");
  auto* o = (excl_obj*)map_fd(fd, sizeof(excl_obj));
  close(fd);
  if (creator) {
    init_mutex(&o->m);
    o->ready.store(1, std::memory_order_release);
    return &o->m;
  }
  int64_t t0 = now_ns();
  for (;;) {
    int ready = o->ready.load(std::memory_order_acquire);
    double waited_ms = (now_ns() - t0) / 1e6;
    if (ready == 1) {
      printf("pid %d: ready == 1 after %.3f ms\n", getpid(), waited_ms);
      return &o->m;
    }
    if (waited_ms > timeout_ms) {
      printf("pid %d: timeout: waited %.3f ms, ready == %d\n", getpid(), waited_ms, ready);
      exit(1);
    }
    usleep(poll_us);
  }
}

static pthread_mutex_t* open_link() {
  std::string from = std::string("/dev/shm") + tmp_name();
  std::string to = std::string("/dev/shm") + link_name;
  for (;;) {
    int fd = shm_open(link_name, O_RDWR, S_IRUSR | S_IWUSR);
    if (fd >= 0) {
      printf("pid %d: shm_open(%s, O_RDWR) -> ok\n", getpid(), link_name);
      check_owner(fd);
      auto* m = (pthread_mutex_t*)map_fd(fd, sizeof(pthread_mutex_t));
      close(fd);
      return m;
    }
    if (errno != ENOENT) die("shm_open");
    printf("pid %d: shm_open(%s, O_RDWR) -> ENOENT\n", getpid(), link_name);
    std::string tmp = tmp_name();
    auto* m = (pthread_mutex_t*)create_mapped(tmp.c_str(), sizeof(pthread_mutex_t));
    printf("pid %d: shm_open(%s, O_RDWR|O_CREAT|O_EXCL) -> ok\n", getpid(), tmp.c_str());
    init_mutex(m);
    int rc = link(from.c_str(), to.c_str());
    int err = errno;
    shm_unlink(tmp.c_str());
    if (rc == 0) {
      printf("pid %d: link(tmp, %s) -> 0, published; shm_unlink(tmp)\n", getpid(), link_name);
      return m;
    }
    if (err != EEXIST) {
      errno = err;
      die("link");
    }
    printf("pid %d: link(tmp, %s) -> EEXIST; shm_unlink(tmp)\n", getpid(), link_name);
    munmap(m, sizeof(pthread_mutex_t));
  }
}

static void lock_unlock(pthread_mutex_t* m) {
  int rc = pthread_mutex_lock(m);
  if (rc == EOWNERDEAD) rc = pthread_mutex_consistent(m);
  printf("pid %d: pthread_mutex_lock -> %d\n", getpid(), rc);
  if (rc != 0) exit(1);
  rc = pthread_mutex_unlock(m);
  printf("pid %d: pthread_mutex_unlock -> %d\n", getpid(), rc);
  if (rc != 0) exit(1);
}

static std::vector<std::string> shm_names() {
  std::vector<std::string> names;
  DIR* d = opendir("/dev/shm");
  if (!d) die("opendir");
  while (dirent* e = readdir(d)) {
    if (strncmp(e->d_name, prefix, strlen(prefix)) == 0) names.push_back(e->d_name);
  }
  closedir(d);
  std::sort(names.begin(), names.end());
  return names;
}

static void list() {
  for (const std::string& n : shm_names()) {
    std::string path = "/dev/shm/" + n;
    struct stat st;
    if (stat(path.c_str(), &st) != 0) die("stat");
    printf("%s size=%lld mode=%03o", n.c_str(), (long long)st.st_size,
           (unsigned)(st.st_mode & 0777));
    if ("/" + n == excl_name && st.st_size == (off_t)sizeof(excl_obj)) {
      int fd = shm_open(excl_name, O_RDONLY, 0);
      if (fd < 0) die("shm_open ls");
      auto* o = (excl_obj*)mmap(nullptr, sizeof(excl_obj), PROT_READ, MAP_SHARED, fd, 0);
      if (o == MAP_FAILED) die("mmap ls");
      close(fd);
      printf(" ready=%d", o->ready.load(std::memory_order_acquire));
      munmap(o, sizeof(excl_obj));
    }
    printf("\n");
  }
}

static void clean() {
  int removed = 0;
  for (const std::string& n : shm_names()) {
    if (shm_unlink(("/" + n).c_str()) == 0) removed++;
  }
  printf("removed names: %d\n", removed);
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  std::string cmd = argc > 1 ? argv[1] : "";
  std::string mode = argc > 2 ? argv[2] : "";
  if (cmd == "ls") {
    list();
  } else if (cmd == "clean") {
    clean();
  } else if (cmd == "crash" && mode == "excl") {
    crash_excl();
  } else if (cmd == "crash" && mode == "link") {
    crash_link();
  } else if (cmd == "open" && (mode == "excl" || mode == "link")) {
    lock_unlock(mode == "excl" ? open_excl() : open_link());
  } else {
    fprintf(stderr, "usage: init_crash crash|open excl|link | ls | clean\n");
    return 1;
  }
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
cut -d' ' -f1-3 /proc/loadavg
# -> 2.65 2.56 2.47
cat /sys/class/power_supply/AC/online
# -> 1
cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
# -> powersave
cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference
# -> balance_performance
cat /sys/devices/system/cpu/intel_pstate/no_turbo
# -> 0
g++ -std=c++17 -O2 -Wall -Wextra -pthread init_crash.cpp -o init_crash
./init_crash clean
# -> removed names: 0
./init_crash crash excl; echo "exit $?"
# -> pid 1078503: created /nmlab_ic_excl, 48 bytes, dying before init
# -> bash: line 1: 1078503 Killed                  ./init_crash crash excl
# -> exit 137
(./init_crash open excl & ./init_crash open excl & wait) | tee excl1.log
# -> pid 1078513: shm_open(/nmlab_ic_excl, O_RDWR|O_CREAT|O_EXCL) -> EEXIST
# -> pid 1078513: shm_open(/nmlab_ic_excl, O_RDWR) -> ok
# -> pid 1078513: fstat: owner ok, mode 600, size 48
# -> pid 1078514: shm_open(/nmlab_ic_excl, O_RDWR|O_CREAT|O_EXCL) -> EEXIST
# -> pid 1078514: shm_open(/nmlab_ic_excl, O_RDWR) -> ok
# -> pid 1078514: fstat: owner ok, mode 600, size 48
# -> pid 1078513: timeout: waited 1000.057 ms, ready == 0
# -> pid 1078514: timeout: waited 1000.130 ms, ready == 0
./init_crash ls
# -> nmlab_ic_excl size=48 mode=600 ready=0
./init_crash clean
# -> removed names: 1
./init_crash crash link; echo "exit $?"
# -> pid 1078536: created /nmlab_ic_tmp_1078536, 40 bytes, dying before init and link()
# -> bash: line 1: 1078536 Killed                  ./init_crash crash link
# -> exit 137
(./init_crash open link & ./init_crash open link & wait) | tee link1.log
# -> pid 1078541: shm_open(/nmlab_ic_link, O_RDWR) -> ENOENT
# -> pid 1078541: shm_open(/nmlab_ic_tmp_1078541, O_RDWR|O_CREAT|O_EXCL) -> ok
# -> pid 1078541: pthread_mutex_init -> 0
# -> pid 1078541: link(tmp, /nmlab_ic_link) -> 0, published; shm_unlink(tmp)
# -> pid 1078541: pthread_mutex_lock -> 0
# -> pid 1078541: pthread_mutex_unlock -> 0
# -> pid 1078542: shm_open(/nmlab_ic_link, O_RDWR) -> ok
# -> pid 1078542: fstat: owner ok, mode 600, size 40
# -> pid 1078542: pthread_mutex_lock -> 0
# -> pid 1078542: pthread_mutex_unlock -> 0
./init_crash ls
# -> nmlab_ic_link size=40 mode=600
# -> nmlab_ic_tmp_1078536 size=40 mode=600
for i in 1 2 3 4 5; do ./init_crash clean; ./init_crash crash excl; ./init_crash open excl & ./init_crash open excl & wait; ./init_crash ls; done > excl5.log 2>&1
for i in 1 2 3 4 5; do ./init_crash clean; ./init_crash crash link; ./init_crash open link & ./init_crash open link & wait; ./init_crash ls; done > link5.log 2>&1
awk '/O_EXCL\) ->/{p++} /timeout/{t++} /^nmlab_ic_excl /{n++} END{print "timed out:", t, "of", p, "processes"; print "name left after:", n, "of 5 runs"}' excl5.log
# -> timed out: 10 of 10 processes
# -> name left after: 5 of 5 runs
grep -ho 'waited [0-9.]* ms' excl1.log excl5.log | awk '{print $2}' | LC_ALL=C sort -n | LC_ALL=C awk '{v[NR]=$1} END{if (NR % 2) m = v[(NR+1)/2]; else m = (v[NR/2]+v[NR/2+1])/2; printf "n %d median %.3f min %.3f max %.3f ms\n", NR, m, v[1], v[NR]}'
# -> n 12 median 1000.103 min 1000.057 max 1000.215 ms
awk '/O_RDWR\) ->/{seen[$2]=1} /_lock -> 0/{l++} /link\(.*EEXIST/{e++} /^nmlab_ic_tmp_/{t++} /^nmlab_ic_link /{n++} END{print "locked:", l, "of", length(seen), "processes"; print "link() -> EEXIST:", e; print "temp objects left:", t, "real name present:", n, "of 5 runs"}' link5.log
# -> locked: 10 of 10 processes
# -> link() -> EEXIST: 1
# -> temp objects left: 5 real name present: 5 of 5 runs
./init_crash clean
# -> removed names: 2
ls /dev/shm | grep -c nmlab_ic
# -> 0
```

</details>

- **`excl`.** Process tạo chết với mã 137, tức $128 + 9$, mã bash dùng cho process chết vì `SIGKILL` ([bash(1)](https://manpages.ubuntu.com/manpages/jammy/en/man1/bash.1.html#exit-status)). Tên `/nmlab_ic_excl` đã có, dài 48 byte (biến `ready` 4 byte, 4 byte đệm và mutex 40 byte), mode 600, `ready=0`. Hai process đến sau gặp `EEXIST`, mở object, chờ `ready` rồi bỏ cuộc. Qua 12 process hết hạn (2 ở lượt đầu, 10 ở 5 lượt sau), thời gian chờ có median 1000.10 ms, min-max 1000.06-1000.22 ms: vòng chờ chỉ kiểm hạn sau mỗi lần ngủ 100 us, nên vượt 1000 ms một chút. Sau cả 5 lượt, tên vẫn còn với `ready=0`. Mọi process mở tên này về sau đều hết hạn như vậy, tới khi có người `shm_unlink()` tên (lại gặp rủi ro ở mục 4.3) hay tới khi tắt máy.
- **`link`.** Khi process tạo chết, tên thật chưa xuất hiện. Process đến trước gặp `ENOENT`, tự làm object tạm, init rồi `link()` thành công. Process kia mở thẳng tên thật, vì lúc nó đến tên đã có. Cả 10 process của 5 lượt đều lock và unlock được. Một lượt có cả hai process cùng tự init, và bên thua nhận `EEXIST` từ `link()`, như ở lệnh `rate` phía trên. Sau mỗi lượt, `/dev/shm` còn object tạm 40 byte của process đã chết, `nmlab_ic_tmp_<pid>`, và không process nào xóa nó.

> Trên Linux, process init mutex phải là process duy nhất tạo ra tên, và process khác chỉ được dùng mutex sau khi init xong. `O_CREAT | O_EXCL` kèm biến `ready`, hay init dưới tên tạm rồi `link()`, bảo đảm cả hai điều. Khi process tạo chết giữa chừng, hai cách khác nhau. Với `O_EXCL`, tên kẹt ở `ready == 0` tới khi bị xóa, nên vòng chờ `ready` phải có hạn. Với `link()`, tên thật chưa xuất hiện, và chỉ object tạm bị rò. `flock()` không có bước init nào: trạng thái khóa nằm trong kernel, trong danh sách khóa của inode ([`locks.c`, dòng 1048-1056](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L1048-L1056)).

### 4.3. Rủi ro khi xóa tên

`shm_unlink()` xóa tên trước khi trả về, còn nội dung object chỉ bị hủy khi mọi lần mở và mọi mapping đã hết. Sau đó, `shm_open()` với cùng tên hoạt động như thể chưa có object nào ([POSIX `shm_unlink()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/shm_unlink.html#tag_16_534_03)). `sem_unlink()` cũng vậy ([POSIX `sem_unlink()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/sem_unlink.html#tag_16_510_03)), và file thường bị `unlink()` vẫn tồn tại tới khi fd cuối cùng trỏ tới nó đóng ([unlink(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/unlink.2.html#description)).

Hệ quả: xóa tên khi một process khác vẫn đang dùng nó sẽ tách khóa làm hai. Process đã mở trước vẫn dùng object cũ, còn process mở sau tạo một object mới. README của Chromium `named_system_lock` kể chuỗi ba process A, B, C ([README, dòng 24-36](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/README.md#L24-L36)):

1. A thấy tên chưa có, tạo object, init mutex và lock.
2. B thấy tên đã có, mở object đó.
3. A unlock rồi `shm_unlink()`. B vẫn dùng được object cũ, còn lần mở theo tên sau đó gặp `ENOENT`.
4. C thấy tên chưa có, tạo object mới.
5. B lock mutex trong object cũ.
6. C init và lock mutex trong object mới.

B và C cùng giữ "một" named mutex, vì thật ra đó là hai mutex khác nhau dưới cùng một tên. Không process nào biết lúc nào xóa tên là an toàn. Vì vậy Chromium cố ý không bao giờ xóa, và chấp nhận rò khoảng 40 byte cho mỗi tên ([README, dòng 38-41](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/README.md#L38-L41)). Hình dưới vẽ lại lần chạy bản `shm` của lab dưới đây. Sau khi A xóa tên lúc 300 ms, B vẫn giữ mutex trong object X, còn C tạo object Y mới lúc 600 ms, nên B và C cùng ở trong critical section từ 600 tới 900 ms:

<p align="center">
  <img src="images/unlink_race.svg" alt="Dòng thời gian của A, B, C: A giữ object X tới 300 ms rồi xóa tên, B giữ X từ 300 tới 1300 ms, C tạo object Y và giữ từ 600 tới 900 ms, hai khoảng chồng nhau 300 ms">
</p>

Chương trình dưới đây dựng lại chuỗi đó với ba process riêng, chạy từ shell. A tạo và lock lúc 0 ms, B mở và lock lúc 100 ms, A unlock rồi xóa tên lúc 300 ms, C mở theo tên lúc 600 ms. Bản `shm` dùng robust mutex trong object `shm_open()`, mở theo thứ tự của Chromium. Bản `flock` dùng file khóa, và A `unlink()` file trước khi `LOCK_UN`. Bản `flock_check` thêm một bước sau khi lock: so inode của fd với inode của đường dẫn, khác nhau hay đường dẫn không còn thì làm lại từ đầu. Bản `flock_check_d` dùng cùng bước kiểm và thêm process D: A xóa file lúc 300 ms nhưng giữ khóa tới 400 ms, còn D tạo lại file lúc 350 ms. Lịch dựa trên thời gian, nên Output in điều kiện đo ở đầu:

<details>
<summary>Code</summary>

```cpp
// unlink_race: replays the unlink race from the README of Chromium's
// components/named_system_lock. A creates and locks a named lock, B opens it
// and waits, A unlocks and removes the name, C opens the name later.
// Modes:
//   shm            pthread mutex in POSIX shm "/nmlab_ur_shm", opened like Chromium
//   flock          flock() on "nmlab_ur.lock"; A unlinks it before LOCK_UN
//   flock_check    as flock, but after locking compare fstat(fd) with stat(path)
//                  and start over when they differ
//   flock_check_d  as flock_check, but A unlinks at 300 ms and keeps the lock
//                  until 400 ms, and a role D creates a new file at 350 ms, so
//                  B wakes up to find the path on another inode
// Each role is its own process started from the shell; all share one t0 on
// CLOCK_MONOTONIC and print "ms role pid event ino" lines.
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread unlink_race.cpp -o unlink_race
// Run:   t0=$(( $(./unlink_race now) + 200000000 ))
//        for r in A B C; do ./unlink_race run shm $r $t0 >> log & done; wait
//        sort -n log; ./unlink_race overlap log; ./unlink_race clean
//        (roles A B C D for flock_check_d)
// Other: ./unlink_race at T0 MS        sleep until t0 + MS
//        ./unlink_race locks T0 LOG    /proc/locks lines on the inodes in LOG
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <set>
#include <string>
#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *shm_name = "/nmlab_ur_shm";
static const char *lock_path = "nmlab_ur.lock";

enum mode_t_ { mode_shm, mode_flock, mode_check, mode_check_d };

static long long t0_ns;
static char role = '?';

static long long now_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void sleep_until_ns(long long t) {
    timespec ts{static_cast<time_t>(t / 1000000000LL), static_cast<long>(t % 1000000000LL)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
    }
}

static void sleep_until_ms(long long ms) { sleep_until_ns(t0_ns + ms * 1000000LL); }

static double ms_now() { return (now_ns() - t0_ns) / 1e6; }

// One write() per line, so lines from A, B and C never tear in the shared log.
static void event(const char *what, int fd) {
    char ino[32] = "-";
    struct stat st;
    if (fd >= 0 && fstat(fd, &st) == 0)
        snprintf(ino, sizeof ino, "%lu", static_cast<unsigned long>(st.st_ino));
    char line[200];
    int n = snprintf(line, sizeof line, "%7.1f %c pid=%d %-30s ino=%s\n", ms_now(), role,
                     static_cast<int>(getpid()), what, ino);
    if (write(1, line, n) != n)
        _exit(1);
}

static void die(const char *what) {
    char buf[128];
    snprintf(buf, sizeof buf, "%s: %s", what, strerror(errno));
    event(buf, -1);
    _exit(1);
}

struct handle {
    int fd;
    pthread_mutex_t *mtx;
};

// Chromium's order: open existing; on ENOENT create, size and init.
static handle shm_take() {
    bool created = false;
    int fd = shm_open(shm_name, O_RDWR, 0);
    if (fd >= 0) {
        event("shm_open ok (exists)", fd);
    } else {
        if (errno != ENOENT)
            die("shm_open");
        event("shm_open ENOENT", -1);
        fd = shm_open(shm_name, O_RDWR | O_CREAT, 0600);
        if (fd < 0)
            die("shm_open O_CREAT");
        if (ftruncate(fd, sizeof(pthread_mutex_t)) != 0)
            die("ftruncate");
        created = true;
        event("shm_open O_CREAT, created", fd);
    }
    void *p = mmap(nullptr, sizeof(pthread_mutex_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED)
        die("mmap");
    auto *mtx = static_cast<pthread_mutex_t *>(p);
    if (created) {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
        pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
        pthread_mutex_init(mtx, &attr);
        pthread_mutexattr_destroy(&attr);
        event("mutex init", fd);
    }
    event("lock call", fd);
    int r = pthread_mutex_lock(mtx);
    if (r == EOWNERDEAD) {
        pthread_mutex_consistent(mtx);
        event("EOWNERDEAD, made consistent", fd);
    } else if (r != 0) {
        errno = r;
        die("pthread_mutex_lock");
    }
    event("locked, enter cs", fd);
    return {fd, mtx};
}

static int file_open() {
    int fd = open(lock_path, O_RDWR | O_CLOEXEC);
    if (fd >= 0) {
        event("open ok (exists)", fd);
        return fd;
    }
    if (errno != ENOENT)
        die("open");
    event("open ENOENT", -1);
    fd = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0)
        die("open O_CREAT");
    event("open O_CREAT, created", fd);
    return fd;
}

static handle file_take(bool check) {
    for (;;) {
        int fd = file_open();
        event("lock call", fd);
        if (flock(fd, LOCK_EX) != 0)
            die("flock");
        if (!check) {
            event("locked, enter cs", fd);
            return {fd, nullptr};
        }
        event("locked", fd);
        struct stat fs, ps;
        if (fstat(fd, &fs) != 0)
            die("fstat");
        if (stat(lock_path, &ps) != 0) {
            if (errno != ENOENT)
                die("stat");
            event("check: stat ENOENT, retry", fd);
        } else if (ps.st_ino != fs.st_ino || ps.st_dev != fs.st_dev) {
            char buf[64];
            snprintf(buf, sizeof buf, "check: path ino %lu, retry", static_cast<unsigned long>(ps.st_ino));
            event(buf, fd);
        } else {
            event("check ok, enter cs", fd);
            return {fd, nullptr};
        }
        close(fd);
    }
}

static handle take(mode_t_ mode) {
    if (mode == mode_shm)
        return shm_take();
    return file_take(mode == mode_check || mode == mode_check_d);
}

static void release(handle h) {
    if (h.mtx) {
        pthread_mutex_unlock(h.mtx);
        event("unlock, leave cs", h.fd);
        munmap(h.mtx, sizeof(pthread_mutex_t));
    } else {
        flock(h.fd, LOCK_UN);
        event("LOCK_UN, leave cs", h.fd);
    }
    close(h.fd);
}

static int run(mode_t_ mode) {
    if (role == 'A') {
        sleep_until_ms(0);
        handle h = take(mode);
        sleep_until_ms(300);
        if (h.mtx) {
            pthread_mutex_unlock(h.mtx);
            event("unlock, leave cs", h.fd);
            if (shm_unlink(shm_name) != 0)
                die("shm_unlink");
            event("shm_unlink", h.fd);
        } else {
            if (unlink(lock_path) != 0)
                die("unlink");
            event("unlink", h.fd);
            if (mode == mode_check_d)
                sleep_until_ms(400);
            flock(h.fd, LOCK_UN);
            event("LOCK_UN, leave cs", h.fd);
        }
        return 0;
    }
    if (role == 'B') {
        sleep_until_ms(100);
        handle h = take(mode);
        // In flock_check_d B gets the lock after D, so it holds 1000 ms from then.
        if (mode == mode_check_d)
            sleep_until_ns(now_ns() + 1000 * 1000000LL);
        else
            sleep_until_ms(1300);
        release(h);
        return 0;
    }
    if (role == 'D') {
        sleep_until_ms(350);
        handle h = take(mode);
        sleep_until_ns(now_ns() + 300 * 1000000LL);
        release(h);
        return 0;
    }
    sleep_until_ms(600);
    handle h = take(mode);
    sleep_until_ns(now_ns() + 300 * 1000000LL);
    release(h);
    return 0;
}

// Log line: "<ms> <role> pid=<n> <event...> ino=<n>"
static bool parse(const char *line, double *ms, char *who, unsigned long *ino) {
    if (sscanf(line, "%lf %c", ms, who) != 2)
        return false;
    const char *p = strstr(line, "ino=");
    *ino = 0;
    if (p && p[4] >= '0' && p[4] <= '9')
        *ino = strtoul(p + 4, nullptr, 10);
    return true;
}

static int show_locks(const char *log) {
    std::set<unsigned long> inos;
    FILE *f = fopen(log, "r");
    if (!f)
        return 1;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        double ms;
        char who;
        unsigned long ino;
        if (parse(line, &ms, &who, &ino) && ino)
            inos.insert(ino);
    }
    fclose(f);
    f = fopen("/proc/locks", "r");
    if (!f)
        return 1;
    double at = ms_now();
    while (fgets(line, sizeof line, f)) {
        if (!strstr(line, "FLOCK"))
            continue;
        char copy[256];
        snprintf(copy, sizeof copy, "%s", line);
        for (char *tok = strtok(copy, " \n"); tok; tok = strtok(nullptr, " \n")) {
            const char *last = strrchr(tok, ':');
            if (!last || last == strchr(tok, ':'))
                continue;
            if (inos.count(strtoul(last + 1, nullptr, 10)))
                printf("%7.1f /proc/locks: %s", at, line);
            break;
        }
    }
    fclose(f);
    return 0;
}

// Checks every pair of the roles B, C, D that entered the critical section.
static int overlap(const char *log) {
    double enter[3] = {-1, -1, -1}, leave[3] = {-1, -1, -1};
    FILE *f = fopen(log, "r");
    if (!f)
        return 1;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        double ms;
        char who;
        unsigned long ino;
        if (!parse(line, &ms, &who, &ino) || who < 'B' || who > 'D')
            continue;
        int i = who - 'B';
        if (strstr(line, "enter cs"))
            enter[i] = ms;
        if (strstr(line, "leave cs"))
            leave[i] = ms;
    }
    fclose(f);
    std::string found, all;
    char buf[128];
    for (int i = 0; i < 3; i++) {
        if (enter[i] < 0)
            continue;
        snprintf(buf, sizeof buf, "%s%c in cs %.1f..%.1f ms", all.empty() ? "" : ", ", 'B' + i, enter[i], leave[i]);
        all += buf;
        for (int j = i + 1; j < 3; j++) {
            if (enter[j] < 0)
                continue;
            double from = enter[i] > enter[j] ? enter[i] : enter[j];
            double to = leave[i] < leave[j] ? leave[i] : leave[j];
            if (from >= to)
                continue;
            snprintf(buf, sizeof buf, "%s%c and %c both in cs from %.1f to %.1f ms (%.1f ms)",
                     found.empty() ? "" : "; ", 'B' + i, 'B' + j, from, to, to - from);
            found += buf;
        }
    }
    if (!found.empty())
        printf("overlap: %s\n", found.c_str());
    else
        printf("no overlap: %s\n", all.c_str());
    return 0;
}

int main(int argc, char **argv) {
    std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "now" && argc == 2) {
        printf("%lld\n", now_ns());
        return 0;
    }
    if (cmd == "at" && argc == 4) {
        t0_ns = atoll(argv[2]);
        sleep_until_ms(atoll(argv[3]));
        return 0;
    }
    if (cmd == "run" && argc == 5) {
        std::string m = argv[2];
        role = argv[3][0];
        t0_ns = atoll(argv[4]);
        if (m == "shm")
            return run(mode_shm);
        if (m == "flock")
            return run(mode_flock);
        if (m == "flock_check")
            return run(mode_check);
        if (m == "flock_check_d")
            return run(mode_check_d);
    }
    if (cmd == "locks" && argc == 4) {
        t0_ns = atoll(argv[2]);
        return show_locks(argv[3]);
    }
    if (cmd == "overlap" && argc == 3)
        return overlap(argv[2]);
    if (cmd == "clean" && argc == 2) {
        shm_unlink(shm_name);
        unlink(lock_path);
        return 0;
    }
    fprintf(stderr, "usage: unlink_race now | at T0 MS | run MODE A|B|C|D T0 | locks T0 LOG | overlap LOG | clean\n");
    return 2;
}
```

</details>

<details>
<summary>Output</summary>

```bash
cut -d' ' -f1-3 /proc/loadavg
# -> 2.43 2.46 2.44
cat /sys/class/power_supply/AC/online
# -> 1
cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
# -> powersave
cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference
# -> balance_performance
cat /sys/devices/system/cpu/intel_pstate/no_turbo
# -> 0
g++ -std=c++17 -O2 -Wall -Wextra -pthread unlink_race.cpp -o unlink_race
race() {
  : > log
  t0=$(( $(./unlink_race now) + 200000000 ))
  ./unlink_race run $1 A $t0 >> log &
  ./unlink_race run $1 B $t0 >> log & pb=$!
  ./unlink_race run $1 C $t0 >> log & pc=$!
  if [ $1 = flock_check_d ]; then
    ./unlink_race run $1 D $t0 >> log &
    ./unlink_race at $t0 500
    ./unlink_race locks $t0 log
  fi
  ./unlink_race at $t0 750
  if [ $1 = shm ]; then
    stat -c '%n %i' /dev/shm/nmlab_ur_shm
    for p in $pb $pc; do echo "pid=$p maps: $(grep nmlab_ur /proc/$p/maps)"; done
  else
    ./unlink_race locks $t0 log
    stat -c '%n %i' nmlab_ur.lock
    LC_ALL=C ls -n nmlab_ur.lock
  fi
  wait
  sort -s -n -k1,1 log
  ./unlink_race overlap log
  ./unlink_race clean
}
race shm
# -> /dev/shm/nmlab_ur_shm 31552
# -> pid=1082189 maps: 7967d5908000-7967d5909000 rw-s 00000000 00:1d 31551                      /dev/shm/nmlab_ur_shm (deleted)
# -> pid=1082190 maps: 75768b659000-75768b65a000 rw-s 00000000 00:1d 31552                      /dev/shm/nmlab_ur_shm
# ->     0.1 A pid=1082188 shm_open ENOENT                ino=-
# ->     0.3 A pid=1082188 shm_open O_CREAT, created      ino=31551
# ->     0.3 A pid=1082188 mutex init                     ino=31551
# ->     0.3 A pid=1082188 lock call                      ino=31551
# ->     0.3 A pid=1082188 locked, enter cs               ino=31551
# ->   100.5 B pid=1082189 shm_open ok (exists)           ino=31551
# ->   100.6 B pid=1082189 lock call                      ino=31551
# ->   300.4 A pid=1082188 unlock, leave cs               ino=31551
# ->   300.5 A pid=1082188 shm_unlink                     ino=31551
# ->   300.5 B pid=1082189 locked, enter cs               ino=31551
# ->   600.2 C pid=1082190 shm_open ENOENT                ino=-
# ->   600.3 C pid=1082190 shm_open O_CREAT, created      ino=31552
# ->   600.4 C pid=1082190 mutex init                     ino=31552
# ->   600.4 C pid=1082190 lock call                      ino=31552
# ->   600.4 C pid=1082190 locked, enter cs               ino=31552
# ->   900.6 C pid=1082190 unlock, leave cs               ino=31552
# ->  1300.3 B pid=1082189 unlock, leave cs               ino=31551
# -> overlap: B and C both in cs from 600.4 to 900.6 ms (300.2 ms)
for i in 1 2 3 4 5; do race shm; done > loop_shm.txt
grep -E '^(overlap|no overlap)' loop_shm.txt
# -> overlap: B and C both in cs from 600.3 to 900.5 ms (300.2 ms)
# -> overlap: B and C both in cs from 600.7 to 900.8 ms (300.1 ms)
# -> overlap: B and C both in cs from 600.4 to 900.5 ms (300.1 ms)
# -> overlap: B and C both in cs from 600.3 to 900.4 ms (300.1 ms)
# -> overlap: B and C both in cs from 600.3 to 900.4 ms (300.1 ms)
echo "overlap count: $(grep -c '^overlap' loop_shm.txt)/5"
# -> overlap count: 5/5
echo "B retry lines: $(grep -c 'B pid=.*retry' loop_shm.txt)"
# -> B retry lines: 0
race flock
# ->   753.1 /proc/locks: 12: FLOCK  ADVISORY  WRITE 1082486 00:1c:1645270 0 EOF
# ->   753.1 /proc/locks: 37: FLOCK  ADVISORY  WRITE 1082487 00:1c:1641264 0 EOF
# -> nmlab_ur.lock 1641264
# -> -rw------- 1 1001 1001 0 Nov 26 17:58 nmlab_ur.lock
# ->     0.2 A pid=1082485 open ENOENT                    ino=-
# ->     0.4 A pid=1082485 open O_CREAT, created          ino=1645270
# ->     0.5 A pid=1082485 lock call                      ino=1645270
# ->     0.5 A pid=1082485 locked, enter cs               ino=1645270
# ->   100.4 B pid=1082486 open ok (exists)               ino=1645270
# ->   100.5 B pid=1082486 lock call                      ino=1645270
# ->   300.2 A pid=1082485 unlink                         ino=1645270
# ->   300.2 A pid=1082485 LOCK_UN, leave cs              ino=1645270
# ->   300.3 B pid=1082486 locked, enter cs               ino=1645270
# ->   600.1 C pid=1082487 open ENOENT                    ino=-
# ->   600.3 C pid=1082487 open O_CREAT, created          ino=1641264
# ->   600.3 C pid=1082487 lock call                      ino=1641264
# ->   600.3 C pid=1082487 locked, enter cs               ino=1641264
# ->   900.4 C pid=1082487 LOCK_UN, leave cs              ino=1641264
# ->  1300.1 B pid=1082486 LOCK_UN, leave cs              ino=1645270
# -> overlap: B and C both in cs from 600.3 to 900.4 ms (300.1 ms)
for i in 1 2 3 4 5; do race flock; done > loop_flock.txt
grep -E '^(overlap|no overlap)' loop_flock.txt
# -> overlap: B and C both in cs from 600.6 to 900.7 ms (300.1 ms)
# -> overlap: B and C both in cs from 600.7 to 900.8 ms (300.1 ms)
# -> overlap: B and C both in cs from 600.4 to 900.5 ms (300.1 ms)
# -> overlap: B and C both in cs from 600.6 to 900.9 ms (300.3 ms)
# -> overlap: B and C both in cs from 600.6 to 900.7 ms (300.1 ms)
echo "overlap count: $(grep -c '^overlap' loop_flock.txt)/5"
# -> overlap count: 5/5
echo "B retry lines: $(grep -c 'B pid=.*retry' loop_flock.txt)"
# -> B retry lines: 0
race flock_check
# ->   754.4 /proc/locks: 68: FLOCK  ADVISORY  WRITE 1082796 00:1c:1644634 0 EOF
# ->   754.4 /proc/locks: 68: -> FLOCK  ADVISORY  WRITE 1082797 00:1c:1644634 0 EOF
# -> nmlab_ur.lock 1644634
# -> -rw------- 1 1001 1001 0 Nov 26 17:58 nmlab_ur.lock
# ->     0.1 A pid=1082795 open ENOENT                    ino=-
# ->     0.4 A pid=1082795 open O_CREAT, created          ino=1643998
# ->     0.4 A pid=1082795 lock call                      ino=1643998
# ->     0.4 A pid=1082795 locked                         ino=1643998
# ->     0.4 A pid=1082795 check ok, enter cs             ino=1643998
# ->   100.2 B pid=1082796 open ok (exists)               ino=1643998
# ->   100.3 B pid=1082796 lock call                      ino=1643998
# ->   300.2 A pid=1082795 unlink                         ino=1643998
# ->   300.3 A pid=1082795 LOCK_UN, leave cs              ino=1643998
# ->   300.4 B pid=1082796 locked                         ino=1643998
# ->   300.5 B pid=1082796 check: stat ENOENT, retry      ino=1643998
# ->   300.5 B pid=1082796 open ENOENT                    ino=-
# ->   300.6 B pid=1082796 open O_CREAT, created          ino=1644634
# ->   300.7 B pid=1082796 lock call                      ino=1644634
# ->   300.7 B pid=1082796 locked                         ino=1644634
# ->   300.7 B pid=1082796 check ok, enter cs             ino=1644634
# ->   600.2 C pid=1082797 open ok (exists)               ino=1644634
# ->   600.2 C pid=1082797 lock call                      ino=1644634
# ->  1300.1 B pid=1082796 LOCK_UN, leave cs              ino=1644634
# ->  1300.2 C pid=1082797 locked                         ino=1644634
# ->  1300.2 C pid=1082797 check ok, enter cs             ino=1644634
# ->  1600.6 C pid=1082797 LOCK_UN, leave cs              ino=1644634
# -> no overlap: B in cs 300.7..1300.1 ms, C in cs 1300.2..1600.6 ms
for i in 1 2 3 4 5; do race flock_check; done > loop_flock_check.txt
grep -E '^(overlap|no overlap)' loop_flock_check.txt
# -> no overlap: B in cs 301.0..1300.3 ms, C in cs 1300.5..1600.8 ms
# -> no overlap: B in cs 300.8..1300.3 ms, C in cs 1300.5..1600.8 ms
# -> no overlap: B in cs 300.6..1300.4 ms, C in cs 1300.5..1600.9 ms
# -> no overlap: B in cs 300.8..1300.1 ms, C in cs 1300.3..1600.5 ms
# -> no overlap: B in cs 302.6..1300.0 ms, C in cs 1300.1..1600.2 ms
echo "overlap count: $(grep -c '^overlap' loop_flock_check.txt)/5"
# -> overlap count: 0/5
echo "B retry lines: $(grep -c 'B pid=.*retry' loop_flock_check.txt)"
# -> B retry lines: 5
race flock_check_d
# ->   503.9 /proc/locks: 49: FLOCK  ADVISORY  WRITE 1083118 00:1c:1644000 0 EOF
# ->   503.9 /proc/locks: 49: -> FLOCK  ADVISORY  WRITE 1083116 00:1c:1644000 0 EOF
# ->   753.1 /proc/locks: 16: FLOCK  ADVISORY  WRITE 1083116 00:1c:1644000 0 EOF
# ->   753.1 /proc/locks: 16: -> FLOCK  ADVISORY  WRITE 1083117 00:1c:1644000 0 EOF
# -> nmlab_ur.lock 1644000
# -> -rw------- 1 1001 1001 0 Nov 26 17:58 nmlab_ur.lock
# ->     0.3 A pid=1083115 open ENOENT                    ino=-
# ->     0.5 A pid=1083115 open O_CREAT, created          ino=1645570
# ->     0.5 A pid=1083115 lock call                      ino=1645570
# ->     0.5 A pid=1083115 locked                         ino=1645570
# ->     0.5 A pid=1083115 check ok, enter cs             ino=1645570
# ->   100.4 B pid=1083116 open ok (exists)               ino=1645570
# ->   100.5 B pid=1083116 lock call                      ino=1645570
# ->   300.5 A pid=1083115 unlink                         ino=1645570
# ->   350.3 D pid=1083118 open ENOENT                    ino=-
# ->   352.6 D pid=1083118 open O_CREAT, created          ino=1644000
# ->   352.6 D pid=1083118 lock call                      ino=1644000
# ->   352.6 D pid=1083118 locked                         ino=1644000
# ->   352.7 D pid=1083118 check ok, enter cs             ino=1644000
# ->   400.2 A pid=1083115 LOCK_UN, leave cs              ino=1645570
# ->   400.3 B pid=1083116 locked                         ino=1645570
# ->   400.3 B pid=1083116 check: path ino 1644000, retry ino=1645570
# ->   400.4 B pid=1083116 open ok (exists)               ino=1644000
# ->   400.4 B pid=1083116 lock call                      ino=1644000
# ->   600.4 C pid=1083117 open ok (exists)               ino=1644000
# ->   600.4 C pid=1083117 lock call                      ino=1644000
# ->   652.8 D pid=1083118 LOCK_UN, leave cs              ino=1644000
# ->   652.8 B pid=1083116 locked                         ino=1644000
# ->   652.8 B pid=1083116 check ok, enter cs             ino=1644000
# ->  1653.0 B pid=1083116 LOCK_UN, leave cs              ino=1644000
# ->  1653.1 C pid=1083117 locked                         ino=1644000
# ->  1653.2 C pid=1083117 check ok, enter cs             ino=1644000
# ->  1953.5 C pid=1083117 LOCK_UN, leave cs              ino=1644000
# -> no overlap: B in cs 652.8..1653.0 ms, C in cs 1653.2..1953.5 ms, D in cs 352.7..652.8 ms
for i in 1 2 3 4 5; do race flock_check_d; done > loop_flock_check_d.txt
grep -E '^(overlap|no overlap)' loop_flock_check_d.txt
# -> no overlap: B in cs 650.8..1651.2 ms, C in cs 1651.4..1951.5 ms, D in cs 350.7..650.8 ms
# -> no overlap: B in cs 651.2..1651.6 ms, C in cs 1651.8..1952.1 ms, D in cs 350.7..651.1 ms
# -> no overlap: B in cs 650.7..1650.8 ms, C in cs 1651.1..1951.2 ms, D in cs 350.4..650.5 ms
# -> no overlap: B in cs 650.7..1650.9 ms, C in cs 1651.0..1951.2 ms, D in cs 350.3..650.6 ms
# -> no overlap: B in cs 650.8..1651.1 ms, C in cs 1651.3..1951.4 ms, D in cs 350.3..650.6 ms
echo "overlap count: $(grep -c '^overlap' loop_flock_check_d.txt)/5"
# -> overlap count: 0/5
echo "B retry lines: $(grep -c 'B pid=.*retry' loop_flock_check_d.txt)"
# -> B retry lines: 5
echo "B retry lines, other inode: $(grep -c 'B pid=.*path ino.*retry' loop_flock_check_d.txt)"
# -> B retry lines, other inode: 5
ls /dev/shm | grep -c nmlab_ur
# -> 0
test -e nmlab_ur.lock && echo "nmlab_ur.lock: still there" || echo "nmlab_ur.lock: gone"
# -> nmlab_ur.lock: gone
```

</details>

- **Bản `shm`.** A và B dùng object inode 31551, C tạo object inode 31552. Lúc 750 ms, `stat` theo tên chỉ thấy 31552. Dòng `/proc/<pid>/maps` của B ghi object của nó là `/dev/shm/nmlab_ur_shm (deleted)`: cùng tên cũ, nhưng object không còn tên. B ở trong critical section từ 300.5 tới 1300.3 ms, C từ 600.4 tới 900.6 ms, nên hai bên chồng nhau 300.2 ms. Cả 5 lần chạy đều chồng.
- **Bản `flock`.** `/proc/locks` có hai khóa `WRITE` cùng lúc: của B (PID 1082486) trên inode 1645270 và của C (PID 1082487) trên inode 1641264. Kernel giữ khóa theo từng inode ([`locks.c`, dòng 1064-1074](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L1064-L1074)), nên hai khóa trên hai inode không xung đột. Cả 5 lần chạy đều chồng.
- **Bản `flock_check`.** B lấy được khóa lúc 300.4 ms, nhưng `stat` theo tên gặp `ENOENT` vì A đã xóa file. B đóng fd, tạo file mới inode 1644634 và lock lại. C đến lúc 600 ms, mở đúng file của B và phải chờ. Dòng `68: -> FLOCK` là khóa của C đang chờ sau khóa số 68 của B ([`locks.c`, dòng 2801-2805](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L2801-L2805)). Không lần nào chồng.
- **Bản `flock_check_d`.** Bản này chạy nhánh lỗi còn lại của bước kiểm: đường dẫn còn, nhưng trỏ tới inode khác. D tạo file mới inode 1644000 lúc 352.6 ms và lock được ngay, vì A chỉ giữ khóa trên inode cũ 1645570. Lúc 400.3 ms A thả khóa, B tỉnh dậy và thấy đường dẫn trỏ tới inode 1644000, còn fd của nó trỏ tới inode 1645570. B làm lại từ đầu trên file của D: dòng `49: -> FLOCK` lúc 503.9 ms là khóa của B đang chờ sau khóa số 49 của D. D ở trong critical section từ 352.7 tới 652.8 ms, B từ 652.8 tới 1653.0 ms, C từ 1653.2 tới 1953.5 ms. Không lần nào chồng, và cả 5 lần B đều làm lại vì inode khác.

> Đừng xóa tên của một khóa khi process khác có thể vẫn đang mở nó. Chromium không bao giờ `shm_unlink()`. MDD để file khóa trong `/run/lock` và không xóa (mục 7.2). Buộc phải xóa thì mọi process, sau khi lấy được khóa, phải kiểm lại inode như bản `flock_check` và `flock_check_d`.

### 4.4. Khóa của process đã chết

Process giữ khóa có thể chết vì segfault, `kill -9` hay OOM killer, trong khi các process khác vẫn sống và chờ. Mục 6 của [process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md) cho thấy chuyện đó với mutex trong vùng nhớ không tên. Với named mutex, tên sống tiếp sau mọi process, nên khóa kẹt cũng còn lại (phần 3 dưới đây). Ba cách cài ở mục 4 cho ba kết quả khác nhau.

Chương trình dưới đây cài cả ba cách, mỗi lệnh là một process riêng chạy từ shell. Phần 1 cho một process giữ khóa 2 s, process thứ hai đến sau 0.5 s. Lệnh `hold` và `wait` in thêm thời điểm trên `CLOCK_MONOTONIC`, để giải thích số đo. Ngay sau phần 1, lệnh `shm stuck` tạo object mà không bao giờ đặt `ready`, để thấy vòng chờ `ready` có hạn. Phần 2 `kill -9` process đang giữ, đọc trạng thái còn lại, rồi cho một process mới chờ tối đa 3 s. Phần 3 kiểm tên còn lại sau khi mọi process thoát. Phần 4 kill một process con đang giữ khóa rồi thử lock ngay, và thử lại sau `waitpid()`:

<details>
<summary>Code</summary>

```cpp
// holder.cpp: three ways to build a named mutex on Linux and what happens
// when the process holding it is killed.
//   shm   : robust process-shared pthread mutex inside shm_open("/nmlab_hd_shm")
//   sem   : named semaphore sem_open("/nmlab_hd_sem") with value 1
//   flock : flock(LOCK_EX) on the file nmlab_hd.lock in the current directory
// Subcommands (each run is its own process):
//   <kind> hold <sec>     lock, print the time, hold, unlock, print the time
//   <kind> wait           wait up to 3000 ms, print result, waited ms, the
//                         start time t0 and the end time t1
//   <kind> state          print the current state without locking
//   <kind> unlink         remove the name
//   shm stuck             create and size the shm object, exit before ready
//   killcheck <kind> <n>  n times: child locks, parent kills it, then tries
//                         a non-blocking lock right away and after waitpid
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread holder.cpp -o holder
// Run:   ./holder shm hold 2 & sleep 0.5; ./holder shm wait; wait
// Times (at=, t0=, t1=) are CLOCK_MONOTONIC in ms, comparable across processes.

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <string>

#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *shm_name = "/nmlab_hd_shm";
static const char *sem_name = "/nmlab_hd_sem";
static const char *sem_file = "/dev/shm/sem.nmlab_hd_sem";
static const char *lock_file = "nmlab_hd.lock";
static const int wait_ms = 3000;
static const int ready_ms = 1000;

struct shared {
    std::atomic<int> ready;
    pthread_mutex_t m;
};

static void die(const char *what) {
    fprintf(stderr, "%s: %s\n", what, strerror(errno));
    exit(1);
}

static long gettid_now() { return syscall(SYS_gettid); }

static double now_ms() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static timespec realtime_after(int ms) {
    timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += ms / 1000;
    t.tv_nsec += (ms % 1000) * 1000000L;
    if (t.tv_nsec >= 1000000000L) {
        t.tv_sec++;
        t.tv_nsec -= 1000000000L;
    }
    return t;
}

static const char *err_name(int e) {
    switch (e) {
    case 0: return "0";
    case EOWNERDEAD: return "EOWNERDEAD";
    case ENOTRECOVERABLE: return "ENOTRECOVERABLE";
    case ETIMEDOUT: return "ETIMEDOUT";
    case EBUSY: return "EBUSY";
    case EWOULDBLOCK: return "EWOULDBLOCK";
    case EINTR: return "EINTR";
    default: return strerror(e);
    }
}

// Creator: O_EXCL wins, sizes, inits, then publishes ready.
// Others: open, size too (avoids SIGBUS if the creator is late), wait ready
// for at most ready_ms, since a creator that died before ready never sets it.
static shared *shm_attach() {
    int fd = shm_open(shm_name, O_RDWR | O_CREAT | O_EXCL, 0600);
    bool creator = fd >= 0;
    if (!creator) {
        if (errno != EEXIST) die("shm_open");
        fd = shm_open(shm_name, O_RDWR, 0);
        if (fd < 0) die("shm_open");
    }
    if (ftruncate(fd, sizeof(shared)) != 0) die("ftruncate");
    void *p = mmap(nullptr, sizeof(shared), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) die("mmap");
    close(fd);
    shared *s = static_cast<shared *>(p);
    if (creator) {
        pthread_mutexattr_t a;
        pthread_mutexattr_init(&a);
        pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED);
        pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST);
        pthread_mutex_init(&s->m, &a);
        pthread_mutexattr_destroy(&a);
        s->ready.store(1, std::memory_order_release);
    } else {
        double t0 = now_ms();
        while (s->ready.load(std::memory_order_acquire) != 1) {
            if (now_ms() - t0 >= ready_ms) {
                fprintf(stderr, "shm: ready still 0 after %.2f ms\n", now_ms() - t0);
                exit(1);
            }
            usleep(1000);
        }
    }
    return s;
}

static void shm_print(const char *tag, const shared *s) {
    unsigned lock = *reinterpret_cast<const volatile unsigned *>(&s->m.__data.__lock);
    int owner = *reinterpret_cast<const volatile int *>(&s->m.__data.__owner);
    printf("shm %s: __lock=0x%08x __owner=%d\n", tag, lock, owner);
}

static void on_alarm(int) {}

// flock() has no timeout: a one-shot timer sends SIGALRM, the handler is
// installed without SA_RESTART, so flock() returns EINTR (as flock -w does).
static int flock_timed(int fd, int ms) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_alarm;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGALRM, &sa, nullptr) != 0) die("sigaction");
    sigevent ev;
    memset(&ev, 0, sizeof ev);
    ev.sigev_notify = SIGEV_SIGNAL;
    ev.sigev_signo = SIGALRM;
    timer_t t;
    if (timer_create(CLOCK_MONOTONIC, &ev, &t) != 0) die("timer_create");
    itimerspec it;
    memset(&it, 0, sizeof it);
    it.it_value.tv_sec = ms / 1000;
    it.it_value.tv_nsec = (ms % 1000) * 1000000L;
    if (timer_settime(t, 0, &it, nullptr) != 0) die("timer_settime");
    int rc = flock(fd, LOCK_EX) == 0 ? 0 : errno;
    timer_delete(t);
    return rc;
}

struct named_lock {
    shared *s = nullptr;
    sem_t *sem = nullptr;
    int fd = -1;

    explicit named_lock(const std::string &kind) {
        if (kind == "shm") {
            s = shm_attach();
        } else if (kind == "sem") {
            sem = sem_open(sem_name, O_CREAT, 0600, 1);
            if (sem == SEM_FAILED) die("sem_open");
        } else {
            fd = open(lock_file, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
            if (fd < 0) die("open");
        }
    }

    int lock(int ms) {
        if (s) {
            timespec dl = realtime_after(ms);
            return pthread_mutex_timedlock(&s->m, &dl);
        }
        if (sem) {
            timespec dl = realtime_after(ms);
            return sem_timedwait(sem, &dl) == 0 ? 0 : errno;
        }
        return flock_timed(fd, ms);
    }

    int trylock() {
        if (s) return pthread_mutex_trylock(&s->m);
        if (sem) return sem_trywait(sem) == 0 ? 0 : errno;
        return flock(fd, LOCK_EX | LOCK_NB) == 0 ? 0 : errno;
    }

    void unlock() {
        if (s) pthread_mutex_unlock(&s->m);
        else if (sem) sem_post(sem);
        else flock(fd, LOCK_UN);
    }

    // Release whatever a lock attempt returned, repairing a dead owner first.
    void release(int rc) {
        if (rc == EOWNERDEAD) pthread_mutex_consistent(&s->m);
        if (rc == 0 || rc == EOWNERDEAD) unlock();
    }
};

static int cmd_hold(const std::string &kind, int sec) {
    named_lock l(kind);
    int rc = l.lock(wait_ms);
    if (rc == EOWNERDEAD) pthread_mutex_consistent(&l.s->m);
    else if (rc != 0) {
        printf("%s hold: lock failed rc=%s\n", kind.c_str(), err_name(rc));
        return 1;
    }
    double t = now_ms();
    printf("%s hold: pid=%d tid=%ld locked at=%.3f\n", kind.c_str(), (int)getpid(),
           gettid_now(), t);
    sleep(sec);
    l.unlock();
    t = now_ms();
    printf("%s hold: pid=%d unlocked at=%.3f\n", kind.c_str(), (int)getpid(), t);
    return 0;
}

static int cmd_wait(const std::string &kind) {
    named_lock l(kind);
    double t0 = now_ms();
    int rc = l.lock(wait_ms);
    double t1 = now_ms();
    printf("%s wait: tid=%ld rc=%s ms=%.2f t0=%.3f t1=%.3f\n", kind.c_str(), gettid_now(),
           err_name(rc), t1 - t0, t0, t1);
    if (rc == EOWNERDEAD) {
        shm_print("after EOWNERDEAD, before consistent", l.s);
        int c = pthread_mutex_consistent(&l.s->m);
        printf("pthread_mutex_consistent rc=%s\n", err_name(c));
        shm_print("after consistent", l.s);
        l.unlock();
        shm_print("after unlock", l.s);
    } else if (rc == 0) {
        l.unlock();
    }
    return 0;
}

static void shm_state() {
    int fd = shm_open(shm_name, O_RDONLY, 0);
    if (fd < 0) {
        printf("shm state: %s\n", errno == ENOENT ? "absent" : strerror(errno));
        return;
    }
    void *p = mmap(nullptr, sizeof(shared), PROT_READ, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) die("mmap");
    close(fd);
    shm_print("state", static_cast<shared *>(p));
}

// glibc 64-bit sem_t: uint64_t data (value low 32, nwaiters high 32), int private.
static void sem_state() {
    int fd = open(sem_file, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        printf("sem state: %s\n", errno == ENOENT ? "absent" : strerror(errno));
        return;
    }
    unsigned char b[32];
    if (read(fd, b, sizeof b) != (ssize_t)sizeof b) die("read");
    close(fd);
    uint64_t data;
    int priv;
    memcpy(&data, b, 8);
    memcpy(&priv, b + 8, 4);
    printf("sem state: value=%u nwaiters=%u private=%d\n",
           (unsigned)(data & 0xffffffffu), (unsigned)(data >> 32), priv);
}

// Lines of /proc/locks whose MAJ:MIN:INODE field is the lock file.
static void flock_state() {
    struct stat st;
    if (stat(lock_file, &st) != 0) {
        printf("flock state: absent\n");
        return;
    }
    char key[64];
    snprintf(key, sizeof key, " %02x:%02x:%lu ", major(st.st_dev), minor(st.st_dev),
             (unsigned long)st.st_ino);
    FILE *f = fopen("/proc/locks", "r");
    if (!f) die("fopen /proc/locks");
    std::string found;
    int n = 0;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        if (!strstr(line, key)) continue;
        line[strcspn(line, "\n")] = 0;
        found += " | ";
        found += line;
        n++;
    }
    fclose(f);
    printf("flock state: inode=%lu lines=%d%s\n", (unsigned long)st.st_ino, n, found.c_str());
}

static int cmd_unlink(const std::string &kind) {
    int r;
    if (kind == "shm") r = shm_unlink(shm_name);
    else if (kind == "sem") r = sem_unlink(sem_name);
    else r = unlink(lock_file);
    if (r != 0 && errno != ENOENT) die("unlink");
    return 0;
}

// Same steps as a creator killed between O_EXCL and ready = 1.
static int cmd_stuck() {
    int fd = shm_open(shm_name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0 || ftruncate(fd, sizeof(shared)) != 0) die("shm stuck");
    return 0;
}

static std::string result_name(int rc) { return rc == 0 ? "acquired" : err_name(rc); }

static void print_counts(const char *tag, const std::map<std::string, int> &m) {
    printf("%s:", tag);
    for (const auto &kv : m) printf(" %s=%d", kv.first.c_str(), kv.second);
    printf("\n");
}

static int cmd_killcheck(const std::string &kind, int n) {
    named_lock l(kind);
    std::map<std::string, int> right_after, after_wait;
    for (int i = 0; i < n; i++) {
        int p[2];
        if (pipe(p) != 0) die("pipe");
        pid_t c = fork();
        if (c < 0) die("fork");
        if (c == 0) {
            close(p[0]);
            named_lock cl(kind);
            int rc = cl.lock(wait_ms);
            if (rc == EOWNERDEAD) {
                pthread_mutex_consistent(&cl.s->m);
                rc = 0;
            }
            char b = rc == 0 ? 'L' : 'F';
            if (write(p[1], &b, 1) != 1) _exit(1);
            for (;;) pause();
        }
        close(p[1]);
        char b = 0;
        if (read(p[0], &b, 1) != 1 || b != 'L') {
            fprintf(stderr, "child %d did not lock\n", i);
            return 1;
        }
        close(p[0]);
        kill(c, SIGKILL);
        int r1 = l.trylock();
        right_after[result_name(r1)]++;
        l.release(r1);
        int st;
        if (waitpid(c, &st, 0) != c) die("waitpid");
        int r2 = l.trylock();
        after_wait[result_name(r2)]++;
        l.release(r2);
    }
    printf("killcheck %s n=%d\n", kind.c_str(), n);
    print_counts("right after kill", right_after);
    print_counts("after waitpid", after_wait);
    return 0;
}

static bool valid_kind(const std::string &k) { return k == "shm" || k == "sem" || k == "flock"; }

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc == 4 && std::string(argv[1]) == "killcheck" && valid_kind(argv[2]))
        return cmd_killcheck(argv[2], atoi(argv[3]));
    if (argc >= 3 && valid_kind(argv[1])) {
        std::string kind = argv[1], cmd = argv[2];
        if (cmd == "hold" && argc == 4) return cmd_hold(kind, atoi(argv[3]));
        if (cmd == "wait") return cmd_wait(kind);
        if (cmd == "unlink") return cmd_unlink(kind);
        if (cmd == "stuck" && kind == "shm") return cmd_stuck();
        if (cmd == "state") {
            if (kind == "shm") shm_state();
            else if (kind == "sem") sem_state();
            else flock_state();
            return 0;
        }
    }
    fprintf(stderr, "usage: holder shm|sem|flock hold <sec>|wait|state|unlink\n"
                    "       holder shm stuck\n"
                    "       holder killcheck shm|sem|flock <n>\n");
    return 2;
}
```

</details>

<details>
<summary>Output</summary>

```bash
cut -d' ' -f1-3 /proc/loadavg
# -> 2.28 2.47 2.44
cat /sys/class/power_supply/AC/online
# -> 1
cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
# -> powersave
cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference
# -> balance_performance
cat /sys/devices/system/cpu/intel_pstate/no_turbo
# -> 0
g++ -std=c++17 -O2 -Wall -Wextra -pthread holder.cpp -o holder
gap_late() { LC_ALL=C awk '{for (i = 1; i <= NF; i++) if (split($i, kv, "=") == 2) f[kv[1]] = kv[2]} $(NF-1) == "locked" {lk[++a] = f["at"]} $(NF-1) == "unlocked" {ul[++b] = f["at"]} $2 == "wait:" {t0[++c] = f["t0"]; t1[c] = f["t1"]; ms[c] = f["ms"]} function show(name, v, n,   i, j, x, s) {for (i = 1; i <= n; i++) s[i] = v[i] + 0; for (i = 2; i <= n; i++) {x = s[i]; for (j = i - 1; j >= 1 && s[j] > x; j--) s[j + 1] = s[j]; s[j + 1] = x} printf "%s n=%d median=%.2f min=%.2f max=%.2f\n", name, n, (s[int((n + 1) / 2)] + s[int(n / 2) + 1]) / 2, s[1], s[n]} END {for (i = 1; i <= c; i++) {g[i] = t0[i] - lk[i]; l[i] = t1[i] - ul[i]; printf "run %d hold=%.2f gap=%.2f late=%.2f wait=%.2f\n", i, ul[i] - lk[i], g[i], l[i], ms[i]} show("gap", g, c); show("late", l, c); show("wait", ms, c)}' "$@"; }
./holder shm unlink; for i in 1 2 3 4 5; do ./holder shm hold 2 & sleep 0.5; ./holder shm wait; wait; done | tee r1_shm.txt
# -> shm hold: pid=1080154 tid=1080154 locked at=44637123.644
# -> shm hold: pid=1080154 unlocked at=44639124.073
# -> shm wait: tid=1080166 rc=0 ms=1498.03 t0=44637626.166 t1=44639124.197
# -> shm hold: pid=1080188 tid=1080188 locked at=44639127.569
# -> shm hold: pid=1080188 unlocked at=44641127.702
# -> shm wait: tid=1080228 rc=0 ms=1497.94 t0=44639629.860 t1=44641127.798
# -> shm hold: pid=1080261 tid=1080261 locked at=44641131.240
# -> shm hold: pid=1080261 unlocked at=44643131.577
# -> shm wait: tid=1080292 rc=0 ms=1497.22 t0=44641634.476 t1=44643131.691
# -> shm hold: pid=1080331 tid=1080331 locked at=44643135.511
# -> shm hold: pid=1080331 unlocked at=44645135.630
# -> shm wait: tid=1080388 rc=0 ms=1498.29 t0=44643637.426 t1=44645135.716
# -> shm hold: pid=1080391 tid=1080391 locked at=44645139.441
# -> shm hold: pid=1080391 unlocked at=44647139.562
# -> shm wait: tid=1080424 rc=0 ms=1498.62 t0=44645641.039 t1=44647139.654
gap_late r1_shm.txt
# -> run 1 hold=2000.43 gap=502.52 late=0.12 wait=1498.03
# -> run 2 hold=2000.13 gap=502.29 late=0.10 wait=1497.94
# -> run 3 hold=2000.34 gap=503.24 late=0.11 wait=1497.22
# -> run 4 hold=2000.12 gap=501.91 late=0.09 wait=1498.29
# -> run 5 hold=2000.12 gap=501.60 late=0.09 wait=1498.62
# -> gap n=5 median=502.29 min=501.60 max=503.24
# -> late n=5 median=0.10 min=0.09 max=0.12
# -> wait n=5 median=1498.03 min=1497.22 max=1498.62
./holder sem unlink; for i in 1 2 3 4 5; do ./holder sem hold 2 & sleep 0.5; ./holder sem wait; wait; done | tee r1_sem.txt
# -> sem hold: pid=1080462 tid=1080462 locked at=44647148.528
# -> sem hold: pid=1080462 unlocked at=44649148.632
# -> sem wait: tid=1080492 rc=0 ms=1496.10 t0=44647652.546 t1=44649148.644
# -> sem hold: pid=1080497 tid=1080497 locked at=44649151.379
# -> sem hold: pid=1080497 unlocked at=44651151.747
# -> sem wait: tid=1080527 rc=0 ms=1498.47 t0=44649653.383 t1=44651151.855
# -> sem hold: pid=1080560 tid=1080560 locked at=44651156.458
# -> sem hold: pid=1080560 unlocked at=44653156.593
# -> sem wait: tid=1080589 rc=0 ms=1498.10 t0=44651658.624 t1=44653156.721
# -> sem hold: pid=1080612 tid=1080612 locked at=44653160.162
# -> sem hold: pid=1080612 unlocked at=44655160.529
# -> sem wait: tid=1080642 rc=0 ms=1498.32 t0=44653662.316 t1=44655160.637
# -> sem hold: pid=1080652 tid=1080652 locked at=44655165.541
# -> sem hold: pid=1080652 unlocked at=44657165.890
# -> sem wait: tid=1080683 rc=0 ms=1497.73 t0=44655668.259 t1=44657165.985
gap_late r1_sem.txt
# -> run 1 hold=2000.10 gap=504.02 late=0.01 wait=1496.10
# -> run 2 hold=2000.37 gap=502.00 late=0.11 wait=1498.47
# -> run 3 hold=2000.14 gap=502.17 late=0.13 wait=1498.10
# -> run 4 hold=2000.37 gap=502.15 late=0.11 wait=1498.32
# -> run 5 hold=2000.35 gap=502.72 late=0.09 wait=1497.73
# -> gap n=5 median=502.17 min=502.00 max=504.02
# -> late n=5 median=0.11 min=0.01 max=0.13
# -> wait n=5 median=1498.10 min=1496.10 max=1498.47
./holder flock unlink; for i in 1 2 3 4 5; do ./holder flock hold 2 & sleep 0.5; ./holder flock wait; wait; done | tee r1_flock.txt
# -> flock hold: pid=1080716 tid=1080716 locked at=44657175.258
# -> flock hold: pid=1080716 unlocked at=44659175.395
# -> flock wait: tid=1080748 rc=0 ms=1498.17 t0=44657677.330 t1=44659175.498
# -> flock hold: pid=1080751 tid=1080751 locked at=44659178.551
# -> flock hold: pid=1080751 unlocked at=44661178.716
# -> flock wait: tid=1080782 rc=0 ms=1496.41 t0=44659682.417 t1=44661178.831
# -> flock hold: pid=1080790 tid=1080790 locked at=44661182.750
# -> flock hold: pid=1080790 unlocked at=44663183.109
# -> flock wait: tid=1080819 rc=0 ms=1497.61 t0=44661685.582 t1=44663183.194
# -> flock hold: pid=1080842 tid=1080842 locked at=44663187.354
# -> flock hold: pid=1080842 unlocked at=44665187.673
# -> flock wait: tid=1080873 rc=0 ms=1497.97 t0=44663689.928 t1=44665187.899
# -> flock hold: pid=1080900 tid=1080900 locked at=44665191.206
# -> flock hold: pid=1080900 unlocked at=44667191.315
# -> flock wait: tid=1080929 rc=0 ms=1498.51 t0=44665692.920 t1=44667191.430
gap_late r1_flock.txt
# -> run 1 hold=2000.14 gap=502.07 late=0.10 wait=1498.17
# -> run 2 hold=2000.16 gap=503.87 late=0.12 wait=1496.41
# -> run 3 hold=2000.36 gap=502.83 late=0.09 wait=1497.61
# -> run 4 hold=2000.32 gap=502.57 late=0.23 wait=1497.97
# -> run 5 hold=2000.11 gap=501.71 late=0.12 wait=1498.51
# -> gap n=5 median=502.57 min=501.71 max=503.87
# -> late n=5 median=0.12 min=0.09 max=0.23
# -> wait n=5 median=1497.97 min=1496.41 max=1498.51
./holder shm unlink; ./holder shm stuck; stat -c "%n %s" /dev/shm/nmlab_hd_shm; ./holder shm wait; echo "wait exit=$?"; ./holder shm unlink; ./holder shm state
# -> /dev/shm/nmlab_hd_shm 48
# -> shm: ready still 0 after 1000.88 ms
# -> wait exit=1
# -> shm state: absent
for i in 1 2 3 4 5; do ./holder shm unlink; ./holder shm hold 30 & p=$!; sleep 0.5; ./holder shm state; kill -9 $p; wait $p 2>/dev/null; echo "holder exit=$?"; ./holder shm state; ./holder shm wait; done | tee r2_shm.txt
# -> shm hold: pid=1080996 tid=1080996 locked at=44668209.940
# -> shm state: __lock=0x00107ea4 __owner=1080996
# -> holder exit=137
# -> shm state: __lock=0x40000000 __owner=1080996
# -> shm wait: tid=1081000 rc=EOWNERDEAD ms=0.00 t0=44668719.555 t1=44668719.559
# -> shm after EOWNERDEAD, before consistent: __lock=0x00107ea8 __owner=2147483647
# -> pthread_mutex_consistent rc=0
# -> shm after consistent: __lock=0x00107ea8 __owner=1081000
# -> shm after unlock: __lock=0x00000000 __owner=0
# -> shm hold: pid=1081002 tid=1081002 locked at=44668724.028
# -> shm state: __lock=0x00107eaa __owner=1081002
# -> holder exit=137
# -> shm state: __lock=0x40000000 __owner=1081002
# -> shm wait: tid=1081008 rc=EOWNERDEAD ms=0.00 t0=44669229.527 t1=44669229.528
# -> shm after EOWNERDEAD, before consistent: __lock=0x00107eb0 __owner=2147483647
# -> pthread_mutex_consistent rc=0
# -> shm after consistent: __lock=0x00107eb0 __owner=1081008
# -> shm after unlock: __lock=0x00000000 __owner=0
# -> shm hold: pid=1081010 tid=1081010 locked at=44669232.974
# -> shm state: __lock=0x00107eb2 __owner=1081010
# -> holder exit=137
# -> shm state: __lock=0x40000000 __owner=1081010
# -> shm wait: tid=1081066 rc=EOWNERDEAD ms=0.00 t0=44669738.854 t1=44669738.858
# -> shm after EOWNERDEAD, before consistent: __lock=0x00107eea __owner=2147483647
# -> pthread_mutex_consistent rc=0
# -> shm after consistent: __lock=0x00107eea __owner=1081066
# -> shm after unlock: __lock=0x00000000 __owner=0
# -> shm hold: pid=1081068 tid=1081068 locked at=44669742.458
# -> shm state: __lock=0x00107eec __owner=1081068
# -> holder exit=137
# -> shm state: __lock=0x40000000 __owner=1081068
# -> shm wait: tid=1081080 rc=EOWNERDEAD ms=0.00 t0=44670251.849 t1=44670251.850
# -> shm after EOWNERDEAD, before consistent: __lock=0x00107ef8 __owner=2147483647
# -> pthread_mutex_consistent rc=0
# -> shm after consistent: __lock=0x00107ef8 __owner=1081080
# -> shm after unlock: __lock=0x00000000 __owner=0
# -> shm hold: pid=1081082 tid=1081082 locked at=44670256.103
# -> shm state: __lock=0x00107efa __owner=1081082
# -> holder exit=137
# -> shm state: __lock=0x40000000 __owner=1081082
# -> shm wait: tid=1081088 rc=EOWNERDEAD ms=0.00 t0=44670762.979 t1=44670762.980
# -> shm after EOWNERDEAD, before consistent: __lock=0x00107f00 __owner=2147483647
# -> pthread_mutex_consistent rc=0
# -> shm after consistent: __lock=0x00107f00 __owner=1081088
# -> shm after unlock: __lock=0x00000000 __owner=0
grep -o 'ms=[0-9.]*' r2_shm.txt | cut -d= -f2 | sort -n | awk '{v[NR]=$1} END {print "median", v[3], "min", v[1], "max", v[NR]}'
# -> median 0.00 min 0.00 max 0.00
for i in 1 2 3 4 5; do ./holder sem unlink; ./holder sem hold 30 & p=$!; sleep 0.5; ./holder sem state; kill -9 $p; wait $p 2>/dev/null; echo "holder exit=$?"; ./holder sem state; ./holder sem wait & w=$!; sleep 0.5; ./holder sem state; wait $w; done | tee r2_sem.txt
# -> sem hold: pid=1081096 tid=1081096 locked at=44670771.476
# -> sem state: value=0 nwaiters=0 private=128
# -> holder exit=137
# -> sem state: value=0 nwaiters=0 private=128
# -> sem state: value=0 nwaiters=1 private=128
# -> sem wait: tid=1081107 rc=ETIMEDOUT ms=3000.32 t0=44671279.591 t1=44674279.913
# -> sem hold: pid=1081195 tid=1081195 locked at=44674285.411
# -> sem state: value=0 nwaiters=0 private=128
# -> holder exit=137
# -> sem state: value=0 nwaiters=0 private=128
# -> sem state: value=0 nwaiters=1 private=128
# -> sem wait: tid=1081201 rc=ETIMEDOUT ms=3000.23 t0=44674794.165 t1=44677794.393
# -> sem hold: pid=1081274 tid=1081274 locked at=44677799.923
# -> sem state: value=0 nwaiters=0 private=128
# -> holder exit=137
# -> sem state: value=0 nwaiters=0 private=128
# -> sem state: value=0 nwaiters=1 private=128
# -> sem wait: tid=1081306 rc=ETIMEDOUT ms=3000.29 t0=44678308.325 t1=44681308.618
# -> sem hold: pid=1081363 tid=1081363 locked at=44681313.861
# -> sem state: value=0 nwaiters=0 private=128
# -> holder exit=137
# -> sem state: value=0 nwaiters=0 private=128
# -> sem state: value=0 nwaiters=1 private=128
# -> sem wait: tid=1081367 rc=ETIMEDOUT ms=3000.22 t0=44681823.856 t1=44684824.076
# -> sem hold: pid=1081448 tid=1081448 locked at=44684830.179
# -> sem state: value=0 nwaiters=0 private=128
# -> holder exit=137
# -> sem state: value=0 nwaiters=0 private=128
# -> sem state: value=0 nwaiters=1 private=128
# -> sem wait: tid=1081452 rc=ETIMEDOUT ms=3000.12 t0=44685339.923 t1=44688340.039
grep -o 'ms=[0-9.]*' r2_sem.txt | cut -d= -f2 | sort -n | awk '{v[NR]=$1} END {print "median", v[3], "min", v[1], "max", v[NR]}'
# -> median 3000.23 min 3000.12 max 3000.32
for i in 1 2 3 4 5; do ./holder flock unlink; ./holder flock hold 30 & p=$!; sleep 0.5; ./holder flock state; kill -9 $p; wait $p 2>/dev/null; echo "holder exit=$?"; ./holder flock state; ./holder flock wait; done | tee r2_flock.txt
# -> flock hold: pid=1081544 tid=1081544 locked at=44688348.576
# -> flock state: inode=1643988 lines=1 | 50: FLOCK  ADVISORY  WRITE 1081544 00:1c:1643988 0 EOF
# -> holder exit=137
# -> flock state: inode=1643988 lines=0
# -> flock wait: tid=1081549 rc=0 ms=0.01 t0=44688866.407 t1=44688866.419
# -> flock hold: pid=1081551 tid=1081551 locked at=44688870.846
# -> flock state: inode=1643764 lines=1 | 83: FLOCK  ADVISORY  WRITE 1081551 00:1c:1643764 0 EOF
# -> holder exit=137
# -> flock state: inode=1643764 lines=0
# -> flock wait: tid=1081573 rc=0 ms=0.02 t0=44689392.638 t1=44689392.654
# -> flock hold: pid=1081575 tid=1081575 locked at=44689396.581
# -> flock state: inode=1644130 lines=1 | 57: FLOCK  ADVISORY  WRITE 1081575 00:1c:1644130 0 EOF
# -> holder exit=137
# -> flock state: inode=1644130 lines=0
# -> flock wait: tid=1081580 rc=0 ms=0.01 t0=44689911.053 t1=44689911.063
# -> flock hold: pid=1081582 tid=1081582 locked at=44689915.843
# -> flock state: inode=1643768 lines=1 | 83: FLOCK  ADVISORY  WRITE 1081582 00:1c:1643768 0 EOF
# -> holder exit=137
# -> flock state: inode=1643768 lines=0
# -> flock wait: tid=1081616 rc=0 ms=0.01 t0=44690432.894 t1=44690432.905
# -> flock hold: pid=1081618 tid=1081618 locked at=44690437.146
# -> flock state: inode=1642462 lines=1 | 1: FLOCK  ADVISORY  WRITE 1081618 00:1c:1642462 0 EOF
# -> holder exit=137
# -> flock state: inode=1642462 lines=0
# -> flock wait: tid=1081622 rc=0 ms=0.01 t0=44690954.568 t1=44690954.580
grep -o 'ms=[0-9.]*' r2_flock.txt | cut -d= -f2 | sort -n | awk '{v[NR]=$1} END {print "median", v[3], "min", v[1], "max", v[NR]}'
# -> median 0.01 min 0.01 max 0.02
./holder flock hold 30 & p=$!; sleep 0.5; ./holder flock wait & w=$!; sleep 0.5; ino=$(stat -c %i nmlab_hd.lock); echo "inode=$ino"; grep ":$ino " /proc/locks; kill -9 $p; wait $p 2>/dev/null; wait $w; grep -c ":$ino " /proc/locks
# -> flock hold: pid=1081627 tid=1081627 locked at=44690959.842
# -> inode=1642462
# -> 37: FLOCK  ADVISORY  WRITE 1081627 00:1c:1642462 0 EOF
# -> 37: -> FLOCK  ADVISORY  WRITE 1081637 00:1c:1642462 0 EOF
# -> flock wait: tid=1081637 rc=0 ms=521.41 t0=44691463.193 t1=44691984.606
# -> 0
pgrep -c -x holder
# -> 0
stat -c '%n %s %a' /dev/shm/nmlab_hd_shm /dev/shm/sem.nmlab_hd_sem nmlab_hd.lock
# -> /dev/shm/nmlab_hd_shm 48 600
# -> /dev/shm/sem.nmlab_hd_sem 32 600
# -> nmlab_hd.lock 0 600
./holder sem unlink; ./holder sem hold 30 & p=$!; sleep 0.5; kill -9 $p; wait $p 2>/dev/null; echo "holder exit=$?"; ./holder sem state
# -> sem hold: pid=1081647 tid=1081647 locked at=44692014.760
# -> holder exit=137
# -> sem state: value=0 nwaiters=0 private=128
pgrep -c -x holder
# -> 0
./holder sem wait
# -> sem wait: tid=1081704 rc=ETIMEDOUT ms=3000.11 t0=44692540.040 t1=44695540.148
./holder sem unlink; ./holder sem state; ./holder sem wait; ./holder sem state
# -> sem state: absent
# -> sem wait: tid=1081738 rc=0 ms=0.00 t0=44695548.464 t1=44695548.467
# -> sem state: value=1 nwaiters=0 private=128
./holder shm state; ./holder shm wait; ./holder shm state
# -> shm state: __lock=0x00000000 __owner=0
# -> shm wait: tid=1081741 rc=0 ms=0.00 t0=44695554.719 t1=44695554.723
# -> shm state: __lock=0x00000000 __owner=0
./holder killcheck flock 200
# -> killcheck flock n=200
# -> right after kill: EWOULDBLOCK=200
# -> after waitpid: acquired=200
./holder killcheck shm 200
# -> killcheck shm n=200
# -> right after kill: EBUSY=200
# -> after waitpid: EOWNERDEAD=200
./holder shm unlink; ./holder sem unlink; ./holder flock unlink; ls /dev/shm | grep -c nmlab_hd; ls -n | grep -c nmlab_hd; pgrep -c -x holder
# -> 0
# -> 0
# -> 0
```

</details>

**Phần 1.** Cả ba cách đều loại trừ được. Process thứ hai đến sau 0.5 s, nên chờ khoảng $2000 - 500 = 1500$ ms. Median 5 lần là 1498 ms ở cả ba cách, min-max 1496-1499 ms. Thời điểm trên `CLOCK_MONOTONIC` giải thích phần thiếu 2 ms. Process chờ bắt đầu đo sau lúc chủ lock 502-503 ms (median từng cách, min-max 501.6-504.0 ms), không phải đúng 500 ms. Phần dư gồm thời gian khởi động của process chờ và độ trễ của `sleep 0.5`, và lab không tách hai phần này. Process chờ lấy được khóa khoảng 0.1 ms sau lúc chủ unlock. Lệnh `gap_late` tính lại từng lần: thời gian chờ bằng thời gian giữ trừ gap cộng late, ví dụ lần 1 của shm là $2000.43 - 502.52 + 0.12 = 1498.03$ ms.

**Biến `ready` không bao giờ được đặt.** `shm stuck` tạo object 48 byte bằng `O_EXCL` rồi thoát trước khi init, như process tạo chết ở mục 4.2. `shm wait` chờ `ready` tối đa 1000 ms, in `ready still 0 after 1000.88 ms` rồi thoát với mã 1, thay vì quay mãi.

**Phần 2, robust mutex trong shm.** Các giá trị đọc thẳng từ object:

- Chủ còn giữ: `__lock=0x00107ea4`, tức 1080996, đúng TID của chủ. Robust mutex lưu TID của chủ trong futex word (mục 5.1 của [robust.md](../robust/robust.md)).
- Chủ bị kill: `__lock=0x40000000`. Khi thread chết, kernel đi robust list của nó và ghi `(uval & FUTEX_WAITERS) | FUTEX_OWNER_DIED` vào futex word ([`core.c`, dòng 731-742](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/core.c#L731-L742)). `0x40000000` là `FUTEX_OWNER_DIED`, và không có `FUTEX_WAITERS` (`0x80000000`) vì chưa ai chờ ([`futex.h`, dòng 150-165](https://elixir.bootlin.com/linux/v6.8/source/include/uapi/linux/futex.h#L150-L165)). `__owner` vẫn là TID cũ, vì kernel chỉ sửa futex word.
- Process chờ nhận `EOWNERDEAD` sau 0.00 ms ở cả 5 lần. Nó lấy mutex với TID của mình (`0x00107ea8` = 1081000) và đặt `__owner` thành 2147483647, tức `INT_MAX`, giá trị `PTHREAD_MUTEX_INCONSISTENT` ([`pthread_mutex_timedlock.c`, dòng 153-171](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L153-L171), [`pthreadP.h`, dòng 61-64](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L61-L64)).
- `pthread_mutex_consistent()` đặt `__owner` bằng TID của người gọi ([`pthread_mutex_consistent.c`, dòng 22-36](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_consistent.c#L22-L36)), rồi unlock đưa cả hai về 0.

Theo POSIX, thread nhận `EOWNERDEAD` đang giữ mutex, còn trạng thái mà mutex bảo vệ bị đánh dấu là không nhất quán. Ứng dụng phải tự sửa trạng thái đó rồi mới gọi `pthread_mutex_consistent()` ([POSIX `pthread_mutex_lock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_lock.html#tag_16_439_03)). Chi tiết của robust list và bước dọn trong kernel ở mục 5.2 tới 5.4 của [robust.md](../robust/robust.md).

**Phần 2, semaphore có tên.** Lúc chủ giữ, value là 0. Sau khi chủ bị kill, value vẫn là 0, vì `sem_t` không có trường nào ghi chủ (mục 4.1). Trong lúc process chờ bị chặn, nwaiters là 1. Process chờ hết hạn sau 3000.12-3000.32 ms (median 3000.23 ms) với `ETIMEDOUT`. Hạn của `sem_timedwait()` là thời điểm tuyệt đối theo `CLOCK_REALTIME` ([POSIX `sem_timedwait()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/sem_timedwait.html#tag_16_508_03)), nên số đo bằng 3000 ms cộng thời gian đánh thức.

**Phần 2, `flock()`.** Lúc chủ giữ, `/proc/locks` có một dòng cho inode của file. Sau khi chủ bị kill thì không còn dòng nào, và process chờ lấy được khóa sau 0.01-0.02 ms mà không được báo gì. Lần chạy riêng ở cuối phần 2 cho thấy dòng `37: -> FLOCK ... 1081637`: process chờ bị chặn sau khóa số 37 ([`locks.c`, dòng 2801-2805](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L2801-L2805)). Process đó lấy được khóa sau 521.41 ms, vì nó đã chờ khoảng 0.5 s trước khi chủ bị kill. `holder exit=137` là $128 + 9$, mã bash dùng cho process chết vì `SIGKILL` ([bash(1)](https://manpages.ubuntu.com/manpages/jammy/en/man1/bash.1.html#exit-status)).

**Phần 3.** Khi không còn process nào, cả ba tên vẫn còn: object shm 48 byte (biến `ready` 4 byte, 4 byte đệm và mutex 40 byte), semaphore 32 byte và file khóa 0 byte, cùng mode 600. Một process hoàn toàn mới chờ semaphore kẹt vẫn hết hạn sau 3000.11 ms. Chỉ khi `sem_unlink()` rồi tạo lại thì process mới lấy được ngay. Gỡ semaphore kẹt bằng cách xóa tên lại đưa tới rủi ro ở mục 4.3.

**Phần 4.** Trong 200 lần, ngay sau `kill(SIGKILL)` khóa vẫn bị giữ: `flock` trả `EWOULDBLOCK`, robust mutex trả `EBUSY`. Sau `waitpid()`, 200 lần đều lấy được: `flock` thành công, robust mutex trả `EOWNERDEAD`. Kết quả "ngay sau kill" là số đo trên máy đo, không phải điều kernel bảo đảm: lab chỉ cho thấy `kill()` trả về trước khi process đích kịp dọn. Kết quả sau `waitpid()` thì được bảo đảm. Process đích dọn robust list và khóa file trong `do_exit()` trước khi báo cho cha, và `waitpid()` chỉ trả về sau khi cha được báo. Thứ tự trong `do_exit()`:

1. `exit_mm()` xử lý robust list: `exit_mm_release()` gọi `futex_exit_release()`, rồi tới `exit_robust_list()` ([`exit.c`, dòng 538-542](https://elixir.bootlin.com/linux/v6.8/source/kernel/exit.c#L538-L542), [`fork.c`, dòng 1648-1652](https://elixir.bootlin.com/linux/v6.8/source/kernel/fork.c#L1648-L1652), [`core.c`, dòng 1040-1046](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/core.c#L1040-L1046)).
2. `exit_files()` đóng fd. `fput()` của tham chiếu cuối được hoãn thành task_work, chạy trong `exit_task_work()`, và `__fput()` gọi `locks_remove_file()` ([`exit.c`, dòng 858-872](https://elixir.bootlin.com/linux/v6.8/source/kernel/exit.c#L858-L872), [`file_table.c`, dòng 425-447](https://elixir.bootlin.com/linux/v6.8/source/fs/file_table.c#L425-L447) và [dòng 350-368](https://elixir.bootlin.com/linux/v6.8/source/fs/file_table.c#L350-L368)).
3. Sau cùng mới tới `exit_notify()`, nơi process thành zombie và cha được báo ([`exit.c`, dòng 890-891](https://elixir.bootlin.com/linux/v6.8/source/kernel/exit.c#L890-L891), [dòng 741-753](https://elixir.bootlin.com/linux/v6.8/source/kernel/exit.c#L741-L753)).

<div align="center">

| Cách | Trạng thái sau khi chủ bị kill | Người chờ nhận | Biết chủ đã chết |
|:---|:---|:---|:---:|
| Robust mutex trong shm | `__lock` = `0x40000000` | `EOWNERDEAD` sau 0.00 ms | Có |
| Semaphore có tên | value = 0, mãi mãi | `ETIMEDOUT` sau 3000 ms, cả ở process chạy sau | Không |
| `flock()` | Không còn khóa | Lấy được sau 0.01 ms | Không |

</div>

### 4.5. Khóa file và fd thừa hưởng

Khóa của `flock()` gắn với open file description, không gắn với process ([flock(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/flock.2.html#description)). Trong kernel, cả trường `fl_file` lẫn `fl_owner` của khóa đều trỏ tới `struct file` của lần `open()`, còn trường `fl_pid` ghi PID của process đã gọi `flock()` ([`locks.c`, dòng 428-438](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L428-L438)). Quy tắc quyết định nằm trong `fs/locks.c`, và chỉ xét `struct file` cùng loại khóa, không xét `fl_pid`:

- Hai khóa cùng `struct file` không bao giờ xung đột ([dòng 888-898](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L888-L898)). Gọi lại `flock()` trên cùng `struct file` chỉ đổi loại khóa ([dòng 1048-1056](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L1048-L1056)).
- Khóa của `struct file` khác thì xung đột khi một trong hai là khóa riêng. Có `LOCK_NB` thì lời gọi trả `EAGAIN`, trên Linux cũng chính là `EWOULDBLOCK` ([`errno.h`, dòng 22](https://elixir.bootlin.com/linux/v6.8/source/include/uapi/asm-generic/errno.h#L22), [dòng 1064-1074](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L1064-L1074), [dòng 2105-2107](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L2105-L2107)).
- Khóa bị gỡ khi `struct file` đóng lần cuối ([dòng 2619-2634](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L2619-L2634), [dòng 2578-2592](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L2578-L2592)).

Ba hệ quả. Một process mở cùng file hai lần thì tự chặn chính nó ([flock(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/flock.2.html#description)). Process con nhận fd qua `fork()` trỏ cùng open file description ([fork(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/fork.2.html#description)), và fd vẫn mở qua `execve()` trừ khi fd được đánh dấu close-on-exec ([execve(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/execve.2.html#Effect_on_process_attributes)). Vì vậy khóa vẫn bị giữ sau khi process lấy khóa đã thoát, chừng nào process con còn mở fd đó. Lệnh `flock(1)` cũng vậy: lệnh nó chạy thừa hưởng fd khóa, trừ khi có `-o` ([flock(1)](https://manpages.ubuntu.com/manpages/jammy/en/man1/flock.1.html#options)). Các loại khóa file khác, như khóa `fcntl()` và OFD lock, thuộc note về khóa file, sẽ viết ở `filesystem/file_lock/`.

Chương trình dưới đây kiểm cả ba hệ quả. Lệnh `self` mở file khóa ba lần trong một process. Lệnh `spawn` lấy khóa, `fork()` + `exec` lệnh `sleep 3` mà không chờ, rồi thoát. Script `inherit_check.sh` chạy từng trường hợp 5 lần và kiểm khóa ngay sau đó bằng `flock -n`. Kết quả phụ thuộc vào lúc `flock -n` chạy so với lúc `sleep 3` còn chạy, nên Output in điều kiện đo ở đầu:

<details>
<summary>Code</summary>

```cpp
// fd_inherit: a flock() lock belongs to the open file description, not to the
// process or the fd number.
//   self       one process: dup() shares the lock, a second open() conflicts
//   spawn <c>  open + flock(LOCK_EX), fork + exec "sleep 3" without waiting
//              for it, then exit; c=1 opens the lock file with O_CLOEXEC
// Build: g++ -std=c++17 -O2 -Wall -Wextra fd_inherit.cpp -o fd_inherit
// Run:   ./fd_inherit self ; ./fd_inherit spawn 0 ; ./fd_inherit spawn 1
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

static const char *lock_path = "nmlab_fi.lock";
static std::string ino_tag;  // ":<inode> " as printed in /proc/locks

static void set_ino_tag(int fd) {
    struct stat st;
    fstat(fd, &st);
    ino_tag = ":" + std::to_string(st.st_ino) + " ";
    printf("pid %d inode %lu\n", (int)getpid(), (unsigned long)st.st_ino);
}

static std::string tabs_to_spaces(std::string s) {
    for (char &c : s)
        if (c == '\t') c = ' ';
    return s;
}

static void show_proc_locks() {
    std::ifstream in("/proc/locks");
    std::string line;
    bool any = false;
    while (std::getline(in, line)) {
        if (line.find(ino_tag) == std::string::npos) continue;
        printf("  /proc/locks: %s\n", line.c_str());
        any = true;
    }
    if (!any) printf("  /proc/locks: (none)\n");
}

static void show_fdinfo(const std::vector<int> &fds) {
    for (int fd : fds) {
        std::ifstream in("/proc/self/fdinfo/" + std::to_string(fd));
        std::string line;
        bool any = false;
        while (std::getline(in, line)) {
            if (line.rfind("lock:", 0) != 0) continue;
            printf("  fdinfo/%d: %s\n", fd, tabs_to_spaces(line).c_str());
            any = true;
        }
        if (!any) printf("  fdinfo/%d: (no lock: line)\n", fd);
    }
}

static const char *try_lock(int fd, int how) {
    if (flock(fd, how) == 0) return "0";
    return errno == EWOULDBLOCK ? "EWOULDBLOCK" : strerror(errno);
}

static int open_lock(int extra) {
    int fd = open(lock_path, O_RDWR | O_CREAT | extra, 0644);
    if (fd < 0) {
        perror("open");
        exit(1);
    }
    return fd;
}

static void run_self() {
    int fd1 = open_lock(0);
    set_ino_tag(fd1);
    printf("fd1=%d flock(fd1, LOCK_EX) -> %s\n", fd1, try_lock(fd1, LOCK_EX));
    show_proc_locks();
    show_fdinfo({fd1});

    int fd2 = dup(fd1);
    printf("fd2=dup(fd1)=%d flock(fd2, LOCK_EX|LOCK_NB) -> %s\n", fd2,
           try_lock(fd2, LOCK_EX | LOCK_NB));
    show_proc_locks();
    show_fdinfo({fd1, fd2});

    int fd3 = open_lock(0);
    printf("fd3=open()=%d flock(fd3, LOCK_EX|LOCK_NB) -> %s\n", fd3,
           try_lock(fd3, LOCK_EX | LOCK_NB));
    show_proc_locks();
    show_fdinfo({fd1, fd2, fd3});

    close(fd1);
    printf("close(fd1); flock(fd3, LOCK_EX|LOCK_NB) -> %s\n",
           try_lock(fd3, LOCK_EX | LOCK_NB));
    show_proc_locks();
    show_fdinfo({fd2, fd3});

    close(fd2);
    printf("close(fd2); flock(fd3, LOCK_EX|LOCK_NB) -> %s\n",
           try_lock(fd3, LOCK_EX | LOCK_NB));
    show_proc_locks();
    show_fdinfo({fd3});

    close(fd3);
    printf("close(fd3)\n");
    show_proc_locks();
}

static void run_spawn(int cloexec) {
    // The pipe's write end is O_CLOEXEC: read() sees EOF once the child has
    // exec'ed, so the parent exits only after exec (it never waits for sleep).
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) {
        perror("pipe2");
        exit(1);
    }
    int fd = open_lock(cloexec ? O_CLOEXEC : 0);
    set_ino_tag(fd);
    printf("fd=%d cloexec=%d flock(fd, LOCK_EX) -> %s\n", fd, cloexec,
           try_lock(fd, LOCK_EX));
    show_proc_locks();
    fflush(stdout);

    pid_t child = fork();
    if (child == 0) {
        char *const args[] = {(char *)"sleep", (char *)"3", nullptr};
        execv("/bin/sleep", args);
        _exit(127);
    }
    close(pfd[1]);
    char c;
    while (read(pfd[0], &c, 1) > 0) {
    }
    printf("child %d exec'ed sleep, lock fd %d, parent %d exits\n", (int)child,
           fd, (int)getpid());
}

int main(int argc, char **argv) {
    std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "self") {
        run_self();
    } else if (mode == "spawn" && argc > 2) {
        run_spawn(atoi(argv[2]));
    } else {
        fprintf(stderr, "usage: %s self | spawn <0|1>\n", argv[0]);
        return 2;
    }
    return 0;
}
```

</details>

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# inherit_check.sh: does a flock() lock on nmlab_fi.lock outlive the process that took it?
# Each call runs one case 5 times: run 1 prints details and waits for sleep to
# end, runs 2-5 only count and kill the sleep the case started.
# Usage: bash inherit_check.sh spawn0 | spawn1 | flock_no_o | flock_o
set -u
lock_file=nmlab_fi.lock
out_file=nmlab_fi_out.txt
mode=$1
touch "$lock_file"
ino=$(stat -c %i "$lock_file")
sleep_pids=""

# Start the case; sets sleep_pid to the background sleep it left behind.
start_case() {
    case $mode in
    spawn0) ./fd_inherit spawn 0 > "$out_file" ;;
    spawn1) ./fd_inherit spawn 1 > "$out_file" ;;
    flock_no_o) flock "$lock_file" sh -c 'echo flock $PPID; sleep 3 & echo bg $!' > "$out_file" ;;
    flock_o) flock -o "$lock_file" sh -c 'echo flock $PPID; sleep 3 & echo bg $!' > "$out_file" ;;
    *) echo "unknown mode $mode"; exit 2 ;;
    esac
    sleep_pid=$(awk '/^child|^bg/ {print $2}' "$out_file")
    sleep_pids="$sleep_pids $sleep_pid"
}

# 1 if the lock is held by someone else, 0 if it is free.
lock_busy() {
    flock -n "$lock_file" true
    echo $?
}

# Return once the pid is gone or a zombie (its files are already closed).
wait_gone() {
    local pid=$1 k st
    for k in $(seq 600); do
        st=$(awk '{print $3}' /proc/"$pid"/stat 2>/dev/null)
        if [ -z "$st" ] || [ "$st" = Z ]; then return 0; fi
        sleep 0.01
    done
    echo "pid $pid still running"
    return 1
}

show_details() {
    local f line any=0
    sed 's/^/out: /' "$out_file"
    echo "comm of $sleep_pid: $(cat /proc/"$sleep_pid"/comm)"
    line=$(grep -E ":${ino} " /proc/locks)
    echo "/proc/locks: ${line:-(none)}"
    for f in /proc/"$sleep_pid"/fdinfo/*; do
        line=$(grep -E "^lock:.*:${ino} " "$f" 2>/dev/null | tr '\t' ' ')
        if [ -n "$line" ]; then echo "fdinfo/${f##*/} of sleep: $line"; any=1; fi
    done
    [ $any = 1 ] || echo "fdinfo of sleep: no lock: line for inode $ino"
}

now_busy=0; now_free=0; end_busy=0; end_free=0
for run in 1 2 3 4 5; do
    start_case
    now=$(lock_busy)
    if [ "$now" = 1 ]; then now_busy=$((now_busy + 1)); else now_free=$((now_free + 1)); fi
    if [ $run = 1 ]; then
        echo "run 1: flock -n right away -> $now"
        show_details
    else
        kill "$sleep_pid"
    fi
    wait_gone "$sleep_pid"
    end=$(lock_busy)
    if [ "$end" = 1 ]; then end_busy=$((end_busy + 1)); else end_free=$((end_free + 1)); fi
    if [ $run = 1 ]; then echo "run 1: sleep $sleep_pid ended, flock -n -> $end"; fi
done
echo "$mode right away:       busy=$now_busy free=$now_free"
echo "$mode after sleep ends: busy=$end_busy free=$end_free (run 1 waited, runs 2-5 killed)"

left=0
for pid in $sleep_pids; do
    if [ -e /proc/"$pid" ] && [ "$(awk '{print $3}' /proc/"$pid"/stat)" != Z ]; then left=$((left + 1)); fi
done
echo "sleep pids started: $(echo $sleep_pids | wc -w), still running: $left"
rm -f "$out_file"
```

</details>

<details>
<summary>Output</summary>

```bash
cut -d' ' -f1-3 /proc/loadavg
# -> 2.44 2.35 2.39
cat /sys/class/power_supply/AC/online
# -> 1
cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
# -> powersave
cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference
# -> balance_performance
cat /sys/devices/system/cpu/intel_pstate/no_turbo
# -> 0
g++ -std=c++17 -O2 -Wall -Wextra fd_inherit.cpp -o fd_inherit
./fd_inherit self
# -> pid 1068159 inode 1641710
# -> fd1=4 flock(fd1, LOCK_EX) -> 0
# ->   /proc/locks: 56: FLOCK  ADVISORY  WRITE 1068159 00:1c:1641710 0 EOF
# ->   fdinfo/4: lock: 1: FLOCK  ADVISORY  WRITE 1068159 00:1c:1641710 0 EOF
# -> fd2=dup(fd1)=5 flock(fd2, LOCK_EX|LOCK_NB) -> 0
# ->   /proc/locks: 56: FLOCK  ADVISORY  WRITE 1068159 00:1c:1641710 0 EOF
# ->   fdinfo/4: lock: 1: FLOCK  ADVISORY  WRITE 1068159 00:1c:1641710 0 EOF
# ->   fdinfo/5: lock: 1: FLOCK  ADVISORY  WRITE 1068159 00:1c:1641710 0 EOF
# -> fd3=open()=6 flock(fd3, LOCK_EX|LOCK_NB) -> EWOULDBLOCK
# ->   /proc/locks: 56: FLOCK  ADVISORY  WRITE 1068159 00:1c:1641710 0 EOF
# ->   fdinfo/4: lock: 1: FLOCK  ADVISORY  WRITE 1068159 00:1c:1641710 0 EOF
# ->   fdinfo/5: lock: 1: FLOCK  ADVISORY  WRITE 1068159 00:1c:1641710 0 EOF
# ->   fdinfo/6: (no lock: line)
# -> close(fd1); flock(fd3, LOCK_EX|LOCK_NB) -> EWOULDBLOCK
# ->   /proc/locks: 56: FLOCK  ADVISORY  WRITE 1068159 00:1c:1641710 0 EOF
# ->   fdinfo/5: lock: 1: FLOCK  ADVISORY  WRITE 1068159 00:1c:1641710 0 EOF
# ->   fdinfo/6: (no lock: line)
# -> close(fd2); flock(fd3, LOCK_EX|LOCK_NB) -> 0
# ->   /proc/locks: 56: FLOCK  ADVISORY  WRITE 1068159 00:1c:1641710 0 EOF
# ->   fdinfo/6: lock: 1: FLOCK  ADVISORY  WRITE 1068159 00:1c:1641710 0 EOF
# -> close(fd3)
# ->   /proc/locks: (none)
stat -c %i nmlab_fi.lock
# -> 1641710
flock --version
# -> flock from util-linux 2.37.2
bash inherit_check.sh spawn0
# -> run 1: flock -n right away -> 1
# -> out: pid 1068173 inode 1641710
# -> out: fd=6 cloexec=0 flock(fd, LOCK_EX) -> 0
# -> out:   /proc/locks: 99: FLOCK  ADVISORY  WRITE 1068173 00:1c:1641710 0 EOF
# -> out: child 1068174 exec'ed sleep, lock fd 6, parent 1068173 exits
# -> comm of 1068174: sleep
# -> /proc/locks: 99: FLOCK  ADVISORY  WRITE 1068173 00:1c:1641710 0 EOF
# -> fdinfo/6 of sleep: lock: 1: FLOCK  ADVISORY  WRITE 1068173 00:1c:1641710 0 EOF
# -> run 1: sleep 1068174 ended, flock -n -> 0
# -> spawn0 right away:       busy=5 free=0
# -> spawn0 after sleep ends: busy=0 free=5 (run 1 waited, runs 2-5 killed)
# -> sleep pids started: 5, still running: 0
bash inherit_check.sh spawn1
# -> run 1: flock -n right away -> 0
# -> out: pid 1070053 inode 1641710
# -> out: fd=6 cloexec=1 flock(fd, LOCK_EX) -> 0
# -> out:   /proc/locks: 56: FLOCK  ADVISORY  WRITE 1070053 00:1c:1641710 0 EOF
# -> out: child 1070054 exec'ed sleep, lock fd 6, parent 1070053 exits
# -> comm of 1070054: sleep
# -> /proc/locks: (none)
# -> fdinfo of sleep: no lock: line for inode 1641710
# -> run 1: sleep 1070054 ended, flock -n -> 0
# -> spawn1 right away:       busy=0 free=5
# -> spawn1 after sleep ends: busy=0 free=5 (run 1 waited, runs 2-5 killed)
# -> sleep pids started: 5, still running: 0
bash inherit_check.sh flock_no_o
# -> run 1: flock -n right away -> 1
# -> out: flock 1070926
# -> out: bg 1070928
# -> comm of 1070928: sleep
# -> /proc/locks: 56: FLOCK  ADVISORY  WRITE 1070926 00:1c:1641710 0 EOF
# -> fdinfo/4 of sleep: lock: 1: FLOCK  ADVISORY  WRITE 1070926 00:1c:1641710 0 EOF
# -> run 1: sleep 1070928 ended, flock -n -> 0
# -> flock_no_o right away:       busy=5 free=0
# -> flock_no_o after sleep ends: busy=0 free=5 (run 1 waited, runs 2-5 killed)
# -> sleep pids started: 5, still running: 0
bash inherit_check.sh flock_o
# -> run 1: flock -n right away -> 0
# -> out: flock 1072398
# -> out: bg 1072400
# -> comm of 1072400: sleep
# -> /proc/locks: (none)
# -> fdinfo of sleep: no lock: line for inode 1641710
# -> run 1: sleep 1072400 ended, flock -n -> 0
# -> flock_o right away:       busy=0 free=5
# -> flock_o after sleep ends: busy=0 free=5 (run 1 waited, runs 2-5 killed)
# -> sleep pids started: 5, still running: 0
grep -cE ":$(stat -c %i nmlab_fi.lock) " /proc/locks
# -> 0
rm -f nmlab_fi.lock
ls nmlab_fi* 2>/dev/null || echo "nmlab_fi.lock removed"
# -> nmlab_fi.lock removed
```

</details>

- **Trong một process.** `fd2 = dup(fd1)` trỏ cùng `struct file`, nên `flock(fd2)` thành công và fdinfo của cả fd 4 lẫn fd 5 có dòng `lock:`. `fd3` là một lần `open()` mới, tức một open file description khác, nên bị chặn với `EWOULDBLOCK`. Đóng `fd1` chưa đủ, vì `fd2` còn giữ `struct file` đó. Đóng cả `fd2` thì `fd3` mới lấy được.
- **Process con.** Không có `O_CLOEXEC` (`spawn0`), khóa vẫn bận ở 5 trên 5 lần, dù process lấy khóa đã thoát: `sleep` giữ khóa qua fd 6. Có `O_CLOEXEC` (`spawn1`), `exec` đóng fd và khóa rảnh ở 5 trên 5 lần.
- **`flock(1)`.** Không có `-o`, `sleep` chạy nền giữ khóa qua fd 4 sau khi `flock(1)` đã thoát: bận 5 trên 5 lần. Có `-o` thì rảnh 5 trên 5 lần.
- **Cột PID của `/proc/locks`.** Ở `spawn0`, cột này ghi 1068173, PID của process đã gọi `flock()` và đã thoát, không phải `sleep` (1068174). Kernel lưu PID lúc lấy khóa, và trong PID namespace gốc vẫn in số đó kể cả khi process đã chết ([`locks.c`, dòng 2148-2163](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L2148-L2163)). Muốn biết ai đang giữ khóa thì tìm dòng `lock:` trong `/proc/*/fdinfo/*` ([`locks.c`, dòng 2828-2846](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c#L2828-L2846)).

MDD gặp đúng chuyện này. Script `mount.sh` trên SMC chạy `mount` dưới `flock -o`, để daemon `ntfs-3g` mà `mount` để lại không giữ khóa suốt thời gian partition còn mount ([`mount.sh`, dòng 7-14](code/mdd/mdd-drive-smc/backend/scripts/SecurityStorage/mount.sh#L7-L14)). Backend C++ và Rust của MDD mở file khóa với `O_CLOEXEC` (mục 7.2).

## 5. Ứng dụng trên Windows (DTK)

DTK (MetaDefender Drive Toolkit) là ứng dụng Windows để chuẩn bị và quản lý ổ MetaDefender Drive. LiveScan là launcher nằm trên chính ổ USB, khởi động bản In-Session của MetaDefender Drive từ thư mục `tools\CTR` của ổ ([LiveScan `main.cpp`, dòng 505-507](code/dtk/MetaDefenderDriveLiveScan/main.cpp#L505-L507)). Trên mã nguồn DTK (commit ghi ở mục 12), lệnh `git grep -nE '= *(::)?CreateMutexW?\(' -- . ':!3rdparty' ':!LiveScanTest'` ra năm dòng. Mỗi dòng là một lời gọi `CreateMutex` hay `CreateMutexW`, và mẫu tìm bỏ qua các dòng log và comment có chữ `CreateMutex`. Năm lời gọi dùng năm tên:

<div align="center">

| Tên | Dùng làm | Mục |
|:---|:---|:---|
| `MetaDefenderDriveToolkitUI` | Cờ một backend trong session | 5.1 |
| `Global\MetaDefenderClientRunning` | Cờ một backend trên cả máy, NULL DACL | 5.1 |
| `OpswatDtkStatusFile` | Khóa, chờ tối đa 3000 ms | 5.2 |
| `Local\MetaDefenderDriveIgnition.<ổ>` | Khóa, chờ tối đa 10 phút | 5.3 |
| `Local\MetaDefenderDriveInSessionLauncher.<ổ>` | Cờ khởi động lạnh của từng ổ | 5.3 |

</div>

### 5.1. Một backend trên cả máy

**Bài toán.** Backend của DTK chạy server cho UI và làm việc với các ổ USB cắm vào máy. Lúc khởi động, nó kill các process mà lần chạy trước ghi PID trong registry ([`main.cpp`, dòng 128-148](code/dtk/NewMetaDefender-Drive-Creator/main.cpp#L128-L148), [dòng 476-481](code/dtk/NewMetaDefender-Drive-Creator/main.cpp#L476-L481)). Hai backend cùng chạy sẽ cùng thao tác trên một ổ, và bản sau sẽ kill các process mà bản đang chạy vừa ghi. Ổ USB là tài nguyên của cả máy, nên bản thứ hai có thể đến từ một session khác, như một user khác đang đăng nhập (mục 3.4).

**Cách làm.** `main()` kiểm hai cờ ngay sau khi kiểm môi trường chạy và mở file log, trước khi server và phần khởi tạo chạy ([`main.cpp`, dòng 600-631](code/dtk/NewMetaDefender-Drive-Creator/main.cpp#L600-L631), [dòng 351-363](code/dtk/NewMetaDefender-Drive-Creator/main.cpp#L351-L363)). Có cờ thì backend thoát với mã 3 ([dòng 35-37](code/dtk/NewMetaDefender-Drive-Creator/main.cpp#L35-L37)):

1. `NamedMutexExists("MetaDefenderDriveToolkitUI")`, tên không tiền tố, nằm trong namespace của session ([dòng 48-68](code/dtk/NewMetaDefender-Drive-Creator/main.cpp#L48-L68)).
2. `HandleAlreadyRunning()`, tên `Global\MetaDefenderClientRunning` với NULL DACL ([dòng 71-108](code/dtk/NewMetaDefender-Drive-Creator/main.cpp#L71-L108)).

Phần chính của hàm thứ hai:

```cpp
    static HANDLE hIsRunningMutex = nullptr;
    if (hIsRunningMutex != nullptr)
        return false;
    ...
    SetSecurityDescriptorDacl(&sd, TRUE, 0, FALSE);
    ...
    ::SetLastError(ERROR_SUCCESS);
    HANDLE hMutex = ::CreateMutex(&sa, FALSE, sAppRunning.c_str());
    const DWORD gle = ::GetLastError(); // must be read before any other Win32 call
    if (hMutex == nullptr) {
        ...
        return false; // do not block startup on a mutex we cannot even create
    }
    if (gle != ERROR_ALREADY_EXISTS) {
        hIsRunningMutex = hMutex; // acquired: keep it open for this process's lifetime
        return false;
    }
    CloseHandle(hMutex);
    return true;
```

- **Đọc `GetLastError()` ngay sau `CreateMutex`.** Chỉ giá trị đọc ngay sau lời gọi mới cho biết tên đã có trước đó chưa ([CreateMutexW, Return value](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw#return-value)). DTK đặt `SetLastError(ERROR_SUCCESS)` trước lời gọi, và comment trong code nhắc phải đọc trước mọi lời gọi Win32 khác.
- **Giữ handle suốt đời process.** Handle chính là cờ: đóng nó là mất cờ. DTK cất handle trong biến static và không đóng, để Windows đóng khi process kết thúc (mục 3.3).
- **Gọi lại trong cùng process.** Chính process đang giữ cờ gọi lại `CreateMutex` cũng nhận `ERROR_ALREADY_EXISTS`, vì tên đã có. Biến static làm hàm trả cùng kết quả ở lần gọi sau, như comment ở đầu hàm giải thích.
- **Không mở được thì coi như chưa có bản nào.** `CreateMutex` trả NULL khi tên đã có mà process không đủ quyền, hay khi tên thuộc một object loại khác (mục 3.1). Cả hai hàm khi đó ghi log rồi trả false, và backend khởi động như bản đầu tiên ([dòng 55-61](code/dtk/NewMetaDefender-Drive-Creator/main.cpp#L55-L61), [dòng 92-98](code/dtk/NewMetaDefender-Drive-Creator/main.cpp#L92-L98)).
- **`Global\` và NULL DACL.** Tên toàn cục để bản ở session khác cũng thấy cờ (mục 3.4). NULL DACL cho mọi tài khoản toàn quyền trên object, nên bản DTK chạy dưới user khác vẫn mở được tên này với `MUTEX_ALL_ACCESS`, thay vì nhận NULL.
- **Thứ tự.** Phần kill process cũ chạy trong `StartInitialization()`, sau khi kiểm cờ ([dòng 630-677](code/dtk/NewMetaDefender-Drive-Creator/main.cpp#L630-L677)). Bản thứ hai thoát trước khi kịp kill gì.

Client Windows của MDD (submodule `mdd-windows`) dùng đúng cờ này: cùng tên `Global\MetaDefenderClientRunning`, cùng NULL DACL, cùng phép kiểm `ERROR_ALREADY_EXISTS` ([`MainApp.h`, dòng 238-262](code/mdd/mdd-windows/gui/MainApp.h#L238-L262)). Gặp cờ đã có, client tìm window của bản đang chạy, đưa window đó lên trước rồi thoát ([`MainApp.cpp`, dòng 459-466](code/mdd/mdd-windows/gui/MainApp.cpp#L459-L466)). Hai chương trình vì vậy dùng chung một tên cờ trong namespace toàn cục.

### 5.2. Ghi trạng thái lên ổ USB

**Bài toán.** Phân vùng thứ hai (FAT32) của ổ có file `boot\md-drive.ctl`, một bản ghi 4096 byte cho biết ổ đang ở trạng thái nào. Phần initrd của MetaDefender Drive và bộ SMC (mục 7.1) đọc trạng thái đó từ file này. DTK ghi giá trị `DTK` khi đang chạy và `None` khi tắt ([`utils.cpp`, dòng 2405-2421](code/dtk/NewMetaDefender-Drive-Creator/utils.cpp#L2405-L2421)), còn LiveScan chỉ ghi `InSession` ([LiveScan `main.cpp`, dòng 627](code/dtk/MetaDefenderDriveLiveScan/main.cpp#L627)). DTK và LiveScan là hai exe riêng, có thể chạy cùng lúc trên một máy. Mỗi lần ghi là đọc, sửa, ghi: đọc bản ghi hiện tại, tăng `sequence` lên 1, ghi ra file tạm `.tmp` rồi thay file thật ([dòng 2449-2506](code/dtk/NewMetaDefender-Drive-Creator/utils.cpp#L2449-L2506), [dòng 2327-2402](code/dtk/NewMetaDefender-Drive-Creator/utils.cpp#L2327-L2402), [LiveScan `main.cpp`, dòng 292-356](code/dtk/MetaDefenderDriveLiveScan/main.cpp#L292-L356)). Hai lần ghi xen nhau có thể cùng đọc một `sequence` rồi cùng ghi một số, hay cùng ghi vào một file `.tmp`.

**Cách làm.** Cả hai bên lấy named mutex `OpswatDtkStatusFile` quanh cả chuỗi đọc, sửa, ghi, bằng cùng một lớp RAII ([`utils.cpp`, dòng 2428-2446](code/dtk/NewMetaDefender-Drive-Creator/utils.cpp#L2428-L2446), [`named_mutex_lock.h`](code/dtk/MetaDefenderDriveLiveScan/named_mutex_lock.h#L5-L28)):

```cpp
	explicit NamedMutexLock(const wchar_t *name, DWORD timeout_ms) {
		_handle = CreateMutexW(nullptr, FALSE, name);
		if (!_handle) return;
		const DWORD r = WaitForSingleObject(_handle, timeout_ms);
		_locked = (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED);
	}
	~NamedMutexLock() {
		if (_locked) ReleaseMutex(_handle);
		if (_handle) CloseHandle(_handle);
	}
```

- **Chờ có hạn.** Cả hai bên chờ tối đa 3000 ms ([`utils.cpp`, dòng 2418-2421](code/dtk/NewMetaDefender-Drive-Creator/utils.cpp#L2418-L2421), [LiveScan `main.cpp`, dòng 53-55](code/dtk/MetaDefenderDriveLiveScan/main.cpp#L53-L55)). Không lấy được thì bỏ lần ghi đó và ghi log warn ([`utils.cpp`, dòng 2467-2471](code/dtk/NewMetaDefender-Drive-Creator/utils.cpp#L2467-L2471)). Không bên nào treo vì bên kia.
- **`WAIT_ABANDONED` là lấy được.** Bản ghi tự kiểm: bên đọc kiểm MD5 ([dòng 2302-2325](code/dtk/NewMetaDefender-Drive-Creator/utils.cpp#L2302-L2325)), và gặp bản ghi hỏng thì bên ghi đếm `sequence` lại từ 1 ([dòng 2474-2482](code/dtk/NewMetaDefender-Drive-Creator/utils.cpp#L2474-L2482)). Lập luận này được phân tích kỹ ở mục 9.3 của [robust.md](../robust/robust.md).
- **Tên không tiền tố.** Tên nằm trong namespace của session (mục 3.4), nên chỉ DTK và LiveScan cùng session mới loại trừ nhau.
- **Bên đến sau phải mở được object.** Bên nào đến trước thì tạo mutex với security descriptor mặc định, bên kia mở với quyền `MUTEX_ALL_ACCESS` (mục 3.1). DTK chạy với quyền admin, còn LiveScan chạy với quyền của người gọi ([`NewMetaDefender-Drive-Creator.vcxproj`, dòng 87](code/dtk/NewMetaDefender-Drive-Creator/NewMetaDefender-Drive-Creator.vcxproj#L87) và [127](code/dtk/NewMetaDefender-Drive-Creator/NewMetaDefender-Drive-Creator.vcxproj#L127), [`MetaDefenderDriveLiveScan.vcxproj`, dòng 120](code/dtk/MetaDefenderDriveLiveScan/MetaDefenderDriveLiveScan.vcxproj#L120) và [164](code/dtk/MetaDefenderDriveLiveScan/MetaDefenderDriveLiveScan.vcxproj#L164)). Khi DTK tạo mutex trước, object có integrity high (mục 3.4), nên LiveScan không elevated có thể không mở được nó. Khi đó `CreateMutexW` trả NULL, `acquired()` là false, và LiveScan bỏ lần ghi kèm một dòng log warn ([`named_mutex_lock.h`, dòng 8-14](code/dtk/MetaDefenderDriveLiveScan/named_mutex_lock.h#L8-L14), [`main.cpp`, dòng 319-325](code/dtk/MetaDefenderDriveLiveScan/main.cpp#L319-L325)). Máy đo không có Windows nên chưa kiểm ca này.

### 5.3. Khởi động LiveScan theo từng ổ

**Bài toán.** Lần chạy đầu của LiveScan cho một ổ, gọi là khởi động lạnh, hiện splash, áp dụng file `mdd_ignition.ini` của ổ và đồng bộ setting In-Session với Central Management. Sau đó nó mới khởi động UI In-Session ([`ignition_runner.h`, dòng 12-13](code/dtk/MetaDefenderDriveLiveScan/ignition_runner.h#L12-L13)). Người dùng có thể chạy launcher hai lần liên tiếp. Lần thứ hai không được áp dụng file lần nữa, và không được khởi động UI trước khi lần đầu áp dụng xong. Hai ổ khác nhau thì không được chặn nhau.

**Cách làm.** Mỗi ổ có hai tên, lấy theo thứ tự cố định ([LiveScan `main.cpp`, dòng 514-529](code/dtk/MetaDefenderDriveLiveScan/main.cpp#L514-L529)):

1. Khóa `Local\MetaDefenderDriveIgnition.<ổ>`, chờ tối đa 10 phút ([`ignition_runner.cpp`, dòng 103-133](code/dtk/MetaDefenderDriveLiveScan/ignition_runner.cpp#L103-L133)). Lần chạy sau chờ ở đây tới khi lần trước áp dụng xong file ([`ignition_runner.h`, dòng 16-18](code/dtk/MetaDefenderDriveLiveScan/ignition_runner.h#L16-L18)).
2. Cờ `Local\MetaDefenderDriveInSessionLauncher.<ổ>`. Gặp `ERROR_ALREADY_EXISTS` thì đây không phải khởi động lạnh: không splash, không áp dụng file. Launcher giữ handle của cờ tới khi thoát. Nó khởi động `MetaDefenderDrive.exe` trong `tools\CTR` của ổ, và chỉ thoát sau khi process đó thoát, nên cờ còn suốt thời gian bản In-Session chạy ([`main.cpp`, dòng 604](code/dtk/MetaDefenderDriveLiveScan/main.cpp#L604), [dòng 676-687](code/dtk/MetaDefenderDriveLiveScan/main.cpp#L676-L687)).
3. Chỉ lần khởi động lạnh mới áp dụng file. Mọi lần chạy đều thả khóa ngay sau đó bằng `FinishApply()` ([`main.cpp`, dòng 598-600](code/dtk/MetaDefenderDriveLiveScan/main.cpp#L598-L600)).

Thứ tự là chỗ then chốt: mỗi lần chạy chỉ kiểm cờ sau khi đã lấy khóa. Vì vậy lần chạy sau chỉ kiểm cờ khi lần đầu đã áp dụng xong file và thả khóa. Lúc đó cờ của lần đầu vẫn còn, vì lần đầu giữ handle tới khi thoát. Hình dưới cho thấy hai lần chạy trên ổ `E:`:

<p align="center">
  <img src="images/livescan_launch.svg" alt="Lần chạy đầu lấy khóa ignition, tạo cờ launcher, khởi động lạnh, thả khóa rồi chạy UI; lần chạy sau chờ khóa, lấy được khóa khi lần đầu thả, mở cờ gặp ERROR_ALREADY_EXISTS và bỏ qua khởi động lạnh">
</p>

- **Tên theo từng ổ.** Khóa của ổ là ký tự ổ đĩa, như `E` cho `E:`. Ổ mở qua đường dẫn UNC hay đường dẫn volume không có ký tự thì dùng hash FNV-1a của đường dẫn gốc, viết thành `P` và 16 chữ số hex ([`drive_root.h`, dòng 32-47](code/dtk/MetaDefenderDriveLiveScan/drive_root.h#L32-L47)). Lý do là phần tên sau `Local\` không được chứa dấu `\` (mục 3.4), mà đường dẫn UNC thì có.
- **Chờ có hạn.** Hết 10 phút mà chưa lấy được khóa thì launcher ghi log warn rồi chạy tiếp ([`ignition_runner.cpp`, dòng 118-133](code/dtk/MetaDefenderDriveLiveScan/ignition_runner.cpp#L118-L133)).

## 6. Ứng dụng trên Windows (Chromium)

Mọi link dưới đây trỏ tới tag `155.0.8059.39`.

### 6.1. ProcessSingleton

**Bài toán.** Mỗi thư mục profile chỉ được có một browser process. Lần chạy `chrome.exe` sau phải nhờ process đó xử lý dòng lệnh của mình: bản đang chạy nhận lệnh `START` qua message window rồi làm việc mà bản mới định làm ([`process_singleton_win.cc`, dòng 107-110](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/browser/process_singleton_win.cc#L107-L110)). Nhiều `chrome.exe` có thể khởi động cùng lúc, và bản nào cũng có thể thấy chưa có ai rồi cùng làm browser process.

**Cách làm.** Chrome nhận ra bản đang chạy bằng một message window mang tên thư mục profile, không bằng `ERROR_ALREADY_EXISTS`. Named mutex `Local\ChromeProcessSingletonStartup!` chỉ để các bản khởi động cùng lúc không cùng tạo window ([`process_singleton_win.cc`, dòng 450-452](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/browser/process_singleton_win.cc#L450-L452)):

```cpp
  base::win::ScopedHandle only_me(::CreateMutex(NULL, FALSE, kMutexName));
  ...
  AutoLockMutex auto_lock_only_me(only_me.get());

  // We now own the mutex so we are the only process that can create the
  // window at this time, but we must still check if someone created it
  // between the time where we looked for it above and the time the mutex
  // was given to us.
  remote_window_ = FindRunningChromeWindow(user_data_dir_);
```

Thứ tự như sau:

1. Tìm window của bản đang chạy.
2. Chưa có thì lấy mutex: `AutoLockMutex` wait `INFINITE` ([dòng 52-67](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/browser/process_singleton_win.cc#L52-L67)).
3. Tìm lại window, vì process khác có thể đã tạo nó trong lúc chờ mutex.
4. Vẫn chưa có thì tạo lockfile trong thư mục profile rồi tạo message window ([dòng 467-490](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/browser/process_singleton_win.cc#L467-L490)).

Đây là kiểm hai lần (double-checked locking) giữa các process. Comment ngay trên `CreateMutex` giải thích vì sao tạo không giữ quyền sở hữu rồi mới wait ([dòng 454-465](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/browser/process_singleton_win.cc#L454-L465)), đúng quy tắc `bInitialOwner` ở mục 3.1.

UI của DTK là một app Electron 42 ([`package.json`, dòng 64](code/dtk/creator-ui/package.json#L64)) và cũng dùng cơ chế này. `app.requestSingleInstanceLock()` ([`electron.js`, dòng 94-107](code/dtk/creator-ui/public/electron.js#L94-L107)) tạo một `ProcessSingleton` của Chromium ([`electron_api_app.cc`, dòng 1062-1098](https://github.com/electron/electron/blob/v42.5.0/shell/browser/api/electron_api_app.cc#L1062-L1098)). Electron vá tên mutex thành `Local\` + tên chương trình + `ProcessSingletonStartup`, để mỗi ứng dụng Electron có mutex riêng ([`process_singleton.patch`, dòng 10-12](https://github.com/electron/electron/blob/v42.5.0/patches/chromium/process_singleton.patch#L10-L12), [dòng 218-219](https://github.com/electron/electron/blob/v42.5.0/patches/chromium/process_singleton.patch#L218-L219)). Trên Linux, `ProcessSingleton` không dùng named mutex. Lần chạy sau tìm một Unix socket trong thư mục profile và gửi dòng lệnh cho bản đầu tiên qua đó. Thư mục profile còn có symlink `SingletonLock` trỏ tới chuỗi `<hostname>-<pid>` của browser process ([`process_singleton_posix.cc`, dòng 5-25](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/browser/process_singleton_posix.cc#L5-L25)).

### 6.2. setup.exe

**Bài toán.** `setup.exe` là trình cài đặt của Chrome, làm việc trên thư mục và registry của một bản cài. Mỗi lúc chỉ một `setup.exe` được làm việc trên một bản cài. Hai bản cài ở hai thư mục khác nhau thì không cần chặn nhau. Setup đang giữ một bản cài cũng nên nhường sớm khi có setup khác cần bản cài đó ([`setup_singleton.h`, dòng 49-53](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/installer/setup/setup_singleton.h#L49-L53)).

**Cách làm.**

- **Tên theo bản cài.** Tên là `Global\ChromeSetupMutex_` cộng hash của đường dẫn cài đặt, nên hai thư mục cài ra hai tên ([dòng 29-39](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/installer/setup/setup_singleton.cc#L29-L39)).
- **Chờ có hạn.** Lấy mutex chờ tối đa 5 giây, và `WAIT_OBJECT_0` hay `WAIT_ABANDONED` đều là lấy được ([dòng 108-122](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/installer/setup/setup_singleton.cc#L108-L122)). Theo comment trong code, số liệu UMA cho thấy bước lấy này thất bại 0.84% số lần, và khi đó `SetupSingleton::Acquire()` trả `nullptr` ([dòng 52-83](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/installer/setup/setup_singleton.cc#L52-L83)).
- **Xin bên đang giữ nhường.** Trước khi chờ, setup mới signal named event `Global\ChromeSetupExitEvent_<hash>` ([dòng 41-43](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/installer/setup/setup_singleton.cc#L41-L43)). Setup đang giữ mutex chờ trên event đó bằng `WaitForInterrupt(max_time)`. Hàm trả true khi có process khác xin, và setup đó nên release sớm ([`setup_singleton.h`, dòng 49-53](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/installer/setup/setup_singleton.h#L49-L53), [`setup_singleton.cc`, dòng 96-99](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/installer/setup/setup_singleton.cc#L96-L99)). Một mutex thứ hai, `Global\ChromeSetupExitEventMutex_<hash>`, bảo đảm mỗi lúc chỉ một lời gọi `Acquire()` signal event rồi chờ mutex chính. Lấy được mutex chính thì event được reset ([dòng 52-83](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/installer/setup/setup_singleton.cc#L52-L83)).

### 6.3. Sandbox

**Bài toán.** Encoder video phần cứng của Intel là một Media Foundation Transform (MFT), loại thành phần mà Media Foundation dùng cho decoder và encoder ([Media Foundation Transforms](https://learn.microsoft.com/en-us/windows/win32/medfound/media-foundation-transforms)). Encoder này tự gọi `CreateMutex` với tên `mfx_d3d_mutex`. Trong process đã bật sandbox, lời gọi tạo mutex đó bị hệ thống từ chối, và encoder không kích hoạt được ([`mf_initializer.cc`, dòng 166-169](https://github.com/chromium/chromium/blob/155.0.8059.39/media/base/win/mf_initializer.cc#L166-L169), comment này dẫn [crbug.com/1491893](https://crbug.com/1491893)). Comment không nói vì sao sandbox từ chối lời gọi tạo mà vẫn cho dùng lại mutex đã có.

**Cách làm.** Chrome tạo sẵn mutex `mfx_d3d_mutex` trước khi sandbox khởi động, không giữ quyền sở hữu, và giữ handle suốt đời process. Lời gọi `CreateMutex` sau đó của encoder chỉ mở object đã có ([`mf_initializer.cc`, dòng 165-175](https://github.com/chromium/chromium/blob/155.0.8059.39/media/base/win/mf_initializer.cc#L165-L175)). Cách này dựa vào quy tắc ở mục 3.1: tên đã có thì `CreateMutex` chỉ mở.

## 7. Ứng dụng trên Linux (MDD)

Phần Linux của MDD dùng `flock()` trên file khóa làm named lock: tên là đường dẫn của file. Lệnh `git grep -nE 'sem_open|shm_open|pthread_mutexattr_setpshared|CreateMutex' -- . ':!*3rdparty*' ':!*node_modules*'`, chạy trong từng submodule của umbrella `mdd-drive-root` (commit ghi ở mục 12), chỉ ra một dòng. Dòng đó nằm ở client Windows `mdd-windows` (mục 5.1).

### 7.1. Cờ luồng USB host trên SMC

**Bài toán.** Trong bộ SMC (Smart Touch), máy tính boot MDD từ tablet SMC qua cổng USB. Cổng USB của tablet có thể bị cố định (pin) ở device mode, hay để dual-role để một USB stick nhận được ở host mode ([`otg-start.sh`, dòng 30-41](code/mdd/mdd-drive-smc/backend/scripts/otg-start.sh#L30-L41)). Tạo support package (`genspp.sh`) là một luồng host mode ghi vào USB stick. Nếu `otg-start.sh` cố định cổng ở device mode giữa chừng, stick bị rút mất khi đang ghi ([`otg-start.sh`, dòng 37-61](code/mdd/mdd-drive-smc/backend/scripts/otg-start.sh#L37-L61)).

**Cách làm.** File khóa `LOCKFILE209_USB_HOST` làm cờ ([`common.sh`, dòng 764-769](code/mdd/mdd-drive-smc/backend/scripts/common.sh#L764-L769)):

- `genspp.sh` mở fd 209 trên file khóa và `flock -w` giữ nó suốt đời script. Hết hạn chờ thì script thoát với `ErrorCode_SystemBusy` ([`genspp.sh`, dòng 87-93](code/mdd/mdd-drive-smc/backend/scripts/genspp.sh#L87-L93)).
- `otg-start.sh` thử `flock -n 209`. Được thì nó `flock -u 209` ngay rồi cố định cổng. Không được nghĩa là luồng host đang chạy, và nó bỏ qua bước cố định cổng ([`otg-start.sh`, dòng 42-59](code/mdd/mdd-drive-smc/backend/scripts/otg-start.sh#L42-L59)).
- Kernel mở khóa khi process chết (mục 4.4), nên luồng bị kill không để lại cờ kẹt, như comment ở `common.sh` ghi.

So với cờ trên Windows, `flock -n` thay cho `ERROR_ALREADY_EXISTS`, và fd thay cho handle. Khác một điểm: `otg-start.sh` lấy rồi thả khóa ngay, nên đây là phép thử, không phải giữ khóa trong lúc cố định cổng.

### 7.2. settings.json giữa mdd và mdd-rs

**Bài toán.** Khi bật gateway Rust, process `mdd-rs` nhận request ở phía trước process C++ `mdd` ([`mdd-run.sh`, dòng 1-22](code/mdd/mdd-drive-backend/rust/packaging/mdd-run.sh#L1-L22)), và cả hai cùng ghi `/data/settings/settings.json`. Mỗi lần ghi là đọc, gộp, rồi ghi lại cả file, và cả hai bên đều ghi qua cùng một file tạm `settings.json.tmp` ([`settings_file.rs`, dòng 8-33](code/mdd/mdd-drive-backend/rust/crates/mdd-kernel/src/settings_file.rs#L8-L33)). Không có khóa thì một bên có thể ghi đè thay đổi bên kia vừa ghi, hay hai bên ghi chồng lên cùng file tạm.

**Cách làm.** Tên khóa là đường dẫn `/run/lock/mdd-settings.json.lock` ([`settings_v2.h`, dòng 37-40](code/mdd/mdd-drive-backend/settings/settings_v2.h#L37-L40)). Cả hai process `flock(LOCK_EX)` file đó quanh mọi lần ghi ([`settings_v2.h`, dòng 167-198](code/mdd/mdd-drive-backend/settings/settings_v2.h#L167-L198), [`file_lock.rs`, dòng 1-43](code/mdd/mdd-drive-backend/rust/crates/mdd-kernel/src/file_lock.rs#L1-L43)). Bên C++ đọc lại file dưới khóa nếu file không còn là bản nó ghi lần cuối ([`settings_v2.h`, dòng 120-131](code/mdd/mdd-drive-backend/settings/settings_v2.h#L120-L131)).

- **Chỗ đặt file khóa.** `/run/lock` là tmpfs. File khóa không nằm cạnh `settings.json`, vì `/data` là NTFS qua FUSE, và lúc khởi động `cleanup_drive_data()` xóa mọi file lạ trong `/data/settings` ([`settings_v2.h`, dòng 37-40](code/mdd/mdd-drive-backend/settings/settings_v2.h#L37-L40)). Một file khóa bị xóa sẽ tách khóa làm hai như ở mục 4.3.
- **`O_CLOEXEC`.** Cả hai bên mở file khóa với `O_CLOEXEC`, nên process con mà backend chạy không thừa hưởng khóa (mục 4.5).
- **Không từ chối lần ghi.** Bên C++ không lấy được khóa thì ghi log rồi vẫn ghi file ([`settings_v2.h`, dòng 167-198](code/mdd/mdd-drive-backend/settings/settings_v2.h#L167-L198)).
- **Chỉ khi bật gateway.** Không có gateway thì không có người ghi thứ hai, và code không lấy khóa ([`settings_v2.h`, dòng 120-131](code/mdd/mdd-drive-backend/settings/settings_v2.h#L120-L131)). Ở bản build mặc định, option `MDD_RS_GATEWAY` là OFF ([`mdd-rs.cmake`, dòng 9-14](code/mdd/mdd-drive-backend/rust/mdd-rs.cmake#L9-L14)).

## 8. Ứng dụng trên Linux (Chromium)

**Bài toán.** Updater của Chrome chạy nhiều process. Mỗi lúc chỉ một process được tạo và truy cập `GlobalPrefs` của updater, và chờ tối đa 2 phút ([`prefs.cc`, dòng 120-126](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/updater/prefs.cc#L120-L126)). Updater chạy trên Windows, macOS và Linux. Chromium muốn một khóa có tên cho cả ba hệ điều hành, không dựa vào file khóa ([README, dòng 1-3](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/README.md#L1-L3)).

**Cách làm.** Component `named_system_lock` có một API và ba cách cài ([`lock.h`, dòng 25-45](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock.h#L25-L45)). Updater ghép tên khóa từ tên sản phẩm, tên khóa và scope ([`lock.cc`, dòng 26-45](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/updater/lock.cc#L26-L45)).

<div align="center">

| Hệ điều hành | Cài bằng |
|:---|:---|
| Windows | `CreateMutex` rồi `WaitForSingleObject(timeout)`, `WAIT_ABANDONED` là lấy được ([`lock_win.cc`, dòng 55-72](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock_win.cc#L55-L72)) |
| macOS | `bootstrap_check_in()`: giữ receive right của một tên dịch vụ Mach là giữ khóa ([`lock_mac.mm`, dòng 32-46](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock_mac.mm#L32-L46)) |
| Linux | pthread mutex robust, `PTHREAD_PROCESS_SHARED`, trong object `shm_open()` |

</div>

Trên Linux, `TryCreate()` làm năm bước:

1. **Mở tên.** `shm_open(O_RDWR)`, gặp `ENOENT` thì `shm_open(O_RDWR | O_CREAT)` và đánh dấu sẽ init ([`lock_linux.cc`, dòng 53-63](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock_linux.cc#L53-L63)). Đây là mẫu `racy` ở mục 4.2.
2. **Kiểm chủ và quyền.** Object không thuộc user hiện tại, hay có mode khác 0600, thì bị từ chối ([dòng 70-82](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock_linux.cc#L70-L82)). Nhờ vậy process không dùng object do user khác tạo, hay object mà user khác ghi được. Đây là phía Linux của chuyện chiếm tên ở mục 3.4.
3. **Map và init.** `ftruncate` 40 byte, `mmap`, rồi init robust và pshared nếu tự tạo ([dòng 88-100](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock_linux.cc#L88-L100)).
4. **Chờ.** Vòng `pthread_mutex_trylock()` tới hết timeout, không ngủ giữa các lần thử. Gặp `EOWNERDEAD` thì gọi `pthread_mutex_consistent()` rồi coi như đã lấy ([dòng 102-126](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock_linux.cc#L102-L126)). Updater crash khi giữ khóa không làm khóa kẹt (mục 4.4).
5. **Thả.** Destructor chỉ unlock, `munmap`, `close`, không bao giờ `shm_unlink()` ([dòng 129-135](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock_linux.cc#L129-L135)). Mỗi tên rò khoảng 40 byte, đổi lại không gặp chuỗi A/B/C ở mục 4.3.

## 9. Phạm vi áp dụng

<div align="center">

| Nhu cầu | Nên dùng |
|:---|:---|
| Các thread trong một process | `std::mutex`, không cần tên ([mutex.md](../../mutex.md)) |
| Process cha con, hay process nhận được fd | Mutex dùng chung giữa process ([process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md)) |
| Chặn chạy hai bản trên Windows | Named mutex làm cờ, `Global\` nếu phải chặn qua mọi session. Lo bị chiếm tên thì khóa một file trong thư mục profile (mục 3.4) |
| Chặn chạy hai bản trên Linux | `flock(LOCK_EX \| LOCK_NB)` trên một file ở thư mục không ai dọn (mục 7) |
| Khóa giữa hai chương trình trên Windows | Named mutex, wait có timeout, xử lý `WAIT_ABANDONED` (mục 5.2) |
| Khóa giữa hai chương trình trên Linux | `flock()` nếu chỉ cần loại trừ (mục 7.2). Cần biết chủ chết để sửa dữ liệu thì robust mutex trong shm, init bằng `link()` hay bằng `O_EXCL` kèm vòng chờ `ready` có hạn, và không bao giờ xóa tên (mục 4.2, 4.3) |
| Phải biết process giữ khóa đã chết | Không dùng semaphore có tên hay `named_mutex` của Boost trên Linux: chúng không có chủ (mục 4.4) |

</div>

Robust mutex trong shm còn đòi các process cùng PID namespace, vì glibc nhận ra chủ của mutex bằng TID ghi trong `__lock` (mục 8 của [process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md)). `flock()` không có điều kiện này, vì khóa gắn với open file description, không gắn với PID (mục 4.5).

## 10. Sai lầm thường gặp

- **Đọc `GetLastError()` muộn.** Lời gọi Win32 khác chen vào giữa thì không còn biết tên đã có trước hay chưa (mục 5.1).
- **Tạo với `bInitialOwner = TRUE` rồi tưởng đã giữ mutex.** Tên đã có thì tham số này bị bỏ qua (mục 3.1).
- **Kill bản cũ rồi kiểm cờ hay khóa ngay.** Process đang chết vẫn giữ handle và fd thêm một lúc (mục 3.3, 4.4).
- **Dùng tên không tiền tố cho cờ toàn máy.** Tên đó nằm trong namespace của session, nên bản chạy ở session khác không thấy (mục 3.4).
- **Coi `WAIT_ABANDONED` là lỗi, hay là thành công mà không kiểm dữ liệu** (mục 3.2).
- **`ReleaseMutex()` từ thread khác với thread đã wait.** Mutex Windows thuộc về thread, nên lời gọi thất bại (mục 3.1).
- **Dùng một tên `Global\` cố định mà không nghĩ tới chuyện bị chiếm trước** (mục 3.4).
- **Dùng semaphore có tên, hay `named_mutex` của Boost trên Linux, làm khóa giữa các process có thể chết.** Process giữ nó chết là kẹt, kể cả với các process chạy sau (mục 4.4).
- **Mở tên kiểu "gặp `ENOENT` thì tạo và init" mà không có `O_EXCL`.** Hai process cùng init, cùng vào critical section, hay làm mutex kẹt (mục 4.2).
- **Chờ biến `ready` không có hạn.** Process tạo chết trước khi đặt `ready` thì tên kẹt với `ready == 0`, và mọi process chờ quay mãi (mục 4.2).
- **Xóa tên khi thôi dùng khóa.** Hai process có thể cùng giữ "một" khóa (mục 4.3).
- **Để process con thừa hưởng fd của `flock()`.** Khóa sống tiếp sau khi process lấy khóa đã thoát. Dùng `O_CLOEXEC` hay `flock -o` (mục 4.5).
- **Tin cột PID của `/proc/locks` là process đang giữ khóa.** Cột đó là process đã gọi `flock()`, có thể đã chết (mục 4.5).
- **Đặt file khóa ở chỗ có người dọn file lạ** (mục 7.2).
- **Mở object theo tên mà không kiểm chủ và quyền** (mục 8).

## 11. Tóm tắt nhanh (cheat sheet)

- **Named mutex = khóa giữa các process, tìm nhau bằng tên.** Windows có sẵn, POSIX và C++ chuẩn không có.
- **Windows**: `CreateMutexW` tạo hay mở trong một bước, `WaitForSingleObject(timeout)`, `ReleaseMutex`. Thread là chủ, wait lại được, `WAIT_ABANDONED` khi chủ chết.
- **Hai cách dùng**: khóa (wait rồi release), hay cờ (xem `ERROR_ALREADY_EXISTS` hay `flock(LOCK_NB)`, giữ handle hay fd tới khi thoát).
- **Tiền tố Windows**: `Global\` là cả máy, `Local\` hay không tiền tố là session hiện tại. Sau tiền tố không có `\`.
- **Tên Windows mất khi handle cuối cùng đóng.** Tên Linux trong `/dev/shm` còn tới khi xóa hay tắt máy.
- **Linux, ba cách**: robust mutex trong shm báo `EOWNERDEAD`, semaphore có tên kẹt mãi, `flock()` tự mở nhưng không báo.
- **Init trong shm**: chỉ một process được init. Dùng `O_CREAT | O_EXCL` kèm biến `ready` và chờ có hạn, hay init dưới tên tạm rồi `link()` như `sem_open()`. Process tạo chết giữa chừng thì `O_EXCL` để lại tên kẹt, còn `link()` chỉ rò object tạm.
- **Đừng xóa tên khóa** khi còn process có thể đang mở nó. Chromium chấp nhận rò khoảng 40 byte mỗi tên.
- **`flock()` thuộc open file description**: `dup` chung khóa, `open` lần hai tự chặn, process con thừa hưởng khóa nếu không có `O_CLOEXEC`.
- **DTK**: hai cờ cho một backend, một khóa 3000 ms cho file trạng thái trên ổ, một cặp khóa và cờ cho mỗi ổ của LiveScan. UI Electron dùng `ProcessSingleton` của Chromium.
- **Chromium**: khóa lúc khởi động (ProcessSingleton), khóa có cơ chế nhường (`setup.exe`), và `named_system_lock` cho ba hệ điều hành.
- **MDD**: trên Linux, `flock()` trên file khóa, làm cờ trên SMC và làm khóa giữa `mdd` và `mdd-rs`. Client Windows `mdd-windows` dùng cùng cờ `Global\MetaDefenderClientRunning` với DTK.

## 12. Nguồn tham khảo

- The Open Group, *POSIX.1-2017 (IEEE Std 1003.1-2017)*, 2018: [`pthread_mutex_init()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_destroy.html) (SYNOPSIS, init lại là undefined), [`pthread_mutex_lock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_lock.html) (`EOWNERDEAD`), [`shm_open()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/shm_open.html) (tên, `O_CREAT` và `O_EXCL`), [`shm_unlink()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/shm_unlink.html), [`sem_open()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/sem_open.html), [`sem_unlink()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/sem_unlink.html), [`sem_timedwait()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/sem_timedwait.html).
- Linux man-pages project, *Linux man-pages 5.10*, 2020, bản trong Ubuntu 22.04: [`shm_overview(7)`](https://manpages.ubuntu.com/manpages/jammy/en/man7/shm_overview.7.html), [`sem_overview(7)`](https://manpages.ubuntu.com/manpages/jammy/en/man7/sem_overview.7.html), [`shm_open(3)`](https://manpages.ubuntu.com/manpages/jammy/en/man3/shm_open.3.html), [`sem_open(3)`](https://manpages.ubuntu.com/manpages/jammy/en/man3/sem_open.3.html), [`sem_wait(3)`](https://manpages.ubuntu.com/manpages/jammy/en/man3/sem_wait.3.html), [`pthread_mutexattr_setrobust(3)`](https://manpages.ubuntu.com/manpages/jammy/en/man3/pthread_mutexattr_setrobust.3.html), [`flock(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/flock.2.html), [`open(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/open.2.html), [`link(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/link.2.html), [`unlink(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/unlink.2.html), [`fork(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/fork.2.html), [`execve(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/execve.2.html), [`proc(5)`](https://manpages.ubuntu.com/manpages/jammy/en/man5/proc.5.html) (`/proc/locks`).
- util-linux project, *util-linux 2.37.2*, 2021, bản trong Ubuntu 22.04: [`flock(1)`](https://manpages.ubuntu.com/manpages/jammy/en/man1/flock.1.html) (`-o`, `-n`, `-w`, `-E`).
- GNU Project, *GNU Bash 5.1*, 2020, bản trong Ubuntu 22.04: [`bash(1)`](https://manpages.ubuntu.com/manpages/jammy/en/man1/bash.1.html), mục EXIT STATUS.
- GNU C Library, *glibc 2.35*, 2022: [`posix/shm-directory.c`](https://github.com/bminor/glibc/blob/glibc-2.35/posix/shm-directory.c), [`include/shm-directory.h`](https://github.com/bminor/glibc/blob/glibc-2.35/include/shm-directory.h), [`rt/shm_open.c`](https://github.com/bminor/glibc/blob/glibc-2.35/rt/shm_open.c), [`sysdeps/pthread/sem_open.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/sem_open.c), [`sysdeps/pthread/sem_routines.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/sem_routines.c), [`nptl/semaphoreP.h`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/semaphoreP.h), [`nptl/sem_waitcommon.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/sem_waitcommon.c), [`sysdeps/nptl/internaltypes.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/internaltypes.h), [`sysdeps/unix/sysv/linux/bits/semaphore.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/bits/semaphore.h), [`sysdeps/nptl/futex-internal.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h), [`sysdeps/nptl/lowlevellock-futex.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock-futex.h), [`sysdeps/nptl/lowlevellock.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h), [`nptl/pthread_mutex_init.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c), [`nptl/pthread_mutex_trylock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c), [`nptl/pthread_mutex_timedlock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c), [`nptl/pthread_mutex_unlock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c), [`nptl/pthread_mutex_consistent.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_consistent.c), [`sysdeps/nptl/pthreadP.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h), [`nptl/descr.h`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/descr.h), [`sysdeps/nptl/dl-tls_init_tp.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/dl-tls_init_tp.c).
- Linux kernel, *mã nguồn v6.8*, 2024: [`fs/locks.c`](https://elixir.bootlin.com/linux/v6.8/source/fs/locks.c) (`flock_make_lock()`, `flock_locks_conflict()`, `flock_lock_inode()`, `locks_remove_file()`, `lock_get_status()`, `locks_translate_pid()`, `locks_show()`, `__show_fd_locks()`), [`fs/file_table.c`](https://elixir.bootlin.com/linux/v6.8/source/fs/file_table.c) (`fput()`, `__fput()`), [`kernel/exit.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/exit.c) (`do_exit()`, `exit_mm()`, `exit_notify()`), [`kernel/fork.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/fork.c) (`exit_mm_release()`), [`kernel/futex/core.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/core.c) (`handle_futex_death()`, `futex_cleanup()`), [`include/uapi/linux/futex.h`](https://elixir.bootlin.com/linux/v6.8/source/include/uapi/linux/futex.h), [`include/uapi/linux/limits.h`](https://elixir.bootlin.com/linux/v6.8/source/include/uapi/linux/limits.h), [`include/uapi/asm-generic/errno.h`](https://elixir.bootlin.com/linux/v6.8/source/include/uapi/asm-generic/errno.h).
- Boost, *Boost.Interprocess 1.74.0*, 2020: [`detail/workaround.hpp`](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/detail/workaround.hpp), [`sync/named_mutex.hpp`](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/sync/named_mutex.hpp), [`sync/posix/named_mutex.hpp`](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/sync/posix/named_mutex.hpp), [`sync/posix/named_semaphore.hpp`](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/sync/posix/named_semaphore.hpp), [`sync/posix/semaphore_wrapper.hpp`](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/sync/posix/semaphore_wrapper.hpp), [`permissions.hpp`](https://github.com/boostorg/interprocess/blob/boost-1.74.0/include/boost/interprocess/permissions.hpp).
- Microsoft, *Win32 documentation*, truy cập 2026: [*CreateMutexW*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw), [*OpenMutexW*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-openmutexw), [*ReleaseMutex*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-releasemutex), [*WaitForSingleObject*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject), [*Mutex Objects*](https://learn.microsoft.com/en-us/windows/win32/sync/mutex-objects), [*Kernel Object Namespaces*](https://learn.microsoft.com/en-us/windows/win32/termserv/kernel-object-namespaces), [*TerminateProcess*](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-terminateprocess), [*Terminating a Process*](https://learn.microsoft.com/en-us/windows/win32/procthread/terminating-a-process), [*SetSecurityDescriptorDacl*](https://learn.microsoft.com/en-us/windows/win32/api/securitybaseapi/nf-securitybaseapi-setsecuritydescriptordacl), [*Null DACLs and Empty DACLs*](https://learn.microsoft.com/en-us/windows/win32/secauthz/null-dacls-and-empty-dacls), [*Mandatory Integrity Control*](https://learn.microsoft.com/en-us/windows/win32/secauthz/mandatory-integrity-control), [*Object Namespaces*](https://learn.microsoft.com/en-us/windows/win32/sync/object-namespaces), [*Media Foundation Transforms*](https://learn.microsoft.com/en-us/windows/win32/medfound/media-foundation-transforms), [*Handle*](https://learn.microsoft.com/en-us/sysinternals/downloads/handle) (Sysinternals, mục Usage).
- Chromium, *mã nguồn 155.0.8059.39*, 2026: [`chrome/browser/process_singleton_win.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/browser/process_singleton_win.cc), [`chrome/browser/process_singleton_posix.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/browser/process_singleton_posix.cc), [`chrome/installer/setup/setup_singleton.h`](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/installer/setup/setup_singleton.h), [`chrome/installer/setup/setup_singleton.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/installer/setup/setup_singleton.cc), [`components/named_system_lock/README.md`](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/README.md), [`lock.h`](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock.h), [`lock_linux.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock_linux.cc), [`lock_win.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock_win.cc), [`lock_mac.mm`](https://github.com/chromium/chromium/blob/155.0.8059.39/components/named_system_lock/lock_mac.mm), [`chrome/updater/lock.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/updater/lock.cc), [`chrome/updater/prefs.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/updater/prefs.cc), [`chrome/updater/util/win_util.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/chrome/updater/util/win_util.cc), [`sandbox/win/src/app_container_base.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/win/src/app_container_base.cc), [`media/base/win/mf_initializer.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/media/base/win/mf_initializer.cc), [crbug.com/1491893](https://crbug.com/1491893).
- Electron, *mã nguồn v42.5.0*, 2026, bản mà `creator-ui/package-lock.json` của DTK ghi: [`shell/browser/api/electron_api_app.cc`](https://github.com/electron/electron/blob/v42.5.0/shell/browser/api/electron_api_app.cc) (`RequestSingleInstanceLock`), [`patches/chromium/process_singleton.patch`](https://github.com/electron/electron/blob/v42.5.0/patches/chromium/process_singleton.patch).
- OPSWAT, *MetaDefender Drive Toolkit*, mã nguồn repo `mdd-drive-toolkit` commit `3e31b22c`, 2026: `NewMetaDefender-Drive-Creator/main.cpp`, `NewMetaDefender-Drive-Creator/utils.cpp`, `NewMetaDefender-Drive-Creator/NewMetaDefender-Drive-Creator.vcxproj`, `MetaDefenderDriveLiveScan/main.cpp`, `MetaDefenderDriveLiveScan/named_mutex_lock.h`, `MetaDefenderDriveLiveScan/ignition_runner.cpp`, `MetaDefenderDriveLiveScan/ignition_runner.h`, `MetaDefenderDriveLiveScan/drive_root.h`, `MetaDefenderDriveLiveScan/MetaDefenderDriveLiveScan.vcxproj`, `creator-ui/public/electron.js`, `creator-ui/package.json`. Bản chép nguyên văn, cả file, nằm trong [`code/dtk/`](code/dtk/), giữ đường dẫn trong repo. Riêng giá trị của `OTP_SECRET_KEY` trong `utils.cpp` đã được che. Lệnh grep ở mục 5 chạy trên commit này.
- OPSWAT, *MetaDefender Drive*, mã nguồn umbrella `mdd-drive-root` commit `82281aa6`, 2026: submodule `mdd-drive-backend` (`ff786371`): `settings/settings_v2.h`, `rust/crates/mdd-kernel/src/settings_file.rs`, `rust/crates/mdd-kernel/src/file_lock.rs`, `rust/mdd-rs.cmake`, `rust/packaging/mdd-run.sh`. Submodule `mdd-drive-smc` (`cd41afab`): `backend/scripts/common.sh`, `backend/scripts/genspp.sh`, `backend/scripts/otg-start.sh`, `backend/scripts/SecurityStorage/mount.sh`. Submodule `mdd-windows` (`bfdb916e`, 2022): `gui/MainApp.h`, `gui/MainApp.cpp`. Bản chép nguyên văn nằm trong [`code/mdd/`](code/mdd/), giữ đường dẫn trong repo. Lệnh grep ở mục 7 chạy trên mọi submodule ở commit umbrella này.
