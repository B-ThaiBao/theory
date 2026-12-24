# Job Objects (Windows)

> Note này là bản đối chiếu của [cgroup.md](../../linux/cgroup/cgroup.md). Hai hệ điều hành giải **cùng một bài toán** — *"gom nhiều process lại rồi tính sổ tài nguyên cho cả nhóm"* — nhưng bằng hai triết lý khác nhau. Đọc song song sẽ thấy rõ vì sao Linux chọn filesystem còn Windows chọn kernel object, và vì sao Windows **không giết** process khi vượt limit.

## 1. Ý chính cần nắm

**Job Object** là một **kernel object** của Windows dùng để gom nhiều process thành một nhóm, rồi áp giới hạn và đo đạc tài nguyên cho **cả nhóm**: memory, CPU, disk I/O, số process...

> cgroup là **thư mục** bạn bỏ process vào. Job Object là **cái túi có tay cầm (handle)** bạn nhét process vào. Buông tay cầm ra thì — nếu bạn muốn — cả túi bị đốt sạch.

Ba điều quan trọng nhất:

- **Là gì**: kernel object có handle, tạo bằng `CreateJobObject()`, nhét process vào bằng `AssignProcessToJobObject()`. Không có giao diện file, **toàn bộ qua Win32 API**.
- **Để làm gì**: đặt trần tài nguyên (`JobMemoryLimit`, `CpuRate`, `MaxBandwidth`, `ActiveProcessLimit`), **và** — quan trọng không kém — **đảm bảo dọn sạch cây process** khi tiến trình cha chết.
- **Khác cgroup chỗ nào**: vượt limit memory thì Windows làm **cấp phát thất bại**, không giết process. Và có **lối thoát hợp pháp** (breakaway) mà cgroup không có.

```text
   CreateJobObject()  ──►  HANDLE hJob
                              │
                    AssignProcessToJobObject()
                              │
                    ┌─────────┴─────────┐
                    │   Job Object      │
                    │  ┌─────────────┐  │
                    │  │ process A   │  │   JobMemoryLimit  = 2 GB
                    │  │ process B   │  │   CpuRate         = 25%
                    │  │ process C   │  │   ActiveProcess   = 50
                    │  └─────────────┘  │
                    └───────────────────┘
```

## 2. Bài toán quản lý nhóm process

Windows không có cây process thật: cha chết thì con vẫn chạy. Trên Linux, quan hệ cha–con có ý nghĩa: có `prctl(PR_SET_PDEATHSIG)`, có process group, có session, có `kill(-pgid)`.

**Windows thì không.** Đây là điều làm nhiều người từ Unix sang bị sốc:

```text
Process cha tạo con  ->  ghi lại ProcessId của cha vào con
Cha chết             ->  con VẪN CHẠY, không ai báo
                     ->  con thành mồ côi, "cha" của nó có thể là
                         một process hoàn toàn khác đã tái sử dụng PID đó
```

Không có tín hiệu, không có process group để giết theo cụm. `TerminateProcess()` lên cha **không** đụng gì tới con.

Hệ quả thực tế rất đau:

- Build tool crash → để lại một đống compiler mồ côi ăn RAM
- Test runner bị kill → server con vẫn giữ cổng, lần chạy sau fail
- Ứng dụng crash → process con chạy nền mãi mãi

**Và cũng như Linux, giới hạn per-process là không đủ:**

```text
Đặt trần 2 GB cho từng process
   -> 10 process con x 2 GB = 20 GB   -> máy chết
```

Job Object sinh ra để giải **cả hai** vấn đề bằng một khái niệm duy nhất: **cái nhóm có danh tính**.

## 3. Định nghĩa

Một kernel object bình thường như file hay mutex — có handle, có security descriptor, đếm tham chiếu, có thể đặt tên.

```cpp
// Job vô danh — chỉ process này (và con cháu kế thừa handle) thấy
HANDLE hJob = CreateJobObject(NULL, NULL);

// Job có tên — process khác mở được bằng OpenJobObject
HANDLE hJob = CreateJobObject(NULL, L"Global\\MyScannerJob");

// Nhét một process đang chạy vào
AssignProcessToJobObject(hJob, hProcess);

// Kiểm tra một process có nằm trong job nào không
BOOL inJob = FALSE;
IsProcessInJob(hProcess, NULL, &inJob);   // NULL = "job bất kỳ"
```

`AssignProcessToJobObject` cần quyền `PROCESS_SET_QUOTA` và `PROCESS_TERMINATE` trên process đích.

**Con tự động vào cùng job.** Process tạo ra bởi thành viên của job sẽ kế thừa job đó — giống hệt cgroup. Khác biệt nằm ở chỗ Windows cho phép **cố tình thoát ra** (mục 5).

## 4. `KILL_ON_JOB_CLOSE`

Đây là lý do phổ biến nhất người ta dùng Job Object, và là thứ **cgroup không có bản tương đương tự động**.

```cpp
JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = { 0 };
jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
```

Ý nghĩa: **khi handle cuối cùng của job bị đóng, kernel giết sạch mọi process trong job.**

Điểm mấu chốt là *"handle cuối cùng bị đóng"* — chuyện này xảy ra **kể cả khi process cha crash**, vì kernel luôn đóng mọi handle của một process khi nó chết. Nghĩa là:

```text
Cha thoát bình thường  -> handle đóng -> con bị giết  ✓
Cha bị TerminateProcess -> handle đóng -> con bị giết  ✓
Cha crash / access violation -> handle đóng -> con bị giết  ✓
Máy mất điện -> ... thì thôi vậy
```

Đây là cách **duy nhất đáng tin** trên Windows để đảm bảo không sót process mồ côi.

**Hai chi tiết bắt buộc phải đúng:**

**a) Chặn kế thừa handle.** Nếu handle job được kế thừa sang process con, thì con cũng giữ một tham chiếu → cha chết nhưng handle **chưa** về 0 → không giết ai cả:

```cpp
SetHandleInformation(hJob, HANDLE_FLAG_INHERIT, 0);
```

**b) Tránh race lúc tạo process.** Giữa `CreateProcess()` và `AssignProcessToJobObject()` có một khe hở — con có thể kịp sinh cháu, và đám cháu đó **không** vào job. Cách chuẩn:

```cpp
CreateProcess(..., CREATE_SUSPENDED, ...);   // 1. tạo nhưng đóng băng
AssignProcessToJobObject(hJob, pi.hProcess); // 2. nhét vào job
ResumeThread(pi.hThread);                    // 3. mới cho chạy
```

## 5. Breakaway

Breakaway cho process con thoát khỏi job, điều cgroup không có. cgroup thì không trốn được, đó là điểm mạnh nhất của nó. Job Object thì **có cơ chế thoát chính thức**:

| Cờ | Hành vi |
|---|---|
| *(mặc định)* | Con **luôn** ở trong job. Không thoát được |
| `JOB_OBJECT_LIMIT_BREAKAWAY_OK` | Con thoát được **nếu** tạo với cờ `CREATE_BREAKAWAY_FROM_JOB` |
| `JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK` | Con **tự động** thoát, không cần cờ gì |

> **Lưu ý bảo mật:** nếu dùng job làm ranh giới cách ly, **đừng bật hai cờ này**. Mặc định đã an toàn. `SILENT_BREAKAWAY` đặc biệt nguy hiểm vì nó âm thầm — process con ra khỏi mọi giới hạn mà không có dấu hiệu gì.

**Nested job (từ Windows 8 / Server 2012):** trước đó một process chỉ ở được **một** job — gán vào job thứ hai là fail thẳng. Từ Win8 job lồng nhau được, và giới hạn thực tế là **giao của cả chuỗi** — giống hệt quy tắc "con không vượt cha" của cgroup.

## 6. Giới hạn memory

Ngữ nghĩa của giới hạn memory là chỗ Job Object khác cgroup nhiều nhất.

```cpp
JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = { 0 };
jeli.BasicLimitInformation.LimitFlags =
    JOB_OBJECT_LIMIT_JOB_MEMORY | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
jeli.JobMemoryLimit     = 2ULL * 1024 * 1024 * 1024;  // cả nhóm: 2 GB
jeli.ProcessMemoryLimit =  512ULL * 1024 * 1024;      // MỖI process: 512 MB
SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
```

Windows cho **hai** trần cùng lúc — trần nhóm và trần từng process. cgroup chỉ có trần nhóm (`memory.max`); muốn giới hạn từng process phải tạo cgroup con riêng cho mỗi đứa.

### Hành vi khi vượt limit

Khác hẳn Linux, vượt `JobMemoryLimit` thì cấp phát thất bại và không ai bị giết.

```text
cgroup  memory.max vượt:
   -> kernel reclaim -> không đủ -> OOM KILLER giết process
   -> có log rõ ràng, có memory.events đếm

Job    JobMemoryLimit vượt:
   -> VirtualAlloc / malloc / new  TRẢ VỀ NULL
   -> KHÔNG ai bị giết
```

Nghe thì Windows "lịch sự" hơn, nhưng thực tế **thường tệ hơn cho việc chẩn đoán**:

- Ứng dụng không kiểm tra `malloc` trả về NULL → crash ở một chỗ hoàn toàn khác, stack trace vô nghĩa
- C++ `new` ném `std::bad_alloc` → nếu không ai bắt thì `std::terminate`
- Không có dòng log kiểu "OOM killed PID 1234" để mà lần ra

> Trước khi đặt `JobMemoryLimit` cho một ứng dụng, hãy chắc nó **xử lý được cấp phát thất bại**. Nếu không, bạn đang đổi một lỗi dễ chẩn đoán lấy một lỗi khó chẩn đoán.

### Commit và resident

`JobMemoryLimit` giới hạn **committed memory** (bộ nhớ ảo đã cam kết), không phải bộ nhớ vật lý đang dùng. Còn `memory.max` của cgroup tính **page thật sự đang chiếm**. Hai đại lượng khác nhau — đừng bê thẳng con số từ Linux sang.

Muốn giới hạn theo working set (gần với resident hơn):

```cpp
jeli.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_WORKINGSET;
jeli.BasicLimitInformation.MinimumWorkingSetSize = 16 * 1024 * 1024;
jeli.BasicLimitInformation.MaximumWorkingSetSize = 256 * 1024 * 1024;
```

## 7. Giới hạn CPU

Có từ **Windows 8 / Server 2012**. Ba chế độ, dùng chung một struct:

```cpp
JOBOBJECT_CPU_RATE_CONTROL_INFORMATION cpu = { 0 };

// (a) Trần cứng — 25%, dù máy có rảnh cũng không vượt
cpu.ControlFlags = JOB_OBJECT_CPU_RATE_CONTROL_ENABLE
                 | JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP;
cpu.CpuRate = 2500;        // đơn vị 1/100 phần trăm -> 10000 = 100%

// (b) Trọng số — tương đối, chỉ có tác dụng khi tranh chấp
cpu.ControlFlags = JOB_OBJECT_CPU_RATE_CONTROL_ENABLE
                 | JOB_OBJECT_CPU_RATE_CONTROL_WEIGHT_BASED;
cpu.Weight = 3;            // thang 1..9, mặc định 5

// (c) Khoảng min–max — đảm bảo sàn, chặn trần
cpu.ControlFlags = JOB_OBJECT_CPU_RATE_CONTROL_ENABLE
                 | JOB_OBJECT_CPU_RATE_CONTROL_MIN_MAX_RATE;
cpu.MinRate = 1000;        // 10%
cpu.MaxRate = 5000;        // 50%

SetInformationJobObject(hJob, JobObjectCpuRateControlInformation, &cpu, sizeof(cpu));
```

Đối chiếu với cgroup:

| Job Object | cgroup v2 | Ghi chú |
|---|---|---|
| `CpuRate` + `HARD_CAP` | `cpu.max` | Trần tuyệt đối |
| `Weight` (1..9) | `cpu.weight` (1..10000) | Thang Windows **thô hơn nhiều** |
| `MinRate` / `MaxRate` | *(không có tương đương trực tiếp)* | Windows có "sàn đảm bảo", cgroup thì không |

`WEIGHT_BASED` và `HARD_CAP` **loại trừ nhau** — chọn một.

> Thang `Weight` chỉ có 9 nấc, so với 10000 nấc của `cpu.weight`. Nếu cần chia CPU tinh vi giữa nhiều nhóm, Windows sẽ bó tay sớm hơn Linux.

## 8. Giới hạn I/O

Có từ **Windows 10 1607 / Server 2016**. Dùng **hàm riêng**, không phải `SetInformationJobObject`:

```cpp
JOBOBJECT_IO_RATE_CONTROL_INFORMATION io = { 0 };
io.ControlFlags    = JOB_OBJECT_IO_RATE_CONTROL_ENABLE;
io.MaxIops         = 1000;
io.MaxBandwidth    = 50LL * 1024 * 1024;   // 50 MB/s
io.ReservationIops = 100;                  // sàn đảm bảo
io.VolumeName      = L"C:";                // BẮT BUỘC — theo từng volume

SetIoRateControlInformationJobObject(hJob, &io);   // <- hàm khác!
```

Ba điểm dễ vấp:

- **Tên hàm khác** — `SetIoRateControlInformationJobObject`, không đi qua `SetInformationJobObject` như mọi thứ khác.
- **Phải chỉ định volume.** Giới hạn áp theo từng ổ, không phải toàn hệ thống. Nhiều ổ thì gọi nhiều lần.
- **`ReservationIops` là thứ cgroup không có** — nó *đảm bảo sàn*, trong khi cgroup chỉ có `io.latency` (bảo vệ theo độ trễ) và `io.max` (chặn trần).

Về mặt writeback, Windows không có "vấn đề gán nhầm cgroup cho buffered write" như Linux từng gặp ở v1 — cache manager của Windows theo dõi chủ sở hữu ngay từ đầu.

## 9. Các giới hạn khác

```cpp
JOBOBJECT_BASIC_LIMIT_INFORMATION &b = jeli.BasicLimitInformation;

b.LimitFlags = JOB_OBJECT_LIMIT_ACTIVE_PROCESS       // số process tối đa
             | JOB_OBJECT_LIMIT_AFFINITY             // ghim vào CPU nào
             | JOB_OBJECT_LIMIT_PRIORITY_CLASS       // độ ưu tiên
             | JOB_OBJECT_LIMIT_JOB_TIME             // tổng CPU time cho cả job
             | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;

b.ActiveProcessLimit = 50;                 // ~ pids.max
b.Affinity           = 0x0F;               // ~ cpuset.cpus (core 0-3)
b.PriorityClass      = BELOW_NORMAL_PRIORITY_CLASS;
b.PerJobUserTimeLimit.QuadPart = 60LL * 10'000'000;   // 60 giây, đơn vị 100ns
```

Hết `PerJobUserTimeLimit` thì mọi process trong job bị **giết** — đây là một trong số ít trường hợp Windows giết process vì vượt limit.

**UI restrictions** — thứ cgroup hoàn toàn không có:

```cpp
JOBOBJECT_BASIC_UI_RESTRICTIONS ui = { 0 };
ui.UIRestrictionsClass = JOB_OBJECT_UILIMIT_READCLIPBOARD
                       | JOB_OBJECT_UILIMIT_WRITECLIPBOARD
                       | JOB_OBJECT_UILIMIT_EXITWINDOWS      // cấm tắt máy
                       | JOB_OBJECT_UILIMIT_DESKTOP;
SetInformationJobObject(hJob, JobObjectBasicUIRestrictions, &ui, sizeof(ui));
```

Vì Windows gắn liền với GUI nên job object quản luôn cả quyền truy cập desktop, clipboard, và quyền tắt máy. Đây là mảng cgroup không đụng tới.

## 10. Đo đạc

```cpp
JOBOBJECT_BASIC_AND_IO_ACCOUNTING_INFORMATION acc = { 0 };
QueryInformationJobObject(hJob, JobObjectBasicAndIoAccountingInformation,
                          &acc, sizeof(acc), NULL);

acc.BasicInfo.TotalUserTime;              // tổng CPU user của CẢ nhóm
acc.BasicInfo.TotalKernelTime;
acc.BasicInfo.TotalPageFaultCount;
acc.BasicInfo.TotalProcesses;             // đã từng có bao nhiêu
acc.BasicInfo.ActiveProcesses;            // đang còn bao nhiêu
acc.BasicInfo.TotalTerminatedProcesses;

acc.IoInfo.ReadOperationCount;            // ~ io.stat
acc.IoInfo.WriteTransferCount;
```

Lấy đỉnh memory đã dùng:

```cpp
JOBOBJECT_EXTENDED_LIMIT_INFORMATION q = { 0 };
QueryInformationJobObject(hJob, JobObjectExtendedLimitInformation, &q, sizeof(q), NULL);
q.PeakJobMemoryUsed;        // hữu ích để chỉnh limit cho đúng
q.PeakProcessMemoryUsed;
```

> **Windows không có gì tương đương PSI.** Không có con số "phần trăm thời gian bị đình trệ vì thiếu RAM/đĩa". Muốn biết nút thắt ở đâu phải dựa vào PerfMon counter và ETW — gián tiếp hơn nhiều. Đây là khoảng cách thật sự so với Linux khi cần chẩn đoán.

## 11. Thông báo sự kiện

Job Object báo sự kiện bất đồng bộ, hơn hẳn polling. Gắn job vào một **IO completion port** để nhận sự kiện thay vì phải hỏi vòng:

```cpp
HANDLE hPort = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1);

JOBOBJECT_ASSOCIATE_COMPLETION_PORT assoc = { 0 };
assoc.CompletionKey  = hJob;
assoc.CompletionPort = hPort;
SetInformationJobObject(hJob, JobObjectAssociateCompletionPortInformation,
                        &assoc, sizeof(assoc));

DWORD msg; ULONG_PTR key; LPOVERLAPPED ov;
GetQueuedCompletionStatus(hPort, &msg, &key, &ov, INFINITE);
```

Các thông điệp hay dùng:

| Thông điệp | Khi nào |
|---|---|
| `JOB_OBJECT_MSG_NEW_PROCESS` | Có process mới vào job |
| `JOB_OBJECT_MSG_EXIT_PROCESS` | Process thoát bình thường |
| `JOB_OBJECT_MSG_ABNORMAL_EXIT_PROCESS` | Process crash |
| `JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO` | Job đã rỗng — job xong việc |
| `JOB_OBJECT_MSG_JOB_MEMORY_LIMIT` | **Chạm trần memory của nhóm** |
| `JOB_OBJECT_MSG_PROCESS_MEMORY_LIMIT` | Chạm trần memory của một process |
| `JOB_OBJECT_MSG_END_OF_JOB_TIME` | Hết CPU time |

Đây là mảng Windows **làm tốt hơn** Linux. Bên cgroup muốn tương đương phải poll `memory.events` hoặc dựng PSI trigger — đều lằng nhằng hơn.

## 12. So sánh tổng hợp với cgroup

| | cgroup v2 (Linux) | Job Object (Windows) |
|---|---|---|
| Giao diện | **Filesystem** — `echo`/`cat` script được | **Chỉ Win32 API** |
| Tạo nhóm | `mkdir` | `CreateJobObject()` |
| Thêm process | Ghi PID vào `cgroup.procs` | `AssignProcessToJobObject()` |
| Vòng đời nhóm | Thủ công (`rmdir`) | **Theo handle** — tự dọn |
| Tự giết khi cha chết | Không có | **`KILL_ON_JOB_CLOSE`** ✓ |
| Trốn ra được? | **Không** | Có, nếu bật breakaway |
| Vượt trần memory | **OOM kill** | **Cấp phát trả về NULL** |
| Đơn vị memory | Resident / đã charge | **Committed** |
| Trần per-process | Không (phải tạo cgroup con) | **Có** (`ProcessMemoryLimit`) |
| Thang CPU weight | 1..10000 | **1..9** |
| Sàn đảm bảo | `memory.min` / `memory.low` | `ReservationIops`, `MinRate` |
| Chỉ số áp lực | **PSI** ✓ | Không có |
| Sự kiện | Poll `memory.events` | **Completion port** ✓ |
| Hạn chế UI | Không | **Có** ✓ |
| Phân cấp | Từ đầu | Từ Win8 (nested jobs) |

Tóm gọn thế mạnh mỗi bên:

```text
Linux mạnh hơn ở:  quan sát (PSI), độ tinh vi (weight 10000 nấc),
                   scripting (filesystem), không thể trốn thoát

Windows mạnh hơn ở: dọn dẹp tự động (KILL_ON_JOB_CLOSE),
                    thông báo bất đồng bộ, trần per-process,
                    sàn đảm bảo (reservation), kiểm soát UI
```

## 13. Silo và Windows Container

Giống như Linux cần **cgroup + namespace** để làm container, Windows cần **Job Object + Silo**.

**Silo là một Job Object được nâng cấp** thêm khả năng ảo hóa namespace:

| Loại | Ảo hóa gì | Dùng cho |
|---|---|---|
| **Application Silo** | Registry, filesystem (một phần) | MSIX / Desktop Bridge |
| **Server Silo** | Object namespace, registry, filesystem, network, session | **Windows Container** |

```text
Linux:    cgroup     (tài nguyên)  +  namespace  (tầm nhìn)  =  container
Windows:  Job Object (tài nguyên)  +  Silo       (tầm nhìn)  =  container
                    └────────── Silo bao gồm luôn cả job ──────────┘
```

Khác biệt kiến trúc: bên Linux hai thứ **hoàn toàn độc lập** (dùng cgroup không cần namespace và ngược lại). Bên Windows, silo **được xây trên** job object — nó *là* một job object có thêm cờ. Ràng buộc chặt hơn.

## 14. Các cơ chế khác của Windows

| Cơ chế | Trạng thái |
|---|---|
| **WSRM** (Windows System Resource Manager) | **Đã chết.** Deprecated ở Server 2012, gỡ hẳn sau 2012 R2. Đừng dùng |
| **Memory Partitions** | `NtCreatePartition`, Win10 1607+. Phân vùng RAM vật lý. Container dùng, tài liệu công khai rất ít |
| **EcoQoS** | `SetProcessInformation` + `ProcessPowerThrottling`. Hạ tần số CPU tiết kiệm điện. **Per-process**, không phải nhóm |
| **Hyper-V isolation** | Cách ly bằng VM thật. Mạnh hơn nhưng nặng hơn nhiều |
| **WSL2** | Là VM chạy kernel Linux thật → **có cgroup v2 đầy đủ** bên trong |

## 15. Công cụ quan sát

Đây là điểm yếu rõ rệt so với Linux — **không có lệnh CLI dựng sẵn nào** để tạo hay xem job object.

| Việc | Linux | Windows |
|---|---|---|
| Xem cây nhóm | `systemd-cgls` | **Process Explorer** (Sysinternals), tab *Job* |
| Xem tài nguyên | `systemd-cgtop` | Process Explorer / PerfMon |
| Process này ở nhóm nào | `cat /proc/PID/cgroup` | `IsProcessInJob()`, hoặc Process Explorer |
| Tạo nhóm ad-hoc | `systemd-run --scope -p ...` | **Không có** — phải viết code |
| Script hóa | Shell thoải mái | PowerShell + P/Invoke, hoặc C++ |

Trong Process Explorer, process thuộc một job được **tô màu nâu**, và menu chuột phải có mục xem chi tiết job cùng các limit đang áp.

## 16. Sai lầm thường gặp

- **Quên `SetHandleInformation(hJob, HANDLE_FLAG_INHERIT, 0)`.** Con kế thừa handle job → cha chết mà handle chưa về 0 → `KILL_ON_JOB_CLOSE` không kích hoạt. Bug này rất hay gặp và rất khó nhìn ra.
- **Không dùng `CREATE_SUSPENDED` khi tạo process.** Khe hở giữa `CreateProcess` và `AssignProcessToJobObject` đủ để con sinh cháu — đám cháu đó thoát khỏi job.
- **Tưởng vượt `JobMemoryLimit` thì process bị giết.** Không — cấp phát chỉ trả về NULL. Ứng dụng không kiểm tra sẽ crash ở chỗ khác, khó lần ra.
- **Bê thẳng con số memory từ cấu hình Linux sang.** `JobMemoryLimit` tính **commit**, `memory.max` tính **resident**. Hai đại lượng khác nhau.
- **Bật `SILENT_BREAKAWAY_OK` mà không hiểu hệ quả.** Process con âm thầm ra khỏi mọi giới hạn, không dấu vết.
- **Dùng CPU/IO rate control trên hệ điều hành quá cũ.** CPU rate cần Win8+, IO rate cần Win10 1607+. Kiểm tra baseline trước.
- **Gọi `SetInformationJobObject` cho IO rate.** Sai hàm — phải là `SetIoRateControlInformationJobObject`.
- **Quên `VolumeName` khi đặt IO limit.** Giới hạn áp theo từng volume, không có mặc định toàn hệ thống.
- **Giả định một process chỉ ở một job.** Đúng với Windows 7 trở về trước; từ Win8 job lồng nhau được.
- **Tìm PSI trên Windows.** Không có. Đừng mất thời gian.

## 17. Tóm tắt nhanh (cheat sheet)

- **Là gì**: kernel object gom process, đặt limit cho cả nhóm. `CreateJobObject()` → `AssignProcessToJobObject()` → `SetInformationJobObject()`.
- **Lý do tồn tại số một**: Windows **không có** cây process thật — cha chết con vẫn sống. `KILL_ON_JOB_CLOSE` là cách đáng tin duy nhất để dọn sạch.
- **Hai chi tiết bắt buộc**: tắt kế thừa handle, và tạo process với `CREATE_SUSPENDED` rồi mới assign.
- **Memory**: `JobMemoryLimit` (nhóm) + `ProcessMemoryLimit` (từng process). Tính theo **commit**. Vượt thì **cấp phát fail**, không kill.
- **CPU**: `CpuRate` (trần cứng) / `Weight` (1..9) / `MinRate`–`MaxRate` (sàn + trần). Win8+.
- **I/O**: `SetIoRateControlInformationJobObject`, phải chỉ định volume. Win10 1607+.
- **Breakaway**: mặc định không thoát được; đừng bật `SILENT_BREAKAWAY_OK` nếu cần cách ly.
- **Sự kiện**: gắn completion port — bất đồng bộ, tốt hơn polling của cgroup.
- **Không có PSI.** Đây là khoảng cách lớn nhất so với Linux khi chẩn đoán.
- **Container**: Job Object + Silo. Silo *là* job object có thêm ảo hóa namespace.
- **Quan sát**: Process Explorer, tab *Job*. Không có CLI dựng sẵn.

## 18. Nguồn tham khảo

- Microsoft Learn — [*Job Objects*](https://learn.microsoft.com/en-us/windows/win32/procthread/job-objects) — tổng quan chính thức, đọc trước tiên.
- Microsoft Learn — [`JOBOBJECT_EXTENDED_LIMIT_INFORMATION`](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-jobobject_extended_limit_information), [`JOBOBJECT_BASIC_LIMIT_INFORMATION`](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-jobobject_basic_limit_information) — bảng đầy đủ mọi `LimitFlags`.
- Microsoft Learn — [`JOBOBJECT_CPU_RATE_CONTROL_INFORMATION`](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-jobobject_cpu_rate_control_information) — ba chế độ CPU và các cờ loại trừ nhau.
- Microsoft Learn — [`SetIoRateControlInformationJobObject`](https://learn.microsoft.com/en-us/windows/win32/api/jobapi2/nf-jobapi2-setioratecontrolinformationjobobject) — API giới hạn I/O.
- Microsoft Learn — [*Nested Jobs*](https://learn.microsoft.com/en-us/windows/win32/procthread/nested-jobs) — quy tắc lồng nhau và cách limit được giao nhau.
- Russinovich, Solomon, Ionescu — *Windows Internals, 7th ed., Part 1*, chương "Processes and Jobs" — mô tả sâu nhất về cài đặt bên trong, kể cả silo.
- Microsoft Learn — [*Windows Container Isolation Modes*](https://learn.microsoft.com/en-us/virtualization/windowscontainers/manage-containers/hyperv-container) — silo so với Hyper-V isolation.
- Chen, Raymond — [*The Old New Thing*](https://devblogs.microsoft.com/oldnewthing/) — nhiều bài giải thích vì sao Windows không có quan hệ cha–con như Unix, và các bẫy quanh job object.
