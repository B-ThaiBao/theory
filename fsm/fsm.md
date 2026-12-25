# FSM (Finite-State Machine)

> Mục 2 tới 7 chỉ cần biết C++17. Từ mục 8 trở đi cần [producer-consumer.md](../multithread/producer-consumer/producer-consumer.md) (hàng đợi giữa các thread) và [condition_variable.md](../multithread/condition_variable/condition_variable.md).
>
> Điều đáng ngạc nhiên nhất: quên từ chối một event là đủ để thành lỗ hổng bảo mật. Server dùng libssh từng cho client đăng nhập mà không cần mật khẩu, vì nó nhận một thông điệp ở state không được phép nhận (mục 2.3). Test cũng khó thấy loại lỗi này. Với ví dụ của note, một test đi qua mọi bước chuyển (transition) hợp lệ không phát hiện được bước chuyển thừa nào trong 125 bước chuyển thừa đã thử (mục 9.2).
>
> Mọi output trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc 2.35, g++ 11.4 với libstdc++ 11, x86-64, CPU Intel Core Ultra 7 165H. Phép đo thời gian ở mục 7.4 ghim vào một P-core, máy cắm sạc, governor `powersave`, EPP `balance_performance`. Mỗi chương trình nằm trong hai khối bấm để mở là Code và Output. Các chương trình về job chép file dùng chung các file ở mục 2.2 và 2.3 cùng engine ở mục 4.1, nên khi chạy lại thì đặt chúng trong cùng một thư mục. Code sản phẩm được chép nguyên văn vào [`code/mdd/`](code/mdd/).

## 1. Ý chính cần nắm

> **Một FSM quyết định trước chương trình sẽ làm gì với mọi cặp (state, event), kể cả những cặp phải từ chối.** Bảng ghi các quyết định đó vừa là bản thiết kế, vừa là dữ liệu mà chương trình chạy, vừa là thứ để kiểm tra. Cặp nào không được quyết định thì chương trình vẫn làm một điều gì đó khi gặp nó, nhưng không ai đã chọn điều đó.

Năm điều quan trọng nhất:

- **Là gì**: FSM (finite-state machine) mô tả một phần chương trình bằng một tập hữu hạn state, một tập event, và một bảng ghi ở mỗi state, mỗi event dẫn tới state nào. Cặp (state, event) không có trong bảng thì event bị từ chối và state giữ nguyên. Bước tiếp theo chỉ phụ thuộc vào cặp này, nên dữ liệu nào quyết định bước tiếp theo thì phải nằm trong state (mục 2.1).
- **Để làm gì**: điều khiển phần chương trình mà cùng một event phải được xử lý khác nhau tùy lúc, như kết nối mạng, job chép file, hay việc chia một ổ đĩa cho nhiều thao tác (mục 10). Bảng làm lộ những cặp chưa ai nghĩ tới, như Pause đúng lúc job vừa chép xong (mục 2.3).
- **Vì sao event phải chờ nhau**: một transition gồm bốn việc theo thứ tự. Đó là việc khi rời state cũ (exit), việc riêng của transition (transition action), gán state mới, và việc khi vào state mới (entry). Event đến giữa chừng mà được xử lý ngay thì có thể bị từ chối nhầm, hoặc bị transition đang chạy dở ghi đè state. Vì vậy engine, tức phần code chạy máy theo bảng, xử lý xong trọn một event rồi mới lấy event kế tiếp (mục 4.2).
- **Vì sao event từ thread khác phải mang số**: bảng chỉ thấy tên của event. `finish` của một job đã hủy khớp cùng một dòng với `finish` của job đang chạy. Event mang số job thì máy nhận ra và bỏ được event cũ (mục 8.2).
- **Kiểm tra thế nào**: kiểm tĩnh bảng, rồi chạy một test đi qua mọi dòng. Với job chép file, hai việc này cùng nhau phát hiện cả 175 bảng sai đúng một ô, và chỉ cần gửi 24 event (mục 9).

## 2. Mô hình

### 2.1. Định nghĩa

**FSM** (finite-state machine) mô tả một phần chương trình bằng một tập hữu hạn **state** và các bước chuyển giữa chúng. Ở mỗi thời điểm máy nằm trong đúng một state. Khi có một **event**, máy hoặc chuyển sang state tiếp theo, hoặc từ chối event đó. Một bước chuyển gọi là **transition**.

Cả note dùng chung một ví dụ là job chép file. Người dùng gửi các event `start`, `pause`, `resume`, `cancel` và `reset`. Thread chép file, gọi là **worker**, gửi `finish` khi chép xong và `fail` khi gặp lỗi. Hình dưới đây vẽ năm state của job và mười transition giữa chúng:

<p align="center">
  <img src="images/job.svg" alt="Sơ đồ state của job chép file: idle, running, paused, done, failed. start đi từ idle và failed sang running, pause và resume nối running với paused, finish sang done, fail sang failed, cancel từ running và paused về idle, reset từ done và failed về idle">
</p>

Viết theo toán học, máy là một bộ bốn thành phần:

$$
M = (S, E, s_0, \delta), \qquad \delta : S \times E \rightharpoonup S
$$

$S$ là tập state và $E$ là tập event. $s_0 \in S$ là state ban đầu. $\delta$ là hàm chuyển (transition function): nó nhận state hiện tại và event, rồi cho state đích. Với job chép file, $S$ có 5 phần tử, $E$ có 7 phần tử và $s_0$ là `idle`. Ví dụ, $\delta(\text{idle}, \text{start}) = \text{running}$. Note viết gọn transition này là `idle --start--> running`.

Mũi tên $\rightharpoonup$ nói rằng $\delta$ là hàm riêng phần (partial function): có những cặp (state, event) mà $\delta$ không cho giá trị nào. Event rơi vào cặp như vậy là **event bị từ chối**. Ví dụ, job đang ở `idle` thì `pause` bị từ chối.

Rabin và Scott gọi máy này là automaton, và định nghĩa của họ năm 1959 khác ở hai điểm ([Definition 1](https://doi.org/10.1147/rd.32.0114)). Hàm chuyển của họ có giá trị ở mọi cặp. Máy của họ còn có tập state kết thúc $F$, vì họ dùng máy để quyết định một chuỗi ký tự có được chấp nhận hay không. Máy điều khiển chương trình không trả lời câu hỏi đó, nên không cần $F$. Trong note này chỉ mục 6.1 dùng tới $F$.

Mô hình có ích nhờ một tính chất: bước tiếp theo chỉ phụ thuộc vào cặp (state, event), không phụ thuộc vào đường đã đi tới state đó. Nhờ vậy, muốn biết job sẽ làm gì chỉ cần xét $5 \cdot 7 = 35$ cặp, không cần xét mọi chuỗi event có thể xảy ra.

Tính chất này kéo theo một điều kiện. Dữ liệu nào quyết định bước tiếp theo thì phải nằm trong state. Một biến nằm ngoài mà vẫn quyết định bước tiếp theo thì thật ra là một phần của state, dù không ai gọi tên nó. Mục 2.4 cho thấy hậu quả khi state nằm rải trong nhiều biến.

FSM có sẵn trong nhiều giao thức và thuật toán quen thuộc. Kết nối TCP là một máy 11 state ([RFC 9293 mục 3.3.2](https://www.rfc-editor.org/rfc/rfc9293.html#section-3.3.2)), xem mục 3.1 của [connection.md](../network/transport/tcp/connection/connection.md). Mỗi stream HTTP/2 là một máy 7 state, xem mục 6.2 của [2.md](../network/application/http/version/2/2.md). Thuật toán Aho-Corasick biến danh sách từ khóa thành một automaton, xem mục 3 của [aho-corasick.md](../ds/aho-corasick/aho-corasick.md).

Máy trong note này tất định (deterministic): mỗi cặp (state, event) có nhiều nhất một state đích. Automaton không tất định (nondeterministic) cho phép nhiều đích cùng lúc. Rabin và Scott chứng minh mỗi automaton như vậy có một automaton tất định tương đương, với state là các tập con của $S$ ([Theorem 11](https://doi.org/10.1147/rd.32.0114)). Phép dựng đó dùng khi biên dịch regex và sẽ nằm trong note ở `ds/regex/`.

### 2.2. Bảng chuyển trạng thái

Hàm $\delta$ viết thành dữ liệu gọi là **bảng chuyển trạng thái** (transition table). Mỗi **dòng** của bảng gồm state đang đứng, event và state đích. Một dòng của bảng, một mũi tên (cạnh) của sơ đồ và một transition là cùng một thứ. Mỗi cặp (state, event) là một **ô**. Một ô hoặc có dòng, hoặc để trống.

File dưới đây chứa bảng của job chép file. Các chương trình về job trong note đều dùng nó. Hàm `next` chính là $\delta$: nó tìm dòng của cặp (state, event), rồi trả về state đích, hoặc `std::nullopt` khi ô trống:

<details>
<summary>Code (job.hpp)</summary>

```cpp
// job.hpp: the copy job that every program of this note uses.
// 5 states, 7 events, 10 rows. A (state, event) pair without a row is refused.
#pragma once
#include <array>
#include <optional>

enum class state { idle, running, paused, done, failed };
enum class event { start, pause, resume, finish, fail, cancel, reset };

inline constexpr std::array all_states{
    state::idle, state::running, state::paused, state::done, state::failed,
};
inline constexpr std::array all_events{
    event::start, event::pause,  event::resume, event::finish,
    event::fail,  event::cancel, event::reset,
};

struct row {
    state from;
    event on;
    state to;
};

inline constexpr std::array table{
    row{state::idle, event::start, state::running},
    row{state::running, event::pause, state::paused},
    row{state::running, event::finish, state::done},
    row{state::running, event::fail, state::failed},
    row{state::running, event::cancel, state::idle},
    row{state::paused, event::resume, state::running},
    row{state::paused, event::cancel, state::idle},
    row{state::done, event::reset, state::idle},
    row{state::failed, event::start, state::running},
    row{state::failed, event::reset, state::idle},
};

constexpr const char *name(state s)
{
    constexpr const char *names[]{"idle", "running", "paused", "done", "failed"};
    return names[static_cast<int>(s)];
}

constexpr const char *name(event e)
{
    constexpr const char *names[]{"start", "pause",  "resume", "finish",
                                  "fail",  "cancel", "reset"};
    return names[static_cast<int>(e)];
}

// The state after event e in state s, or nothing when the table has no row for the pair.
constexpr std::optional<state> next(state s, event e)
{
    for (const row &r : table)
        if (r.from == s && r.on == e)
            return r.to;
    return std::nullopt;
}
```

</details>

Chương trình dưới đây in bảng thành ma trận, rồi đưa 13 event vào máy, bắt đầu từ `idle`:

<details>
<summary>Code (matrix.cpp)</summary>

```cpp
// matrix.cpp: the transition table of job.hpp as a matrix, then one event list
// run through it. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra matrix.cpp -o matrix && ./matrix
#include <algorithm>
#include <cstdio>
#include "job.hpp"

// How many rows of the table are for the pair (s, e).
int rows_for(state s, event e)
{
    return std::count_if(table.begin(), table.end(),
                         [&](const row &r) { return r.from == s && r.on == e; });
}

void print_matrix()
{
    std::printf("%-8s", "");
    for (event e : all_events)
        std::printf("%9s", name(e));
    std::printf("\n");

    int filled = 0;
    int most_rows = 0;
    for (state s : all_states) {
        std::printf("%-8s", name(s));
        for (event e : all_events) {
            const std::optional<state> to = next(s, e);
            std::printf("%9s", to ? name(*to) : ".");
            filled += to.has_value();
            most_rows = std::max(most_rows, rows_for(s, e));
        }
        std::printf("\n");
    }

    const int cells = all_states.size() * all_events.size();
    std::printf("\ncells %d, filled %d, blank %d\n", cells, filled, cells - filled);
    std::printf("most rows for one (state, event) pair: %d\n\n", most_rows);
}

void run_events()
{
    constexpr event list[]{
        event::pause,  event::start,  event::pause, event::finish, event::resume,
        event::cancel, event::finish, event::start, event::fail,   event::start,
        event::finish, event::cancel, event::reset,
    };

    state now = state::idle;
    std::printf("%-8s %-8s %s\n", "state", "event", "result");
    for (event e : list) {
        std::printf("%-8s %-8s ", name(now), name(e));
        if (const std::optional<state> to = next(now, e)) {
            now = *to;
            std::printf("%s\n", name(now));
        } else {
            std::printf("refused, still %s\n", name(now));
        }
    }
}

int main()
{
    print_matrix();
    run_events();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra matrix.cpp -o matrix && ./matrix
# ->             start    pause   resume   finish     fail   cancel    reset
# -> idle      running        .        .        .        .        .        .
# -> running         .   paused        .     done   failed     idle        .
# -> paused          .        .  running        .        .     idle        .
# -> done            .        .        .        .        .        .     idle
# -> failed    running        .        .        .        .        .     idle
# ->
# -> cells 35, filled 10, blank 25
# -> most rows for one (state, event) pair: 1
# ->
# -> state    event    result
# -> idle     pause    refused, still idle
# -> idle     start    running
# -> running  pause    paused
# -> paused   finish   refused, still paused
# -> paused   resume   running
# -> running  cancel   idle
# -> idle     finish   refused, still idle
# -> idle     start    running
# -> running  fail     failed
# -> failed   start    running
# -> running  finish   done
# -> done     cancel   refused, still done
# -> done     reset    idle
```

</details>

Trong ma trận, state xếp theo chiều dọc, event xếp theo chiều ngang, và dấu chấm là ô trống. 10 trong 35 ô có dòng, 25 ô để trống. Output `most rows for one (state, event) pair: 1` xác nhận không ô nào có hai dòng, tức là máy tất định. Phép đếm này cần thiết vì `next` trả về dòng đầu tiên khớp. Nếu một ô có hai dòng thì dòng sau bị che mà chương trình không báo gì.

Phần sau của output là một lần chạy. 9 event được nhận và 4 event bị từ chối. Sau mỗi lần từ chối, state giữ nguyên, nên `resume` vẫn chạy được sau khi `finish` bị từ chối ở `paused`.

Khi ô trống, `next` trả về `std::nullopt` chứ không trả về state cũ. Nếu trả về state cũ, người gọi không phân biệt được event bị từ chối với một transition quay về chính state đó (mục 3.3). Event bị từ chối khi ấy mất đi mà không để lại dấu vết.

### 2.3. Event bị từ chối

Một ô trống có thể mang bốn ý nghĩa khác nhau, và mỗi ý nghĩa cần một cách xử lý riêng:

<div align="center">

| Ý nghĩa của ô trống | Ví dụ | Chương trình nên làm | Tên trong code |
|:---|:---|:---|:---|
| Không thể xảy ra nếu nơi gửi đúng | `idle` + `resume`, khi giao diện đã ẩn nút Resume | Ghi log mức error, vì nơi gửi event có lỗi | `bug` |
| Xảy ra được, nơi gửi cần câu trả lời | `done` + `cancel`: người dùng bấm Cancel đúng lúc job vừa xong | Trả về lỗi kèm state hiện tại | `answer` |
| Xảy ra được và vô hại | `idle` + `finish`: worker báo xong sau khi job đã bị hủy | Bỏ qua, ghi log mức info | `ignore` |
| Xảy ra được, nhưng event không được mất | `paused` + `finish`: người dùng bấm Pause đúng lúc worker vừa chép xong file cuối | Giữ event lại, thử lại sau lần đổi state kế tiếp | `hold` |

</div>

Cả bốn trường hợp đều giữ nguyên state. Bảng chỉ cho biết event bị từ chối, còn ô trống thuộc loại nào thì người thiết kế phải quyết định cho từng ô. File dưới đây ghi các quyết định đó cho 25 ô trống của job, và gọi là **danh sách từ chối**. Nó dựa trên hai quy tắc cho nơi gửi event:

- Giao diện chỉ hiện các nút có dòng ở state đang hiện, và khóa chúng từ lúc người dùng bấm tới lúc có câu trả lời.
- Worker kết thúc mỗi lần chép bằng đúng một event, là `finish` hoặc `fail`.

Chương trình đi kèm in cả 35 ô, rồi chạy ba chuỗi event. Hai chuỗi cuối giống hệt nhau, chỉ khác cách xử lý `finish` ở `paused`:

<details>
<summary>Code (refused.hpp)</summary>

```cpp
// refused.hpp: the refused list. For every blank cell of the table it says why an event can
// arrive there, and that decides what the program does with it. It counts on two rules:
// the window shows only the buttons that have a row in the state on the screen, and locks
// them from a click to the answer. A worker ends a copy with one event, finish or fail.
#pragma once
#include "job.hpp"

enum refusal {
    has_row, // the table has a row, so the event is not refused
    bug,     // cannot happen while the senders keep the rules: log an error
    answer,  // the state changed just before the click: answer with the current state
    ignore,  // the last event of a copy that was cancelled before: drop it
    hold,    // the last event of the current copy: keep it until the state changes
};

using refusal_row = std::array<refusal, all_events.size()>;
inline constexpr std::array<refusal_row, all_states.size()> refused{{
    // start  pause    resume   finish   fail     cancel   reset
    {has_row, bug,     bug,     ignore,  ignore,  bug,     bug},     // idle
    {bug,     has_row, bug,     has_row, has_row, has_row, bug},     // running
    {bug,     bug,     has_row, hold,    hold,    has_row, bug},     // paused
    {bug,     answer,  bug,     ignore,  ignore,  answer,  has_row}, // done
    {has_row, answer,  bug,     ignore,  ignore,  answer,  has_row}, // failed
}};

constexpr refusal why_refused(state s, event e)
{
    return refused[static_cast<int>(s)][static_cast<int>(e)];
}
```

</details>

<details>
<summary>Code (refusals.cpp)</summary>

```cpp
// refusals.cpp: what the program does with an event that has no row. The last two runs send
// the same events: Pause is clicked just after the worker copied the last file.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra refusals.cpp -o refusals && ./refusals
#include <cstdio>
#include <string>
#include <vector>
#include "refused.hpp"

struct job {
    bool can_hold; // the one input that changes between the last two runs
    state now = state::idle;
    std::vector<event> held{};

    void post(event e, const char *origin = "")
    {
        std::printf("  %-8s %-7s ", name(now), name(e));
        const std::optional<state> to = next(now, e);
        if (!to) {
            std::printf("%s\n", treat(e).c_str());
            return;
        }
        now = *to;
        std::printf("%s%s\n", name(now), origin);
        // The state changed: try the held events again, the oldest first.
        std::vector<event> again;
        again.swap(held);
        for (event h : again)
            post(h, " (held event)");
    }

    std::string treat(event e)
    {
        switch (why_refused(now, e)) {
        case bug: return "refused, error log: wrong sender";
        case answer: return std::string("refused, answer: the job is ") + name(now);
        case ignore: return "refused, ignored";
        case hold:
            if (!can_hold) return "refused, ignored";
            held.push_back(e);
            return "refused, held";
        case has_row: break;
        }
        return "";
    }
};

void print_decisions()
{
    constexpr const char *word[]{"", "(bug)", "(answer)", "(ignore)", "(hold)"};
    int count[5]{};
    std::printf("%-8s", "");
    for (event e : all_events)
        std::printf("%9s", name(e));
    std::printf("\n");
    for (state s : all_states) {
        std::printf("%-8s", name(s));
        for (event e : all_events) {
            const refusal why = why_refused(s, e);
            const std::optional<state> to = next(s, e);
            std::printf("%9s", to ? name(*to) : word[why]);
            ++count[why];
        }
        std::printf("\n");
    }
    std::printf("blank cells: %d bug, %d answer, %d ignore, %d hold\n", count[bug],
                count[answer], count[ignore], count[hold]);
}

void run(const char *title, bool can_hold, const std::vector<event> &events)
{
    std::printf("\n%s\n", title);
    job j{can_hold};
    for (event e : events)
        j.post(e);
    std::printf("  no more events, the job is %s\n", name(j.now));
}

int main()
{
    print_decisions();
    run("bug, ignore and answer", true,
        {event::resume, event::finish, event::start, event::finish, event::cancel});
    const std::vector<event> late_pause{event::start, event::pause, event::finish,
                                        event::resume};
    run("Pause just after the last file, finish is ignored in paused", false, late_pause);
    run("Pause just after the last file, finish is held in paused", true, late_pause);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra refusals.cpp -o refusals && ./refusals
# ->             start    pause   resume   finish     fail   cancel    reset
# -> idle      running    (bug)    (bug) (ignore) (ignore)    (bug)    (bug)
# -> running     (bug)   paused    (bug)     done   failed     idle    (bug)
# -> paused      (bug)    (bug)  running   (hold)   (hold)     idle    (bug)
# -> done        (bug) (answer)    (bug) (ignore) (ignore) (answer)     idle
# -> failed    running (answer)    (bug) (ignore) (ignore) (answer)     idle
# -> blank cells: 13 bug, 4 answer, 6 ignore, 2 hold
# ->
# -> bug, ignore and answer
# ->   idle     resume  refused, error log: wrong sender
# ->   idle     finish  refused, ignored
# ->   idle     start   running
# ->   running  finish  done
# ->   done     cancel  refused, answer: the job is done
# ->   no more events, the job is done
# ->
# -> Pause just after the last file, finish is ignored in paused
# ->   idle     start   running
# ->   running  pause   paused
# ->   paused   finish  refused, ignored
# ->   paused   resume  running
# ->   no more events, the job is running
# ->
# -> Pause just after the last file, finish is held in paused
# ->   idle     start   running
# ->   running  pause   paused
# ->   paused   finish  refused, held
# ->   paused   resume  running
# ->   running  finish  done (held event)
# ->   no more events, the job is done
```

</details>

Với hai quy tắc trên, loại của từng ô suy ra được từ bảng:

- **4 ô `answer`**: khi worker gửi `finish` hoặc `fail`, job rời `running` mà người dùng chưa biết. Giao diện lúc đó còn hiện nút Pause và Cancel. Vì vậy `pause` và `cancel` đến được `done` và `failed` dù không bên nào sai.
- **13 ô `bug`**: mọi event khác của người dùng. Giao diện không hiện nút của chúng ở các state này.
- **6 ô `ignore`**: event cuối của một lần chép đã bị hủy từ trước. Không ai còn cần nó.
- **2 ô `hold`**: event cuối của lần chép hiện tại, đến đúng lúc job đã tạm dừng.

Hai ô `hold` dễ bị bỏ sót nhất, và hậu quả lộ ra muộn. Trong chuỗi thứ hai, `finish` bị bỏ ở `paused`, rồi `resume` đưa job về `running`. Worker đã gửi event duy nhất của nó, nên không còn event nào đến và job ở `running` mãi. Trong chuỗi thứ ba, `finish` được giữ lại, được thử lại ngay sau `resume`, và job vào `done`.

Event được giữ như vậy gọi là event bị hoãn (deferred event). Tài liệu của Boost.MSM 1.74 nêu cùng lý do với một máy nghe đĩa: "The event cannot be handled, yet you'd want it to be handled at a later point and not force the user to press play again." ([User Guide, phần event deferring](https://www.boost.org/doc/libs/1_74_0/libs/msm/doc/HTML/ch03s02.html#basic-defer)). Có hai cách khác cho cùng bài toán:

- Thêm hai dòng `paused --finish--> done` và `paused --fail--> failed`. Job khi đó kết thúc ngay trong lúc tạm dừng.
- Mỗi khi rời `paused`, hỏi worker đã xong chưa, và gửi lại event nếu đã xong. MDD làm cách này (mục 10.2).

Loại `ignore` cũng có một điểm cần chú ý. Bảng từ chối `finish` đến muộn chỉ vì job còn ở `idle`. Nếu người dùng đã bấm `start` lần nữa thì job đang ở `running`, và bảng sẽ nhận `finish` của lần chép đã bị hủy. Bảng không phân biệt được `finish` của hai lần chép. Mục 8.2 chạy đúng tình huống này và cho thấy cách chặn.

Danh sách từ chối còn một công dụng nữa: mục 9.1 dùng nó để kiểm bảng lúc biên dịch.

Thiếu một lần từ chối có thể thành lỗ hổng bảo mật. libssh có một lỗi như vậy từ bản 0.6, được sửa ở bản 0.7.6 và 0.8.4: client đăng nhập được vào server mà không cần mật khẩu hay khóa ([CVE-2018-10933](https://www.libssh.org/security/advisories/CVE-2018-10933.txt)). Client chỉ cần gửi `SSH2_MSG_USERAUTH_SUCCESS` vào lúc server đang chờ một yêu cầu xác thực. Bản 0.8.3 gọi hàm xử lý của thông điệp mà không hỏi session đang ở state nào ([`packet.c` dòng 349](https://github.com/libssh/libssh-mirror/blob/libssh-0.8.3/src/packet.c#L349)). Hàm xử lý của thông điệp này đặt session thành đã xác thực ([`auth.c` dòng 277-302](https://github.com/libssh/libssh-mirror/blob/libssh-0.8.3/src/auth.c#L277-L302)). Nói theo bảng, một ô phải để trống đã có một dòng dẫn tới `SSH_SESSION_STATE_AUTHENTICATED`.

Bản 0.8.4 sửa lỗi bằng một bộ lọc chạy trước hàm xử lý ([`packet.c` dòng 138](https://github.com/libssh/libssh-mirror/blob/libssh-0.8.4/src/packet.c#L138)). Bộ lọc xét loại thông điệp và state của session, tức là tra một ô của bảng. State của session nằm trong vài biến. Bộ lọc có ba câu trả lời:

<div align="center">

| Câu trả lời | Ý nghĩa | Bước tiếp theo |
|:---|:---|:---|
| `SSH_PACKET_ALLOWED` | State hiện tại cho phép thông điệp | Gọi hàm xử lý ([dòng 1140-1153](https://github.com/libssh/libssh-mirror/blob/libssh-0.8.4/src/packet.c#L1140-L1153)) |
| `SSH_PACKET_DENIED` | Thông điệp đến sai state | Session chuyển sang state lỗi ([dòng 1179-1180](https://github.com/libssh/libssh-mirror/blob/libssh-0.8.4/src/packet.c#L1179-L1180)) |
| `SSH_PACKET_UNKNOWN` | Bộ lọc không biết loại thông điệp này ([dòng 900-903](https://github.com/libssh/libssh-mirror/blob/libssh-0.8.4/src/packet.c#L900-L903)) | Trả lời "unimplemented", session chạy tiếp |

</div>

Với `SSH2_MSG_USERAUTH_SUCCESS`, bộ lọc ở phía server trả về `SSH_PACKET_DENIED` ở mọi state ([dòng 480-525](https://github.com/libssh/libssh-mirror/blob/libssh-0.8.4/src/packet.c#L480-L525)).

Các giao thức chuẩn hóa cũng ghi rõ câu trả lời cho ô trống. TCP ở state CLOSED bỏ qua segment có cờ RST, và trả lời RST cho segment không có cờ đó ([RFC 9293 mục 3.10.7.1](https://www.rfc-editor.org/rfc/rfc9293.html#section-3.10.7.1)). TLS 1.3 chọn cách chặt hơn: thông điệp handshake đến sai thứ tự thì bên nhận phải hủy handshake với alert `unexpected_message` ([RFC 8446 mục 4](https://www.rfc-editor.org/rfc/rfc8446.html#section-4)).

### 2.4. State ẩn trong cờ

Nhiều chương trình đã có sẵn một FSM mà không gọi tên nó, vì state nằm rải trong vài biến `bool`. Cách viết này cho phép nhiều tổ hợp hơn số state thật. Bốn cờ `running`, `paused`, `done` và `failed` có $2^4 = 16$ tổ hợp. Job chỉ có 5 state: không cờ nào bật là `idle`, và bốn state còn lại bật đúng một cờ. 11 tổ hợp còn lại không có nghĩa, nhưng với compiler chúng vẫn là giá trị hợp lệ.

Chương trình dưới đây viết job bằng bốn cờ theo hai cách. Hai cách chỉ khác nhau một dòng code: `on_start` có xóa cờ `failed` hay không. Với mỗi cách, chương trình so từng cặp (state, event) với bảng ở mục 2.2. Sau đó nó bắt đầu từ lúc mọi cờ đều tắt và thử cả 7 event ở từng tổ hợp gặp được, nên kết quả liệt kê đủ các tổ hợp tới được:

<details>
<summary>Code</summary>

```cpp
// flags.cpp: the copy job kept in four flags, and every flag combination it can reach.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra flags.cpp -o flags
//   ./flags
#include <array>
#include <cstdio>
#include <queue>
#include <string>
#include "job.hpp"

struct job {
    bool running, paused, done, failed;
};

template <bool clears_failed>
void on_start(job &j)
{
    if (j.running || j.paused || j.done) return;
    if constexpr (clears_failed) j.failed = false; // the only difference
    j.running = true;
}

void on_pause(job &j)
{
    if (!j.running) return;
    j.running = false;
    j.paused = true;
}

void on_resume(job &j)
{
    if (!j.paused) return;
    j.paused = false;
    j.running = true;
}

void on_finish(job &j)
{
    if (!j.running) return;
    j.running = false;
    j.done = true;
}

void on_fail(job &j)
{
    if (!j.running) return;
    j.running = false;
    j.failed = true;
}

void on_cancel(job &j) { j.running = j.paused = false; }

void on_reset(job &j) { j.done = j.failed = false; }

template <bool clears_failed>
constexpr std::array handlers{ // same order as all_events
    on_start<clears_failed>, on_pause, on_resume, on_finish, on_fail, on_cancel, on_reset,
};

int bits(const job &j) { return j.running | j.paused << 1 | j.done << 2 | j.failed << 3; }

// idle is no flag at all, each of the other four states is exactly one flag.
bool meaningful(int b) { return (b & (b - 1)) == 0; }

job flags_of(state s)
{
    return {s == state::running, s == state::paused, s == state::done, s == state::failed};
}

// In how many of the 35 (state, event) pairs the handlers do what next() says.
template <bool clears_failed>
int pairs_like_table()
{
    int same = 0;
    for (state s : all_states)
        for (event e : all_events) {
            job j = flags_of(s);
            handlers<clears_failed>[static_cast<int>(e)](j);
            same += bits(j) == bits(flags_of(next(s, e).value_or(s)));
        }
    return same;
}

// Tries all 7 events in every combination it meets, starting with all flags false.
// Breadth-first, so the first event list that reaches a combination is a shortest one.
template <bool clears_failed>
void walk(const char *title)
{
    struct step {
        job now;
        std::string events;
    };
    std::array<bool, 16> seen{true};
    std::queue<step> todo;
    todo.push({});
    int reachable = 0;
    std::string bad;
    for (; !todo.empty(); todo.pop()) {
        const auto [now, events] = todo.front();
        ++reachable;
        if (!meaningful(bits(now))) {
            char line[100];
            std::snprintf(line, sizeof line, "  %-7s %-6s %-4s %-6s <-%s\n",
                          now.running ? "running" : "", now.paused ? "paused" : "",
                          now.done ? "done" : "", now.failed ? "failed" : "",
                          events.c_str());
            bad += line;
        }
        for (event e : all_events) {
            job j = now;
            handlers<clears_failed>[static_cast<int>(e)](j);
            if (!seen[bits(j)]) todo.push({j, events + " " + name(e)});
            seen[bits(j)] = true;
        }
    }
    std::printf("\n%s\n", title);
    std::printf("same as next(): %d of 35 pairs\n", pairs_like_table<clears_failed>());
    std::printf("reachable: %d of 16\n%s", reachable, bad.c_str());
}

int main()
{
    int count = 0;
    for (int b = 0; b < 16; ++b)
        count += meaningful(b);
    std::printf("meaningful: %d of 16\n", count);
    walk<true>("on_start clears failed");
    walk<false>("on_start forgets to clear failed");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra flags.cpp -o flags
./flags
# -> meaningful: 5 of 16
# ->
# -> on_start clears failed
# -> same as next(): 35 of 35 pairs
# -> reachable: 5 of 16
# ->
# -> on_start forgets to clear failed
# -> same as next(): 34 of 35 pairs
# -> reachable: 8 of 16
# ->   running             failed <- start fail start
# ->           paused      failed <- start fail start pause
# ->                  done failed <- start fail start finish
```

</details>

Cách viết đủ cho kết quả giống bảng ở cả 35 cặp, và chỉ tới được 5 tổ hợp có nghĩa. Cách viết quên xóa `failed` sai ở đúng một cặp là `failed` + `start`: `running` được bật trong khi `failed` vẫn bật. Nhưng một cặp sai đó mở đường tới ba tổ hợp vô nghĩa. Cột cuối của bảng dưới đây là điều người dùng thấy, nếu giao diện đọc thẳng từng cờ:

<div align="center">

| Chuỗi event | Cờ đang bật | Người dùng thấy |
|:---|:---|:---|
| `start fail start` | `running`, `failed` | Đang chép lại mà vẫn báo lỗi của lần trước |
| `start fail start pause` | `paused`, `failed` | Job tạm dừng kèm thông báo lỗi |
| `start fail start finish` | `done`, `failed` | Chép lại đã xong nhưng vẫn báo lỗi |

</div>

Hai điều làm lỗi này khó thấy. Thứ nhất, `g++ -Wall -Wextra` không cảnh báo gì cho cả hai cách viết. Thứ hai, một bài test đặt job vào một state đúng rồi gửi một event chỉ thấy tổ hợp đầu tiên. Hai tổ hợp sau chỉ lộ ra khi test đi tiếp từ tổ hợp đã sai, vì `on_pause` và `on_finish` mang cờ `failed` cũ theo.

Một biến `enum class state` không có tổ hợp như vậy, vì mỗi lúc nó giữ một giá trị. Gán `running` thì `failed` tự mất, và không có dòng code nào để quên. Vì thế bước đầu tiên khi sửa một FSM ẩn là gom các cờ thành một `enum`, rồi viết bảng cho nó.

## 3. Action

### 3.1. Moore và Mealy

Bảng chuyển trạng thái chỉ nói state nào đến sau state nào. Phần việc máy phải làm khi chạy, như hiện thanh tiến độ hay xóa file dở, gọi là **action**. Có hai chỗ để gắn một action, và hai chỗ đó mang tên hai mô hình kinh điển.

Trong máy Moore, đầu ra chỉ phụ thuộc vào state hiện tại ([Moore 1956, phần mở đầu](https://www.cs.cmu.edu/~cdm/resources/Moore1956-gedanken-experiments.pdf#page=2)). Trong máy Mealy, đầu ra phụ thuộc vào cả state hiện tại và đầu vào ([Mealy 1955, mục 2.1](https://archive.org/details/bstj34-5-1045)). Gọi $O$ là tập đầu ra và $\lambda$ là hàm đầu ra:

$$
\lambda_{\text{Moore}} : S \to O, \qquad \lambda_{\text{Mealy}} : S \times E \to O
$$

Trong code, khác biệt này trở thành một câu hỏi cho từng action: nó gắn với việc ở trong một state, hay gắn với việc đi qua một cạnh của sơ đồ? Câu trả lời cho biết phải đặt action ở đâu:

<div align="center">

| Action cần chạy | Đặt ở | Ví dụ trên job chép file |
|:---|:---|:---|
| Mỗi khi vào state, bất kể vào từ đâu | **Entry action** của state | Vào `running` thì hiện thanh tiến độ, dù đến từ `idle`, `paused` hay `failed` |
| Mỗi khi rời state, bất kể đi đâu | **Exit action** của state | Rời `running` thì ẩn thanh tiến độ, dù vì `pause`, `finish`, `fail` hay `cancel` |
| Chỉ khi đi qua một cạnh | **Transition action** của dòng đó | `running --cancel--> idle` xóa file dở; `failed --start--> running` đếm một lần thử lại |

</div>

Entry và exit action chỉ cần biết state, giống đầu ra của máy Moore. Transition action cần biết cả event, giống đầu ra của máy Mealy. SCXML, chuẩn của W3C để viết FSM bằng XML, có đủ ba loại ([mục 3.1.1](https://www.w3.org/TR/scxml/#BasicState)).

Đặt sai chỗ thì phải viết lặp. Bảng ở mục 2.2 có 3 dòng dẫn vào `running` và 4 dòng dẫn ra. Nếu gắn thanh tiến độ vào cạnh thì phải viết 7 lần thay vì 2 lần. Sau này thêm một dòng dẫn vào `running` mà quên action đó, thanh tiến độ sẽ không hiện.

Chiều ngược lại cũng có giá của nó. Giả sử lần chép đầu phải ghi log "bắt đầu", còn lần chép lại phải ghi log "thử lại". Nếu action chỉ được phụ thuộc vào state, như ở máy Moore, thì phải tách `running` thành hai state, ví dụ `running` và `running_again`. Với transition action thì một state là đủ, vì phần khác nhau nằm ở cạnh `failed --start--> running`. State bị tách như vậy làm máy to ra. Mục 5 cho thấy cách nhận ra hai state thật ra là một.

### 3.2. Entry, exit và transition action

Khi đi qua một cạnh, ba loại action chạy theo thứ tự cố định: exit của state cũ, transition action, rồi entry của state mới. SCXML quy định đúng thứ tự này: "it first performs the onexit actions in S1, then the actions in T, then the onentry actions in S2" ([mục 3.1.1](https://www.w3.org/TR/scxml/#BasicState)).

Chương trình dưới đây in tên từng action lúc nó chạy. Nó dùng engine, tức phần code chạy máy theo bảng, được trình bày ở mục 4.1. Phần cuối của output, bắt đầu từ `progress x 3`, thuộc về mục 3.3:

<details>
<summary>Code</summary>

```cpp
// actions.cpp: when exit, transition and entry actions run, and what an internal row skips.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra actions.cpp -o actions
//   ./actions
#include <cstdio>
#include "job.hpp"
#include "machine.hpp"

using job = machine<state, event>;

void say(const char *when, const char *what)
{
    std::printf("    %-20s %s\n", when, what);
}

void trace_actions()
{
    const auto count_retry = [] { say("failed -> running", "count a retry"); };
    const auto delete_partial = [] { say("running -> idle", "delete partial file"); };
    job j(state::idle, {
        {state::idle, event::start, state::running},
        {state::running, event::fail, state::failed},
        {state::failed, event::start, state::running, {}, count_retry},
        {state::running, event::cancel, state::idle, {}, delete_partial},
    });
    j.on_entry(state::running, [] { say("entry of running", "show progress bar"); });
    j.on_exit(state::running, [] { say("exit of running", "hide progress bar"); });
    j.on_entry(state::failed, [] { say("entry of failed", "show error"); });

    for (event e : {event::start, event::fail, event::start, event::cancel}) {
        const state before = j.current();
        std::printf("%s --%s-->\n", name(before), name(e));
        j.post(e);
        std::printf("  now %s\n", name(j.current()));
    }
}

// job.hpp has no progress event, so this part gives the engine an event enum of its own.
enum class update { progress };

void count_actions(const char *title, kind how)
{
    int entries = 0, exits = 0, redraws = 0;
    const auto redraw = [&] { ++redraws; };
    machine<state, update> j(state::running, {
        {state::running, update::progress, state::running, {}, redraw, how},
    });
    j.on_entry(state::running, [&] { ++entries; });
    j.on_exit(state::running, [&] { ++exits; });
    for (int i = 0; i < 3; ++i)
        j.post(update::progress);
    std::printf("%-14s %8d %8d %8d\n", title, redraws, exits, entries);
}

int main()
{
    trace_actions();
    std::printf("\nprogress x 3   row action     exit    entry\n");
    count_actions("internal row", kind::internal);
    count_actions("external row", kind::external);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra actions.cpp -o actions
./actions
# -> idle --start-->
# ->     entry of running     show progress bar
# ->   now running
# -> running --fail-->
# ->     exit of running      hide progress bar
# ->     entry of failed      show error
# ->   now failed
# -> failed --start-->
# ->     failed -> running    count a retry
# ->     entry of running     show progress bar
# ->   now running
# -> running --cancel-->
# ->     exit of running      hide progress bar
# ->     running -> idle      delete partial file
# ->   now idle
# ->
# -> progress x 3   row action     exit    entry
# -> internal row          3        0        0
# -> external row          3        3        3
```

</details>

Bốn điều đọc được từ output:

- `show progress bar` chạy ở cả hai lần vào `running`, vì nó là entry action. `count a retry` chỉ chạy một lần, ở cạnh `failed --start--> running`.
- Ở `running --cancel--> idle`, exit action chạy trước (`hide progress bar`), transition action chạy sau (`delete partial file`).
- Ở `failed --start--> running`, transition action chạy trước, entry action chạy sau. Ghép với ý trên thì ra thứ tự của cả ba loại.
- `idle --start--> running` không in exit action nào, vì `idle` không có exit action.

Thứ tự này cho phép dùng entry và exit như constructor và destructor của một state. Entry lấy tài nguyên, exit trả tài nguyên, nên tài nguyên tồn tại đúng trong thời gian máy ở state đó. Nếu entry của `running` mở file và exit đóng file, thì cả bốn đường ra khỏi `running` đều đóng file mà không dòng nào phải nhớ việc đó. Transition action của `cancel` chạy sau exit, nên lúc nó xóa file dở thì file đã đóng. Timer cũng dùng theo cách này (mục 8.3).

Một trong bốn đường ra đó là `pause`, và `resume` lại đi vào `running`. Vì vậy mỗi lần tạm dừng rồi chạy tiếp, exit đóng file và entry mở lại, nên entry phải mở ở chế độ ghi tiếp. Thứ gì phải sống qua cả `running` và `paused` thì không đặt được ở entry và exit của riêng `running`. Worker là ví dụ: nếu entry của `running` khởi động worker thì `resume` khởi động thêm một worker thứ hai. Việc đó phải gắn với hai dòng `start`, còn `resume` chỉ đánh thức worker đang chờ. Mục 10.3 cho thấy cách giải phóng một tài nguyên như vậy.

### 3.3. Internal transition

Có event cần một action mà không cần đổi state. Ví dụ, mỗi event `progress` vẽ lại thanh tiến độ trong khi job vẫn ở `running`. **Internal transition** làm đúng việc đó: action của dòng chạy, còn máy không rời và không vào lại state. Một dòng thường có state đích trùng với state hiện tại thì khác. Máy rời state rồi vào lại chính nó, nên exit và entry đều chạy. Dòng như vậy gọi là **external self-transition**.

Phần cuối của output ở mục 3.2 gửi 3 event `progress` qua mỗi loại dòng và đếm số lần từng action chạy. Với dòng internal, action của dòng chạy 3 lần, exit và entry không chạy lần nào. Với dòng external, cả ba đều chạy 3 lần. Với thanh tiến độ ở mục 3.2, dòng external làm mỗi event `progress` ẩn thanh rồi hiện lại. Nếu entry mở file và exit đóng file như ở mục 3.2, mỗi event `progress` còn đóng file rồi mở lại.

Như vậy có ba trường hợp máy giữ nguyên state sau một event. State cuối giống nhau, nhưng phần việc đã chạy thì khác:

<div align="center">

| Trường hợp | Bảng có dòng | Action của dòng | Exit và entry |
|:---|:---:|:---:|:---:|
| Event bị từ chối | Không | Không chạy | Không chạy |
| Internal transition | Có | Chạy | Không chạy |
| External self-transition | Có | Chạy | Chạy |

</div>

Mỗi thư viện viết hai loại dòng này một kiểu, nên phải tra tài liệu trước khi dùng:

- **Boost.MSM 1.74** có loại dòng riêng cho internal transition ([User Guide, mục Internal transitions](https://www.boost.org/doc/libs/1_74_0/libs/msm/doc/HTML/ch03s02.html#internal-transitions)). Một dòng thường có đích trùng nguồn thì chạy exit, action rồi entry ([`state_machine.hpp` dòng 457-474](https://github.com/boostorg/msm/blob/boost-1.74.0/include/boost/msm/back/state_machine.hpp#L457-L474)).
- **SCXML** coi transition không ghi `target` là transition không rời state: "If the transition does not contain a 'target', its exit set is empty." ([mục 3.13](https://www.w3.org/TR/scxml/#SelectingTransitions)). Thuộc tính `type="internal"` của SCXML là chuyện khác. Nó chỉ có tác dụng khi state nguồn chứa state đích bên trong. Với một state không có state con, transition có `target` là chính nó vẫn chạy cả exit và entry.

## 4. Xử lý một event

### 4.1. Các bước của một transition

Xử lý một event là một chuỗi bước cố định: tìm dòng, chạy exit, chạy transition action, gán state mới, chạy entry. Engine dưới đây làm đúng chuỗi đó. Nó không biết gì về job chép file: mọi thứ riêng của job nằm trong bảng đưa vào hàm tạo. Engine nhận `enum` state và `enum` event bất kỳ, và chỉ dùng được trong một thread:

<details>
<summary>Code (machine.hpp)</summary>

```cpp
// machine.hpp: a small state machine driven by a table of rows. It works with any state
// enum and any event enum. Include it; there is nothing to link.
// Single thread only: post() has no lock, so every call must come from the same thread.
#pragma once
#include <functional>
#include <map>
#include <optional>
#include <queue>
#include <utility>
#include <vector>

// external: exit action, transition action, new state, entry action.
// internal: only the transition action. The state is neither left nor entered.
enum class kind { external, internal };

template <class state, class event>
class machine {
public:
    using action = std::function<void()>;

    struct row {
        state from;
        event on;
        state to;
        std::function<bool()> guard{}; // empty means always true
        action run{};                  // empty means nothing to do
        kind how{kind::external};
    };

    // The entry action of the initial state does not run.
    machine(state initial, std::vector<row> table) : now(initial), rows(std::move(table)) {}

    void on_entry(state s, action a) { entry_of[s] = std::move(a); }
    void on_exit(state s, action a) { exit_of[s] = std::move(a); }
    void on_refused(std::function<void(state, event)> f) { refused = std::move(f); }

    state current() const { return now; }

    // The state that event e would lead to now, or nothing when e would be refused.
    // It runs the guards but no action.
    std::optional<state> target(event e) const
    {
        const row *r = find(e);
        if (r == nullptr) return std::nullopt;
        return r->to;
    }

    // Run to completion: an event posted from inside an action waits in the queue until
    // the current event is finished.
    // When an action throws, the exception reaches the caller of the outermost post().
    // The event being handled is lost. The events behind it stay in the queue, and the
    // next post() handles them before its own event.
    void post(event e)
    {
        waiting.push(e);
        if (busy) return;
        const busy_mark mark(busy);
        while (!waiting.empty()) {
            const event first = waiting.front();
            waiting.pop();
            step(first);
        }
    }

private:
    // Sets the flag, and clears it on every way out of post(), also on an exception.
    struct busy_mark {
        bool &flag;
        explicit busy_mark(bool &f) : flag(f) { flag = true; }
        ~busy_mark() { flag = false; }
    };

    // The first row in table order that fits the state and the event and whose guard
    // allows it. The guards of the rows after it do not run.
    const row *find(event e) const
    {
        for (const row &r : rows)
            if (r.from == now && r.on == e && (!r.guard || r.guard()))
                return &r;
        return nullptr;
    }

    void step(event e)
    {
        const row *r = find(e);
        if (r == nullptr) {
            if (refused) refused(now, e);
            return;
        }
        if (r->how == kind::internal) {
            call(r->run);
            return;
        }
        call(exit_of[now]); // a state without an action has an empty one here
        call(r->run);
        now = r->to;
        call(entry_of[now]);
    }

    static void call(const action &a)
    {
        if (a) a();
    }

    state now;
    std::vector<row> rows;
    std::map<state, action> entry_of, exit_of;
    std::function<void(state, event)> refused;
    std::queue<event> waiting;
    bool busy = false;
};
```

</details>

So với bảng ở mục 2.2, một dòng của engine có thêm ba phần. `guard` là điều kiện để dòng được chọn (mục 4.3). `run` là transition action. `how` cho biết dòng là external hay internal (mục 3.3). Entry và exit action được đăng ký riêng, vì chúng thuộc về state chứ không thuộc về dòng nào.

Mỗi lần gọi `post(e)` đi qua các bước sau:

<div align="center">

| Bước | Engine làm | Hệ quả | Trong code |
|:---:|:---|:---|:---|
| 1 | Đưa event vào cuối hàng đợi. Nếu máy đang xử lý event khác thì trả về ngay | Event gửi từ trong một action phải chờ (mục 4.2) | `if (busy) return` |
| 2 | Lấy event ở đầu hàng đợi | Event đến trước được xử lý trước | Vòng `while` trong `post` |
| 3 | Duyệt bảng từ trên xuống, lấy dòng đầu tiên đúng state, đúng event và có guard cho phép | Khi nhiều dòng cùng khớp, dòng đứng trước được chọn (mục 4.3) | `find` |
| 4 | Không có dòng nào thì gọi hàm đã đăng ký bằng `on_refused`, rồi sang bước 9 | Event bị từ chối, state giữ nguyên | Đầu `step` |
| 5 | Dòng internal thì chỉ chạy transition action, rồi sang bước 9 | State không bị rời, cũng không được vào lại | `kind::internal` |
| 6 | Chạy exit action của state cũ, rồi transition action của dòng | Lúc này `current()` vẫn trả về state cũ | `exit_of[now]`, `r->run` |
| 7 | Gán state mới | Từ đây `current()` trả về state mới | `now = r->to` |
| 8 | Chạy entry action của state mới | Tài nguyên của state mới được lấy | `entry_of[now]` |
| 9 | Quay lại bước 2 cho tới khi hàng đợi rỗng | Event gửi từ trong action được xử lý ở đây | Vòng `while` trong `post` |

</div>

Hình dưới đây vẽ các bước đó. Phần đáy hình so sánh state mà action đọc được trong engine này, trong SCXML và trong Boost.MSM:

<p align="center">
  <img src="images/step.svg" alt="Một bước xử lý một event: event rời hàng đợi, engine tìm dòng đầu tiên khớp. Không có dòng thì event bị từ chối. Dòng internal chỉ chạy transition action. Dòng external chạy exit, transition action, gán state mới, rồi entry. Xong mới lấy event kế tiếp">
</p>

Thời điểm gán state (bước 7) là một lựa chọn thật, và mỗi thư viện chọn một kiểu:

- **Engine ở đây** gán ngay trước entry action. Trong transition action, `current()` vẫn là state cũ.
- **SCXML** giữ một tập state đang hoạt động. Sau exit, nó bỏ state cũ khỏi tập. Ngay trước entry, nó thêm state mới vào tập ([mục 3.13](https://www.w3.org/TR/scxml/#SelectingTransitions)). Trong transition action, cả hai state đều không hoạt động.
- **Boost.MSM 1.74** cho chọn một trong bốn thời điểm: trước transition, sau exit, sau transition action, hay sau entry. Mặc định là sau entry ([mục Choosing when to switch active states](https://www.boost.org/doc/libs/1_74_0/libs/msm/doc/HTML/ch03s05.html#backend-state-switch)). Khi đó entry action của state mới vẫn đọc ra state cũ.

Vì vậy một action không nên đọc state hiện tại để biết phải làm gì. Transition action đã gắn với một dòng, nên nó biết sẵn state nguồn, event và state đích. Entry và exit action đã gắn với một state. Action viết như vậy chạy đúng với cả ba cách gán ở trên.

Engine còn hai chi tiết cần biết khi dùng. Thứ nhất, entry action của state ban đầu không chạy, vì hàm tạo chỉ gán state. SCXML thì vào state ban đầu như vào mọi state khác ([phụ lục D](https://www.w3.org/TR/scxml/#AlgorithmforSCXMLInterpretation)). Thứ hai, `target(e)` cho biết event `e` sẽ dẫn tới đâu mà không chạy action nào. Giao diện dùng được hàm này để bật hay tắt một nút.

### 4.2. Run-to-completion

Quy tắc **run-to-completion**: engine xử lý xong trọn một event, gồm cả exit, transition và entry action, rồi mới bắt đầu event kế tiếp. SCXML viết quy tắc này như sau: "an external event can only be processed when the processing of the previous external event has completed" ([phụ lục D](https://www.w3.org/TR/scxml/#AlgorithmforSCXMLInterpretation)).

Quy tắc này bị vi phạm khi một action gửi event cho chính máy của nó, và engine xử lý event đó ngay bằng lời gọi đệ quy. Chương trình dưới đây có hai tình huống như vậy. Trong tình huống thứ nhất, `fail` đưa job vào `failed`, và entry của `failed` viết báo cáo rồi xin `reset`. Trong tình huống thứ hai, `pause` đưa job vào `paused`, và entry của `paused` thấy ổ đích đã mất nên xin `cancel`.

Event bên trong được giao theo ba cách. Cách (a) và (b) gọi đệ quy, và chỉ khác nhau ở chỗ gán state: sau hay trước entry action. Cách (c) dùng engine ở mục 4.1:

<details>
<summary>Code</summary>

```cpp
// reenter.cpp: an entry action that asks for the next event, delivered in three ways.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra reenter.cpp -o reenter
//   ./reenter
#include <cstdio>
#include <functional>
#include <vector>
#include "job.hpp"
#include "machine.hpp"

int depth = 1; // how many entry actions are running, for the indentation

void say(const char *what, const char *which = "")
{
    std::printf("%*s%s%s\n", 4 * depth, "", what, which);
}

void refuse(state s, event e)
{
    std::printf("%*srefused: %s in %s\n", 4 * depth, "", name(e), name(s));
}

// The entry actions, the same for all engines. post is how an action asks for an event.
void enter(state s, const std::function<void(event)> &post)
{
    say("begin entry of ", name(s));
    ++depth;
    if (s == state::failed) {
        say("write report, then ask for reset");
        post(event::reset);
        say("show error");
    }
    if (s == state::paused) {
        say("target disk is gone, ask for cancel");
        post(event::cancel);
        say("show resume button");
    }
    --depth;
    say("end entry of ", name(s));
}

struct assign_last {
    state now = state::running;
    state current() const { return now; }
    void post(event e)
    {
        const auto to = next(now, e);
        if (!to) return refuse(now, e);
        enter(*to, [this](event inner) { post(inner); });
        now = *to;
    }
};

struct assign_first {
    state now = state::running;
    state current() const { return now; }
    void post(event e)
    {
        const auto to = next(now, e);
        if (!to) return refuse(now, e);
        now = *to;
        enter(*to, [this](event inner) { post(inner); });
    }
};

struct with_queue : machine<state, event> {
    with_queue() : machine(state::running, copy_table())
    {
        for (state s : all_states)
            on_entry(s, [this, s] { enter(s, [this](event inner) { post(inner); }); });
        on_refused(refuse);
    }
    static std::vector<row> copy_table()
    {
        std::vector<row> rows;
        for (const auto &r : table)
            rows.push_back({r.from, r.on, r.to});
        return rows;
    }
};

template <class engine>
void run(const char *title, event e)
{
    engine m;
    std::printf("  %s\n", title);
    m.post(e);
    std::printf("    final state: %s\n", name(m.current()));
}

int main()
{
    for (event e : {event::fail, event::pause}) {
        std::printf("running --%s-->\n", name(e));
        run<assign_last>("(a) recursive, state assigned after the entry action", e);
        run<assign_first>("(b) recursive, state assigned before the entry action", e);
        run<with_queue>("(c) machine.hpp, inner event queued", e);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra reenter.cpp -o reenter
./reenter
# -> running --fail-->
# ->   (a) recursive, state assigned after the entry action
# ->     begin entry of failed
# ->         write report, then ask for reset
# ->         refused: reset in running
# ->         show error
# ->     end entry of failed
# ->     final state: failed
# ->   (b) recursive, state assigned before the entry action
# ->     begin entry of failed
# ->         write report, then ask for reset
# ->         begin entry of idle
# ->         end entry of idle
# ->         show error
# ->     end entry of failed
# ->     final state: idle
# ->   (c) machine.hpp, inner event queued
# ->     begin entry of failed
# ->         write report, then ask for reset
# ->         show error
# ->     end entry of failed
# ->     begin entry of idle
# ->     end entry of idle
# ->     final state: idle
# -> running --pause-->
# ->   (a) recursive, state assigned after the entry action
# ->     begin entry of paused
# ->         target disk is gone, ask for cancel
# ->         begin entry of idle
# ->         end entry of idle
# ->         show resume button
# ->     end entry of paused
# ->     final state: paused
# ->   (b) recursive, state assigned before the entry action
# ->     begin entry of paused
# ->         target disk is gone, ask for cancel
# ->         begin entry of idle
# ->         end entry of idle
# ->         show resume button
# ->     end entry of paused
# ->     final state: idle
# ->   (c) machine.hpp, inner event queued
# ->     begin entry of paused
# ->         target disk is gone, ask for cancel
# ->         show resume button
# ->     end entry of paused
# ->     begin entry of idle
# ->     end entry of idle
# ->     final state: idle
```

</details>

Hình dưới đây vẽ tình huống `fail` theo thời gian, với giá trị của biến state `now` ở mỗi lúc:

<p align="center">
  <img src="images/nested.svg" alt="Entry của failed xin event reset. Cách a, gọi đệ quy và gán state sau entry: reset bị từ chối vì now còn là running, state cuối là failed. Cách b, gán state trước entry: máy vào idle rồi mới hiện lỗi. Cách c, qua hàng đợi: entry của failed chạy xong rồi máy mới vào idle">
</p>

Đặt hai tình huống cạnh nhau:

<div align="center">

| Cách giao event | `fail`, entry của `failed` xin `reset` | `pause`, entry của `paused` xin `cancel` |
|:---|:---|:---|
| (a) Đệ quy, gán state sau entry | `reset` bị từ chối, vì state còn là `running`. Máy dừng ở `failed` | Máy vào `idle`, rồi lời gọi ngoài ghi đè thành `paused` |
| (b) Đệ quy, gán state trước entry | Máy dừng ở `idle`, đúng. Nhưng `show error` chạy sau khi đã vào `idle` | Máy dừng ở `idle`, đúng. Nhưng `show resume button` chạy sau khi đã vào `idle` |
| (c) Qua hàng đợi | Đúng state, đúng thứ tự | Đúng state, đúng thứ tự |

</div>

Cách (a) hỏng theo hai kiểu từ cùng một nguyên nhân. Nếu state cũ không có dòng cho event bên trong thì event đó mất. Nếu state cũ có dòng thì event được xử lý, nhưng sau đó lời gọi ngoài ghi state của nó đè lên. Cách (b) sửa được state cuối, nhưng phần còn lại của entry action vẫn chạy khi máy đã sang state khác. Người dùng thấy thông báo lỗi của một job đang ở `idle`.

Với hàng đợi, mỗi bước có điểm bắt đầu và điểm kết thúc, và không bước nào nằm trong bước khác. Trong output của (c), mỗi `begin entry` có `end entry` của chính nó ngay sau, không xen state khác.

Hàng đợi có một cái giá: action gọi `post` không biết event của nó được nhận hay bị từ chối, vì `post` trả về trước khi event được xử lý. Action cần kết quả thì phải nhận nó sau, qua entry action của state đích hoặc qua hàm đăng ký bằng `on_refused`. Hàng đợi cũng không chặn vòng lặp. Nếu entry của hai state cứ gửi event dẫn sang nhau thì `post` không trả về, nên một vòng như vậy phải có ít nhất một event đến từ bên ngoài.

Một hàng đợi là đủ khi máy chỉ chạy trong một thread, vì khi đó mọi event phải chờ đều do action gửi. SCXML có hai hàng đợi: event do action gửi được xử lý trước event kế tiếp từ bên ngoài ([mục 3.13](https://www.w3.org/TR/scxml/#SelectingTransitions)). Sự phân biệt này có ý nghĩa khi thread khác cũng gửi event trong lúc một action đang chạy.

### 4.3. Guard

**Guard** là điều kiện gắn vào một dòng: dòng chỉ được chọn khi guard trả về `true`. Guard cần thiết khi cùng một cặp (state, event) dẫn tới hai nơi tùy theo dữ liệu. Ví dụ, job chỉ được chép tối đa ba lần. Ở `failed`, event `start` dẫn tới `running` nếu `attempts < 3`, và dẫn tới `gave_up` nếu `attempts >= 3`.

Khi có guard, state đầy đủ của máy là cặp (state, `attempts`), đúng như điều kiện ở mục 2.1. Cách viết này giữ bảng nhỏ, vì không phải tách `failed` thành ba state.

Guard là một câu hỏi, không phải một việc làm. Engine có thể gọi guard nhiều lần, gọi mà không chọn dòng đó, hay gọi chỉ vì có người hỏi `target`. Vì vậy guard cần theo ba quy tắc:

<div align="center">

| Quy tắc | Lý do |
|:---|:---|
| Chỉ đọc, không đổi gì | Guard chạy cả khi dòng của nó không được chọn, và cả khi event bị từ chối |
| Chạy nhanh, không chờ I/O hay lock | Guard chạy trước khi biết event có được nhận hay không, và mọi event sau phải chờ nó |
| Gọi lại ngay thì cho cùng câu trả lời | `target` và `post` có thể cùng hỏi về một event |

</div>

SCXML ghi quy tắc đầu tiên thành lời: "Conditional expressions in conformant SCXML documents SHOULD NOT have side effects." ([mục 5.9.1](https://www.w3.org/TR/scxml/#ConditionalExpressions)).

Chương trình dưới đây so hai cách viết guard. Cách đúng chỉ đọc `attempts`, và `attempts` tăng trong transition action của hai dòng `start`. Cách sai tăng `attempts` ngay trong guard. Lần chép nào cũng hỏng, và chương trình gửi `start` cho tới khi máy vào `gave_up`. Trước lần thử lại đầu tiên, nó làm một trong ba việc: không làm gì, hỏi `target(start)`, hoặc gửi `start` khi ổ đích chưa sẵn sàng:

<details>
<summary>Code</summary>

```cpp
// guards.cpp: a guard that only reads the attempt counter, and one that also changes it.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra guards.cpp -o guards
//   ./guards
#include <cstdio>
#include "machine.hpp"

// job.hpp has no state for "no more attempts", so this program has its own enums.
enum class state { idle, running, failed, gave_up };
enum class event { start, fail };

const char *name(state s)
{
    constexpr const char *names[]{"idle", "running", "failed", "gave_up"};
    return names[static_cast<int>(s)];
}

struct job {
    bool guard_counts;     // the one input that changes
    int attempts = 0;      // what the guards look at
    int copies = 0;        // how often a copy really began
    int guard_calls = 0;   // how often may_retry() ran
    int refusals = 0;
    bool disk_ready = true;
    machine<state, event> m;

    explicit job(bool counts)
        : guard_counts(counts),
          m(state::idle, {
              {state::idle, event::start, state::running, {}, [this] { begin_copy(); }},
              {state::running, event::fail, state::failed},
              {state::failed, event::start, state::running,
               [this] { return may_retry(); }, [this] { begin_copy(); }},
              {state::failed, event::start, state::gave_up,
               [this] { return attempts >= 3; }},
          })
    {
        m.on_refused([this](state, event) { ++refusals; });
    }
    job(const job &) = delete; // the rows hold a pointer to this object

    // The transition action of the two start rows. In a job with pause the entry action of
    // running would be wrong: resume enters running too, and it begins no copy.
    void begin_copy()
    {
        ++copies;
        if (!guard_counts) ++attempts; // right: count when a copy begins
    }

    bool may_retry()
    {
        ++guard_calls;
        if (guard_counts) return ++attempts < 3 && disk_ready; // wrong: count while testing
        return attempts < 3 && disk_ready;
    }
};

// What happens once, in failed, before the first retry.
void nothing(job &) {}
void ask(job &j) { j.m.target(event::start); }
void start_without_disk(job &j)
{
    j.disk_ready = false;
    j.m.post(event::start);
    j.disk_ready = true;
}

// Every copy fails. Start again until the machine gives up.
void run(const char *title, void (*before_first_retry)(job &), bool guard_counts)
{
    job j(guard_counts);
    j.m.post(event::start);
    j.m.post(event::fail);
    before_first_retry(j);
    j.m.post(event::start);
    while (j.m.current() == state::running) {
        j.m.post(event::fail);
        j.m.post(event::start);
    }
    std::printf("%-29s %-8s %6d %11d %13d %8d  %s\n", title,
                guard_counts ? "counts" : "reads", j.copies, j.guard_calls, j.copies - 1,
                j.refusals, name(j.m.current()));
}

int main()
{
    std::printf("%-29s %-8s %6s %11s %13s %8s  %s\n", "before the first retry", "guard",
                "copies", "guard calls", "retries taken", "refusals", "final state");
    for (bool guard_counts : {false, true}) {
        run("nothing", nothing, guard_counts);
        run("ask target(start)", ask, guard_counts);
        run("press start without the disk", start_without_disk, guard_counts);
    }
    std::printf("\nfailed after 1 copy, target(start) asked 4 times\n");
    for (bool guard_counts : {false, true}) {
        job j(guard_counts);
        j.m.post(event::start);
        j.m.post(event::fail);
        std::printf("  guard %-7s", guard_counts ? "counts:" : "reads:");
        for (int i = 0; i < 4; ++i)
            std::printf(" %s", name(*j.m.target(event::start)));
        std::printf("\n");
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra guards.cpp -o guards
./guards
# -> before the first retry        guard    copies guard calls retries taken refusals  final state
# -> nothing                       reads         3           3             2        0  gave_up
# -> ask target(start)             reads         3           4             2        0  gave_up
# -> press start without the disk  reads         3           4             2        1  gave_up
# -> nothing                       counts        3           3             2        0  gave_up
# -> ask target(start)             counts        2           3             1        0  gave_up
# -> press start without the disk  counts        2           3             1        1  gave_up
# ->
# -> failed after 1 copy, target(start) asked 4 times
# ->   guard reads:  running running running running
# ->   guard counts: running running gave_up gave_up
```

</details>

Cột `guard calls` lớn hơn cột `retries taken`, vì guard còn chạy khi nó trả về `false` và khi có người hỏi `target`. Ở hàng đầu, lần `start` thứ ba trong `failed` làm guard trả về `false`, và engine xét tiếp dòng dẫn tới `gave_up`. Cột cần so là `copies`, số lần chép thật:

<div align="center">

| Trước lần thử lại đầu tiên | Guard chỉ đọc | Guard tự đếm | Vì sao guard tự đếm cho kết quả đó |
|:---|---:|---:|:---|
| Không có gì | 3 | 3 | Nó bỏ sót lần chép đầu, vì dòng `idle --start--> running` không có guard. Nhưng nó tăng trước khi so, nên hai sai lệch bù nhau |
| Hỏi `target(start)` | 3 | 2 | Câu hỏi chạy guard và dùng mất một lượt |
| Gửi `start` khi ổ đích chưa sẵn sàng | 3 | 2 | Event bị từ chối, nhưng `++attempts` đứng bên trái `&&` nên đã chạy |

</div>

Trường hợp đầu là lý do lỗi này qua được một bài test đơn giản: chạy bình thường thì số lần chép vẫn đúng. Phần cuối của output cho thấy lỗi ở dạng rõ nhất. Hỏi `target(start)` bốn lần liền, guard chỉ đọc trả lời `running` cả bốn lần. Guard tự đếm trả lời `running` hai lần rồi `gave_up` hai lần, dù giữa các lần hỏi không có gì xảy ra.

`const` không chặn được lỗi này. Hàm `target` là `const` mà vẫn compile, vì guard là một `std::function` và nó đổi một object nằm ngoài máy.

Khi nhiều dòng của cùng một ô đều có guard trả về `true`, thứ tự trong bảng quyết định, và mỗi thư viện có một thứ tự riêng. SCXML lấy dòng đứng trước: "If more than one transition matches, the first one in document order will be taken." ([mục 3.1.1](https://www.w3.org/TR/scxml/#BasicState)). Boost.MSM 1.74 thử từ dưới lên: "the transition appearing last in the transition table gets selected first" ([mục Conflicting transitions](https://www.boost.org/doc/libs/1_74_0/libs/msm/doc/HTML/ch02s02.html#transition-conflict)). Engine ở mục 4.1 làm như SCXML. Để bảng không phụ thuộc vào thứ tự, viết các guard loại trừ nhau, như `attempts < 3` và `attempts >= 3`.

Ngược lại, khi không guard nào của ô trả về `true` thì event bị từ chối, như lúc ổ đích chưa sẵn sàng ở trên. Ô đó có dòng, nhưng lúc này máy xử lý event như ở một ô trống. Vì vậy trường hợp này cũng cần một trong bốn cách xử lý ở mục 2.3.

### 4.4. Exception trong action

Khi một action ném exception, máy dừng giữa hai state: những bước đã chạy không tự quay lại, những bước còn lại không chạy. Kết quả là state và tài nguyên có thể không khớp nhau.

Chương trình dưới đây đặt một bước có thể hỏng, là kiểm checksum của bản chép, vào bốn chỗ khác nhau. Bước này ném exception ở lần gọi đầu và chạy được ở lần sau. Sau mỗi lần, chương trình kiểm hai điều kiện: file mở khi và chỉ khi job ở `running`, và job ở `done` thì bản chép đã được kiểm:

<details>
<summary>Code</summary>

```cpp
// throws.cpp: a step that can fail, called inside a transition and before it.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra throws.cpp -o throws
//   ./throws
#include <cstdio>
#include <stdexcept>
#include "job.hpp"
#include "machine.hpp"

enum class place { in_exit, in_transition, in_entry, before_post }; // the one input

struct job {
    place where;
    bool file_open = false;
    bool verified = false;
    bool bad_read = true; // the first verify() fails, a later one passes
    machine<state, event> m;

    explicit job(place p)
        : where(p),
          m(state::idle, {
              {state::idle, event::start, state::running},
              {state::running, event::finish, state::done, {},
               [this] { verify_if(place::in_transition); }},
              {state::running, event::fail, state::failed},
          })
    {
        m.on_entry(state::running, [this] { file_open = true; });
        m.on_exit(state::running, [this] {
            verify_if(place::in_exit);
            if (!file_open) std::printf("    exit of running closes a closed file\n");
            file_open = false;
        });
        m.on_entry(state::done, [this] { verify_if(place::in_entry); });
        m.on_refused([](state s, event e) {
            std::printf("    refused: %s in %s\n", name(e), name(s));
        });
    }
    job(const job &) = delete; // the rows hold a pointer to this object

    void verify_if(place here)
    {
        if (here == where) verify();
    }
    void verify()
    {
        const bool bad = bad_read;
        bad_read = false;
        if (bad) throw std::runtime_error("checksum mismatch");
        verified = true;
    }

    void show(const char *when) const
    {
        const bool file_ok = (m.current() == state::running) == file_open;
        const bool done_ok = m.current() != state::done || verified;
        std::printf("  %-14s %-8s file %-7s copy %-13s %s\n", when, name(m.current()),
                    file_open ? "open," : "closed,",
                    verified ? "verified," : "not verified,",
                    file_ok && done_ok ? "consistent" : "INCONSISTENT");
    }
};

// The three wrong places: verify() runs inside the transition that finish starts.
void verify_inside(const char *title, place where)
{
    job j(where);
    j.m.post(event::start);
    std::printf("%s\n", title);
    try {
        j.m.post(event::finish);
    } catch (const std::runtime_error &e) {
        std::printf("    caught: %s\n", e.what());
    }
    j.show("after throw");
    j.m.post(event::finish);
    j.show("next finish");
}

// The right place: verify() runs first, and its result becomes the event.
void verify_first()
{
    job j(place::before_post);
    j.m.post(event::start);
    std::printf("before any transition\n");
    event result = event::finish;
    try {
        j.verify();
    } catch (const std::runtime_error &e) {
        std::printf("    caught: %s\n", e.what());
        result = event::fail;
    }
    j.m.post(result);
    j.show("after result");
    j.m.post(event::finish);
    j.show("next finish");
}

// An event that waits in the queue when an action throws is handled by the next post().
void throw_with_queue()
{
    machine<state, event> m(state::running, {
        {state::running, event::finish, state::done},
        {state::done, event::reset, state::idle},
        {state::idle, event::start, state::running},
    });
    m.on_entry(state::done, [&m] {
        m.post(event::reset);
        throw std::runtime_error("disk full");
    });
    std::printf("reset is queued, then the entry action of done throws\n");
    try {
        m.post(event::finish);
    } catch (const std::runtime_error &e) {
        std::printf("    caught: %s\n", e.what());
    }
    std::printf("  after throw    %s\n", name(m.current()));
    m.post(event::start);
    std::printf("  next start     %s\n", name(m.current()));
}

int main()
{
    verify_inside("in the exit action of running", place::in_exit);
    verify_inside("in the transition action", place::in_transition);
    verify_inside("in the entry action of done", place::in_entry);
    verify_first();
    throw_with_queue();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra throws.cpp -o throws
./throws
# -> in the exit action of running
# ->     caught: checksum mismatch
# ->   after throw    running  file open,   copy not verified, consistent
# ->   next finish    done     file closed, copy verified,     consistent
# -> in the transition action
# ->     caught: checksum mismatch
# ->   after throw    running  file closed, copy not verified, INCONSISTENT
# ->     exit of running closes a closed file
# ->   next finish    done     file closed, copy verified,     consistent
# -> in the entry action of done
# ->     caught: checksum mismatch
# ->   after throw    done     file closed, copy not verified, INCONSISTENT
# ->     refused: finish in done
# ->   next finish    done     file closed, copy not verified, INCONSISTENT
# -> before any transition
# ->     caught: checksum mismatch
# ->   after result   failed   file closed, copy not verified, consistent
# ->     refused: finish in failed
# ->   next finish    failed   file closed, copy not verified, consistent
# -> reset is queued, then the entry action of done throws
# ->     caught: disk full
# ->   after throw    done
# ->   next start     running
```

</details>

<div align="center">

| Exception xảy ra ở | State sau đó | Tài nguyên có khớp state | `finish` kế tiếp |
|:---|:---|:---|:---|
| Exit của `running` | `running` | Khớp: file còn mở | Chạy lại được |
| Transition action | `running` | Không khớp: file đã đóng | Exit chạy lần thứ hai, trên file đã đóng |
| Entry của `done` | `done` | Không khớp: bản chép chưa được kiểm | Bị từ chối, nên lỗi ở lại |
| Bên ngoài máy, trước khi gửi event | `failed` | Khớp: file đã đóng | Bị từ chối, đúng như mong muốn |

</div>

Ba chỗ đầu khác nhau vì lệnh gán `now` nằm giữa transition action và entry action. Exception đến trước lệnh gán thì state còn là `running`, đến sau thì state đã là `done`. Khi exception xảy ra trong exit, state và tài nguyên vẫn khớp nhau. Lý do duy nhất là bước kiểm đứng đầu exit action, lúc chưa có gì thay đổi. Nếu exception đến sau khi file đã đóng, kết quả sẽ giống trường hợp transition action.

Cách đúng là cách thứ tư. Bước có thể hỏng chạy trước khi máy bắt đầu một transition, và kết quả của nó trở thành một event: thành công thì gửi `finish`, thất bại thì gửi `fail`. Lỗi khi đó đi theo một dòng của bảng và dẫn tới một state có thật. Action trong máy chỉ giữ những việc không hỏng, hoặc hỏng mà tự xử lý được.

Phần cuối của output cho thấy exception không xóa hàng đợi. Entry của `done` gửi `reset` rồi ném exception. Lần `post(start)` sau đó xử lý `reset` trước, đưa job từ `done` về `idle`, rồi mới xử lý `start`. State cuối vì thế là `running`. Bảng dùng trong trường hợp này không có dòng cho `start` ở `done`, nên nếu `reset` đã mất thì `start` phải bị từ chối. Nơi nào bắt exception của `post` cần tính tới các event còn đang chờ này.

SCXML cũng biến lỗi thành event. Khi một action lỗi, phần còn lại của khối action đó bị bỏ, các khối khác vẫn chạy ([mục 4.9](https://www.w3.org/TR/scxml/#EvaluationofExecutableContent)). Lỗi được đưa vào hàng đợi trong và được xử lý như mọi event khác ([mục 3.12.2](https://www.w3.org/TR/scxml/#ErrorEvents)).

## 5. State tương đương

### 5.1. Chuỗi event phân biệt

Hai state là một khi không có cách nào phân biệt chúng từ bên ngoài. Cách phân biệt là gửi cùng một chuỗi event vào hai bản của máy, một bản bắt đầu ở state này, một bản bắt đầu ở state kia. Sau mỗi event, so hai điều quan sát được: nhãn người dùng thấy, và event có bị từ chối hay không. Moore gọi việc này là một thí nghiệm (experiment) trên máy ([Moore 1956, phần mở đầu](https://www.cs.cmu.edu/~cdm/resources/Moore1956-gedanken-experiments.pdf#page=2)).

Chuỗi cho hai kết quả khác nhau là **chuỗi event phân biệt** hai state đó. Nếu không có chuỗi nào như vậy thì hai state **tương đương** (equivalent), và một trong hai là thừa.

Ví dụ, ai đó thêm state `running_again` cho lần chép lại sau lỗi. Người dùng vẫn thấy nhãn `copying` như ở `running`. State này có cần hay không tùy vào các dòng đi ra từ nó:

<div align="center">

| `running_again` khác `running` ở đâu | Chuỗi phân biệt | Kết luận |
|:---|:---|:---|
| Không khác dòng nào có thể quan sát được | Không có | Hai state tương đương, `running_again` thừa |
| `fail` dẫn về `idle` thay vì `failed` | `fail`: một bên hiện lỗi, một bên sẵn sàng cho lần mới | Hai state khác nhau, `running_again` cần thiết |

</div>

Đây là một quy tắc dùng được khi review: người thêm một state phải chỉ ra được chuỗi event phân biệt nó với state gần giống nhất. Không chỉ ra được thì phần khác nhau nằm ở chỗ khác, thường là một transition action (mục 3.1).

State thừa có giá của nó. Mỗi dòng đi ra từ `running` phải có một bản ở `running_again`. Sửa một bên mà quên bên kia thì hai lần chép hành xử khác nhau, và lỗi chỉ lộ ra khi chép lại.

### 5.2. Tối thiểu hóa

Thử hết mọi chuỗi event để tìm state thừa thì tốn, vì số chuỗi tăng theo lũy thừa của độ dài. Thuật toán tách nhóm (partition refinement) của Moore đi theo chiều ngược lại. Nó coi mọi state cùng nhãn là một, rồi tách dần khi thấy bằng chứng chúng khác nhau:

1. **Bỏ state không tới được** từ state ban đầu. Máy không bao giờ ở những state đó, nhưng mỗi state như vậy vẫn có thể giữ riêng một nhóm. Mục 9.1 có phép kiểm tìm ra chúng (`unreachable`).
2. **Vòng 0.** Xếp các state cùng nhãn vào một nhóm.
3. **Mỗi vòng sau.** Hai state được ở lại cùng nhóm nếu với từng event, hoặc cả hai cùng từ chối, hoặc đích của cả hai nằm trong cùng một nhóm của vòng trước.
4. **Dừng** khi một vòng không tách thêm nhóm nào. Mỗi nhóm còn lại là một state của máy tối thiểu.

Chương trình dưới đây chạy thuật toán trên job có thêm hai state cho lần chép lại, `running_again` và `paused_again`. Nó xét hai bảng chỉ khác nhau một ô: `running_again` + `fail` dẫn tới `failed` ở bảng thứ nhất, và dẫn tới `idle` ở bảng thứ hai. Để kiểm kết quả, chương trình còn thử mọi chuỗi từ 0 tới 6 event theo một cách không dùng tới các nhóm:

<details>
<summary>Code</summary>

```cpp
// minimize.cpp: which states of a machine are really different?
// Partition refinement (Moore) finds the groups, then every short event list checks them.
// Build and run: g++ -std=c++17 -O2 -Wall -Wextra minimize.cpp -o minimize && ./minimize
#include "job.hpp"
#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

enum attempt { idle, running, paused, running_again, paused_again, done, failed };
constexpr int n = 7;
constexpr int no = -1; // refused
constexpr const char *id[n]{"idle",         "running", "paused", "running_again",
                            "paused_again", "done",    "failed"};

// What the user sees: states with the same number show the same label.
using partition = std::array<int, n>;
constexpr partition label{0, 1, 2, 1, 2, 3, 4};
constexpr const char *label_name[]{"ready", "copying", "paused", "done", "failed"};

using machine = std::array<std::array<int, all_events.size()>, n>;
constexpr machine first{{
    // start, pause, resume, finish, fail, cancel, reset
    {running, no, no, no, no, no, no},              // idle
    {no, paused, no, done, failed, idle, no},       // running
    {no, no, running, no, no, idle, no},            // paused
    {no, paused_again, no, done, failed, idle, no}, // running_again
    {no, no, running_again, no, no, idle, no},      // paused_again
    {no, no, no, no, no, no, idle},                 // done
    {running_again, no, no, no, no, no, idle},      // failed
}};

int step(const machine &m, int s, event e)
{
    return m[s][static_cast<int>(e)];
}

std::string row_text(const machine &m, int s)
{
    std::string text;
    for (event e : all_events)
        if (step(m, s, e) != no)
            text += std::string(" ") + name(e) + "->" + id[step(m, s, e)];
    return text;
}

// How many states some event list reaches from idle. The algorithm works on these only.
int reachable(const machine &m)
{
    std::array<bool, n> seen{};
    seen[idle] = true;
    for (int round = 1; round < n; ++round)
        for (int s = 0; s < n; ++s)
            for (event e : all_events)
                if (seen[s] && step(m, s, e) != no)
                    seen[step(m, s, e)] = true;
    return std::count(seen.begin(), seen.end(), true);
}

int count(const partition &group)
{
    return *std::max_element(group.begin(), group.end()) + 1;
}

// One round: two states stay together when they were together and every event is refused
// in both or leads both to the same group.
partition split(const machine &m, const partition &group)
{
    std::map<std::vector<int>, int> number;
    partition result{};
    for (int s = 0; s < n; ++s) {
        std::vector<int> key{group[s]};
        for (event e : all_events)
            key.push_back(step(m, s, e) == no ? no : group[step(m, s, e)]);
        result[s] = number.try_emplace(key, number.size()).first->second;
    }
    return result;
}

void print_round(std::size_t round, const partition &group)
{
    printf("round %zu, %d groups:", round, count(group));
    for (int g = 0; g < count(group); ++g) {
        const char *before = " {";
        for (int s = 0; s < n; ++s)
            if (group[s] == g) {
                printf("%s%s", before, id[s]);
                before = " ";
            }
        printf("}");
    }
    printf("\n");
}

// Everything the user sees while the events of the list are sent, one after the other.
std::vector<std::string> observe(const machine &m, int s, const std::vector<event> &list)
{
    std::vector<std::string> seen{label_name[label[s]]};
    for (event e : list) {
        int to = step(m, s, e);
        s = to == no ? s : to;
        seen.push_back(to == no ? "refused" : label_name[label[s]]);
    }
    return seen;
}

void examine(const machine &m)
{
    printf("reachable from idle: %d of %d states\n", reachable(m), n);
    std::vector<partition> rounds{label, split(m, label)};
    while (count(rounds.back()) > count(rounds[rounds.size() - 2]))
        rounds.push_back(split(m, rounds.back()));
    for (std::size_t r = 0; r < rounds.size(); ++r)
        print_round(r, rounds[r]);

    std::vector<std::vector<event>> lists{{}}; // all lists up to n-1 events, shortest first
    for (std::size_t i = 0; lists[i].size() < n - 1; ++i)
        for (event e : all_events) {
            lists.push_back(lists[i]);
            lists.back().push_back(e);
        }

    int pairs = 0, same_text = 0, agree = 0;
    std::size_t runs = 0, longest = 0;
    for (int a = 0; a < n; ++a)
        for (int b = a + 1; b < n; ++b) {
            auto hit = std::find_if(lists.begin(), lists.end(), [&](const auto &list) {
                ++runs;
                return observe(m, a, list) != observe(m, b, list);
            });
            std::size_t together = std::count_if(rounds.begin(), rounds.end(),
                                                 [&](auto &g) { return g[a] == g[b]; });
            bool differ = hit != lists.end();
            agree += together == (differ ? hit->size() : rounds.size());
            longest = std::max(longest, differ ? hit->size() : 0);
            same_text += row_text(m, a) == row_text(m, b);
            ++pairs;
            if (label[a] != label[b])
                continue;
            printf("%s / %s: %s", id[a], id[b], differ ? "told apart by" : "equivalent");
            if (differ) {
                for (event e : *hit)
                    printf(" %s", name(e));
                printf(", seen at the end: %s / %s", observe(m, a, *hit).back().c_str(),
                       observe(m, b, *hit).back().c_str());
            }
            printf("\n");
        }
    printf("pairs with equal rows as text: %d of %d\n", same_text, pairs);
    printf("check: %zu lists of 0 to %d events, %zu runs, ", lists.size(), n - 1, runs);
    printf("groups confirmed for %d of %d pairs\n", agree, pairs);
    printf("longest list needed: %zu events, bound: %d\n", longest, n - 1);
}

int main()
{
    printf("== running_again --fail--> failed\n");
    for (int s : {running, running_again, paused, paused_again})
        printf("%-13s:%s\n", id[s], row_text(first, s).c_str());
    examine(first);

    printf("\n== running_again --fail--> idle\n");
    machine second = first;
    second[running_again][static_cast<int>(event::fail)] = idle; // the only change
    examine(second);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra minimize.cpp -o minimize && ./minimize
# -> == running_again --fail--> failed
# -> running      : pause->paused finish->done fail->failed cancel->idle
# -> running_again: pause->paused_again finish->done fail->failed cancel->idle
# -> paused       : resume->running cancel->idle
# -> paused_again : resume->running_again cancel->idle
# -> reachable from idle: 7 of 7 states
# -> round 0, 5 groups: {idle} {running running_again} {paused paused_again} {done} {failed}
# -> round 1, 5 groups: {idle} {running running_again} {paused paused_again} {done} {failed}
# -> running / running_again: equivalent
# -> paused / paused_again: equivalent
# -> pairs with equal rows as text: 0 of 21
# -> check: 137257 lists of 0 to 6 events, 274533 runs, groups confirmed for 21 of 21 pairs
# -> longest list needed: 0 events, bound: 6
# ->
# -> == running_again --fail--> idle
# -> reachable from idle: 7 of 7 states
# -> round 0, 5 groups: {idle} {running running_again} {paused paused_again} {done} {failed}
# -> round 1, 6 groups: {idle} {running} {paused paused_again} {running_again} {done} {failed}
# -> round 2, 7 groups: {idle} {running} {paused} {running_again} {paused_again} {done} {failed}
# -> round 3, 7 groups: {idle} {running} {paused} {running_again} {paused_again} {done} {failed}
# -> running / running_again: told apart by fail, seen at the end: failed / ready
# -> paused / paused_again: told apart by resume fail, seen at the end: failed / ready
# -> pairs with equal rows as text: 0 of 21
# -> check: 137257 lists of 0 to 6 events, 52 runs, groups confirmed for 21 of 21 pairs
# -> longest list needed: 2 events, bound: 6
```

</details>

Cả 7 state đều tới được từ `idle`, nên bước 1 không bỏ state nào. Với bảng thứ nhất, vòng 1 không tách gì, nên thuật toán dừng với 5 nhóm. `running_again` nhập vào `running`, và `paused_again` nhập vào `paused`. Bảng có 16 dòng, mất 4 dòng của `running_again` và 2 dòng của `paused_again`, còn 10 dòng. Đó chính là bảng ở mục 2.2.

So hai state bằng cách so chữ trong bảng thì không thấy điều này. `running` và `running_again` chỉ khác nhau ở một chỗ: `pause` dẫn tới `paused` hay `paused_again`. `paused` và `paused_again` cũng chỉ khác nhau ở một chỗ: `resume` dẫn tới `running` hay `running_again`. Mỗi cặp khác nhau chỉ vì tên của cặp kia. 7 state tạo thành $7 \cdot 6 / 2 = 21$ cặp, và không cặp nào có các dòng giống hệt nhau (`0 of 21`). Thuật toán so nhóm của đích chứ không so tên của đích, nên việc hai cặp phụ thuộc lẫn nhau không ảnh hưởng tới nó.

Với bảng thứ hai, một ô thay đổi làm tách cả hai cặp, mỗi vòng một cặp:

<div align="center">

| Vòng | Số nhóm | Cặp bị tách | Event làm lộ khác biệt | Đích của hai bên |
|:---:|---:|:---|:---|:---|
| 0 | 5 | Chưa có | | Nhóm xếp theo nhãn |
| 1 | 6 | `running` và `running_again` | `fail` | `failed` và `idle`, khác nhóm từ vòng 0 |
| 2 | 7 | `paused` và `paused_again` | `resume` | `running` và `running_again`, vừa khác nhóm ở vòng 1 |
| 3 | 7 | Không có, thuật toán dừng | | |

</div>

Vòng mà một cặp bị tách cũng là độ dài của chuỗi phân biệt ngắn nhất. Lý do là sau vòng $r$, hai state ở cùng nhóm khi và chỉ khi không chuỗi nào dài tới $r$ event phân biệt được chúng:

- Vòng 0 chỉ so nhãn, tức là chỉ thử chuỗi rỗng.
- Vòng $r + 1$ gửi một event vào cả hai state, rồi xem hai đích có cùng nhóm ở vòng $r$ không. Nói cách khác, nó hỏi có chuỗi nào dài tới $r$ phân biệt được hai đích không. Một event rồi một chuỗi dài tới $r$ ghép thành một chuỗi dài tới $r + 1$.

Trong lab, `running` và `running_again` cần một event là `fail`. `paused` và `paused_again` cần hai event là `resume fail`: event đầu đưa về cặp đã tách, event sau làm lộ khác biệt. Ở cuối chuỗi, một máy hiện `failed`, máy kia hiện `ready`, là nhãn của `idle`.

Số vòng có giới hạn. Mỗi vòng có tách làm số nhóm tăng ít nhất một. Số nhóm ít nhất là 1 và nhiều nhất là $n$, với $n$ là số state. Vì vậy có nhiều nhất $n - 1$ vòng tách, và hai state không tương đương luôn có một chuỗi phân biệt không dài quá $n - 1$ event. Moore chứng minh chặn này cho máy mà mọi cặp state đều phân biệt được ([Theorem 6](https://www.cs.cmu.edu/~cdm/resources/Moore1956-gedanken-experiments.pdf#page=18)). Máy trong lab có 7 state, nên thử mọi chuỗi tới 6 event là đủ. Thực tế còn cần ít hơn: vòng 0 đã có 5 nhóm, nên còn nhiều nhất $7 - 5 = 2$ vòng tách, và bảng thứ hai dùng hết cả hai.

Phần `check` của output là phép kiểm độc lập. Với 7 event có $\sum_{i=0}^{6} 7^i = 137257$ chuỗi dài từ 0 tới 6. Với cả 21 cặp state, hai cách cho cùng kết quả. Hai state ở cùng nhóm khi và chỉ khi không chuỗi nào phân biệt được chúng. Nếu phân biệt được thì vòng tách bằng độ dài chuỗi ngắn nhất.

Số lần chạy của hai bảng khác nhau nhiều, vì mỗi cặp dừng ở chuỗi phân biệt đầu tiên. Chương trình thử chuỗi ngắn trước. Các chuỗi cùng độ dài thì theo thứ tự event `start`, `pause`, `resume`, `finish`, `fail`, `cancel`, `reset`. 19 cặp khác nhãn dừng ngay ở chuỗi rỗng, là chuỗi thứ nhất. Ở bảng thứ nhất, hai cặp tương đương phải thử hết mọi chuỗi: $19 + 2 \cdot 137257 = 274533$ lần. Ở bảng thứ hai, hai cặp đó dừng ở `fail`, là chuỗi thứ $1 + 5 = 6$, và ở `resume fail`, là chuỗi thứ $1 + 7 + 2 \cdot 7 + 5 = 27$. Tổng cộng là $19 + 6 + 27 = 52$ lần.

Gọi $|E|$ là số event. Trường hợp xấu nhất, thuật toán của Moore tốn $O(|E| \cdot n^2)$, còn thuật toán của Hopcroft tốn $O(|E| \cdot n \log n)$ ([Berstel và cộng sự, mục 4.1 và Proposition 5.3](https://arxiv.org/pdf/1010.5318v3)). Với máy viết tay thì khác biệt này không đáng kể: 50 state và 50 event cho $50 \cdot 50^2 = 125000$ lần tra bảng.

Với automaton dùng để nhận dạng chuỗi ký tự, định lý Myhill-Nerode cho biết trước máy tối thiểu có bao nhiêu state. Hai chuỗi thuộc cùng một lớp nếu nối thêm chuỗi nào vào cả hai thì hai kết quả cũng giống nhau: cùng được chấp nhận, hoặc cùng không. Số state của máy tối thiểu bằng số lớp như vậy ([Theorem 2.5](https://www.cs.columbia.edu/~tal/3261/fall24/Handouts/3_Myhill_Nerode.pdf#page=2)).

## 6. Giới hạn của FSM

### 6.1. Bộ nhớ hữu hạn

Một máy có $k$ state chỉ phân biệt được $k$ tình huống. Việc nào phải nhớ một con số không có giới hạn trên thì FSM không làm được. Ví dụ là kiểm các dấu ngoặc có lồng nhau đúng không: máy phải nhớ còn bao nhiêu dấu mở chưa đóng, và số đó có thể lớn tùy ý. Máy này đọc mỗi ký tự như một event, rồi trả lời đúng hay sai theo state cuối. Vì vậy nó có thêm tập state kết thúc $F$ (mục 2.1), là `accept` trong chương trình ở dưới.

Lập luận dùng nguyên lý chuồng bồ câu (pigeonhole principle):

1. Lấy một máy bất kỳ có $k$ state. Cho nó đọc 0 dấu mở, 1 dấu mở, và cứ thế tới $k$ dấu mở. Đó là $k + 1$ chuỗi.
2. Máy chỉ có $k$ state, nên có hai số $i < j$ mà $i$ dấu mở và $j$ dấu mở đưa máy tới cùng một state.
3. Từ state đó, cho máy đọc tiếp $i$ dấu đóng. Bước tiếp theo chỉ phụ thuộc vào state và ký tự đọc vào, nên hai lần chạy kết thúc ở cùng một state và cho cùng câu trả lời.
4. Nhưng $i$ dấu mở rồi $i$ dấu đóng là đúng, còn $j$ dấu mở rồi $i$ dấu đóng là sai. Máy trả lời sai đúng một trong hai.

Chương trình dưới đây có hai phần. Phần một dựng một máy hợp lý: các state từ 0 tới $k - 2$ nhớ độ sâu, state cuối nghĩa là đã gặp một dấu đóng thừa. Sau đó nó tìm chuỗi ngắn nhất mà máy này trả lời sai. Phần hai áp dụng lập luận trên cho 1000 máy ngẫu nhiên với mỗi $k$:

<details>
<summary>Code</summary>

```cpp
// brackets.cpp: no machine with k states can check brackets that nest to any depth.
// Build and run: g++ -std=c++17 -O2 -Wall -Wextra brackets.cpp -o brackets && ./brackets
#include <algorithm>
#include <array>
#include <cstdio>
#include <queue>
#include <random>
#include <set>
#include <string>
#include <vector>

struct machine {
    std::vector<std::array<int, 2>> next; // next[s][0] after '(', next[s][1] after ')'
    std::vector<bool> accept;
};

bool accepts(const machine &m, const std::string &input)
{
    int s = 0;
    for (char c : input)
        s = m.next[s][c == ')'];
    return m.accept[s];
}

// The same loop with a counter instead of a state: -1 means a ')' had no '('.
int count_step(int depth, char c)
{
    if (depth < 0)
        return depth;
    return c == '(' ? depth + 1 : depth - 1;
}

bool counter_accepts(const std::string &input)
{
    int depth = 0;
    for (char c : input)
        depth = count_step(depth, c);
    return depth == 0;
}

// The definition, without a counter: remove "()" until none is left.
bool nests(std::string input)
{
    for (auto at = input.find("()"); at != std::string::npos; at = input.find("()"))
        input.erase(at, 2);
    return input.empty();
}

// States 0..k-2 store the depth, state k-1 means "a ')' had no '('".
// The last depth state saturates: one more '(' stays there.
machine depth_machine(int k)
{
    machine m{std::vector<std::array<int, 2>>(k, {k - 1, k - 1}), std::vector<bool>(k)};
    for (int depth = 0; depth <= k - 2; ++depth)
        m.next[depth] = {std::min(depth + 1, k - 2), depth == 0 ? k - 1 : depth - 1};
    m.accept[0] = true;
    return m;
}

machine random_machine(int k, std::mt19937 &rng)
{
    machine m;
    for (int s = 0; s < k; ++s) {
        m.next.push_back({static_cast<int>(rng() % k), static_cast<int>(rng() % k)});
        m.accept.push_back(rng() % 2);
    }
    return m;
}

// Breadth first over (state of the machine, real depth): the first hit is the shortest.
std::string shortest_mistake(const machine &m)
{
    struct node {
        int state, depth;
        std::string input;
    };
    std::queue<node> todo;
    std::set<std::pair<int, int>> seen{{0, 0}};
    todo.push({0, 0, ""});
    while (m.accept[todo.front().state] == (todo.front().depth == 0)) {
        node at = todo.front();
        todo.pop();
        for (char c : {'(', ')'}) {
            node to{m.next[at.state][c == ')'], count_step(at.depth, c), at.input + c};
            if (seen.insert({to.state, to.depth}).second)
                todo.push(to);
        }
    }
    return todo.front().input;
}

// The first i < j for which i and j opening brackets lead to the same state.
std::pair<int, int> same_state(const machine &m)
{
    std::vector<int> visited{0};
    while (true) {
        int s = m.next[visited.back()][0];
        auto before = std::find(visited.begin(), visited.end(), s);
        if (before != visited.end())
            return {before - visited.begin(), visited.size()};
        visited.push_back(s);
    }
}

int main()
{
    int counter_right = 0;
    for (int k : {4, 8, 16}) {
        machine m = depth_machine(k);
        std::string input = shortest_mistake(m);
        auto [i, j] = same_state(m);
        printf("k = %2d: wrong after %2zu brackets, says %s: %s\n", k, input.size(),
               accepts(m, input) ? "yes" : "no", input.c_str());
        printf("        %d and %d times '(' lead to the same state\n", i, j);
        counter_right += counter_accepts(input) == nests(input);
    }
    printf("counter: right on %d of these 3 inputs\n\n", counter_right);

    std::mt19937 rng(1);
    for (int k : {4, 16, 64}) {
        int same = 0, caught = 0, largest_j = 0;
        for (int run = 0; run < 1000; ++run) {
            machine m = random_machine(k, rng);
            auto [i, j] = same_state(m);
            bool good = accepts(m, std::string(i, '(') + std::string(i, ')'));
            bool bad = accepts(m, std::string(j, '(') + std::string(i, ')'));
            same += good == bad;
            caught += !good || bad;
            largest_j = std::max(largest_j, j);
        }
        printf("k = %2d: 1000 random machines, same verdict %d, caught %d, largest j %d\n",
               k, same, caught, largest_j);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra brackets.cpp -o brackets && ./brackets
# -> k =  4: wrong after  5 brackets, says yes: ((())
# ->         2 and 3 times '(' lead to the same state
# -> k =  8: wrong after 13 brackets, says yes: ((((((())))))
# ->         6 and 7 times '(' lead to the same state
# -> k = 16: wrong after 29 brackets, says yes: ((((((((((((((())))))))))))))
# ->         14 and 15 times '(' lead to the same state
# -> counter: right on 3 of these 3 inputs
# ->
# -> k =  4: 1000 random machines, same verdict 1000, caught 1000, largest j 4
# -> k = 16: 1000 random machines, same verdict 1000, caught 1000, largest j 12
# -> k = 64: 1000 random machines, same verdict 1000, caught 1000, largest j 27
```

</details>

Máy 4 state nói `((())` là đúng. Nó nhớ được độ sâu tới 2, nên dấu mở thứ ba không làm state thay đổi, và máy quên mất dấu đó. Tổng quát, chuỗi sai ngắn nhất của máy này gồm $k - 1$ dấu mở và $k - 2$ dấu đóng, dài $2k - 3$: 5, 13 và 29 với $k$ là 4, 8 và 16. Thêm state chỉ đẩy lỗi ra xa hơn. Dòng output dưới mỗi chuỗi là cặp $(i, j)$ của lập luận, với $i = k - 2$ và $j = k - 1$.

Ở phần hai, cả 1000 máy với mỗi $k$ cho cùng câu trả lời ở hai chuỗi (`same verdict`), nên đều trả lời sai một chuỗi (`caught`). Giá trị $j$ lớn nhất không vượt quá $k$, đúng như bước 2 của lập luận.

Cách sửa là thêm một biến đếm bên cạnh máy. Hàm đếm trong chương trình (`counter`) trả lời đúng cả ba chuỗi trên. Khi đó con số phải nhớ nằm trong một số nguyên, thay vì nằm trong số state của bảng.

Trong lý thuyết, những tập chuỗi mà một automaton hữu hạn nhận dạng được cũng là những tập mà regex mô tả được ([Kleene, Theorem 3.3 trong Erickson](https://jeffe.cs.illinois.edu/teaching/algorithms/models/03-automata.pdf#page=12)). Các chuỗi ngoặc lồng nhau đúng không thuộc nhóm này ([CSE 311, Irregular Languages](https://courses.cs.washington.edu/courses/cse311/24wi/lecture/24-irregular.pdf#page=20)). Phần đó sẽ nằm trong note ở `ds/regex/`.

Với máy điều khiển, dấu hiệu gặp giới hạn này là một dãy state đánh số: `failed_1`, `failed_2`, `failed_3`. Nếu số lần thử lại là tham số cấu hình thì nên thay dãy đó bằng một biến đếm đặt cạnh máy, và để guard đọc biến đó (mục 4.3).

### 6.2. FSM kèm stack

Có event mà state đích phụ thuộc vào nơi máy vừa rời đi. Ví dụ, job có thể bị ngắt bởi một câu hỏi cho người dùng, như "ghi đè file này?", và khi đó máy ở state `asking`. Trả lời xong, job phải quay lại đúng state trước đó: `running` nếu nó đang chép, `paused` nếu nó đang tạm dừng. Ô `asking` + `answered` khi ấy cần hai đích, còn bảng chỉ cho một.

Có ba cách giải quyết, nên thử theo thứ tự này:

<div align="center">

| Tình huống | Cách làm |
|:---|:---|
| Đích phụ thuộc vào dữ liệu đã có sẵn | Guard (mục 4.3) |
| Chỉ cần quay lại một bậc | Một biến nhớ state trước khi bị ngắt |
| Các lần ngắt có thể lồng nhau | Một stack: đẩy state hiện tại vào khi bị ngắt, lấy ra khi xong |

</div>

Chương trình dưới đây dùng stack cho hai loại ngắt: câu hỏi (`asking`) và báo động (`alarmed`). Hai lần chạy đầu gửi cùng năm event là `ask`, `alarm`, `answered`, `cleared`, `answered`. Một lần bắt đầu từ `running`, một lần từ `paused`. Phần sau đếm số cặp (state trên đỉnh, stack) tới được khi độ sâu của stack bị giới hạn ở 0 tới 4:

<details>
<summary>Code</summary>

```cpp
// nested.cpp: interruptions that return to where the job came from, with a stack, and how
// many states a plain table needs for the same behaviour. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra nested.cpp -o nested && ./nested
#include <cstdio>
#include <optional>
#include <queue>
#include <set>
#include <tuple>
#include <vector>
#include "job.hpp"

// The first five and the first seven values are those of state and event in job.hpp.
enum class mode { idle, running, paused, done, failed, asking, alarmed };
enum class input {
    start, pause, resume, finish, fail, cancel, reset, ask, alarm, answered, cleared
};
constexpr const char *mode_names[]{"idle",   "running", "paused", "done",
                                   "failed", "asking",  "alarmed"};
constexpr const char *input_names[]{"start", "pause",    "resume", "finish",
                                    "fail",  "cancel",   "reset",  "ask",
                                    "alarm", "answered", "cleared"};

struct machine {
    mode top;
    std::vector<mode> stack;
    bool operator<(const machine &o) const
    {
        return std::tie(top, stack) < std::tie(o.top, o.stack);
    }
};

// The machine after input i, or nothing when the input is refused. An interruption may
// come in running, in paused, and on top of any interruption, its own kind included.
std::optional<machine> step(machine m, input i)
{
    const bool in_job = m.top <= mode::failed;
    if (i == input::ask || i == input::alarm) {
        if (in_job && m.top != mode::running && m.top != mode::paused) return std::nullopt;
        m.stack.push_back(m.top);
        m.top = i == input::ask ? mode::asking : mode::alarmed;
        return m;
    }
    if (i == input::answered || i == input::cleared) {
        const mode ends = i == input::answered ? mode::asking : mode::alarmed;
        if (m.top != ends) return std::nullopt;
        m.top = m.stack.back();
        m.stack.pop_back();
        return m;
    }
    if (!in_job) return std::nullopt;
    const auto to = next(static_cast<state>(m.top), static_cast<event>(i));
    if (!to) return std::nullopt;
    m.top = static_cast<mode>(*to);
    return m;
}

void trace(mode from)
{
    machine m{from, {}};
    std::printf("%-9s %-8s stack:\n", "", mode_names[static_cast<int>(m.top)]);
    for (input i : {input::ask, input::alarm, input::answered, input::cleared,
                    input::answered}) {
        const auto to = step(m, i);
        m = to.value_or(m);
        std::printf("%-9s %-8s stack:", input_names[static_cast<int>(i)],
                    mode_names[static_cast<int>(m.top)]);
        for (mode saved : m.stack)
            std::printf(" %s", mode_names[static_cast<int>(saved)]);
        std::printf("%s\n", to ? "" : "  (refused)");
    }
    std::printf("\n");
}

// Walks every (top, stack) pair with at most limit saved modes, breadth-first from idle.
void count_pairs(std::size_t limit)
{
    std::set<machine> seen{{mode::idle, {}}};
    std::queue<machine> todo{{*seen.begin()}};
    int asking = 0;
    int alarmed = 0;
    for (; !todo.empty(); todo.pop()) {
        asking += todo.front().top == mode::asking;
        alarmed += todo.front().top == mode::alarmed;
        for (int i = 0; i <= static_cast<int>(input::cleared); ++i) {
            const auto to = step(todo.front(), static_cast<input>(i));
            if (to && to->stack.size() <= limit && seen.insert(*to).second) todo.push(*to);
        }
    }
    std::printf("%5zu %7zu %7d %8d\n", limit, seen.size(), asking, alarmed);
}

int main()
{
    trace(mode::running);
    trace(mode::paused);
    std::printf("%5s %7s %7s %8s\n", "limit", "pairs", "asking", "alarmed");
    for (std::size_t limit = 0; limit <= 4; ++limit)
        count_pairs(limit);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra nested.cpp -o nested && ./nested
# ->           running  stack:
# -> ask       asking   stack: running
# -> alarm     alarmed  stack: running asking
# -> answered  alarmed  stack: running asking  (refused)
# -> cleared   asking   stack: running
# -> answered  running  stack:
# ->
# ->           paused   stack:
# -> ask       asking   stack: paused
# -> alarm     alarmed  stack: paused asking
# -> answered  alarmed  stack: paused asking  (refused)
# -> cleared   asking   stack: paused
# -> answered  paused   stack:
# ->
# -> limit   pairs  asking  alarmed
# ->     0       5       0        0
# ->     1       9       2        2
# ->     2      17       6        6
# ->     3      33      14       14
# ->     4      65      30       30
```

</details>

Bảng dưới đây ghi lại lần chạy bắt đầu từ `running`, với đáy stack ở bên trái:

<div align="center">

| Event | State trên đỉnh | Stack | Việc đã xảy ra |
|:---|:---|:---|:---|
| (chưa có) | `running` | rỗng | Job đang chép |
| `ask` | `asking` | `running` | Đẩy `running` vào stack |
| `alarm` | `alarmed` | `running asking` | Đẩy `asking` vào stack |
| `answered` | `alarmed` | `running asking` | Bị từ chối, vì báo động đang nằm trên câu hỏi |
| `cleared` | `asking` | `running` | Lấy `asking` ra |
| `answered` | `running` | rỗng | Lấy `running` ra |

</div>

Lần chạy từ `paused` đi qua đúng các bước đó, nhưng đáy stack là `paused`. Sau `ask`, cả hai lần đều ở `asking`. Vì stack khác nhau nên `answered` cuối cùng đưa lần thứ nhất về `running` và lần thứ hai về `paused`.

State của máy này là cặp (state trên đỉnh, stack), không chỉ là state trên đỉnh. Điều đó quan trọng khi lưu state xuống đĩa. Nếu chỉ lưu `asking` thì sau khi khởi động lại, chương trình không biết phải quay về `running` hay `paused`.

Cột `pairs` là số state mà một bảng thường cần để có cùng hành vi. Độ sâu 0 có 5 cặp, là 5 state của job với stack rỗng. Trong đó chỉ `running` và `paused` bị ngắt được, mỗi state theo hai cách, nên độ sâu 1 có thêm 4 cặp. Mỗi cặp mới lại bị ngắt được theo hai cách, nên độ sâu 2, 3 và 4 có thêm 8, 16 và 32 cặp. Cộng dồn lại được 5, 9, 17, 33 và 65, tức là $2^{d+2} + 1$ với độ sâu tối đa $d$. Cột `asking` cho biết riêng state `asking` phải có bao nhiêu bản. Độ sâu không giới hạn thì không bảng hữu hạn nào đủ. Độ sâu có giới hạn cố định thì vẫn viết được thành bảng thường, với số state ở cột `pairs`.

Phép đếm này giả định một lần ngắt có thể đến trên một lần ngắt cùng loại, như báo động thứ hai khi báo động thứ nhất chưa xử lý xong. Nếu mỗi loại chỉ mở được một lần thì stack không sâu quá 2, và một bảng thường là đủ.

### 6.3. Nổ state

Khi chương trình có nhiều phần độc lập, viết chúng thành một máy làm số state nhân lên. Job chép file có 5 state. Kết nối mạng có 2 state (`online`, `offline`), và nguồn điện có 2 state (`mains`, `battery`). Hai máy này mỗi máy có 2 dòng, một dòng cho mỗi chiều chuyển. Một máy gộp cả ba cần $5 \cdot 2 \cdot 2 = 20$ state, còn ba máy riêng chỉ có tổng cộng 9. Hiện tượng này gọi là nổ state (state explosion), và máy gộp như vậy gọi là máy phẳng (flat).

Chương trình dưới đây dựng máy phẳng bằng cách đi qua các tổ hợp tới được từ (`idle`, `online`, `mains`), rồi đếm state và dòng. Nhóm cột cuối thêm một luật nối hai phần: không được `start` hay `resume` khi mạng `offline`:

<details>
<summary>Code</summary>

```cpp
// product.cpp: the job, a network link and a power supply as one flat machine, against the
// same three machines side by side. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra product.cpp -o product && ./product
#include <cstdio>
#include <queue>
#include <set>
#include <string>
#include <vector>
#include "job.hpp"

enum link { online, offline };
enum power { mains, battery };

struct part_row {
    int from;
    std::string on;
    int to;
};

struct part {
    std::string name;
    std::size_t states;
    std::vector<part_row> rows;
};

using flat_state = std::vector<int>; // one state number per part: job, link, power

struct flat_row {
    flat_state from;
    std::string on;
    flat_state to;
};

struct flat_machine {
    std::set<flat_state> states;
    std::vector<flat_row> rows;
};

part job_part()
{
    part job{"job", all_states.size(), {}};
    for (const row &r : table)
        job.rows.push_back({static_cast<int>(r.from), name(r.on), static_cast<int>(r.to)});
    return job;
}

// The rule that couples two parts: the job may not start or resume while offline.
bool forbidden(const flat_state &now, const std::string &on)
{
    return now.size() > 1 && now[1] == offline && (on == "start" || on == "resume");
}

// Walks from (idle, online, mains). A row of a part moves that part, the others stay.
flat_machine build_flat(const std::vector<part> &parts, bool with_rule)
{
    const flat_state first(parts.size(), 0);
    flat_machine flat{{first}, {}};
    std::queue<flat_state> todo{{first}};
    for (; !todo.empty(); todo.pop()) {
        const flat_state now = todo.front();
        for (std::size_t p = 0; p < parts.size(); ++p)
            for (const part_row &r : parts[p].rows) {
                if (r.from != now[p] || (with_rule && forbidden(now, r.on))) continue;
                flat_state to = now;
                to[p] = r.to;
                flat.rows.push_back({now, r.on, to});
                if (flat.states.insert(to).second) todo.push(to);
            }
    }
    return flat;
}

int main()
{
    const std::vector<part> all{
        job_part(),
        {"link", 2, {{online, "drop", offline}, {offline, "connect", online}}},
        {"power", 2, {{mains, "unplug", battery}, {battery, "plug", mains}}},
    };

    std::printf("%-18s %-14s %-14s %s\n", "", "side by side", "flat", "flat with the rule");
    std::printf("%-18s %6s %6s  %6s %6s  %6s %6s %6s\n", "parts", "states", "rows",
                "states", "rows", "states", "rows", "lost");
    std::vector<part> parts;
    std::string title;
    std::size_t states = 0;
    std::size_t rows = 0;
    for (const part &p : all) {
        parts.push_back(p);
        title += (title.empty() ? "" : " + ") + p.name;
        states += p.states;
        rows += p.rows.size();
        const flat_machine flat = build_flat(parts, false);
        const flat_machine ruled = build_flat(parts, true);
        std::printf("%-18s %6zu %6zu  %6zu %6zu  %6zu %6zu %6zu\n", title.c_str(),
                    states, rows, flat.states.size(), flat.rows.size(),
                    ruled.states.size(), ruled.rows.size(),
                    flat.rows.size() - ruled.rows.size());
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra product.cpp -o product && ./product
# ->                    side by side   flat           flat with the rule
# -> parts              states   rows  states   rows  states   rows   lost
# -> job                     5     10       5     10       5     10      0
# -> job + link              7     12      10     30      10     27      3
# -> job + link + power      9     14      20     80      20     74      6
```

</details>

Gọi $s_p$ là số state và $r_p$ là số dòng của phần $p$. Máy phẳng có:

$$
\text{states} = \prod_{p} s_p, \qquad \text{rows} = \sum_{p} \Big( r_p \prod_{q \neq p} s_q \Big)
$$

Mỗi dòng của một phần phải chép lại cho từng tổ hợp state của các phần khác. Job và mạng cho $10 \cdot 2 + 2 \cdot 5 = 30$ dòng. Thêm nguồn điện thì thành $10 \cdot 4 + 2 \cdot 10 + 2 \cdot 10 = 80$ dòng. Các máy đặt cạnh nhau chỉ cần $10 + 2 + 2 = 14$ dòng.

Luật nối hai phần cho thấy cái giá thứ hai. Trong máy phẳng, luật này là 3 dòng bị bỏ đi (cột `lost`): `start` ở `idle`, `start` ở `failed` và `resume` ở `paused`, đều ở phía `offline`. Thêm nguồn điện thì thành 6 dòng. Bảng không cho biết các dòng thiếu đó thuộc cùng một luật. Khi các máy đặt cạnh nhau, luật là một guard, và thêm phần thứ ba không đụng tới guard đó.

Số state của máy phẳng không giảm khi có luật. Luật chỉ chặn lúc bắt đầu, còn mạng vẫn có thể mất khi job đang chép. Tổ hợp (`running`, `offline`) vì thế vẫn tới được, và chương trình vẫn phải xử lý nó.

Có hai cách tránh nổ state. Cách thứ nhất là để các phần thành những máy riêng đặt cạnh nhau, và viết luật nối chúng thành guard. Mục 10.3 là một ví dụ trong sản phẩm. Cách thứ hai là statechart, ký hiệu do Harel đưa ra năm 1987 ([bài gốc](https://doi.org/10.1016/0167-6423%2887%2990035-9), được giới thiệu trong [André và cộng sự](https://arxiv.org/pdf/2407.17215v1#page=2)). Trong statechart, một state có thể chứa state con ([SCXML mục 3.1, phần Compound States](https://www.w3.org/TR/scxml/#CoreIntroduction)) hoặc gồm nhiều vùng chạy song song ([SCXML mục 3.4](https://www.w3.org/TR/scxml/#parallel)). Luật chọn transition và thứ tự exit, entry qua nhiều tầng là một chủ đề riêng, sẽ nằm trong note ở `fsm/statechart/`.

## 7. Cài đặt trong C++

Với máy điều khiển, cách cài đặt nên được chọn theo lỗi mà compiler bắt được khi máy thay đổi, không theo tốc độ. Mục 7.1 tới 7.3 trình bày ba cách viết. Mục 7.4 so sánh chúng bằng hai phép thử: thêm một state, và đo thời gian xử lý một event.

### 7.1. `enum` và `switch`

Cách viết quen thuộc nhất là một `switch` theo state, và trong mỗi nhánh là một `switch` theo event. Mỗi dòng của bảng thành một `case`. Đoạn dưới đây trích từ hàm `step_switch` của chương trình ở mục 7.4:

```cpp
switch (s) {
case state::idle:
    switch (e) {
    case event::start: return state::running;
    default: return s;
    }
case state::running:
    switch (e) {
    case event::pause: return state::paused;
    case event::finish: return state::done;
    case event::fail: return state::failed;
    case event::cancel: return state::idle;
    default: return s;
    }
```

Cách này gọn khi máy nhỏ, và action viết được ngay trong nhánh. Nó có hai nhược điểm:

- Bảng nằm rải trong các nhánh. Muốn in ma trận hay kiểm bảng như ở mục 9 thì phải gọi hàm với từng cặp (state, event).
- Nhánh `default: return s` che mất event bị từ chối, vì người gọi chỉ thấy state không đổi. Máy thật nên trả về `std::optional<state>` như hàm `next` ở mục 2.2.

### 7.2. Bảng `constexpr`

Bảng ở mục 2.2 là dữ liệu: một mảng `constexpr` gồm 10 dòng. Nhờ vậy nó đọc được như một bản thiết kế, in ra được thành ma trận, và kiểm được lúc biên dịch bằng `static_assert` (mục 9.1). Phần xử lý event tách hẳn khỏi bảng, nên một engine dùng được cho nhiều máy.

Có hai cách tra bảng. Cách thứ nhất là duyệt từng dòng, như hàm `next`. Cách thứ hai là dựng sẵn một mảng hai chiều có một ô cho mỗi cặp (state, event), rồi tra bằng một lần đọc bộ nhớ. Mảng đó sinh ra được từ chính 10 dòng ban đầu lúc biên dịch, nên bảng vẫn chỉ được viết ở một nơi:

```cpp
constexpr auto make_next_state()
{
    std::array<std::array<state, all_events.size()>, all_states.size()> cells{};
    for (state s : all_states)
        for (event e : all_events)
            cells[static_cast<int>(s)][static_cast<int>(e)] = next(s, e).value_or(s);
    return cells;
}
constexpr auto next_state = make_next_state();
```

Engine ở mục 4.1 giữ action trong `std::function`, nên bảng của nó được dựng lúc chạy. Để bảng `constexpr` vẫn là nguồn duy nhất, dựng bảng của engine từ bảng `constexpr`, như hàm `copy_table` trong chương trình ở mục 4.2. Entry và exit action được đăng ký thêm sau đó.

### 7.3. `std::variant`

`enum` chỉ nói máy đang ở state nào. Dữ liệu đi kèm, như lý do lỗi hay số file đã chép, phải nằm ở những biến khác. Các biến đó tồn tại trong mọi state, kể cả khi giá trị của chúng không còn nghĩa. Code đọc lý do lỗi khi job đang chép vẫn build được và đọc ra một chuỗi cũ.

Với `std::variant`, mỗi state là một struct, và dữ liệu của state nằm trong struct đó. Job là một `std::variant` của năm struct, nên mỗi lúc nó giữ đúng một struct. Rời state thì dữ liệu mất theo. Các struct của job:

```cpp
struct idle {};
struct running { int attempt; int copied; };
struct paused { running kept; };
struct done { int total; };
struct failed { std::string reason; int attempt; };
using job = std::variant<idle, running, paused, done, failed>;
```

Mỗi dòng của bảng là một hàm `on(state, event)` trả về state mới cùng dữ liệu của nó. Một template chung nhận mọi cặp còn lại và trả về kết quả rỗng, nghĩa là event bị từ chối:

```cpp
using result = std::optional<job>;
template <class from, class on_event>
result on(const from &, const on_event &) { return std::nullopt; }
result on(const idle &, const start &) { return running{1, 0}; }
result on(const running &r, const pause &) { return paused{r}; }
result on(const running &r, const finish &) { return done{r.copied}; }
result on(const running &r, const fail &f) { return failed{f.reason, r.attempt}; }
```

Chương trình đầy đủ dưới đây chạy job theo cách này, rồi so cả 35 cặp với bảng ở mục 2.2. Sau đó nó được build lại hai lần, mỗi lần đổi một chỗ: thêm một hàm đọc lý do lỗi từ `running`, rồi bỏ dòng `done` + `reset`:

<details>
<summary>Code</summary>

```cpp
// variant_job.cpp: the copy job of job.hpp with one struct per state. The struct holds
// the data that exists only in that state, and every row of the table is one overload.
//   g++ -std=c++17 -O2 -Wall -Wextra variant_job.cpp -o variant_job && ./variant_job
// -DWRONG adds a function that reads the reason of a failure from a running job.
#include "job.hpp"
#include <cstdio>
#include <string>
#include <utility>
#include <variant>

// The namespace keeps struct pause apart from the function pause() of unistd.h.
namespace copy_job {

// The states, in the order of enum class state.
struct idle {};
struct running { int attempt; int copied; };
struct paused { running kept; };
struct done { int total; };
struct failed { std::string reason; int attempt; };
using job = std::variant<idle, running, paused, done, failed>;

// The events, in the order of enum class event.
struct start {};
struct pause {};
struct resume {};
struct finish {};
struct fail { std::string reason; };
struct cancel {};
struct reset {};
using signal = std::variant<start, pause, resume, finish, fail, cancel, reset>;

// One overload per row. The template takes every other pair: an empty result, refused.
using result = std::optional<job>;
template <class from, class on_event>
result on(const from &, const on_event &) { return std::nullopt; }
result on(const idle &, const start &) { return running{1, 0}; }
result on(const running &r, const pause &) { return paused{r}; }
result on(const running &r, const finish &) { return done{r.copied}; }
result on(const running &r, const fail &f) { return failed{f.reason, r.attempt}; }
result on(const running &, const cancel &) { return idle{}; }
result on(const paused &p, const resume &) { return p.kept; }
result on(const paused &, const cancel &) { return idle{}; }
result on(const done &, const reset &) { return idle{}; }
result on(const failed &f, const start &) { return running{f.attempt + 1, 0}; }
result on(const failed &, const reset &) { return idle{}; }

bool feed(job &j, const signal &sig)
{
    result to = std::visit([](const auto &s, const auto &e) { return on(s, e); }, j, sig);
    if (!to)
        return false;
    j = std::move(*to);
    return true;
}

std::string data(const idle &) { return ""; }
std::string data(const running &r)
{
    return "attempt " + std::to_string(r.attempt) + ", copied " + std::to_string(r.copied);
}
std::string data(const paused &p) { return data(p.kept); }
std::string data(const done &d) { return "total " + std::to_string(d.total); }
std::string data(const failed &f)
{
    return "attempt " + std::to_string(f.attempt) + ", reason " + f.reason;
}

#ifdef WRONG
std::string why(const running &r) { return r.reason; }
#endif

void step(job &j, const signal &sig)
{
    const bool accepted = feed(j, sig);
    const std::string text = std::visit([](const auto &s) { return data(s); }, j);
    std::printf("%-7s %-8s -> %-8s %s\n", name(all_events[sig.index()]),
                accepted ? "accepted" : "refused", name(all_states[j.index()]),
                text.c_str());
}

int agreeing_pairs()
{
    const std::array<job, 5> jobs{idle{}, running{}, paused{}, done{}, failed{}};
    const std::array<signal, 7> signals{start{}, pause{},  resume{}, finish{},
                                        fail{},  cancel{}, reset{}};
    int agree = 0;
    for (const job &from : jobs)
        for (const signal &sig : signals) {
            const state s = all_states[from.index()];
            const std::optional<state> want = next(s, all_events[sig.index()]);
            job j = from;
            const bool accepted = feed(j, sig);
            agree += accepted == want.has_value() &&
                     all_states[j.index()] == want.value_or(s);
        }
    return agree;
}

void trace()
{
    job j;
    step(j, start{});
    std::get<running>(j).copied = 120;
    step(j, pause{});
    step(j, finish{});
    step(j, resume{});
    step(j, fail{"disk full"});
    step(j, start{});
    try {
        std::printf("reason: %s\n", std::get<failed>(j).reason.c_str());
    } catch (const std::bad_variant_access &e) {
        std::printf("std::get<failed> on a running job throws: %s\n", e.what());
    }
    std::get<running>(j).copied = 300;
    step(j, finish{});
}

}  // namespace copy_job

int main()
{
    using namespace copy_job;
    trace();
    std::printf("%d pairs agree with next() of job.hpp\n", agreeing_pairs());
    std::printf("bytes: idle %zu, running %zu, paused %zu, done %zu, failed %zu; job %zu\n",
                sizeof(idle), sizeof(running), sizeof(paused), sizeof(done),
                sizeof(failed), sizeof(job));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra variant_job.cpp -o variant_job && ./variant_job
# -> start   accepted -> running  attempt 1, copied 0
# -> pause   accepted -> paused   attempt 1, copied 120
# -> finish  refused  -> paused   attempt 1, copied 120
# -> resume  accepted -> running  attempt 1, copied 120
# -> fail    accepted -> failed   attempt 1, reason disk full
# -> start   accepted -> running  attempt 2, copied 0
# -> std::get<failed> on a running job throws: std::get: wrong index for variant
# -> finish  accepted -> done     total 300
# -> 35 pairs agree with next() of job.hpp
# -> bytes: idle 1, running 8, paused 8, done 4, failed 40; job 48
LC_ALL=C g++ -std=c++17 -DWRONG variant_job.cpp -o wrong 2>&1 | grep -m1 -oE 'error: .*'
# -> error: 'const struct copy_job::running' has no member named 'reason'
grep -v 'const done &, const reset &' variant_job.cpp > missing_row.cpp
g++ -std=c++17 -O2 -Wall -Wextra missing_row.cpp -o missing_row && ./missing_row | grep pairs
# -> 34 pairs agree with next() of job.hpp
```

</details>

Dữ liệu đi theo state. `paused` giữ nguyên struct `running`, nên con số `copied 120` còn đó sau `pause`, sau một `finish` bị từ chối, và sau `resume`. Lần chép lại tạo một struct `running` mới, nên `copied` về 0 và `attempt` thành 2. Không biến nào nằm ngoài state phải được xóa hay cập nhật.

Đọc nhầm dữ liệu của state khác bị chặn ở hai mức:

<div align="center">

| Cách đọc lý do lỗi khi job đang ở `running` | Kết quả |
|:---|:---|
| Trong hàm nhận tham số kiểu `running` | Không build được: `running` không có thành viên `reason` |
| `std::get<failed>(j)` | Build được, ném `std::bad_variant_access` lúc chạy ([`variant` dòng 1317-1323](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/variant#L1317-L1323)) |

</div>

Vì vậy nên viết phần xử lý thành các hàm nhận đúng kiểu của state, rồi gọi chúng qua `std::visit`. Hàm này xem variant đang giữ kiểu nào rồi gọi hàm ứng với kiểu đó. `std::get` đưa việc kiểm từ lúc biên dịch về lúc chạy.

Template chung có một điểm yếu. Khi dòng `done` + `reset` bị bỏ, chương trình vẫn build không cảnh báo, và `reset` ở `done` bị từ chối. Compiler không phân biệt được dòng bị quên với cặp cố ý bỏ trống. Phép so với bảng thì thấy: chỉ còn 34 cặp khớp.

Dòng `bytes` của output cho biết kích thước. Một `std::variant` chiếm chỗ của struct lớn nhất cộng phần ghi kiểu đang giữ. Ở đây struct lớn nhất là `failed`, 40 byte: 32 byte `std::string`, 4 byte `attempt` và 4 byte đệm. Phần ghi kiểu là một `unsigned char` ([`variant` dòng 401-405](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/variant#L401-L405)). Thêm 7 byte đệm cho tròn bội của 8 thì `job` là 48 byte.

### 7.4. So sánh

Khác biệt đáng kể nhất là chuyện xảy ra khi có người thêm một state mà quên sửa chỗ khác. Chương trình dưới đây viết một câu hỏi theo nhiều cách: ở state này, người dùng có được đóng cửa sổ không? Sau đó nó thêm state thứ sáu là `verifying`, trong đó bản chép đang được kiểm nên câu trả lời đúng là không. Không cách viết nào được sửa theo. Script build mỗi cách với 5 rồi với 6 state, in chẩn đoán đầu tiên của g++, và chạy chương trình nếu build được:

<details>
<summary>Code (add_state.cpp)</summary>

```cpp
// add_state.cpp: who notices when a sixth state is added to the machine?
// may_close() answers one question, "may the user close the window in this state?",
// in one of six ways (-DSWITCH ... -DVARIANT). -DADD adds the state verifying to the
// list of states and changes nothing else, so every way lacks an answer for it.
//   bash add_state.sh        builds each way with 5 and with 6 states
#include <array>
#include <iostream>
#include <variant>

#ifdef ADD
#define ADDED , verifying
#else
#define ADDED
#endif

#ifndef VARIANT
#ifdef TABLE_COUNT
enum class state { idle, running, paused, done, failed ADDED, count };
#else
enum class state { idle, running, paused, done, failed ADDED };
#endif
#endif

#if defined(SWITCH) || defined(SWITCH_DEFAULT)
bool may_close(state s)
{
    switch (s) {
    case state::idle: return true;
    case state::running: return false;
    case state::paused: return false;
    case state::done: return true;
    case state::failed: return true;
#ifdef SWITCH_DEFAULT
    default: return true;
#endif
    }
    return true;
}

#elif defined(VARIANT)
struct idle {};
struct running {};
struct paused {};
struct done {};
struct failed {};
struct verifying {};
using state = std::variant<idle, running, paused, done, failed ADDED>;

struct may_close_visitor {
    bool operator()(idle) const { return true; }
    bool operator()(running) const { return false; }
    bool operator()(paused) const { return false; }
    bool operator()(done) const { return true; }
    bool operator()(failed) const { return true; }
};

bool may_close(state s)
{
    return std::visit(may_close_visitor{}, s);
}

#else  // TABLE, TABLE_LIST, TABLE_COUNT
struct row {
    state of;
    bool may_close;
};

constexpr std::array rows{
    row{state::idle, true}, row{state::running, false}, row{state::paused, false},
    row{state::done, true}, row{state::failed, true},
};

bool may_close(state s)
{
    for (const row &r : rows)
        if (r.of == s)
            return r.may_close;
    return true;
}

constexpr bool has_row(int s)
{
    for (const row &r : rows)
        if (static_cast<int>(r.of) == s)
            return true;
    return false;
}

constexpr bool all_have_row(int states)
{
    for (int s = 0; s < states; ++s)
        if (!has_row(s))
            return false;
    return true;
}

#if defined(TABLE_LIST)
constexpr std::array all_states{state::idle, state::running, state::paused, state::done,
                                state::failed};
static_assert(all_have_row(all_states.size()), "a state has no row");
#elif defined(TABLE_COUNT)
static_assert(all_have_row(static_cast<int>(state::count)), "a state has no row");
#endif
#endif

int main()
{
#ifdef ADD
#ifdef VARIANT
    const state added = verifying{};
#else
    const state added = state::verifying;
#endif
    std::cout << "may_close(verifying) = " << (may_close(added) ? "yes" : "no") << '\n';
#endif
}
```

</details>

<details>
<summary>Code (add_state.sh)</summary>

```bash
# add_state.sh: builds every way of add_state.cpp with 5 states and with 6 states.
# Prints the exit code of g++ and its first diagnostic. When the build with 6 states
# succeeds, the binary runs and prints its answer for the new state.
#   bash add_state.sh
export LC_ALL=C
flags="-std=c++17 -O2 -Wall -Wextra"

try()
{
    echo "$*"
    for add in "" "-DADD"; do
        g++ $flags "$@" $add add_state.cpp -o add_state 2> diag.txt
        code=$?
        first=$(grep -m1 -oE '(warning|error): .*' diag.txt)
        [ -n "$add" ] && states=6 || states=5
        echo "    $states states: exit $code, ${first:-no diagnostic}"
        if [ -n "$add" ] && [ $code -eq 0 ]; then
            echo "              run: $(./add_state)"
        fi
    done
}

try -DSWITCH
try -DSWITCH -Werror=switch
try -DSWITCH_DEFAULT
try -DSWITCH_DEFAULT -Wswitch-enum
try -DTABLE
try -DTABLE_LIST
try -DTABLE_COUNT
try -DVARIANT
```

</details>

<details>
<summary>Output</summary>

```bash
bash add_state.sh
# -> -DSWITCH
# ->     5 states: exit 0, no diagnostic
# ->     6 states: exit 0, warning: enumeration value 'verifying' not handled in switch [-Wswitch]
# ->               run: may_close(verifying) = yes
# -> -DSWITCH -Werror=switch
# ->     5 states: exit 0, no diagnostic
# ->     6 states: exit 1, error: enumeration value 'verifying' not handled in switch [-Werror=switch]
# -> -DSWITCH_DEFAULT
# ->     5 states: exit 0, no diagnostic
# ->     6 states: exit 0, no diagnostic
# ->               run: may_close(verifying) = yes
# -> -DSWITCH_DEFAULT -Wswitch-enum
# ->     5 states: exit 0, no diagnostic
# ->     6 states: exit 0, warning: enumeration value 'verifying' not handled in switch [-Wswitch-enum]
# ->               run: may_close(verifying) = yes
# -> -DTABLE
# ->     5 states: exit 0, no diagnostic
# ->     6 states: exit 0, no diagnostic
# ->               run: may_close(verifying) = yes
# -> -DTABLE_LIST
# ->     5 states: exit 0, no diagnostic
# ->     6 states: exit 0, no diagnostic
# ->               run: may_close(verifying) = yes
# -> -DTABLE_COUNT
# ->     5 states: exit 0, no diagnostic
# ->     6 states: exit 1, error: static assertion failed: a state has no row
# -> -DVARIANT
# ->     5 states: exit 0, no diagnostic
# ->     6 states: exit 1, error: no type named 'type' in 'struct std::invoke_result<may_close_visitor, verifying&>'
```

</details>

<div align="center">

| Cách viết | Khi có state thứ sáu | Build được | Trả lời cho `verifying` |
|:---|:---|:---:|:---|
| `switch` không có `default` | Cảnh báo `-Wswitch` | Có | `yes`, sai |
| `switch` không có `default`, thêm `-Werror=switch` | Lỗi | Không | |
| `switch` có `default` | Im lặng | Có | `yes`, sai |
| `switch` có `default`, thêm `-Wswitch-enum` | Cảnh báo `-Wswitch-enum` | Có | `yes`, sai |
| Bảng, không kiểm gì | Im lặng | Có | `yes`, sai |
| Bảng, `static_assert` duyệt một danh sách state viết tay | Im lặng | Có | `yes`, sai |
| Bảng, `static_assert` duyệt tới `state::count` | Lỗi | Không | |
| `std::variant` với `std::visit` | Lỗi | Không | |

</div>

Ba cách làm build dừng lại, mỗi cách có một điều kiện:

- **`switch`** chỉ được cảnh báo khi không có nhãn `default`: tài liệu GCC ghi rằng nhãn đó tắt `-Wswitch` ([`-Wswitch`](https://gcc.gnu.org/onlinedocs/gcc-11.4.0/gcc/Warning-Options.html#index-Wswitch)). Muốn dừng build thì cần thêm `-Werror=switch`.
- **Bảng** cần một con số do compiler tự tính. `count` đứng cuối `enum`, nên giá trị của nó là số state và tự tăng khi có người thêm state. Danh sách viết tay thì không, vì người quên thêm dòng cũng quên thêm vào danh sách. `all_states` ở mục 2.2 là một danh sách như vậy, và mọi phép kiểm duyệt theo nó có cùng khoảng hở. Đổi lại, `switch` không có `default` trên `enum` này sẽ bị cảnh báo thiếu nhánh `count`.
- **`std::variant`** cần mọi state có hàm riêng. `std::visit` chỉ hợp lệ khi gọi được với mọi kiểu trong variant ([[variant.visit] đoạn 1](https://timsong-cpp.github.io/cppwp/n4659/variant.visit#1)). Một template chung như ở mục 7.3 làm mất sự bảo vệ này cho hàm đó.

Phép thử thứ hai đo thời gian xử lý một event với bốn cách viết hàm chuyển: `switch`, mảng hai chiều dựng sẵn (`table`), duyệt từng dòng (`search`) và `std::variant`. Mỗi bước bắt đầu từ state mà bước trước trả về. Mỗi hàm chuyển được chặn inline bằng `[[gnu::noipa]]`, nên thời gian gồm cả một lời gọi hàm. Đầu vào là 240000 event theo hai thứ tự. `fixed` là một chu kỳ 12 event lặp lại, còn `shuffled` là chính các event đó đã xáo ngẫu nhiên. Output có ba loại số đo:

- **Mã máy** mà g++ sinh ra cho từng cách: số lệnh, số lệnh nhảy có điều kiện, số lệnh nhảy hoặc gọi gián tiếp.
- **Thời gian**, là trung vị của 21 lần chạy. Mỗi lần đi qua mảng event 100 lượt.
- **Số lần CPU đoán sai một lệnh nhảy và số chu kỳ CPU** cho mỗi event, là trung vị của 5 lần chạy. Phép đo này cần công cụ `perf`, và `kernel.perf_event_paranoid` ở mức 2 trở xuống.

<details>
<summary>Code (forms.hpp)</summary>

```cpp
// forms.hpp: the transition function of the copy job in four forms. A refused event
// keeps the state. noipa keeps every form a real function: g++ neither inlines it into
// the measuring loop nor adapts it to the caller, so bash asm.sh can count its code.
#pragma once
#include "job.hpp"
#include <variant>

[[gnu::noipa]] state step_switch(state s, event e)
{
    switch (s) {
    case state::idle:
        switch (e) {
        case event::start: return state::running;
        default: return s;
        }
    case state::running:
        switch (e) {
        case event::pause: return state::paused;
        case event::finish: return state::done;
        case event::fail: return state::failed;
        case event::cancel: return state::idle;
        default: return s;
        }
    case state::paused:
        switch (e) {
        case event::resume: return state::running;
        case event::cancel: return state::idle;
        default: return s;
        }
    case state::done:
        switch (e) {
        case event::reset: return state::idle;
        default: return s;
        }
    case state::failed:
        switch (e) {
        case event::start: return state::running;
        case event::reset: return state::idle;
        default: return s;
        }
    }
    return s;
}

constexpr auto make_next_state()
{
    std::array<std::array<state, all_events.size()>, all_states.size()> cells{};
    for (state s : all_states)
        for (event e : all_events)
            cells[static_cast<int>(s)][static_cast<int>(e)] = next(s, e).value_or(s);
    return cells;
}
constexpr auto next_state = make_next_state();

[[gnu::noipa]] state step_table(state s, event e)
{
    return next_state[static_cast<int>(s)][static_cast<int>(e)];
}

[[gnu::noipa]] state step_search(state s, event e)
{
    return next(s, e).value_or(s);
}

struct idle {};
struct running {};
struct paused {};
struct done {};
struct failed {};
using any_state = std::variant<idle, running, paused, done, failed>;

struct on_event {
    event e;
    any_state operator()(idle s) const
    {
        if (e == event::start) return running{};
        return s;
    }
    any_state operator()(running s) const
    {
        if (e == event::pause) return paused{};
        if (e == event::finish) return done{};
        if (e == event::fail) return failed{};
        if (e == event::cancel) return idle{};
        return s;
    }
    any_state operator()(paused s) const
    {
        if (e == event::resume) return running{};
        if (e == event::cancel) return idle{};
        return s;
    }
    any_state operator()(done s) const
    {
        if (e == event::reset) return idle{};
        return s;
    }
    any_state operator()(failed s) const
    {
        if (e == event::start) return running{};
        if (e == event::reset) return idle{};
        return s;
    }
};

[[gnu::noipa]] any_state step_variant(any_state s, event e)
{
    return std::visit(on_event{e}, s);
}
```

</details>

<details>
<summary>Code (bench.cpp)</summary>

```cpp
// bench.cpp: what one event costs in the four forms of forms.hpp.
// Every step works on the state that the step before it left. Both inputs hold the
// same 240000 events; only their order differs.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread bench.cpp -o bench && bash bench.sh
// With a form and an order as arguments it runs only that line, 400 passes and no clock,
// so that misses.sh can count what the CPU does.
#include "forms.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <future>
#include <mutex>
#include <random>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// The loop and the call without a transition.
[[gnu::noipa]] state step_none(state s, event)
{
    return s;
}

template <auto step, class any>
void feed(const std::vector<event> &events, any s)
{
    for (event e : events)
        s = step(s, e);
}

struct cell {
    const char *form;
    const char *order;
    std::function<void()> pass;
    std::vector<double> ns{};
};

void agree()
{
    const std::array<any_state, 5> all_any{idle{}, running{}, paused{}, done{}, failed{}};
    int same = 0;
    for (state s : all_states)
        for (event e : all_events) {
            const state want = next(s, e).value_or(s);
            const auto got = step_variant(all_any[static_cast<int>(s)], e).index();
            same += step_switch(s, e) == want && step_table(s, e) == want &&
                    step_search(s, e) == want && got == static_cast<std::size_t>(want);
        }
    std::printf("the four forms agree on %d of 35 cells\n", same);
    if (same != 35)
        std::exit(1);
}

// How many events are refused, and how many rows the linear search reads per event.
void describe(const char *order, const std::vector<event> &events)
{
    state s = state::idle;
    int refused = 0;
    long rows = 0;
    for (event e : events) {
        const auto hit = std::find_if(table.begin(), table.end(), [&](const row &r) {
            return r.from == s && r.on == e;
        });
        refused += hit == table.end();
        rows += hit == table.end() ? table.size() : hit - table.begin() + 1;
        s = next(s, e).value_or(s);
    }
    const double n = events.size();
    std::printf("%-9s %.0f events, refused %.1f%%, search reads %.1f rows per event\n",
                order, n, 100 * refused / n, rows / n);
}

int main(int argc, char **argv)
{
    using ev = event;
    const std::array cycle{ev::start, ev::pause,  ev::resume, ev::finish,
                           ev::pause, ev::reset,  ev::start,  ev::fail,
                           ev::start, ev::resume, ev::cancel, ev::reset};
    std::vector<event> fixed;
    while (fixed.size() < 240000)
        fixed.insert(fixed.end(), cycle.begin(), cycle.end());
    std::vector<event> shuffled = fixed;
    std::shuffle(shuffled.begin(), shuffled.end(), std::mt19937{1});

    agree();
    describe("fixed", fixed);
    describe("shuffled", shuffled);

    std::vector<cell> cells;
    for (const auto &[order, events] :
         {std::pair{"fixed", &fixed}, std::pair{"shuffled", &shuffled}}) {
        const auto &in = *events;
        cells.push_back({"none", order, [&] { feed<step_none>(in, state::idle); }});
        cells.push_back({"table", order, [&] { feed<step_table>(in, state::idle); }});
        cells.push_back({"switch", order, [&] { feed<step_switch>(in, state::idle); }});
        cells.push_back({"search", order, [&] { feed<step_search>(in, state::idle); }});
        cells.push_back({"variant", order, [&] { feed<step_variant>(in, any_state{}); }});
    }
    // The table again, but every step starts from idle and not from the last result.
    cells.push_back({"table", "no chain", [&] {
        for (event e : fixed)
            step_table(state::idle, e);
    }});
    std::mutex m;
    cells.push_back({"mutex", "-", [&] {
        for (std::size_t i = 0; i < fixed.size(); ++i) {
            m.lock();
            m.unlock();
        }
    }});

    if (argc == 3) {
        for (cell &c : cells)
            if (std::string_view(c.form) == argv[1] && std::string_view(c.order) == argv[2])
                for (int p = 0; p < 400; ++p)
                    c.pass();
        return 0;
    }

    // A second thread exists and sleeps. In a process with one thread glibc 2.35 takes
    // and releases a mutex without atomic instructions.
    std::promise<void> finished;
    std::thread other([&] { finished.get_future().wait(); });

    constexpr int runs = 21;
    constexpr int passes = 100;
    for (int r = 0; r < runs; ++r)
        for (std::size_t i = 0; i < cells.size(); ++i) {
            cell &c = cells[(r + i) % cells.size()];
            const auto begin = std::chrono::steady_clock::now();
            for (int p = 0; p < passes; ++p)
                c.pass();
            const std::chrono::duration<double, std::nano> spent =
                std::chrono::steady_clock::now() - begin;
            c.ns.push_back(spent.count() / passes / fixed.size());
        }
    finished.set_value();
    other.join();

    std::printf("%d runs of each line, %d passes per run, ns per event\n", runs, passes);
    std::printf("%-8s %-9s %7s %7s %7s\n", "form", "order", "median", "min", "max");
    for (cell &c : cells) {
        std::sort(c.ns.begin(), c.ns.end());
        std::printf("%-8s %-9s %7.2f %7.2f %7.2f\n", c.form, c.order, c.ns[runs / 2],
                    c.ns.front(), c.ns.back());
    }
}
```

</details>

<details>
<summary>Code (asm.sh)</summary>

```bash
# asm.sh: counts what g++ made of every form in ./bench, without the padding (nop).
# select = cmov and set (a choice without a jump), indirect = jmp * and call *.
# "handlers" are the five functions that std::visit calls through a table of pointers.
#   bash asm.sh
export LC_ALL=C
objdump -d -C --no-show-raw-insn bench | awk '
/^[0-9a-f]+ </ {
    form = ""
    if (match($0, /<step_[a-z]+/) && !/cold/)
        form = substr($0, RSTART + 1, RLENGTH - 1)
    if (/__visit_invoke/)
        form = "handlers"
    next
}
form == "" || NF < 2 || /nop|xchg +%ax,%ax/ { next }
{ total[form]++ }
$2 ~ /^j/ && $2 != "jmp" { jumps[form]++ }
$2 ~ /^(cmov|set)/ { select[form]++ }
/(jmp|call) +\*/ { indirect[form]++ }
END {
    printf "%-13s %12s %10s %7s %9s\n", "function", "instructions", "cond.jumps",
        "select", "indirect"
    n = split("step_none step_table step_switch step_search step_variant handlers", order)
    for (i = 1; i <= n; i++)
        printf "%-13s %12d %10d %7d %9d\n", order[i], total[order[i]], jumps[order[i]],
            select[order[i]], indirect[order[i]]
}'
```

</details>

<details>
<summary>Code (bench.sh)</summary>

```bash
# bench.sh: runs bench on CPU 8 after a second in which CPU 8 and its hardware thread
# sibling CPU 9 were at least 95% idle.
#   bash bench.sh
export LC_ALL=C
cpu=/sys/devices/system/cpu/cpu8

# Time that CPU 8 and CPU 9 spent working since boot, in ticks: 100 ticks are 1 second.
# All fields of /proc/stat count except idle and iowait.
busy()
{
    awk '/^cpu[89] /{ sum += $2 + $3 + $4 + $7 + $8 + $9 } END { print sum }' /proc/stat
}

while before=$(busy); sleep 1; [ $(($(busy) - before)) -gt 10 ]; do
    :
done

ac=battery
grep -qs 1 /sys/class/power_supply/A*/online && ac=AC
echo "cpu: $(sed -n 's/^model name[^:]*: //p' /proc/cpuinfo | head -1), pinned to CPU 8"
echo "governor: $(cat $cpu/cpufreq/scaling_governor)," \
    "preference: $(cat $cpu/cpufreq/energy_performance_preference), power: $ac"
taskset -c 8 ./bench > bench.txt &
while sleep 1; kill -0 $! 2> /dev/null; do
    cat $cpu/cpufreq/scaling_cur_freq
done | sort -n > clock.txt
cat bench.txt
awk '{ ghz[NR] = $1 / 1e6 }
END { printf "clock of CPU 8, %d samples: median %.1f GHz, min %.1f, max %.1f\n", NR,
          ghz[int((NR + 1) / 2)], ghz[1], ghz[NR] }' clock.txt
```

</details>

<details>
<summary>Code (misses.sh)</summary>

```bash
# misses.sh: wrongly predicted branches and clock cycles per event, counted by CPU 8 while
# bench sends 400 x 240000 events through one form. 5 runs of each line.
# Needs perf and kernel.perf_event_paranoid at 2 or lower. cpu_core is the P-core of a
# hybrid Intel CPU; on other CPUs the events are branch-misses:u and cycles:u.
#   bash misses.sh
export LC_ALL=C

# Median, min and max of column $1 of runs.txt, printed with format $2.
stats()
{
    cut -d' ' -f"$1" runs.txt | sort -g | awk -v f="$2" '{ v[NR] = $1 }
        END { printf f " (" f "-" f ")", v[3], v[1], v[5] }'
}

printf '%-8s %-9s %-20s  %s\n' form order 'misses per event' 'cycles per event'
for order in fixed shuffled; do
    for form in none table switch search variant; do
        for run in 1 2 3 4 5; do
            perf stat -x, -o counts.txt -e cpu_core/branch-misses/u,cpu_core/cycles/u \
                taskset -c 8 ./bench $form $order > bench_out.txt
            awk -F, '/branch-misses/ { misses = $1 / 400 / 240000 }
                /cycles/ { print misses, $1 / 400 / 240000 }' counts.txt
        done > runs.txt
        printf '%-8s %-9s %-20s  %s\n' $form $order "$(stats 1 %.3f)" "$(stats 2 %.1f)"
    done
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread bench.cpp -o bench
bash asm.sh
# -> function      instructions cond.jumps  select  indirect
# -> step_none                3          0       0         0
# -> step_table               9          0       0         0
# -> step_switch             40          4       4         1
# -> step_search             15          3       0         0
# -> step_variant            20          1       0         1
# -> handlers                56          5       5         0
objdump -d -C --no-show-raw-insn bench | awk '/<step_table.*>:$/,/ret/'
# -> 0000000000003cc0 <step_table(state, event)>:
# ->     3cc0:	endbr64
# ->     3cc4:	movslq %edi,%rdi
# ->     3cc7:	lea    0x2452(%rip),%rdx        # 6120 <next_state>
# ->     3cce:	movslq %esi,%rsi
# ->     3cd1:	lea    0x0(,%rdi,8),%rax
# ->     3cd9:	sub    %rdi,%rax
# ->     3cdc:	lea    (%rdx,%rax,4),%rax
# ->     3ce0:	mov    (%rax,%rsi,4),%eax
# ->     3ce3:	ret
objdump -d -C --no-show-raw-insn bench | awk '/<step_switch.*>:$/,/^$/' | grep -E '\*|CSWTCH|cmov|set'
# ->     3bfd:	notrack jmp *%rax
# ->     3c05:	cmovne %edi,%eax
# ->     3c1e:	setne  %dil
# ->     3c34:	sete   %al
# ->     3c4a:	lea    0x23ef(%rip),%rax        # 6040 <CSWTCH.297>
# ->     3c67:	setne  %dil
objdump -d -C --no-show-raw-insn bench | awk '/<step_variant.*>:$/,/^$/' | grep -F '*'
# ->     3e2a:	call   *(%rdx,%rax,8)
bash bench.sh
# -> cpu: Intel(R) Core(TM) Ultra 7 165H, pinned to CPU 8
# -> governor: powersave, preference: balance_performance, power: AC
# -> the four forms agree on 35 of 35 cells
# -> fixed     240000 events, refused 25.0%, search reads 5.8 rows per event
# -> shuffled  240000 events, refused 70.2%, search reads 8.2 rows per event
# -> 21 runs of each line, 100 passes per run, ns per event
# -> form     order      median     min     max
# -> none     fixed        0.47    0.45    0.60
# -> table    fixed        2.43    2.35    2.52
# -> switch   fixed        1.36    1.33    1.40
# -> search   fixed        3.25    3.08    3.62
# -> variant  fixed        2.55    2.46    2.64
# -> none     shuffled     0.48    0.46    0.71
# -> table    shuffled     2.40    2.35    2.53
# -> switch   shuffled     3.75    3.66    3.90
# -> search   shuffled     6.40    6.25    6.67
# -> variant  shuffled     4.25    4.11    4.39
# -> table    no chain     0.63    0.60    0.65
# -> mutex    -           11.06   10.74   11.52
# -> clock of CPU 8, 19 samples: median 4.4 GHz, min 4.1, max 4.6
bash misses.sh
# -> form     order     misses per event      cycles per event
# -> none     fixed     0.002 (0.002-0.002)   2.3 (2.3-2.4)
# -> table    fixed     0.002 (0.002-0.002)   11.3 (11.3-11.3)
# -> switch   fixed     0.002 (0.002-0.002)   6.2 (6.1-6.3)
# -> search   fixed     0.002 (0.002-0.002)   14.9 (14.7-15.0)
# -> variant  fixed     0.002 (0.002-0.002)   11.2 (11.0-11.2)
# -> none     shuffled  0.002 (0.002-0.002)   2.3 (2.3-2.3)
# -> table    shuffled  0.002 (0.002-0.002)   11.3 (11.3-11.3)
# -> switch   shuffled  0.457 (0.457-0.458)   17.0 (17.0-17.0)
# -> search   shuffled  0.426 (0.425-0.426)   29.5 (29.4-29.6)
# -> variant  shuffled  0.324 (0.319-0.330)   18.7 (18.6-18.9)
```

</details>

<div align="center">

| Cách viết | `fixed` (ns) | `shuffled` (ns) | `fixed` (chu kỳ) | `shuffled` (chu kỳ) | Đoán sai, `shuffled` |
|:---|---:|---:|---:|---:|---:|
| Mảng hai chiều | 2.43 (2.35-2.52) | 2.40 (2.35-2.53) | 11.3 | 11.3 | 0.002 |
| `switch` | 1.36 (1.33-1.40) | 3.75 (3.66-3.90) | 6.2 | 17.0 | 0.457 |
| Duyệt từng dòng | 3.25 (3.08-3.62) | 6.40 (6.25-6.67) | 14.9 | 29.5 | 0.426 |
| `std::variant` | 2.55 (2.46-2.64) | 4.25 (4.11-4.39) | 11.2 | 18.7 | 0.324 |
| Vòng lặp và lời gọi rỗng | 0.47 (0.45-0.60) | 0.48 (0.46-0.71) | 2.3 | 2.3 | 0.002 |

</div>

Mọi số tính cho một event, và đã gồm chi phí của vòng lặp cùng lời gọi rỗng ở hàng cuối. Số trong ngoặc là lần chạy nhanh nhất và chậm nhất. Qua 5 lần chạy, số chu kỳ dao động không quá 0.3, còn số lần đoán sai không quá 0.011.

Phần lớn khác biệt giữa hai thứ tự đến từ dự đoán rẽ nhánh (branch prediction). CPU đoán trước đích của mỗi lệnh nhảy và làm tiếp theo hướng đó, không chờ kết quả thật. Khi đoán sai, nó phải bỏ phần đã làm rồi làm lại. Với `fixed`, cách nào cũng chỉ có 0.002 lần đoán sai mỗi event, bằng dòng rỗng, nên hàm chuyển gần như không bị đoán sai. Với `shuffled`, mỗi cách một khác:

- **Mảng hai chiều không có lệnh nhảy nào**, kể cả lệnh nhảy có điều kiện. CPU không có gì để đoán, nên thứ tự event không ảnh hưởng tới nó. Thời gian của nó là thời gian chờ: địa chỉ của lần đọc sau tính từ state mà lần đọc trước trả về. Dòng `no chain` của output gọi cùng hàm đó, nhưng lần nào cũng bắt đầu từ `idle`, và chỉ tốn 0.63 ns.
- **`switch` và `std::variant` có một lệnh nhảy hoặc gọi gián tiếp cùng vài lệnh nhảy có điều kiện.** Chúng nhảy tới đâu phụ thuộc vào state và event. Khi đoán đúng, CPU làm tiếp event sau trước khi state được xác nhận, nên với `fixed`, `switch` còn nhanh hơn mảng. Khi đoán sai, `switch` tốn thêm khoảng $(17.0 - 6.2) / (0.457 - 0.002) \approx 24$ chu kỳ mỗi lần. Phép chia tương tự với `std::variant` cho khoảng 23.
- **Duyệt từng dòng chậm đi vì hai lý do.** Lý do thứ nhất là số dòng phải đọc. Event bị từ chối phải đọc hết cả 10 dòng, và khi xáo ngẫu nhiên, tỉ lệ bị từ chối tăng từ 25.0% lên 70.2%. Số dòng đọc cho mỗi event vì thế tăng từ 5.8 lên 8.2. Mỗi dòng tốn khoảng $(14.9 - 2.3) / 5.8 \approx 2.2$ chu kỳ, nên 2.4 dòng thêm tốn khoảng 5 chu kỳ. Lý do thứ hai là đoán sai, vì vòng lặp dừng ở dòng nào thay đổi theo từng event: 0.426 lần, mỗi lần 24 chu kỳ, là khoảng 10 chu kỳ. Cộng lại được $14.9 + 5 + 10 \approx 30$ chu kỳ, gần với 29.5 đo được.

Hàm `step_switch` có một `switch` ngoài theo state và năm `switch` trong theo event. Lệnh nhảy gián tiếp duy nhất của nó thuộc `switch` ngoài. `switch` trong của `running` có bốn `case` trả về hằng số, và GCC đổi nó thành một lần tra mảng, tên là `CSWTCH` trong output ([`-ftree-switch-conversion`](https://gcc.gnu.org/onlinedocs/gcc-11.4.0/gcc/Optimize-Options.html#index-ftree-switch-conversion)).

Cả bốn cách đều rẻ hơn một cặp lock và unlock trên một mutex không có thread nào tranh, tốn 11.06 ns trong cùng lần đo. Với thứ tự ngẫu nhiên, cách nhanh nhất và chậm nhất chênh nhau $6.40 - 2.40 = 4.00$ ns. Một máy nhận 10 event mỗi giây nhận 864000 event mỗi ngày, nên cả ngày chênh nhau khoảng 3.5 ms. Các số này đúng cho g++ 11.4 với `-O2` trên một P-core, khi hàm chuyển không được inline và bảng đã nằm trong cache.

Vì vậy quy tắc chọn dựa vào cách máy sẽ thay đổi:

<div align="center">

| Tình huống | Cách viết nên dùng |
|:---|:---|
| Mặc định cho máy điều khiển | Bảng `constexpr`, kiểm bằng `static_assert`, `enum` có `count` ở cuối |
| Nhiều state có dữ liệu riêng, đọc nhầm là lỗi nặng | `std::variant`, kèm một phép so với bảng |
| Máy vài state, ít thay đổi | `switch` không có `default`, build với `-Werror=switch` |

</div>

Còn một cách viết nữa mà lab không đo là mẫu thiết kế State: mỗi state là một class, mỗi event là một hàm ảo. Bảng khi đó nằm rải trong nhiều class, nên không đọc được ở một chỗ. Với C++17, hàm ảo không được là `constexpr` ([[dcl.constexpr] đoạn 3.1](https://timsong-cpp.github.io/cppwp/n4659/dcl.constexpr#3.1)), nên bảng đó cũng không kiểm được bằng `static_assert`.

### 7.5. State lưu trên đĩa

Khi ghi state vào file hay database, ghi tên của state, không ghi số thứ tự trong `enum`. Số thứ tự thay đổi khi có người chèn một giá trị vào giữa. Ví dụ, bản mới của chương trình chèn `verifying` ngay sau `running`:

<div align="center">

| Số trong file | Bản cũ ghi | Bản mới đọc thành |
|---:|:---|:---|
| 0 | `idle` | `idle` |
| 1 | `running` | `running` |
| 2 | `paused` | `verifying` |
| 3 | `done` | `paused` |
| 4 | `failed` | `done` |

</div>

Job đã lỗi của bản cũ thành job đã xong ở bản mới, và không có thông báo nào. Ghi tên thì tránh được lỗi này. Kèm theo tên nên có số phiên bản của định dạng, để bản mới nhận ra file cũ và từ chối tên nó không biết.

File cũng phải chứa cả phần còn lại của state: `attempts` nếu máy có guard đọc nó (mục 4.3), hay cả stack nếu máy dùng stack (mục 6.2). Cuối cùng, state đọc lại từ đĩa là state của lần chạy trước. File ghi `running`, nhưng sau khi khởi động lại không có worker nào đang chép. Chương trình phải đưa job về một state đúng với hiện tại, ví dụ `failed`, trước khi nhận event đầu tiên.

## 8. FSM và nhiều thread

### 8.1. Hàng đợi và mutex

Một bước xử lý event đọc state, chạy action rồi ghi state mới. Nếu hai thread cùng làm việc đó mà không đồng bộ, cả hai có thể đọc cùng một state và cùng đi một transition. Truy cập như vậy còn là data race. Engine ở mục 4.1 không có lock nào, nên nó chỉ dùng được khi mọi lời gọi đến từ một thread.

Có hai thiết kế đúng. Thiết kế thứ nhất cho một thread giữ máy, và các thread khác gửi event vào một hàng đợi. Hàng đợi đó được cài như ở mục 3.1 của [producer-consumer.md](../multithread/producer-consumer/producer-consumer.md). Thiết kế thứ hai cho mỗi thread tự chạy bước của mình, và cả bước nằm trong một mutex:

<div align="center">

| Khía cạnh | Một thread giữ máy, event qua hàng đợi | Thread gọi tự chạy, dưới một mutex |
|:---|:---|:---|
| Thread chạy action | Thread giữ máy | Thread gọi |
| Người gọi biết kết quả | Sau đó, qua một thông báo | Ngay khi hàm trả về |
| Action chạy lâu thì chặn | Mọi event đứng sau trong hàng đợi | Mọi thread đang gọi máy |
| Action không được | Chờ một event khác của cùng máy | Gọi lại máy, vì chính thread này đang giữ mutex |
| Phù hợp khi | Nhiều worker báo về một nơi, hoặc đã có sẵn event loop | Người gọi cần câu trả lời ngay, ví dụ một API trả mã lỗi |

</div>

Sản phẩm ở mục 10 dùng thiết kế thứ hai.

Cả hai thiết kế có chung một quy tắc: việc chạy lâu không nằm trong transition. Transition action của hai dòng `start` khởi động worker rồi trả về ngay. Worker chép file bên ngoài máy, và báo kết quả bằng event `finish` hay `fail`. Nếu action tự chép file thì suốt thời gian đó máy không xử lý được `cancel`.

Đưa việc dài ra ngoài có một hệ quả: kết quả của nó có thể đến khi máy đã sang state khác. Hai mục sau xử lý hệ quả này.

### 8.2. Event đến muộn

Event của worker nói về một lần chép cụ thể, nhưng bảng chỉ thấy tên của event. Nếu lần chép đó đã bị hủy và một lần chép mới đã bắt đầu, event cũ vẫn khớp một dòng của bảng. Cách chặn là gắn vào mỗi event từ worker **số của job** mà nó thuộc về, và bỏ event có số khác số hiện tại. Trong mục này, mỗi lần `start` tạo ra một job mới có số riêng, kể cả khi chép lại sau lỗi.

Nhiều chương trình dừng worker bằng một **cờ dừng** (stop flag): máy đặt cờ khi xử lý `cancel`, còn worker đọc cờ trước mỗi file. Ví dụ, người dùng `start` job 1 ở 0 ms, `cancel` ở 20 ms, rồi `start` job 2 ở 30 ms. Worker của job 1 đang ở giữa một file dài 60 ms nên không đọc lại cờ, và tới 60 ms nó gửi `finish`. Lúc đó máy đang ở `running`, nhưng là `running` của job 2. Hình dưới đây so hai cách xử lý event này:

<p align="center">
  <img src="images/late.svg" alt="Dòng thời gian của một finish đến muộn. Không kiểm số job: finish của job 1 ở 60 ms đưa máy vào done trong khi job 2 chép tới 230 ms, và finish thật của job 2 bị từ chối. Có kiểm số job: finish của job 1 bị bỏ, máy ở running tới 230 ms rồi vào done">
</p>

Chương trình dưới đây thử xem cờ dừng có đủ để chặn lỗi này không. Nó đổi ba đầu vào:

- Worker chỉ đọc cờ trước mỗi file, hay đọc thêm một lần ngay trước khi gửi `finish`.
- Thread giữ máy rảnh, hay bận tới 70 ms vì một action chạy chậm.
- Máy có kiểm số job của event hay không.

Output in chi tiết ba trường hợp, rồi chạy mỗi tổ hợp trong 8 tổ hợp 20 lần:

<details>
<summary>Code</summary>

```cpp
// late.cpp: the worker of a cancelled job ends late, and its finish reaches the next job.
// Build and run: g++ -std=c++17 -O2 -Wall -Wextra -pthread late.cpp -o late && ./late
#include "job.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using clk = std::chrono::steady_clock;

struct message {
    event on;
    int job; // the job whose worker posted it, 0 for the user
    clk::time_point posted;
};

struct event_queue {
    std::mutex m;
    std::condition_variable cv;
    std::queue<message> q;

    void post(event on, int job)
    {
        std::lock_guard lock(m);
        q.push({on, job, clk::now()});
        cv.notify_one();
    }
    message take()
    {
        std::unique_lock lock(m);
        cv.wait(lock, [this] { return !q.empty(); });
        const message msg = q.front();
        q.pop();
        return msg;
    }
};

struct config {
    bool check_before_post; // the worker reads the stop flag once more before it posts
    bool loop_busy;         // the loop is busy until 70 ms, so cancel waits in the queue
    bool check_job;         // the loop drops an event of another job
};

struct worker {
    int files;
    std::chrono::milliseconds per_file;
    std::atomic<bool> stop{false};
    std::thread thread{};
};

// Copies the files one by one. The stop flag is never read inside a file.
void copy_files(worker &w, int job, bool check_before_post, event_queue &events)
{
    auto file_end = clk::now();
    for (int i = 0; i < w.files; ++i) {
        if (w.stop)
            return;
        file_end += w.per_file;
        std::this_thread::sleep_until(file_end);
    }
    if (check_before_post && w.stop)
        return;
    events.post(event::finish, job);
}

// Milliseconds, rounded to 10 ms.
int ms10(clk::duration d)
{
    return 10 * std::chrono::round<std::chrono::duration<int, std::centi>>(d).count();
}

const char *verdict(bool stale, std::optional<state> to)
{
    if (stale)
        return "dropped, not the current job";
    return to ? name(*to) : "refused, no row";
}

struct result {
    clk::duration early; // from job 2 entering done to its worker posting finish
    int dropped;
};

// The event loop, the only thread that touches the state. It ends with the finish of job 2.
result loop(event_queue &events, clk::time_point t0, config c, bool trace)
{
    worker workers[]{{1, 60ms}, {4, 50ms}};
    state s = state::idle;
    int job = 0;
    int dropped = 0;
    clk::time_point done_at;
    message msg{};
    while (msg.job != 2) {
        msg = events.take();
        const auto now = clk::now();
        const bool stale = c.check_job && msg.job != 0 && msg.job != job;
        const auto to = stale ? std::nullopt : next(s, msg.on);
        if (trace)
            std::printf("  %3d ms  %3d ms   %-8s %-7s %-10d %s\n", ms10(msg.posted - t0),
                        ms10(now - t0), name(s), name(msg.on), msg.job, verdict(stale, to));
        dropped += stale;
        if (!to)
            continue;
        s = *to;
        if (msg.on == event::cancel)
            workers[job - 1].stop = true;
        if (s == state::done)
            done_at = now;
        // Not "s == running": resume would enter running too, and it begins no copy.
        if (msg.on == event::start) {
            worker &w = workers[job++];
            w.thread = std::thread(copy_files, std::ref(w), job, c.check_before_post,
                                   std::ref(events));
            if (c.loop_busy && job == 1)
                std::this_thread::sleep_until(t0 + 70ms);
        }
    }
    for (worker &w : workers)
        w.thread.join();
    return {msg.posted - done_at, dropped};
}

// The user starts job 1 at 0 ms, cancels it at 20 ms and starts job 2 at 30 ms.
result run(config c, bool trace)
{
    event_queue events;
    result res;
    const auto t0 = clk::now();
    std::thread owner([&] { res = loop(events, t0, c, trace); });
    events.post(event::start, 0);
    std::this_thread::sleep_until(t0 + 20ms);
    events.post(event::cancel, 0);
    std::this_thread::sleep_until(t0 + 30ms);
    events.post(event::start, 0);
    owner.join();
    return res;
}

void print_config(config c)
{
    const char *flag_read = c.check_before_post ? "each file + post" : "each file";
    std::printf("%-17s  %-4s  %-11s", flag_read, c.loop_busy ? "busy" : "free",
                c.check_job ? "checked" : "not checked");
}

void trace_one(config c)
{
    print_config(c);
    std::printf("  one run:\n");
    std::printf("  posted  handled  state    event   event.job  result\n");
    run(c, true);
}

// One line of the summary: 20 runs of one configuration.
void measure(config c)
{
    constexpr int runs = 20;
    std::vector<int> early; // only the runs where job 2 was done too early
    int dropped = 0;
    for (int i = 0; i < runs; ++i) {
        const result r = run(c, false);
        if (r.early > 0ms)
            early.push_back(ms10(r.early));
        dropped += r.dropped;
    }
    print_config(c);
    std::printf("  %2zu of %d   %7d  ", early.size(), runs, dropped);
    const std::size_t n = early.size();
    if (n == 0) {
        std::printf("-\n");
        return;
    }
    std::sort(early.begin(), early.end());
    std::printf("%d ms, %d-%d ms\n", (early[(n - 1) / 2] + early[n / 2]) / 2, early[0],
                early[n - 1]);
}

int main()
{
    const char *columns = "flag read before   loop  job number";
    std::printf("%s\n", columns);
    trace_one({false, false, false});
    trace_one({false, false, true});
    trace_one({true, true, false});
    std::printf("\n%s   too early  dropped  early by: median, min-max\n", columns);
    for (bool check_job : {false, true})
        for (bool loop_busy : {false, true})
            for (bool check_before_post : {false, true})
                measure({check_before_post, loop_busy, check_job});
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread late.cpp -o late && ./late
# -> flag read before   loop  job number
# -> each file          free  not checked  one run:
# ->   posted  handled  state    event   event.job  result
# ->     0 ms    0 ms   idle     start   0          running
# ->    20 ms   20 ms   running  cancel  0          idle
# ->    30 ms   30 ms   idle     start   0          running
# ->    60 ms   60 ms   running  finish  1          done
# ->   230 ms  230 ms   done     finish  2          refused, no row
# -> each file          free  checked      one run:
# ->   posted  handled  state    event   event.job  result
# ->     0 ms    0 ms   idle     start   0          running
# ->    20 ms   20 ms   running  cancel  0          idle
# ->    30 ms   30 ms   idle     start   0          running
# ->    60 ms   60 ms   running  finish  1          dropped, not the current job
# ->   230 ms  230 ms   running  finish  2          done
# -> each file + post   busy  not checked  one run:
# ->   posted  handled  state    event   event.job  result
# ->     0 ms    0 ms   idle     start   0          running
# ->    20 ms   70 ms   running  cancel  0          idle
# ->    30 ms   70 ms   idle     start   0          running
# ->    60 ms   70 ms   running  finish  1          done
# ->   270 ms  270 ms   done     finish  2          refused, no row
# ->
# -> flag read before   loop  job number   too early  dropped  early by: median, min-max
# -> each file          free  not checked  20 of 20         0  170 ms, 170-170 ms
# -> each file + post   free  not checked   0 of 20         0  -
# -> each file          busy  not checked  20 of 20         0  200 ms, 200-200 ms
# -> each file + post   busy  not checked  20 of 20         0  200 ms, 200-200 ms
# -> each file          free  checked       0 of 20        20  -
# -> each file + post   free  checked       0 of 20         0  -
# -> each file          busy  checked       0 of 20        20  -
# -> each file + post   busy  checked       0 of 20        20  -
```

</details>

Cột `posted` là lúc event vào hàng đợi, `handled` là lúc thread giữ máy lấy nó ra. `event.job` là số job, với 0 là người dùng. `too early` đếm số lần job 2 vào `done` trước khi worker của nó chép xong. Mọi thời gian được làm tròn tới 10 ms, nên khoảng 170-170 ms không có nghĩa là các lần chạy trùng nhau tới từng ms. Ba tổ hợp sau cho thấy giới hạn của cờ dừng, đều không kiểm số job:

<div align="center">

| Worker đọc cờ | Thread giữ máy | Thứ tự xảy ra | Vào `done` quá sớm |
|:---|:---|:---|:---|
| Trước mỗi file | Rảnh | Cờ được đọc ở 0 ms và được đặt ở 20 ms, nên worker không thấy | 20 trên 20 lần, sớm 170 ms |
| Thêm một lần trước khi gửi | Rảnh | Cờ được đặt ở 20 ms và được đọc lại ở 60 ms, nên worker không gửi gì | 0 trên 20 lần |
| Thêm một lần trước khi gửi | Bận tới 70 ms | `cancel` chờ trong hàng đợi tới 70 ms. Ở 60 ms cờ chưa được đặt, nên worker gửi `finish` | 20 trên 20 lần, sớm 200 ms |

</div>

Hai con số thời gian tính được từ kịch bản. Job 2 chép 4 file, mỗi file 50 ms. Khi thread giữ máy rảnh, job 2 bắt đầu ở 30 ms và xong ở 230 ms, nên `done` ở 60 ms là sớm 170 ms. Khi nó bận, job 2 bắt đầu ở 70 ms và xong ở 270 ms, nên `done` ở 70 ms là sớm 200 ms.

Với bốn tổ hợp có kiểm số job, không lần chạy nào vào `done` quá sớm, dù thread giữ máy rảnh hay bận. Cột `dropped` đếm event bị bỏ vì sai số job: 20 nghĩa là mỗi lần chạy có một event như vậy.

Như vậy cờ dừng thu hẹp khoảng hở, còn số job đóng nó lại. Cờ chỉ được đặt khi `cancel` được xử lý, nên nó đến muộn đúng bằng thời gian `cancel` chờ trong hàng đợi. Ngay cả khi thread giữ máy rảnh, vẫn còn một khoảng nhỏ giữa lúc worker đọc cờ và lúc nó gửi `finish`. Khoảng này suy ra từ code, vì hai bước đó không nằm trong cùng một lock; lab không chạy trường hợp này. Cờ dừng vẫn cần cho việc của nó là giúp worker bị hủy dừng sớm.

Cách cài số job gồm bốn điểm:

1. Máy giữ số của job hiện tại, và tăng số đó ở mỗi dòng `start`. `resume` không tăng số, vì nó chạy tiếp lần chép đang có.
2. Worker nhận số này lúc được khởi động, và gắn nó vào mọi event nó gửi.
3. Trước khi tra bảng, thread giữ máy so số của event với số hiện tại. Khác nhau thì bỏ event và ghi log.
4. Event của người dùng không mang số job, vì nó nói về job đang có trên màn hình.

Số job thay đổi khi bắt đầu lần chép mới, không phải khi `cancel`. Vì vậy một `finish` cũ đến lúc job còn ở `idle` vẫn qua được phép kiểm số. Nó bị từ chối nhờ ô `idle` + `finish` để trống. Nếu state sau `cancel` có dòng cho `finish` thì phải đổi số ngay khi `cancel`.

Khi debug, dấu vết của lỗi này nằm ở cuối trường hợp đầu trong output: `finish` của job 2 bị từ chối ở `done`. Event đúng bị từ chối vì một event sai đã được nhận trước đó 170 ms. Muốn lần ra nó, log phải có cả event được nhận và event bị từ chối, kèm số job và state trước khi xử lý.

### 8.3. Timeout

Timeout cũng là một event. Khi hết hạn, timer gửi một event vào hàng đợi, giống như worker. Entry của state đặt timer, exit hủy timer (mục 3.2). Nhưng hủy timer không lấy lại được event đã nằm trong hàng đợi. Vì vậy timeout cần cùng cách chặn như ở mục 8.2: mỗi lần đặt timer có một số, và event mang số đó.

Chương trình dưới đây dựng lại đúng thứ tự gây lỗi. Nó không dùng thread hay đồng hồ, nên lần chạy nào cũng cho cùng kết quả. Job ở `running` với timer 1. Người dùng gửi `pause` rồi `resume`, và timer 1 hết hạn khi máy chưa xử lý event nào trong hai event đó. Bảng của job không có event riêng cho timeout, nên timer gửi `fail`:

<details>
<summary>Code</summary>

```cpp
// timer.cpp: a timer that fired before it was cancelled fails the next stay in running.
// No threads and no clock: the order of the steps is written by hand.
// Build and run: g++ -std=c++17 -O2 -Wall -Wextra timer.cpp -o timer && ./timer
#include "job.hpp"
#include <cstdio>
#include <queue>

struct message {
    event on;
    int number; // which arming of the timer posted it, 0 for the user
};

const char *verdict(bool stale, std::optional<state> to)
{
    if (stale)
        return "dropped, old timer";
    return to ? name(*to) : "refused, no row";
}

struct timer {
    std::queue<message> &events;
    bool armed = false;
    int number = 0;

    void arm()
    {
        armed = true;
        ++number;
        std::printf("  %28s timer %d armed\n", "", number);
    }
    void cancel()
    {
        std::printf("  %28s timer %d %s\n", "", number,
                    armed ? "cancelled" : "already fired, nothing to cancel");
        armed = false;
    }
    void expire()
    {
        if (!armed)
            return;
        armed = false;
        events.push({event::fail, number});
        std::printf("  %28s timer %d fires, fail is event %zu in the queue\n", "", number,
                    events.size());
    }
};

struct machine {
    bool check_number;
    std::queue<message> events{};
    timer timeout{events};
    state s = state::idle;

    void handle(message msg)
    {
        const bool stale = check_number && msg.number != 0 && msg.number != timeout.number;
        const auto to = stale ? std::nullopt : next(s, msg.on);
        std::printf("  %-8s %-7s %-6d %s\n", name(s), name(msg.on), msg.number,
                    verdict(stale, to));
        if (!to)
            return;
        if (s == state::running)
            timeout.cancel(); // exit action of running
        s = *to;
        if (s == state::running)
            timeout.arm(); // entry action of running
    }
    void drain()
    {
        while (!events.empty()) {
            const message msg = events.front();
            events.pop();
            handle(msg);
        }
    }
};

void scenario(bool check_number)
{
    std::printf("%s\n", check_number ? "timer number checked" : "timer number not checked");
    std::printf("  %-8s %-7s %-6s %s\n", "state", "event", "number", "result");
    machine m{check_number};
    m.events.push({event::start, 0});
    m.drain();
    m.events.push({event::pause, 0});
    m.events.push({event::resume, 0});
    m.timeout.expire(); // the loop has not handled pause yet
    m.drain();
    m.timeout.expire(); // time passes: the timer of the second stay, if still armed
    m.drain();
}

int main()
{
    scenario(false);
    scenario(true);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra timer.cpp -o timer && ./timer
# -> timer number not checked
# ->   state    event   number result
# ->   idle     start   0      running
# ->                                timer 1 armed
# ->                                timer 1 fires, fail is event 3 in the queue
# ->   running  pause   0      paused
# ->                                timer 1 already fired, nothing to cancel
# ->   paused   resume  0      running
# ->                                timer 2 armed
# ->   running  fail    1      failed
# ->                                timer 2 cancelled
# -> timer number checked
# ->   state    event   number result
# ->   idle     start   0      running
# ->                                timer 1 armed
# ->                                timer 1 fires, fail is event 3 in the queue
# ->   running  pause   0      paused
# ->                                timer 1 already fired, nothing to cancel
# ->   paused   resume  0      running
# ->                                timer 2 armed
# ->   running  fail    1      dropped, old timer
# ->                                timer 2 fires, fail is event 1 in the queue
# ->   running  fail    2      failed
# ->                                timer 2 already fired, nothing to cancel
```

</details>

Các dòng thụt vào của output là việc của timer, các dòng còn lại là event được xử lý. Lúc timer 1 hết hạn, `pause` và `resume` đã nằm trong hàng đợi, nên `fail` đứng thứ ba:

<div align="center">

| Event được xử lý | Timer | Không kiểm số | Có kiểm số |
|:---|:---|:---|:---|
| `pause` | Exit hủy timer 1, nhưng nó đã hết hạn | `paused` | `paused` |
| `resume` | Entry đặt timer 2 | `running` | `running` |
| `fail` của timer 1 | Đã nằm trong hàng đợi từ trước | `failed`, dù job vừa chạy tiếp | Bị bỏ, vì số hiện tại là 2 |
| `fail` của timer 2 | Hết hạn thật | Không có, timer 2 đã bị hủy khi vào `failed` | `failed`, đúng |

</div>

Dòng cuối cho thấy phép kiểm chỉ bỏ timeout cũ. Timeout của lần đặt hiện tại vẫn có tác dụng.

Thư viện thật cũng có tính chất này. Tài liệu của Boost.Asio 1.74 nói rằng khi `cancel` được gọi sau lúc timer hết hạn, handler có thể đã chạy hoặc đang chờ trong hàng đợi. "These handlers can no longer be cancelled, and therefore are passed an error code that indicates the successful completion of the wait operation." ([`basic_waitable_timer::cancel`, phần Remarks](https://www.boost.org/doc/libs/1_74_0/doc/html/boost_asio/reference/basic_waitable_timer/cancel/overload1.html)). Handler nhận mã thành công, nên kiểm mã lỗi trong handler không phát hiện được timeout cũ.

Giống số job, số của timer thay đổi khi đặt timer, không phải khi hủy. Trong `paused`, số hiện tại vẫn là 1. Một `fail` số 1 đến lúc đó bị từ chối chỉ vì ô `paused` + `fail` để trống. Nếu state kế tiếp cũng dùng timeout thì phải đổi số cả khi hủy timer. Nếu máy giữ `fail` đó lại (loại `hold` ở mục 2.3) thì phải kiểm số lần nữa lúc thử lại. `resume` khi ấy đã đặt timer 2, nên `fail` số 1 bị bỏ.

Máy có cả worker và timer thì nhận `fail` từ hai nơi, mỗi nơi dùng một số đếm riêng. Khi đó timeout nên là một event riêng, hoặc event phải mang cả tên nơi gửi. Nếu không, thread giữ máy không biết phải so số trong event với số job hay số của timer.

## 9. Kiểm tra bảng và kiểm thử

### 9.1. Kiểm tra tĩnh

Bảng là dữ liệu, nên nhiều lỗi của nó tìm được mà không cần chạy máy. Bảy phép kiểm dưới đây xem bảng như một đồ thị có hướng, với state là đỉnh và mỗi dòng là một cạnh:

<div align="center">

| Phép kiểm | Thuật toán | Lỗi tìm được |
|:---|:---|:---|
| `ambiguous` | So từng cặp dòng, tìm hai dòng cùng state và event | Dòng sau bị dòng trước che |
| `unreachable` | Đi từ `idle` theo các dòng, đánh dấu mọi state gặp được | State không có đường tới |
| `stuck` | Tìm state không có dòng nào dẫn sang state khác | Máy vào đó rồi không ra được |
| `no_way_back` | Như `unreachable`, nhưng đi ngược từ `idle` | State ra được nhưng không về được `idle` |
| `unused_event` | Tìm event không có trong dòng nào | Dòng bị quên, hoặc event thừa |
| `undecided` | Tìm ô không có dòng và không nằm trong danh sách từ chối | Ô bị quên |
| `contradicted` | Tìm ô có dòng nhưng cũng nằm trong danh sách từ chối | Dòng thừa, hoặc danh sách từ chối sai |

</div>

Hai phép kiểm cuối cần danh sách từ chối ở mục 2.3, viết tay, gồm các ô mà người thiết kế cố ý để trống. Mỗi ô phải nằm ở đúng một nơi: trong bảng, hoặc trong danh sách đó. Cách này giống ghi sổ kép trong kế toán (double-entry bookkeeping). Danh sách không được sinh ra từ bảng, vì như vậy hai phép kiểm này đúng với bất kỳ bảng nào.

Chương trình dưới đây chạy bảy phép kiểm trên bảng đúng và trên các bảng có lỗi. Trong output, `-` là bỏ một dòng, `+` là thêm một dòng, `~` là đổi đích của một dòng. Dấu chấm nghĩa là phép kiểm không thấy gì:

<details>
<summary>Code (check.hpp)</summary>

```cpp
// check.hpp: checks on a transition table that need no running machine. Each one returns
// the first offending state, event or cell, or nothing when the table passes. Rows is any
// container of rows: std::array at compile time, std::vector<row> at run time.
#pragma once
#include "refused.hpp"

struct cell {
    state from;
    event on;
};

using state_set = std::array<bool, all_states.size()>;

constexpr std::size_t at(state s)
{
    return static_cast<std::size_t>(s);
}

constexpr std::optional<state> first_missing(const state_set &set)
{
    for (state s : all_states)
        if (!set[at(s)])
            return s;
    return std::nullopt;
}

// Two rows for the same state and event.
template <typename Rows>
constexpr std::optional<cell> ambiguous(const Rows &rows)
{
    for (std::size_t i = 0; i < rows.size(); ++i)
        for (std::size_t j = i + 1; j < rows.size(); ++j)
            if (rows[i].from == rows[j].from && rows[i].on == rows[j].on)
                return cell{rows[i].from, rows[i].on};
    return std::nullopt;
}

// A state that no path from idle reaches. One round follows every row once, so after k
// rounds all states within k steps are in the set. No shortest path is longer than the
// number of states.
template <typename Rows>
constexpr std::optional<state> unreachable(const Rows &rows)
{
    state_set seen{};
    seen[at(state::idle)] = true;
    for (std::size_t round = 0; round < all_states.size(); ++round)
        for (const row &r : rows)
            if (seen[at(r.from)])
                seen[at(r.to)] = true;
    return first_missing(seen);
}

// A state without a row to another state, unless it is declared final.
template <typename Rows, std::size_t F = 0>
constexpr std::optional<state> stuck(const Rows &rows,
                                     const std::array<state, F> &finals = {})
{
    state_set has_exit{};
    for (state s : finals)
        has_exit[at(s)] = true;
    for (const row &r : rows)
        if (r.to != r.from)
            has_exit[at(r.from)] = true;
    return first_missing(has_exit);
}

// A state from which neither idle nor a final state can be reached: the search of
// unreachable, but every row is followed from its target back to its source.
template <typename Rows, std::size_t F = 0>
constexpr std::optional<state> no_way_back(const Rows &rows,
                                           const std::array<state, F> &finals = {})
{
    state_set returns{};
    returns[at(state::idle)] = true;
    for (state s : finals)
        returns[at(s)] = true;
    for (std::size_t round = 0; round < all_states.size(); ++round)
        for (const row &r : rows)
            if (returns[at(r.to)])
                returns[at(r.from)] = true;
    return first_missing(returns);
}

// An event that no row uses.
template <typename Rows>
constexpr std::optional<event> unused_event(const Rows &rows)
{
    for (event e : all_events) {
        bool used = false;
        for (const row &r : rows)
            used = used || r.on == e;
        if (!used)
            return e;
    }
    return std::nullopt;
}

// A cell that has no row and is not in the refused list: somebody forgot it.
template <typename Rows>
constexpr std::optional<cell> undecided(const Rows &rows)
{
    for (state s : all_states)
        for (event e : all_events) {
            bool decided = why_refused(s, e) != has_row;
            for (const row &r : rows)
                decided = decided || (r.from == s && r.on == e);
            if (!decided)
                return cell{s, e};
        }
    return std::nullopt;
}

// A cell that has a row and is in the refused list too: one of the two is wrong.
template <typename Rows>
constexpr std::optional<cell> contradicted(const Rows &rows)
{
    for (const row &r : rows)
        if (why_refused(r.from, r.on) != has_row)
            return cell{r.from, r.on};
    return std::nullopt;
}
```

</details>

<details>
<summary>Code (faults.cpp)</summary>

```cpp
// The seven checks of check.hpp on the correct table and on faulty copies of it.
// "-" a row is removed, "+" a row is added, "~" the target of a row is changed.
//   g++ -std=c++17 -O2 -Wall -Wextra faults.cpp -o faults && ./faults
#include "check.hpp"
#include <cstdio>
#include <string>

template <std::size_t N>
std::array<row, N - 1> without(const std::array<row, N> &rows, state from, event on)
{
    std::array<row, N - 1> out{};
    std::size_t n = 0;
    for (const row &r : rows)
        if (r.from != from || r.on != on)
            out[n++] = r;
    return out;
}

template <std::size_t N>
std::array<row, N + 1> with(const std::array<row, N> &rows, row extra)
{
    std::array<row, N + 1> out{};
    for (std::size_t i = 0; i < N; ++i)
        out[i] = rows[i];
    out[N] = extra;
    return out;
}

template <std::size_t N>
std::array<row, N> changed(std::array<row, N> rows, row fault)
{
    for (row &r : rows)
        if (r.from == fault.from && r.on == fault.on)
            r.to = fault.to;
    return rows;
}

template <typename T>
std::string show(const std::optional<T> &found)
{
    return found ? name(*found) : ".";
}

std::string show(const std::optional<cell> &found)
{
    return found ? std::string(name(found->from)) + "/" + name(found->on) : ".";
}

void line(const char *what, const std::array<std::string, 7> &found)
{
    constexpr int width[]{10, 11, 5, 11, 12, 13, 0};
    std::printf("%-23s", what);
    for (std::size_t i = 0; i < found.size(); ++i)
        std::printf(" %-*s", width[i], found[i].c_str());
    std::printf("\n");
}

template <typename Rows, std::size_t F = 0>
void check(const char *what, const Rows &rows, const std::array<state, F> &finals = {})
{
    line(what, {show(ambiguous(rows)), show(unreachable(rows)), show(stuck(rows, finals)),
                show(no_way_back(rows, finals)), show(unused_event(rows)),
                show(undecided(rows)), show(contradicted(rows))});
}

int main()
{
    line("table", {"ambiguous", "unreachable", "stuck", "no_way_back", "unused_event",
                   "undecided", "contradicted"});
    check("correct", table);
    check("+ done/reset -> failed",
          with(table, {state::done, event::reset, state::failed}));
    check("- running/pause", without(table, state::running, event::pause));
    check("- paused/resume", without(table, state::paused, event::resume));
    check("- failed/start", without(table, state::failed, event::start));

    const auto no_reset = without(table, state::done, event::reset);
    check("- done/reset", no_reset);
    check("  same, done is final", no_reset, std::array{state::done});
    check("~ done/reset -> done", changed(table, {state::done, event::reset, state::done}));

    // Three rows: done and failed lead only to each other.
    auto closed_pair = changed(table, {state::done, event::reset, state::failed});
    closed_pair = changed(closed_pair, {state::failed, event::start, state::done});
    closed_pair = changed(closed_pair, {state::failed, event::reset, state::done});
    check("~ done, failed: 3 rows", closed_pair);

    check("~ paused/resume -> idle",
          changed(table, {state::paused, event::resume, state::idle}));
    check("+ paused/finish -> done",
          with(table, {state::paused, event::finish, state::done}));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra faults.cpp -o faults && ./faults
# -> table                   ambiguous  unreachable stuck no_way_back unused_event undecided     contradicted
# -> correct                 .          .           .     .           .            .             .
# -> + done/reset -> failed  done/reset .           .     .           .            .             .
# -> - running/pause         .          paused      .     .           pause        running/pause .
# -> - paused/resume         .          .           .     .           resume       paused/resume .
# -> - failed/start          .          .           .     .           .            failed/start  .
# -> - done/reset            .          .           done  done        .            done/reset    .
# ->   same, done is final   .          .           .     .           .            done/reset    .
# -> ~ done/reset -> done    .          .           done  done        .            .             .
# -> ~ done, failed: 3 rows  .          .           .     done        .            .             .
# -> ~ paused/resume -> idle .          .           .     .           .            .             .
# -> + paused/finish -> done .          .           .     .           .            .             paused/finish
```

</details>

Các trường hợp đáng chú ý:

<div align="center">

| Lỗi trong bảng | Phép kiểm thấy lỗi | Lý do |
|:---|:---|:---|
| Bỏ `running` + `pause` | `unreachable`, `unused_event`, `undecided` | Đó là dòng duy nhất vào `paused` và là dòng duy nhất dùng `pause` |
| Bỏ `failed` + `start` | Chỉ `undecided` | `start` còn được dùng ở `idle`, và `failed` còn đường ra là `reset` |
| Thêm `paused` + `finish` | Chỉ `contradicted` | Đồ thị vẫn hợp lệ, chỉ danh sách từ chối nói ô này phải trống |
| `done` + `reset` dẫn về chính `done` | `stuck`, `no_way_back` | Ô vẫn có dòng, nhưng dòng đó không dẫn sang state khác |
| `done` và `failed` chỉ dẫn sang nhau | Chỉ `no_way_back` | Mỗi state đều có đường ra, nhưng cả cặp không có đường về `idle` |
| `paused` + `resume` dẫn về `idle` | Không phép kiểm nào | Đồ thị hợp lệ và ô có dòng, chỉ đích là sai |

</div>

Hàng cuối cho thấy giới hạn của kiểm tra tĩnh: nó không biết người thiết kế muốn dòng nào dẫn tới đâu. Phần đó cần test (mục 9.2). Hai hàng `- done/reset` và `same, done is final` của output dùng cùng một bảng. Lần sau khai báo `done` là state kết thúc, nên `stuck` và `no_way_back` không báo nữa.

Bảy hàm này đều là `constexpr`, nên chúng chạy được trong `static_assert`. Bảng sai thì chương trình không build được. Chương trình dưới đây được build hai lần, lần thứ hai thiếu dòng `done` + `reset`:

<details>
<summary>Code</summary>

```cpp
// The checks of check.hpp as static_assert: a faulty table does not compile.
// -DFAULT drops the row done/reset from the table.
//   g++ -std=c++17 -O2 -Wall -Wextra static.cpp -o static && ./static
#include "check.hpp"
#include <cstdio>

inline constexpr std::array rows{
    table[0], table[1], table[2], table[3], table[4], table[5], table[6],
#ifndef FAULT
    table[7], // done/reset -> idle
#endif
    table[8], table[9],
};

static_assert(!ambiguous(rows), "two rows for one cell");
static_assert(!unreachable(rows), "a state cannot be reached from idle");
static_assert(!stuck(rows), "a state has no way out");
static_assert(!no_way_back(rows), "a state has no way back to idle");
static_assert(!unused_event(rows), "an event has no row");
static_assert(!undecided(rows), "a blank cell is not in the refused list");
static_assert(!contradicted(rows), "a cell with a row is in the refused list");

int main()
{
    std::printf("%zu rows, all checks passed at compile time\n", rows.size());
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra static.cpp -o static && ./static
# -> 10 rows, all checks passed at compile time
g++ -std=c++17 -O2 -Wall -Wextra -DFAULT static.cpp -o static_fault 2>&1 | grep error; echo "g++ exit status ${PIPESTATUS[0]}"
# -> static.cpp:17:15: error: static assertion failed: a state has no way out
# -> static.cpp:18:15: error: static assertion failed: a state has no way back to idle
# -> static.cpp:20:15: error: static assertion failed: a blank cell is not in the refused list
# -> g++ exit status 1
```

</details>

Lần build đầu thành công. Lần thứ hai dừng với ba lỗi, từ ba phép kiểm `stuck`, `no_way_back` và `undecided`. Chương trình trước cũng báo đúng ba phép kiểm này cho cùng một bảng. Thông báo chỉ nêu phép kiểm nào hỏng, không nêu state nào, vì nó là một chuỗi viết sẵn. Muốn biết state nào thì gọi phép kiểm lúc chạy và in kết quả.

Cả bảy phép kiểm duyệt theo `all_states` và `all_events`, hai danh sách viết tay. State mới có trong `enum` mà thiếu trong `all_states` thì không phép kiểm nào thấy. Cách đóng khoảng hở này là thêm `count` vào cuối `enum` (mục 7.4), rồi dùng một `static_assert` so nó với `all_states.size()`.

### 9.2. Mức phủ

Test một FSM là gửi một chuỗi event, rồi so state và kết quả nhận hay từ chối với điều mong đợi. Mức phủ (coverage) cho biết chuỗi event đó đã thử được phần nào của bảng. Đi qua mọi state là chưa đủ, và đi qua mọi dòng cũng chưa đủ.

Để đo điều này, chương trình dưới đây tạo ra mọi máy khác bảng đúng ở một ô, rồi đếm số máy sai mà mỗi cách test phát hiện được. Cách đo này gọi là mutation testing. Mỗi ô có 6 khả năng: 5 state đích hoặc để trống. Một khả năng là đúng, nên mỗi ô cho 5 máy sai, tổng cộng $35 \cdot 5 = 175$ máy:

- 40 máy có đích sai (`wrong`): 10 ô có dòng, mỗi ô có 4 đích sai.
- 10 máy thiếu một dòng (`missing`): 10 ô có dòng.
- 125 máy thừa một dòng (`extra`): 25 ô trống, mỗi ô có 5 đích.

<details>
<summary>Code</summary>

```cpp
// How many of 175 faulty machines each kind of test finds, and how many the static checks
// of check.hpp find. A faulty machine is the correct table with one wrong target, one
// missing row or one extra row.
//   g++ -std=c++17 -O2 -Wall -Wextra mutants.cpp -o mutants && ./mutants
#include "check.hpp"
#include <algorithm>
#include <cstdio>
#include <random>
#include <utility>
#include <vector>

enum kind { wrong, missing, extra };

struct mutant {
    kind what;
    state from;
    event on;
    std::optional<state> to; // what the faulty cell holds instead of next(from, on)
};

using event_list = std::vector<event>;
enum class look { at_end, after_every_event };

// A cell holds one of 5 targets or nothing. The 5 contents that are not the right one
// are the 5 faults of that cell.
std::vector<mutant> make_mutants()
{
    std::vector<mutant> all;
    for (state s : all_states)
        for (event e : all_events) {
            const auto right = next(s, e);
            if (right)
                all.push_back({missing, s, e, std::nullopt});
            for (state to : all_states)
                if (to != right)
                    all.push_back({right ? wrong : extra, s, e, to});
        }
    return all;
}

std::optional<state> faulty_next(const mutant &m, state s, event e)
{
    return m.from == s && m.on == e ? m.to : next(s, e);
}

// Runs one list from idle on both machines. True when the test sees a difference.
bool differs(const mutant &m, const event_list &list, look when)
{
    state want = state::idle;
    state got = state::idle;
    for (event e : list) {
        const auto want_next = next(want, e);
        const auto got_next = faulty_next(m, got, e);
        want = want_next.value_or(want);
        got = got_next.value_or(got);
        const bool same = want == got && want_next.has_value() == got_next.has_value();
        if (when == look::after_every_event && !same)
            return true;
    }
    return want != got;
}

bool lists_find(const mutant &m, const std::vector<event_list> &lists, look when)
{
    return std::any_of(lists.begin(), lists.end(), [&](const event_list &list) {
        return differs(m, list, when);
    });
}

// Runs no event: writes the faulty table down as rows and puts it through the checks.
bool checks_find(const mutant &m)
{
    std::vector<row> rows;
    for (state s : all_states)
        for (event e : all_events)
            if (const auto to = faulty_next(m, s, e))
                rows.push_back({s, e, *to});
    return ambiguous(rows) || unreachable(rows) || stuck(rows) || no_way_back(rows) ||
           unused_event(rows) || undecided(rows) || contradicted(rows);
}

// Breadth-first search from idle: the first list that reaches a state is a shortest one.
event_list shortest_list(state target)
{
    std::vector<std::pair<state, event_list>> queue{{state::idle, {}}};
    for (std::size_t i = 0;; ++i) {
        const auto [from, list] = queue[i];
        if (from == target)
            return list;
        for (event e : all_events)
            if (const auto to = next(from, e)) {
                queue.push_back({*to, list});
                queue.back().second.push_back(e);
            }
    }
}

template <typename Test>
void print_line(const char *what, const std::vector<event_list> &lists,
                const std::vector<mutant> &mutants, Test finds)
{
    std::size_t events = 0;
    for (const event_list &list : lists)
        events += list.size();
    int found[3]{};
    for (const mutant &m : mutants)
        found[m.what] += finds(m);
    const int all = found[wrong] + found[missing] + found[extra];
    std::printf("%-34s %6zu %7d %8d %6d %5d %6.1f%%\n", what, events, found[wrong],
                found[missing], found[extra], all, 100.0 * all / mutants.size());
}

void print_random(int length, const std::vector<mutant> &mutants)
{
    constexpr int seeds = 200;
    double sum = 0;
    std::vector<double> shares;
    for (int seed = 1; seed <= seeds; ++seed) {
        std::mt19937 rng(seed);
        event_list list;
        for (int i = 0; i < length; ++i)
            list.push_back(all_events[rng() % all_events.size()]);
        const auto found =
            std::count_if(mutants.begin(), mutants.end(), [&](const mutant &m) {
                return differs(m, list, look::after_every_event);
            });
        shares.push_back(100.0 * found / mutants.size());
        sum += shares.back();
    }
    std::sort(shares.begin(), shares.end());
    std::printf("%6d %6.1f%% %6.1f%% %6.1f%% %6.1f%% %6td/%d\n", length, sum / seeds,
                shares.front(), (shares[seeds / 2 - 1] + shares[seeds / 2]) / 2,
                shares.back(), std::count(shares.begin(), shares.end(), 100.0), seeds);
}

int main()
{
    const std::vector<mutant> mutants = make_mutants();
    const std::vector<event_list> walk{{event::start, event::fail, event::start,
                                        event::pause, event::resume, event::finish}};
    std::vector<event_list> rows, cells;
    for (state s : all_states)
        for (event e : all_events) {
            cells.push_back(shortest_list(s));
            cells.back().push_back(e);
            if (next(s, e))
                rows.push_back(cells.back());
        }

    std::printf("%-34s %6s %7s %8s %6s %5s %7s\n", "test set", "events", "wrong",
                "missing", "extra", "all", "share");
    print_line("a  one walk, look at the end", walk, mutants, [&](const mutant &m) {
        return lists_find(m, walk, look::at_end);
    });
    print_line("b  same walk, after every event", walk, mutants, [&](const mutant &m) {
        return lists_find(m, walk, look::after_every_event);
    });
    const auto rows_find = [&](const mutant &m) {
        return lists_find(m, rows, look::after_every_event);
    };
    print_line("c  every row, after every event", rows, mutants, rows_find);
    print_line("d  every cell, after every event", cells, mutants, [&](const mutant &m) {
        return lists_find(m, cells, look::after_every_event);
    });
    print_line("s  static checks, nothing runs", {}, mutants, checks_find);
    std::printf("found by neither s nor c: %td\n",
                std::count_if(mutants.begin(), mutants.end(), [&](const mutant &m) {
                    return !checks_find(m) && !rows_find(m);
                }));

    std::printf("\ne  random events, after every event: share found over 200 seeds\n");
    std::printf("%6s %7s %7s %7s %7s %10s\n", "events", "mean", "min", "median", "max",
                "found all");
    for (int length : {10, 100, 1000})
        print_random(length, mutants);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra mutants.cpp -o mutants && ./mutants
# -> test set                           events   wrong  missing  extra   all   share
# -> a  one walk, look at the end            6      12        4      0    16    9.1%
# -> b  same walk, after every event         6      24        6      0    30   17.1%
# -> c  every row, after every event        24      40       10      0    50   28.6%
# -> d  every cell, after every event       84      40       10    125   175  100.0%
# -> s  static checks, nothing runs          0      15       10    125   150   85.7%
# -> found by neither s nor c: 0
# ->
# -> e  random events, after every event: share found over 200 seeds
# -> events    mean     min  median     max  found all
# ->     10   20.6%    8.6%   20.0%   28.6%      0/200
# ->    100   77.8%   42.9%   80.0%  100.0%      1/200
# ->   1000  100.0%   97.1%  100.0%  100.0%    199/200
```

</details>

<div align="center">

| Cách test | Số event | Đích sai (trên 40) | Thiếu dòng (trên 10) | Thừa dòng (trên 125) | Tổng (trên 175) |
|:---|---:|---:|---:|---:|---:|
| a. Đi qua mọi state, chỉ nhìn state cuối | 6 | 12 | 4 | 0 | 16 |
| b. Cùng chuỗi đó, nhìn sau mỗi event | 6 | 24 | 6 | 0 | 30 |
| c. Đi qua mọi dòng | 24 | 40 | 10 | 0 | 50 |
| d. Đi qua mọi ô | 84 | 40 | 10 | 125 | 175 |
| s. Bảy phép kiểm tĩnh, không chạy máy | 0 | 15 | 10 | 125 | 150 |

</div>

Cách a và b gửi cùng một chuỗi là `start fail start pause resume finish`. Một máy sai ở một ô chạy giống hệt máy đúng cho tới khi gặp ô đó. Vì vậy test nhìn sau mỗi event phát hiện đúng các lỗi nằm ở những ô nó đi qua, mỗi ô 5 lỗi. Cách b đi qua 6 ô, cách c qua 10 ô, cách d qua cả 35 ô: $6 \cdot 5 = 30$, $10 \cdot 5 = 50$ và $35 \cdot 5 = 175$.

Bốn kết luận từ bảng trên:

- **Nhìn sau mỗi event.** Cách a và b gửi cùng 6 event, nhưng a bỏ sót gần một nửa số lỗi mà b thấy. Event sau che mất lỗi trước. Ví dụ, thiếu dòng `running` + `pause` thì job ở lại `running` và từ chối `resume`, nhưng `finish` vẫn đưa nó tới `done`.
- **Thử cả event bị từ chối.** Cách c đi qua mọi dòng mà không thấy dòng thừa nào, vì nó không thử ô trống. Lỗi của libssh ở mục 2.3 thuộc đúng loại này.
- **Kiểm tĩnh và cách c bù cho nhau.** Kiểm tĩnh thấy mọi dòng thiếu và dòng thừa, nhưng chỉ thấy 15 trên 40 đích sai. Cách c thấy cả 40 đích sai. Dùng cả hai thì không máy sai nào lọt (`found by neither s nor c: 0`), và chỉ cần gửi 24 event thay vì 84.
- **15 đích sai mà kiểm tĩnh thấy là những đích làm hỏng đồ thị.** 12 lỗi làm `paused`, `done` hoặc `failed` mất đường vào duy nhất. 2 lỗi ở `idle` + `start` làm `idle` không tới được `running`. 1 lỗi làm `done` không có đường ra.

Kết luận thứ ba cần hai điều kiện. Thứ nhất, máy phải chạy đúng bảng đã được kiểm. Kiểm tĩnh không nói gì về một máy viết tay bằng `switch`, nên máy đó cần cách d. Thứ hai, danh sách từ chối phải đúng. Nếu ai đó thêm nhầm một dòng và xóa luôn ô đó khỏi danh sách từ chối thì `contradicted` không báo.

Các con số trên còn dựa vào việc test đọc được state sau mỗi event. Khi chỉ thấy đầu ra, như lúc test một thiết bị từ bên ngoài, đi qua mọi dòng không đủ để bắt lỗi dẫn tới sai state ([Hierons và Mousavi, mục I](https://arxiv.org/pdf/2502.04035v1#page=1)). W-method giải quyết việc này bằng một tập chuỗi phân biệt các state (mục 5.1), gửi thêm để nhận ra máy đang ở đâu. Nó bảo đảm tìm ra lỗi với điều kiện máy thật có nhiều nhất $m$ state. Gọi $n$ là số state trong thiết kế, số test tăng theo lũy thừa của $m - n$ ([Vaandrager và cộng sự, trang 2](https://arxiv.org/pdf/2410.19405v1#page=2)).

### 9.3. Chuỗi event ngẫu nhiên

Chuỗi event ngẫu nhiên dễ viết, nhưng phủ bảng chậm hơn chuỗi được tính trước. Phần `e` của output ở mục 9.2 đo tỉ lệ máy sai mà một chuỗi ngẫu nhiên phát hiện được, với 200 seed cho mỗi độ dài:

<div align="center">

| Số event | Trung vị | Thấp nhất | Cao nhất | Số seed phát hiện hết |
|---:|---:|---:|---:|---:|
| 10 | 20.0% | 8.6% | 28.6% | 0 trên 200 |
| 100 | 80.0% | 42.9% | 100.0% | 1 trên 200 |
| 1000 | 100.0% | 97.1% | 100.0% | 199 trên 200 |

</div>

100 event ngẫu nhiên nhiều hơn 84 event của cách d, nhưng trung vị chỉ đạt 80%. Ở `idle`, sáu trong bảy event bị từ chối và job ở lại `idle`, nên chuỗi ngẫu nhiên thường thử lại những ô đã thử.

Chuỗi ngẫu nhiên có ích ở chỗ khác: nó chạy cả phần mà bảng không mô tả, là action, guard và tài nguyên. Sau mỗi event, test kiểm các bất biến (invariant), tức những điều phải đúng dù chuỗi event là gì:

<div align="center">

| Bất biến | Ví dụ trên job chép file | Lỗi bắt được |
|:---|:---|:---|
| Tài nguyên khớp với state | File mở khi và chỉ khi job ở `running` | Action ném exception giữa transition (mục 4.4) |
| Event bị từ chối không đổi gì | `start` bị từ chối thì `attempts` giữ nguyên | Guard có tác dụng phụ (mục 4.3) |
| Job luôn thoát ra được | Gửi `cancel` rồi `reset` thì job về `idle`, từ bất kỳ state nào | State không có đường ra (mục 9.1) |
| Mỗi lần chép kết thúc một lần | Mỗi số job vào `done` nhiều nhất một lần, sau khi worker của nó xong | Event đến muộn (mục 8.2) |

</div>

Chương trình dưới đây kiểm hai bất biến đầu trên ba bản của job. Cả ba dùng đúng bảng ở mục 2.2 và chỉ khác nhau ở code đi kèm: bản đúng, bản có guard tự đếm (mục 4.3), và bản kiểm checksum trong transition action (mục 4.4). Mỗi bước gồm một event ngẫu nhiên và hai điều kiện ngẫu nhiên là ổ đích có sẵn sàng không và bản chép có đúng checksum không. Khi gặp lỗi, chương trình bỏ dần từng bước mà lỗi vẫn còn, để tìm chuỗi ngắn nhất gây ra lỗi:

<details>
<summary>Code</summary>

```cpp
// invariants.cpp: random events against a job with a guard, actions and a file. After every
// event two things must hold. All three versions use the correct transition table.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra invariants.cpp -o invariants && ./invariants
#include <cstdio>
#include <random>
#include <stdexcept>
#include "job.hpp"
#include "machine.hpp"

enum version { correct, guard_counts, action_throws }; // the one input that changes

// One event, and the world around the job while the event is handled.
struct step {
    event on;
    bool disk_ready = true;
    bool copy_good = true;
};

struct copy_job {
    version v;
    int attempts = 0;
    bool file_open = false;
    bool refused = false;
    step now{};
    machine<state, event> m;

    explicit copy_job(version which) : v(which), m(state::idle, make_rows())
    {
        m.on_entry(state::running, [this] { file_open = true; });
        m.on_exit(state::running, [this] { file_open = false; });
        m.on_refused([this](state, event) { refused = true; });
    }
    copy_job(const copy_job &) = delete; // the rows hold a pointer to this object

    // The rows of job.hpp with a guard on failed/start and actions on three rows.
    std::vector<machine<state, event>::row> make_rows()
    {
        std::vector<machine<state, event>::row> rows;
        for (const row &r : table) {
            rows.push_back({r.from, r.on, r.to});
            if (r.from == state::idle)
                rows.back().run = [this] { attempts = 1; };
            if (r.from == state::failed && r.on == event::start) {
                rows.back().guard = [this] { return may_retry(); };
                rows.back().run = [this] { attempts += v != guard_counts; };
            }
            if (r.on == event::finish)
                rows.back().run = [this] { if (v == action_throws) verify(); };
        }
        return rows;
    }
    bool may_retry()
    {
        if (v == guard_counts) return ++attempts <= 3 && now.disk_ready; // wrong
        return attempts < 3 && now.disk_ready;
    }
    void verify()
    {
        if (!now.copy_good) throw std::runtime_error("checksum mismatch");
    }

    // Handles one step. Returns the invariant that is broken afterwards, or nullptr.
    const char *send(step s)
    {
        now = s;
        refused = false;
        const int before = attempts;
        // Right: the copy is checked before the event, and a bad copy becomes fail.
        if (v != action_throws && s.on == event::finish && !s.copy_good)
            s.on = event::fail;
        try {
            m.post(s.on);
        } catch (const std::runtime_error &) { // the caller logs it and goes on
        }
        if (file_open != (m.current() == state::running))
            return "the file and the state do not match";
        if (refused && attempts != before)
            return "a refused event changed attempts";
        return nullptr;
    }
};

struct violation {
    std::size_t steps = 0; // how many steps ran, 0 when no invariant broke
    const char *invariant = nullptr;
};

violation run(version v, const std::vector<step> &list)
{
    copy_job job(v);
    for (std::size_t i = 0; i < list.size(); ++i)
        if (const char *broken = job.send(list[i]))
            return {i + 1, broken};
    return {};
}

// Drops every step without which the invariant still breaks, then every special condition.
std::vector<step> shrink(version v, std::vector<step> list)
{
    list.resize(run(v, list).steps);
    for (std::size_t i = 0; i < list.size();) {
        std::vector<step> shorter = list;
        shorter.erase(shorter.begin() + i);
        const bool still_breaks = run(v, shorter).steps > 0;
        if (still_breaks) list = shorter;
        i = still_breaks ? 0 : i + 1;
    }
    for (step &s : list) {
        const step old = s;
        s = {s.on};
        if (run(v, list).steps == 0) s = old;
    }
    return list;
}

// A test that uses every row and compares the state with the table after every event.
bool every_row_passes(version v)
{
    using ev = event;
    copy_job job(v);
    state want = state::idle;
    for (event e : {ev::start, ev::pause, ev::resume, ev::finish, ev::reset, ev::start,
                    ev::cancel, ev::start, ev::pause, ev::cancel, ev::start, ev::fail,
                    ev::start, ev::fail, ev::reset}) {
        want = next(want, e).value_or(want);
        if (job.send({e}) || job.m.current() != want)
            return false;
    }
    return true;
}

std::vector<step> random_list(int seed)
{
    std::mt19937 rng(seed);
    std::vector<step> list;
    for (int i = 0; i < 100; ++i) {
        const event e = all_events[rng() % all_events.size()];
        const bool disk_ready = rng() % 4 != 0;
        const bool copy_good = rng() % 4 != 0;
        list.push_back({e, disk_ready, copy_good});
    }
    return list;
}

void examine(const char *title, version v)
{
    constexpr int seeds = 1000;
    int broken = 0;
    int first = 0; // the first seed whose list breaks an invariant
    for (int seed = 1; seed <= seeds; ++seed)
        if (run(v, random_list(seed)).steps > 0) {
            ++broken;
            if (first == 0) first = seed;
        }
    std::printf("%s\n", title);
    std::printf("  every row       %s\n", every_row_passes(v) ? "passes" : "fails");
    std::printf("  random lists    %d of %d break an invariant\n", broken, seeds);
    if (first == 0) return;
    const violation found = run(v, random_list(first));
    std::printf("  first one       seed %d, step %zu: %s\n", first, found.steps,
                found.invariant);
    std::printf("  shortest list  ");
    for (const step &s : shrink(v, random_list(first)))
        std::printf(" %s%s%s", name(s.on), s.disk_ready ? "" : "[no disk]",
                    s.copy_good ? "" : "[bad copy]");
    std::printf("\n");
}

int main()
{
    examine("correct", correct);
    examine("the guard counts", guard_counts);
    examine("an action throws", action_throws);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra invariants.cpp -o invariants && ./invariants
# -> correct
# ->   every row       passes
# ->   random lists    0 of 1000 break an invariant
# -> the guard counts
# ->   every row       passes
# ->   random lists    320 of 1000 break an invariant
# ->   first one       seed 2, step 70: a refused event changed attempts
# ->   shortest list   start fail start[no disk]
# -> an action throws
# ->   every row       passes
# ->   random lists    442 of 1000 break an invariant
# ->   first one       seed 6, step 28: the file and the state do not match
# ->   shortest list   start finish[bad copy]
```

</details>

Test đi qua mọi dòng (`every row`) cho qua cả ba bản. Bảng của chúng đều đúng, và test đó chỉ chạy với ổ sẵn sàng và checksum đúng. 1000 chuỗi ngẫu nhiên, mỗi chuỗi 100 event, thì tìm ra cả hai bản sai và không báo nhầm bản đúng. Lỗi không lộ ra ở mọi chuỗi, mà chỉ ở 320 chuỗi với guard tự đếm và 442 chuỗi với action ném exception. Vì vậy phải chạy nhiều seed.

Chuỗi rút gọn chỉ thẳng vào nguyên nhân:

- `start fail start[no disk]`: `start` cuối bị từ chối vì ổ chưa sẵn sàng, nhưng guard đã tính nó là một lần thử.
- `start finish[bad copy]`: exception ném ra sau exit và trước lệnh gán state, nên file đã đóng mà job còn ở `running`.

Mục 4.3 và 4.4 phải dựng sẵn hai tình huống này bằng tay, còn ở đây test tự tìm ra chúng. Test loại này nên in seed và chuỗi rút gọn, để chạy lại được đúng lỗi đó.

Log của sản phẩm cần cùng loại thông tin. Mỗi event ghi một dòng: state trước đó, tên event, kết quả là state mới hay bị từ chối, và số job nếu có. Event bị từ chối ghi chung chỗ với event được nhận, vì có lỗi chỉ lộ ra qua một lần từ chối bất thường (mục 8.2).

## 10. Ứng dụng trong MDD

MetaDefender Drive (MDD) quét malware trên một máy tính từ ổ USB khởi động được. Backend của nó có một FSM tên `DriveFSM`, quyết định mỗi lúc thao tác nào được giữ ổ USB đó, gọi tắt là ổ. Ba mục dưới đây đi qua ba bài toán mà FSM này giải. Trong các mục đó, "engine quét" là phần mềm tìm malware, còn "engine" vẫn là phần code chạy máy theo bảng. Code sản phẩm được chép vào [`code/mdd/`](code/mdd/), và các link trỏ tới đúng dòng.

### 10.1. Quyền giữ ổ

**Bài toán.** Nhiều thao tác cùng cần ổ: quét, cập nhật engine quét, chép file đi, khôi phục file, dọn dẹp. Yêu cầu cho chúng đến từ nhiều thread. Hai thao tác không được chạy chồng lên nhau, và thao tác nào xong cũng phải trả lại ổ, kể cả khi nó kết thúc bằng lỗi.

**Cách làm.** State `IDLE` là trung tâm. Một thao tác nhận ổ bằng cách đưa máy ra khỏi `IDLE`, và trả ổ bằng cách đưa máy về `IDLE`. Khi máy đang ở state của một thao tác, bảng không có dòng cho event bắt đầu của thao tác khác, nên event đó bị từ chối. Bảng thật có 19 state: 18 state ở [`DriveFSM.cpp` dòng 66-83](code/mdd/FSM/DriveFSM.cpp#L66-L83) và state khởi đầu `START`. Dưới đây là vài thao tác trong đó ([dòng 116-128](code/mdd/FSM/DriveFSM.cpp#L116-L128)):

<div align="center">

| Thao tác | Event nhận ổ | State khi giữ ổ | Event trả ổ |
|:---|:---|:---|:---|
| Quét | `TriggerScan_1` | `SCAN`, `SCAN_FINALIZING` (khi bị hủy) | `DoneScan`, `FinishCancelledScan` |
| Cập nhật engine quét | `TriggerEngineUpdate` | `UPDATE_ENGINE` | `DoneUpdateEngine` |
| Chép file đi | `Trigger` | `PREPARE_TRANSFER`, `PROCESS_TRANSFER`, `PAUSE_TRANSFER` | `Done`, `Cancel` |
| Dọn dẹp | `StartDiskCleanup` | `DISK_CLEANUP` | `FinishDiskCleanup` |

</div>

Bảng nằm trong `DriveFSM.cpp` dưới dạng dữ liệu JSON. Engine nằm trong [`FSM.h`](code/mdd/FSM/FSM.h) và không biết gì về ổ. Người gọi đưa cho engine một **request**, gồm một tên và một hàm gọi là **handler**. Engine chạy handler rồi ghép kết quả của nó, nếu có, vào tên. Tên cuối cùng là event dùng để tra bảng. So với engine ở mục 4.1, hàm `Request` khác ở ba điểm:

<div align="center">

| Điểm khác | Engine ở mục 4.1 | `FSM::Request` |
|:---|:---|:---|
| Gọi từ nhiều thread | Không được | Được: cả bước chạy dưới `_lock` ([dòng 122](code/mdd/FSM/FSM.h#L122)), trừ loại request ở mục 10.2 |
| Báo kết quả | Qua hàm đăng ký bằng `on_refused` | Trả về ngay `true` hoặc `false` |
| Phần việc của event | Action gắn với dòng hoặc state, chạy sau khi đã chọn dòng | Handler do người gọi đưa vào, chạy trước khi chọn dòng ([dòng 152](code/mdd/FSM/FSM.h#L152)) |

</div>

Điểm thứ ba là cách MDD xử lý bước có thể hỏng. Handler của `TriggerScan` thử bắt đầu lần quét, rồi trả về 1 khi đã bắt đầu ([`ScanApi_impl.h` dòng 1624-1626](code/mdd/MddCoreApi/ScanApi_impl.h#L1624-L1626)) hoặc 0 khi phải từ chối, ví dụ khi đường dẫn cần quét nằm ngoài thư mục mount ([dòng 1549-1558](code/mdd/MddCoreApi/ScanApi_impl.h#L1549-L1558)). Engine ghép câu trả lời đó vào tên event, thành `TriggerScan_1` hoặc `TriggerScan_0`, rồi mới tra bảng ([dòng 152-157](code/mdd/FSM/FSM.h#L152-L157)). `TriggerScan_1` dẫn tới `SCAN`, còn `TriggerScan_0` dẫn về `IDLE` ([`DriveFSM.cpp` dòng 120](code/mdd/FSM/DriveFSM.cpp#L120)). Đây là cách thứ tư ở mục 4.4: bước có thể hỏng chạy khi state chưa đổi, và kết quả của nó thành event.

Vì handler chạy trước khi biết tên đầy đủ của event, `Request` xét bảng hai lần, trước và sau handler:

<div align="center">

| Bước | `Request` làm | Nếu không qua được | Trong code |
|:---:|:---|:---|:---|
| 1 | Lock `_lock` | Chờ thread đang giữ máy | [`FSM.h` dòng 122](code/mdd/FSM/FSM.h#L122) |
| 2 | Xét các activity đang chạy (mục 10.3) | Từ chối, handler không chạy | [Dòng 123-126](code/mdd/FSM/FSM.h#L123-L126) |
| 3 | Tìm ở state hiện tại một event có tên bắt đầu bằng tên request | Từ chối, handler không chạy | [Dòng 127-130](code/mdd/FSM/FSM.h#L127-L130), [`FSM.cpp` dòng 143-150](code/mdd/FSM/FSM.cpp#L143-L150) |
| 4 | Request dẫn về chính state này thì đi một đường riêng (mục 10.2) | | [Dòng 133-145](code/mdd/FSM/FSM.h#L133-L145) |
| 5 | Chờ các request của bước 4 đang chạy | Chờ tới khi chúng xong | [Dòng 147-150](code/mdd/FSM/FSM.h#L147-L150) |
| 6 | Chạy handler, ghép kết quả vào tên | | [Dòng 152-156](code/mdd/FSM/FSM.h#L152-L156) |
| 7 | Tra bảng bằng tên đầy đủ | Từ chối, dù handler đã chạy | [Dòng 157-161](code/mdd/FSM/FSM.h#L157-L161) |
| 8 | Gán state, gọi các observer, đánh thức các thread đang chờ state đổi | | [Dòng 162-167](code/mdd/FSM/FSM.h#L162-L167) |

</div>

Bước 3 chỉ so phần đầu của tên, vì lúc đó chưa có kết quả của handler. Từ đó có một quy tắc cho người viết bảng: mọi kết quả mà handler có thể trả về đều phải có dòng, như `_1` và `_0` của `TriggerScan`. Nếu thiếu một dòng, handler đã làm xong việc của nó mà request vẫn bị từ chối ở bước 7.

Chương trình dưới đây chạy trên `FSM.h` và `FSM.cpp` của sản phẩm, không sửa gì, với 7 state và 13 dòng lấy từ bảng thật. Muốn chạy lại thì chép hai file đó từ [`code/mdd/FSM/`](code/mdd/FSM/) vào cùng thư mục với chương trình. Phần đầu gửi từng request và in handler có chạy hay không. Phần sau cho hai thread cùng xin rời `IDLE`, 1000 lần:

<details>
<summary>Code (drive.hpp)</summary>

```cpp
// drive.hpp: a small part of the product's DriveFSM on the product's own engine, FSM.h.
// The state names, event names and rows are those of DriveFSM.cpp: START line 118, IDLE
// lines 119-121, SCAN and UPDATE_ENGINE line 122, the three TRANSFER states line 127.
#pragma once
#include <FSM.h>
#include <cstdio>

struct row { const char *from, *event, *to; };

const row rows[]{
    {"START", "Start", "IDLE"},
    {"IDLE", "TriggerScan_1", "SCAN"},
    {"IDLE", "TriggerScan_0", "IDLE"},
    {"IDLE", "TriggerEngineUpdate", "UPDATE_ENGINE"},
    {"IDLE", "Trigger", "PREPARE_TRANSFER"},
    {"SCAN", "DoneScan", "IDLE"},
    {"UPDATE_ENGINE", "DoneUpdateEngine", "IDLE"},
    {"PREPARE_TRANSFER", "Transfer", "PROCESS_TRANSFER"},
    {"PROCESS_TRANSFER", "Process", "PROCESS_TRANSFER"},
    {"PROCESS_TRANSFER", "Pause", "PAUSE_TRANSFER"},
    {"PROCESS_TRANSFER", "Cancel", "IDLE"},
    {"PAUSE_TRANSFER", "Unpause", "PROCESS_TRANSFER"},
    {"PAUSE_TRANSFER", "Cancel", "IDLE"},
};

class drive : public FSM
{
public:
    drive()
    {
        Init();
        for (const char *name : {"IDLE", "SCAN", "UPDATE_ENGINE", "PREPARE_TRANSFER",
                                 "PROCESS_TRANSFER", "PAUSE_TRANSFER"})
            AddState(new State(name));
        auto states = GetStatesMap();
        for (const row &r : rows)
            states.at(r.from)->AddEvent(r.event, new Event(states.at(r.to)));
        ask("Start");
    }

    using FSM::RegisterObserver;

    std::string state() const { return Current()->GetName(); }

    // Like DriveFSM::Request<void>: the event name alone picks the row.
    bool ask(const std::string &event, const std::function<void()> &handler = [] {})
    {
        const auto wrapper = [&] { handler(); return 1; };
        return Request<int>(event, wrapper, [](int) { return std::string(); });
    }

    // Like DriveFSM::Request<bool>: the handler's result becomes the suffix _1 or _0.
    bool ask_result(const std::string &event, const std::function<bool()> &handler)
    {
        const auto suffix = [](bool ok) { return std::string(ok ? "1" : "0"); };
        return Request<bool>(event, handler, suffix);
    }
};

inline void print_line(const std::string &from, const char *event, const char *handler,
                       const char *answer, const std::string &to)
{
    std::printf("%-17s %-20s %-15s %-9s %s\n", from.c_str(), event, handler, answer,
                to.c_str());
}

// Asks for a plain event and prints what happened. The handler does `work`.
inline void step(drive &d, const char *event, const std::function<void()> &work = [] {})
{
    const std::string from = d.state();
    const char *handler = "not run";
    const bool accepted = d.ask(event, [&] { handler = "ran"; work(); });
    print_line(from, event, handler, accepted ? "accepted" : "refused", d.state());
}

// The same for a request whose handler returns `result`.
inline void step_result(drive &d, const char *event, bool result)
{
    const std::string from = d.state();
    const char *handler = "not run";
    const bool accepted = d.ask_result(event, [&] {
        handler = result ? "returned true" : "returned false";
        return result;
    });
    print_line(from, event, handler, accepted ? "accepted" : "refused", d.state());
}
```

</details>

<details>
<summary>Code (gate.cpp)</summary>

```cpp
// gate.cpp: one state machine decides which operation owns the drive.
// FSM.h and FSM.cpp are the product's files, unchanged. -w and -isystem silence the
// warnings of those two files only. Build and run:
//   g++ -std=c++17 -O2 -w -c FSM.cpp
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -isystem . gate.cpp FSM.o -o gate && ./gate
#include "drive.hpp"

// Two threads ask from IDLE at the same time, 1000 times.
void race(drive &d)
{
    const int rounds = 1000;
    int exactly_one = 0, scan_accepted = 0, update_accepted = 0;
    std::atomic<int> handlers_run{0}, inside{0}, overlaps{0};
    const auto handler = [&] {
        ++handlers_run;
        if (++inside > 1)
            ++overlaps;
        std::this_thread::sleep_for(std::chrono::microseconds(50));
        --inside;
        return true;
    };
    for (int i = 0; i < rounds; i++) {
        std::atomic<int> ready{0};
        const auto meet = [&] {
            ++ready;
            while (ready < 2)
                std::this_thread::yield();
        };
        bool scan = false, update = false;
        std::thread a([&] { meet(); scan = d.ask_result("TriggerScan", handler); });
        std::thread b([&] { meet(); update = d.ask("TriggerEngineUpdate", handler); });
        a.join();
        b.join();
        exactly_one += scan != update;
        scan_accepted += scan;
        update_accepted += update;
        d.ask(scan ? "DoneScan" : "DoneUpdateEngine");
    }
    std::printf("rounds                       %4d\n", rounds);
    std::printf("exactly one request accepted %4d\n", exactly_one);
    std::printf("handlers run                 %4d\n", handlers_run.load());
    std::printf("handlers that overlapped     %4d\n", overlaps.load());
    std::printf("TriggerScan accepted         %4d\n", scan_accepted);
    std::printf("TriggerEngineUpdate accepted %4d\n", update_accepted);
}

int main()
{
    drive d;
    print_line("state", "request", "handler", "answer", "state after");
    std::puts("-- no row for the request");
    step(d, "Pause");
    std::puts("-- the handler's result picks the row");
    step_result(d, "TriggerScan", false);
    step_result(d, "TriggerScan", true);
    step(d, "TriggerEngineUpdate");
    step(d, "DoneScan");
    std::puts("-- no row for the name that the result makes, TriggerEngineUpdate_1");
    step_result(d, "TriggerEngineUpdate", true);
    std::puts("-- two threads ask from IDLE at the same time");
    race(d);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -w -c FSM.cpp
g++ -std=c++17 -O2 -Wall -Wextra -pthread -isystem . gate.cpp FSM.o -o gate
./gate
# -> state             request              handler         answer    state after
# -> -- no row for the request
# -> IDLE              Pause                not run         refused   IDLE
# -> -- the handler's result picks the row
# -> IDLE              TriggerScan          returned false  accepted  IDLE
# -> IDLE              TriggerScan          returned true   accepted  SCAN
# -> SCAN              TriggerEngineUpdate  not run         refused   SCAN
# -> SCAN              DoneScan             ran             accepted  IDLE
# -> -- no row for the name that the result makes, TriggerEngineUpdate_1
# -> IDLE              TriggerEngineUpdate  returned true   refused   IDLE
# -> -- two threads ask from IDLE at the same time
# -> rounds                       1000
# -> exactly one request accepted 1000
# -> handlers run                 1000
# -> handlers that overlapped        0
# -> TriggerScan accepted          244
# -> TriggerEngineUpdate accepted  756
```

</details>

<div align="center">

| Request | Kết quả | Lý do |
|:---|:---|:---|
| `Pause` ở `IDLE` | Bị từ chối, handler không chạy | `IDLE` không có event này, và phép kiểm đứng trước handler ([dòng 127-130](code/mdd/FSM/FSM.h#L127-L130)) |
| `TriggerScan`, handler trả về `false` | Được nhận, máy ở lại `IDLE` | Event tra bảng là `TriggerScan_0` |
| `TriggerScan`, handler trả về `true` | Được nhận, máy sang `SCAN` | Event tra bảng là `TriggerScan_1` |
| `TriggerEngineUpdate` ở `SCAN` | Bị từ chối, handler không chạy | `SCAN` không có dòng cho event này |
| `TriggerEngineUpdate` ở `IDLE`, lab cho handler trả về `true` | Bị từ chối, dù handler đã chạy | Event tra bảng là `TriggerEngineUpdate_1`, và `IDLE` không có dòng cho nó |

</div>

Hàng thứ hai cho thấy `accepted` nghĩa là "có một dòng cho event", không phải "lần quét đã bắt đầu". Người gọi cần biết điều đó thì phải xem kết quả của handler hoặc state.

Khi hai thread cùng xin, cả 1000 lượt đều có đúng một request được nhận. Handler chạy tổng cộng 1000 lần, nên bên thua không chạy handler lần nào. Thread đến sau lock được `_lock` khi state đã đổi, và ở state mới không còn dòng cho nó. `TriggerScan` được nhận 244 lượt và `TriggerEngineUpdate` được nhận 756 lượt. Tỉ lệ này phụ thuộc vào scheduler nên thay đổi ở mỗi lần chạy.

Với `DISK_CLEANUP` và `SCAN_FINALIZING`, việc trả ổ nằm trong destructor của một object, gọi là lease. Hàm dưới đây nhận ổ, chạy `work`, rồi trả ổ khi `lease` ra khỏi phạm vi, dù `work` kết thúc bình thường hay ném exception ([`DriveFSM.h` dòng 272-278](code/mdd/FSM/DriveFSM.h#L272-L278)):

```cpp
inline bool RunInDriveState(DriveFSM &fsm, const std::string &enter, const std::string &leave, const std::function<void()> &work) {
    if (!fsm.Request<void>(enter))
        return false;
    DriveFsmLease lease(fsm, leave);
    work();
    return true;
}
```

Comment trong code nêu lý do: hai state này "must be left on every path out of the operation, exceptions included -- a drive stuck in one of them refuses every scan until the service restarts" ([dòng 215-217](code/mdd/FSM/DriveFSM.h#L215-L217)). Hàm này cũng theo quy tắc ở mục 8.1: `work` chạy bên ngoài lock của FSM. Việc loại trừ do chính state bảo đảm, vì ở đó bảng chỉ có một dòng là dòng rời state ([dòng 268-271](code/mdd/FSM/DriveFSM.h#L268-L271)).

Mỗi request bị từ chối được ghi log kèm state và tên event ([dòng 165-175](code/mdd/FSM/DriveFSM.h#L165-L175)). Nhờ vậy, khi một thao tác không chạy, log cho biết ổ đang ở state nào.

### 10.2. Pause khi nhiều worker đang chép

**Bài toán.** Khi chép file đi, MDD chạy tối đa năm worker cùng lúc ([`transfer_process_v2.h` dòng 337-339](code/mdd/TransferFiles/transfer_process_v2.h#L337-L339)). Một lần chép đi theo đường `IDLE --Trigger--> PREPARE_TRANSFER --Transfer--> PROCESS_TRANSFER`. Người dùng bấm Pause thì máy phải chuyển từ `PROCESS_TRANSFER` sang `PAUSE_TRANSFER`, và `Unpause` đưa nó trở lại. Lúc Pause báo xong, không file nào được còn đang chép, và không worker nào được lấy file mới. Nhưng các worker phải chép song song, nên không worker nào được giữ lock của máy trong lúc chép.

**Cách làm.** Mỗi lần chép một file là một request `Process`, và hàm chép là handler của request đó ([dòng 324-335](code/mdd/TransferFiles/transfer_process_v2.h#L324-L335)). `Process` dẫn từ `PROCESS_TRANSFER` về chính nó, nên state không đổi. Engine có một đường riêng cho loại request này, gọi là self request ([`FSM.h` dòng 133-145](code/mdd/FSM/FSM.h#L133-L145)):

```cpp
if(_current.load()->IsSelfRequest(request_name))
{
    // Counted before _lock is released, so no state change can start ahead of this request.
    _counter++;
    guard.unlock();
    // Released even if handler() throws: a leaked count would block every later state change.
    struct SelfRequestRelease {
        const FSM &fsm;
        ~SelfRequestRelease() { fsm.ReleaseSelfRequest(); }
    } release{ *this };
    handler();
    return true;
}
```

`_counter` đếm số self request đang chạy. Nó tăng khi thread còn giữ `_lock`, sau đó `_lock` được unlock rồi handler mới chạy. Vì vậy năm worker chép song song được. `Pause` đổi state nên đi đường khác. Nó giữ `_lock` và chờ `_counter` về 0 ([dòng 147-150](code/mdd/FSM/FSM.h#L147-L150)), rồi mới chạy handler của mình và đổi state. Trong lúc đó, worker nào chép xong và xin `Process` tiếp thì phải chờ `_lock`, nên không file mới nào bắt đầu.

Hình dưới đây vẽ `_counter` giảm dần khi từng worker chép xong file của mình:

<p align="center">
  <img src="images/pause.svg" alt="Năm worker đang chép khi Pause được gọi. Request Pause giữ _lock và chờ trong khi _counter giảm từ 5 về 0. Worker chép xong thì chờ, không lấy file mới. Khi _counter về 0, state đổi từ PROCESS_TRANSFER sang PAUSE_TRANSFER và Pause trả về">
</p>

Hai comment trong đoạn code trên nêu hai chi tiết giữ cho cách này đúng:

<div align="center">

| Chi tiết | Nếu làm khác đi |
|:---|:---|
| Tăng `_counter` trước khi unlock `_lock` | `Pause` lock được `_lock` trong khoảng giữa, thấy `_counter` bằng 0 và trả về, trong khi worker bắt đầu chép |
| Giảm `_counter` trong destructor | Handler ném exception thì `_counter` không về 0, và mọi lần đổi state sau đó phải chờ mãi |

</div>

Khi máy ở `PAUSE_TRANSFER`, request `Process` bị từ chối. Worker khi đó gọi `WaitForStateChange(1s)` ([`transfer_process_v2.h` dòng 329-330](code/mdd/TransferFiles/transfer_process_v2.h#L329-L330)). Hàm này ngủ trên một condition variable tới khi state đổi ([`FSM.cpp` dòng 29-33](code/mdd/FSM/FSM.cpp#L29-L33)). `Unpause` đổi state rồi gọi `notify_all` ([`FSM.h` dòng 167](code/mdd/FSM/FSM.h#L167)), nên worker đang ngủ chạy tiếp ngay. Thời hạn 1 giây dành cho một thứ tự khác: `Process` bị từ chối, `Unpause` xong, rồi worker mới gọi hàm chờ. Hàm này lấy state lúc được gọi làm mốc, nên không thấy thay đổi nào và ngủ hết 1 giây. Sau đó worker xin lại `Process` và được nhận.

`PAUSE_TRANSFER` cũng không có dòng cho `Done`, event báo cả lần chép đã xong. Nếu Pause đến ngay sau file cuối thì `Done` bị từ chối, và thread gửi nó không gửi lại ([`TransferApi_impl.h` dòng 457-461](code/mdd/MddCoreApi/TransferApi_impl.h#L457-L461)). Đây là loại `hold` ở mục 2.3. MDD xử lý nó ở chiều `Unpause`: khi `Unpause` được nhận, MDD hỏi lần chép đã xong chưa, và gửi `Done` nếu đã xong ([dòng 490-494](code/mdd/MddCoreApi/TransferApi_impl.h#L490-L494)).

Chương trình dưới đây so cách này với một cách khác: worker xin `Process` chỉ để kiểm state, rồi chép sau khi request đã trả về. Hai cách dùng cùng engine và chỉ khác nhau ở chỗ đặt hàm chép. Năm worker chép các file dài 10 tới 40 ms. Thread chính gọi Pause 100 lần, ở những lúc ngẫu nhiên. Ngay khi Pause trả về, nó đếm số file còn đang chép:

<details>
<summary>Code</summary>

```cpp
// pause.cpp: Pause while five workers copy. How many files are still being copied when
// Pause returns? The two gates differ in one thing: where the worker copies the file.
//   inside: in the handler of the Process request, as ExecuteFork does
//           (transfer_process_v2.h lines 324-335)
//   after:  Process only asks "is the state PROCESS_TRANSFER?", the copy follows the answer
// Five workers is the limit of Condition(), lines 337-339 of the same file.
// Build and run (FSM.o as for gate.cpp):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -isystem . pause.cpp FSM.o -o pause
//   ./pause
#include "drive.hpp"
#include <algorithm>
#include <random>

using namespace std::chrono_literals;
using steady = std::chrono::steady_clock;

double ms_since(steady::time_point from)
{
    return std::chrono::duration<double, std::milli>(steady::now() - from).count();
}

struct result
{
    std::vector<int> in_flight = std::vector<int>(6);
    std::vector<double> pause_ms, resume_ms, file_ms;
};

result measure(bool copy_inside)
{
    const int workers = 5, rounds = 100;
    result out;
    drive d;
    d.ask("Trigger");
    d.ask("Transfer");
    std::atomic<int> copying{0};
    std::atomic<bool> finished{false}, resumed{true};
    steady::time_point unpaused;
    std::mutex out_lock;

    const auto worker = [&](unsigned seed) {
        std::mt19937 rng(seed);
        std::uniform_int_distribution<int> file_time(10, 40);
        const auto copy_file = [&] {
            const auto begin = steady::now();
            ++copying;
            if (!resumed.exchange(true))
                out.resume_ms.push_back(ms_since(unpaused));
            std::this_thread::sleep_for(std::chrono::milliseconds(file_time(rng)));
            --copying;
            std::lock_guard guard(out_lock);
            out.file_ms.push_back(ms_since(begin));
        };
        while (!finished) {
            bool accepted;
            if (copy_inside) {
                accepted = d.ask("Process", copy_file);
            } else {
                accepted = d.ask("Process");
                if (accepted)
                    copy_file();
            }
            if (!accepted)
                d.WaitForStateChange(1s);
        }
    };
    std::vector<std::thread> threads;
    for (int i = 0; i < workers; i++)
        threads.emplace_back(worker, i + 1);

    std::mt19937 rng(100);
    std::uniform_int_distribution<int> run_time(20000, 80000);
    for (int i = 0; i < rounds; i++) {
        std::this_thread::sleep_for(std::chrono::microseconds(run_time(rng)));
        const auto asked = steady::now();
        d.ask("Pause");
        ++out.in_flight[copying];
        out.pause_ms.push_back(ms_since(asked));
        std::this_thread::sleep_for(60ms); // longer than any file: every worker waits now
        unpaused = steady::now();
        resumed = false;
        d.ask("Unpause");
        while (!resumed)
            std::this_thread::sleep_for(1ms);
    }
    finished = true;
    for (auto &t : threads)
        t.join();
    return out;
}

void print_times(const char *what, std::vector<double> v)
{
    std::sort(v.begin(), v.end());
    std::printf("  %-26s %5zu %8.2f %8.2f %8.2f\n", what, v.size(), v.front(),
                (v[(v.size() - 1) / 2] + v[v.size() / 2]) / 2, v.back());
}

int main()
{
    for (const bool copy_inside : {true, false}) {
        const result r = measure(copy_inside);
        std::printf("copy %s the Process request\n", copy_inside ? "inside" : "after");
        std::puts("  files in flight when Pause returns     0    1    2    3    4    5");
        std::printf("  rounds                            ");
        for (const int n : r.in_flight)
            std::printf(" %4d", n);
        std::printf("\n  %-26s %5s %8s %8s %8s\n", "time in ms", "count", "min", "median",
                    "max");
        print_times("Pause took", r.pause_ms);
        print_times("Unpause to the first copy", r.resume_ms);
        print_times("one file took", r.file_ms);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -isystem . pause.cpp FSM.o -o pause
./pause
# -> copy inside the Process request
# ->   files in flight when Pause returns     0    1    2    3    4    5
# ->   rounds                              100    0    0    0    0    0
# ->   time in ms                 count      min   median      max
# ->   Pause took                   100     8.76    26.12    38.73
# ->   Unpause to the first copy    100     0.02     0.03     0.19
# ->   one file took               1234    10.04    25.07    40.17
# -> copy after the Process request
# ->   files in flight when Pause returns     0    1    2    3    4    5
# ->   rounds                                0    0    0    0    0  100
# ->   time in ms                 count      min   median      max
# ->   Pause took                   100     0.00     0.01     0.02
# ->   Unpause to the first copy    100     0.02     0.04     0.05
# ->   one file took               1234    10.02    25.07    40.09
```

</details>

<div align="center">

| Số đo | Chép trong request | Chép sau request |
|:---|:---|:---|
| File còn đang chép khi Pause trả về | 0 file, trong 100 trên 100 lần | 5 file, trong 100 trên 100 lần |
| Thời gian của Pause, trung vị (thấp nhất tới cao nhất) | 26.12 ms (8.76 tới 38.73) | 0.01 ms (0.00 tới 0.02) |
| Từ Unpause tới lần chép đầu tiên, trung vị (thấp nhất tới cao nhất) | 0.03 ms (0.02 tới 0.19) | 0.04 ms (0.02 tới 0.05) |

</div>

Cách thứ hai trả về nhanh vì nó không chờ gì. `_counter` chỉ đếm một handler rỗng, nên nó về 0 trước khi việc chép bắt đầu. Worker đã kiểm state đúng, nhưng không có gì giữ state đó trong lúc nó chép. Kết quả là 5 file ở mọi lần, vì worker trong lab đi ngay từ file này sang file kia. Chạy lại cả chương trình thì có thể gặp một lần chỉ còn 4 file, khi một worker đang ở giữa hai file.

Thời gian của Pause ở cách thứ nhất là thời gian chờ file kết thúc muộn nhất trong năm file đang chép. Phép tính dưới đây kiểm lại điều đó mà không dùng engine. Nó chọn năm file, với file dài có xác suất cao hơn vì Pause dễ rơi vào chúng hơn. Pause rơi vào một điểm ngẫu nhiên trong mỗi file, và phần còn lại dài nhất là thời gian phải chờ:

<details>
<summary>Code</summary>

```python
# residual.py: how long must Pause wait for the last of five files? A file is picked with a
# probability proportional to its length, and Pause falls at a uniform point inside it.
#   python3 residual.py
import random
import statistics

random.seed(1)
lengths = range(10, 41)


def last_of_five():
    files = random.choices(lengths, weights=lengths, k=5)
    return max(length * random.random() for length in files)


waits = [last_of_five() for _ in range(100000)]
print("median %.1f ms, max %.1f ms" % (statistics.median(waits), max(waits)))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 residual.py
# -> median 26.3 ms, max 40.0 ms
```

</details>

Trung vị tính được là 26.3 ms, gần với 26.12 ms đo được. Giá trị cao nhất 40.0 ms là độ dài của file dài nhất.

Cách làm này có một ràng buộc: handler không được xin đổi state rồi chờ kết quả. Có hai trường hợp bị treo:

- Handler của một self request xin đổi state (`self` trong lab dưới đây). Request bên trong chờ `_counter` về 0, trong khi `_counter` đang đếm chính handler này.
- Handler của một request đổi state xin thêm một request nữa (`nested`). Nó lock lại `_lock` mà chính thread này đang giữ.

MDD gặp trường hợp thứ hai khi bước chuẩn bị chép thất bại ngay trong handler của `Transfer`. Handler tạo một thread riêng để xin `Cancel` rồi trả về ([`TransferApi_impl.h` dòng 430-434](code/mdd/MddCoreApi/TransferApi_impl.h#L430-L434)). Thread đó chờ `_lock`, nên `Cancel` được xử lý sau khi `Transfer` xong. Đây là cùng ý tưởng với hàng đợi ở mục 4.2: event gửi từ trong một action phải chờ action đó kết thúc.

Chương trình dưới đây chạy hai trường hợp treo, cách dùng thread riêng (`thread`), và thứ tự làm worker ngủ hết thời hạn (`missed`). Mỗi trường hợp chạy dưới `timeout 2`:

<details>
<summary>Code</summary>

```cpp
// waits.cpp: requests from inside a handler, and a worker that starts to wait too late.
// self:   the handler of Process, a self request, asks for Pause
// nested: the handler of Transfer asks for Cancel
// thread: the handler of Transfer lets a new thread ask for Cancel, as the product does
//         (TransferApi_impl.h lines 430-434)
// missed: Unpause comes after Process was refused and before WaitForStateChange(1s)
// Build and run (FSM.o as for gate.cpp):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -isystem . waits.cpp FSM.o -o waits
//   timeout 2 ./waits self
#include "drive.hpp"

void ask_in_self_request(drive &d)
{
    d.ask("Transfer");
    d.ask("Process", [&] {
        std::puts("handler of Process asks for Pause");
        d.ask("Pause");
        std::puts("handler of Process returns");
    });
}

void ask_in_handler(drive &d, bool own_thread)
{
    std::thread other;
    d.ask("Transfer", [&] {
        std::puts("handler of Transfer asks for Cancel");
        if (own_thread)
            other = std::thread([&] { d.ask("Cancel"); });
        else
            d.ask("Cancel");
        std::puts("handler of Transfer returns");
    });
    if (other.joinable())
        other.join();
}

void wait_too_late(drive &d)
{
    d.ask("Transfer");
    d.ask("Pause");
    const bool accepted = d.ask("Process");
    d.ask("Unpause");
    std::printf("Process %s, then Unpause\n", accepted ? "accepted" : "refused");
    const auto begin = std::chrono::steady_clock::now();
    d.WaitForStateChange(std::chrono::seconds(1));
    const std::chrono::duration<double, std::milli> waited =
        std::chrono::steady_clock::now() - begin;
    std::printf("WaitForStateChange(1s) returned after %.0f ms\n", waited.count());
}

int main(int, char **argv)
{
    const std::string which = argv[1];
    std::setbuf(stdout, nullptr); // print at once: timeout kills the cases that hang
    drive d;
    d.ask("Trigger");
    if (which == "self")
        ask_in_self_request(d);
    else if (which == "missed")
        wait_too_late(d);
    else
        ask_in_handler(d, which == "thread");
    std::printf("state %s\n", d.state().c_str());
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -isystem . waits.cpp FSM.o -o waits
for c in self nested thread missed; do echo "== $c"; timeout 2 ./waits $c; echo "exit status $?"; done
# -> == self
# -> handler of Process asks for Pause
# -> exit status 124
# -> == nested
# -> handler of Transfer asks for Cancel
# -> exit status 124
# -> == thread
# -> handler of Transfer asks for Cancel
# -> handler of Transfer returns
# -> state IDLE
# -> exit status 0
# -> == missed
# -> Process refused, then Unpause
# -> WaitForStateChange(1s) returned after 1000 ms
# -> state PROCESS_TRANSFER
# -> exit status 0
```

</details>

<div align="center">

| Trường hợp | Kết quả | Lý do |
|:---|:---|:---|
| `self`, `nested` | Handler không trả về, mã thoát 124 | Thread chờ chính nó, và `timeout` dừng chương trình sau 2 giây |
| `thread` | Handler trả về, sau đó `Cancel` đưa máy về `IDLE` | Thread mới chờ `_lock`, không chờ chính nó |
| `missed` | Hàm chờ trả về sau 1000 ms, state vẫn là `PROCESS_TRANSFER` | `Unpause` đã xong trước khi hàm lấy mốc |

</div>

### 10.3. Việc chạy cạnh máy

**Bài toán.** Thu thập dữ liệu forensic đọc ổ đĩa của máy tính và ghi ra USB của người điều tra. Nó không dùng MD Core, dịch vụ chạy các engine quét, nên được phép chạy cùng lúc với cập nhật engine quét. Thao tác quét cần cả ổ đĩa của máy tính lẫn MD Core, nên phải chờ thu thập xong ([`DriveFSM.cpp` dòng 85-88](code/mdd/FSM/DriveFSM.cpp#L85-L88)). Nếu thu thập là một state của máy thì nó loại trừ luôn cả cập nhật engine quét, vì mỗi lúc máy chỉ ở một state.

**Cách làm.** Engine có thêm khái niệm activity: một việc chạy cạnh máy, không phải state của máy. Mỗi activity khai báo tập state mà nó được phép chạy cùng. Với thu thập forensic, tập đó là `IDLE` và `UPDATE_ENGINE` ([dòng 89](code/mdd/FSM/DriveFSM.cpp#L89)). Hai quy tắc nối activity với máy:

<div align="center">

| Quy tắc | Trong code |
|:---|:---|
| Activity chỉ bắt đầu được khi máy đang ở một state trong tập | [`FSM.cpp` dòng 46-61](code/mdd/FSM/FSM.cpp#L46-L61) |
| Khi activity đang chạy, request có thể đưa máy ra khỏi tập bị từ chối trước khi handler chạy | [`FSM.h` dòng 123-126](code/mdd/FSM/FSM.h#L123-L126), [`FSM.cpp` dòng 87-100](code/mdd/FSM/FSM.cpp#L87-L100) |

</div>

`BeginActivity` còn từ chối trong hai trường hợp nữa: activity đó đang chạy, hoặc một activity mà nó khai báo loại trừ đang chạy. Trường hợp sau là guard giữa hai activity, không liên quan tới state của máy.

Nói theo mục 6.3, activity là một máy thứ hai chỉ có hai state là đang chạy và không chạy, đặt cạnh máy chính. Hai quy tắc trong bảng là guard nối hai máy. Nếu viết thành một bảng phẳng thì `IDLE` và `UPDATE_ENGINE` đều phải có thêm một bản "đang thu thập". `DriveFSM` có bốn activity ([`DriveFSM.cpp` dòng 89](code/mdd/FSM/DriveFSM.cpp#L89), [101](code/mdd/FSM/DriveFSM.cpp#L101), [107](code/mdd/FSM/DriveFSM.cpp#L107) và [110](code/mdd/FSM/DriveFSM.cpp#L110)), và cả bốn đều được chạy cùng `IDLE`, nên riêng `IDLE` có thể cần tới $2^4 = 16$ bản.

Chương trình dưới đây chạy activity này trên engine của sản phẩm. Phần sau của output là một observer, được giải thích ở cuối mục:

<details>
<summary>Code</summary>

```cpp
// activity.cpp: an activity that runs beside the machine, and an observer that releases an
// object as soon as the machine leaves a set of states. The activity is the one of
// DriveFSM.cpp line 89, the observer's states are those of line 113.
// Build and run (FSM.o as for gate.cpp):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -isystem . activity.cpp FSM.o -o activity
//   ./activity
#include "drive.hpp"

struct copy_object
{
    copy_object() { std::puts("  copy object created"); }
    ~copy_object() { std::puts("  copy object released"); }
};

// Like TransferFileObserver: a handler puts the object in, and the observer releases it in
// the first state outside its set.
struct copy_observer : FSMSubscriber
{
    std::unique_ptr<copy_object> copy;

    void Notify(const State *s) override
    {
        if (!IsSubscribed(s))
            copy = nullptr;
    }
};

void begin(drive &d)
{
    const bool begun = d.BeginActivity("ForensicCollection");
    std::printf("  BeginActivity in %s: %s\n", d.state().c_str(),
                begun ? "begun" : "refused");
}

int main()
{
    drive d;
    d.AddActivity("ForensicCollection", {"IDLE", "UPDATE_ENGINE"});
    copy_observer observer;
    const auto states = d.GetStatesMap();
    observer.AddState(states.at("PROCESS_TRANSFER"));
    observer.AddState(states.at("PAUSE_TRANSFER"));
    d.RegisterObserver(&observer);

    print_line("state", "request", "handler", "answer", "state after");
    std::puts("-- ForensicCollection beside the machine");
    step(d, "TriggerEngineUpdate");
    begin(d);
    step(d, "DoneUpdateEngine");
    step_result(d, "TriggerScan", true);
    d.EndActivity("ForensicCollection");
    std::puts("  EndActivity");
    step_result(d, "TriggerScan", true);
    begin(d);
    step(d, "DoneScan");
    std::puts("-- an observer of PROCESS_TRANSFER and PAUSE_TRANSFER");
    step(d, "Trigger");
    step(d, "Transfer", [&] { observer.copy = std::make_unique<copy_object>(); });
    for (const char *event : {"Pause", "Unpause", "Pause", "Cancel"})
        step(d, event);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -isystem . activity.cpp FSM.o -o activity
./activity
# -> state             request              handler         answer    state after
# -> -- ForensicCollection beside the machine
# -> IDLE              TriggerEngineUpdate  ran             accepted  UPDATE_ENGINE
# ->   BeginActivity in UPDATE_ENGINE: begun
# -> UPDATE_ENGINE     DoneUpdateEngine     ran             accepted  IDLE
# -> IDLE              TriggerScan          not run         refused   IDLE
# ->   EndActivity
# -> IDLE              TriggerScan          returned true   accepted  SCAN
# ->   BeginActivity in SCAN: refused
# -> SCAN              DoneScan             ran             accepted  IDLE
# -> -- an observer of PROCESS_TRANSFER and PAUSE_TRANSFER
# -> IDLE              Trigger              ran             accepted  PREPARE_TRANSFER
# ->   copy object created
# -> PREPARE_TRANSFER  Transfer             ran             accepted  PROCESS_TRANSFER
# -> PROCESS_TRANSFER  Pause                ran             accepted  PAUSE_TRANSFER
# -> PAUSE_TRANSFER    Unpause              ran             accepted  PROCESS_TRANSFER
# -> PROCESS_TRANSFER  Pause                ran             accepted  PAUSE_TRANSFER
# ->   copy object released
# -> PAUSE_TRANSFER    Cancel               ran             accepted  IDLE
```

</details>

<div align="center">

| Bước | Kết quả | Lý do |
|:---|:---|:---|
| Bắt đầu thu thập ở `UPDATE_ENGINE` | Được | State này nằm trong tập |
| `DoneUpdateEngine` khi đang thu thập | Được nhận | Đích là `IDLE`, cũng nằm trong tập |
| `TriggerScan` khi đang thu thập | Bị từ chối, handler không chạy | Một đích có thể tới là `SCAN`, nằm ngoài tập |
| `TriggerScan` sau khi thu thập xong | Được nhận | Không activity nào đang chạy |
| Bắt đầu thu thập ở `SCAN` | Không được | Quy tắc thứ nhất chặn chiều ngược lại |

</div>

Phép kiểm xét mọi đích mà request có thể dẫn tới. Lúc đó handler chưa chạy, nên engine chưa biết kết quả sẽ là `TriggerScan_1` hay `TriggerScan_0`.

Statechart của Harel cũng có activity, nhưng ở đó nó bắt đầu khi máy vào một state và dừng khi máy rời state đó ([Elekes và cộng sự, mục 5.4](https://arxiv.org/pdf/2309.14884v1)). Activity của MDD không dừng khi máy đổi state. Nó giữ cho máy không rời khỏi tập state đã khai báo.

Phần sau của output giải một bài toán gần giống: một tài nguyên cần tồn tại qua nhiều state. Object chép file phải sống trong cả `PROCESS_TRANSFER` và `PAUSE_TRANSFER`, nên không gắn được vào exit action của riêng một state nào. Engine gọi các observer sau mỗi lần đổi state ([`FSM.h` dòng 166](code/mdd/FSM/FSM.h#L166)). `TransferFileObserver` giải phóng object khi máy tới state đầu tiên nằm ngoài nhóm ([`transfer_file_observer.cpp` dòng 11-16](code/mdd/FSM/transfer_file_observer.cpp#L11-L16)).

Trong lab cũng như trong sản phẩm, handler của `Transfer` tạo object ([`TransferApi_impl.h` dòng 423-429](code/mdd/MddCoreApi/TransferApi_impl.h#L423-L429)), còn observer chỉ giải phóng nó. Output cho thấy object được tạo ở `Transfer` và giải phóng ở `Cancel`, dù trong khoảng đó máy đã chuyển qua lại giữa hai state ba lần. Hai thông báo này in trước hàng của request, vì handler và observer chạy bên trong request, còn chương trình in kết quả sau khi request trả về. Nói theo statechart, đây là exit action của một state cha chứa hai state con (mục 6.3).

## 11. Sai lầm thường gặp

- **"Vài biến `bool` là đủ, chưa cần FSM."** Các biến đó đã là một FSM, chỉ thiếu bảng. Với bốn cờ của job chép file, quên xóa cờ ở một chỗ mở đường tới ba tổ hợp vô nghĩa, và compiler không cảnh báo (mục 2.4).
- **"Ô trống thì trả về state cũ là xong."** Người gọi không phân biệt được event bị từ chối với một transition quay về chính state đó. Trả về `std::optional`, rồi quyết định cách xử lý cho từng ô trống (mục 2.2, 2.3).
- **"Event bị từ chối thì bỏ đi là được."** Có event không được mất. `finish` đến lúc job đang `paused` mà bị bỏ thì job ở `running` mãi sau `resume`. Giữ nó lại, hoặc cho ô đó một dòng (mục 2.3).
- **"Dòng quay về chính state đó không chạy gì thêm."** Với external self-transition, exit và entry chạy lại từ đầu. Cần chạy một action mà không rời state thì dùng internal transition (mục 3.3).
- **"Khởi động worker trong entry của `running` cho gọn."** `resume` cũng vào `running`, nên nó khởi động thêm một worker. Gắn việc này với các dòng `start` (mục 3.2).
- **"Action cần gửi event khác thì cứ gọi thẳng máy."** Lời gọi đệ quy có thể làm mất event bên trong hoặc ghi đè state của nó. Đưa event vào hàng đợi, để nó chờ bước hiện tại xong (mục 4.2).
- **"Đếm số lần thử ngay trong guard cho gọn."** Engine có thể gọi guard mà không chọn dòng đó. Trong ví dụ ở mục 4.3, một câu hỏi hoặc một event bị từ chối là đủ mất một lần thử lại.
- **"Action ném exception thì máy tự về state cũ."** Những bước đã chạy không tự quay lại, nên state và tài nguyên có thể không khớp nhau. Chạy bước có thể hỏng bên ngoài transition, rồi gửi kết quả của nó thành một event (mục 4.4).
- **"Hai state có dòng khác nhau thì là hai state khác nhau."** `running` và `running_again` khác đích ở `pause` mà vẫn tương đương. Chỉ một chuỗi event phân biệt mới chứng minh được hai state khác nhau (mục 5).
- **"Thêm state thì compiler sẽ nhắc những chỗ quên sửa."** Điều đó tùy vào cách viết. `switch` có `default` và bảng được kiểm bằng danh sách state viết tay đều build mà không báo gì (mục 7.4).
- **"Lưu số thứ tự của `enum` là đủ."** Khi một giá trị được chèn vào giữa `enum`, job đã lỗi có thể được đọc thành job đã xong. Lưu tên của state, kèm phiên bản của định dạng (mục 7.5).
- **"Đã hủy job hay hủy timer thì event cũ không đến nữa."** Event đã nằm trong hàng đợi vẫn được xử lý. Cờ dừng chỉ thu hẹp khoảng hở. Event từ worker và timer phải mang số của lần chép hay lần đặt timer (mục 8.2, 8.3).
- **"Test đi qua mọi state là đủ."** Test như vậy chỉ thấy 16 trên 175 máy sai nếu nó chỉ nhìn state cuối. Đi qua mọi dòng thấy 50, vì nó không thử ô trống nào (mục 9.2).
- **"Phần nào của chương trình cũng nên viết thành FSM."** FSM không giúp gì trong ba trường hợp. Chỉ có hai state và một cạnh thì một biến `bool` là đủ. Mọi state chuyển được sang mọi state bằng cùng các event thì bảng không từ chối gì. Số state phụ thuộc vào dữ liệu thì cần biến đếm hay stack (mục 6).

## 12. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Quy tắc | Mục |
|:---|:---|:---|
| Mô tả máy | $\delta : S \times E \rightharpoonup S$, viết thành bảng. Dữ liệu nào quyết định bước tiếp theo thì nằm trong state | 2.1 |
| Ô trống | State giữ nguyên. Chọn cho từng ô: ghi log lỗi, trả lỗi kèm state, bỏ qua, hoặc giữ event lại để thử sau | 2.3 |
| Đặt action | Chạy ở mọi đường vào: entry. Ở mọi đường ra: exit. Ở một cạnh: transition action | 3.1 |
| Tài nguyên | Chỉ cần ở một state: entry lấy, exit trả. Cần qua nhiều state: lấy ở dòng đi vào cả nhóm, trả khi ra khỏi nhóm | 3.2, 10.3 |
| Thứ tự một bước | Tìm dòng, exit, transition action, gán state, entry | 4.1 |
| Event gửi từ trong action | Vào hàng đợi, chờ bước hiện tại xong (run-to-completion) | 4.2 |
| Guard | Chỉ đọc, chạy nhanh, gọi lại ngay thì cho cùng câu trả lời | 4.3 |
| Bước có thể hỏng | Chạy bên ngoài transition, kết quả trở thành event | 4.4 |
| Thêm một state | Chỉ ra chuỗi event phân biệt nó với state gần giống nhất | 5.1 |
| Con số không có giới hạn | Biến đếm đặt cạnh máy, đọc trong guard | 6.1 |
| Quay lại nơi vừa rời đi | Một biến nhớ cho một bậc, một stack cho các lần ngắt lồng nhau | 6.2 |
| Nhiều phần độc lập | Mỗi phần một máy, nối với nhau bằng guard | 6.3 |
| Cách viết trong C++ | Mặc định là bảng `constexpr`, `static_assert` và `count` ở cuối `enum` | 7.4 |
| Lưu xuống đĩa | Tên state, phiên bản định dạng, và mọi dữ liệu thuộc về state | 7.5 |
| Nhiều thread | Một thread giữ máy và một hàng đợi, hoặc cả bước nằm dưới một mutex. Việc chạy lâu nằm ngoài transition | 8.1 |
| Event từ worker và timer | Mang số của lần chép hay lần đặt timer. Sai số thì bỏ | 8.2, 8.3 |
| Kiểm bảng | Bảy phép kiểm trong `static_assert`, cùng một danh sách từ chối viết tay | 9.1 |
| Test | Đi qua mọi dòng, nhìn state sau mỗi event. Máy không chạy từ bảng đã kiểm thì đi qua mọi ô | 9.2 |
| Test guard, action và tài nguyên | Chuỗi event ngẫu nhiên, kiểm bất biến sau mỗi event | 9.3 |
| Log | State trước, event, state mới hoặc "bị từ chối", số job | 9.3 |

</div>

## 13. Nguồn tham khảo

- M. O. Rabin, D. Scott, *Finite Automata and Their Decision Problems*, IBM Journal of Research and Development 3(2), 1959, Definition 1 về automaton và Theorem 11 về automaton không tất định. [doi.org](https://doi.org/10.1147/rd.32.0114)
- G. H. Mealy, *A Method for Synthesizing Sequential Circuits*, Bell System Technical Journal 34(5), 1955, mục 2.1 về đầu ra phụ thuộc đầu vào. [archive.org](https://archive.org/details/bstj34-5-1045)
- E. F. Moore, *Gedanken-experiments on Sequential Machines*, Automata Studies (Annals of Mathematics Studies 34), 1956, phần mở đầu về mô hình và thí nghiệm, Theorem 6 về độ dài chuỗi phân biệt. [cs.cmu.edu](https://www.cs.cmu.edu/~cdm/resources/Moore1956-gedanken-experiments.pdf)
- J. Berstel, L. Boasson, O. Carton, I. Fagnot, *Minimization of Automata*, 2010, mục 4.1 về thuật toán của Moore, Proposition 5.3 về thuật toán của Hopcroft. [arxiv.org](https://arxiv.org/abs/1010.5318v3)
- T. Malkin, *Handout 3: The Myhill-Nerode Theorem and Implications*, Columbia COMS W3261, 2024, Theorem 2.5. [cs.columbia.edu](https://www.cs.columbia.edu/~tal/3261/fall24/Handouts/3_Myhill_Nerode.pdf)
- J. Erickson, *Models of Computation*, Lecture 3: *Finite-State Machines*, 2018, Theorem 3.3 về định lý Kleene. [jeffe.cs.illinois.edu](https://jeffe.cs.illinois.edu/teaching/algorithms/models/03-automata.pdf)
- University of Washington, *CSE 311 Lecture 27: Irregular Languages*, 2024, slide 17-20 về ngoặc lồng nhau. [courses.cs.washington.edu](https://courses.cs.washington.edu/courses/cse311/24wi/lecture/24-irregular.pdf)
- D. Harel, *Statecharts: A Visual Formalism for Complex Systems*, Science of Computer Programming 8(3), 1987. Bài gốc của statechart, dẫn lại qua É. André và cộng sự. [doi.org](https://doi.org/10.1016/0167-6423%2887%2990035-9)
- É. André và cộng sự, *Formalizing UML State Machines for Automated Verification - A Survey*, 2024, phần mở đầu. [arxiv.org](https://arxiv.org/abs/2407.17215v1)
- M. Elekes, V. Molnár, Z. Micskei, *To Do or Not to Do: Semantics and Patterns for Do Activities in UML PSSM State Machines*, 2023, mục 5.4 về activity của statechart. [arxiv.org](https://arxiv.org/abs/2309.14884v1)
- W3C, *State Chart XML (SCXML): State Machine Notation for Control Abstraction*, Recommendation ngày 1 tháng 9 năm 2015: mục 3.1 (state và transition), 3.4 (vùng song song), 3.12.2 (event báo lỗi), 3.13 (chọn và thực hiện transition), 4.9 (action lỗi), 5.9.1 (điều kiện), phụ lục D (thuật toán). [w3.org](https://www.w3.org/TR/scxml/)
- Boost, *Meta State Machine (MSM)*, 1.74.0, 2020: [User Guide](https://www.boost.org/doc/libs/1_74_0/libs/msm/doc/HTML/index.html) về thứ tự chọn dòng, event bị hoãn, internal transition và lúc gán state, cùng [`state_machine.hpp`](https://github.com/boostorg/msm/blob/boost-1.74.0/include/boost/msm/back/state_machine.hpp).
- Boost, *Boost.Asio*, 1.74.0, 2020: [`basic_waitable_timer::cancel`](https://www.boost.org/doc/libs/1_74_0/doc/html/boost_asio/reference/basic_waitable_timer/cancel/overload1.html), phần Remarks.
- libssh, *CVE-2018-10933: Authentication bypass in server code*, 2018: [advisory](https://www.libssh.org/security/advisories/CVE-2018-10933.txt), cùng `packet.c` và `auth.c` của bản [0.8.3](https://github.com/libssh/libssh-mirror/tree/libssh-0.8.3/src) và [0.8.4](https://github.com/libssh/libssh-mirror/tree/libssh-0.8.4/src).
- W. Eddy (biên tập), RFC 9293, *Transmission Control Protocol (TCP)*, 2022, mục 3.3.2 về các state, mục 3.10.7.1 về segment đến ở CLOSED. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9293.html)
- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 4 về thứ tự thông điệp. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446.html)
- GNU, *Using the GNU Compiler Collection*, 11.4.0, 2023: [`-Wswitch`, `-Wswitch-enum`](https://gcc.gnu.org/onlinedocs/gcc-11.4.0/gcc/Warning-Options.html) và [`-ftree-switch-conversion`](https://gcc.gnu.org/onlinedocs/gcc-11.4.0/gcc/Optimize-Options.html).
- GCC 11.4, *libstdc++*, 2023: [`include/std/variant`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/variant), kiểu của chỉ số và `std::get`.
- ISO/IEC JTC1/SC22/WG21, N4659, *Working Draft, Standard for Programming Language C++*, 2017, [[variant.visit]](https://timsong-cpp.github.io/cppwp/n4659/variant.visit), [[dcl.constexpr]](https://timsong-cpp.github.io/cppwp/n4659/dcl.constexpr).
- R. M. Hierons, M. R. Mousavi, *Complete FSM Testing Using Strong Separability*, 2025, mục I về giới hạn của test đi qua mọi dòng. [arxiv.org](https://arxiv.org/abs/2502.04035v1)
- F. Vaandrager, P. Fiterău-Broştean, I. Melse, *Completeness of FSM Test Suites Reconsidered*, 2024, mục 1 về W-method. [arxiv.org](https://arxiv.org/abs/2410.19405v1)
- OPSWAT, *MetaDefender Drive*, nhánh v4.4.13, commit `92217bd4`, 2026: `FSM/FSM.h`, `FSM/FSM.cpp`, `FSM/DriveFSM.h`, `FSM/DriveFSM.cpp`, `FSM/transfer_file_observer.cpp`, `TransferFiles/transfer_process_v2.h`, `MddCoreApi/ScanApi_impl.h` và `MddCoreApi/TransferApi_impl.h`, chép ở [`code/mdd/`](code/mdd/).
