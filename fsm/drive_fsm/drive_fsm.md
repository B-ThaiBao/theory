# DriveFSM (FSM của MetaDefender Drive)

Phân tích chi tiết cỗ máy trạng thái của MD Drive. Phần lý thuyết chung ở [`../fsm.md`](../fsm.md); file này chỉ nói về cài đặt cụ thể.

**Snapshot code:** nhánh `v4.4.8`, commit `8fc218fb`. Bản sao source đặt trong [`code/`](code/), giữ nguyên cấu trúc thư mục của `mdd-drive-backend/`.

## Mục lục

1. [Bản đồ file](#1-bản-đồ-file)
2. [Kiến trúc hai tầng](#2-kiến-trúc-hai-tầng)
3. [Năm lớp nền trong FSM.h](#3-năm-lớp-nền-trong-fsmh)
4. [Vòng đời khởi tạo](#4-vòng-đời-khởi-tạo)
5. [Bảng chuyển tiếp đầy đủ](#5-bảng-chuyển-tiếp-đầy-đủ)
6. [Ba overload của Request<T>](#6-ba-overload-của-requestt)
7. [Chuyển tiếp có điều kiện qua hậu tố output](#7-chuyển-tiếp-có-điều-kiện-qua-hậu-tố-output)
8. [So khớp tiền tố và hai kiểu khớp nhầm](#8-so-khớp-tiền-tố-và-hai-kiểu-khớp-nhầm)
9. [Self-request và cơ chế reader-writer](#9-self-request-và-cơ-chế-reader-writer)
10. [Observer và exit action](#10-observer-và-exit-action)
11. [EventHandlerState](#11-eventhandlerstate)
12. [Trace đầu-cuối của một lần transfer](#12-trace-đầu-cuối-của-một-lần-transfer)
13. [Mô hình luồng](#13-mô-hình-luồng)
14. [Phát hiện](#14-phát-hiện)
15. [Đề xuất cải tiến](#15-đề-xuất-cải-tiến)
16. [So chiếu với lý thuyết](#16-so-chiếu-với-lý-thuyết)

## 1. Bản đồ file

| File | Vai trò | Dòng |
|---|---|---|
| [`code/FSM/FSM.h`](code/FSM/FSM.h) | Engine: `State`, `Event`, `FSM`, `EventHandlerState`, observer | 180 |
| [`code/FSM/FSM.cpp`](code/FSM/FSM.cpp) | Cài đặt engine | 84 |
| [`code/FSM/DriveFSM.h`](code/FSM/DriveFSM.h) | Singleton, ba overload `Request<T>`, hằng tên event | 149 |
| [`code/FSM/DriveFSM.cpp`](code/FSM/DriveFSM.cpp) | **Bảng chuyển tiếp** + đăng ký observer | 113 |
| [`code/FSM/transfer_file_observer.h`](code/FSM/transfer_file_observer.h) | Ba observer quản vòng đời tài nguyên | 96 |
| [`code/FSM/transfer_file_observer.cpp`](code/FSM/transfer_file_observer.cpp) | Dựng đối tượng transfer/restore | 177 |

Call-site tiêu biểu (copy kèm để đọc đối chiếu):

| File | Chứa gì |
|---|---|
| [`code/MddCoreApi/TransferApi_impl.h`](code/MddCoreApi/TransferApi_impl.h) | Toàn bộ luồng transfer, 15 call-site |
| [`code/TransferFiles/transfer_process_v2.h`](code/TransferFiles/transfer_process_v2.h) | `ProcessFork` — fan-out 5 worker, vòng lặp self-request |
| [`code/RestorationFiles/restoration_process.cpp`](code/RestorationFiles/restoration_process.cpp) | Vòng lặp self-request của restore |
| [`code/VaultDeputy/deputy_process.h`](code/VaultDeputy/deputy_process.h) | Vòng lặp self-request của vault deputy |
| [`code/MddCoreApi/RestorationApi_impl.h`](code/MddCoreApi/RestorationApi_impl.h) | Luồng restore |

Call-site **không** copy vì file quá lớn: `MddCoreApi/mdd.cpp` (license, forensic, RW check, `Init`), `MddCoreApi/ScanApi_impl.h` (scan), `MddCoreApi/EngineApi_impl.h` (engine update), `Upgrade.cpp`, `ScanFileProcess.cpp`.

## 2. Kiến trúc hai tầng

```mermaid
flowchart BT
    C["67 call-site<br/><small>MddCoreApi/ · TransferFiles/<br/>RestorationFiles/ · VaultDeputy/</small>"]
    D["DriveFSM.h / DriveFSM.cpp<br/><small>19 state + bảng chuyển tiếp + 3 observer</small>"]
    F["FSM.h / FSM.cpp<br/><small>engine thuần, không biết gì về MD Drive</small>"]

    C -- "chỉ thấy Request&lt;T&gt;(), Init(), CurrentState()" --> D
    D -- "private inheritance" --> F
```

Kế thừa là `class DriveFSM : private FSM` ([DriveFSM.h:25](code/FSM/DriveFSM.h)). Private nên phần còn lại của code **không sửa được bảng trạng thái** — chỉ gọi được `Request<T>`, `Init`, `CurrentState`. Đây là quyết định tốt: đồ thị chỉ có một nơi định nghĩa.

Singleton, khởi tạo một lần tại `MddCoreApi/mdd.cpp:1989` (`DriveFSM::Instance().Init()`).

## 3. Năm lớp nền trong `FSM.h`

Hai chi tiết không đọc ra được từ sơ đồ: `FSM::Init()` **luôn** tạo sẵn một state tên `"START"` trước khi nạp bảng, và cặp `FSMSubscriber`/`FSMRequestObserver` chính là cơ chế **exit action** của máy (mục 10).

```mermaid
classDiagram
    class FSM {
        -_states : list
        -_current : State
        -_lock : mutex
        -_counter : atomic_int
        -_requestObserver : FSMRequestObserver
        +Init()
        +Current() State
        #Request~T~(name, handler, output) bool
        #RegisterObserver(FSMSubscriber)
    }
    class DriveFSM {
        <<singleton>>
        +Instance()$ DriveFSM
        +Init()
        +CurrentState() string
        +Request~void~(name, handler) bool
        +Request~bool~(name, handler) bool
        +Request~T~(name, handler, output) bool
        #CreateBaseStates() Json_object
        #CreateEvents()
    }
    class FSMRequestObserver {
        -_subscribers : list
        +RegisterObserver(FSMSubscriber)
        +DeregisterObserver(FSMSubscriber)
        +ChangeState(State)
    }
    class FSMSubscriber {
        <<abstract>>
        -_states : list
        +AddState(State)
        +Notify(State)*
        #IsSubscribed(State) bool
    }
    class MediaMonitoringObserver {
        -_mediaMonitor : MonitoringManager
        +Notify(State)
        +MediaMonitorIns()
    }
    class TransferFileObserver {
        -_transferFile : TransferLocalFileV2
        +Notify(State)
        +TransferToUsb(Message) bool
        +TransferToVault(Message) bool
    }
    class RestorationObserver {
        -_restoreFiles : RestorationFiles
        +Notify(State)
        +RestorationIns()
    }

    FSM <|-- DriveFSM : private inheritance
    FSM *-- FSMRequestObserver : owns
    FSMRequestObserver ..> FSMSubscriber : Notify newState
    FSMSubscriber <|-- MediaMonitoringObserver
    FSMSubscriber <|-- TransferFileObserver
    FSMSubscriber <|-- RestorationObserver
```

```mermaid
classDiagram
    class FSM {
        -_states : list
        -_current : State
    }
    class State {
        -_name : string
        -_events : map~string, Event~
        +GetName() string
        +AddEvent(name, Event)
        +Request(name) Event
        +ValidRequest(name) bool
        +IsSelfRequest(name) bool
    }
    class Event {
        -_state : State
        +GetState() State
    }
    class EventHandlerState {
        -_handlers : map~string, function~
        +AddHandler(name, fn)
        +ValidRequest(name) bool
    }

    FSM o-- State : 19 state
    State *-- Event : owns, xoa trong destructor
    Event --> State : tro toi state dich
    State <|-- EventHandlerState : 3 state co handler
```

> `EventHandlerState::ValidRequest` override bản gốc: chạy handler khớp tiền tố **rồi** mới gọi `State::ValidRequest`. Đó là lý do handler chạy cả khi request sắp bị từ chối.

Điểm đáng chú ý về cấu trúc: bảng chuyển tiếp **là dữ liệu**, không nằm trong `switch`. Nhờ vậy các lỗi ở mục 14 đều **có thể** bắt bằng phân tích tĩnh.

So với sơ đồ lớp gốc trên Confluence (vẽ 14/10/2021) có ba chỗ lệch: `_counter` và nhánh self-request chưa tồn tại lúc đó (thêm 02/2023 theo FD-2126), `EventHandlerState` là bổ sung về sau, và `_current` khi đó chưa `mutable`.

## 4. Vòng đời khởi tạo

```text
DriveFSM::Init()                          DriveFSM.h:39
├── FSM::Init()                           tạo State("START"), _current = START
├── CreateEvents()                        DriveFSM.h:129
│   ├── CreateBaseStates()                DriveFSM.cpp:12
│   │   ├── new State(...) × 15           15 State thuần
│   │   ├── new EventHandlerState(...) × 3    UPDATE_ENGINE, INACTIVATED, FORENSIC_COLLECTION
│   │   ├── AddState(...) × 18
│   │   ├── BuildObserver × 3             DriveFSM.cpp:96-98
│   │   └── return json11::Json::object{...}   ← BẢNG CHUYỂN TIẾP
│   ├── GetStatesMap()                    map<tên, State*>
│   └── nối Event theo bảng JSON          stateObj->AddEvent(ev, new Event(target))
└── Request<void>("Start")                START → IDLE
```

Bảng chuyển tiếp là một `json11::Json::object` dạng `{ state: { event: nextState } }` trả về từ `CreateBaseStates()` ([DriveFSM.cpp:100-112](code/FSM/DriveFSM.cpp)), sau đó `CreateEvents()` duyệt nó để tạo các `Event`. Nghĩa là đồ thị được **khai báo** ở một chỗ, tách hoàn toàn khỏi hành vi.

Lưu ý: nếu tên state trong bảng không khớp state đã `AddState`, `CreateEvents` **im lặng bỏ qua** (`if (statesMap[name] != nullptr)`). Sai một chữ trong tên là mất một cạnh mà không có lỗi nào báo ra.

## 5. Bảng chuyển tiếp đầy đủ

19 state, 56 chuyển tiếp. Ký hiệu `↻` = self-request đi fast path, `⊗` = không có cạnh ra.

**Toàn cảnh — `IDLE` là hub.** Ba nhánh chạy dài chỉ vẽ state đầu, chi tiết ở các sơ đồ sau.

```mermaid
stateDiagram-v2
    direction LR
    [*] --> START
    START --> IDLE : Start
    IDLE --> IDLE : RWCheck ↻

    IDLE --> SCAN : TriggerScan_1
    IDLE --> IDLE : TriggerScan_0
    SCAN --> SCAN : QueryScan / PauseScan / UnpauseScan ↻
    SCAN --> IDLE : DoneScan / CancelScan

    IDLE --> UPGRADE : DownloadUpgrade
    UPGRADE --> IDLE : DoneUpgrade / CancelUpgrade

    IDLE --> UPDATE_ENGINE : TriggerEngineUpdate
    UPDATE_ENGINE --> IDLE : DoneUpdateEngine

    IDLE --> CREATE_WORKFLOW : CreateWorkflow
    CREATE_WORKFLOW --> IDLE : DoneCreateWorkflow

    IDLE --> RESET_HASHDB : ResetHashDb
    RESET_HASHDB --> IDLE : DoneResetHashDb

    IDLE --> FORENSIC_COLLECTION : StartForensicCollection
    FORENSIC_COLLECTION --> IDLE : Done / CancelForensicCollection

    IDLE --> INACTIVATED : DeactivateLicense
    INACTIVATED --> INACTIVATED : AttemptActivateLicense ↻
    INACTIVATED --> IDLE : ActivatedLicense

    IDLE --> PREPARE_TRANSFER : Trigger
    IDLE --> PREPARE_VAULT_DEPUTY : PrepareDeputy
    IDLE --> PREPARE_RESTORATION : TriggerRestore

    IDLE --> DEAD : WrongDrive
    INACTIVATED --> DEAD : WrongDrive
```

`IDLE` có 12 nhánh đi ra, mọi nhánh đều quay về nó trừ `DEAD`. Không có đường tắt giữa hai nhánh — đang scan thì không transfer được, đang forensic thì không scan được. Đó là **lock nghiệp vụ toàn cục**, và là mục đích chính của máy này chứ không chỉ mô hình hoá.

**Transfer** — khuôn chuẩn: `Done` và `Cancel` đều về `IDLE`.

```mermaid
stateDiagram-v2
    direction LR
    IDLE --> PREPARE_TRANSFER : Trigger
    PREPARE_TRANSFER --> PREPARE_TRANSFER : PrepareTransfer ↻
    PREPARE_TRANSFER --> PROCESS_TRANSFER : Transfer
    PREPARE_TRANSFER --> IDLE : Cancel
    PROCESS_TRANSFER --> PROCESS_TRANSFER : Process ↻ toi 5 worker
    PROCESS_TRANSFER --> PAUSE_TRANSFER : Pause
    PAUSE_TRANSFER --> PROCESS_TRANSFER : Unpause
    PROCESS_TRANSFER --> IDLE : Done / Cancel
    PAUSE_TRANSFER --> IDLE : Cancel
```

**Vault Deputy** — `Cancel` về state chuẩn bị chứ không về `IDLE`, và `PAUSE_VAULT_DEPUTY` không có cạnh ra.

```mermaid
stateDiagram-v2
    direction LR
    IDLE --> PREPARE_VAULT_DEPUTY : PrepareDeputy
    PREPARE_VAULT_DEPUTY --> PROCESS_VAULT_DEPUTY : Process
    PREPARE_VAULT_DEPUTY --> IDLE : Exit
    PROCESS_VAULT_DEPUTY --> PROCESS_VAULT_DEPUTY : Transfer ↻
    PROCESS_VAULT_DEPUTY --> PREPARE_VAULT_DEPUTY : Cancel
    PROCESS_VAULT_DEPUTY --> IDLE : Done
    PROCESS_VAULT_DEPUTY --> PAUSE_VAULT_DEPUTY : Pause
    note right of PAUSE_VAULT_DEPUTY
        Khong co canh ra nao.
        Vao la ket vinh vien - xem muc 14.1
    end note
```

**Restoration** — `Done` quay về state chuẩn bị để làm lô tiếp theo.

```mermaid
stateDiagram-v2
    direction LR
    IDLE --> PREPARE_RESTORATION : TriggerRestore
    PREPARE_RESTORATION --> PREPARE_RESTORATION : TriggerRestore ↻
    PREPARE_RESTORATION --> PROCESS_RESTORE : Restore
    PREPARE_RESTORATION --> IDLE : Cancel
    PROCESS_RESTORE --> PROCESS_RESTORE : Process ↻
    PROCESS_RESTORE --> PREPARE_RESTORATION : Done
    PROCESS_RESTORE --> PAUSE_RESTORATION : Pause
    PAUSE_RESTORATION --> PROCESS_RESTORE : Unpause
    PROCESS_RESTORE --> IDLE : Cancel
    PAUSE_RESTORATION --> IDLE : Cancel
```

Ba luồng cùng khuôn *chuẩn bị → xử lý → tạm dừng*, nhưng hai chỗ bất đối xứng. Restoration cho `Done` về màn hình chuẩn bị — hợp lý, restore xong một lô thì làm lô tiếp. Vault Deputy thì ngược lại, `Cancel` mới về màn hình chuẩn bị. Chỉ Transfer là cả `Done` lẫn `Cancel` đều về `IDLE`. Không rõ cố ý hay do lịch sử phát triển.

| State | Event | → | Ghi chú |
|---|---|---|---|
| `START` | `Start` | `IDLE` | phát trong `Init()` |
| `IDLE` | `RWCheck` ↻ | `IDLE` | |
| | `TriggerScan_1` | `SCAN` | có điều kiện, xem mục 7 |
| | `TriggerScan_0` | `IDLE` | |
| | `TriggerScanWithWorkflow_1` | `SCAN` | |
| | `TriggerScanWithWorkflow_0` | `IDLE` | |
| | `Trigger` | `PREPARE_TRANSFER` | |
| | `PrepareDeputy` | `PREPARE_VAULT_DEPUTY` | |
| | `TriggerRestore` | `PREPARE_RESTORATION` | |
| | `DownloadUpgrade` | `UPGRADE` | |
| | `TriggerEngineUpdate` | `UPDATE_ENGINE` | |
| | `CreateWorkflow` | `CREATE_WORKFLOW` | |
| | `ResetHashDb` | `RESET_HASHDB` | |
| | `StartForensicCollection` | `FORENSIC_COLLECTION` | |
| | `DeactivateLicense` | `INACTIVATED` | |
| | `WrongDrive` | `DEAD` | một chiều |
| `SCAN` | `QueryScan` ↻ | `SCAN` | |
| | `IntegrityCheck` ↻ | `SCAN` | **không call-site nào** |
| | `PauseScan` ↻ | `SCAN` | pause thật nằm ở scan engine |
| | `UnpauseScan` ↻ | `SCAN` | |
| | `DoneScan` | `IDLE` | |
| | `CancelScan` | `IDLE` | |
| `PREPARE_TRANSFER` | `PrepareTransfer` ↻ | `PREPARE_TRANSFER` | 7 call-site |
| | `Transfer` | `PROCESS_TRANSFER` | |
| | `Cancel` | `IDLE` | |
| `PROCESS_TRANSFER` | `Process` ↻ | `PROCESS_TRANSFER` | tối đa 5 worker song song |
| | `Pause` | `PAUSE_TRANSFER` | |
| | `Done` | `IDLE` | |
| | `Cancel` | `IDLE` | |
| `PAUSE_TRANSFER` | `Unpause` | `PROCESS_TRANSFER` | |
| | `Cancel` | `IDLE` | |
| `PREPARE_VAULT_DEPUTY` | `Process` | `PROCESS_VAULT_DEPUTY` | |
| | `Exit` | `IDLE` | |
| `PROCESS_VAULT_DEPUTY` | `Transfer` ↻ | `PROCESS_VAULT_DEPUTY` | |
| | `Pause` | `PAUSE_VAULT_DEPUTY` | **dẫn vào ngõ cụt** |
| | `Cancel` | `PREPARE_VAULT_DEPUTY` | khác 2 luồng kia |
| | `Done` | `IDLE` | |
| `PAUSE_VAULT_DEPUTY` | — | — | **không có cạnh ra** |
| `PREPARE_RESTORATION` | `TriggerRestore` ↻ | `PREPARE_RESTORATION` | |
| | `Restore` | `PROCESS_RESTORE` | |
| | `Cancel` | `IDLE` | |
| `PROCESS_RESTORE` | `Process` ↻ | `PROCESS_RESTORE` | |
| | `Pause` | `PAUSE_RESTORATION` | |
| | `Done` | `PREPARE_RESTORATION` | **không về IDLE** |
| | `Cancel` | `IDLE` | |
| `PAUSE_RESTORATION` | `Unpause` | `PROCESS_RESTORE` | |
| | `Cancel` | `IDLE` | |
| `UPGRADE` | `DoneUpgrade` / `CancelUpgrade` | `IDLE` | |
| `UPDATE_ENGINE` | `DoneUpdateEngine` | `IDLE` | có handler chặn scan |
| `CREATE_WORKFLOW` | `DoneCreateWorkflow` | `IDLE` | |
| `RESET_HASHDB` | `DoneResetHashDb` | `IDLE` | |
| `FORENSIC_COLLECTION` | `DoneForensicCollection` / `CancelForensicCollection` | `IDLE` | có 3 handler chặn scan |
| `INACTIVATED` | `AttemptActivateLicense` ↻ | `INACTIVATED` | |
| | `ActivatedLicense` | `IDLE` | |
| | `WrongDrive` | `DEAD` | |
| `DEAD` | — | — | terminal theo thiết kế |

## 6. Ba overload của `Request<T>`

Toàn bộ tương tác đi qua `DriveFSM::Request<T>` ([DriveFSM.h:51-124](code/FSM/DriveFSM.h)), rồi xuống `FSM::Request<T>`:

| Overload | Dùng khi | Hậu tố sinh ra |
|---|---|---|
| `Request<void>(name, handler = {})` | 90% call-site | không có |
| `Request<bool>(name, handler)` | handler trả `bool` | `_1` / `_0` |
| `Request<T>(name, handler, output)` | tự cấp hàm `output` | tuỳ `output` |

Cả ba đều bọc thêm phần **log**: thất bại thì `alwaysLogAsError("FSM change state failed, state: X, event: Y")`, thành công và state đổi thì `alwaysLogAsInfo("Current state: X")`.

Chi tiết nhỏ: mỗi overload có biến `static std::string state` **riêng** ([DriveFSM.h:56](code/FSM/DriveFSM.h), `:78`, `:106`) và không đồng bộ với nhau. Nên dòng log `"Current state: ..."` có thể bị bỏ sót khi luân phiên giữa các overload — cả ba đều tưởng state chưa đổi.

## 7. Chuyển tiếp có điều kiện qua hậu tố output

Cơ chế đặc trưng nhất của máy này. [FSM.h:107-112](code/FSM/FSM.h):

```cpp
std::string o = output(handler());            // handler CHẠY ở đây
if (!o.empty()) request_name += "_" + o;      // kết quả ghép vào tên event
auto event = _current->Request(request_name); // rồi mới tra bảng
```

Call-site gọi `Request<int>("TriggerScan", func, convert_output)`. Handler trả `1` → tên event thành `TriggerScan_1` → sang `SCAN`. Trả `0` → `TriggerScan_0` → ở lại `IDLE`.

Về hình thức đây là **guarded transition**:

```text
IDLE --TriggerScan [khởi động scan thành công]--> SCAN
IDLE --TriggerScan [thất bại]------------------> IDLE
```

Nhưng guard được đánh giá **bằng chính side-effect** — muốn biết "có đi được đường này không" thì phải đi thử trước. Đây đúng là anti-pattern `guard-as-action` (xem `../fsm.md` mục 12). Hệ quả phải nhớ khi đọc code này:

> **Request thất bại không có nghĩa là không có gì xảy ra.**

Chỉ có `TriggerScan` và `TriggerScanWithWorkflow` dùng cơ chế này. Hệ quả kỹ thuật kèm theo: vì `IsSelfRequest` tra khớp **chính xác**, mọi event dùng hậu tố đều **không bao giờ vào fast path** — kể cả nhánh `_0` trỏ về chính `IDLE`.

## 8. So khớp tiền tố và hai kiểu khớp nhầm

[FSM.cpp:62-69](code/FSM/FSM.cpp) — `ValidRequest` không so khớp chính xác:

```cpp
return (key.substr(0, name.size()) == name);
```

Cần thiết để `TriggerScan_1` khớp được request `TriggerScan` ở bước kiểm tra (lúc đó chưa biết hậu tố). Nhưng nó tạo ra hai kiểu khớp nhầm:

**Kiểu 1 — key dài hơn name, khớp ngoài ý muốn.** Gọi `Request("Cancel")` khi đang ở `SCAN`: state này có event `CancelScan`, và `"CancelScan".substr(0,6) == "Cancel"` → **true**. Nên `ValidRequest` cho qua, handler **chạy**, rồi `_events["Cancel"]` không tồn tại → trả `false` mà state không đổi. Side-effect đã xảy ra.

Cùng bẫy với `Pause` vs `PauseScan`. Các event ngắn (`Cancel`, `Pause`, `Done`, `Process`) chỉ an toàn nhờ may mắn: chúng chỉ được dùng ở những state không chứa event nào bắt đầu bằng chúng.

**Kiểu 2 — key ngắn hơn name, KHÔNG khớp dù đáng ra phải khớp.** `substr` bị clamp về độ dài chuỗi:

```cpp
std::string("TriggerScan").substr(0, 23) == "TriggerScan"   // không phải "TriggerScanWithWorkflow"
```

Nên handler đăng ký cho `"TriggerScan"` **không** bắt được request `"TriggerScanWithWorkflow"`. Đây là nguyên nhân lỗi ở mục 14.4.

Logic này chỉ đúng theo một chiều: **key phải dài hơn hoặc bằng name.** Gốc rễ là event được biểu diễn bằng `std::string`; nếu là `enum` thì cả hai kiểu khớp nhầm không tồn tại.

## 9. Self-request và cơ chế reader-writer

Điểm thiết kế hay nhất của máy này. [FSM.h:93-105](code/FSM/FSM.h):

```cpp
if(_current->IsSelfRequest(request_name)) {
    guard.unlock();                        // nhả mutex
    _counter++;
    handler();                             // công việc dài, KHÔNG giữ lock
    _counter--;
    return true;
}

while(0 != _counter)                       // transition thật chờ reader drain
    std::this_thread::sleep_for(std::chrono::seconds(1));
```

`IsSelfRequest` chỉ tra bảng xem đích có trùng nguồn không ([FSM.cpp:71-77](code/FSM/FSM.cpp)).

**Vì sao tách nhánh:** self-request **không ghi `_current`**, nên không có gì để bảo vệ → nhả lock để nhiều thread cùng chạy. Transition thật thì ghi `_current` → phải độc quyền.

`_counter` là số reader. Bảng trạng thái cho phép:

| Đang chạy | Self-request mới | Transition thật mới |
|---|---|---|
| Không có gì | vào ngay | vào ngay |
| N self-request | vào ngay (N+1) | chờ counter về 0 |
| 1 transition thật | chờ mutex | chờ mutex |

Transition thật **giữ mutex trong lúc chờ** counter, nên self-request mới bị chặn → counter chỉ giảm → vòng chờ chắc chắn kết thúc (writer preference, không starvation).

Đảm bảo mua được: khi `Request(ePause)` trở về, chắc chắn **không còn chunk nào đang chạy dở** — cần thiết vì transition kéo theo observer dọn tài nguyên ngay trong cùng lời gọi (mục 10).

**Danh sách đầy đủ 11 self-request:**

| State | Event | Call-site |
|---|---|---|
| `PROCESS_TRANSFER` | `Process` | `transfer_process_v2.h:286`, `:312` |
| `PROCESS_RESTORE` | `Process` | `restoration_process.cpp:56` |
| `PROCESS_VAULT_DEPUTY` | `Transfer` | `deputy_process.h:55` |
| `PREPARE_TRANSFER` | `PrepareTransfer` | `TransferApi_impl.h:77,156,167,179,193,459,468` |
| `PREPARE_RESTORATION` | `TriggerRestore` | `RestorationApi_impl.h:8` |
| `SCAN` | `QueryScan` | `ScanFileProcess.cpp:66` |
| `SCAN` | `PauseScan` | `ScanApi_impl.h:1903` |
| `SCAN` | `UnpauseScan` | `ScanApi_impl.h:1909` |
| `SCAN` | `IntegrityCheck` | **không có** |
| `INACTIVATED` | `AttemptActivateLicense` | `mdd.cpp:769,1511,1527,1803` |
| `IDLE` | `RWCheck` | `mdd.cpp:917` |

**Chỉ 3 cái đầu là lý do cơ chế tồn tại** — chúng nằm trong vòng lặp worker nhiều thread. Tám cái còn lại là query một lần từ UI, đi fast path một cách tình cờ. Ví dụ 7 call-site `PrepareTransfer` dùng FSM như một **guard** ("chỉ chạy nếu user đang ở màn hình chuẩn bị transfer") chứ không nhằm đổi state.

**Self-request là tính chất của cặp (state, event), không phải của event.** Cùng một call-site có thể là self hoặc không:

| Event | Từ state | Self? |
|---|---|---|
| `Process` | `PROCESS_TRANSFER` / `PROCESS_RESTORE` | có |
| `Process` | `PREPARE_VAULT_DEPUTY` | không → `PROCESS_VAULT_DEPUTY` |
| `Transfer` | `PROCESS_VAULT_DEPUTY` | có |
| `Transfer` | `PREPARE_TRANSFER` | không → `PROCESS_TRANSFER` |
| `TriggerRestore` | `PREPARE_RESTORATION` | có |
| `TriggerRestore` | `IDLE` | không → `PREPARE_RESTORATION` |

`RestorationApi_impl.h:8` là ví dụ rõ nhất: một call-site duy nhất, lần bấm đầu (đang `IDLE`) là transition thật, lần thứ hai (đã ở `PREPARE_RESTORATION`) là self-request.

**Hệ quả bắt buộc: cấm gọi `Request` lồng nhau.** Handler self-request chạy với `_counter > 0`; gọi `Request` tiếp sẽ chặn ở mutex mà counter không bao giờ giảm → deadlock. Vì thế mọi lệnh cancel phát ra **từ trong** handler đều phải tách thread:

```cpp
std::thread([this]() {
    DriveFSM::Instance().Request<void>(eCancel, [&]() { _process->Cancel(); });
}).detach();
```

Pattern này xuất hiện ở `transfer_file_v2.h:512`, `:529`, `TransferApi_impl.h:400`, `transfer_file_observer.cpp:66`. Mỗi chỗ là một **cuốn sổ event làm bằng tay** — với hàng đợi (run-to-completion) chúng chỉ là `post(eCancel)`.

## 10. Observer và exit action

Observer là exit action cài bằng tay. `FSMRequestObserver::ChangeState` ([FSM.h:47-51](code/FSM/FSM.h)) gọi `Notify(newState)` cho **mọi** subscriber sau mỗi transition thật. Mỗi observer khai báo tập state mà nó "sống" trong đó, và tự huỷ tài nguyên nếu state mới không thuộc tập đó:

```cpp
void Notify(State const *s) override {
    if(!IsSubscribed(s)) { _transferFile = nullptr; }
}
```

Đăng ký ở [DriveFSM.cpp:96-98](code/FSM/DriveFSM.cpp):

| Observer | Sống trong | Huỷ gì khi rời đi |
|---|---|---|
| `MediaMonitoringObserver` | `PREPARE_TRANSFER`, `PROCESS_TRANSFER`, `PAUSE_TRANSFER` | `MonitoringManager` |
| `TransferFileObserver` | `PROCESS_TRANSFER`, `PAUSE_TRANSFER` | `TransferLocalFileV2` |
| `RestorationObserver` | `PROCESS_RESTORE`, `PAUSE_RESTORATION` | `process->Cancel()`, `Configuration::Stop(true)`, `RestorationFiles` |

Hàm chỉ nhìn state mới, không biết event nào đưa tới → thuần **Moore**. Vào `IDLE` bằng `Done` hay `Cancel` đều cho cùng kết quả.

Đây thực chất là **exit action của một vùng composite, cài bằng tay vì máy không có phân cấp**. Nếu có phân cấp thật, ba observer này chỉ là `exit` action của ba composite state — không cần lớp `FSMSubscriber` nào.

Hai chi tiết đáng chú ý:

- Chỉ có **nửa exit**, không có nửa entry. Tài nguyên không được cấp phát khi vào state mà tạo **lười** ở lần dùng đầu (`MediaMonitorIns()` tạo nếu `nullptr`). Nếu có entry action thật, dòng đó sẽ nằm ở `PREPARE_TRANSFER::onEnter()`.
- `TransferFileObserver` **không** phủ `PREPARE_TRANSFER`, nên bước vào state đó sẽ xoá `_transferFile`. Đó là lý do `TransferToUsb` mở đầu bằng guard `if(_transferFile || ...) return false;` ([transfer_file_observer.cpp:26](code/FSM/transfer_file_observer.cpp)).

## 11. `EventHandlerState`

`EventHandlerState` giải thích cho user khi request bị từ chối. [FSM.h:164-180](code/FSM/FSM.h) — handler chạy **trong** `ValidRequest`, tức là **trước** khi biết request có hợp lệ hay không:

```cpp
bool ValidRequest(std::string name) const {
    auto iter = std::find_if(_handlers.begin(), _handlers.end(), ...);
    if (_handlers.end() != iter) iter->second();     // ← side-effect
    return State::ValidRequest(name);
}
```

Mục đích: user bấm nút mà bị chặn thì nhận được popup giải thích, thay vì thấy nút im lặng không phản ứng. Toàn bộ code chỉ có **5 lời gọi `AddHandler`**:

| State | Handler | Thông báo |
|---|---|---|
| `UPDATE_ENGINE` | `TriggerScan` | Update engine is not completed. Could not start scan! |
| `INACTIVATED` | `DownloadUpgrade` | This drive is not activated. Please activate first… |
| `FORENSIC_COLLECTION` | `TriggerScan` | Forensic collection is in progress. Could not start scan! |
| | `TriggerScanWithWorkflow` | (như trên) |
| | `TriggerCustomScan` | (như trên) — **handler chết, xem 14.6** |

Ma trận thực tế của việc *giải thích* (chặn thì mọi ô đều chặn):

| State đang ở | `TriggerScan` | `TriggerScanWithWorkflow` |
|---|---|---|
| `FORENSIC_COLLECTION` | có popup | có popup |
| `UPDATE_ENGINE` | có popup | **im lặng** |
| `INACTIVATED` | **im lặng** | **im lặng** |
| `SCAN`, `UPGRADE`, `PREPARE_TRANSFER`, … | **im lặng** | **im lặng** |

"Im lặng" nghĩa là user chỉ nhận error response chung từ `ScanApi_impl.h` với nội dung *"The File Type and Archive engines are not ready"* — không liên quan gì tới lý do thật.

Lưu ý về đồng bộ: `ValidRequest` **có side-effect** nên không được gọi hai lần cho một request. Điều này chặn hướng refactor sang `std::shared_mutex` (mục 15).

## 12. Trace đầu-cuối của một lần transfer

```text
① User bấm "Copy file"
   TriggerCopyFile              TransferApi_impl.h:126
   Request(eTrigger)            IDLE → PREPARE_TRANSFER
   observer: MediaMonitoring vào vùng sống

② UI duyệt cây thư mục, chọn USB/Vault  (nhiều lần)
   QuerySubFoldersAndFilesOfSrc / SelectUSB / SelectVault / RefreshMediaList / …
   Request(ePrepareTransfer)    ↻ self-request, state không đổi
   → dùng FSM như GUARD: chỉ chạy nếu user đang ở màn hình này

③ User bấm Start
   DoCopyFile                   TransferApi_impl.h:364
   Request(eTransfer)           PREPARE_TRANSFER → PROCESS_TRANSFER
   ├── handler: TransferToUsb() / TransferToVault()  → dựng TransferLocalFileV2
   │   thất bại → std::thread{ Request(eCancel) }.detach()   ← né deadlock
   └── std::thread{ ...GetProcessImpl()->Process() }.detach()
   observer: TransferFileObserver vào vùng sống

④ Worker fan-out                transfer_process_v2.h:128-156
   Process() → Fork() → tối đa 5 std::thread detach
   mỗi thread: ExecuteFork → while(...) Request(eProcess) ↻
   + PostProcessingInfectedFiles: boost::thread_pool(10), cũng Request(eProcess) ↻
   → tới 15 thread cùng ở trong fast path, _counter lên tới 15

⑤a User bấm Pause
    Request(ePause)             giữ mutex, chờ _counter == 0 (tới 1 giây/vòng)
                                → PROCESS_TRANSFER → PAUSE_TRANSFER
    worker: Request(eProcess) trả false → sleep 1s → thử lại
    → pause KHÔNG dùng cờ riêng, chỉ là máy bắt đầu từ chối event

⑤b Xong việc
    Request(eDone)              PROCESS_TRANSFER → IDLE
    handler: ClearReportCache, InsertPostActionDbToReport, ResumeArchive
    observer: cả 3 rời vùng sống → _transferFile = nullptr, _mediaMonitor = nullptr
```

Điểm mấu chốt ở ④: **chỉ lá xin phép FSM, cha thì không**. `Process()` chạy trong detached thread nằm ngoài mọi `Request`, nên khi nó `while(!IsDone())` chờ các fork thì bản thân nó không giữ slot nào. Nếu vi phạm nguyên tắc này — một thread cha vừa giữ counter vừa chờ con — là deadlock ngay.

## 13. Mô hình luồng

| Thread | Gọi gì | Ghi chú |
|---|---|---|
| MsgServer worker | `Request(...)` từ message handler | phần lớn call-site |
| detached thread trong `DoCopyFile` | `Process()` → `Fork()` | **không** giữ counter |
| 5 fork thread | `Request(eProcess)` ↻ | `Condition(): _thread_cnt < 5` |
| `boost::thread_pool(10)` | `Request(eProcess)` ↻ | `PostProcessingInfectedFiles` |
| detached thread cho cancel | `Request(eCancel)` | né deadlock reentrancy |
| `DiskMonitor::ListenForever` | `CurrentState()` | đọc không lock, xem 14.3 |
| forensic polling | `CurrentState()` vòng 50ms | `mdd.cpp:3270` |

Trần đồng thời **không** do FSM quyết định — nó ở `ProcessFork::Condition()` (5) và `thread_pool(10)`. FSM chỉ trả lời *có được phép chạy hay không*, không trả lời *bao nhiêu*. Phân tầng này đúng: nếu FSM tự giới hạn concurrency thì `Condition()` thành code chết.

## 14. Phát hiện

**14.1 `PAUSE_VAULT_DEPUTY` là ngõ cụt** — mức: cao nếu UI có nút pause cho luồng vault deputy.

Bảng có `PROCESS_VAULT_DEPUTY --Pause--> PAUSE_VAULT_DEPUTY` nhưng **không có entry nào** cho chính `PAUSE_VAULT_DEPUTY`. Vào là kẹt vĩnh viễn — không `Unpause`, không `Cancel`. So sánh: `PAUSE_TRANSFER` và `PAUSE_RESTORATION` đều có đủ cả hai. Bắt được bằng kiểm tra out-degree.

**14.2 Race ở `_counter`** — xác suất rất thấp, hệ quả nghiêm trọng.

[FSM.h:95-96](code/FSM/FSM.h) nhả khoá **trước** khi tăng counter:

```cpp
guard.unlock();
_counter++;
```

Giữa hai dòng, một thread transition có thể giành mutex, thấy `_counter == 0`, và đổi state ngay khi handler self-request sắp chạy — observer dọn tài nguyên trong lúc worker đang dùng. Sửa: đảo hai dòng, tăng counter khi còn giữ khoá.

**14.3 `Current()` đọc không lock** — data race hình thức.

[FSM.h:70](code/FSM/FSM.h): `const State* Current() const { return _current; }`. Mọi `CurrentState()` từ ngoài (`mdd.cpp:814`, `:3270`, `EngineApi_impl.h:477`) đọc `_current` không đồng bộ. Thực tế chạy được vì đọc con trỏ trên x86 không bị xé, nhưng không có đảm bảo nào của chuẩn và trình biên dịch được phép cache giá trị — đáng lo nhất ở vòng polling `while (CurrentState() == "FORENSIC_COLLECTION")`. Sửa: `std::atomic<State const*>`.

**14.4 `UPDATE_ENGINE` thiếu handler cho `TriggerScanWithWorkflow`** — mức: UX.

Chỉ đăng ký `"TriggerScan"`, và vì so khớp tiền tố không đối xứng (mục 8, kiểu 2) nên request `TriggerScanWithWorkflow` bị chặn mà không có popup. Sửa: thêm 3 dòng `AddHandler("TriggerScanWithWorkflow", ...)`.

**14.5 `eDeputy` là hằng chết.** [DriveFSM.h:17](code/FSM/DriveFSM.h) khai báo `eDeputy = "Deputy"` — không có trong bảng lẫn call-site nào.

**14.6 Hai event chết trong bảng handler.**

- `IntegrityCheck` khai báo ở `SCAN` nhưng **không có call-site nào** trong toàn backend.
- Handler `TriggerCustomScan` của `FORENSIC_COLLECTION` **không bao giờ chạy**: `TriggerCustomScan` ([EngineApi_impl.h:1078](code/../code/MddCoreApi/)) chỉ remount volume và liệt kê thư mục, **không gọi `DriveFSM::Request`**. Nếu ý định là chặn custom scan trong lúc forensic collection thì hiện tại nó không chặn gì.

**14.7 `sleep_for(1s)` làm Pause trễ tới 1 giây.** [FSM.h:102-105](code/FSM/FSM.h) — độ phân giải chờ counter là 1 giây, và trong lúc đó mutex bị giữ nên mọi request khác đều chặn.

**14.8 Message lỗi dùng chung cho hai nguyên nhân khác nhau.** `ScanApi_impl.h` gộp `!req_success` (FSM từ chối) và `trigger_success == 0` (engine chưa ready) vào một nhánh `if`, rồi trả cùng một message *"The File Type and Archive engines are not ready"*. Khi FSM từ chối vì đang update engine, message này sai lý do.

**14.9 Side-effect chạy trước guard.** `ScanApi_impl.h` ghi file `core_conf_<timestamp>` ra working directory **trước** khi gọi `Request`. Bấm scan 20 lần trong lúc update engine là 20 file rác.

**14.10 `while(auto transPtr = Get() && !process->IsDone())`** — [transfer_process_v2.h:285](code/TransferFiles/transfer_process_v2.h), `restoration_process.cpp:55`.

Do độ ưu tiên toán tử, `transPtr` là `bool`, không phải `shared_ptr`. `Get()` (`_host.lock()`) trả về một temporary chết ngay hết biểu thức, nên **vòng lặp không pin đối tượng** trong lúc chạy chunk. So sánh dòng `:310` trong cùng file viết đúng: `while (auto transPtr = Get())`.

Hiện tại không sập vì có một temporary `shared_ptr` ở stack frame trên (`TransferFileIns()->GetProcessImpl()->Process()` trong `DoCopyFile`) giữ đối tượng suốt thời gian `Process()` chạy. Nhưng đó là an toàn nhờ tình cờ, phụ thuộc một temporary ở hàm khác.

**14.11 Event là `std::string`.** Gốc rễ của 14.4, mục 8, và mọi rủi ro khớp nhầm. Không exhaustive-check được, không kiểm tra kiểu được.

**14.12 `CreateEvents` im lặng bỏ qua tên sai.** [DriveFSM.h:132-141](code/FSM/DriveFSM.h) — `if (statesMap[stateName] != nullptr)` không có `else`. Sai một chữ trong tên state là mất một cạnh mà không lỗi nào báo.

## 15. Đề xuất cải tiến

Các đề xuất xếp theo rủi ro.

| # | Việc | Công sức | Rủi ro | Được gì |
|---|---|---|---|---|
| 1 | Đảo `_counter++` lên trước `guard.unlock()` | 2 dòng | gần như không | hết 14.2 |
| 2 | Thêm `AddHandler("TriggerScanWithWorkflow", …)` cho `UPDATE_ENGINE` | 3 dòng | không | hết 14.4 |
| 3 | Thêm cạnh ra cho `PAUSE_VAULT_DEPUTY` (`Unpause`, `Cancel`) | 1 dòng bảng | thấp | hết 14.1 |
| 4 | Xoá `eDeputy`, `IntegrityCheck`, handler `TriggerCustomScan` | vài dòng | không | bớt code chết |
| 5 | `_current` thành `std::atomic<State const*>` | nhỏ | thấp | hết 14.3 |
| 6 | Sửa `while(auto transPtr = Get() && …)` thành hai điều kiện tách | 2 chỗ | thấp | hết 14.10 |
| 7 | Test tĩnh: ngõ cụt / event chết / không tới được / trùng khoá | ~50 dòng test | không | bắt 14.1, 14.5, 14.6, và mọi lỗi tương lai cùng loại |
| 8 | Tách message lỗi FSM-từ-chối khỏi engine-chưa-ready | nhỏ | thấp (đổi text UI) | hết 14.8 |
| 9 | Tách `ValidRequest` thành `CanHandle()` thuần + `OnRejected()` | trung bình | trung bình | tiền đề cho #10 |
| 10 | Đổi sang `std::shared_mutex` | trung bình | trung bình | hết 14.7, bỏ `_counter` |
| 11 | Event `std::string` → `enum` | lớn | trung bình | hết 14.11 và cả mục 8 |
| 12 | Hàng đợi event (run-to-completion) | viết lại engine | cao | bỏ được mọi `detach`, hết reentrancy |

Ghi chú về #10: `std::shared_mutex` khớp đúng ngữ nghĩa (self-request = `shared_lock`, transition thật = `unique_lock`) nhưng **không** phải drop-in. Phải nâng cấp lock (lấy `shared` để kiểm tra, nhả, lấy `unique`, **kiểm tra lại**), và lần kiểm tra thứ hai sẽ gọi `ValidRequest` lần nữa → popup hiện hai lần. Nên #9 là điều kiện tiên quyết. Và `shared_mutex` **không** sửa reentrancy — mọi `detach` phải giữ nguyên; muốn bỏ chúng thì cần #12.

Ghi chú về #7: nên làm sớm bất kể các việc khác, vì nó là thứ duy nhất **ngăn lỗi mới cùng loại** thay vì chỉ vá lỗi hiện có.

## 16. So chiếu với lý thuyết

| Trong `DriveFSM` | Khái niệm | `../fsm.md` |
|---|---|---|
| Bảng JSON tách khỏi hành vi | đồ thị là dữ liệu | mục 13 |
| Handler chạy trong `ValidRequest` / hậu tố `_1`/`_0` | guard-as-action | mục 12 |
| Observer `Notify(newState)` | exit action kiểu Moore | mục 4 |
| Handler truyền vào `Request(ev, h)` | transition action kiểu Mealy | mục 4 |
| `_handlers` của `EventHandlerState` | Mealy (đánh chỉ mục bằng event) dù nằm trong state | mục 4 |
| Self-request + `_counter` | reader-writer thay cho hàng đợi | mục 14 |
| Các `std::thread(...).detach()` | vá thủ công cho việc thiếu run-to-completion | mục 11 |
| Ba observer thay cho composite state | thiếu phân cấp | mục 10 |
| `IDLE` là hub, mọi nhánh qua nó | FSM làm lock nghiệp vụ | — |
| Event là `std::string` | cạm bẫy "event là chuỗi" | mục 17 |
| Bốn lỗi ở 14.1/14.5/14.6 | bắt được bằng phân tích tĩnh | mục 15 |

Máy này **không có**: phân cấp, vùng song song, history, hàng đợi event, run-to-completion, entry action, internal transition. Nó là FSM phẳng + guard + observer, chạy đa luồng bằng reader-writer tự chế.
