# GNU Make

> Note này nên đọc trước [cmake.md](../cmake/cmake.md), vì CMake không tự compile mà sinh Makefile cho make chạy. Điều đáng ngạc nhiên nhất: make không biết gì về C++. Nó chỉ so thời gian sửa file. Sửa một header mà Makefile không khai báo thì make báo đã xong, và chương trình vẫn chạy code cũ.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, GNU Make `4.3`, GCC `11.4`, CMake `3.25.2`, CPU Intel Core Ultra 7 165H (22 luồng). Lab nằm trong [`code/`](code/). Các đoạn Makefile của MDD ở mục 7 do CMake `3.22.1` sinh ra trong Docker image build `opswat-ubuntu:22.04`, nơi repo được mount vào `/opt/Metadefender`.

## 1. Ý chính cần nắm

**GNU Make** chạy lệnh build theo một đồ thị phụ thuộc giữa các file. Mỗi lần chạy, nó chỉ làm lại những file cũ hơn input của chúng.

> Make chỉ biết tên file, thời gian sửa file và lệnh shell. Header nào được include, file nào link với file nào, đều phải ghi sẵn trong Makefile, do người viết hoặc do CMake.

Ba điều quan trọng nhất:

- **Là gì**: chương trình đọc Makefile, dựng đồ thị target, rồi chạy lệnh của các target đã cũ. Lệnh là lệnh shell bất kỳ, nên make không chỉ dùng cho C++.
- **Để làm gì**: build lại nhanh sau mỗi lần sửa, và chạy nhiều lệnh song song với `-j`. Phần C++ của MDD được build bằng Makefile do CMake sinh ra, qua lệnh `make -j 8` trong `build_linux.sh` (mục 7).
- **Vì sao phải hiểu kỹ**: make chỉ đúng khi đồ thị đúng. Thiếu một cạnh phụ thuộc thì build ra bản cũ mà không báo lỗi (mục 5), hoặc chỉ hỏng khi chạy song song (mục 6.2).

## 2. Rule

### 2.1. Cấu trúc một rule

Makefile là danh sách rule. Mỗi rule gồm target, các prerequisite và recipe. Đây là toàn bộ [`code/basic/Makefile`](code/basic/Makefile):

```bash
CXX = g++
CXXFLAGS = -O2

app: main.o util.o
	$(CXX) -o $@ $^

main.o: main.cpp
	$(CXX) $(CXXFLAGS) -c $<

util.o: util.cpp
	$(CXX) $(CXXFLAGS) -c $<

clean:
	rm -f app *.o
```

- **Target** là file mà rule tạo ra, như `app` hay `main.o`.
- **Prerequisite** là các file target cần, viết sau dấu hai chấm.
- **Recipe** là các dòng lệnh tạo ra target. Mỗi dòng phải bắt đầu bằng ký tự TAB. Dòng bắt đầu bằng dấu cách thì make báo `missing separator`.

Trong recipe, `$(CXX)` lấy giá trị của biến `CXX`. Các ký hiệu ngắn đứng sau nó là biến tự động của make (mục 3).

### 2.2. Đồ thị phụ thuộc

Make đọc hết Makefile trước khi chạy lệnh nào. Từ các rule, nó dựng một đồ thị có hướng giữa các file. Hình dưới là đồ thị của Makefile ở mục 2.1, ngay sau khi sửa `util.cpp`:

<p align="center">
  <img src="images/dependency_graph.svg" alt="Đồ thị phụ thuộc của app: app cần main.o và util.o, mỗi file .o cần một file .cpp, util.h chỉ là cạnh khi được khai báo">
</p>

Make bắt đầu từ target đích (goal). Đó là target ghi trên dòng lệnh, hoặc target đầu tiên trong file nếu không ghi gì. Make xử lý các prerequisite trước, rồi mới xét chính target. Target bị coi là cũ khi:

1. file target chưa tồn tại, hoặc
2. thời gian sửa (mtime) của nó nhỏ hơn mtime của ít nhất một prerequisite.

Target cũ thì make chạy recipe của nó. [`code/rebuild.sh`](code/rebuild.sh) cho thấy kết quả:

```bash
code/rebuild.sh
# -> == Makefile: first build
# -> g++ -O2 -c main.cpp
# -> g++ -O2 -c util.cpp
# -> g++ -o app main.o util.o
# -> == Makefile: build again
# -> make: 'app' is up to date.
# -> == Makefile: touch util.cpp
# -> g++ -O2 -c util.cpp
# -> g++ -o app main.o util.o
```

- **Lần đầu** chưa file nào tồn tại, nên make chạy cả ba recipe theo thứ tự của đồ thị.
- **Lần hai** mọi target đều mới hơn prerequisite của nó, nên make không chạy gì.
- **Sau `touch util.cpp`**, chỉ `util.o` cũ hơn input. Make compile lại `util.o`, rồi link lại `app` vì `util.o` giờ mới hơn `app`. `main.o` giữ nguyên.

Make so thời gian, không so nội dung. `touch` không đổi byte nào nhưng vẫn làm make build lại. Ngược lại, công cụ giữ mtime cũ khi chép file (`tar -x`, `cp -p`, `rsync -t`) có thể đặt vào một file mới về nội dung nhưng cũ về thời gian. Nếu mtime đó cũ hơn file .o đang có, make không build lại.

### 2.3. Recipe chạy trong shell

Make chạy mỗi dòng recipe trong một shell riêng (`/bin/sh -c`). Vì vậy `cd` ở một dòng không ảnh hưởng dòng sau ([`code/recipe.sh`](code/recipe.sh)):

```bash
code/recipe.sh
# -> == make where
# -> cd /tmp
# -> pwd
# -> <work>
# -> cd /tmp && pwd
# -> /tmp
```

Muốn các lệnh dùng chung thư mục hay biến shell thì nối chúng trên một dòng bằng `&&`. Một số quy ước khác của recipe:

<div align="center">

| Cú pháp | Ý nghĩa |
|:---|:---|
| `@cmd` | Không in lệnh trước khi chạy |
| `-cmd` | Bỏ qua lỗi của dòng này |
| `$$HOME` | Biến `HOME` của shell. Thiếu một dấu đô la thì make đọc thành biến `H` của make, nối với chữ `OME` |
| `make -k` | Một recipe lỗi thì vẫn build tiếp các nhánh không phụ thuộc vào nó |
| `make -n` | Chỉ in các lệnh sẽ chạy, không chạy |

</div>

Recipe trả exit status khác 0 thì make dừng, và báo lỗi kèm tên Makefile và số dòng của lệnh lỗi.

## 3. Biến và pattern rule

Biến giúp đổi compiler hay cờ compile ở một chỗ. Make có bốn cách gán:

<div align="center">

| Toán tử | Khi nào vế phải được tính |
|:---|:---|
| `X = $(Y)` | Mỗi lần dùng `X`, nên đổi `Y` về sau cũng đổi `X` |
| `X := $(Y)` | Một lần, ngay lúc gán |
| `X ?= v` | Chỉ gán khi `X` chưa có giá trị |
| `X += v` | Nối thêm vào giá trị cũ |

</div>

Giá trị ghi trên dòng lệnh thắng giá trị trong Makefile. Ví dụ, `make CXXFLAGS=-O0` build không tối ưu mà không cần sửa file. Biến môi trường thì ngược lại, thua giá trị gán trong Makefile.

Trong recipe, make có sẵn các biến tự động (automatic variable):

<div align="center">

| Biến | Giá trị trong rule `app: main.o util.o` |
|:---|:---|
| `$@` | `app` |
| `$<` | `main.o` |
| `$^` | `main.o util.o` |

</div>

Pattern rule viết một lần cho mọi file cùng dạng. Rule `%.o: %.cpp` nói rằng `x.o` được tạo từ `x.cpp`, với `%` khớp phần tên chung. Make còn có sẵn một bộ rule ngầm (implicit rule). Ví dụ, nó biết tạo `x.o` từ `x.cpp` bằng compiler trong biến `CXX`, với cờ trong `CXXFLAGS` và `CPPFLAGS`. `make -p` in ra toàn bộ rule ngầm và biến có sẵn.

## 4. Target giả (phony target)

Target như `clean`, `all`, `install` không phải tên file. Nếu thư mục tình cờ có file tên `clean`, make thấy target đã tồn tại và không có prerequisite nào mới hơn. Recipe không chạy:

```bash
code/recipe.sh
# -> == a file named clean exists
# -> make: 'clean' is up to date.
# -> == after adding .PHONY: clean
# -> rm -f *.o
```

Dòng `.PHONY: clean` báo cho make biết `clean` không phải file. Target giả luôn bị coi là cũ, nên recipe của nó chạy mỗi lần được gọi. Hệ quả là file target nào có prerequisite là target giả cũng luôn bị build lại.

CMake dùng target giả rất nhiều. Trong Makefile của MDD, mỗi tên target như `mdd` hay `npm` đều là target giả (mục 7.1).

## 5. Phụ thuộc vào header

Make không đọc `#include`. Trong Makefile ở mục 2.1, `main.o` chỉ phụ thuộc `main.cpp`, dù `main.cpp` include `util.h`. Sửa hằng `version` trong `util.h` cho thấy hậu quả:

```bash
code/rebuild.sh
# -> == Makefile: set version = 2 in util.h
# -> make: 'app' is up to date.
# -> version 1, 2 + 3 = 5
```

> Đây là lỗi nguy hiểm nhất của make: không có thông báo nào, và chương trình vẫn chạy bằng giá trị cũ.

Cách sửa là để compiler ghi ra danh sách header, vì compiler biết chính xác file nào đã được include. [`code/basic/Makefile.mmd`](code/basic/Makefile.mmd) thêm hai cờ của GCC và một dòng `-include`:

```bash
CXX = g++
CXXFLAGS = -O2 -MMD -MP
OBJS = main.o util.o

app: $(OBJS)
	$(CXX) -o $@ $^

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $<

clean:
	rm -f app *.o *.d

-include $(OBJS:.o=.d)
```

- **`-MMD`**: trong lúc compile `main.cpp`, GCC ghi thêm file `main.d` chứa rule `main.o: main.cpp util.h`. Header hệ thống bị bỏ qua. Cờ `-MD` thì giữ cả header hệ thống.
- **`-MP`**: thêm một rule rỗng cho mỗi header, như `util.h:`.
- **`-include`**: đọc các file `.d` như một phần của Makefile. Dấu `-` cho phép file `.d` chưa tồn tại ở lần build đầu.

Từ lần build thứ hai, sửa `util.h` làm cả hai file .o được compile lại:

```bash
code/rebuild.sh
# -> == Makefile.mmd (-MMD -MP): first build
# -> ...
# -> main.o: main.cpp util.h
# -> util.h:
# -> == Makefile.mmd: set version = 2 in util.h
# -> g++ -O2 -MMD -MP -c main.cpp
# -> g++ -O2 -MMD -MP -c util.cpp
# -> g++ -o app main.o util.o
# -> version 2, 2 + 3 = 5
# -> == Makefile.mmd: rename util.h to util2.h
# -> g++ -O2 -MMD -MP -c main.cpp
# -> g++ -O2 -MMD -MP -c util.cpp
# -> g++ -o app main.o util.o
# -> == same rename, built with -MMD but without -MP
# -> make: *** No rule to make target 'util.h', needed by 'main.o'.  Stop.
```

Rule rỗng của `-MP` có tác dụng khi header bị xóa hay đổi tên. File `main.d` cũ vẫn ghi `main.o` cần `util.h`. Có rule rỗng `util.h:`, make coi header đã biến mất như vừa được cập nhật. Nó compile lại `main.o` và ghi ra `main.d` mới. Không có rule đó, make không biết cách tạo `util.h` nên dừng.

## 6. Build song song

### 6.1. Cờ `-j`

`make -jN` chạy tối đa N recipe cùng lúc, miễn là prerequisite của chúng đã xong. [`code/jobs.sh`](code/jobs.sh) compile 16 file độc lập, mỗi file mất khoảng 1.9 giây:

<div align="center">

| Lệnh | Thời gian (s) |
|:---|---:|
| `make -j1` | 30.03 |
| `make -j2` | 16.10 |
| `make -j4` | 9.62 |
| `make -j8` | 6.32 |
| `make -j16` | 4.19 |

</div>

Từ `-j1` lên `-j2`, thời gian giảm gần một nửa. Lên cao hơn thì lợi ích nhỏ dần, vì các lệnh compile tranh nhau CPU và bộ nhớ, và các luồng CPU không mạnh như nhau. `-j` không kèm số thì không giới hạn job, và một project C++ lớn có thể hết RAM.

Output của các lệnh chạy song song đan xen vào nhau. Cờ `-O` (`--output-sync`) gom output của mỗi target thành một khối, in ra khi target đó xong.

### 6.2. Phụ thuộc thiếu khi chạy song song

Thiếu một cạnh trong đồ thị có thể không lộ ra với `-j1`. Trong [`code/race/Makefile`](code/race/Makefile), `main.cpp` include `gen.h`, một file do rule khác sinh ra. Nhưng rule của `main.o` không ghi `gen.h`:

```bash
app: gen.h main.o
	g++ -o $@ main.o

gen.h:
	sleep 1
	echo "constexpr int answer = 42;" > gen.h

main.o: main.cpp
	g++ -c main.cpp
```

```bash
code/race.sh
# -> == make -j1
# -> sleep 1
# -> echo "constexpr int answer = 42;" > gen.h
# -> g++ -c main.cpp
# -> g++ -o app main.o
# -> answer 42
# -> == make -j4
# -> sleep 1
# -> g++ -c main.cpp
# -> main.cpp:2:10: fatal error: gen.h: No such file or directory
# -> make: *** [Makefile:9: main.o] Error 1
```

Với `-j1`, make xử lý prerequisite của `app` lần lượt từ trái sang phải, nên `gen.h` tình cờ có trước khi compile `main.o`. Với `-j4`, hai việc chạy cùng lúc và lệnh compile thất bại. Cách sửa đúng là ghi cạnh còn thiếu: `main.o: main.cpp gen.h`.

> Build qua được với `-j1` không chứng minh Makefile đúng. Thứ tự từ trái sang phải chỉ che đi cạnh còn thiếu.

### 6.3. Make gọi make

Một recipe có thể chạy một make khác (recursive make), ví dụ để build một thư mục con. Khi đó phải viết `$(MAKE)` thay vì `make`:

- `$(MAKE)` mang đúng tên lệnh đã chạy make cha.
- Make cha truyền các cờ của nó cho make con qua biến môi trường `MAKEFLAGS`.
- Dòng có `$(MAKE)` được coi là recursive. Make con được dùng chung các slot `-j` của make cha qua jobserver, cơ chế ở [named_pipe.md, mục 4.2](../../../multithread/process/ipc/pipe/types/named_pipe/named_pipe.md#42-chia-slot-chạy-song-song-gnu-make-jobserver).

[`code/jobs/Makefile.top`](code/jobs/Makefile.top) gọi cùng một make con theo hai cách. Make con có 8 việc độc lập, mỗi việc 1 giây:

```bash
code/jobs.sh
# -> make -C sub
# -> good: 1.01 s
# -> make -C sub
# -> make[1]: warning: jobserver unavailable: using -j1.  Add '+' to parent make rule.
# -> bad: 8.02 s
```

Dòng `$(MAKE) -C sub` chia 8 slot cho make con, nên 8 việc xong trong 1 giây. Dòng `make -C sub` không được coi là recursive. Make cha không cho nó dùng jobserver, và make con lùi về `-j1`. Dấu `+` ở đầu dòng cũng đánh dấu một dòng là recursive.

## 7. Ứng dụng trong MDD

[`build_linux.sh`](../cmake/code/mdd/scripts/Helper/build_linux.sh#L200-L210) chạy `cmake` trong `build-x64/` để sinh Makefile. Sau đó script gọi make bốn lần: `make -j 8`, `make -j 8 localization`, `make -j 8 npm` và `make -j 8 vpack` ([dòng 217-324](../cmake/code/mdd/scripts/Helper/build_linux.sh#L217-L324)). Cách CMake mô tả các target nằm ở [cmake.md](../cmake/cmake.md). Mục này xem phía make.

### 7.1. Ba tầng Makefile

**Bài toán.** MDD có 7 target C/C++ phụ thuộc nhau, trong đó 3 target là project CMake riêng. Gõ `make` thì phải build hết, đúng thứ tự. Gõ `make mdd` thì chỉ build `mdd` và những gì nó cần.

**Cách làm.** CMake chia Makefile thành ba tầng. Tầng trên gọi tầng dưới bằng `$(MAKE)`, đúng như mục 6.3:

<p align="center">
  <img src="images/cmake_makefiles.svg" alt="Ba tầng Makefile CMake sinh ra: Makefile gọi CMakeFiles/Makefile2, Makefile2 gọi build.make của từng target">
</p>

<div align="center">

| File | Vai trò |
|:---|:---|
| `Makefile` | Cổng vào. Mỗi tên target là một target giả gọi sang `Makefile2` |
| `CMakeFiles/Makefile2` | Cạnh giữa các target, và lệnh gọi `build.make` của từng target |
| `CMakeFiles/<target>.dir/build.make` | Rule cho từng file .o và lệnh link |

</div>

Trong `Makefile2`, rule của `mdd` phụ thuộc vào ba target khác. Recipe gọi `build.make` của `mdd` hai lần, một lần để quét phụ thuộc, một lần để build:

```bash
CMakeFiles/mdd.dir/all: CMakeFiles/yaml-cpp.dir/all
CMakeFiles/mdd.dir/all: CMakeFiles/mdd-hwid.dir/all
CMakeFiles/mdd.dir/all: CMakeFiles/MDProxy.dir/all
	$(MAKE) $(MAKESILENT) -f CMakeFiles/mdd.dir/build.make CMakeFiles/mdd.dir/depend
	$(MAKE) $(MAKESILENT) -f CMakeFiles/mdd.dir/build.make CMakeFiles/mdd.dir/build
```

Ở tầng trên cùng, `make mdd` đi qua target `cmake_check_build_system` trước khi vào `Makefile2`. Bước đó chạy lại CMake nếu `CMakeLists.txt` đã đổi (mục 2 của [cmake.md](../cmake/cmake.md)). Target `mdd/fast` thì đi thẳng vào `build.make` của `mdd`, bỏ qua cả bước kiểm tra lẫn các target `mdd` phụ thuộc. Chỉ dùng nó khi biết chắc các target kia đã mới.

### 7.2. Header dùng chung giữa mdd và mdproxy

**Bài toán.** `mdd` và `mdproxy` cùng include header trong `xplat`, như `json11.hpp`. Sửa một header phải compile lại mọi file .o có include nó, ở cả hai target. Không ai viết tay được danh sách đó cho 306 file .o của `mdd`.

**Cách làm.** CMake làm đúng như mục 5. Đây là rule của một file .o trong `CMakeFiles/mdd.dir/build.make`, đã bỏ dòng in tiến độ:

```bash
CMakeFiles/mdd.dir/mdd-drive-backend/Engine.cpp.o: CMakeFiles/mdd.dir/flags.make
CMakeFiles/mdd.dir/mdd-drive-backend/Engine.cpp.o: ../mdd-drive-backend/Engine.cpp
CMakeFiles/mdd.dir/mdd-drive-backend/Engine.cpp.o: CMakeFiles/mdd.dir/compiler_depend.ts
	/usr/bin/c++ $(CXX_DEFINES) $(CXX_INCLUDES) $(CXX_FLAGS) -MD -MT CMakeFiles/mdd.dir/mdd-drive-backend/Engine.cpp.o -MF CMakeFiles/mdd.dir/mdd-drive-backend/Engine.cpp.o.d -o CMakeFiles/mdd.dir/mdd-drive-backend/Engine.cpp.o -c /opt/Metadefender/mdd-drive-backend/Engine.cpp
```

- **`-MD -MF Engine.cpp.o.d`**: GCC ghi danh sách header vào file `.d` cạnh file .o. Đây là `-MD`, nên header hệ thống cũng có mặt.
- **`compiler_depend.make`**: CMake gom mọi file `.d` của một target vào file này, và `build.make` include nó. File của `mdd` dài 158243 dòng. Riêng rule của `CmdLineTools.cpp.o` đã dài 1468 dòng, liệt kê `json11.hpp`, `/usr/include/c++/11/string` và các header khác.
- **`flags.make`**: chứa `CXX_FLAGS` và `CXX_INCLUDES`, và là prerequisite của mọi file .o trong target. CMake chỉ ghi lại file này khi nội dung đổi. Bật `QA_BUILD` thêm `-DQA_BUILD` vào `CXX_FLAGS`, nên cả 306 file .o của `mdd` được compile lại.

### 7.3. Thứ tự giữa các target với `-j 8`

**Bài toán.** Docker build chạy `make -j 8`. Muốn 8 slot luôn bận thì file .o nào sẵn sàng phải được compile ngay.

**Cách làm.** Trong một target, các file .o không phụ thuộc nhau, nên make compile 8 file cùng lúc. Giữa các target thì khác. Mỗi cạnh trong `Makefile2` (mục 7.1) bắt target phía sau chờ target phía trước xong hẳn, kể cả bước link. Các cạnh này đến từ `add_dependencies()` trong `CMakeLists.txt`:

<div align="center">

| Target | Số file .o | Chờ target |
|:---|---:|:---|
| `json11`, `yaml-cpp`, `mdd-hwid` | build riêng | không |
| `mdd-engine-launch` | 1 | không |
| `MDProxy` | 29 | `json11`, `yaml-cpp` |
| `wsclient` | 13 | `yaml-cpp`, `mdd-hwid`, `MDProxy` |
| `mdd` | 306 | `yaml-cpp`, `mdd-hwid`, `MDProxy` |

</div>

Vậy 306 file .o của `mdd` chỉ bắt đầu compile khi `mdproxy` đã link xong, kể cả khi còn slot trống. [`code/target_order/run.sh`](code/target_order/run.sh) đo hiện tượng này với hai target. Mỗi target có 4 file .o, mỗi lần compile kéo dài 1 giây:

<div align="center">

| Cấu hình | Tổng (s) | File .o của `first` bắt đầu (s) | File .o của `second` bắt đầu (s) |
|:---|---:|---:|---:|
| Không có `add_dependencies` | 1.08 | 0.00 | 0.00 |
| `add_dependencies(second first)` | 2.15 | 0.00 | 1.07 |

</div>

Ba target `json11`, `yaml-cpp` và `mdd-hwid` là ExternalProject, mỗi target chạy một lần configure và build riêng. Bước build của `json11` là `cd .../json11-build && $(MAKE)`, và hai target kia cũng vậy. Make con của chúng vì thế dùng chung 8 slot qua jobserver như mục 6.3.

`localization`, `npm` và `vpack` là target giả không thuộc `all`, nên `make` không build chúng và `build_linux.sh` phải gọi từng cái. Mỗi target chỉ có một dòng recipe, như `cd .../mdd-drive-ui && npm install && npm run build-electron-x64`. Make coi cả dòng là một job, nên `-j 8` không chia nhỏ được việc bên trong npm. Vì là target giả, chúng chạy lại từ đầu mỗi lần được gọi.

## 8. Sai lầm thường gặp

- **Recipe bắt đầu bằng dấu cách.** Make báo `missing separator` (mục 2.1).
- **Đổi thư mục bằng `cd` ở một dòng rồi chạy lệnh ở dòng sau.** Mỗi dòng là một shell riêng (mục 2.3).
- **Không khai báo phụ thuộc vào header.** Build ra bản cũ mà không báo lỗi (mục 5).
- **Dùng `-MMD` mà thiếu `-MP`.** Xóa hay đổi tên header thì build dừng (mục 5).
- **Thử Makefile bằng `-j1` rồi coi là đúng.** Cạnh thiếu chỉ lộ ra khi chạy song song (mục 6.2).
- **Gọi `make` thay vì `$(MAKE)` trong recipe.** Make con chạy `-j1` (mục 6.3).
- **Quên `.PHONY` cho `clean`, `all`, `install`.** Một file trùng tên làm recipe không chạy (mục 4).
- **Cho file target phụ thuộc vào target giả.** File đó bị build lại mỗi lần (mục 4).
- **Gọi `make -j` không kèm số.** Số job không giới hạn, compile C++ lớn có thể hết RAM (mục 6.1).
- **Bung mã nguồn bằng công cụ giữ mtime cũ.** Make không thấy file mới hơn (mục 2.2).
- **Sửa Makefile do CMake sinh ra.** Lần configure sau ghi đè mọi thay đổi. Phải sửa `CMakeLists.txt`.

## 9. Tóm tắt nhanh (cheat sheet)

- **Rule**: `target: prerequisites`, mỗi dòng recipe bắt đầu bằng TAB.
- **Khi nào build lại**: target chưa có, hoặc mtime của nó nhỏ hơn mtime của một prerequisite.
- **Recipe**: mỗi dòng một shell, nối lệnh bằng `&&`, viết `$$` cho biến shell.
- **Biến**: `=` tính lúc dùng, `:=` tính lúc gán, giá trị trên dòng lệnh thắng Makefile.
- **Biến tự động `$@`**: tên target.
- **Biến tự động `$<`**: prerequisite đầu tiên.
- **Biến tự động `$^`**: mọi prerequisite.
- **Target giả**: `.PHONY: all clean install`.
- **Header**: `-MMD -MP` và `-include $(OBJS:.o=.d)`.
- **Song song**: `-jN`, `-O` để gom output, `$(MAKE)` cho make con.
- **Gỡ lỗi**: `make -n` in lệnh mà không chạy, `make --trace` in lý do build lại từng target, `make -p` in mọi rule và biến.
- **MDD**: `make` build 7 target C/C++. `make mdd` build `mdd` và các target nó cần, còn `make mdd/fast` chỉ build `mdd`. `npm`, `vpack`, `localization` phải gọi riêng.

## 10. Nguồn tham khảo

- GNU Make manual: [Rule Syntax](https://www.gnu.org/software/make/manual/html_node/Rule-Syntax.html), [How make Processes a Makefile](https://www.gnu.org/software/make/manual/html_node/How-Make-Works.html) (target đích, thứ tự xử lý), [Recipe Execution](https://www.gnu.org/software/make/manual/html_node/Execution.html) (mỗi dòng một shell), [Phony Targets](https://www.gnu.org/software/make/manual/html_node/Phony-Targets.html), [Overriding Variables](https://www.gnu.org/software/make/manual/html_node/Overriding.html), [Automatic Variables](https://www.gnu.org/software/make/manual/html_node/Automatic-Variables.html), [Pattern Rules](https://www.gnu.org/software/make/manual/html_node/Pattern-Rules.html), [Generating Prerequisites Automatically](https://www.gnu.org/software/make/manual/html_node/Automatic-Prerequisites.html), [Parallel Execution](https://www.gnu.org/software/make/manual/html_node/Parallel.html), [Output During Parallel Execution](https://www.gnu.org/software/make/manual/html_node/Parallel-Output.html) (`-O`), [How the MAKE Variable Works](https://www.gnu.org/software/make/manual/html_node/MAKE-Variable.html).
- GCC: [Preprocessor Options](https://gcc.gnu.org/onlinedocs/gcc/Preprocessor-Options.html) (`-MD`, `-MMD`, `-MP`, `-MT`, `-MF`).
- CMake 3.22: [Unix Makefiles](https://cmake.org/cmake/help/v3.22/generator/Unix%20Makefiles.html), [`CMAKE_DEPENDS_USE_COMPILER`](https://cmake.org/cmake/help/v3.22/variable/CMAKE_DEPENDS_USE_COMPILER.html) (từ 3.20, header do compiler liệt kê).
- MDD, umbrella repo commit `b08704ac`: `scripts/Helper/build_linux.sh`, `CMakeLists.txt`. Bản chép nguyên văn nằm trong [`../cmake/code/mdd/`](../cmake/code/mdd/). Các đoạn Makefile ở mục 7 lấy từ thư mục `build-x64/` mà CMake 3.22.1 sinh ra từ commit đó.
