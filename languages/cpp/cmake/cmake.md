# CMake (Cross-platform Make)

> Note này đọc sau [make.md](../make/make.md), vì CMake không tự compile mà sinh Makefile cho make chạy. Điều đáng ngạc nhiên nhất: chạy `cmake` không tạo ra binary nào. `add_executable()` chỉ khai báo một target, `install()` chỉ ghi lại một bước chép file. Các bước đó chạy sau, khi make, `cmake --install` hay CPack được gọi.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, CMake `3.25.2`, GNU Make `4.3`, GCC `11.4`. Lab nằm trong [`code/`](code/). MDD build bằng CMake `3.22.1` trong Docker image `opswat-ubuntu:22.04`. Các file build của MDD được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/), giữ đúng đường dẫn và số dòng của bản gốc.

## 1. Ý chính cần nắm

**CMake** là công cụ sinh build system (build system generator). Từ file `CMakeLists.txt`, nó viết ra Makefile, file Ninja hay project Visual Studio, rồi để công cụ đó build.

> CMake chạy theo pha. Configure chạy script `CMakeLists.txt` và sinh file build, make lo phần build, còn install và đóng gói là hai lệnh riêng. Mỗi lệnh CMake chỉ có tác dụng ở đúng pha của nó.

Ba điều quan trọng nhất:

- **Là gì**: một ngôn ngữ script để mô tả target (chương trình, thư viện), cách cài và cách đóng gói, cùng chương trình `cmake` dịch mô tả đó sang build system thật.
- **Để làm gì**: viết mô tả một lần rồi build với nhiều compiler và nền tảng. CMake tự lo cờ compile, phụ thuộc vào header và thứ tự giữa các target. MDD dùng nó để build các chương trình C/C++ của drive và đóng gói `ometadefender-drive-<version>-Linux.deb` (mục 8).
- **Vì sao phải hiểu kỹ**: nhiều lỗi build đến từ nhầm pha (mục 2) hoặc từ cache giữ giá trị cũ (mục 4). Hiểu `install()` và CPack mới biết gói `.deb` chứa gì và vì sao (mục 7).

## 2. Các pha

Một lần build bằng CMake đi qua năm pha. Hình dưới cho thấy mỗi pha sinh ra file gì:

<p align="center">
  <img src="images/phases.svg" alt="Các pha của CMake: configure và generate sinh thư mục build, make sinh binary, cmake --install chép vào thư mục cài đặt, cpack cài vào staging rồi nén thành gói .deb">
</p>

<div align="center">

| Pha | Lệnh | Việc làm | Lệnh CMake có tác dụng |
|:---|:---|:---|:---|
| Configure | `cmake -S . -B build` | Chạy `CMakeLists.txt` từ trên xuống. Ghi `CMakeCache.txt`, và `CPackConfig.cmake` nếu có `include(CPack)` | `option`, `set`, `find_package`, `execute_process`, `file(READ)`, `configure_file`, `include(CPack)` |
| Generate | Cùng lệnh trên | Viết `Makefile` và `cmake_install.cmake` | Không có lệnh riêng |
| Build | `make` hoặc `cmake --build build` | Compile, link, chạy lệnh tùy biến | `add_executable`, `add_library`, `add_custom_command`, `add_custom_target` |
| Install | `cmake --install build` | Chép file theo các lệnh `install()` | `install` |
| Package | `cpack -G DEB` | Chạy lại install vào thư mục staging, rồi nén | Các biến `CPACK_*` |

</div>

[`code/phases/run.sh`](code/phases/run.sh) chạy từng pha với một project gồm thư viện tĩnh `util` và chương trình `app`:

```bash
code/phases/run.sh
# -> == configure: cmake -S . -B build
# -> -- The CXX compiler identification is GNU 11.4.0
# -> ...
# -> -- configure: reading CMakeLists.txt
# -> -- Configuring done
# -> -- Generating done
# -> == build/ after configure
# -> CMakeCache.txt
# -> CMakeFiles
# -> cmake_install.cmake
# -> Makefile
# -> ls: cannot access '<work>/build/app': No such file or directory
# -> == build: make
# -> [ 25%] Building CXX object CMakeFiles/util.dir/util.cpp.o
# -> [ 50%] Linking CXX static library libutil.a
# -> [ 75%] Building CXX object CMakeFiles/app.dir/main.cpp.o
# -> [100%] Linking CXX executable app
# -> == install rule recorded in cmake_install.cmake
# ->   file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/bin" TYPE EXECUTABLE FILES "<work>/build/app")
# -> == install: DESTDIR=stage cmake --install build --prefix /opt/demo
# -> -- Installing: <work>/stage/opt/demo/bin/app
```

- **Configure** chạy hết `CMakeLists.txt`, kể cả lệnh `message()`, nhưng chưa compile gì. Sau pha này chưa có `app`.
- **Generate** dịch lệnh `install(TARGETS app DESTINATION bin)` thành một dòng `file(INSTALL ...)` trong `cmake_install.cmake`. Dòng đó chỉ chạy ở pha install.
- **Install** đặt file dưới `CMAKE_INSTALL_PREFIX`, ở đây là `/opt/demo`. Biến môi trường `DESTDIR` thêm một thư mục gốc phía trước, nên có thể cài thử mà không đụng vào `/opt` thật.

Configure chạy trên máy build. Lệnh như `file(READ)` hay `execute_process()` đọc trạng thái của máy build lúc configure, không phải của máy sẽ chạy chương trình. Ví dụ, MDD đọc `/etc/issue` để chọn một cờ compile ([`CMakeLists.txt`, dòng 272-280](code/mdd/CMakeLists.txt#L272-L280)). Giá trị đọc được là distro của container build.

Mọi file sinh ra nằm trong thư mục build, tách khỏi mã nguồn (out-of-source build). Xóa thư mục build là bắt đầu lại từ đầu. Makefile sinh ra cũng tự chạy lại configure khi `CMakeLists.txt` đổi:

```bash
code/phases/run.sh
# -> == touch CMakeLists.txt, then make
# -> -- configure: reading CMakeLists.txt
# -> -- Configuring done
# -> -- Generating done
# -> [ 50%] Built target util
# -> [100%] Built target app
```

Việc kiểm tra này là target `cmake_check_build_system` ở [make.md, mục 7.1](../make/make.md#71-ba-tầng-makefile).

## 3. Target

### 3.1. Khai báo target

`add_executable(app main.cpp)` khai báo một chương trình, `add_library(util STATIC util.cpp)` khai báo một thư viện. Mỗi target có các thuộc tính (property) riêng, như tên file ra, cờ link hay thư mục include. Với generator Makefile, mỗi target có một thư mục `CMakeFiles/<target>.dir/` chứa `build.make` riêng.

MDD đặt thuộc tính theo từng target:

- Target `MDProxy` ra file `mdproxy` nhờ thuộc tính `OUTPUT_NAME` ([dòng 208](code/mdd/CMakeLists.txt#L208)).
- `mdd-engine-launch` link tĩnh hoàn toàn nhờ `LINK_FLAGS "-static"` ([dòng 243](code/mdd/CMakeLists.txt#L243)).

### 3.2. Phụ thuộc giữa các target

`target_link_libraries(app PRIVATE util)` làm ba việc. Nó link `libutil.a` vào `app`, build `util` trước `app`, và truyền các yêu cầu dùng (usage requirement) của `util` sang `app`. Thư mục include là một yêu cầu dùng. Lab khai báo `target_include_directories(util PUBLIC include)`, và `flags.make` của `app` có luôn thư mục đó:

```bash
code/phases/run.sh
# -> == flags.make of app (include dir comes from util)
# -> CXX_INCLUDES = -I<src>/include
```

Từ khóa đi kèm quyết định yêu cầu dùng đi tới đâu:

<div align="center">

| Từ khóa | Target khai báo dùng | Target link tới nó dùng |
|:---|:---:|:---:|
| `PRIVATE` | Có | Không |
| `PUBLIC` | Có | Có |
| `INTERFACE` | Không | Có |

</div>

`add_dependencies(a b)` chỉ đặt thứ tự: build `b` xong rồi mới build `a`. Nó không link gì. Với generator Makefile, cạnh này bắt cả target `a` chờ `b` link xong ([make.md, mục 7.3](../make/make.md#73-thứ-tự-giữa-các-target-với--j-8)).

MDD viết theo kiểu cũ hơn. `include_directories()` áp thư mục include cho mọi target tạo sau đó trong cùng thư mục. `target_link_libraries()` nhận đường dẫn file `.a` gom trong biến `LIB_LIST` ([dòng 129](code/mdd/CMakeLists.txt#L129)). Đường dẫn file không phải target, nên CMake không biết phải chạy `json11` trước. Vì vậy MDD tự thêm `add_dependencies()` cho từng chương trình ([dòng 220](code/mdd/CMakeLists.txt#L220), [238](code/mdd/CMakeLists.txt#L238), [296](code/mdd/CMakeLists.txt#L296)).

### 3.3. `include()` và `add_subdirectory()`

File gốc của MDD lấy danh sách file của backend bằng `include(mdd-drive-backend/CMakeLists.txt)` ([dòng 247](code/mdd/CMakeLists.txt#L247)). Hai cách nạp một file CMake khác nhau như sau:

<div align="center">

| Điểm so sánh | `include(file)` | `add_subdirectory(dir)` |
|:---|:---|:---|
| Phạm vi biến | Dùng chung với file gọi | Phạm vi con, biến set bên trong không ra ngoài |
| `CMAKE_CURRENT_SOURCE_DIR` | Vẫn là thư mục của file gọi | Thư mục con |
| Thư mục build | Không tạo thêm | Tạo thư mục build con |

</div>

Nhờ `include()`, biến `MDD_BACKEND_SOURCES` set trong file backend có mặt ở file gốc. Nhưng `CMAKE_CURRENT_SOURCE_DIR` vẫn là thư mục gốc. Vì vậy file backend viết mọi đường dẫn bằng `CMAKE_CURRENT_LIST_DIR`, tức thư mục của chính file đang chạy, tất cả 153 lần ([`mdd-drive-backend/CMakeLists.txt`](code/mdd/mdd-drive-backend/CMakeLists.txt#L1-L3)).

## 4. Biến và cache

### 4.1. Biến thường và biến cache

CMake có hai loại biến:

- **Biến thường** do `set(X value)` tạo, sống trong phạm vi thư mục hoặc hàm, và mất khi configure xong.
- **Biến cache** nằm trong `CMakeCache.txt` và còn qua các lần configure. `option()`, `set(X value CACHE ...)` và `-DX=value` trên dòng lệnh đều tạo biến cache.

Hai biến trùng tên thì biến thường che biến cache. [`code/cache/run.sh`](code/cache/run.sh) configure ba lần trên cùng thư mục build:

```bash
code/cache/run.sh
# -> == cmake -S . -B build -DQA_BUILD=ON -DRUN_TESTS=ON
# -> -- QA_BUILD = ON
# -> -- RUN_TESTS = ON
# -> == cmake -S . -B build
# -> -- QA_BUILD = ON
# -> -- RUN_TESTS = OFF
# -> == cmake -S . -B build -DQA_BUILD=OFF
# -> -- QA_BUILD = OFF
# -> -- RUN_TESTS = OFF
```

- `QA_BUILD` vẫn bật ở lần hai, dù lệnh không có `-D`. `option()` không ghi đè giá trị đã có trong cache.
- `RUN_TESTS` về `OFF` vì project gọi `unset(RUN_TESTS CACHE)` ngay sau khi dùng. Muốn bật thì mỗi lần configure phải truyền lại `-D`.

> Một thư mục build nhớ mọi `-D` đã từng truyền. Muốn tắt thì truyền giá trị mới, hoặc xóa `CMakeCache.txt`.

MDD dùng cả hai kiểu:

- `QA_BUILD` là `option()` thường ([dòng 54](code/mdd/CMakeLists.txt#L54)). Thư mục build nào đã configure với `-DQA_BUILD:BOOL=ON` thì giữ giá trị đó. Mọi lần build sau trong đó đều ra bản QA, cho tới khi truyền `-DQA_BUILD=OFF`.
- `MDD_TEST`, `CPPCHECK_EXE` và `VALGRIND_EXE` bị `unset(... CACHE)` sau khi dùng ([dòng 433](code/mdd/CMakeLists.txt#L433)). Vì thế `build_linux.sh` truyền lại `-DMDD_TEST:BOOL=ON` mỗi lần build unit test ([dòng 203](code/mdd/scripts/Helper/build_linux.sh#L203)).

### 4.2. Kiểu build và cờ compile

Với generator Makefile, `CMAKE_BUILD_TYPE` chọn bộ cờ. `Release` dùng `CMAKE_CXX_FLAGS_RELEASE`, mặc định là `-O3 -DNDEBUG`. MDD đặt `Release` khi biến này trống ([dòng 72-74](code/mdd/CMakeLists.txt#L72-L74)), rồi nối thêm cờ của mình ([dòng 61-64](code/mdd/CMakeLists.txt#L61-L64)). Kết quả nằm trong `flags.make` của `mdd`:

```bash
CXX_FLAGS = -O3 -DNDEBUG -std=c++17 -w -g -O3 -DQA_BUILD -std=c++17
```

<div align="center">

| Phần | Nguồn |
|:---|:---|
| `-O3 -DNDEBUG` | Giá trị mặc định của `CMAKE_CXX_FLAGS_RELEASE` |
| `-std=c++17 -w -g -O3` | MDD nối thêm, dòng 61 |
| `-DQA_BUILD` | `QA_BUILD` đang bật, dòng 63 |
| `-std=c++17` ở cuối | `set(CMAKE_CXX_STANDARD 17)`, dòng 50 |

</div>

`CMAKE_BUILD_TYPE` của MDD là biến thường che biến cache cùng tên (mục 4.1). Trong `CMakeCache.txt`, giá trị vẫn trống, còn cờ thì là cờ `Release`.

### 4.3. Thư mục build và `CMAKE_BINARY_DIR`

CMake đặt `CMAKE_BINARY_DIR` là thư mục build gốc. MDD gán lại nó thành `build-x64/Release` để binary ra trong `Release/` ([dòng 76-83](code/mdd/CMakeLists.txt#L76-L83)). Phép gán chỉ đổi giá trị biến, không đổi thư mục build mà CMake thật sự dùng. [`code/bindir/run.sh`](code/bindir/run.sh) cho thấy hệ quả:

```bash
code/bindir/run.sh
# -> == MOVE=OFF
# ->   app:               ./app
# ->   CPackConfig.cmake: ./CPackConfig.cmake
# ->   package rule in ./Makefile: 1
# -> == MOVE=ON
# ->   app:               ./Release/app
# ->   CPackConfig.cmake: ./Release/CPackConfig.cmake
# ->   package rule in ./Makefile: 0
```

- `CPackConfig.cmake` đi theo biến, nên nằm trong `Release/`. Makefile gốc vì thế không có target `package`, và `build_linux.sh` phải vào `Release/` rồi gọi `cpack` trực tiếp ([dòng 334-336](code/mdd/scripts/Helper/build_linux.sh#L334-L336)).
- ExternalProject vẫn dùng thư mục build thật. MDD chép `mdklicense` từ `${CMAKE_BINARY_DIR}/../mdd-hwid-prefix/...`, với `/..` để ra khỏi `Release/` ([dòng 162-167](code/mdd/CMakeLists.txt#L162-L167)).

## 5. Lệnh tùy biến

CMake có ba cách chạy một lệnh bất kỳ trong lúc build:

<div align="center">

| Lệnh | Chạy khi | Hợp với |
|:---|:---|:---|
| `add_custom_command(OUTPUT f ...)` | `f` chưa có hoặc cũ hơn `DEPENDS`, và có target cần `f` | Sinh file từ file khác |
| `add_custom_command(TARGET t POST_BUILD ...)` | Mỗi lần `t` vừa link xong | Chép hay xử lý binary vừa build |
| `add_custom_target(n ...)` | Mỗi lần `n` được gọi. Có `ALL` thì mỗi lần `make` | Việc chạy theo yêu cầu, như build UI bằng npm |

</div>

[`code/custom/run.sh`](code/custom/run.sh) có đủ ba loại. `answer.h` sinh từ `answer.txt`, `app` có lệnh `POST_BUILD`, `stamp` là custom target có `ALL`, còn `docs` thì không:

```bash
code/custom/run.sh
# -> == make
# -> [ 33%] generating answer.h
# -> [ 66%] Building CXX object CMakeFiles/app.dir/main.cpp.o
# -> [100%] Linking CXX executable app
# -> post-build copy
# -> stamp: running
# -> == make again
# -> [100%] Built target app
# -> stamp: running
# -> == make docs
# -> docs: running
# -> == answer.txt changed to 7
# -> [ 33%] generating answer.h
# -> [ 66%] Building CXX object CMakeFiles/app.dir/main.cpp.o
# -> [100%] Linking CXX executable app
# -> post-build copy
# -> stamp: running
```

- `answer.h` chỉ sinh lại khi `answer.txt` đổi. Lệnh này thành một rule thường của make, có output và input rõ ràng.
- `stamp` chạy ở mọi lần `make`, kể cả khi không có gì đổi. Custom target không có file output, nên make luôn coi nó là cũ, như target giả ở [make.md, mục 4](../make/make.md#4-target-giả-phony-target).
- `docs` không có `ALL`, nên chỉ chạy khi gọi `make docs`.
- Lệnh `POST_BUILD` chạy sau mỗi lần `app` được link lại.

> Việc sinh ra một file mà target khác cần thì dùng `add_custom_command(OUTPUT)`. Custom target chạy lại mỗi lần, và không cho make biết nó sinh ra file nào.

## 6. ExternalProject

`ExternalProject_Add()` build một project CMake khác như một bước trong build hiện tại. Nó tạo ra một target. Lúc build, target đó chạy lần lượt các bước mkdir, download, update, patch, configure, build và install của project kia. Project kia có thư mục build và cache riêng. Project chính không thấy target bên trong nó, chỉ biết đường dẫn file mà nó sẽ cài ra.

[`code/external/run.sh`](code/external/run.sh) build thư viện `mini` theo cách đó rồi link vào `app`:

```bash
code/external/run.sh
# -> == make
# -> [ 50%] Performing configure step for 'mini'
# -> [ 60%] Performing build step for 'mini'
# -> [100%] Linking CXX static library libmini.a
# -> [ 70%] Performing install step for 'mini'
# -> [ 80%] Completed 'mini'
# -> [100%] Linking CXX executable app
# -> mini 1
# -> == stamp files
# -> mini-build
# -> mini-configure
# -> ...
# -> == mini.cpp changed to return 2, make
# -> mini 1
# -> == remove the build stamp, make
# -> [ 10%] Performing build step for 'mini'
# -> [100%] Linking CXX static library libmini.a
# -> [ 20%] Performing install step for 'mini'
# -> [ 30%] Completed 'mini'
# -> [ 90%] Linking CXX executable app
# -> mini 2
```

- **Stamp.** Mỗi bước xong thì để lại một file stamp. Lần build sau, bước nào đã có stamp thì bị bỏ qua.
- **Mã nguồn không được theo dõi.** Sửa `mini.cpp` rồi `make`, `app` vẫn in `mini 1`.
- **Cách build lại.** Xóa stamp `mini-build` làm bước build chạy lại. Tùy chọn `BUILD_ALWAYS ON` thì chạy bước build ở mọi lần `make`, và make con của `mini` tự chọn file cần compile lại.

`add_subdirectory()` thì đưa project con vào cùng một build: target của nó thấy được, và make theo dõi mã nguồn của nó. ExternalProject hợp khi project con cần cờ hay toolchain riêng, hoặc không viết bằng CMake.

## 7. install() và CPack

### 7.1. Lệnh install()

`install()` có bốn dạng chính:

<div align="center">

| Dạng | Dùng cho |
|:---|:---|
| `install(TARGETS t ...)` | Target của chính project |
| `install(PROGRAMS f ...)` | File chạy được bất kỳ, cài với quyền thực thi |
| `install(FILES f ...)` | File thường |
| `install(DIRECTORY d ...)` | Cả một thư mục |

</div>

`DESTINATION` là đường dẫn tương đối thì nằm dưới `CMAKE_INSTALL_PREFIX`, mặc định là `/usr/local`. Có hai chi tiết đáng nhớ.

**RPATH.** Binary trong cây build mang RUNPATH trỏ vào thư mục chứa các thư viện lúc link. `install(TARGETS)` sửa RUNPATH khi cài, còn `install(PROGRAMS)` chép file y nguyên. [`code/rpath/run.sh`](code/rpath/run.sh) link `app` với `libext.so` bằng đường dẫn đầy đủ, và thêm cờ `-Wl,-rpath -Wl,$ORIGIN` giống MDD:

```bash
code/rpath/run.sh
# -> build/app                      [$ORIGIN:<work>/src/vendor:]
# -> stage/opt/demo/by_targets/app  [$ORIGIN]
# -> stage/opt/demo/by_programs/app [$ORIGIN:<work>/src/vendor:]
# -> == run the installed copy with libext.so.1 next to it
# -> ext 42
```

Trong RUNPATH, `$ORIGIN` là thư mục chứa binary lúc chạy ([`ld.so(8)`](https://man7.org/linux/man-pages/man8/ld.so.8.html)). Loader tìm thấy `libext.so.1` ngay cạnh binary, nên chương trình chạy được dù cài ở đâu.

**Thư mục là symlink.** `install(DIRECTORY d DESTINATION x)` cài thư mục `d` thành `x/d`. Viết `d/`, có dấu `/` ở cuối, thì cài nội dung của `d` vào `x`. Khi `d` là symlink, cả hai cách đều cài symlink chứ không cài file ([`code/package/CMakeLists.txt`](code/package/CMakeLists.txt)):

```bash
code/package/run.sh
# -> == files in the .deb
# -> ...
# -> lrwxrwxrwx ./opt/demo/link_plain/updates -> packages/mdd
# -> lrwxrwxrwx ./opt/demo/link_slash -> packages/mdd
# -> drwxr-xr-x ./opt/demo/real_slash/
# -> -rw-r--r-- ./opt/demo/real_slash/gdb.deb
# -> -rw-r--r-- ./opt/demo/real_slash/netplan.deb
```

Symlink tương đối `packages/mdd` không còn trỏ đúng chỗ khi nằm trong gói. Muốn cài file thật, phân giải symlink bằng `get_filename_component(... REALPATH)` rồi thêm dấu `/`, như dòng `real_slash`.

### 7.2. CPack

`include(CPack)` ghi các biến `CPACK_*` ra file `CPackConfig.cmake` ngay khi dòng đó chạy, ở pha configure. Biến `CPACK_*` gán sau dòng này không vào được file ([`code/cpack_order/run.sh`](code/cpack_order/run.sh)):

```bash
code/cpack_order/run.sh
# -> -- after include(CPack): 9.9.9
# -> set(CPACK_PACKAGE_VERSION "1.0.0")
```

Vì vậy `include(CPack)` luôn đứng sau mọi biến `CPACK_*`, như ở cuối `CMakeLists.txt` của MDD ([dòng 604](code/mdd/CMakeLists.txt#L604)). Sau đó `cpack -G DEB` làm ba việc:

1. Chạy lại mọi lệnh `install()` vào thư mục staging `_CPack_Packages/<hệ>/<generator>/<tên gói>/`, với prefix là `CPACK_PACKAGING_INSTALL_PREFIX`.
2. Chạy các script trong `CPACK_PRE_BUILD_SCRIPTS` (từ CMake 3.19), lúc staging đã đủ file nhưng gói chưa được ghi.
3. Ghi `control` và `md5sums`, nén, rồi đóng thành `<tên>-<version>-<hệ>.deb`.

```bash
code/package/run.sh
# -> == cpack -G DEB
# -> CPack: Create package using DEB
# -> CPack: Install projects
# -> CPack: - Install project: package []
# -> CPack: Create package
# -> -- CPACK_DEBIAN_PACKAGE_DEPENDS not set, the package will have no dependencies.
# -> CPack: - package: <work>/build/demo-1.2.3-Linux.deb generated.
# -> == staging directory
# -> control
# -> control.tar.gz
# -> data.tar.gz
# -> debian-binary
# -> md5sums
# -> opt
# -> == members of the .deb
# -> debian-binary
# -> control.tar.gz
# -> data.tar.gz
```

Gói `.deb` là một archive `ar` gồm ba file ([`deb(5)`](https://man7.org/linux/man-pages/man5/deb.5.html)). `data.tar.gz` là cây file trong staging, còn `control.tar.gz` là metadata. Gói không có script cài đặt như `postinst` hay `prerm`, trừ khi khai báo `CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA`.

## 8. Ứng dụng trong MDD

`build_linux.sh` gọi CMake một lần, make bốn lần, rồi CPack ([make.md, mục 7](../make/make.md#7-ứng-dụng-trong-mdd)). Các mục dưới xem `CMakeLists.txt` của MDD giải quyết từng bài toán ra sao.

### 8.1. Binary chạy được trong thư mục cài đặt

**Bài toán.** Gói cài các chương trình vào `/opt/ometadefender-drive/`, cạnh thư viện OESIS như `libwaapi.so.4`. Thư mục này không nằm trong đường tìm thư viện mặc định của loader, mà `mdproxy` cần `libwaapi.so.4` để chạy.

**Cách làm.** `CMakeLists.txt` dùng ba cờ link:

- `-Wl,-rpath -Wl,$ORIGIN` cho mọi chương trình ([dòng 66](code/mdd/CMakeLists.txt#L66)).
- `-static-libgcc -static-libstdc++` cho `mdd`, `mdproxy` và `wsclient` ([dòng 466-470](code/mdd/CMakeLists.txt#L466-L470)). Thư viện C++ nằm luôn trong binary.
- `-static` cho `mdd-engine-launch` ([dòng 243](code/mdd/CMakeLists.txt#L243)).

`readelf -d` trên các binary trong gói 4.4.11 cho kết quả:

<div align="center">

| Binary | RUNPATH | Thư viện C++ |
|:---|:---|:---|
| `mdproxy` | `$ORIGIN` và thư mục OESIS lúc build | Nằm trong binary |
| `mdd` | `$ORIGIN` | Nằm trong binary |
| `wsclient` | `$ORIGIN` | Nằm trong binary |
| `mdd-engine-launch` | Không có, vì link tĩnh hoàn toàn | Nằm trong binary |
| `mdklicense` | Không có | `libstdc++.so.6` của OS |

</div>

`mdproxy` link `libwaapi.so` bằng đường dẫn đầy đủ ([dòng 211-218](code/mdd/CMakeLists.txt#L211-L218)), nên CMake thêm thư mục OESIS vào RUNPATH lúc build. `install(PROGRAMS)` chép binary y nguyên (mục 7.1). Vì vậy bản trong gói vẫn mang đường dẫn `/opt/Metadefender/xplat/oesis/linux/bin/detection/x64/release`, vốn chỉ có trong container build. Loader thử `$ORIGIN` trước, và tìm thấy `libwaapi.so.4` ở đó.

`mdklicense` do ExternalProject build (mục 8.2), không đi qua các cờ trên. Nó dùng `libstdc++.so.6` của OS trên drive.

### 8.2. Thư viện và công cụ build kèm

**Bài toán.** json11, yaml-cpp và mdd-hwid là ba project CMake riêng, mỗi cái có `CMakeLists.txt` của mình. MDD cần `libjson11.a`, `libyaml-cpp.a`, và chương trình `mdklicense`. Drive chạy `mdklicense` lúc boot để ghi deployment id ([`mdd-startup`, dòng 90](code/mdd/scripts/drive-scripts/mdd-startup#L90)).

**Cách làm.** Ba lệnh `ExternalProject_Add()` ([dòng 121-156](code/mdd/CMakeLists.txt#L121-L156)):

- `CMAKE_INSTALL_PREFIX` của project con trỏ vào thư mục build của MDD. Thư viện được cài vào đó, ví dụ `build-x64/yaml-cpp/lib/libyaml-cpp.a`.
- Các chương trình link file `.a` theo đường dẫn biết trước, và `add_dependencies()` bảo đảm ExternalProject chạy trước (mục 3.2).
- `mdd-hwid` có `INSTALL_COMMAND ""`, tức không cài gì. Lệnh `POST_BUILD` chép `mdklicense` từ thư mục build của nó vào `Release/` ([dòng 162-167](code/mdd/CMakeLists.txt#L162-L167)), rồi `install(PROGRAMS)` đưa vào gói ([dòng 532](code/mdd/CMakeLists.txt#L532)).

Stamp của ExternalProject (mục 6) có một hệ quả. Trong một thư mục build đã có, sửa mã nguồn của ba project này không làm chúng build lại. Phải xóa stamp của bước build, ví dụ `build-x64/json11/src/json11-stamp/json11-build`, hoặc xóa cả thư mục build.

### 8.3. UI và vPack

**Bài toán.** UI Electron và vPack, trang cấu hình React dùng cho My OPSWAT Central Management, build bằng npm chứ không bằng compiler C++. Build phần C++ không nên phải chạy lại npm mỗi lần sửa một file `.cpp`.

**Cách làm.** `localization`, `npm` và `vpack` là ba custom target không có `ALL` ([dòng 485-506](code/mdd/CMakeLists.txt#L485-L506)). `make` không đụng tới chúng, và `build_linux.sh` gọi từng cái ([dòng 312-324](code/mdd/scripts/Helper/build_linux.sh#L312-L324)). Target `vpack` có lệnh `POST_BUILD` chép kết quả vào `Release/vpack/build`. Hai lệnh `install(DIRECTORY)` đưa vPack và UI vào gói ([dòng 508](code/mdd/CMakeLists.txt#L508), [dòng 561](code/mdd/CMakeLists.txt#L561)).

Vì là custom target, mỗi lần gọi `make npm` đều chạy lại `npm install` và build UI từ đầu (mục 5).

### 8.4. Đóng gói `.deb`

**Bài toán.** Một gói phải chứa binary, thư viện OESIS, các deb của OS mà drive cần, engine, font, UI và vPack. Version phải tăng sau mỗi lần build, vì drive cài gói bằng `dpkg -i --refuse-downgrade --skip-same-version` ([`mdd-startup`, dòng 70-72](code/mdd/scripts/drive-scripts/mdd-startup#L70-L72)). Gói trùng version bị bỏ qua.

**Cách làm.**

- **Đường dẫn trong gói.** Các lệnh `install()` dùng `DESTINATION` tương đối như `ometadefender-drive/...` ([dòng 530-575](code/mdd/CMakeLists.txt#L530-L575)). `CPACK_PACKAGING_INSTALL_PREFIX` là `/opt` ([dòng 578](code/mdd/CMakeLists.txt#L578)), nên mọi file nằm dưới `/opt/ometadefender-drive/`.
- **Thư mục deb của OS.** `fs/data/updates` là symlink tới `fs/packages/<product>`. Lệnh cài thư mục này phân giải symlink bằng `REALPATH` rồi thêm dấu `/` ([dòng 536-550](code/mdd/CMakeLists.txt#L536-L550)), đúng cách ở mục 7.1. Comment ở đó ghi lại trường hợp gói chỉ mang một symlink gãy và thiếu toàn bộ deb của OS.
- **Chặn file LFS.** `CPACK_PRE_BUILD_SCRIPTS` chạy [`RejectLfsPointers.cmake`](code/mdd/CMake/RejectLfsPointers.cmake) sau khi CPack cài vào staging ([dòng 595-602](code/mdd/CMakeLists.txt#L595-L602)). Còn file nào là con trỏ Git LFS thay vì file thật thì CPack dừng, không ghi gói.
- **Version.** `CMakeLists.txt` ghi version `3.0.0` ([dòng 580-582](code/mdd/CMakeLists.txt#L580-L582)). Trước khi build, TeamCity chạy [`tc_export_build_number_format.sh`](code/mdd/scripts/Helper/tc_export_build_number_format.sh#L29-L31) để `sed` ba dòng đó thành số build thật. Ví dụ, PATCH thành `11.1002` thì gói là `4.4.11.1002`.
- **Chỗ chạy cpack.** `CPackConfig.cmake` nằm trong `Release/` (mục 4.3), nên `build_linux.sh` gọi `cpack -G DEB` trong `Release/`.

## 9. Sai lầm thường gặp

- **Tưởng `cmake` đã build.** Configure chỉ sinh file build. Binary chỉ có sau khi chạy make (mục 2).
- **Đọc trạng thái máy ở pha configure rồi coi là của máy chạy.** `file(READ)` và `execute_process()` chạy trên máy build (mục 2).
- **Truyền `-D` một lần rồi quên.** Cache giữ giá trị đó cho mọi lần configure sau (mục 4.1).
- **Gán lại `CMAKE_BINARY_DIR`.** File sinh ra bị tách làm hai nơi, và Makefile gốc mất target `package` (mục 4.3).
- **Dùng `add_dependencies()` để link.** Nó chỉ đặt thứ tự (mục 3.2).
- **Sinh file bằng custom target.** Lệnh chạy lại mỗi lần, và target khác không biết phải chờ file đó (mục 5).
- **Sửa mã nguồn của ExternalProject rồi build tiếp.** Stamp làm bước build bị bỏ qua (mục 6).
- **Cài một thư mục là symlink bằng `install(DIRECTORY)`.** Gói chứa symlink thay vì file (mục 7.1).
- **Cài binary của chính project bằng `install(PROGRAMS)`.** RUNPATH giữ đường dẫn của cây build (mục 7.1).
- **Sửa Makefile hay `flags.make` do CMake sinh ra.** Lần configure sau ghi đè mọi thay đổi.
- **Build gói MDD mà không tăng version.** Drive bỏ qua gói trùng version (mục 8.4).

## 10. Tóm tắt nhanh (cheat sheet)

- **Pha**: configure và generate (`cmake -S . -B build`), build (`make`), install (`cmake --install build`), package (`cpack -G DEB`).
- **Cache**: `-DX=v` lưu trong `CMakeCache.txt`. Tắt bằng `-DX=OFF`, `unset(X CACHE)` hoặc xóa cache.
- **Target**: `target_link_libraries` link, đặt thứ tự và truyền yêu cầu dùng. `add_dependencies` chỉ đặt thứ tự.
- **Lệnh tùy biến**: sinh file bằng `add_custom_command(OUTPUT)`. Việc chạy theo yêu cầu dùng `add_custom_target`, thêm `ALL` để `make` chạy nó.
- **ExternalProject**: build project riêng, theo dõi bằng stamp. Sửa mã nguồn thì xóa stamp hoặc bật `BUILD_ALWAYS`.
- **install**: `TARGETS` sửa RPATH, `PROGRAMS` chép y nguyên. `DESTDIR` để cài thử. Thư mục symlink cần `REALPATH` và dấu `/`.
- **CPack**: cài vào staging `_CPack_Packages/`, chạy `CPACK_PRE_BUILD_SCRIPTS`, rồi đóng gói. Gói `.deb` gồm `debian-binary`, `control.tar.gz` và `data.tar.gz`.
- **MDD**: `cmake`, `make -j 8`, `make localization`, `make npm`, `make vpack`, rồi `cpack -G DEB` trong `Release/`.

## 11. Nguồn tham khảo

- CMake 3.22: [`cmake(1)`](https://cmake.org/cmake/help/v3.22/manual/cmake.1.html) (configure, `--build`, `--install`), [`cmake-buildsystem(7)`](https://cmake.org/cmake/help/v3.22/manual/cmake-buildsystem.7.html) (target, yêu cầu dùng `PRIVATE`/`PUBLIC`/`INTERFACE`), [`cmake-language(7)`](https://cmake.org/cmake/help/v3.22/manual/cmake-language.7.html) (biến thường và biến cache).
- Lệnh CMake: [`target_link_libraries`](https://cmake.org/cmake/help/v3.22/command/target_link_libraries.html), [`add_dependencies`](https://cmake.org/cmake/help/v3.22/command/add_dependencies.html), [`include`](https://cmake.org/cmake/help/v3.22/command/include.html), [`option`](https://cmake.org/cmake/help/v3.22/command/option.html), [`add_custom_command`](https://cmake.org/cmake/help/v3.22/command/add_custom_command.html), [`add_custom_target`](https://cmake.org/cmake/help/v3.22/command/add_custom_target.html) (luôn bị coi là cũ), [`install`](https://cmake.org/cmake/help/v3.22/command/install.html) (dấu `/` cuối của `DIRECTORY`).
- Biến CMake: [`CMAKE_BINARY_DIR`](https://cmake.org/cmake/help/v3.22/variable/CMAKE_BINARY_DIR.html), [`CMAKE_CURRENT_LIST_DIR`](https://cmake.org/cmake/help/v3.22/variable/CMAKE_CURRENT_LIST_DIR.html), [`CMAKE_BUILD_TYPE`](https://cmake.org/cmake/help/v3.22/variable/CMAKE_BUILD_TYPE.html), [`CMAKE_INSTALL_PREFIX`](https://cmake.org/cmake/help/v3.22/variable/CMAKE_INSTALL_PREFIX.html), [`DESTDIR`](https://cmake.org/cmake/help/v3.22/envvar/DESTDIR.html), [`INSTALL_RPATH`](https://cmake.org/cmake/help/v3.22/prop_tgt/INSTALL_RPATH.html).
- Module: [`ExternalProject`](https://cmake.org/cmake/help/v3.22/module/ExternalProject.html) (các bước, stamp, `BUILD_ALWAYS`), [`CPack`](https://cmake.org/cmake/help/v3.22/module/CPack.html) (`CPACK_PRE_BUILD_SCRIPTS`), [CPack DEB Generator](https://cmake.org/cmake/help/v3.22/cpack_gen/deb.html).
- Linux man-pages: [`ld.so(8)`](https://man7.org/linux/man-pages/man8/ld.so.8.html) (RUNPATH, `$ORIGIN`), [`deb(5)`](https://man7.org/linux/man-pages/man5/deb.5.html) (cấu trúc gói `.deb`).
- MDD, umbrella repo commit `b08704ac`: `CMakeLists.txt`, `CMake/RejectLfsPointers.cmake`, `scripts/Helper/build_linux.sh`, `scripts/Helper/tc_export_build_number_format.sh`, `scripts/drive-scripts/mdd-startup`. Submodule `mdd-drive-backend` commit `c0b4fdb5`: `CMakeLists.txt`. Bản chép nguyên văn, cả file, nằm trong [`code/mdd/`](code/mdd/). Bảng RUNPATH ở mục 8.1 đo trên gói `ometadefender-drive-4.4.11.1002-Linux.deb`.
