# Trie (prefix tree)

> Note này không cần note tiền đề. Biết cây tìm kiếm và hash map là đủ. Phần ứng dụng dùng đường dẫn và thư mục, xem [filesystem.md](../../filesystem/filesystem.md). Điều đáng ngạc nhiên nhất: trie không tự tiết kiệm bộ nhớ. Với 193 882 đường dẫn thật trong `/usr`, trie theo ký tự tốn 264.6 MiB, gấp 9 lần một `std::unordered_set` (28.7 MiB). Thứ trie mang lại là cấu trúc cây: liệt kê từng thư mục, cộng số liệu theo nhánh, và gộp hai tập khóa theo đường dẫn.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), CPU Intel Core Ultra 7 165H. Tập đường dẫn là mọi file thường trong `/usr` của máy đo, sắp theo byte. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Code MDD được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/), giữ đúng số dòng của bản gốc. Chương trình đo ở mục 7 dùng danh sách HSTS ở Chromium tag `155.0.8059.39`, và model gợi ý `OnDeviceHeadSuggestENUS500000` phiên bản `20251024.824731831.14` mà Chrome tải về máy đo.

## 1. Ý chính cần nắm

**Trie** (cây tiền tố, prefix tree) là cây tìm kiếm mà khóa không nằm trong node. Mỗi cạnh mang một mảnh của khóa: một ký tự, hoặc một thành phần (segment) của đường dẫn. Khóa của một node là chuỗi các mảnh trên đường đi từ gốc tới node đó. Hai khóa chung tiền tố thì chung đoạn đường đầu.

> Trie tra một khóa trong số bước bằng số mảnh của khóa, dù cây giữ bốn khóa hay một triệu khóa. Nhưng thế mạnh thật của nó là cấu trúc: mọi khóa có chung một tiền tố nằm trong cùng một cây con.

Ba điều quan trọng nhất:

- **Là gì**: mỗi node có một bảng con, tra theo mảnh tiếp theo của khóa, và một cờ cho biết có khóa kết thúc tại node đó (mục 2).
- **Để làm gì**: tra theo tiền tố như autocomplete hay bảng định tuyến, liệt kê con của một thư mục, cộng số liệu theo nhánh, và gộp hai tập khóa đến theo thứ tự bất kỳ (mục 5). Integrity Check của MDD dùng trie để so hai lần scan một ổ đĩa (mục 6). Chromium dùng trie cho danh sách HSTS nạp sẵn và cho gợi ý omnibox khi mạng kém (mục 7).
- **Vì sao phải hiểu kỹ**: chọn sai đơn vị tách khóa thì trie tốn bộ nhớ gấp 9 lần hash set (mục 4). Xóa khóa mà không dọn node rỗng thì cây không bao giờ nhỏ lại (mục 3.3).

## 2. Cấu trúc trie

Hình dưới là trie theo ký tự của bốn khóa `car`, `cart`, `cat` và `cow`. Ba khóa đầu chung tiền tố `ca`, nên dùng chung hai node `c` và `ca`:

<p align="center">
  <img src="images/trie_words.svg" alt="Trie của bốn khóa car, cart, cat, cow, với đường tra cart và cây con của tiền tố ca">
</p>

### 2.1. Node và cờ kết thúc khóa

Node của trie có hai phần. Bảng con (children) ánh xạ mảnh tiếp theo của khóa tới node con. Cờ `end` cho biết có một khóa kết thúc đúng tại node này:

```cpp
struct node {
    std::map<char, std::unique_ptr<node>> next;
    bool end = false;
};
```

Node không lưu khóa. Khóa `car` là ba ký tự `c`, `a`, `r` trên ba cạnh từ gốc xuống node đó.

Cờ `end` là phần dễ bỏ sót nhất. Node `ca` có trong cây, nhưng `ca` chỉ là tiền tố chung, không phải khóa. Node `car` là một khóa, dù nó còn con `cart`. Chỉ cờ `end` phân biệt được hai trường hợp này. Dựa vào việc node có con hay không thì sai với `car`.

### 2.2. Bảng con

Kiểu bảng con quyết định tốc độ tìm một con và bộ nhớ của mỗi node:

<div align="center">

| Bảng con | Tìm một con | Bộ nhớ | Duyệt con theo thứ tự |
|:---|:---|:---|:---:|
| Mảng 26 hay 256 con trỏ | đọc một ô mảng | 208 hay 2048 byte mỗi node, kể cả node lá | có |
| Vector đã sắp xếp | tìm nhị phân | theo số con thật | có |
| `std::map` | đi trên cây đỏ đen | một node cây cho mỗi con | có |
| `std::unordered_map` | tính hash | bucket, cộng một node cho mỗi con | không |

</div>

Mảng là cách trong sách giáo khoa, với bảng chữ cái 26 chữ thường. Nó nhanh nhất nhưng tốn nhất, vì phần lớn node chỉ có một hai con. Trie theo ký tự ở mục 4.1 có 2 161 681 node. Với mảng 256 con trỏ, chừng đó node cần 4.1 GiB. Với `std::map`, nó tốn 264.6 MiB, khoảng 128 byte mỗi node.

## 3. Các thao tác

### 3.1. Chèn và tra

Chèn đi từ gốc theo từng mảnh của khóa. Thiếu con nào thì tạo con đó. Đi hết khóa thì bật cờ `end`:

```cpp
void insert(node* n, const std::string& key) {
    for (char c : key) {
        auto& child = n->next[c];
        if (!child) {
            child = std::make_unique<node>();
            ++nodes;
        }
        n = child.get();
    }
    n->end = true;
}
```

Tra cũng đi như vậy nhưng không tạo gì. Thiếu một con là khóa không có. Đi hết khóa thì kết quả là cờ `end` của node cuối. Tra `cart` trong hình ở mục 2 đi qua bốn cạnh, mỗi cạnh tìm một lần trong bảng con. Số bước bằng độ dài khóa, không phụ thuộc số khóa trong cây.

### 3.2. Tra theo tiền tố

Tra theo tiền tố có hai bước. Bước một đi tới node của tiền tố, giống tra một khóa. Bước hai duyệt cây con của node đó theo chiều sâu (DFS). Mỗi node có `end` trong cây con là một khóa bắt đầu bằng tiền tố. Với tiền tố `ca`, khung nét đứt trong hình ở mục 2 cho `car`, `cart` và `cat`.

Lúc duyệt, chương trình giữ khóa đang dựng như một stack. Xuống một cạnh thì thêm ký tự của cạnh đó, quay lên thì bỏ ký tự cuối. MDD dùng đúng kỹ thuật này để dựng lại đường dẫn (mục 6.5 và mục 6.8).

### 3.3. Xóa khóa

Xóa một khóa gồm hai việc. Việc đầu là tắt cờ `end` ở node cuối của khóa. Việc sau là dọn node thừa: đi ngược từ node đó lên gốc, node nào không còn con và không có `end` thì xóa khỏi cha. Bỏ việc sau thì tra vẫn đúng, nhưng cây không bao giờ nhỏ lại.

Hai lần xóa trên cây ở mục 2 cho thấy hai trường hợp:

<div align="center">

| Thao tác | Việc xảy ra | Số node |
|:---|:---|---:|
| Chèn bốn khóa | như hình ở mục 2 | 8 |
| Xóa `car` | node `car` còn con `cart`, nên chỉ tắt cờ `end` | 8 |
| Xóa `cart` | xóa node `cart`. Node `car` giờ không có con và không có `end`, nên bị xóa theo | 6 |

</div>

Chương trình dưới đây cài bốn thao tác trên trie theo ký tự, rồi chạy đúng các bước ở mục 2 và mục 3:

<details>
<summary>Code</summary>

```cpp
// A character trie: insert, exact search, prefix search, and erase that prunes empty nodes.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra trie_ops.cpp -o /tmp/trie_ops && /tmp/trie_ops
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct node {
    std::map<char, std::unique_ptr<node>> next;
    bool end = false;
};

static int nodes = 1;

void insert(node* n, const std::string& key) {
    for (char c : key) {
        auto& child = n->next[c];
        if (!child) {
            child = std::make_unique<node>();
            ++nodes;
        }
        n = child.get();
    }
    n->end = true;
}

const node* walk(const node* n, const std::string& s) {
    for (char c : s) {
        auto it = n->next.find(c);
        if (it == n->next.end()) return nullptr;
        n = it->second.get();
    }
    return n;
}

bool contains(const node* root, const std::string& key) {
    const node* n = walk(root, key);
    return n && n->end;
}

void collect(const node* n, std::string& key, std::vector<std::string>& out) {
    if (n->end) out.push_back(key);
    for (const auto& [c, child] : n->next) {
        key.push_back(c);
        collect(child.get(), key, out);
        key.pop_back();
    }
}

std::vector<std::string> starts_with(const node* root, const std::string& prefix) {
    std::vector<std::string> out;
    if (const node* n = walk(root, prefix)) {
        std::string key = prefix;
        collect(n, key, out);
    }
    return out;
}

// Returns true when the parent should delete n: no key ends at n and n has no child.
bool erase(node* n, const std::string& key, size_t i = 0) {
    if (i == key.size()) {
        n->end = false;
    } else {
        auto it = n->next.find(key[i]);
        if (it == n->next.end()) return false;
        if (erase(it->second.get(), key, i + 1)) {
            n->next.erase(it);
            --nodes;
        }
    }
    return !n->end && n->next.empty();
}

int main() {
    node root;
    for (const char* w : {"car", "cart", "cat", "cow"}) insert(&root, w);
    std::printf("insert car, cart, cat, cow: %d nodes\n", nodes);
    std::printf("walk(\"ca\") found a node: %d, contains(\"ca\"): %d, contains(\"car\"): %d\n",
                walk(&root, "ca") != nullptr, contains(&root, "ca"), contains(&root, "car"));
    std::printf("starts_with(\"ca\"):");
    for (const auto& k : starts_with(&root, "ca")) std::printf(" %s", k.c_str());
    std::printf("\n");
    erase(&root, "car");
    std::printf("erase car:  %d nodes, contains(\"cart\"): %d\n", nodes, contains(&root, "cart"));
    erase(&root, "cart");
    std::printf("erase cart: %d nodes, contains(\"cat\"): %d\n", nodes, contains(&root, "cat"));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra trie_ops.cpp -o /tmp/trie_ops && /tmp/trie_ops
# -> insert car, cart, cat, cow: 8 nodes
# -> walk("ca") found a node: 1, contains("ca"): 0, contains("car"): 1
# -> starts_with("ca"): car cart cat
# -> erase car:  8 nodes, contains("cart"): 1
# -> erase cart: 6 nodes, contains("cat"): 1
```

</details>

`walk("ca")` tìm thấy node, nhưng `contains("ca")` trả về 0. Có node chưa chắc đã có khóa (mục 2.1).

### 3.4. Độ phức tạp

Gọi $L$ là số mảnh của khóa, $n$ là số khóa trong cây, $k$ là số con nhiều nhất của một node, và $c$ là chi phí tìm một con trong bảng con:

$$
\begin{aligned}
\text{insert, search} &= O(L \cdot c) \\
\text{starts\_with}(p) &= O(|p| \cdot c + m), \quad m = \text{nodes under } p \\
\text{nodes} &\le 1 + \textstyle\sum_{i=1}^{n} L_i
\end{aligned}
$$

Với mảng con trỏ, $c = O(1)$. Với `std::map`, $c = O(\log k)$. Với `std::unordered_map`, $c$ trung bình là thời gian hash một mảnh.

Hash set cần $O(L)$ để hash cả khóa, rồi $O(L)$ để so khóa khi trúng bucket. `std::set` cần $O(\log n)$ lần so chuỗi, mỗi lần tới $O(L)$. Chỉ trie không phụ thuộc $n$. Nhưng độ phức tạp tốt hơn chưa chắc đã nhanh hơn. Mỗi bước của trie là một lần nhảy theo con trỏ tới một node khác trong bộ nhớ. Bảng ở mục 4.1 cho thấy trie theo ký tự tra chậm hơn hash set 4 lần.

## 4. Đơn vị tách khóa

### 4.1. Ký tự và segment

Trie cổ điển tách khóa theo ký tự, nhưng đơn vị tách là tùy chọn. Với đường dẫn file, tách theo dấu `/` hợp lý hơn:

<div align="center">

| Cách tách | Các mảnh của `/etc/hosts` | Số cấp |
|:---|:---|---:|
| Theo ký tự | `/`, `e`, `t`, `c`, `/`, `h`, `o`, `s`, `t`, `s` | 10 |
| Theo segment | `etc`, `hosts` | 2 |

</div>

Trie theo segment (segment trie) nông hơn nhiều, và mỗi cấp khớp đúng một thư mục. Cây thư mục của filesystem cũng là một trie theo segment. Kernel tìm một đường dẫn bằng cách đi từng thành phần từ gốc xuống (mục 5.2 của [filesystem.md](../../filesystem/filesystem.md)).

Chương trình dưới đây đọc đường dẫn của mọi file trong `/usr` từ stdin, rồi dựng bốn cấu trúc từ chúng. Với mỗi cấu trúc, nó đo heap bằng `mallinfo2()`, thời gian tra lần lượt mọi đường dẫn, và thời gian đếm số file dưới `/usr/include/`:

<details>
<summary>Code</summary>

```cpp
// Heap size, lookup time and prefix query time of four sets of file paths read from stdin.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra trie_mem.cpp -o /tmp/trie_mem
//   find /usr -xdev -type f | LC_ALL=C sort | /tmp/trie_mem
#include <malloc.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using clk = std::chrono::steady_clock;

static double heap_mib() {
    struct mallinfo2 m = mallinfo2();
    return (m.uordblks + m.hblkhd) / 1048576.0;
}

static double best_ns(const std::function<void()>& f) {
    double best = 1e30;
    for (int i = 0; i < 3; ++i) {
        auto t0 = clk::now();
        f();
        best = std::min(best, std::chrono::duration<double, std::nano>(clk::now() - t0).count());
    }
    return best;
}

static bool has_prefix(const std::string& s, const std::string& p) {
    return s.compare(0, p.size(), p) == 0;
}

struct char_node {
    std::map<char, std::unique_ptr<char_node>> next;
    bool end = false;
};

struct seg_node {
    std::unordered_map<std::string, std::unique_ptr<seg_node>> next;
    bool end = false;
};

template <class N>
static void stats(const N* n, size_t& nodes, size_t& keys, size_t& chain) {
    ++nodes;
    keys += n->end;
    chain += n->next.size() == 1 && !n->end;
    for (const auto& kv : n->next) stats(kv.second.get(), nodes, keys, chain);
}

template <class N>
static size_t count_keys(const N* n) {
    size_t nodes = 0, keys = 0, chain = 0;
    stats(n, nodes, keys, chain);
    return keys;
}

static const char_node* char_find(const char_node* n, const std::string& key) {
    for (char c : key) {
        auto it = n->next.find(c);
        if (it == n->next.end()) return nullptr;
        n = it->second.get();
    }
    return n;
}

static const seg_node* seg_find(const seg_node* n, const std::string& path) {
    std::string part;
    for (size_t i = 0, j; i < path.size(); i = j + 1) {
        j = path.find('/', i);
        if (j == std::string::npos) j = path.size();
        if (j == i) continue;
        part.assign(path, i, j - i);
        auto it = n->next.find(part);
        if (it == n->next.end()) return nullptr;
        n = it->second.get();
    }
    return n;
}

static size_t found, under;

static void report(const char* name, double mib, double lookup_ns, double prefix_ns) {
    std::printf("%-28s %6.1f MiB  %5.0f ns per lookup  %7.1f us for the prefix  (found %zu, under prefix %zu)\n",
                name, mib, lookup_ns, prefix_ns / 1000, found, under);
}

int main() {
    std::vector<std::string> paths;
    size_t text = 0;
    for (std::string line; std::getline(std::cin, line);) {
        text += line.size();
        paths.push_back(std::move(line));
    }
    const std::string prefix = "/usr/include/";
    const double n = paths.size();
    std::printf("%zu paths, %.1f MiB of path text, prefix %s\n", paths.size(), text / 1048576.0, prefix.c_str());

    {
        double h0 = heap_mib();
        std::unordered_set<std::string> s(paths.begin(), paths.end());
        double mib = heap_mib() - h0;
        double ns = best_ns([&] { found = 0; for (const auto& p : paths) found += s.count(p); }) / n;
        double pre = best_ns([&] { under = 0; for (const auto& k : s) under += has_prefix(k, prefix); });
        report("unordered_set<string>", mib, ns, pre);
    }
    {
        double h0 = heap_mib();
        std::set<std::string> s(paths.begin(), paths.end());
        double mib = heap_mib() - h0;
        double ns = best_ns([&] { found = 0; for (const auto& p : paths) found += s.count(p); }) / n;
        double pre = best_ns([&] {
            under = 0;
            for (auto it = s.lower_bound(prefix); it != s.end() && has_prefix(*it, prefix); ++it) ++under;
        });
        report("set<string>", mib, ns, pre);
    }
    {
        double h0 = heap_mib();
        char_node root;
        for (const auto& p : paths) {
            char_node* x = &root;
            for (char c : p) {
                auto& child = x->next[c];
                if (!child) child = std::make_unique<char_node>();
                x = child.get();
            }
            x->end = true;
        }
        double mib = heap_mib() - h0;
        double ns = best_ns([&] {
            found = 0;
            for (const auto& p : paths) { auto x = char_find(&root, p); found += x && x->end; }
        }) / n;
        double pre = best_ns([&] { auto x = char_find(&root, prefix); under = x ? count_keys(x) : 0; });
        report("char trie, std::map", mib, ns, pre);
        size_t nodes = 0, keys = 0, chain = 0;
        stats(&root, nodes, keys, chain);
        std::printf("  %zu nodes (%.1f per path), %zu of them (%.0f%%) have one child and end no key\n",
                    nodes, nodes / n, chain, 100.0 * chain / nodes);
        std::printf("  the same nodes with 256 child pointers each: %.1f GiB\n",
                    nodes * sizeof(char_node* [256]) / 1073741824.0);
    }
    {
        double h0 = heap_mib();
        seg_node root;
        for (const auto& p : paths) {
            seg_node* x = &root;
            for (size_t i = 0, j; i < p.size(); i = j + 1) {
                j = p.find('/', i);
                if (j == std::string::npos) j = p.size();
                if (j == i) continue;
                auto& child = x->next[p.substr(i, j - i)];
                if (!child) child = std::make_unique<seg_node>();
                x = child.get();
            }
            x->end = true;
        }
        double mib = heap_mib() - h0;
        double ns = best_ns([&] {
            found = 0;
            for (const auto& p : paths) { auto x = seg_find(&root, p); found += x && x->end; }
        }) / n;
        double pre = best_ns([&] { auto x = seg_find(&root, prefix); under = x ? count_keys(x) : 0; });
        report("segment trie, unordered_map", mib, ns, pre);
        size_t nodes = 0, keys = 0, chain = 0;
        stats(&root, nodes, keys, chain);
        std::printf("  %zu nodes (%.2f per path)\n", nodes, nodes / n);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra trie_mem.cpp -o /tmp/trie_mem
find /usr -xdev -type f | LC_ALL=C sort | /tmp/trie_mem
# -> 193882 paths, 11.2 MiB of path text, prefix /usr/include/
# -> unordered_set<string>          28.7 MiB     61 ns per lookup   9867.9 us for the prefix  (found 193882, under prefix 21015)
# -> set<string>                    29.0 MiB     92 ns per lookup    192.8 us for the prefix  (found 193882, under prefix 21015)
# -> char trie, std::map           264.6 MiB    250 ns per lookup   5326.3 us for the prefix  (found 193882, under prefix 21015)
# ->   2161681 nodes (11.1 per path), 1874560 of them (87%) have one child and end no key
# ->   the same nodes with 256 child pointers each: 4.1 GiB
# -> segment trie, unordered_map    36.6 MiB    188 ns per lookup    516.3 us for the prefix  (found 193882, under prefix 21015)
# ->   216615 nodes (1.12 per path)
```

</details>

<div align="center">

| Cấu trúc | Heap (MiB) | Tra một khóa (ns) | Đếm file dưới `/usr/include/` (µs) |
|:---|---:|---:|---:|
| `std::unordered_set<std::string>` | 28.7 | 61 | 9868 |
| `std::set<std::string>` | 29.0 | 92 | 193 |
| Trie theo ký tự, `std::map` | 264.6 | 250 | 5326 |
| Trie theo segment, `std::unordered_map` | 36.6 | 188 | 516 |

</div>

Bốn điều rút ra từ bảng:

- **Trie theo ký tự tốn gấp 9 lần hash set.** Mỗi đường dẫn sinh trung bình 11.1 node. Phần đầu đường dẫn được dùng chung, nhưng phần cuối tên file gần như không trùng với file nào khác. Mỗi ký tự ở phần đó thành một node riêng. 87% số node chỉ có một con và không là cuối khóa nào.
- **Trie theo segment chỉ có 1.12 node mỗi đường dẫn, nhưng vẫn tốn hơn hash set khoảng 28%.** Văn bản của mọi đường dẫn chỉ có 11.2 MiB. Phần tiết kiệm nhờ chung tiền tố nhỏ hơn chi phí của một `std::unordered_map` trong mỗi node.
- **Hash set tra một khóa nhanh nhất, nhưng tra theo tiền tố chậm nhất.** Nó không biết khóa nào chung tiền tố, nên phải đọc hết 193 882 khóa.
- **`std::set` tra theo tiền tố nhanh nhất.** Các khóa chung tiền tố nằm liền nhau theo thứ tự, nên gọi `lower_bound("/usr/include/")` rồi đọc tiếp là đủ.

Chương trình tra mọi đường dẫn theo thứ tự đã sắp, cũng là thứ tự chèn. Thời gian tra phụ thuộc thứ tự đó, nên cột thời gian chỉ dùng để so bốn cấu trúc với nhau.

### 4.2. Nén đường đi

87% node của trie theo ký tự nằm trên những đoạn thẳng: một con, không là cuối khóa. Nén đường đi (path compression) gộp mỗi đoạn như vậy thành một cạnh mang cả chuỗi ký tự. Trie đã nén gọi là radix tree, hay Patricia trie theo bài báo của Morrison năm 1968. Mỗi node của radix tree, trừ gốc, có ít nhất hai con hoặc là cuối một khóa. Vì vậy cây có $n$ khóa thì không quá $2n$ node.

Linux dùng radix tree ở nhiều chỗ. Page cache tìm page theo vị trí trong file bằng XArray, một radix tree. Bảng định tuyến IPv4 là một LC-trie (`fib_trie`), trie vừa nén đường đi vừa nén nhiều cấp thành một. Trie HSTS và model gợi ý omnibox của Chromium đều nén đường đi (mục 7). Radix tree có cơ chế riêng, nên sẽ có note riêng ở `ds/radix_tree/`.

## 5. So sánh với hash set và `std::set`

Bảng dưới so ba cấu trúc trên các câu hỏi hay gặp với một tập đường dẫn:

<div align="center">

| Câu hỏi | `std::unordered_set` | `std::set` | Trie theo segment |
|:---|:---|:---|:---|
| Đường dẫn này có trong tập không | nhanh nhất | được | được |
| Mọi file dưới `/usr/include/` | phải đọc hết tập | `lower_bound` rồi đọc liền | đi tới node rồi duyệt cây con |
| Các con trực tiếp của `/usr` | phải đọc hết tập | đọc cả cây con rồi lọc | đọc bảng con của một node |
| Số file thay đổi trong mỗi thư mục | dựng thêm một map | dựng thêm một map | cộng từ con lên cha trong một lần duyệt |
| Ghi tập ra đĩa, mỗi tên thư mục một lần | phải sắp xếp trước | so từng cặp đường dẫn liền nhau | duyệt cây và ghi theo cấp |

</div>

Chỉ cần biết một khóa có hay không thì dùng hash set. Cần thêm tra theo tiền tố hay duyệt theo thứ tự thì `std::set` hoặc vector đã sắp là đủ. Trie đáng dùng khi bài toán cần chính cấu trúc cây: liệt kê từng cấp, cộng số liệu theo nhánh, hay gộp hai tập theo từng thư mục. Integrity Check của MDD cần cả ba (mục 6). HSTS preload của Chromium chọn trie vì một lý do khác: trie nén được cả danh sách vào binary và tra thẳng trên đó (mục 7.4).

## 6. Integrity Check trong MDD

**Bài toán.** Một lần scan của MetaDefender Drive có thể chọn một report cũ làm baseline, thường là lần scan sạch gần nhất. Hết scan, MDD phải báo từng file là thêm mới (ADDED), bị xóa (DELETED) hay bị sửa (MODIFIED) so với baseline. File không đổi thì không báo. Bốn ràng buộc định hình lời giải:

<div align="center">

| Ràng buộc | Hệ quả |
|:---|:---|
| Ổ đĩa có thể có hàng triệu file | Không giữ cả hai lần scan trong RAM dưới dạng danh sách |
| Kết quả scan về theo thứ tự bất kỳ, từ nhiều thread | Cấu trúc phải gộp được bất kể thứ tự |
| Mount point của một ổ có thể khác giữa hai lần scan | Khóa là đường dẫn theo UUID của volume (mục 6.1) |
| Kết quả cần liệt kê được theo từng thư mục | Phải giữ cấu trúc cây và cộng số liệu theo nhánh |

</div>

**Cách làm.** MDD dùng trie theo segment ở cả ba chặng. Trong lúc scan, lớp `FileData` gom đường dẫn và MD5 của từng file vào một cây, rồi ghi cây ra các file text `clean_file_N`. Cuối lần scan, lớp `TrieNode_2` đọc các file đó của cả baseline lẫn lần scan này vào một cây chung. Nó so hash ngay lúc chèn và xóa file nào giống nhau. Cây còn lại được ghi ra file `compared_report`, rồi được dựng lại khi người dùng mở report:

<p align="center">
  <img src="images/integrity_flow.svg" alt="Ba cây trong Integrity Check: FileData lúc scan, TrieNode_2 so sánh cuối lần scan, TrieNode_2 hiển thị khi mở report">
</p>

Hai lớp khác nhau, chỉ dùng chung định dạng file:

<div align="center">

| Thuộc tính | `FileData` | `TrieNode_2` |
|:---|:---|:---|
| Khai báo | [`file_db.h`, dòng 44-49](code/mdd/database/file_db.h#L44-L49) | [`Trie.h`, dòng 25-193](code/mdd/Trie.h#L25-L193) |
| Bảng con | `std::map`, có thứ tự | `std::unordered_map`, không thứ tự |
| Hash mỗi file | một, `_data` | hai, `_oldHash` và `_newHash` |
| Mutex | không có, lớp ghi khóa bên ngoài | một `std::mutex` trong mỗi node |
| Cách giữ RAM có giới hạn | cắt cây mỗi 10 MiB | xóa file có hai hash giống nhau |
| Chạy khi | đang scan | cuối lần scan, và khi mở report |

</div>

### 6.1. Khóa theo UUID

Khóa của trie là đường dẫn trong đó mount point được thay bằng UUID của volume. `ParsingResult()` gọi `ReplaceMountPointWithUUID()` rồi mới thêm file vào cây ([`session.cpp`, dòng 1162](code/mdd/session.cpp#L1162)). File `/media/USB_DRIVE/etc/hosts` trên volume `1234-ABCD` thành khóa `1234-ABCD/etc/hosts`. Mỗi volume vì vậy là một nhánh ngay dưới gốc, và khóa không đổi khi mount point đổi. Giá trị đi kèm khóa là MD5 của file, lấy từ trường `file_info.md5` trong kết quả scan.

### 6.2. Ghi đường dẫn lúc scan

`FileDbWriter::AddFile()` cắt khóa thành các segment rồi đi xuống cây, tạo node còn thiếu ([`file_db.h`, dòng 64-79](code/mdd/database/file_db.h#L64-L79)):

```cpp
_size += file.size() + data.size();
auto stackPath = Break(file);

auto ptr = _files;
for (const auto &s : stackPath) {
    if (ptr->_subFiles.end() == ptr->_subFiles.find(s)) {
        ptr->_subFiles[s] = std::make_shared<FileData>();
        ptr->_isDir = true;
    }
    ptr = ptr->_subFiles[s];
}

ptr->_data = data;
```

Đây là thao tác chèn ở mục 3.1, với bảng con `std::map` và giá trị là MD5. Node nào vừa có con đầu tiên thì được đánh dấu là thư mục.

Vì là trie, thứ tự kết quả về không ảnh hưởng tới cây. Ba file dưới đây về lẫn lộn, nhưng `passwd` vẫn nằm cạnh `hosts`:

<div align="center">

| Thứ tự về | `AddFile(...)` | Việc trên cây |
|:---:|:---|:---|
| 1 | `1234-ABCD/etc/hosts`, `2b2b2b` | tạo `1234-ABCD`, `etc` và `hosts` |
| 2 | `1234-ABCD/tmp/evil.sh`, `5e5e5e` | dùng lại `1234-ABCD`, tạo `tmp` và `evil.sh` |
| 3 | `1234-ABCD/etc/passwd`, `3c3c3c` | dùng lại `1234-ABCD` và `etc`, tạo `passwd` |

</div>

MD5 thật dài 32 ký tự hex. Các ví dụ trong mục 6 rút gọn còn 6 ký tự.

`FileData` không có thao tác xóa, nên cây lớn dần theo số file. Để giữ RAM có giới hạn, lớp `IntegrityDataFilesWriter` cắt cây thành nhiều chunk ([`file_db.h`, dòng 128-145](code/mdd/database/file_db.h#L128-L145)). Nó cộng độ dài khóa và độ dài hash của từng file vào một bộ đếm. Bộ đếm vượt 10 MiB (10 485 760 byte) thì nó ghi cây ra file `clean_file_N`, hủy cây, và bắt đầu cây mới cho `clean_file_N+1`. Cuối scan, `Close()` ghi nốt cây đang dở ([dòng 148-153](code/mdd/database/file_db.h#L148-L153)).

Bộ đếm tính đường dẫn đầy đủ, nhưng file chỉ ghi tên ngắn. Vì vậy `clean_file_N` nhỏ hơn 10 MiB nhiều. Trong chương trình đo ở mục 6.9, chunk đầu tiên có 101 765 file và chỉ nặng 5.65 MiB.

### 6.3. Định dạng PUSH, POP và FILE

`Save()` ghi cây theo chiều sâu, mỗi node một dòng ([`file_db.h`, dòng 91-103](code/mdd/database/file_db.h#L91-L103)). Vào một thư mục thì ghi `PUSH` và tên thư mục. Gặp một file thì ghi `FILE`, tên file và hash. Ra khỏi thư mục thì ghi `POP`. Hình dưới đặt cây của ví dụ ở mục 6.2 cạnh từng dòng của file mà nó sinh ra:

<p align="center">
  <img src="images/push_pop_file.svg" alt="Cây FileData của ví dụ và mười một dòng PUSH, FILE, POP mà Save() ghi ra">
</p>

Dòng `FILE` chỉ có tên ngắn. Đường dẫn của file nằm ở các dòng `PUSH` phía trên chưa được `POP`. Nhờ vậy mỗi tên thư mục chỉ ghi một lần trong một chunk, giống mỗi node của trie chỉ giữ một mảnh khóa.

Ghi xong, `Save()` lưu SHA-256 của chính file đó vào bảng `integrity` của database scan ([dòng 81-86](code/mdd/database/file_db.h#L81-L86)). Trước khi so sánh, MDD tính lại SHA-256 của từng chunk và bỏ chunk nào không khớp ([`IntegrityCheck.cpp`, dòng 124-138](code/mdd/IntegrityCheck.cpp#L124-L138)).

Mỗi chunk là một cây riêng, bắt đầu từ gốc. Mọi thư mục trên đường từ gốc tới chỗ cắt vì vậy được ghi lại ở đầu chunk sau. Khi kết quả về gần đúng thứ tự duyệt thư mục, phần lặp này rất nhỏ. Chương trình ở mục 6.9 cắt `/usr` thành hai chunk, và hai chunk chỉ có thêm 9 dòng `PUSH` so với một cây duy nhất (22 744 so với 22 735).

### 6.4. Một cây cho hai lần scan

Hết scan, nếu có baseline, `DoneScan()` mount report baseline và chạy so sánh ([`session.cpp`, dòng 618-635](code/mdd/session.cpp#L618-L635)). Đầu vào gồm N chunk `clean_file` của baseline nằm trong report đó, và M chunk của lần scan vừa xong.

MDD không so chunk 1 của baseline với chunk 1 của lần scan này. Cả N + M chunk được đọc vào một cây `TrieNode_2` duy nhất. Hai dòng `FILE` cùng đường dẫn rơi vào cùng một node, dù chúng nằm ở chunk nào:

<p align="center">
  <img src="images/merge_by_path.svg" alt="Chunk của baseline và của scan B cùng chèn vào một cây, hosts nhận hai hash khác nhau, passwd nhận hai hash giống nhau và bị xóa">
</p>

Node file giữ hai hash: `_oldHash` từ baseline và `_newHash` từ lần scan này. Việc so sánh nằm ngay trong `addChild()`, hàm chèn một con vào node ([`Trie.h`, dòng 94-152](code/mdd/Trie.h#L94-L152)). Khi tạo node file mới, nó đặt hash của bên vừa tới và gán state tạm: DELETED nếu bên đó là baseline, ADDED nếu là lần scan này. Sau mỗi lần chèn file, nó so hai hash ([dòng 139-150](code/mdd/Trie.h#L139-L150)):

```cpp
if (isFile) {
    if (_subNodes[nodeName]->_oldHash.compare(_subNodes[nodeName]->_newHash) != 0) {
        if (!_subNodes[nodeName]->_oldHash.empty() && !_subNodes[nodeName]->_newHash.empty()) {
            _subNodes[nodeName]->_integrity = INTEGRITYSTATE.at("MODIFIED");
        }
    } else {
        _subNodes.erase(nodeName);
    }
}
```

Một node file có thể ở một trong bốn trạng thái:

<div align="center">

| `_oldHash` | `_newHash` | State | Ý nghĩa |
|:---|:---|:---|:---|
| `1a1a1a` | rỗng | DELETED, tạm | mới thấy ở baseline |
| rỗng | `2b2b2b` | ADDED, tạm | mới thấy ở lần scan này |
| `1a1a1a` | `2b2b2b` | MODIFIED | hai bên khác nhau |
| `3c3c3c` | `3c3c3c` | node bị xóa | file không đổi |

</div>

State tạm thành kết quả cuối nếu bên kia không bao giờ tới. Điều kiện "cả hai hash đều có" ngăn file chỉ có ở một bên bị gán MODIFIED, vì `1a1a1a` khác chuỗi rỗng.

Quy tắc đối xứng, nên bên nào tới trước cũng cho cùng kết quả:

<div align="center">

| Bên tới trước | Lần chèn thứ nhất | Lần chèn thứ hai |
|:---|:---|:---|
| Lần scan này | tạo node, `_newHash = 3c3c3c`, ADDED | `_oldHash = 3c3c3c`, giống nhau, xóa node |
| Baseline | tạo node, `_oldHash = 3c3c3c`, DELETED | `_newHash = 3c3c3c`, giống nhau, xóa node |

</div>

MDD xóa file giống nhau thay vì đánh dấu là không đổi. Nhờ vậy cây chỉ giữ file đang chờ bên kia và file thay đổi, không giữ cả ổ đĩa (mục 6.9). State `SAME` có trong bảng `INTEGRITYSTATE` nhưng không node nào được gán nó ([`Trie.h`, dòng 16-21](code/mdd/Trie.h#L16-L21)).

Khi mọi chunk đã chèn xong, mọi file còn trên cây đều là kết quả cần báo. Không có pha diff riêng, vì phân loại đã xong lúc chèn. `erase` chỉ áp cho node file. Node thư mục không bao giờ bị xóa, vì lý do ở mục 6.6.

`Start()` xếp chunk xen kẽ: một chunk baseline, một chunk lần scan này, rồi đổ nốt phần dư ([`IntegrityCheck.cpp`, dòng 148-166](code/mdd/IntegrityCheck.cpp#L148-L166)). Chunk được lấy ra từ cuối danh sách. Thứ tự này cho hai bản của cùng một file gặp nhau sớm, nên node của nó bị xóa sớm (mục 6.9).

### 6.5. Session stack

Mỗi chunk do một worker thread đọc từ đầu tới cuối. Số worker chạy cùng lúc không quá số CPU mà `std::thread::hardware_concurrency()` báo ([`IntegrityCheck.cpp`, dòng 13](code/mdd/IntegrityCheck.cpp#L13) và [dòng 53-121](code/mdd/IntegrityCheck.cpp#L53-L121)). Một dòng `FILE hosts 2b2b2b` không cho biết `hosts` nằm trong thư mục nào. Thông tin đó nằm ở các dòng `PUSH` đã đọc trước. Mỗi worker vì vậy giữ một stack các node, gọi là session ([`Trie.h`, dòng 245-294](code/mdd/Trie.h#L245-L294)). Đỉnh stack là thư mục hiện tại. Bảng dưới đi qua một chunk chỉ có file `1234-ABCD/etc/hosts`:

<div align="center">

| Dòng đọc được | Stack sau dòng đó, từ đáy lên đỉnh | Việc làm |
|:---|:---|:---|
| `PUSH ` | gốc | dòng đầu, bỏ qua. Gốc đã nằm sẵn ở đáy stack |
| `PUSH 1234-ABCD` | gốc, `1234-ABCD` | `addChild()` thư mục vào đỉnh, rồi đẩy node con lên stack |
| `PUSH etc` | gốc, `1234-ABCD`, `etc` | như trên |
| `FILE hosts 2b2b2b` | gốc, `1234-ABCD`, `etc` | `addChild()` file vào đỉnh, tức `etc` |
| `POP` | gốc, `1234-ABCD` | bỏ đỉnh |
| `POP` | gốc | bỏ đỉnh |
| `POP` | gốc | dòng cuối, bỏ qua |

</div>

Ba lý do phải dùng stack, và mỗi worker một stack:

- **Node không có con trỏ tới cha.** `TrieNode_2` chỉ có bảng con ([`Trie.h`, dòng 62-72](code/mdd/Trie.h#L62-L72)). Muốn quay lên cha khi gặp `POP` thì phải nhớ đường đã đi xuống, và stack chính là đường đó.
- **Nhiều worker cùng chèn vào một cây.** Mỗi worker đang ở một thư mục khác nhau. Một stack chung thì `PUSH etc` của worker này làm sai vị trí của worker kia. `FileComparison` giữ một map từ id của session tới stack của nó ([`Trie.h`, dòng 203](code/mdd/Trie.h#L203)).
- **Bỏ dòng đầu và dòng cuối giữ stack cân bằng.** Mỗi chunk mở bằng `PUSH ` của gốc và đóng bằng `POP` của gốc, còn gốc đã được đặt sẵn ở đáy stack ([dòng 249](code/mdd/Trie.h#L249)). Worker bỏ hai dòng đó ([`IntegrityCheck.cpp`, dòng 74-88](code/mdd/IntegrityCheck.cpp#L74-L88)). Không bỏ thì `PUSH ` tạo một node tên rỗng dưới gốc, và mọi đường dẫn tụt xuống một cấp.

Session stack là DFS ở mục 3.2 chạy theo chiều ngược lại. DFS biến cây thành chuỗi dòng, còn stack dựng lại cây từ chuỗi dòng đó.

### 6.6. Khóa theo node

Mỗi `TrieNode_2` có một `std::mutex`. Worker luôn gọi `addChild()` trên đỉnh stack, tức trên thư mục chứa file. Vì vậy mutex bị khóa là mutex của thư mục đó ([`Trie.h`, dòng 99](code/mdd/Trie.h#L99)). Hai worker chỉ chờ nhau khi cùng ghi vào một thư mục:

<div align="center">

| Worker | Chunk | Thư mục hiện tại | Mutex |
|:---|:---|:---|:---|
| 1 | baseline, `clean_file_1` | `1234-ABCD/etc` | giữ mutex của `etc` |
| 2 | lần scan này, `clean_file_1` | `1234-ABCD/etc` | chờ mutex của `etc` |
| 3 | lần scan này, `clean_file_2` | `1234-ABCD/var/log` | giữ mutex của `log`, chạy song song |
| 4 | baseline, `clean_file_2` | `1234-ABCD/tmp` | giữ mutex của `tmp`, chạy song song |

</div>

Mutex của một thư mục bảo vệ cả bảng con của nó lẫn ba trường của các node con:

<div align="center">

| Dữ liệu | Mutex bảo vệ |
|:---|:---|
| `X->_subNodes` | mutex của X |
| `X->_oldHash`, `X->_newHash`, `X->_integrity` | mutex của cha của X |

</div>

Quy ước này đúng vì `addChild()` là nơi duy nhất ghi ba trường đó, và luôn chạy trên cha. Mutex được giữ tới cuối hàm, bao cả đoạn so hash. Nếu unlock trước đoạn so hash, worker kia có thể đã xóa node. Khi đó `_subNodes[nodeName]` tạo một entry rỗng mới, và lần đọc `_oldHash` ngay sau dereference con trỏ null.

Node thư mục không bao giờ bị xóa, và thiết kế cần đúng điều đó:

- **Stack của worker khác có thể đang giữ node thư mục.** Xóa thư mục khỏi cha trong lúc worker khác còn giữ nó trên stack thì `shared_ptr` vẫn giữ node sống. Worker đó tiếp tục chèn vào một nhánh đã rời khỏi cây, và các file đó mất khỏi kết quả mà không có lỗi nào.
- **`Push()` gồm hai lời gọi, mỗi lời gọi khóa riêng** ([`Trie.h`, dòng 277-285](code/mdd/Trie.h#L277-L285)). `addChild(key, false)` tạo thư mục, rồi `Query(key)` lấy node đó để đẩy lên stack. Giữa hai lời gọi không có mutex nào. Nếu thư mục có thể bị xóa ở giữa, `Query()` trả `nullptr` và lần chèn sau dereference con trỏ null.

`Traverse()` và `HaveChildren()` đọc `_subNodes` mà không khóa. Chúng chỉ an toàn vì chạy sau khi mọi worker đã xong. `ProcessTemplate::Start()` join cả thread lấy chunk lẫn thread phát chunk cho worker ([`Process.h`, dòng 30-61](code/mdd/Process.h#L30-L61)). Thread phát chunk chỉ dừng khi không còn worker nào chạy ([`IntegrityCheck.cpp`, dòng 29-37](code/mdd/IntegrityCheck.cpp#L29-L37)). An toàn ở đây đến từ thứ tự gọi hàm, không đến từ kiểu dữ liệu.

### 6.7. Ví dụ qua hai lần scan

Ví dụ này theo volume `1234-ABCD` qua hai lần scan. Baseline có hai chunk, lần scan này cũng có hai chunk. Ranh giới chunk cố ý cắt ngang thư mục `etc`:

<div align="center">

| Chunk | File và hash |
|:---|:---|
| Baseline, `clean_file_1` | `etc/hosts 1a1a1a`, `etc/passwd 3c3c3c` |
| Baseline, `clean_file_2` | `etc/shadow 4d4d4d`, `var/log/sys 6f6f6f` |
| Lần scan này, `clean_file_1` | `etc/hosts 2b2b2b`, `tmp/evil.sh 5e5e5e` |
| Lần scan này, `clean_file_2` | `etc/passwd 3c3c3c`, `var/log/sys 6f6f6f` |

</div>

So với baseline, `hosts` bị sửa, `shadow` bị xóa, `evil.sh` mới xuất hiện, còn `passwd` và `sys` không đổi. Giả sử worker chèn lần lượt từng chunk theo thứ tự trong bảng dưới:

<div align="center">

| Bước | Chunk | Dòng `FILE` | Kết quả trên cây |
|:---:|:---|:---|:---|
| 1 | lần scan này, `clean_file_1` | `hosts 2b2b2b` | tạo node, `_newHash = 2b2b2b`, ADDED tạm |
| 1 | lần scan này, `clean_file_1` | `evil.sh 5e5e5e` | tạo node, ADDED tạm |
| 2 | baseline, `clean_file_1` | `hosts 1a1a1a` | node đã có, `_oldHash = 1a1a1a`, khác nhau, MODIFIED |
| 2 | baseline, `clean_file_1` | `passwd 3c3c3c` | tạo node, `_oldHash = 3c3c3c`, DELETED tạm |
| 3 | lần scan này, `clean_file_2` | `passwd 3c3c3c` | node đã có, giống nhau, xóa node |
| 3 | lần scan này, `clean_file_2` | `sys 6f6f6f` | tạo node, ADDED tạm |
| 4 | baseline, `clean_file_2` | `shadow 4d4d4d` | tạo node, DELETED tạm |
| 4 | baseline, `clean_file_2` | `sys 6f6f6f` | node đã có, giống nhau, xóa node |

</div>

Hình dưới là cây sau bước 4, kèm số file thay đổi được cộng theo thư mục ở mục 6.8:

<p align="center">
  <img src="images/final_tree.svg" alt="Cây so sánh sau hai lần scan: hosts MODIFIED, shadow DELETED, evil.sh ADDED, passwd và sys đã bị xóa, var và log còn lại không có file">
</p>

Ví dụ cho thấy hai điều:

- **`passwd` được ghép giữa hai chunk khác số.** `_oldHash` đến từ `clean_file_1` của baseline, `_newHash` đến từ `clean_file_2` của lần scan này. Cách so chunk 1 với chunk 1 sẽ báo sai file này.
- **`var` và `log` thành thư mục rỗng.** `sys` giống nhau nên bị xóa, còn hai node thư mục ở lại. Chúng vẫn được ghi vào `compared_report` thành một cặp `PUSH var`, `PUSH log` và hai dòng `POP`, không có file nào ở giữa.

### 6.8. Thu kết quả bằng Traverse

Sau khi mọi worker xong, `Start()` ghi cây ra `compared_report` ([`IntegrityCheck.cpp`, dòng 168-170](code/mdd/IntegrityCheck.cpp#L168-L170)). Định dạng vẫn dùng `PUSH` và `POP`, nhưng dòng file mang cả hai hash và state dưới dạng JSON ([`Trie.h`, dòng 339-356](code/mdd/Trie.h#L339-L356)). Ví dụ, `hosts` được ghi thành `FILE {"name": "hosts", "new_hash": "2b2b2b", "old_hash": "1a1a1a", "state": "MODIFIED"}`.

Sau đó `Traverse()` duyệt cây theo chiều sâu ([`Trie.cpp`, dòng 162-191](code/mdd/Trie.cpp#L162-L191)). Gặp node file, nó ghép đường dẫn, ghi kết quả qua callback, và tăng bộ đếm của node theo state ([dòng 167-181](code/mdd/Trie.cpp#L167-L181)). Trong `DoneScan()`, callback ghi từng file ra `<tên report>.data_integrity.json` ([`session.cpp`, dòng 631-632](code/mdd/session.cpp#L631-L632)). Gặp node thư mục, nó làm như sau ([dòng 183-190](code/mdd/Trie.cpp#L183-L190)):

```cpp
for(const auto& children : curr->_subNodes){
    if(children.second){
        file_path.push_back("/" + children.first);
        Traverse(retVal, file_path, children.second, writeCallback);
        file_path.pop_back();
        curr->_summary += children.second->_summary;
    }
}
```

Đoạn này dùng hai kỹ thuật của mục 3. `file_path` là khóa đang dựng ở mục 3.2: thêm segment khi xuống, bỏ segment khi lên. Dòng cuối cộng số đếm của con vào cha sau khi con đã duyệt xong, tức theo hậu thứ tự (post-order). Một lần duyệt cho ra số ADDED, DELETED và MODIFIED của mọi thư mục, như các số trong hình ở mục 6.7.

`GetDirectoryList()` dùng số đếm này. Hàm trả về các con trực tiếp của một thư mục, mỗi lần một cấp, và bỏ con nào có tổng bằng 0 ([`Trie.cpp`, dòng 193-223](code/mdd/Trie.cpp#L193-L223)). Thư mục rỗng như `var` và `log` vì vậy không bao giờ được trả về.

### 6.9. Bộ nhớ của hai pha

Chương trình dưới đây mô phỏng cả hai pha trên đường dẫn thật. Node của nó có đúng các trường của `FileData` và `TrieNode_2`. Các hàm theo đúng quy tắc của `AddFile()`, `Save()`, `addChild()` và session stack. Ổ đĩa giả lập là cây `/usr` đặt dưới volume `1234-ABCD`, và tham số dòng lệnh nhân cây đó lên nhiều bản. Lần scan sau sửa, xóa và thêm mỗi loại một file trên một nghìn file. Chương trình chèn từng chunk một, theo hai thứ tự: mọi chunk baseline trước, và thứ tự xen kẽ của MDD (mục 6.4):

<details>
<summary>Code</summary>

```cpp
// Model of the MDD integrity check on real paths. The scan side keeps a FileData tree and writes it
// as PUSH/POP/FILE chunks of 10 MiB. The compare side replays the chunks of two scans into one trie
// that keeps two hashes per file and erases a file whose hashes match.
// Build and run (the argument is how many copies of the path list make up the disk):
//   g++ -std=c++17 -O2 -Wall -Wextra scan_diff.cpp -o /tmp/scan_diff
//   find /usr -xdev -type f | LC_ALL=C sort | /tmp/scan_diff 4
#include <malloc.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <stack>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

static double heap_mib() {
    struct mallinfo2 m = mallinfo2();
    return (m.uordblks + m.hblkhd) / 1048576.0;
}

static std::string md5_like(const std::string& s, int version) {
    char buf[40];
    std::hash<std::string> h;
    std::snprintf(buf, sizeof buf, "%016zx%016zx", h(s + char('a' + version)), h(s + char('A' + version)));
    return buf;
}

// Scan side: the members of FileData and the rules of FileDbWriter in file_db.h.
struct file_data {
    std::map<std::string, std::shared_ptr<file_data>> sub;
    std::weak_ptr<file_data> parent;
    std::string data;
    bool is_dir = false;
};

static std::vector<std::string> segments(const std::string& path) {
    std::vector<std::string> out;
    for (size_t i = 0, j; i < path.size(); i = j + 1) {
        j = path.find('/', i);
        if (j == std::string::npos) j = path.size();
        if (j > i) out.push_back(path.substr(i, j - i));
    }
    return out;
}

struct line_count {
    size_t push = 0, pop = 0, file = 0;
};

static void save(std::ostream& out, const std::string& name, const file_data& f, line_count& n) {
    if (!f.is_dir) {
        out << "FILE " << name << ' ' << f.data << '\n';
        ++n.file;
        return;
    }
    out << "PUSH " << name << '\n';
    ++n.push;
    for (const auto& [k, v] : f.sub) save(out, k, *v, n);
    out << "POP\n";
    ++n.pop;
}

struct scan_side {
    std::vector<std::string> chunks;
    line_count lines;
    double peak = 0;
    size_t first = 0;
};

static scan_side scan(const std::vector<std::pair<std::string, std::string>>& files, uint64_t limit,
                      const fs::path& dir) {
    scan_side r;
    double h0 = heap_mib();
    auto root = std::make_shared<file_data>();
    uint64_t size = 0;
    size_t added = 0;
    auto flush = [&] {
        if (r.chunks.empty()) r.first = added;
        r.peak = std::max(r.peak, heap_mib() - h0);
        r.chunks.push_back(dir / ("clean_file_" + std::to_string(r.chunks.size() + 1)));
        std::ofstream out(r.chunks.back());
        save(out, "", *root, r.lines);
        root = std::make_shared<file_data>();
        size = 0;
    };
    for (const auto& [file, md5] : files) {
        size += file.size() + md5.size();
        auto p = root;
        for (const auto& s : segments(file)) {
            if (p->sub.find(s) == p->sub.end()) {
                p->sub[s] = std::make_shared<file_data>();
                p->is_dir = true;
            }
            p = p->sub[s];
        }
        p->data = md5;
        ++added;
        if (size > limit) flush();
    }
    flush();
    return r;
}

// Compare side: the members of TrieNode_2 and the rules of addChild, Push, Pop and InsertFile in Trie.h.
struct cmp_node {
    std::unordered_map<std::string, std::shared_ptr<cmp_node>> sub;
    std::mutex lock;
    std::string old_hash, new_hash, state;
    bool is_file = false;
    struct { int deleted = 0, added = 0, modified = 0; } sum;
};

static long live_files, peak_files;

static void add_child(cmp_node& n, const std::string& name, bool is_file, const std::string& hash, bool base) {
    std::lock_guard<std::mutex> guard(n.lock);
    auto it = n.sub.find(name);
    if (it == n.sub.end()) {
        auto c = std::make_shared<cmp_node>();
        c->is_file = is_file;
        if (is_file) {
            (base ? c->old_hash : c->new_hash) = hash;
            c->state = base ? "DELETED" : "ADDED";
            peak_files = std::max(peak_files, ++live_files);
        }
        it = n.sub.emplace(name, std::move(c)).first;
    } else if (is_file) {
        (base ? it->second->old_hash : it->second->new_hash) = hash;
    }
    if (is_file) {
        cmp_node& c = *it->second;
        if (c.old_hash != c.new_hash) {
            if (!c.old_hash.empty() && !c.new_hash.empty()) c.state = "MODIFIED";
        } else {
            n.sub.erase(it);
            --live_files;
        }
    }
}

static std::shared_ptr<cmp_node> query(cmp_node& n, const std::string& name) {
    std::lock_guard<std::mutex> guard(n.lock);
    auto it = n.sub.find(name);
    return it == n.sub.end() ? nullptr : it->second;
}

static void replay(const std::shared_ptr<cmp_node>& root, const std::string& chunk, bool base) {
    std::ifstream in(chunk);
    std::stack<std::shared_ptr<cmp_node>> session;
    session.push(root);
    std::string line, prev;
    std::getline(in, prev);
    bool have = false;
    while (std::getline(in, line)) {
        if (have) {
            if (prev[1] == 'U') {
                std::string name = prev.substr(5);
                add_child(*session.top(), name, false, "", base);
                session.push(query(*session.top(), name));
            } else if (prev[1] == 'O') {
                session.pop();
            } else {
                size_t sp = prev.rfind(' ');
                add_child(*session.top(), prev.substr(5, sp - 5), true, prev.substr(sp + 1), base);
            }
        }
        prev = std::move(line);
        have = true;
    }
}

struct tree_count {
    size_t dirs = 0, added = 0, deleted = 0, modified = 0;
};

static void count(const cmp_node& n, tree_count& t) {
    if (n.is_file) {
        t.added += n.state == "ADDED";
        t.deleted += n.state == "DELETED";
        t.modified += n.state == "MODIFIED";
        return;
    }
    ++t.dirs;
    for (const auto& kv : n.sub) count(*kv.second, t);
}

static void save_report(std::ostream& out, const std::string& name, const cmp_node& n, line_count& c) {
    if (n.is_file) {
        out << "FILE {\"name\": \"" << name << "\", \"new_hash\": \"" << n.new_hash << "\", \"old_hash\": \""
            << n.old_hash << "\", \"state\": \"" << n.state << "\"}\n";
        ++c.file;
        return;
    }
    out << "PUSH " << name << '\n';
    ++c.push;
    for (const auto& kv : n.sub) save_report(out, kv.first, *kv.second, c);
    out << "POP\n";
    ++c.pop;
}

static bool prune(cmp_node& n) {
    for (auto it = n.sub.begin(); it != n.sub.end();) {
        if (!it->second->is_file && prune(*it->second)) it = n.sub.erase(it);
        else ++it;
    }
    return n.sub.empty();
}

static void compare(const char* name, const std::vector<std::pair<std::string, bool>>& order, const fs::path& dir,
                    bool last) {
    live_files = peak_files = 0;
    double h0 = heap_mib(), peak = 0;
    auto root = std::make_shared<cmp_node>();
    for (const auto& [chunk, base] : order) {
        replay(root, chunk, base);
        peak = std::max(peak, heap_mib() - h0);
    }
    std::printf("compare, %-20s peak %7ld file nodes alive, peak heap %6.1f MiB at chunk ends\n", name, peak_files,
                peak);
    if (!last) return;
    tree_count t;
    count(*root, t);
    std::printf("final tree: %zu file nodes (%zu ADDED, %zu DELETED, %zu MODIFIED), %zu directory nodes, %.1f MiB\n",
                t.added + t.deleted + t.modified, t.added, t.deleted, t.modified, t.dirs, heap_mib() - h0);
    line_count c;
    {
        std::ofstream out(dir / "compared_report");
        save_report(out, "", *root, c);
    }
    std::printf("compared_report: %zu FILE, %zu PUSH, %zu POP lines, %.2f MiB\n", c.file, c.push, c.pop,
                fs::file_size(dir / "compared_report") / 1048576.0);
    prune(*root);
    t = {};
    count(*root, t);
    c = {};
    {
        std::ofstream out(dir / "compared_report");
        save_report(out, "", *root, c);
    }
    std::printf("after pruning empty directories: %zu directory nodes, %zu PUSH lines, %.3f MiB\n", t.dirs, c.push,
                fs::file_size(dir / "compared_report") / 1048576.0);
}

int main(int argc, char** argv) {
    int copies = argc > 1 ? std::atoi(argv[1]) : 1;
    std::vector<std::string> paths;
    for (std::string line; std::getline(std::cin, line);) paths.push_back(line);

    std::vector<std::pair<std::string, std::string>> base, current;
    size_t modified = 0, deleted = 0, added = 0;
    for (int c = 0; c < copies; ++c) {
        for (size_t i = 0; i < paths.size(); ++i) {
            std::string key = "1234-ABCD/c" + std::to_string(c) + paths[i];
            base.emplace_back(key, md5_like(key, 0));
            if (i % 1000 == 2) {
                ++deleted;
                continue;
            }
            current.emplace_back(key, md5_like(key, i % 1000 == 1));
            modified += i % 1000 == 1;
            if (i % 1000 == 3) {
                current.emplace_back(key + ".new", md5_like(key + ".new", 0));
                ++added;
            }
        }
    }
    std::printf("base %zu files, current %zu files: %zu modified, %zu deleted, %zu added\n", base.size(),
                current.size(), modified, deleted, added);
    std::printf("sizeof: std::mutex %zu, FileData-like node %zu, TrieNode_2-like node %zu\n", sizeof(std::mutex),
                sizeof(file_data), sizeof(cmp_node));

    char tmpl[] = "/tmp/scan_diff_XXXXXX";
    fs::path dir = mkdtemp(tmpl);
    fs::create_directory(dir / "one");
    fs::create_directory(dir / "base");
    fs::create_directory(dir / "current");

    scan_side one = scan(base, UINT64_MAX, dir / "one");
    std::printf("scan, one FileData tree:      peak heap %6.1f MiB, %zu PUSH lines\n", one.peak, one.lines.push);
    scan_side b = scan(base, 10485760, dir / "base");
    scan_side c = scan(current, 10485760, dir / "current");
    std::printf("scan, new tree every 10 MiB:  peak heap %6.1f MiB, base %zu chunks, current %zu chunks\n",
                std::max(b.peak, c.peak), b.chunks.size(), c.chunks.size());
    std::printf("  base chunks hold %zu FILE, %zu PUSH, %zu POP lines\n", b.lines.file, b.lines.push, b.lines.pop);
    std::printf("  first base chunk: %zu files, %.2f MiB on disk\n", b.first, fs::file_size(b.chunks[0]) / 1048576.0);

    std::vector<std::string> bf = b.chunks, cf = c.chunks;
    std::vector<std::pair<std::string, bool>> files;
    for (bool tmp = false; !bf.empty() && !cf.empty();) {
        tmp = !tmp;
        if (tmp) {
            files.emplace_back(bf.back(), true);
            bf.pop_back();
        } else {
            files.emplace_back(cf.back(), false);
            cf.pop_back();
        }
    }
    for (const auto& f : bf) files.emplace_back(f, true);
    for (const auto& f : cf) files.emplace_back(f, false);
    std::vector<std::pair<std::string, bool>> mdd_order(files.rbegin(), files.rend());
    std::vector<std::pair<std::string, bool>> base_first;
    for (const auto& f : b.chunks) base_first.emplace_back(f, true);
    for (const auto& f : c.chunks) base_first.emplace_back(f, false);

    compare("base chunks first:", base_first, dir, false);
    compare("MDD chunk order:", mdd_order, dir, true);
    fs::remove_all(dir);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra scan_diff.cpp -o /tmp/scan_diff
find /usr -xdev -type f | LC_ALL=C sort | /tmp/scan_diff 1
# -> base 193882 files, current 193882 files: 194 modified, 194 deleted, 194 added
# -> sizeof: std::mutex 40, FileData-like node 104, TrieNode_2-like node 208
# -> scan, one FileData tree:      peak heap   58.1 MiB, 22735 PUSH lines
# -> scan, new tree every 10 MiB:  peak heap   31.0 MiB, base 2 chunks, current 2 chunks
# ->   base chunks hold 193882 FILE, 22744 PUSH, 22744 POP lines
# ->   first base chunk: 101765 files, 5.65 MiB on disk
# -> compare, base chunks first:   peak  193882 file nodes alive, peak heap   81.9 MiB at chunk ends
# -> compare, MDD chunk order:     peak  101762 file nodes alive, peak heap   44.5 MiB at chunk ends
# -> final tree: 582 file nodes (194 ADDED, 194 DELETED, 194 MODIFIED), 22735 directory nodes, 11.2 MiB
# -> compared_report: 582 FILE, 22735 PUSH, 22735 POP lines, 0.45 MiB
# -> after pruning empty directories: 505 directory nodes, 505 PUSH lines, 0.080 MiB
find /usr -xdev -type f | LC_ALL=C sort | /tmp/scan_diff 4
# -> base 775528 files, current 775528 files: 776 modified, 776 deleted, 776 added
# -> sizeof: std::mutex 40, FileData-like node 104, TrieNode_2-like node 208
# -> scan, one FileData tree:      peak heap  232.3 MiB, 90934 PUSH lines
# -> scan, new tree every 10 MiB:  peak heap   31.5 MiB, base 8 chunks, current 8 chunks
# ->   base chunks hold 775528 FILE, 90999 PUSH, 90999 POP lines
# ->   first base chunk: 101765 files, 5.65 MiB on disk
# -> compare, base chunks first:   peak  775528 file nodes alive, peak heap  327.4 MiB at chunk ends
# -> compare, MDD chunk order:     peak  104895 file nodes alive, peak heap   78.9 MiB at chunk ends
# -> final tree: 2328 file nodes (776 ADDED, 776 DELETED, 776 MODIFIED), 90934 directory nodes, 44.7 MiB
# -> compared_report: 2328 FILE, 90934 PUSH, 90934 POP lines, 1.81 MiB
# -> after pruning empty directories: 2014 directory nodes, 2014 PUSH lines, 0.319 MiB
```

</details>

<div align="center">

| Đại lượng | `/usr`, 193 882 file | 4 bản `/usr`, 775 528 file |
|:---|---:|---:|
| Số chunk mỗi lần scan | 2 | 8 |
| Pha scan, một cây không cắt (MiB) | 58.1 | 232.3 |
| Pha scan, cắt mỗi 10 MiB (MiB) | 31.0 | 31.5 |
| So sánh, baseline trước: node file sống nhiều nhất | 193 882 | 775 528 |
| So sánh, baseline trước: heap cao nhất (MiB) | 81.9 | 327.4 |
| So sánh, thứ tự của MDD: node file sống nhiều nhất | 101 762 | 104 895 |
| So sánh, thứ tự của MDD: heap cao nhất (MiB) | 44.5 | 78.9 |
| Cây cuối: node file | 582 | 2 328 |
| Cây cuối: node thư mục | 22 735 | 90 934 |
| Cây cuối: heap (MiB) | 11.2 | 44.7 |
| `compared_report` (MiB) | 0.45 | 1.81 |

</div>

Heap của pha so sánh được đo ở cuối mỗi chunk. Ba điều rút ra từ bảng:

- **Cắt chunk giữ pha scan quanh 31 MiB, dù ổ lớn tới đâu.** Không cắt thì cây lớn theo số file: 58.1 MiB cho `/usr`, 232.3 MiB cho bốn bản.
- **Bộ nhớ của pha so sánh phụ thuộc thứ tự chunk.** Chèn mọi chunk baseline trước thì mọi file của baseline cùng sống trên cây. Thứ tự xen kẽ chỉ giữ khoảng một chunk file, vì phần lớn file gặp bản kia ở ngay chunk kế tiếp. MDD chạy nhiều worker song song, nên con số thật còn phụ thuộc số core và tốc độ từng worker. Giới hạn này cũng chỉ đúng khi phần thay đổi nhỏ. Lần scan đổi nửa ổ đĩa thì nửa ổ đĩa nằm lại trên cây.
- **Cây cuối gần như chỉ là thư mục.** 582 file thay đổi nhưng còn 22 735 thư mục, vì node thư mục không bao giờ bị xóa (mục 6.6). Mỗi node tốn khoảng 0.5 KiB. Riêng struct mô phỏng `TrieNode_2` đã có `sizeof` 208 byte, trong đó `std::mutex` chiếm 40 byte. Dọn thư mục rỗng sau khi mọi worker đã xong thì còn 505 thư mục, và `compared_report` giảm từ 0.45 MiB xuống 0.080 MiB.

Muốn giới hạn cứng cho pha so sánh thì phải chia việc theo tiền tố đường dẫn: so xong mọi file dưới một thư mục của cả hai lần scan, thu kết quả, giải phóng, rồi mới sang thư mục khác. Mỗi cây con của trie độc lập với phần còn lại, nên chia như vậy không đổi kết quả. Định dạng chunk hiện tại không cho làm vậy, vì hai chunk khác nhau có thể cùng chứa một thư mục.

### 6.10. Mở lại report

`compared_report` được đóng gói vào file report cùng database và các chunk của lần scan ([`session.cpp`, dòng 646-650](code/mdd/session.cpp#L646-L650)). Các chunk đó sẽ là baseline cho một lần scan sau. Khi người dùng mở report, `SelectReport()` dựng lại một cây `TrieNode_2` từ `compared_report` ([`ReportInstance.cpp`, dòng 157-161](code/mdd/database/ReportInstance.cpp#L157-L161)). Lần này state đã có sẵn trong từng dòng JSON ([dòng 36-102](code/mdd/database/ReportInstance.cpp#L36-L102)). `addChildAfterCompare()` chỉ tạo node rồi chép hash và state, không so gì và không khóa gì, vì chỉ một thread chạy nó ([`Trie.h`, dòng 154-166](code/mdd/Trie.h#L154-L166)). Thư mục rỗng trong `compared_report` cũng được dựng lại, nên cây hiển thị có lại toàn bộ bộ xương thư mục của cây so sánh.

## 7. Trie trong Chromium

Chromium dùng trie ở nhiều chỗ. Bảng dưới liệt kê những chỗ đọc được ở tag `155.0.8059.39`. `URLMatcher` không có trong bảng, vì nó dùng Aho-Corasick ([aho-corasick.md](../aho-corasick/aho-corasick.md)):

<div align="center">

| Chỗ dùng | Bài toán | Dạng trie |
|:---|:---|:---|
| [HSTS preload](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/extras/preload_data/decoder.cc#187) | Bắt buộc HTTPS cho 94 778 domain, kể cả lần truy cập đầu | Radix trie trên hostname đảo ngược, mã Huffman, nằm trong binary |
| [Lookalike URL](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/url_formatter/spoof_checks/idn_spoof_checker.cc#36) | Phát hiện domain giả dạng một top domain | Cùng định dạng với HSTS preload |
| [Gợi ý omnibox trên máy](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/omnibox/browser/on_device_head_model.h#14) | Gợi ý truy vấn phổ biến theo tiền tố khi mạng kém | Radix tree trong file, mỗi node ghi điểm cao nhất của cây con |
| [Public Suffix List](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/base/registry_controlled_domains/registry_controlled_domain.cc#184) | Tìm phần domain đăng ký được, như `example.co.uk` | DAFSA, tức trie gộp cả hậu tố chung, dựng trên chuỗi đảo ngược |
| [Spellcheck](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/hunspell/google/bdict.h#52) | Lưu từ điển Hunspell cho gọn | Trie với ba loại node: lá, lookup và list |

</div>

Mục 7.1 tới 7.4 đi sâu vào HSTS preload, mục 7.5 vào gợi ý omnibox. Code Chromium được link tới gitiles ở tag trên.

### 7.1. Danh sách HSTS preload

**Bài toán.** Một site bật HSTS (HTTP Strict Transport Security) bằng header `Strict-Transport-Security`. Trình duyệt chỉ thấy header đó sau lần truy cập đầu tiên. Lần đầu, request `http://` vẫn đi qua mạng ở dạng rõ, và kẻ đứng giữa có thể giữ người dùng ở HTTP (SSL stripping). RFC 6797 gọi đây là bootstrap MITM, và đề xuất một danh sách nạp sẵn trong trình duyệt. Chrome nhúng danh sách đó vào binary. Mỗi lần quyết định có nâng một request lên HTTPS hay không, `GetSSLUpgradeDecision()` tra hostname trong danh sách ([`transport_security_state.cc`, dòng 260](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/http/transport_security_state.cc#260)).

<div align="center">

| Ràng buộc | Hệ quả |
|:---|:---|
| 94 778 domain, 1.31 MiB tên ở tag này | Phải nén |
| Nằm trong binary của mọi bản Chrome, kể cả Android | Mỗi KiB được tải về mọi máy |
| Tra trên đường đi của request | Đọc thẳng trên mảng `const`, không dựng gì lúc chạy |
| Domain cha có includeSubdomains phủ cả domain con | `api.github.com` khớp entry `github.com`, `notgithub.com` thì không |

</div>

**Cách làm.** Một generator chạy lúc build, đọc [`transport_security_state_static.json`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/http/transport_security_state_static.json) và sinh ra một mảng byte `const` ([README](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/tools/transport_security_state_generator/README.md#61)). Mảng đó là một radix trie trên hostname đảo ngược, mỗi ký tự là một mã Huffman. Lúc chạy, `PreloadDecoder` đọc từng bit trên mảng mà không giải nén gì ([`decoder.cc`, dòng 187](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/extras/preload_data/decoder.cc#187)). Mục 7.2 tả cách dựng, mục 7.3 cách tra, mục 7.4 đo kích thước và tốc độ.

### 7.2. Trie trên hostname đảo ngược

Generator dựng trie qua bốn bước ([`trie_writer.cc`, dòng 101-177](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/tools/huffman_trie/trie/trie_writer.cc#101)):

1. **Đảo hostname** và thêm ký tự kết thúc `0x00` ([dòng 63](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/tools/huffman_trie/trie/trie_writer.cc#63)). `github.com` thành `moc.buhtig`. Khớp hậu tố trở thành khớp tiền tố, và mọi domain `.com` dùng chung đoạn đường `moc.`.
2. **Sắp xếp** các tên đã đảo ([dòng 113](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/tools/huffman_trie/trie/trie_writer.cc#113)).
3. **Ghi từng nhóm thành một node** ([dòng 120](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/tools/huffman_trie/trie/trie_writer.cc#120)). Tiền tố chung dài nhất của cả nhóm được ghi một lần ở đầu node, đúng như nén đường đi ở mục 4.2. Sau đó là bảng dispatch: mỗi ký tự kế tiếp trỏ tới một node con, theo thứ tự tăng. Ký tự kết thúc thì đi kèm entry của hostname.
4. **Ghi con trước cha** ([dòng 161](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/tools/huffman_trie/trie/trie_writer.cc#161)). Vị trí của node con luôn nằm trước, nên mỗi con trỏ là một độ lệch tính bằng bit, lùi về phía đầu mảng. Gốc là node ghi sau cùng.

Hình dưới là trie của năm entry thật trong danh sách:

<p align="center">
  <img src="images/hsts_trie.svg" alt="Trie HSTS của dev, github.com, gmail.com, mail.google.com và accounts.google.com, với đường tra api.github.com">
</p>

Entry của từng hostname cũng được nén. 94 528 trong 94 778 entry (99.7%) bật HTTPS kèm includeSubdomains. Loại này gọi là simple entry và chỉ tốn 1 bit ([`transport_security_state_entry.cc`, dòng 15-55](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/tools/transport_security_state_generator/transport_security_state_entry.cc#15)). Các entry còn lại, như `gmail.com` không có includeSubdomains, tốn 3 bit.

Bảng Huffman được tính trong hai lượt ([`preloaded_state_generator.cc`, dòng 146-169](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/tools/transport_security_state_generator/preloaded_state_generator.cc#146)). Lượt đầu dựng trie với bảng đếm từ các chữ trong hostname, và đếm những ký tự thật sự được ghi vào trie. Lượt sau dựng lại trie với bảng tính từ số đếm đó. Kết quả trông ngược với trực giác. Dấu `.` có trong mọi hostname nhưng nhận mã 9 bit, vì phần lớn dấu `.` đã nằm trong đoạn đường chung và ít khi phải ghi. Ký tự kết thúc và ký tự hết bảng xuất hiện ở mọi node, nên nhận mã ngắn nhất, 3 bit. Nếu dừng ở lượt đầu, trie lớn hơn 2.9% (mục 7.4).

Với bảng Huffman thật của danh sách, node `uhtig` trong hình tốn 38 bit. Viết riêng năm chữ `uhtig` bằng ASCII đã tốn 40 bit:

<div align="center">

| Trường | Giá trị | Số bit |
|:---|:---|---:|
| Độ dài tiền tố | 5, viết thành `11110` | 5 |
| Tiền tố | `u` `h` `t` `i` `g`, mã 5, 6, 5, 4 và 6 bit | 26 |
| Ký tự kết thúc | mở entry | 3 |
| Entry | simple entry, bit `1` | 1 |
| Ký tự hết bảng | đóng node | 3 |
| Tổng | | 38 |

</div>

Ký tự `b` dẫn vào node này và con trỏ tới nó nằm trong node cha, node `oc.`.

### 7.3. Tra theo ranh giới nhãn

`Decode()` đi từ cuối hostname về đầu, tức đúng thứ tự của tên đã đảo ([`decoder.cc`, dòng 187-308](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/extras/preload_data/decoder.cc#187)). Ở mỗi node, nó khớp phần tiền tố nén, rồi đọc bảng dispatch. Bảng đã sắp, nên gặp một ký tự lớn hơn ký tự cần tìm là dừng ([dòng 252](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/extras/preload_data/decoder.cc#252)). Mỗi khi gặp ký tự kết thúc, `ReadEntry()` xét ký tự kế tiếp trong hostname ([`transport_security_state.cc`, dòng 148-163](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/http/transport_security_state.cc#148)):

```cpp
tmp.hostname_offset = current_search_offset;

if (current_search_offset == 0 ||
    search[current_search_offset - 1] == '.') {
  *out_found = tmp.sts_include_subdomains;

  result_ = tmp;

  if (current_search_offset > 0) {
    result_.force_https &= tmp.sts_include_subdomains;
  } else {
    *out_found = true;
    return true;
  }
}
return true;
```

Có ba trường hợp:

- **Đã hết hostname.** Khớp chính xác, kết quả là entry này.
- **Ký tự kế tiếp là `.`.** Entry là một domain cha, và chỉ phủ hostname nếu có includeSubdomains. Decoder nhớ entry này rồi đi tiếp. Gặp entry sâu hơn thì entry sâu hơn thay vào.
- **Ký tự khác.** Bỏ qua. Trie đi theo ký tự chứ không theo nhãn, nên sau khi đảo, `github.com` là tiền tố của `notgithub.com`. Bước này chặn khớp nhầm đó.

Kết quả là entry dài nhất khớp tại một ranh giới nhãn. Đây chính là longest-prefix match của bảng định tuyến, chạy trên chuỗi đảo. Chương trình ở mục 7.4 tra thử vài hostname trên trie thật:

<div align="center">

| Hostname | Entry khớp | Nâng lên HTTPS |
|:---|:---|:---:|
| `github.com` | `github.com` | có |
| `api.github.com` | `github.com`, có includeSubdomains | có |
| `notgithub.com` | không có, vì sau `github.com` là `t` | không |
| `web.dev` | `dev`, cả TLD được nạp sẵn | có |
| `google.com` | không có trong danh sách | không |
| `www.paypal.com` | `www.paypal.com`, entry riêng | có |
| `shop.paypal.com` | `paypal.com`, không có includeSubdomains | không |

</div>

Danh sách không cập nhật được lúc chạy. Chrome chỉ tin nó trong 10 tuần kể từ ngày build, quá hạn thì bỏ qua cả danh sách ([`transport_security_state.cc`, dòng 593](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/http/transport_security_state.cc#593)).

### 7.4. Kích thước và tốc độ

Chương trình dưới đây dựng lại trie từ file JSON ở tag `155.0.8059.39` theo đúng quy tắc của generator: hai lượt Huffman, cách ghi độ dài tiền tố, cách ghi độ lệch, entry 1 hay 3 bit. Sau đó nó tra lại mọi entry theo thuật toán của `Decode()`, và so với một `std::unordered_map` chứa cùng các tên:

<details>
<summary>Code</summary>

```cpp
// Builds the HSTS preload trie from transport_security_state_static.json with the rules of
// net/tools/huffman_trie (two Huffman passes, reversed names, prefix + dispatch tables), then
// looks hostnames up with the rules of net/extras/preload_data/decoder.cc.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra hsts_trie.cpp -o /tmp/hsts_trie
//   curl -s "https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/http/transport_security_state_static.json?format=TEXT" | base64 -d > hsts.json
//   /tmp/hsts_trie hsts.json
#include <malloc.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

struct entry {
    std::string name;
    bool force_https = false;
    bool include_subdomains = false;
};

static const uint8_t terminal = 0, end_of_table = 127;

static uint8_t bit_width(uint32_t v) {
    uint8_t n = 0;
    for (; v; v >>= 1) ++n;
    return n;
}

struct hnode {
    uint8_t value;
    uint32_t count;
    std::unique_ptr<hnode> left, right;
    bool leaf() const { return !left && !right; }
};

using code_table = std::map<uint8_t, std::pair<uint32_t, uint8_t>>;

struct huffman_builder {
    std::map<uint8_t, uint32_t> counts;

    void record(uint8_t c) { counts[c & 127] += 1; }

    std::unique_ptr<hnode> build() const {
        std::vector<std::unique_ptr<hnode>> nodes;
        for (const auto& [v, c] : counts) nodes.push_back(std::make_unique<hnode>(hnode{v, c, nullptr, nullptr}));
        for (uint8_t i = 0; nodes.size() < 2 && i < 2; ++i)
            nodes.push_back(std::make_unique<hnode>(hnode{i, 0, nullptr, nullptr}));
        auto by_count = [](const auto& a, const auto& b) { return a->count < b->count; };
        std::stable_sort(nodes.begin(), nodes.end(), by_count);
        while (nodes.size() > 1) {
            auto a = std::move(nodes[0]);
            auto b = std::move(nodes[1]);
            uint32_t sum = a->count + b->count;
            auto parent = std::make_unique<hnode>(hnode{0, sum, std::move(a), std::move(b)});
            nodes.erase(nodes.begin());
            nodes[0] = std::move(parent);
            std::stable_sort(nodes.begin(), nodes.end(), by_count);
        }
        return std::move(nodes[0]);
    }

    static void to_table(const hnode* n, uint32_t bits, uint8_t len, code_table& t) {
        if (n->leaf()) {
            t[n->value] = {bits, len};
            return;
        }
        to_table(n->left.get(), bits << 1, len + 1, t);
        to_table(n->right.get(), (bits << 1) | 1, len + 1, t);
    }

    code_table table() const {
        code_table t;
        to_table(build().get(), 0, 0, t);
        return t;
    }

    static uint32_t to_vector(const hnode* n, std::vector<uint8_t>& v) {
        uint8_t l = n->left->leaf() ? 128 | n->left->value : to_vector(n->left.get(), v) / 2;
        uint8_t r = n->right->leaf() ? 128 | n->right->value : to_vector(n->right.get(), v) / 2;
        uint32_t position = v.size();
        v.push_back(l);
        v.push_back(r);
        return position;
    }

    std::vector<uint8_t> vec() const {
        std::vector<uint8_t> v;
        to_vector(build().get(), v);
        return v;
    }
};

struct bit_writer {
    std::vector<uint8_t> bytes;
    uint8_t cur = 0, used = 0;
    uint32_t position = 0;

    void bit(uint8_t b) {
        cur |= b << (7 - used);
        ++used;
        ++position;
        if (used == 8) flush();
    }
    void bits(uint32_t v, uint8_t n) {
        for (uint8_t i = 1; i <= n; ++i) bit(1 & (v >> (n - i)));
    }
    void flush() {
        position += 8 - used;
        bytes.push_back(cur);
        used = 0;
        cur = 0;
    }
};

struct table_buffer {
    struct element {
        uint8_t bits, count;
        uint32_t position;
    };
    std::vector<element> elements;
    uint8_t cur = 0, used = 0;

    void bit(uint8_t b) {
        cur |= b << (7 - used);
        if (++used == 8) flush();
    }
    void bits(uint32_t v, uint8_t n) {
        for (uint8_t i = 1; i <= n; ++i) bit(1 & (v >> (n - i)));
    }
    void flush() {
        if (used) elements.push_back({cur, used, 0});
        used = 0;
        cur = 0;
    }
    void write_size(size_t size) {
        if (size == 0) bits(0b00, 2);
        else if (size == 1) bits(0b100, 3);
        else if (size == 2) bits(0b101, 3);
        else if (size == 3) bits(0b110, 3);
        else {
            bit(size % 2);
            for (size_t len = (size + 1) / 2; len > 0; --len) bit(1);
            bit(0);
        }
    }
    void write_char(uint8_t c, const code_table& t, huffman_builder* hb) {
        if (hb) hb->record(c);
        bits(t.at(c).first, t.at(c).second);
    }
    void write_position(uint32_t position, int32_t* last) {
        if (*last != -1) {
            uint32_t delta = position - *last;
            uint8_t n = bit_width(delta);
            if (n <= 7) {
                bits(0, 1);
                bits(delta, 7);
            } else {
                bits(1, 1);
                bits(n - 8, 4);
                bits(delta, n);
            }
        } else {
            flush();
            elements.push_back({0, 0, position});
        }
        *last = position;
    }
    void write_to(bit_writer& w) {
        flush();
        uint32_t start = w.position;
        for (const auto& e : elements) {
            if (e.count) {
                w.bits(e.bits >> (8 - e.count), e.count);
            } else {
                uint32_t delta = start - e.position;
                w.bits(bit_width(delta), 5);
                w.bits(delta, bit_width(delta));
            }
        }
    }
};

struct trie_writer {
    using item = std::pair<std::vector<uint8_t>, const entry*>;
    using iter = std::vector<item>::iterator;
    const code_table& table;
    huffman_builder* hb;
    bit_writer out;
    size_t tables = 0, prefix_chars = 0;

    trie_writer(const code_table& t, huffman_builder* b) : table(t), hb(b) {}

    void write(const std::vector<entry>& entries, uint32_t* root) {
        std::vector<item> items;
        for (const auto& e : entries) {
            std::vector<uint8_t> r(e.name.rbegin(), e.name.rend());
            r.push_back(terminal);
            items.emplace_back(std::move(r), &e);
        }
        std::stable_sort(items.begin(), items.end(),
                         [](const item& a, const item& b) { return a.first < b.first; });
        write_tables(items.begin(), items.end(), root);
    }

    void write_tables(iter start, iter end, uint32_t* position) {
        ++tables;
        table_buffer w;
        std::vector<uint8_t> prefix;
        for (size_t i = 0;; ++i) {
            uint8_t c = start->first.at(i);
            if (c == terminal) break;
            bool ok = std::all_of(start + 1, end, [&](const item& x) { return i < x.first.size() && x.first[i] == c; });
            if (!ok) break;
            prefix.push_back(c);
        }
        prefix_chars += prefix.size();
        w.write_size(prefix.size());
        for (uint8_t c : prefix) w.write_char(c, table, hb);
        for (auto it = start; it != end; ++it) it->first.erase(it->first.begin(), it->first.begin() + prefix.size());

        int32_t last = -1;
        while (start != end) {
            uint8_t c = start->first[0];
            auto sub_end = std::find_if(start + 1, end, [&](const item& x) { return x.first[0] != c; });
            w.write_char(c, table, hb);
            if (c == terminal) {
                const entry* e = start->second;
                if (e->force_https && e->include_subdomains) {
                    w.bit(1);
                } else {
                    w.bit(0);
                    w.bit(e->include_subdomains);
                    w.bit(e->force_https);
                }
            } else {
                for (auto it = start; it != sub_end; ++it) it->first.erase(it->first.begin());
                uint32_t child;
                write_tables(start, sub_end, &child);
                w.write_position(child, &last);
            }
            start = sub_end;
        }
        w.write_char(end_of_table, table, hb);
        *position = out.position;
        w.write_to(out);
    }
};

struct bit_reader {
    const std::vector<uint8_t>& bytes;
    size_t num_bits, num_bytes, index = 0;
    uint8_t cur = 0;
    unsigned used = 8;

    bit_reader(const std::vector<uint8_t>& b, size_t n) : bytes(b), num_bits(n), num_bytes((n + 7) / 8) {}

    bool next(bool* out) {
        if (used == 8) {
            if (index >= num_bytes) return false;
            cur = bytes[index++];
            used = 0;
        }
        *out = 1 & (cur >> (7 - used));
        ++used;
        return true;
    }
    bool read(unsigned n, uint32_t* out) {
        uint32_t v = 0;
        for (unsigned i = 0; i < n; ++i) {
            bool b;
            if (!next(&b)) return false;
            v |= uint32_t(b) << (n - 1 - i);
        }
        *out = v;
        return true;
    }
    bool decode_size(size_t* out) {
        uint32_t three;
        if (!read(2, &three)) return false;
        if (three == 0) {
            *out = 0;
            return true;
        }
        bool b;
        if (!next(&b)) return false;
        three = (three << 1) | b;
        if (three == 0b010) return *out = 4, true;
        if (three == 0b100) return *out = 1, true;
        if (three == 0b101) return *out = 2, true;
        if (three == 0b110) return *out = 3, true;
        bool even = three == 0b011;
        size_t len = 3;
        do {
            ++len;
            if (!next(&b)) return false;
        } while (b);
        *out = (len - 2) * 2 - (even ? 0 : 1);
        return true;
    }
    bool seek(size_t offset) {
        if (offset >= num_bits) return false;
        index = offset / 8;
        cur = bytes[index++];
        used = offset % 8;
        return true;
    }
};

struct preload {
    std::vector<uint8_t> tree, trie;
    uint32_t bits = 0, root = 0;

    bool huffman(bit_reader& r, char* out) const {
        size_t node = tree.size() - 2;
        for (;;) {
            bool b;
            if (!r.next(&b)) return false;
            uint8_t v = tree[node + b];
            if (v & 0x80) {
                *out = char(v & 0x7f);
                return true;
            }
            node = size_t(v) * 2;
        }
    }

    struct result {
        bool found = false, include_subdomains = false, force_https = false;
        size_t offset = 0;
    };

    // Walks the trie from the end of the hostname. An entry counts only when it covers the whole
    // hostname or ends at a '.', and a deeper entry replaces a shallower one.
    result lookup(const std::string& search) const {
        result res, best;
        bit_reader r(trie, bits);
        size_t at = root, left = search.size();
        for (;;) {
            r.seek(at);
            size_t prefix_len = 0;
            r.decode_size(&prefix_len);
            for (size_t i = 0; i < prefix_len; ++i) {
                char c = 0;
                if (left == 0 || (huffman(r, &c), search[left - 1] != c)) return res;
                --left;
            }
            bool first = true;
            size_t offset = 0;
            for (;;) {
                char c = 0;
                huffman(r, &c);
                if (c == char(end_of_table)) return res;
                if (c == char(terminal)) {
                    bool simple = false;
                    r.next(&simple);
                    best = {false, true, true, left};
                    if (!simple) {
                        r.next(&best.include_subdomains);
                        r.next(&best.force_https);
                    }
                    if (left == 0 || search[left - 1] == '.') {
                        res = best;
                        res.found = left == 0 || best.include_subdomains;
                        if (left == 0) return res;
                        res.force_https &= best.include_subdomains;
                    }
                    continue;
                }
                if (left == 0 || search[left - 1] < c) return res;
                uint32_t delta = 0, n = 0;
                if (first) {
                    r.read(5, &n);
                    r.read(n, &delta);
                    offset = at - delta;
                    first = false;
                } else {
                    uint32_t is_long = 0;
                    r.read(1, &is_long);
                    if (!is_long) {
                        r.read(7, &delta);
                    } else {
                        r.read(4, &n);
                        r.read(n + 8, &delta);
                    }
                    offset += delta;
                }
                if (search[left - 1] == c) {
                    at = offset;
                    --left;
                    break;
                }
            }
        }
    }
};

static std::string field(const std::string& obj, const std::string& key) {
    size_t k = obj.find("\"" + key + "\"");
    if (k == std::string::npos) return "";
    size_t colon = obj.find(':', k);
    size_t v = obj.find_first_not_of(" \t\n", colon + 1);
    if (obj[v] == '"') return obj.substr(v + 1, obj.find('"', v + 1) - v - 1);
    return obj.substr(v, obj.find_first_not_of("abcdefghijklmnopqrstuvwxyz", v) - v);
}

static std::vector<entry> read_json(const char* path) {
    std::ifstream in(path);
    std::string text, line;
    while (std::getline(in, line)) {
        size_t s = line.find_first_not_of(" \t");
        if (s != std::string::npos && line.compare(s, 2, "//") == 0) continue;
        text += line + '\n';
    }
    std::vector<entry> out;
    size_t pos = text.find('[', text.find("\"entries\""));
    while ((pos = text.find('{', pos)) != std::string::npos) {
        size_t close = text.find('}', pos);
        std::string obj = text.substr(pos, close - pos + 1);
        out.push_back({field(obj, "name"), field(obj, "mode") == "force-https",
                       field(obj, "include_subdomains") == "true"});
        pos = close;
    }
    return out;
}

static double heap_mib() {
    struct mallinfo2 m = mallinfo2();
    return (m.uordblks + m.hblkhd) / 1048576.0;
}

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    std::vector<entry> entries = read_json(argv[1]);
    size_t name_bytes = 0, simple = 0;
    for (const auto& e : entries) {
        name_bytes += e.name.size();
        simple += e.force_https && e.include_subdomains;
    }
    std::printf("%zu entries, %zu simple, %zu bytes of hostnames\n", entries.size(), simple, name_bytes);

    huffman_builder approx;
    for (const auto& e : entries) {
        for (char c : e.name) approx.record(c);
        approx.record(terminal);
        approx.record(end_of_table);
    }
    code_table first_table = approx.table();
    huffman_builder counted;
    trie_writer first(first_table, &counted);
    uint32_t root;
    first.write(entries, &root);
    code_table table = counted.table();
    trie_writer second(table, nullptr);
    second.write(entries, &root);

    preload p;
    p.bits = second.out.position;
    p.root = root;
    p.tree = counted.vec();
    second.out.flush();
    p.trie = second.out.bytes;

    uint64_t symbols = 0, code_bits = 0, letters = 0;
    uint8_t shortest = 255, longest = 0;
    for (const auto& [c, n] : counted.counts) {
        symbols += n;
        code_bits += uint64_t(n) * table[c].second;
        if (c != terminal && c != end_of_table) letters += n;
        shortest = std::min(shortest, table[c].second);
        longest = std::max(longest, table[c].second);
    }
    std::printf("huffman: %zu symbols, codes of %u to %u bits, %.2f bits per symbol written\n",
                counted.counts.size(), shortest, longest, double(code_bits) / symbols);
    for (uint8_t len = shortest; len <= longest; ++len) {
        std::string line;
        for (const auto& [c, code] : table) {
            if (code.second != len) continue;
            line += c == terminal ? " terminal" : c == end_of_table ? " end-of-table" : std::string(" ") + char(c);
        }
        if (!line.empty()) std::printf("  %2u bits:%s\n", len, line.c_str());
    }
    std::printf("trie: %zu dispatch tables, %llu characters written (%zu of them in prefixes), %.0f%% of hostname bytes\n",
                second.tables, (unsigned long long)letters, second.prefix_chars, 100.0 * letters / name_bytes);
    std::printf("trie: %u bits = %zu bytes, root table at bit %u, huffman tree %zu bytes, %.1f bits per entry\n",
                p.bits, p.trie.size(), p.root, p.tree.size(), double(p.bits) / entries.size());
    std::printf("trie with the first-pass table (hostname letter counts): %u bits, %.1f%% more\n", first.out.position,
                100.0 * (double(first.out.position) / p.bits - 1));

    size_t found = 0;
    for (const auto& e : entries) found += p.lookup(e.name).found;
    std::printf("every entry looked up again: %zu of %zu found\n", found, entries.size());

    for (const char* host : {"github.com", "api.github.com", "notgithub.com", "web.dev", "mail.google.com",
                             "google.com", "paypal.com", "www.paypal.com", "shop.paypal.com"}) {
        auto r = p.lookup(host);
        std::string match = r.offset < std::string(host).size() ? std::string(host).substr(r.offset) : "-";
        std::printf("  %-16s -> %s, entry %s, upgrade to https: %s\n", host, r.found ? "found" : "not found",
                    r.found || r.offset ? match.c_str() : "-", r.found && r.force_https ? "yes" : "no");
    }

    double h0 = heap_mib();
    std::unordered_map<std::string, const entry*> map;
    for (const auto& e : entries) map.emplace(e.name, &e);
    std::printf("unordered_map<string, entry*> of the names: %.1f MiB of heap\n", heap_mib() - h0);

    std::vector<std::string> queries;
    for (const auto& e : entries) queries.push_back("www." + e.name);
    auto time_ns = [&](auto&& f) {
        auto t0 = std::chrono::steady_clock::now();
        size_t hits = 0;
        for (const auto& q : queries) hits += f(q);
        double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
        return std::make_pair(ns / queries.size(), hits);
    };
    auto [trie_ns, trie_hits] = time_ns([&](const std::string& q) {
        auto r = p.lookup(q);
        return r.found && r.force_https;
    });
    auto [map_ns, map_hits] = time_ns([&](const std::string& q) {
        for (size_t i = 0;;) {
            auto it = map.find(q.substr(i));
            if (it != map.end()) return it->second->force_https && (i == 0 || it->second->include_subdomains);
            size_t dot = q.find('.', i);
            if (dot == std::string::npos) return false;
            i = dot + 1;
        }
    });
    std::printf("upgrade decision for www.<entry>: trie %.0f ns (%zu upgraded), unordered_map %.0f ns (%zu upgraded)\n",
                trie_ns, trie_hits, map_ns, map_hits);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra hsts_trie.cpp -o /tmp/hsts_trie
curl -s "https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/http/transport_security_state_static.json?format=TEXT" | base64 -d > hsts.json
/tmp/hsts_trie hsts.json
# -> 94778 entries, 94528 simple, 1369720 bytes of hostnames
# -> huffman: 40 symbols, codes of 3 to 11 bits, 4.43 bits per symbol written
# ->    3 bits: terminal end-of-table
# ->    4 bits: a e i n o r
# ->    5 bits: c d l m s t u
# ->    6 bits: b f g h k p v
# ->    7 bits: - w y
# ->    8 bits: j x z
# ->    9 bits: . q
# ->   10 bits: 0 1 2 3 4 5
# ->   11 bits: 6 7 8 9
# -> trie: 132814 dispatch tables, 675752 characters written (542939 of them in prefixes), 49% of hostname bytes
# -> trie: 6026875 bits = 753360 bytes, root table at bit 6026121, huffman tree 78 bytes, 63.6 bits per entry
# -> trie with the first-pass table (hostname letter counts): 6202404 bits, 2.9% more
# -> every entry looked up again: 94778 of 94778 found
# ->   github.com       -> found, entry github.com, upgrade to https: yes
# ->   api.github.com   -> found, entry github.com, upgrade to https: yes
# ->   notgithub.com    -> not found, entry -, upgrade to https: no
# ->   web.dev          -> found, entry dev, upgrade to https: yes
# ->   mail.google.com  -> found, entry mail.google.com, upgrade to https: yes
# ->   google.com       -> not found, entry -, upgrade to https: no
# ->   paypal.com       -> found, entry paypal.com, upgrade to https: yes
# ->   www.paypal.com   -> found, entry www.paypal.com, upgrade to https: yes
# ->   shop.paypal.com  -> not found, entry paypal.com, upgrade to https: no
# -> unordered_map<string, entry*> of the names: 8.2 MiB of heap
# -> upgrade decision for www.<entry>: trie 1697 ns (94581 upgraded), unordered_map 281 ns (94581 upgraded)
```

</details>

<div align="center">

| Đại lượng | Giá trị |
|:---|---:|
| Số entry | 94 778 |
| Tên hostname | 1.31 MiB |
| Ký tự thật sự ghi vào trie | 675 752, bằng 49% số chữ của tên |
| Số bit trung bình một ký tự | 4.43 |
| Trie | 735.7 KiB, 63.6 bit mỗi entry |
| Trie nếu chỉ dùng bảng Huffman của lượt đầu | lớn hơn 2.9% |
| `std::unordered_map` chứa cùng các tên | 8.2 MiB heap |
| Quyết định nâng HTTPS cho `www.<entry>`, trie | 1697 ns |
| Như trên, `std::unordered_map` | 281 ns |

</div>

Bốn điều rút ra:

- **Đảo tên rồi gộp tiền tố chung làm số chữ phải ghi giảm một nửa.** Đuôi `.com` của 38 457 domain chỉ ghi một lần. 542 939 trong 675 752 chữ được ghi nằm trong tiền tố nén, tức trên những đoạn đường không rẽ nhánh.
- **Huffman làm mỗi chữ còn 4.43 bit thay vì 8.** Cộng với điều trên, cả trie chỉ bằng 55% số byte của tên, dù đã chứa cả cấu trúc cây lẫn entry của từng domain.
- **Trie không tốn heap.** Mảng là dữ liệu `const` trong binary, nên không phải dựng lúc khởi động. Một `std::unordered_map` chứa cùng các tên tốn 8.2 MiB heap.
- **Đổi lại, trie tra chậm hơn khoảng 6 lần.** Mỗi lần tra phải giải mã từng bit Huffman và quét bảng dispatch từ đầu. 1.7 µs cho một quyết định nâng HTTPS vẫn nhỏ so với thời gian của chính request.

### 7.5. Gợi ý omnibox trên máy

**Bài toán.** Khi người dùng gõ vào omnibox, Chrome hỏi server gợi ý của search engine. Mạng kém thì câu trả lời đến chậm hoặc không đến. Tính năng on-device head suggest gợi ý từ một danh sách truy vấn phổ biến nằm sẵn trên máy ([`on_device_head_model.h`, dòng 14](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/omnibox/browser/on_device_head_model.h#14)). Với tiền tố đang gõ, nó cần N truy vấn điểm cao nhất bắt đầu bằng tiền tố đó, mặc định N bằng 3 ([`omnibox_field_trial.cc`, dòng 176](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/omnibox/browser/omnibox_field_trial.cc#176)). Model do Chrome tải về như một component ([`on_device_head_provider.cc`, dòng 340](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/omnibox/browser/on_device_head_provider.cc#340)), và chỉ được dùng khi search engine mặc định là Google ([dòng 142](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/omnibox/browser/on_device_head_provider.cc#142)). Model en-US trên máy đo có 500 000 truy vấn và nặng 7.56 MiB.

**Cách làm.** Model là một radix tree ghi trong file, mỗi cạnh mang một chuỗi chứ không phải một ký tự ([`on_device_head_model.h`, dòng 21](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/omnibox/browser/on_device_head_model.h#21)). Đầu mỗi node là trường `max_score_as_root`, điểm cao nhất của mọi truy vấn trong cây con. Node nào cũng là cuối một truy vấn thì có thêm điểm của truy vấn đó. Chrome không nạp model vào RAM. Cần node nào, nó `seekg` tới vị trí của node trong file rồi đọc ([`on_device_head_model.cc`, dòng 204-350](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/omnibox/browser/on_device_head_model.cc#204)).

Tìm gợi ý gồm hai bước:

1. `FindStartNode()` đi theo tiền tố đã gõ, như tra một khóa ([dòng 354-395](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/omnibox/browser/on_device_head_model.cc#354)). Cạnh có thể dài hơn phần đã gõ. Gõ `goo` có thể dừng ở cạnh `google`.
2. `DoSearch()` tìm N truy vấn tốt nhất trong cây con của node đó ([dòng 397-445](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/omnibox/browser/on_device_head_model.cc#397)). Nó giữ tối đa N ứng viên, và luôn mở node có `max_score_as_root` cao nhất. Khi đã đủ N ứng viên, ứng viên nào có điểm thấp hơn ứng viên yếu nhất bị bỏ. Một node bị bỏ nghĩa là cả cây con của nó không bao giờ được đọc.

Hình dưới chạy thuật toán trên một model nhỏ gồm mười truy vấn, với N bằng 3:

<p align="center">
  <img src="images/topk_search.svg" alt="Tìm 3 gợi ý cho tiền tố w: mở lần lượt w, wal, wor, word, we, weather, bỏ cây con wi có max 85">
</p>

Đây là best-first search có cắt nhánh (branch and bound) trên trie. `max_score_as_root` là một giá trị gom theo cây con, giống số đếm `_summary` mà MDD cộng dồn ở mục 6.8. Khác biệt nằm ở phép gom: MDD lấy tổng để hiển thị, còn omnibox lấy max để biết một nhánh có đáng mở không.

Chương trình dưới đây đọc model thật mà Chrome đã tải về, theo đúng định dạng và thuật toán của `on_device_head_model.cc`. Với mỗi tiền tố, nó so best-first với cách đọc hết cây con rồi sắp xếp:

<details>
<summary>Code</summary>

```cpp
// Reads Chrome's on-device head suggest model (a radix tree on disk) with the rules of
// components/omnibox/browser/on_device_head_model.cc, and compares its best-first top-N search
// with reading the whole subtree under the typed prefix.
// Build and run (the model ships with Chrome as a component):
//   g++ -std=c++17 -O2 -Wall -Wextra head_suggest.cpp -o /tmp/head_suggest
//   /tmp/head_suggest ~/.config/google-chrome/OnDeviceHeadSuggestModel/*/cr_en-us_500000_index.bin w wea "how to"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <list>
#include <string>
#include <vector>

struct candidate {
    std::string text;
    bool complete = false;
    uint32_t score = 0;
    uint32_t address = 0;
};

struct model {
    std::ifstream f;
    uint32_t address_size = 0, score_size = 0;
    size_t nodes_read = 0;

    explicit model(const char* path) : f(path, std::ios::binary) {
        address_size = read_int(1);
        score_size = read_int(1);
    }

    uint32_t read_int(uint32_t n) {
        char buf[4] = {};
        f.read(buf, n);
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) v |= uint32_t(uint8_t(buf[i])) << (8 * i);
        return v;
    }

    uint32_t max_score_as_root(uint32_t address, candidate* leaf) {
        f.seekg(address);
        uint32_t block = read_int(score_size);
        if ((block & 1) && leaf) {
            leaf->score = read_int(score_size);
            leaf->complete = true;
        }
        return block >> 1;
    }

    bool next_child(candidate* c) {
        uint32_t len = read_int(1);
        if (len == 0 || !f) return false;
        std::string text(len, '\0');
        f.read(text.data(), len);
        c->text += text;
        char buf[4] = {};
        f.read(buf, 1);
        bool is_leaf = (buf[0] & 1) == 0;
        uint32_t rest = (is_leaf ? score_size : address_size) - 1;
        f.read(buf + 1, rest);
        uint32_t v = 0;
        for (uint32_t i = 0; i <= rest; ++i) v |= uint32_t(uint8_t(buf[i])) << (8 * i);
        v >>= 1;
        if (is_leaf) {
            c->score = v;
            c->complete = true;
        } else {
            c->address = v;
            c->complete = false;
            auto back = f.tellg();
            candidate unused;
            c->score = max_score_as_root(v, &unused);
            f.seekg(back);
        }
        return bool(f);
    }

    // One node: its own suggestion if a query ends here, then one candidate per child. A child
    // that is not a leaf carries the max_score_as_root of its subtree.
    std::vector<candidate> read_node(const candidate& cur) {
        std::vector<candidate> out;
        if (cur.complete) return out;
        ++nodes_read;
        candidate leaf;
        uint32_t max = max_score_as_root(cur.address, &leaf);
        if (leaf.complete) {
            leaf.text = cur.text;
            out.push_back(leaf);
        }
        for (;;) {
            candidate c;
            c.text = cur.text;
            c.score = max;
            if (!next_child(&c)) break;
            out.push_back(c);
        }
        return out;
    }
};

static bool starts_with(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }

static bool find_start(model& m, const std::string& prefix, candidate* start) {
    *start = {"", false, 0, 2};
    while (start->text.size() < prefix.size()) {
        bool found = false;
        for (const auto& c : m.read_node(*start)) {
            if (c.text.empty() || !(starts_with(c.text, prefix) || starts_with(prefix, c.text))) continue;
            if (c.complete && c.text.size() < prefix.size()) continue;
            *start = c;
            found = true;
            break;
        }
        if (!found) return false;
    }
    return true;
}

static std::vector<candidate> best_first(model& m, const candidate& start, size_t n) {
    std::list<candidate> leaves, inner;
    auto insert = [&](const candidate& c) {
        auto& q = c.complete ? leaves : inner;
        auto it = q.begin();
        while (it != q.end() && c.score > it->score) ++it;
        q.insert(it, c);
    };
    auto min_score = [&] {
        uint32_t v = 1u << (m.score_size * 8 - 1);
        if (!leaves.empty()) v = std::min(v, leaves.front().score);
        if (!inner.empty()) v = std::min(v, inner.front().score);
        return v;
    };
    insert(start);
    while (!inner.empty()) {
        auto next = m.read_node(inner.back());
        inner.pop_back();
        uint32_t floor = min_score();
        for (const auto& c : next) {
            if (c.score > floor || leaves.size() + inner.size() < n) insert(c);
            if (leaves.size() + inner.size() > n) {
                if (leaves.empty() || (!inner.empty() && leaves.front().score > inner.front().score)) inner.pop_front();
                else leaves.pop_front();
            }
            floor = min_score();
        }
    }
    return {leaves.rbegin(), leaves.rend()};
}

static void read_all(model& m, const candidate& c, std::vector<candidate>& out) {
    if (c.complete) {
        out.push_back(c);
        return;
    }
    for (const auto& child : m.read_node(c)) read_all(m, child, out);
}

static double us_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
}

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    const size_t n = 3;
    model whole(argv[1]);
    std::vector<candidate> all;
    read_all(whole, candidate{"", false, 0, 2}, all);
    whole.f.clear();
    whole.f.seekg(0, std::ios::end);
    double size = double(whole.f.tellg());
    std::printf("model: %.0f bytes, address %u bytes, score %u bytes, %zu nodes, %zu queries, %.1f bytes per query\n",
                size, whole.address_size, whole.score_size, whole.nodes_read, all.size(), size / all.size());

    for (int i = 2; i < argc; ++i) {
        std::string prefix = argv[i];
        model m(argv[1]);
        candidate start;
        if (!find_start(m, prefix, &start)) {
            std::printf("\"%s\": no suggestion\n", prefix.c_str());
            continue;
        }
        size_t walk = m.nodes_read;
        auto t0 = std::chrono::steady_clock::now();
        auto top = best_first(m, start, n);
        double fast_us = us_since(t0);

        model full(argv[1]);
        t0 = std::chrono::steady_clock::now();
        std::vector<candidate> under;
        read_all(full, start, under);
        std::stable_sort(under.begin(), under.end(), [](const auto& a, const auto& b) { return a.score > b.score; });
        double full_us = us_since(t0);

        std::printf("\"%s\": start node \"%s\" after %zu nodes\n", prefix.c_str(), start.text.c_str(), walk);
        std::printf("  best-first: %zu nodes read, %.0f us:", m.nodes_read - walk, fast_us);
        for (const auto& c : top) std::printf(" [%s %u]", c.text.c_str(), c.score);
        std::printf("\n  whole subtree: %zu nodes read, %zu queries, %.0f us:", full.nodes_read, under.size(), full_us);
        for (size_t k = 0; k < n && k < under.size(); ++k) std::printf(" [%s %u]", under[k].text.c_str(), under[k].score);
        std::printf("\n");
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra head_suggest.cpp -o /tmp/head_suggest
/tmp/head_suggest ~/.config/google-chrome/OnDeviceHeadSuggestModel/*/cr_en-us_500000_index.bin w "how to" pyth
# -> model: 7928141 bytes, address 4 bytes, score 3 bytes, 272893 nodes, 500000 queries, 15.9 bytes per query
# -> "w": start node "w" after 1 nodes
# ->   best-first: 12 nodes read, 417 us: [walmart 8388607] [wordle 8388606] [weather 8388605]
# ->   whole subtree: 17512 nodes read, 32915 queries, 120007 us: [walmart 8388607] [wordle 8388606] [weather 8388605]
# -> "how to": start node "how to" after 6 nodes
# ->   best-first: 11 nodes read, 366 us: [how to train your dragon 8388515] [how to 8388330] [how to tie a tie 8388231]
# ->   whole subtree: 2241 nodes read, 4132 queries, 18358 us: [how to train your dragon 8388515] [how to 8388330] [how to tie a tie 8388231]
# -> "pyth": start node "pyth" after 4 nodes
# ->   best-first: 6 nodes read, 27 us: [pythagorean theorem 8386948] [python 8381809] [python snake 8366312]
# ->   whole subtree: 7 nodes read, 10 queries, 29 us: [pythagorean theorem 8386948] [python 8381809] [python snake 8366312]
```

</details>

<div align="center">

| Tiền tố | Node đọc, best-first | Node đọc, cả cây con | Truy vấn trong cây con | Top 3 |
|:---|---:|---:|---:|:---|
| `w` | 12 | 17 512 | 32 915 | walmart, wordle, weather |
| `how to` | 11 | 2 241 | 4 132 | how to train your dragon, how to, how to tie a tie |
| `pyth` | 6 | 7 | 10 | pythagorean theorem, python, python snake |

</div>

Ở cả ba tiền tố, hai cách cho cùng top 3. Với `w`, best-first đọc 12 node trong 417 µs, còn đọc hết cây con mất 17 512 node và 120 ms. Cây con càng lớn thì cắt nhánh càng lợi. Với `pyth`, cây con chỉ có 10 truy vấn nên hai cách gần như bằng nhau. Cả model có 272 893 node cho 500 000 truy vấn, trung bình 15.9 byte một truy vấn.

## 8. Sai lầm thường gặp

- **Bỏ cờ kết thúc khóa.** Coi "tìm thấy node" là "có khóa" thì `ca` thành khóa chỉ vì `car` có trong cây. Coi "node không có con" là "cuối khóa" thì mất `car` khi đã có `cart` (mục 2.1).
- **Dùng mảng 256 con trỏ cho trie theo ký tự.** Trên 193 882 đường dẫn của `/usr`, cách đó cần 4.1 GiB (mục 2.2).
- **Tách đường dẫn theo ký tự.** Trên cùng tập đường dẫn, trie theo ký tự tốn 264.6 MiB, còn trie theo segment tốn 36.6 MiB (mục 4.1).
- **Chọn trie chỉ để tra một khóa, hay chỉ để tra theo tiền tố.** Hash set tra một khóa nhanh nhất, còn `std::set` tra theo tiền tố nhanh nhất. Trie đáng dùng khi cần cấu trúc cây (mục 5).
- **Xóa khóa mà không dọn node rỗng.** Cây không bao giờ nhỏ lại. Cây so sánh của MDD giữ mọi thư mục của cả hai lần scan. Với `/usr`, `compared_report` có 22 735 dòng `PUSH` cho 582 file (mục 6.9).
- **Dọn node trong lúc thread khác còn giữ con trỏ tới nó.** Thread đó chèn tiếp vào một nhánh đã rời khỏi cây, và dữ liệu mất mà không báo lỗi (mục 6.6). Chỉ dọn sau khi mọi thread đã xong.
- **Để mỗi node chỉ là lá hoặc chỉ là node trong.** `TrieNode_2` có một cờ `_isFile`, và `addChild()` không sửa cờ này khi node đã có ([`Trie.h`, dòng 129-138](code/mdd/Trie.h#L129-L138)). Một đường dẫn là file ở baseline nhưng là thư mục ở lần scan này thì giữ loại của bên tới trước. Nếu đó là file, `Traverse()` báo nó rồi dừng, không đi xuống con, nên mọi file mới bên dưới mất khỏi kết quả ([`Trie.cpp`, dòng 167-181](code/mdd/Trie.cpp#L167-L181)). Nếu đó là thư mục, file cũ bị xóa không bao giờ được báo. Trie ở mục 2.1 không gặp vấn đề này, vì node `car` vừa có `end` vừa có con.
- **Xóa khi khớp mà một bên có thể chèn một khóa hai lần.** Cách xóa này giả định mỗi đường dẫn xuất hiện nhiều nhất một lần ở mỗi bên. Giả sử baseline có cùng một file ở hai chunk. Bản thứ nhất khớp với lần scan này và bị xóa. Bản thứ hai tạo lại node, và file bị báo DELETED dù không đổi. Trong một chunk thì `std::map` của `FileData` đã gộp bản trùng, còn giữa hai chunk thì không.
- **Dùng ký tự phân cách có thể nằm trong giá trị.** Dòng `FILE` tách tên và hash ở dấu cách cuối cùng ([`IntegrityCheck.cpp`, dòng 96-102](code/mdd/IntegrityCheck.cpp#L96-L102)). Khi kết quả scan của một file báo lỗi (`infect_error` hoặc `err`), MDD điền MD5 là chuỗi `Not Calculated` ([`ScannedResult.h`, dòng 170](code/mdd/ScannedResult.h#L170)). Chuỗi này đi thẳng vào `AddFile()` ([`session.cpp`, dòng 1378-1382](code/mdd/session.cpp#L1378-L1382) và [dòng 1162](code/mdd/session.cpp#L1162)). Dòng `FILE hosts Not Calculated` được đọc thành file `hosts Not` với hash `Calculated`. File lỗi ở cả hai lần scan thì hai hash giống nhau, và file bị coi là không đổi. Lỗi ở một lần thì ra một cặp DELETED và ADDED giả.
- **Coi "không thấy ở lần scan này" là "đã xóa" khi dữ liệu có thể thiếu.** Chunk nào lệch SHA-256 bị bỏ mà không ghi log ([`IntegrityCheck.cpp`, dòng 124-138](code/mdd/IntegrityCheck.cpp#L124-L138)). Mất một chunk của lần scan này thì mọi file trong đó bị báo DELETED. Mất một chunk của baseline thì chúng bị báo ADDED.
- **Đọc bảng con không khóa trong lúc thread khác chèn.** `std::unordered_map` có thể rehash giữa chừng. `Traverse()` của MDD đọc không khóa, và chỉ an toàn vì chạy sau khi mọi worker đã xong (mục 6.6).
- **Khớp hậu tố theo ký tự thay vì theo nhãn.** Sau khi đảo chuỗi, `github.com` là tiền tố của `notgithub.com`. Chromium chỉ nhận một entry khi hostname đã hết hoặc ký tự kế tiếp là `.` (mục 7.3).
- **Đọc hết cây con để lấy top N.** Với tiền tố `w`, cách đó đọc 17 512 node. Ghi điểm cao nhất của cây con vào mỗi node thì best-first chỉ đọc 12 node (mục 7.5).
- **Dùng mount point làm khóa.** Mount point của một ổ có thể đổi giữa hai lần scan, và khi đó không đường dẫn nào khớp. MDD thay mount point bằng UUID của volume (mục 6.1).

## 9. Tóm tắt nhanh (cheat sheet)

- **Trie**: cây mà mỗi cạnh mang một mảnh khóa. Khóa là đường đi từ gốc. Hai khóa chung tiền tố thì chung đoạn đường.
- **Node**: bảng con cộng cờ `end`. Có node chưa chắc có khóa, và node có con vẫn có thể là cuối một khóa.
- **Chèn và tra**: số bước bằng số mảnh của khóa, không phụ thuộc số khóa. Tra theo tiền tố là đi tới node của tiền tố rồi duyệt cây con.
- **Xóa**: tắt `end`, rồi dọn từ dưới lên các node không có con và không có `end`.
- **Bảng con**: mảng nhanh nhưng tốn, `std::map` có thứ tự, `std::unordered_map` không có thứ tự. Trie theo ký tự trên `/usr` dùng `std::map` tốn khoảng 128 byte mỗi node.
- **Đơn vị tách**: đường dẫn thì tách theo segment. Trên `/usr`: theo ký tự 264.6 MiB, theo segment 36.6 MiB, hash set 28.7 MiB.
- **Radix tree**: nén mỗi đoạn node một con thành một cạnh. Cây có $n$ khóa thì không quá $2n$ node.
- **Chọn cấu trúc**: tra một khóa thì hash set, tra theo tiền tố thì `std::set`, cần cấu trúc cây thì trie.
- **HSTS preload của Chromium**: radix trie trên hostname đảo ngược, mỗi ký tự là một mã Huffman, entry 1 bit, nằm sẵn trong binary. 94 778 domain trong 735.7 KiB. Entry chỉ khớp ở ranh giới nhãn.
- **Gợi ý omnibox của Chromium**: radix tree trong file, mỗi node ghi điểm cao nhất của cây con. Với tiền tố `w`, best-first đọc 12 node thay vì 17 512.
- **Integrity Check của MDD**: `FileData` ghi mỗi lần scan ra các chunk `PUSH`, `POP`, `FILE`, cắt mỗi 10 MiB đếm. `TrieNode_2` chèn chunk của cả hai lần scan vào một cây. Mỗi node file giữ hai hash, và file giống nhau bị xóa ngay lúc chèn. File còn lại trên cây là kết quả.
- **Đồng thời trong MDD**: mỗi worker một session stack, mỗi node một mutex. Node thư mục không bao giờ bị xóa, nên cây cuối gần như chỉ là thư mục.

## 10. Nguồn tham khảo

- E. Fredkin, [Trie memory](https://doi.org/10.1145/367390.367400), Communications of the ACM 3(9), 1960. Bài báo đặt ra tên trie.
- D. R. Morrison, [PATRICIA, Practical Algorithm To Retrieve Information Coded in Alphanumeric](https://doi.org/10.1145/321479.321481), Journal of the ACM 15(4), 1968. Trie nén đường đi.
- D. E. Knuth, The Art of Computer Programming, tập 3 (Sorting and Searching), mục 6.3 Digital Searching.
- S. Nilsson, G. Karlsson, [IP-address lookup using LC-tries](https://doi.org/10.1109/49.772439), IEEE Journal on Selected Areas in Communications 17(6), 1999. Cơ sở của `fib_trie` trong Linux.
- Linux `v6.8`: [`Documentation/core-api/xarray.rst`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/core-api/xarray.rst) (XArray), [`Documentation/networking/fib_trie.rst`](https://elixir.bootlin.com/linux/v6.8/source/Documentation/networking/fib_trie.rst) (LC-trie của bảng định tuyến IPv4).
- cppreference: [`std::map`](https://en.cppreference.com/w/cpp/container/map), [`std::unordered_map`](https://en.cppreference.com/w/cpp/container/unordered_map), [`std::set::lower_bound`](https://en.cppreference.com/w/cpp/container/set/lower_bound). Linux man-pages: [`mallinfo2(3)`](https://man7.org/linux/man-pages/man3/mallinfo.3.html).
- RFC 6797, [HTTP Strict Transport Security (HSTS)](https://www.rfc-editor.org/rfc/rfc6797), mục [12.3](https://www.rfc-editor.org/rfc/rfc6797#section-12.3) (danh sách nạp sẵn) và [14.6](https://www.rfc-editor.org/rfc/rfc6797#section-14.6) (bootstrap MITM). Danh sách được quản lý tại [hstspreload.org](https://hstspreload.org/).
- Chromium tag `155.0.8059.39`: [`net/tools/huffman_trie/trie/trie_writer.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/tools/huffman_trie/trie/trie_writer.cc), [`net/tools/huffman_trie/trie/trie_bit_buffer.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/tools/huffman_trie/trie/trie_bit_buffer.cc), [`net/tools/huffman_trie/huffman/huffman_builder.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/tools/huffman_trie/huffman/huffman_builder.cc), [`net/tools/transport_security_state_generator/preloaded_state_generator.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/tools/transport_security_state_generator/preloaded_state_generator.cc), [`net/extras/preload_data/decoder.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/extras/preload_data/decoder.cc), [`net/http/transport_security_state.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/http/transport_security_state.cc), [`components/omnibox/browser/on_device_head_model.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/omnibox/browser/on_device_head_model.cc), [`components/omnibox/browser/on_device_head_provider.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/omnibox/browser/on_device_head_provider.cc).
- MDD: submodule `mdd-drive-backend` commit `40d78b2f` (nhánh `v4.4.12`): `Trie.h`, `Trie.cpp`, `IntegrityCheck.cpp`, `Process.h`, `database/file_db.h`, `database/ReportInstance.cpp`, `session.cpp`, `ScannedResult.h`. Bản chép nguyên văn, cả file và đúng từng byte, nằm trong [`code/mdd/`](code/mdd/).
