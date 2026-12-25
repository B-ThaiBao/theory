# Protobuf (Protocol Buffers)

> Note này không cần note tiền đề. Biết C++, số nhị phân và số hex là đủ. Note nói về định dạng byte của Protobuf, cách thư viện C++ đọc và ghi nó, và những gì xảy ra khi hai bên dùng hai schema khác nhau. gRPC, hệ thống gọi hàm từ xa dùng Protobuf, ở [grpc.md](../grpc.md).
>
> Điều đáng ngạc nhiên nhất: parse thành công không có nghĩa là dữ liệu đúng. Nối byte của hai số đo rồi parse thì được một số đo trộn lẫn cả hai, và hàm parse trả về `true` (mục 4.3). Trong một message 41 byte có 328 bit để lật. 245 lần lật cho ra một message khác mà không có lỗi nào (mục 4.5). Một collector, tức dịch vụ gom số đo, dùng schema cũ để đọc báo cáo mới. Nó mất cả 26 nhãn của các số đo mà vẫn kết thúc với exit status 0 (mục 9.4).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, Python 3.10 và Protobuf 37.1. Mục 7.3 dùng thêm Perfetto 60.0, và mục 9 dùng opentelemetry-cpp 1.30.0. Mục 8.2 đo thời gian trên một nhân hiệu năng cao (performance core) của CPU Intel Core Ultra 7 165H, với nlohmann/json 3.12.0 và simdjson 5.5.0. Các lab không cần root.

## 1. Ý chính cần nắm

> Protobuf ghi một message thành một dãy record. Mỗi record mang số hiệu của field, một mã 3 bit cho biết giá trị kết thúc ở đâu, và chính giá trị (mục 3.1). Tên field, kiểu khai báo và giá trị mặc định không nằm trong byte. Chúng nằm trong schema, tức phần khai báo mà mỗi bên giữ một bản. Record không khớp schema trở thành unknown field: nó được giữ lại và không gây lỗi (mục 4.2, 4.4). Nhờ vậy hai bên dùng hai phiên bản schema vẫn trao đổi được dữ liệu, miễn là một số hiệu đã dùng giữ nguyên ý nghĩa và kiểu (mục 6.2, 6.3). Cũng vì vậy, khi hai bên lệch schema thì parse vẫn có thể trả về `true`, trong khi dữ liệu thiếu hay sai.

- **Là gì**: một cách đổi dữ liệu có cấu trúc thành byte (serialize), do Google phát triển từ năm 2001 và công bố năm 2008. Protobuf gồm ngôn ngữ khai báo schema trong file `.proto`, trình biên dịch `protoc` sinh code cho nhiều ngôn ngữ, và một định dạng nhị phân (mục 2). Một số đo có tên, thời điểm, nhãn, đơn vị và giá trị chiếm 41 byte, so với 97 byte JSON (mục 8.1).
- **Để làm gì**: cho các chương trình viết bằng nhiều ngôn ngữ, và được cập nhật vào những lúc khác nhau, trao đổi và lưu cùng một loại dữ liệu. Protobuf là định dạng dữ liệu của gRPC, của OpenTelemetry (bộ chuẩn và thư viện để thu số đo, trace và log, mục 5.5), và của Perfetto (hệ thống ghi trace của Google, mục 7.3). MetaDefender Drive (MDD), sản phẩm quét malware trên máy tính, gửi báo cáo của mỗi lần quét bằng message của OpenTelemetry. Báo cáo trong lab dài 2069 byte và gồm 250 record, kể cả record nằm trong message lồng (mục 9).
- **Vì sao cần hiểu cơ chế bên trong**: nhiều cách dùng sai Protobuf không làm parse thất bại (mục 10). Khi số hiệu 4 của `unit` bị dùng lại, đơn vị độ C được đọc thành 3 lần thử lại (mục 6.2). Trong proto3, lệnh đặt một field `bool` về `false` dài 0 byte, nên nó không có tác dụng (mục 5.2). Một message có 8 nhãn cho ra 200 chuỗi byte khác nhau ở 200 process, nên hash của các byte đó không nhận diện được message (mục 7.1). Kích thước và thời gian cũng tùy vào dữ liệu và thư viện. Sau gzip, lô số đo hỗn hợp chỉ còn nhỏ hơn JSON 1.22 lần (mục 8.1).

## 2. Tổng quan

Protobuf gồm ba phần: ngôn ngữ khai báo dữ liệu trong file `.proto`, trình biên dịch `protoc` sinh code từ khai báo đó, và một định dạng byte mà code sinh ra ghi và đọc. Ghi một đối tượng thành byte gọi là serialize. Dựng lại đối tượng từ byte gọi là parse.

Byte không mang tên field, cũng không mang kiểu đã khai báo. Với mỗi field, byte chỉ mang số hiệu, một mã 3 bit cho biết cách ghi giá trị, và chính giá trị. Vì vậy mỗi bên hiểu byte theo khai báo của riêng mình, gọi là schema. Hai bên dùng hai phiên bản schema khác nhau là chuyện bình thường, và phần lớn note này nói về những gì xảy ra khi đó.

Google phát triển Protobuf từ đầu năm 2001 để dùng nội bộ ([history.md dòng 31-32](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/history.md?plain=1#L31-L32)) và công bố mã nguồn năm 2008 ([overview.md dòng 286-287](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/overview.md?plain=1#L286-L287)). Bản công bố đầu tiên đã là phiên bản 2, gọi là proto2 ([history.md dòng 29-40](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/history.md?plain=1#L29-L40)).

### 2.1. File .proto và số hiệu field

Ví dụ của note là một số đo mà chương trình giám sát trên một máy gửi về collector, dịch vụ gom số đo của nhiều máy. Mỗi số đo là một `Sample`:

```cpp
message Sample {
  string name = 1;
  int64 time_ms = 2;  // Unix time in milliseconds
  map<string, string> labels = 3;
  Unit unit = 4;
  oneof value {
    double gauge = 5;   // current value
    sint64 delta = 6;   // change since the previous sample
    Histogram histogram = 7;
  }
}
```

`message` khai báo một kiểu gồm nhiều field, giống `struct` trong C++. Mỗi field có kiểu, tên, và một số hiệu field (field number) đứng sau dấu `=`. Số này không phải giá trị mặc định. Đó là thứ duy nhất trong byte cho biết giá trị thuộc field nào, nên đổi tên field không làm byte thay đổi.

<div align="center">

| Số hiệu | Field | Kiểu | Ý nghĩa |
|---:|:---|:---|:---|
| 1 | `name` | `string` | Tên số đo, như `cpu_temp` |
| 2 | `time_ms` | `int64` | Thời điểm đo, tính bằng mili giây từ 1970-01-01 00:00:00 UTC |
| 3 | `labels` | `map<string, string>` | Các cặp nhãn, như `host` và `web` |
| 4 | `unit` | `Unit`, một enum | Đơn vị đo |
| 5 | `gauge` | `double` | Giá trị hiện tại |
| 6 | `delta` | `sint64` | Thay đổi so với lần đo trước |
| 7 | `histogram` | `Histogram`, một message khác | Số lần đo rơi vào từng khoảng giá trị |

</div>

Ba field 5, 6 và 7 nằm trong `oneof value`: mỗi `Sample` mang tối đa một trong ba.

`Histogram` có hai danh sách. `bounds` là cận trên của từng khoảng giá trị, và `counts` là số lần đo rơi vào từng khoảng. Khoảng cuối cùng không có cận trên, nên `counts` nhiều hơn `bounds` một phần tử.

Vì số hiệu là định danh của field trong byte, nó có bốn quy tắc:

- Số hiệu từ 1 tới 536870911, tức $2^{29} - 1$, và không trùng nhau trong một message ([editions.md dòng 65-68](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L65-L68)).
- Dải 19000 tới 19999 dành cho Protobuf. `protoc` báo lỗi khi gặp chúng (mục 4.6).
- Số hiệu 1 tới 15 chỉ tốn một byte, nên dành cho các field hay được ghi nhất ([editions.md dòng 86-90](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L86-L90)). Mục 3.1 giải thích con số 15.
- Khi message đã được dùng thì không đổi số hiệu của field ([editions.md dòng 75-77](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L75-L77)), và không dùng lại số hiệu của field đã xóa ([dòng 82-83](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L82-L83)). Mục 6.2 cho thấy hậu quả.

Field vắng mặt trong byte không phải là lỗi. Hàm đọc khi đó trả giá trị mặc định: chuỗi rỗng, 0, `false`, giá trị đầu tiên của enum, hay danh sách rỗng ([editions.md dòng 637-652](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L637-L652)). Vì vậy giá trị đầu tiên của enum `Unit` là `UNIT_UNSPECIFIED = 0`: ai đọc được nó thì biết bên ghi chưa chọn đơn vị ([style.md dòng 154-157](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/style.md?plain=1#L154-L157)). Các giá trị của enum có chung tiền tố `UNIT_`, vì tên giá trị không nằm trong phạm vi (scope) của enum. Hai enum khai báo cạnh nhau không được có hai giá trị trùng tên ([dòng 166-167](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/style.md?plain=1#L166-L167)).

File `.proto` đầy đủ có thêm dòng `edition` mà mục 2.3 giải thích:

<details>
<summary>Code (metrics.proto)</summary>

```cpp
// One measurement of a machine, as a metrics agent sends it to a collector.
edition = "2024";

package metrics;

enum Unit {
  UNIT_UNSPECIFIED = 0;
  UNIT_SECONDS = 1;
  UNIT_BYTES = 2;
  UNIT_CELSIUS = 3;
}

// Bucket i counts the values up to bounds[i]; the last bucket has no bound.
message Histogram {
  repeated double bounds = 1;
  repeated uint64 counts = 2;
}

message Sample {
  string name = 1;
  int64 time_ms = 2;  // Unix time in milliseconds
  map<string, string> labels = 3;
  Unit unit = 4;
  oneof value {
    double gauge = 5;   // current value
    sint64 delta = 6;   // change since the previous sample
    Histogram histogram = 7;
  }
}
```

</details>

### 2.2. Code sinh ra và thư viện

`protoc` đọc file `.proto` và sinh code cho ngôn ngữ được chọn, như C++, Java, Python hay Go ([editions.md dòng 287-307](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L287-L307)). Với C++, `metrics.proto` thành hai file `metrics.pb.h` và `metrics.pb.cc`, có một class cho mỗi message. Class sinh ra chỉ chứa phần riêng của từng message. Phần dùng chung, như vòng lặp parse, nằm trong thư viện `libprotobuf`.

Code sinh ra và thư viện C++ phải cùng một phiên bản Protobuf ([cross-version-runtime-guarantee.md dòng 144-145](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/support/cross-version-runtime-guarantee.md?plain=1#L144-L145)). Header sinh ra so hai số phiên bản bằng `#if`, và dừng việc compile bằng `#error` khi chúng khác nhau ([file.cc dòng 1555-1567](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/compiler/cpp/file.cc#L1555-L1567)). Hai chương trình trao đổi byte với nhau thì không cần cùng phiên bản, vì định dạng byte không đổi giữa các phiên bản ([version-support.md dòng 92-94](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/support/version-support.md?plain=1#L92-L94)).

Script dưới đây tải Protobuf 37.1, rồi build `protoc` và thư viện tĩnh vào thư mục `pb`. CMake tự tải thêm Abseil, thư viện C++ mà Protobuf dùng. Việc build mất vài phút.

<details>
<summary>Code</summary>

```bash
# Builds protobuf 37.1 (protoc and the static C++ library) into ./pb.
# CMake fetches the Abseil version that this protobuf release pins.
#   bash build.sh
set -eu
ver=37.1
jobs=${JOBS:-6}
src=protobuf-$ver.tar.gz
[ -f "$src" ] || curl -fsSLO \
  "https://github.com/protocolbuffers/protobuf/releases/download/v$ver/$src"
sha256sum "$src"
[ -d "protobuf-$ver" ] || tar xzf "$src"
cmake -S "protobuf-$ver" -B pb-build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_STANDARD=17 -DCMAKE_INSTALL_PREFIX="${PB_PREFIX:-$PWD/pb}" \
  -Dprotobuf_FORCE_FETCH_DEPENDENCIES=ON > pb-cmake.log 2>&1
cmake --build pb-build -j "$jobs" > pb-build.log 2>&1
cmake --install pb-build > pb-install.log 2>&1
"${PB_PREFIX:-$PWD/pb}/bin/protoc" --version
```

</details>

<details>
<summary>Output</summary>

```bash
bash build.sh
# -> 860ce50b453364b758cec7edd13d9adbb999e00eca5a535bc5bbe5c0d2e7cb61  protobuf-37.1.tar.gz
# -> libprotoc 37.1
```

</details>

Mọi lab chạy trong cùng một thư mục, theo thứ tự của note, vì lab sau dùng lại chương trình, schema và các file byte của lab trước. Các chương trình C++ được build bằng script thứ hai. Script này gọi `protoc`, rồi compile chương trình cùng code sinh ra:

<details>
<summary>Code (mk.sh)</summary>

```bash
# Generates C++ code from .proto files and builds one program against ./pb.
#   bash mk.sh prog.cpp a.proto b.proto ...     leaves ./prog
set -e
src=$1
shift

pb/bin/protoc --cpp_out=. "$@"

# The library is a Release build. -DNDEBUG makes our program compile the inline
# code of its headers the same way.
g++ -std=c++17 -O2 -DNDEBUG -Wall "./$src" "${@/%.proto/.pb.cc}" -o "${src%.cpp}" \
    $(PKG_CONFIG_PATH=pb/lib/pkgconfig pkg-config --static --cflags --libs protobuf)
```

</details>

Các chương trình dùng chung vài hàm nhỏ để đổi byte sang hex, và để ghi hay đọc file:

<details>
<summary>Code (lab.hpp)</summary>

```cpp
// Helpers of the C++ programs: bytes as hex text, bytes in files.
#pragma once

#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

// "\x0a\x08\x63" -> "0a 08 63"
inline std::string hex(const std::string& bytes) {
  std::string out;
  for (unsigned char byte : bytes) {
    char text[4];
    std::snprintf(text, sizeof text, "%02x ", byte);
    out += text;
  }
  if (!out.empty()) out.pop_back();
  return out;
}

// "0a 08 63" or "0a0863" -> "\x0a\x08\x63"
inline std::string unhex(const std::string& text) {
  std::string digits;
  for (unsigned char c : text) {
    if (!std::isspace(c)) digits += c;
  }
  std::string out;
  for (size_t i = 0; i < digits.size(); i += 2) {
    out += static_cast<char>(std::stoi(digits.substr(i, 2), nullptr, 16));
  }
  return out;
}

inline void save(const std::string& file, const std::string& bytes) {
  std::ofstream(file, std::ios::binary) << bytes;
}

inline std::string load(const std::string& file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}
```

</details>

`Sample` đầu tiên là một nhiệt độ, và được dùng lại ở nhiều mục sau. `name` là `cpu_temp`, thời điểm là 2026-12-25 00:00:00 UTC, nhãn `host` là `web`, đơn vị là `UNIT_CELSIUS`, và `gauge` là 41.5. Chương trình dưới đây điền các giá trị đó, serialize, ghi các byte ra file, rồi parse lại vào một đối tượng khác:

<details>
<summary>Code (first.cpp)</summary>

```cpp
// Fills one metrics::Sample, writes it as bytes and reads the bytes back.
//   bash mk.sh first.cpp metrics.proto && ./first
#include <iostream>
#include <string>

#include "lab.hpp"
#include "metrics.pb.h"

int main() {
  metrics::Sample sample;
  sample.set_name("cpu_temp");
  sample.set_time_ms(1798156800000);  // 2026-12-25 00:00:00 UTC
  (*sample.mutable_labels())["host"] = "web";
  sample.set_unit(metrics::UNIT_CELSIUS);
  sample.set_gauge(41.5);

  std::string bytes = sample.SerializeAsString();
  save("cpu_temp.binpb", bytes);
  std::cout << bytes.size() << " bytes\n";
  for (size_t i = 0; i < bytes.size(); i += 16) {
    std::cout << "  " << hex(bytes.substr(i, 16)) << "\n";
  }

  metrics::Sample copy;
  bool ok = copy.ParseFromString(bytes);
  std::cout << std::boolalpha;
  std::cout << "ParseFromString     " << ok << "\n";
  std::cout << "name()              " << copy.name() << "\n";
  std::cout << "time_ms()           " << copy.time_ms() << "\n";
  std::cout << "labels_size()       " << copy.labels_size() << "\n";
  std::cout << "labels().at(\"host\") " << copy.labels().at("host") << "\n";
  std::cout << "unit()              " << copy.unit() << "\n";
  std::cout << "Unit_Name(unit())   " << metrics::Unit_Name(copy.unit()) << "\n";
  std::cout << "value_case()        " << copy.value_case() << "\n";
  std::cout << "gauge()             " << copy.gauge() << "\n";
  std::cout << "has_unit()          " << copy.has_unit() << "\n";
  std::cout << "has_delta()         " << copy.has_delta() << "\n";
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh first.cpp metrics.proto
./first
# -> 41 bytes
# ->   0a 08 63 70 75 5f 74 65 6d 70 10 80 a0 fd d3 aa
# ->   34 1a 0b 0a 04 68 6f 73 74 12 03 77 65 62 20 03
# ->   29 00 00 00 00 00 c0 44 40
# -> ParseFromString     true
# -> name()              cpu_temp
# -> time_ms()           1798156800000
# -> labels_size()       1
# -> labels().at("host") web
# -> unit()              3
# -> Unit_Name(unit())   UNIT_CELSIUS
# -> value_case()        5
# -> gauge()             41.5
# -> has_unit()          true
# -> has_delta()         false
```

</details>

`Sample` này chiếm 41 byte, và mục 3.1 tách từng byte của nó. Đối tượng parse lại có đủ các giá trị ban đầu. Chương trình đọc và ghi chúng qua những hàm mà `protoc` sinh theo kiểu của field:

<div align="center">

| Kiểu field | Ghi | Đọc |
|:---|:---|:---|
| Số, chuỗi, enum | `set_name("cpu_temp")` | `name()`, `has_name()` |
| Map | `(*mutable_labels())["host"] = "web"` | `labels().at("host")`, `labels_size()` |
| Field trong oneof | `set_gauge(41.5)` | `gauge()`, `has_gauge()`, `value_case()` |
| Message lồng | `mutable_histogram()` | `histogram()`, `has_histogram()` |
| Danh sách (`repeated`) | `add_counts(120)` | `counts(0)`, `counts_size()` |

</div>

Enum trong C++ là một số nguyên, nên `unit()` in ra 3, còn `Unit_Name()` đổi số đó sang tên. `value_case()` trả 5, số hiệu của field đang được đặt trong oneof, tức `gauge`. `has_unit()` cho biết field có mặt trong message hay không, kể cả khi giá trị là 0. Hàm `has_` có được sinh ra hay không tùy vào cách khai báo field, và mục 5 nói về nó.

### 2.3. Proto2, proto3 và edition

Dòng đầu của file `.proto` chọn bộ quy tắc cho file đó. Có hai cú pháp cũ là proto2 và proto3, và các edition đánh số theo năm. Proto2 và proto3 là hai lựa chọn trọn gói. Edition thay chúng bằng các feature, là những lựa chọn mà mỗi file hay mỗi field đặt riêng được ([history.md dòng 59-62](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/history.md?plain=1#L59-L62)). Mỗi edition quy định giá trị mặc định của các feature. Bảng dưới đây ghi bản `protoc` đầu tiên nhận từng dòng đầu:

<div align="center">

| Dòng đầu | `protoc` từ bản | Phát hành |
|:---|---:|:---|
| `syntax = "proto2";` | 2.0 | 2008 |
| `syntax = "proto3";` | 3.0 | 2016 |
| `edition = "2023";` | 27.0 | 23/05/2024 |
| `edition = "2024";` | 32.0 | 14/08/2025 |
| `edition = "2026";` | 36.0 | 20/08/2026 |

</div>

Cột thứ hai của bảng và hai năm 2008, 2016 lấy từ [version-support.md dòng 48-54](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/support/version-support.md?plain=1#L48-L54). Ngày của ba edition là ngày phát hành trên GitHub của bản [27.0](https://github.com/protocolbuffers/protobuf/releases/tag/v27.0), [32.0](https://github.com/protocolbuffers/protobuf/releases/tag/v32.0) và [36.0](https://github.com/protocolbuffers/protobuf/releases/tag/v36.0). Hai ngày của 27.0 và 32.0 trong tài liệu đó khác với GitHub.

Năm feature làm thay đổi byte hay cách parse, nên thuộc phạm vi của note này. Các feature khác và cách chuyển một file cũ sang edition ở note sẽ viết `network/application/rpc/grpc/protobuf/editions/`.

Chương trình dưới đây lấy cùng một schema, thay dòng đầu bằng năm lựa chọn trong bảng, rồi hỏi thư viện về từng field:

<details>
<summary>Code</summary>

```cpp
// The same schema under five first lines: what each syntax or edition decides.
// The program reads the text of the schemas itself, there is no generated code.
// mk.sh needs a .proto file, so the Output has its own build command.
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#include "google/protobuf/compiler/parser.h"
#include "google/protobuf/descriptor.h"
#include "google/protobuf/descriptor.pb.h"
#include "google/protobuf/io/tokenizer.h"
#include "google/protobuf/io/zero_copy_stream_impl_lite.h"

namespace proto = google::protobuf;

struct PrintErrors : proto::io::ErrorCollector {
  void RecordError(int line, int column, absl::string_view message) override {
    std::cout << line + 1 << ":" << column + 1 << ": " << message << "\n";
  }
};

// proto2 needs a label in front of every field, also of those that are not repeated.
std::string schema(const std::string& first_line, const std::string& label) {
  return first_line + R"(
    enum State { STATE_UNKNOWN = 0; STATE_UP = 1; }
    message Disk { )" + label + R"( uint64 size = 1; }
    message Host {
      )" + label + R"( int32 cpus = 1;
      )" + label + R"( string name = 2;
      )" + label + R"( State state = 3;
      )" + label + R"( Disk disk = 4;
      repeated int32 ports = 5;
    })";
}

// Parses the text with the parser of protoc and answers every question about Host.
std::vector<std::string> answers(const std::string& text) {
  PrintErrors errors;
  proto::io::ArrayInputStream input(text.data(), text.size());
  proto::io::Tokenizer tokenizer(&input, &errors);
  proto::FileDescriptorProto file;
  file.set_name("host.proto");
  if (!proto::compiler::Parser().Parse(&tokenizer, &file)) return {};

  proto::DescriptorPool pool;
  const proto::Descriptor* host = pool.BuildFile(file)->FindMessageTypeByName("Host");
  const proto::FieldDescriptor* cpus = host->FindFieldByName("cpus");
  const proto::FieldDescriptor* name = host->FindFieldByName("name");
  const proto::FieldDescriptor* state = host->FindFieldByName("state");
  const proto::FieldDescriptor* disk = host->FindFieldByName("disk");
  const proto::FieldDescriptor* ports = host->FindFieldByName("ports");
  bool group = disk->type() == proto::FieldDescriptor::TYPE_GROUP;

  auto yes_no = [](bool value) { return value ? "yes" : "no"; };
  return {yes_no(cpus->has_presence()),
          yes_no(name->has_presence()),
          yes_no(state->has_presence()),
          yes_no(disk->has_presence()),
          yes_no(ports->has_presence()),
          yes_no(ports->is_packed()),
          yes_no(name->requires_utf8_validation()),
          yes_no(state->enum_type()->is_closed()),
          group ? "delimited" : "length"};
}

int main() {
  std::vector<std::vector<std::string>> columns = {
      {"", "int32 cpus has presence", "string name has presence",
       "State state has presence", "Disk disk has presence",
       "repeated int32 ports has presence", "repeated int32 ports is packed",
       "string name is checked as UTF-8", "enum State is closed",
       "Disk disk is written with"}};

  std::vector<std::vector<std::string>> variants = {{"proto2", "syntax", "optional"},
                                                    {"proto3", "syntax", ""},
                                                    {"2023", "edition", ""},
                                                    {"2024", "edition", ""},
                                                    {"2026", "edition", ""}};
  for (const std::vector<std::string>& v : variants) {
    std::string first_line = v[1] + " = \"" + v[0] + "\";";
    std::vector<std::string> column = answers(schema(first_line, v[2]));
    column.insert(column.begin(), v[0]);
    columns.push_back(column);
  }

  for (size_t row = 0; row < columns[0].size(); row++) {
    std::cout << std::left << std::setw(35) << columns[0][row];
    for (size_t i = 1; i < 5; i++) std::cout << std::setw(8) << columns[i][row];
    std::cout << columns[5][row] << "\n";
  }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -DNDEBUG -Wall features.cpp -o features $(PKG_CONFIG_PATH=pb/lib/pkgconfig pkg-config --static --cflags --libs protobuf)
./features
# ->                                    proto2  proto3  2023    2024    2026
# -> int32 cpus has presence            yes     no      yes     yes     yes
# -> string name has presence           yes     no      yes     yes     yes
# -> State state has presence           yes     no      yes     yes     yes
# -> Disk disk has presence             yes     yes     yes     yes     yes
# -> repeated int32 ports has presence  no      no      no      no      no
# -> repeated int32 ports is packed     no      yes     yes     yes     yes
# -> string name is checked as UTF-8    no      yes     yes     yes     yes
# -> enum State is closed               yes     no      no      no      no
# -> Disk disk is written with          length  length  length  length  length
```

</details>

Trong output, một field "has presence" khi chương trình phân biệt được field đã đặt giá trị 0 với field chưa đặt. Ba edition giống nhau ở mọi dòng. Chúng khác proto2 ở ba điểm, và khác proto3 ở một điểm:

<div align="center">

| Câu hỏi | Feature | Proto2 | Proto3 | Edition | Mục |
|:---|:---|:---:|:---:|:---:|:---|
| Field đơn phân biệt được 0 với chưa đặt? | [`field_presence`](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/editions/features.md?plain=1#L388) | có | không, trừ field có `optional` | có | 5 |
| Danh sách số được ghi dạng packed? | [`repeated_field_encoding`](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/editions/features.md?plain=1#L608) | không | có | có | 3.6 |
| Chuỗi `string` được kiểm UTF-8? | [`utf8_validation`](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/editions/features.md?plain=1#L683) | không | có | có | 4.5 |
| Enum là loại đóng (closed)? | [`enum_type`](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/editions/features.md?plain=1#L328) | có | không | không | 6.4 |

</div>

Feature thứ năm, [`message_encoding`](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/editions/features.md?plain=1#L541), quyết định message lồng được ghi kèm độ dài hay giữa hai dấu mở và đóng. Cả năm lựa chọn đều mặc định ghi kèm độ dài, và mục 3.9 cho thấy dạng còn lại.

Byte không ghi lại file `.proto` dùng dòng đầu nào. Khi bên ghi dùng proto2 còn bên đọc dùng proto3, mỗi bên theo quy tắc của mình trên cùng các byte.

`protoc` từ chối edition mới hơn bản mới nhất mà nó biết ([feature_resolver.cc dòng 489-494](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/feature_resolver.cc#L489-L494)). Bản 37.1 nhận tới edition 2026 ([code_generator.h dòng 181-182](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/compiler/code_generator.h#L181-L182)). Bản 35.1, đi kèm gRPC 1.86.1 ([MODULE.bazel dòng 70](https://github.com/grpc/grpc/blob/v1.86.1/MODULE.bazel#L70)), chỉ nhận tới edition 2024 ([code_generator.h dòng 181-182](https://github.com/protocolbuffers/protobuf/blob/35cd01f9fe9afbeea38cc7b979a3b6bfcde82c03/src/google/protobuf/compiler/code_generator.h#L181-L182)). Vì vậy hãy chọn edition mà `protoc` cũ nhất trong các bên dùng schema còn nhận. Schema của note dùng edition 2024 vì lý do đó.

### 2.4. Chương trình giải mã độc lập

Muốn biết thư viện hiểu một dãy byte đúng hay sai thì cần một bên thứ hai đọc cùng các byte đó. Chương trình Python dưới đây là bên thứ hai của note. Nó chỉ dùng thư viện chuẩn của Python, và tự cài lại các quy tắc ở mục 3 và 4. Ba cách chạy:

<div align="center">

| Lệnh | Kết quả |
|:---|:---|
| `pbdump.py FILE` | Mỗi field một dòng: offset, các byte, giá trị |
| `pbdump.py FILE SCHEMA TYPE` | Như trên, kèm tên và kiểu lấy từ schema |
| `pbdump.py --text FILE ...` | Cùng định dạng văn bản với `protoc --decode_raw` hay `protoc --decode`, để so bằng `diff` |

</div>

Chương trình không đọc file `.proto`. Nó đọc schema ở dạng `FileDescriptorSet`, một message Protobuf mô tả các file `.proto`, do lệnh `protoc -o` ghi ra ([techniques.md dòng 62-66](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/techniques.md?plain=1#L62-L66)). Như vậy chương trình dùng chính bộ parse của nó để đọc schema.

<details>
<summary>Code</summary>

```python
"""Reads protobuf bytes with nothing but the rules of the wire format.

  python3 pbdump.py FILE                        one line per record
  python3 pbdump.py FILE SCHEMA TYPE            the same, with names and types
  python3 pbdump.py --text FILE [SCHEMA TYPE]   text as protoc --decode_raw or
                                                protoc --decode=TYPE prints it
SCHEMA is a FileDescriptorSet: protoc -o SCHEMA --include_imports FILE.proto
Extensions and MessageSet are not supported: their records stay unknown.
"""
import struct
import sys
from dataclasses import dataclass, field

VARINT, I64, LEN, SGROUP, EGROUP, I32 = range(6)
WIRE = ("VARINT", "I64", "LEN", "SGROUP", "EGROUP", "I32")
MAX_DEPTH = 100     # nested messages and groups, as in the C++ parser
GUESS_DEPTH = 10    # nested guesses "this LEN is a message" of --decode_raw
UNKNOWN = "?"       # key of the unknown records in a decoded message

class DecodeError(Exception):
    def __init__(self, pos, reason):
        super().__init__(f"error at offset {pos}: {reason}")
        self.pos = pos
        self.reason = reason

# ---- Bytes to records ----

@dataclass
class Record:
    buf: bytes = field(repr=False)  # the whole input
    pos: int                        # offset of the tag
    number: int
    wire: int
    start: int                      # the payload is buf[start:end]
    end: int
    value: int = None               # VARINT, I32, I64: the unsigned number
    group: list = field(default_factory=list)  # SGROUP: the records inside

def read_varint(buf, pos, end):
    value = 0
    for i in range(10):
        if pos + i >= end:
            raise DecodeError(pos, "truncated varint")
        byte = buf[pos + i]
        value |= (byte & 0x7F) << (7 * i)
        if byte < 0x80:
            return value & 0xFFFFFFFFFFFFFFFF, pos + i + 1
    raise DecodeError(pos, "varint longer than 10 bytes")

def read_number(buf, pos, end, wire):
    """One VARINT, I32 or I64 value as an unsigned number."""
    if wire == VARINT:
        return read_varint(buf, pos, end)
    stop = pos + (4 if wire == I32 else 8)
    if stop > end:
        raise DecodeError(pos, f"truncated {WIRE[wire]} value")
    return int.from_bytes(buf[pos:stop], "little"), stop

def read_record(buf, pos, end):
    """One record; of a group only its start tag or its end tag."""
    tag, start = read_varint(buf, pos, end)
    if start - pos > 5:
        raise DecodeError(pos, "tag longer than 5 bytes")
    tag &= 0xFFFFFFFF
    rec = Record(buf, pos, tag >> 3, tag & 7, start, start)
    if rec.number == 0:
        raise DecodeError(pos, "field number 0")
    if rec.wire > I32:
        raise DecodeError(pos, f"wire type {rec.wire} does not exist")
    if rec.wire == LEN:
        length, rec.start = read_varint(buf, start, end)
        if rec.start - start > 5:
            raise DecodeError(start, "length longer than 5 bytes")
        if length > end - rec.start:
            left = end - rec.start
            raise DecodeError(start, f"length {length}, but only {left} bytes left")
        rec.end = rec.start + length
    elif rec.wire in (VARINT, I32, I64):
        rec.value, rec.end = read_number(buf, start, end, rec.wire)
    return rec

def read_into(records, buf, pos, end, depth, group=0):
    """Appends the records of one message; after an error those before it remain.

    Inside a group it stops at the end tag and returns that record.
    """
    if depth > MAX_DEPTH:
        raise DecodeError(pos, f"more than {MAX_DEPTH} levels of nesting")
    while pos < end:
        rec = read_record(buf, pos, end)
        if rec.wire == EGROUP:
            if rec.number != group:
                raise DecodeError(pos, f"end of group {rec.number}, which is not open")
            return rec
        records.append(rec)
        if rec.wire == SGROUP:
            rec = read_into(rec.group, buf, rec.end, end, depth + 1, rec.number)
            records.append(rec)
        pos = rec.end
    if group:
        raise DecodeError(end, f"group {group} has no end")

def read_records(buf, pos, end, depth=0):
    records = []
    read_into(records, buf, pos, end, depth)
    return records

# ---- Schema: the part of descriptor.proto that a parser needs ----
# Field number -> name, or (name, table of the nested message).

FEATURES = {1: "presence", 2: "enum_type", 3: "repeated", 4: "utf8", 5: "message"}
ENUM_VALUE = {1: "name", 2: "number"}
ENUM = {1: "name", 2: ("values", ENUM_VALUE),
        3: ("options", {7: ("features", FEATURES)})}
FIELD = {1: "name", 3: "number", 4: "label", 5: "type", 6: "type_name", 9: "oneof",
         8: ("options", {21: ("features", FEATURES)})}
MESSAGE = {1: "name", 2: ("fields", FIELD), 4: ("enums", ENUM),
           7: ("options", {7: "map_entry"})}
MESSAGE[3] = ("messages", MESSAGE)
FILE = {2: "package", 4: ("messages", MESSAGE), 5: ("enums", ENUM), 12: "syntax",
        8: ("options", {50: ("features", FEATURES)})}

# In every field of FeatureSet, 2 is the value that changes how we parse.
IMPLICIT = CLOSED = VERIFY = DELIMITED = 2
EDITIONS = dict(presence=1, enum_type=1, repeated=1, utf8=VERIFY, message=1)
DEFAULTS = {"": {**EDITIONS, "enum_type": CLOSED, "repeated": 2, "utf8": 3},  # proto2
            "proto3": {**EDITIONS, "presence": IMPLICIT},
            "editions": EDITIONS}
KINDS = ("double float int64 uint64 int32 fixed64 fixed32 bool string group message "
         "bytes uint32 enum sfixed32 sfixed64 sint32 sint64").split()  # type 1 to 18
KIND_WIRE = dict(double=I64, fixed64=I64, sfixed64=I64, float=I32, fixed32=I32,
                 sfixed32=I32, string=LEN, bytes=LEN, message=LEN, group=SGROUP)
REPEATED = 3        # label

@dataclass
class Field:
    name: str
    kind: str           # one of KINDS, a group is a "message" with wire SGROUP
    wire: int
    type_name: str      # full name of the message or enum, else ""
    repeated: bool
    oneof: int          # None outside a oneof
    features: dict

@dataclass
class Message:
    name: str
    fields: dict        # field number -> Field
    map_entry: bool

@dataclass
class Enum:
    names: dict         # number -> name
    closed: bool

def unpack(data, table):
    """A message of descriptor.proto: name -> list of values."""
    out = {}
    for rec in read_records(data, 0, len(data)):
        name = table.get(rec.number)
        value = data[rec.start:rec.end] if rec.wire == LEN else rec.value
        if isinstance(name, tuple):
            name, value = name[0], unpack(value, name[1])
        elif rec.wire == LEN and name:
            value = value.decode()
        out.setdefault(name, []).append(value)
    return out

def merge_features(inherited, raw):
    merged = dict(inherited)
    for options in raw.get("options", []):
        for features in options.get("features", []):
            merged.update({name: values[-1] for name, values in features.items()})
    return merged

def load_field(raw, inherited):
    features = merge_features(inherited, raw)
    kind = KINDS[raw["type"][0] - 1]
    wire = KIND_WIRE.get(kind, VARINT)
    if kind == "group" or (kind == "message" and features["message"] == DELIMITED):
        kind, wire = "message", SGROUP
    return Field(raw["name"][0], kind, wire, raw.get("type_name", [""])[0].lstrip("."),
                 raw["label"] == [REPEATED], raw.get("oneof", [None])[0], features)

def load_types(schema, scope, raw, features):
    """Adds the messages and enums declared in a file or in a message."""
    for enum in raw.get("enums", []):
        names = {}
        for value in enum["values"]:
            names.setdefault(signed(value["number"][0], 32), value["name"][0])
        closed = merge_features(features, enum)["enum_type"] == CLOSED
        schema[scope + enum["name"][0]] = Enum(names, closed)
    for message in raw.get("messages", []):
        name = scope + message["name"][0]
        fields = {item["number"][0]: load_field(item, features)
                  for item in message.get("fields", [])}
        map_entry = "map_entry" in message.get("options", [{}])[0]
        schema[name] = Message(name, fields, map_entry)
        load_types(schema, name + ".", message, features)

def load_schema(file):
    """Full name -> Message or Enum, for every type in a FileDescriptorSet."""
    schema = {}
    with open(file, "rb") as stream:
        files = unpack(stream.read(), {1: ("files", FILE)})["files"]
    for raw in files:
        features = merge_features(DEFAULTS[raw.get("syntax", [""])[0]], raw)
        load_types(schema, "".join(name + "." for name in raw.get("package", [])),
                   raw, features)
    for message in [item for item in schema.values() if isinstance(item, Message)]:
        for fld in message.fields.values():
            # DELIMITED does not apply to a map or to the value in a map.
            if fld.wire == SGROUP and (message.map_entry or is_map(fld, schema)):
                fld.wire = LEN
    return schema

def is_map(fld, schema):
    return fld.kind == "message" and schema[fld.type_name].map_entry

def fits(fld, wire):
    """A repeated number may come packed or not, whatever the schema says."""
    return wire == fld.wire or (fld.repeated and wire == LEN and fld.wire != SGROUP)

def is_unlisted(fld, value, schema):
    """True for a number that a closed enum does not list."""
    if fld.kind != "enum":
        return False
    return schema[fld.type_name].closed and value not in schema[fld.type_name].names

# ---- Records and a schema to values ----

def signed(value, bits):
    value &= (1 << bits) - 1
    return value - (1 << bits) if value >> (bits - 1) else value

def convert(kind, raw):
    """The unsigned number of a record as a value of the field's type."""
    if kind in ("int32", "sfixed32", "enum"):
        return signed(raw, 32)
    if kind in ("int64", "sfixed64"):
        return signed(raw, 64)
    if kind == "bool":
        return raw != 0
    if kind == "float":
        return struct.unpack("<f", raw.to_bytes(4, "little"))[0]
    if kind == "double":
        return struct.unpack("<d", raw.to_bytes(8, "little"))[0]
    if kind in ("uint32", "sint32"):
        raw &= 0xFFFFFFFF
    return (raw >> 1) ^ -(raw & 1) if kind in ("sint32", "sint64") else raw

def read_values(fld, rec):
    """The values in one record of a field that is not a message."""
    if rec.wire != LEN:
        return [convert(fld.kind, rec.value)]
    if fld.wire != LEN:
        values, pos = [], rec.start
        while pos < rec.end:
            raw, pos = read_number(rec.buf, pos, rec.end, fld.wire)
            values.append(convert(fld.kind, raw))
        return values
    data = rec.buf[rec.start:rec.end]
    if fld.kind == "bytes":
        return [data]
    try:
        strict = fld.features["utf8"] == VERIFY
        return [data.decode("utf-8", "strict" if strict else "surrogateescape")]
    except UnicodeDecodeError as error:
        pos = rec.start + error.start
        raise DecodeError(pos, f"invalid UTF-8 in {fld.name}") from None

def default(fld):
    zero = {"message": {UNKNOWN: []}, "string": "", "bytes": b"", "bool": False,
            "float": 0.0, "double": 0.0}
    return zero.get(fld.kind, 0)

def set_field(msg, message, fld, value):
    if fld.repeated:
        msg.setdefault(fld.name, []).append(value)
        return
    if fld.oneof is not None:
        for other in message.fields.values():
            if other.oneof == fld.oneof:
                msg.pop(other.name, None)
    msg[fld.name] = value

def set_map_entry(msg, fld, entry, rec, schema):
    key_field, value_field = map(schema[fld.type_name].fields.get, (1, 2))
    value = entry.get("value", default(value_field))
    if is_unlisted(value_field, value, schema):
        msg[UNKNOWN].append(rec)
    else:
        msg.setdefault(fld.name, {})[entry.get("key", default(key_field))] = value

def merge(msg, message, records, schema, depth):
    """Adds the records to msg with the rules of ParseFromString."""
    for rec in records:
        fld = message.fields.get(rec.number)
        if rec.wire == EGROUP:
            continue
        if fld is None or not fits(fld, rec.wire):
            msg[UNKNOWN].append(rec)
        elif fld.kind == "message":
            inner = rec.group
            if rec.wire == LEN:
                inner = read_records(rec.buf, rec.start, rec.end, depth + 1)
            sub = default(fld) if fld.repeated else msg.get(fld.name, default(fld))
            merge(sub, schema[fld.type_name], inner, schema, depth + 1)
            if is_map(fld, schema):
                set_map_entry(msg, fld, sub, rec, schema)
            else:
                set_field(msg, message, fld, sub)
        else:
            for value in read_values(fld, rec):
                # In a map entry only the last value counts: see set_map_entry.
                if is_unlisted(fld, value, schema) and not message.map_entry:
                    raw = value & 0xFFFFFFFFFFFFFFFF
                    msg[UNKNOWN].append(Record(rec.buf, rec.pos, rec.number, VARINT,
                                               rec.start, rec.end, raw))
                else:
                    set_field(msg, message, fld, value)

def decode(buf, schema, type_name):
    """Field name -> value; a list if repeated, a dict for a map or a message."""
    msg = {UNKNOWN: []}
    merge(msg, schema[type_name], read_records(buf, 0, len(buf)), schema, 0)
    return msg

# ---- Text, as text_format.cc prints it ----

ESCAPES = {10: "\\n", 13: "\\r", 9: "\\t", 34: '\\"', 39: "\\'", 92: "\\\\"}

def quote(data):
    if isinstance(data, str):
        data = data.encode("utf-8", "surrogateescape")
    chars = [chr(byte) if 32 <= byte < 127 else f"\\{byte:03o}" for byte in data]
    return '"' + "".join(ESCAPES.get(*pair) for pair in zip(data, chars)) + '"'

def real_text(value, code, few, enough):
    """The number with few digits if they read back the same, else with enough."""
    text = f"{value:.{few}g}"
    if value != value or struct.pack(code, float(text)) == struct.pack(code, value):
        return text
    return f"{value:.{enough}g}"

def value_text(fld, value, schema):
    if fld.kind == "enum":
        return schema[fld.type_name].names.get(value, str(value))
    if fld.kind in ("string", "bytes"):
        return quote(value)
    if fld.kind == "float":
        return real_text(value, "<f", 6, 9)
    if fld.kind == "double":
        return real_text(value, "<d", 15, 17)
    return str(value).lower()  # True -> true

def raw_text(rec):
    if rec.wire == LEN:
        return quote(rec.buf[rec.start:rec.end])
    if rec.wire == VARINT:
        return str(rec.value)
    return f"0x{rec.value:0{8 if rec.wire == I32 else 16}x}"

def guess(rec, budget):
    """The records inside a group, or inside a LEN that parses as a message."""
    if rec.wire == SGROUP:
        return rec.group
    if rec.wire != LEN or rec.start == rec.end or budget <= 0:
        return None
    try:
        return read_records(rec.buf, rec.start, rec.end, MAX_DEPTH - budget)
    except DecodeError:
        return None

def block(name, lines):
    yield f"{name} {{"
    yield from ("  " + line for line in lines)
    yield "}"

def raw_lines(records, budget=GUESS_DEPTH):
    for rec in records:
        inner = guess(rec, budget)
        if inner is not None:
            yield from block(rec.number, raw_lines(inner, budget - 1))
        elif rec.wire != EGROUP:
            yield f"{rec.number}: {raw_text(rec)}"

def text_lines(msg, message, schema):
    for _, fld in sorted(message.fields.items()):
        values = msg.get(fld.name, [])
        if is_map(fld, schema):
            values = [{UNKNOWN: [], "key": key, "value": value}
                      for key, value in sorted(dict(values).items())]
        elif fld.name in msg and not fld.repeated:
            values = [values]
            implicit = fld.features["presence"] == IMPLICIT and fld.oneof is None
            # repr() tells -0.0, which is printed, from 0.0.
            if (implicit and fld.kind != "message" and not message.map_entry
                    and repr(values[0]) == repr(default(fld))):
                continue
        for value in values:
            if fld.kind == "message":
                inner = text_lines(value, schema[fld.type_name], schema)
                yield from block(text_name(fld, message), inner)
            else:
                yield f"{fld.name}: {value_text(fld, value, schema)}"
    yield from raw_lines(msg[UNKNOWN])

def text_name(fld, message):
    """A group declared next to its field prints with its type name."""
    scope, _, name = fld.type_name.rpartition(".")
    same = scope == message.name and name.lower() == fld.name
    return name if fld.wire == SGROUP and same else fld.name

# ---- Dump: one row per record ----

HEADER = ("off", "tag", "field", "wire", "len", "payload", "value")

def dump(buf, pos, end, message, schema, level=0):
    records = []
    try:
        read_into(records, buf, pos, end, level)
    finally:  # after an error, first the rows of the records before it
        yield from dump_records(records, message, schema, level, GUESS_DEPTH)

def dump_records(records, message, schema, level, budget):
    for rec in records:
        fld = message.fields.get(rec.number) if message else None
        if rec.wire == EGROUP:
            yield row(rec, level, "end of group", False)
        elif fld is None or not fits(fld, rec.wire):
            inner = guess(rec, budget)
            if inner is None:
                text = ("string " if rec.wire == LEN else "") + raw_text(rec)
            else:
                text = "message" if rec.wire == LEN else "group"
            yield row(rec, level, ("unknown " if message else "") + text, inner is None)
            yield from dump_records(inner or [], None, schema, level + 1, budget - 1)
        else:
            yield row(rec, level, describe(fld, rec, schema), fld.kind != "message")
            sub = schema.get(fld.type_name)
            if rec.wire == SGROUP:
                yield from dump_records(rec.group, sub, schema, level + 1, GUESS_DEPTH)
            elif fld.kind == "message":
                yield from dump(rec.buf, rec.start, rec.end, sub, schema, level + 1)

def describe(fld, rec, schema):
    """The value column of a field that the schema knows."""
    if is_map(fld, schema):
        return f"{fld.name}: map entry"
    kind = fld.type_name.rpartition(".")[2] or fld.kind
    text = f"{fld.name}: {'repeated ' if fld.repeated else ''}{kind}"
    if fld.kind == "message":
        return text
    values = read_values(fld, rec)
    shown = [value_text(fld, value, schema) for value in values]
    if fld.kind == "enum":
        names = schema[fld.type_name].names
        shown = [f"{names.get(value, 'unlisted')} ({value})" for value in values]
    if fld.wire != rec.wire:
        return f"{text} packed [{', '.join(shown)}]"
    return f"{text} {shown[0]}"

def row(rec, level, text, with_payload):
    tag_end = read_varint(rec.buf, rec.pos, rec.start)[1]
    size = payload = ""
    if rec.wire == LEN:
        size = f"{rec.buf[tag_end:rec.start].hex(' ')} = {rec.end - rec.start}"
    if with_payload:
        payload = rec.buf[rec.start:rec.end].hex(" ")
        if rec.wire == LEN and rec.end - rec.start > 8:
            payload = payload[:23] + " .."
    indent = "  " * level
    return (str(rec.pos), indent + rec.buf[rec.pos:tag_end].hex(" "), str(rec.number),
            WIRE[rec.wire], size, payload, indent + text)

def print_table(rows):
    table = [HEADER]
    try:
        for cells in rows:
            table.append(cells)
    finally:  # after an error, first the rows that were read before it
        widths = [max(map(len, column)) for column in zip(*table)]
        for cells in table:
            cells = [cell.ljust(width) for cell, width in zip(cells, widths)]
            for i in (0, 2):  # numbers to the right
                cells[i] = cells[i].strip().rjust(widths[i])
            print("  ".join(cells).rstrip())

def print_lines(lines):
    for line in lines:
        print(line)

def main(args):
    as_text = args[:1] == ["--text"]
    args = args[as_text:]
    if len(args) not in (1, 3):
        sys.exit(__doc__)
    with open(args[0], "rb") as stream:
        buf = stream.read()
    schema = load_schema(args[1]) if args[1:] else {}
    message = schema[args[2]] if schema else None
    try:
        if not as_text:
            print_table(dump(buf, 0, len(buf), message, schema))
        elif schema:
            print_lines(text_lines(decode(buf, schema, args[2]), message, schema))
        else:
            print_lines(raw_lines(read_records(buf, 0, len(buf))))
    except DecodeError as error:
        print(error)
        sys.exit(1)

if __name__ == "__main__":
    main(sys.argv[1:])
```

</details>

<details>
<summary>Output</summary>

```bash
pb/bin/protoc -o metrics.desc --include_imports metrics.proto
python3 pbdump.py cpu_temp.binpb
# -> off  tag     field  wire    len      payload                  value
# ->   0  0a          1  LEN     08 = 8   63 70 75 5f 74 65 6d 70  string "cpu_temp"
# ->  10  10          2  VARINT           80 a0 fd d3 aa 34        1798156800000
# ->  17  1a          3  LEN     0b = 11                           message
# ->  19    0a        1  LEN     04 = 4                              message
# ->  21      68     13  VARINT           6f                           111
# ->  23      73     14  SGROUP                                        group
# ->  24      74     14  EGROUP                                        end of group
# ->  25    12        2  LEN     03 = 3   77 65 62                   string "web"
# ->  30  20          4  VARINT           03                       3
# ->  32  29          5  I64              00 00 00 00 00 c0 44 40  0x4044c00000000000
python3 pbdump.py cpu_temp.binpb metrics.desc metrics.Sample
# -> off  tag   field  wire    len      payload                  value
# ->   0  0a        1  LEN     08 = 8   63 70 75 5f 74 65 6d 70  name: string "cpu_temp"
# ->  10  10        2  VARINT           80 a0 fd d3 aa 34        time_ms: int64 1798156800000
# ->  17  1a        3  LEN     0b = 11                           labels: map entry
# ->  19    0a      1  LEN     04 = 4   68 6f 73 74                key: string "host"
# ->  25    12      2  LEN     03 = 3   77 65 62                   value: string "web"
# ->  30  20        4  VARINT           03                       unit: Unit UNIT_CELSIUS (3)
# ->  32  29        5  I64              00 00 00 00 00 c0 44 40  gauge: double 41.5
pb/bin/protoc --decode_raw < cpu_temp.binpb | tee raw.txt
# -> 1: "cpu_temp"
# -> 2: 1798156800000
# -> 3 {
# ->   1 {
# ->     13: 111
# ->     14 {
# ->     }
# ->   }
# ->   2: "web"
# -> }
# -> 4: 3
# -> 5: 0x4044c00000000000
python3 pbdump.py --text cpu_temp.binpb | diff raw.txt - && echo same: decode_raw cpu_temp.binpb
# -> same: decode_raw cpu_temp.binpb
pb/bin/protoc --decode=metrics.Sample metrics.proto < cpu_temp.binpb | tee sample.txt
# -> name: "cpu_temp"
# -> time_ms: 1798156800000
# -> labels {
# ->   key: "host"
# ->   value: "web"
# -> }
# -> unit: UNIT_CELSIUS
# -> gauge: 41.5
python3 pbdump.py --text cpu_temp.binpb metrics.desc metrics.Sample | diff sample.txt - && echo same: decode cpu_temp.binpb
# -> same: decode cpu_temp.binpb
```

</details>

Cột `off` là offset của field, cột `payload` là các byte của giá trị, còn `tag` và `wire` là chủ đề của mục 3.1.

Lần chạy thứ hai có schema, nên mỗi dòng có tên field và giá trị đúng kiểu. Lần đầu không có schema, và cho thấy những gì mất đi. Tên field thành số hiệu. Số 41.5 thành `0x4044c00000000000`, vì byte không cho biết đó là `double`. Còn chuỗi `host` bị in thành một message.

Chuỗi và message lồng được ghi giống hệt nhau: một độ dài rồi tới các byte. Không có schema thì chỉ còn cách đoán: đoạn byte nào đọc được trọn vẹn như một message thì in thành message. Bốn byte của `host` tình cờ đọc được như vậy. `protoc --decode_raw` cũng đoán như thế, và hai chương trình in ra cùng một văn bản. Mục 3.5 xem lại bốn byte này.

Hai dòng `same` là kết quả của `diff`: với và không có schema, chương trình Python in đúng những gì `protoc` in.

## 3. Wire format

Định dạng byte của Protobuf gọi là wire format. Mục này đi từ record, đơn vị của mọi message, tới cách ghi từng loại field. Các byte trên hình và trong bảng lấy từ output của các lab.

### 3.1. Record và tag

Một message đã serialize là một dãy record đặt liền nhau ([encoding.md dòng 102-111](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L102-L111)). Không có phần đầu, không có dấu phân cách, không có dấu kết thúc. Một field đơn được đặt ứng với một record, còn danh sách và map có thể gồm nhiều record (mục 3.6 và 3.7). Mỗi record có hai phần:

- **Tag**: số hiệu field, và wire type, một mã cho biết phần giá trị dài bao nhiêu.
- **Giá trị** (payload): các byte của giá trị. Với wire type LEN, giá trị có thêm một độ dài đứng trước.

Hình dưới đây tách 41 byte của `Sample` ở mục 2.2 thành năm record. Cột Ý nghĩa ghi tên của wire type. LEN có một độ dài đứng trước nội dung, VARINT là một số nguyên dài 1 tới 10 byte, và I64 là đúng 8 byte. Bảng ở phía dưới liệt kê đủ sáu loại:

<p align="center">
  <img src="images/record.svg" alt="Năm record của 41 byte, tag tách thành số hiệu field và wire type">
</p>

Tag là một số nguyên ([encoding.md dòng 126-129](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L126-L129)):

$$\text{tag} = \text{field number} \cdot 2^{3} + \text{wire type}$$

Ở record đầu, `0a` là `00001010` trong hệ nhị phân. Ba bit cuối `010` là wire type 2, phần còn lại `00001` là field 1. Có sáu wire type ([encoding.md dòng 115-124](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L115-L124)):

<div align="center">

| Wire type | Tên | Phần sau tag | Kiểu khai báo trong schema |
|---:|:---|:---|:---|
| 0 | VARINT | Một varint, 1 tới 10 byte | `int32`, `int64`, `uint32`, `uint64`, `sint32`, `sint64`, `bool`, enum |
| 1 | I64 | Đúng 8 byte | `fixed64`, `sfixed64`, `double` |
| 2 | LEN | Độ dài, rồi đúng từng ấy byte | `string`, `bytes`, message lồng, danh sách packed |
| 3 | SGROUP | Các record nằm trong group | Dấu mở của group (mục 3.9) |
| 4 | EGROUP | Không có gì | Dấu đóng của group |
| 5 | I32 | Đúng 4 byte | `fixed32`, `sfixed32`, `float` |

</div>

Wire type không phải kiểu của field. `int64`, `bool` và enum đều là VARINT, nên hai byte `20 03` không cho biết field 4 là số, `bool` hay enum. Wire type chỉ trả lời một câu hỏi: record này kết thúc ở đâu? Nhờ vậy bên đọc bỏ qua được record của một field nó không biết, rồi đọc tiếp record sau (mục 4.2).

Tag được ghi dưới dạng varint, nên số hiệu nhỏ cho tag ngắn. Trong một tag một byte, một bit là bit nối tiếp của varint và ba bit là wire type. Còn lại bốn bit cho số hiệu, tức từ 1 tới 15. Đó là lý do field hay được ghi nên có số hiệu từ 1 tới 15 (mục 2.1).

### 3.2. Varint

Varint là cách ghi số nguyên không dấu tới 64 bit bằng 1 tới 10 byte, số càng nhỏ thì càng ít byte ([encoding.md dòng 58-66](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L58-L66)). Tag, độ dài và mọi giá trị kiểu VARINT đều dùng nó. Mỗi byte mang 7 bit của giá trị. Bit cao nhất là bit nối tiếp (continuation bit): 1 khi còn byte sau, 0 ở byte cuối. Nhóm 7 bit thấp nhất đứng trước ([dòng 86-87](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L86-L87)). LevelDB cũng ghi số trong file của nó theo cách này ([storage.md mục 4.1](../../../../../database/leveldb/storage/storage.md#41-fixed-width-và-varint)).

Hình dưới đây tách sáu byte của `time_ms`, ở offset 11 của `Sample`:

<p align="center">
  <img src="images/varint.svg" alt="Sáu byte varint của time_ms tách thành bit nối tiếp và các nhóm 7 bit">
</p>

Với $m$ là số byte và $b_k$ là 7 bit thấp của byte thứ $k$, trong đó $k$ đi từ 1 tới $m$, giá trị là

$$\text{value} = \sum_{k=1}^{m} b_k \cdot 128^{k-1}$$

Hàm đọc varint của chương trình ở mục 2.4 làm đúng phép cộng đó, và chặn ở 10 byte:

```python
def read_varint(buf, pos, end):
    value = 0
    for i in range(10):
        if pos + i >= end:
            raise DecodeError(pos, "truncated varint")
        byte = buf[pos + i]
        value |= (byte & 0x7F) << (7 * i)
        if byte < 0x80:
            return value & 0xFFFFFFFFFFFFFFFF, pos + i + 1
    raise DecodeError(pos, "varint longer than 10 bytes")
```

Chương trình C++ dưới đây in byte mà class sinh ra ghi cho tag và cho mọi kiểu số, kể cả những giá trị nằm ở ranh giới giữa hai độ dài. Chương trình Python đi kèm tính lại từng dòng từ kiểu và giá trị. Các mục 3.3 và 3.4 cũng dùng output này:

<details>
<summary>Code (numbers.proto)</summary>

```cpp
// One field for every numeric type, and one field for every length of a tag.
edition = "2024";

package numbers;

enum Level {
  LEVEL_UNSPECIFIED = 0;
  LEVEL_HIGH = 1;
  LEVEL_LOW = -1;
}

message Numbers {
  int32 int32_value = 1;
  int64 int64_value = 2;
  uint32 uint32_value = 3;
  uint64 uint64_value = 4;
  sint32 sint32_value = 5;
  sint64 sint64_value = 6;
  bool bool_value = 7;
  Level enum_value = 8;
  fixed32 fixed32_value = 9;
  sfixed32 sfixed32_value = 10;
  float float_value = 11;
  fixed64 fixed64_value = 12;
  sfixed64 sfixed64_value = 13;
  double double_value = 14;
}

message Tags {
  bool f1 = 1;
  bool f15 = 15;
  bool f16 = 16;
  bool f2047 = 2047;
  bool f2048 = 2048;
  bool f262143 = 262143;
  bool f262144 = 262144;
  bool f33554431 = 33554431;
  bool f33554432 = 33554432;
  bool f536870911 = 536870911;
}
```

</details>

<details>
<summary>Code (numbers.cpp)</summary>

```cpp
// Prints the bytes that the generated classes write for tags and numbers.
//   bash mk.sh numbers.cpp numbers.proto && ./numbers
#include <google/protobuf/text_format.h>

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

#include "lab.hpp"
#include "numbers.pb.h"

// The bytes of a message in which only the field <type>_value is set.
std::string record(const std::string& type, const std::string& value) {
  numbers::Numbers message;
  auto* field = message.GetDescriptor()->FindFieldByName(type + "_value");
  if (!google::protobuf::TextFormat::ParseFieldValueFromString(value, field,
                                                               &message)) {
    throw std::invalid_argument(type + " " + value);
  }
  return message.SerializeAsString();
}

// Without the tag, which is one byte for every field of Numbers.
std::string payload(const std::string& type, const std::string& value) {
  return record(type, value).substr(1);
}

void title(const char* text, const char* type, const char* value) {
  std::printf("\n%s\n  %-8s  %20s  %-32s  %s\n", text, type, value, "bytes", "size");
}

void row(const std::string& type, const std::string& value, const std::string& bytes) {
  std::printf("  %-8s  %20s  %-32s  %4zu\n", type.c_str(), value.c_str(),
              hex(bytes).c_str(), bytes.size());
}

void tags() {
  title("Tag of a VARINT field", "", "field number");
  auto* message_type = numbers::Tags::descriptor();
  for (int i = 0; i < message_type->field_count(); i++) {
    auto* field = message_type->field(i);
    numbers::Tags message;
    message.GetReflection()->SetBool(&message, field, true);
    std::string bytes = message.SerializeAsString();
    bytes.pop_back();  // the payload 01
    row("tag", std::to_string(field->number()), bytes);
  }
}

void varints() {
  title("Varint, without a tag", "", "value");
  for (const char* value : {"0", "1"}) row("varint", value, payload("uint64", value));
  for (int bits = 7; bits <= 63; bits += 7) {
    uint64_t limit = uint64_t{1} << bits;
    for (uint64_t value : {limit - 1, limit}) {
      std::string text = std::to_string(value);
      row("varint", text, payload("uint64", text));
    }
  }
  std::string max = std::to_string(UINT64_MAX);
  row("varint", max, payload("uint64", max));
}

void signed_sizes() {
  std::printf("\nSigned numbers: bytes of the payload\n");
  std::printf("  %11s  int32  int64  sint32  sint64\n", "value");
  for (const char* value : {"1", "63", "64", "2147483647", "-1", "-2", "-64", "-65",
                            "-2147483648"}) {
    std::printf("  %11s  %5zu  %5zu  %6zu  %6zu\n", value,
                payload("int32", value).size(), payload("int64", value).size(),
                payload("sint32", value).size(), payload("sint64", value).size());
  }
}

int main() {
  std::printf("Bytes written by the generated classes of numbers.proto\n");
  tags();
  varints();
  signed_sizes();

  title("Signed numbers: whole record", "type", "value");
  for (const char* value : {"64", "-1", "-65", "-2147483648"}) {
    for (const char* type : {"int32", "int64", "sint32", "sint64"}) {
      row(type, value, record(type, value));
    }
  }

  title("Bool and enum: whole record", "type", "value");
  for (const char* value : {"false", "true"}) {
    row("bool", value, record("bool", value));
  }
  for (const char* value : {"1", "-1"}) row("enum", value, record("enum", value));

  title("Varint or fixed size: whole record", "type", "value");
  for (const char* value : {"268435455", "268435456"}) {
    for (const char* type : {"uint32", "fixed32"}) {
      row(type, value, record(type, value));
    }
  }
  for (const char* value : {"72057594037927935", "72057594037927936",
                            "1798156800000000000"}) {
    for (const char* type : {"uint64", "fixed64"}) {
      row(type, value, record(type, value));
    }
  }
  for (const char* type : {"sfixed32", "sfixed64"}) {
    row(type, "-1", record(type, "-1"));
  }
  for (const char* value : {"41.5", "0.1"}) {
    for (const char* type : {"float", "double"}) row(type, value, record(type, value));
  }
}
```

</details>

<details>
<summary>Code (numbers_check.py)</summary>

```python
"""Computes the bytes printed by ./numbers again, from the type and the value.

  ./numbers | tee numbers.txt && python3 numbers_check.py numbers.txt
"""
import re
import struct
import sys

VARINT, I64, I32 = 0, 1, 5
FIELDS = dict(int32=1, int64=2, uint32=3, uint64=4, sint32=5, sint64=6, bool=7, enum=8,
              fixed32=9, sfixed32=10, float=11, fixed64=12, sfixed64=13, double=14)
FIXED = dict(fixed32=(I32, "<I"), sfixed32=(I32, "<i"), float=(I32, "<f"),
             fixed64=(I64, "<Q"), sfixed64=(I64, "<q"), double=(I64, "<d"))

def varint(number):
    out = bytearray()
    while number >= 0x80:
        out.append(number & 0x7F | 0x80)
        number >>= 7
    out.append(number)
    return bytes(out)

def tag(field, wire):
    return varint(field << 3 | wire)

def payload(kind, text):
    if kind in ("float", "double"):
        return struct.pack(FIXED[kind][1], float(text))
    if kind == "bool":
        return varint(["false", "true"].index(text))
    number = int(text)
    if kind in FIXED:
        return struct.pack(FIXED[kind][1], number)
    if kind == "sint32":
        number = (number << 1) ^ (number >> 31)
    if kind == "sint64":
        number = (number << 1) ^ (number >> 63)
    return varint(number & 0xFFFFFFFFFFFFFFFF)  # -1 becomes 2^64 - 1

def encode(kind, text):
    if kind == "tag":
        return tag(int(text), VARINT)
    if kind == "varint":
        return varint(int(text))
    wire = FIXED[kind][0] if kind in FIXED else VARINT
    return tag(FIELDS[kind], wire) + payload(kind, text)

def expected(cells):
    """The cells that ./numbers should have printed, None for a heading."""
    kind, text = cells[:2]
    if kind in ("tag", "varint") or kind in FIELDS:
        data = encode(kind, text)
        return [kind, text, data.hex(" "), str(len(data))]
    if re.fullmatch(r"-?\d+", kind):  # a line of the table with four sizes
        kinds = ("int32", "int64", "sint32", "sint64")
        return [kind] + [str(len(payload(name, kind))) for name in kinds]
    return None

checked = equal = 0
with open(sys.argv[1]) as lines:
    for line in lines:
        cells = re.split(r" {2,}", line.strip())
        want = expected(cells) if len(cells) > 1 else None
        if want:
            checked += 1
            equal += cells == want
            if cells != want:
                print("different:", line.rstrip(), "expected:", want)
print(f"{checked} lines computed again, {equal} equal")
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh numbers.cpp numbers.proto
./numbers | tee numbers.txt
# -> Bytes written by the generated classes of numbers.proto
# ->
# -> Tag of a VARINT field
# ->                     field number  bytes                             size
# ->   tag                          1  08                                   1
# ->   tag                         15  78                                   1
# ->   tag                         16  80 01                                2
# ->   tag                       2047  f8 7f                                2
# ->   tag                       2048  80 80 01                             3
# ->   tag                     262143  f8 ff 7f                             3
# ->   tag                     262144  80 80 80 01                          4
# ->   tag                   33554431  f8 ff ff 7f                          4
# ->   tag                   33554432  80 80 80 80 01                       5
# ->   tag                  536870911  f8 ff ff ff 0f                       5
# ->
# -> Varint, without a tag
# ->                            value  bytes                             size
# ->   varint                       0  00                                   1
# ->   varint                       1  01                                   1
# ->   varint                     127  7f                                   1
# ->   varint                     128  80 01                                2
# ->   varint                   16383  ff 7f                                2
# ->   varint                   16384  80 80 01                             3
# ->   varint                 2097151  ff ff 7f                             3
# ->   varint                 2097152  80 80 80 01                          4
# ->   varint               268435455  ff ff ff 7f                          4
# ->   varint               268435456  80 80 80 80 01                       5
# ->   varint             34359738367  ff ff ff ff 7f                       5
# ->   varint             34359738368  80 80 80 80 80 01                    6
# ->   varint           4398046511103  ff ff ff ff ff 7f                    6
# ->   varint           4398046511104  80 80 80 80 80 80 01                 7
# ->   varint         562949953421311  ff ff ff ff ff ff 7f                 7
# ->   varint         562949953421312  80 80 80 80 80 80 80 01              8
# ->   varint       72057594037927935  ff ff ff ff ff ff ff 7f              8
# ->   varint       72057594037927936  80 80 80 80 80 80 80 80 01           9
# ->   varint     9223372036854775807  ff ff ff ff ff ff ff ff 7f           9
# ->   varint     9223372036854775808  80 80 80 80 80 80 80 80 80 01       10
# ->   varint    18446744073709551615  ff ff ff ff ff ff ff ff ff 01       10
# ->
# -> Signed numbers: bytes of the payload
# ->         value  int32  int64  sint32  sint64
# ->             1      1      1       1       1
# ->            63      1      1       1       1
# ->            64      1      1       2       2
# ->    2147483647      5      5       5       5
# ->            -1     10     10       1       1
# ->            -2     10     10       1       1
# ->           -64     10     10       1       1
# ->           -65     10     10       2       2
# ->   -2147483648     10     10       5       5
# ->
# -> Signed numbers: whole record
# ->   type                     value  bytes                             size
# ->   int32                       64  08 40                                2
# ->   int64                       64  10 40                                2
# ->   sint32                      64  28 80 01                             3
# ->   sint64                      64  30 80 01                             3
# ->   int32                       -1  08 ff ff ff ff ff ff ff ff ff 01    11
# ->   int64                       -1  10 ff ff ff ff ff ff ff ff ff 01    11
# ->   sint32                      -1  28 01                                2
# ->   sint64                      -1  30 01                                2
# ->   int32                      -65  08 bf ff ff ff ff ff ff ff ff 01    11
# ->   int64                      -65  10 bf ff ff ff ff ff ff ff ff 01    11
# ->   sint32                     -65  28 81 01                             3
# ->   sint64                     -65  30 81 01                             3
# ->   int32              -2147483648  08 80 80 80 80 f8 ff ff ff ff 01    11
# ->   int64              -2147483648  10 80 80 80 80 f8 ff ff ff ff 01    11
# ->   sint32             -2147483648  28 ff ff ff ff 0f                    6
# ->   sint64             -2147483648  30 ff ff ff ff 0f                    6
# ->
# -> Bool and enum: whole record
# ->   type                     value  bytes                             size
# ->   bool                     false  38 00                                2
# ->   bool                      true  38 01                                2
# ->   enum                         1  40 01                                2
# ->   enum                        -1  40 ff ff ff ff ff ff ff ff ff 01    11
# ->
# -> Varint or fixed size: whole record
# ->   type                     value  bytes                             size
# ->   uint32               268435455  18 ff ff ff 7f                       5
# ->   fixed32              268435455  4d ff ff ff 0f                       5
# ->   uint32               268435456  18 80 80 80 80 01                    6
# ->   fixed32              268435456  4d 00 00 00 10                       5
# ->   uint64       72057594037927935  20 ff ff ff ff ff ff ff 7f           9
# ->   fixed64      72057594037927935  61 ff ff ff ff ff ff ff 00           9
# ->   uint64       72057594037927936  20 80 80 80 80 80 80 80 80 01       10
# ->   fixed64      72057594037927936  61 00 00 00 00 00 00 00 01           9
# ->   uint64     1798156800000000000  20 80 80 d0 93 d2 c2 95 fa 18       10
# ->   fixed64    1798156800000000000  61 00 00 74 22 15 56 f4 18           9
# ->   sfixed32                    -1  55 ff ff ff ff                       5
# ->   sfixed64                    -1  69 ff ff ff ff ff ff ff ff           9
# ->   float                     41.5  5d 00 00 26 42                       5
# ->   double                    41.5  71 00 00 00 00 00 c0 44 40           9
# ->   float                      0.1  5d cd cc cc 3d                       5
# ->   double                     0.1  71 9a 99 99 99 99 99 b9 3f           9
python3 numbers_check.py numbers.txt
# -> 76 lines computed again, 76 equal
```

</details>

Chương trình Python tính lại 76 dòng và cả 76 đều khớp. Một varint dài $m$ byte chứa $7m$ bit, nên độ dài tăng thêm một byte ở mỗi mốc $2^{7}$, $2^{14}$, $2^{21}$ và cứ thế tiếp. Trong tag, ba bit dành cho wire type, nên mốc của số hiệu field thấp hơn $2^3$ lần:

<div align="center">

| Số byte | Giá trị lớn nhất | Số hiệu field lớn nhất của tag |
|---:|---:|---:|
| 1 | 127 | 15 |
| 2 | 16383 | 2047 |
| 3 | 2097151 | 262143 |
| 4 | 268435455 | 33554431 |
| 5 | 34359738367 | 536870911 |

</div>

Số hiệu lớn nhất là 536870911. Tag của nó là `0xfffffff8`, vừa đủ 32 bit, nên tag dài tối đa 5 byte. Với giá trị, chín byte chứa được 63 bit, nên số từ $2^{63}$ trở lên cần byte thứ mười. Byte đó chỉ còn mang một bit, và trong output nó là `01`.

Class sinh ra ghi mỗi số ở dạng ngắn nhất. Bên đọc vẫn có thể gặp các dạng khác, vì có bên ghi cố ý dùng dạng dài hơn, như thư viện ở mục 7.3. Lab dưới đây đưa những varint mà class sinh ra không tạo ra cho cả class đó lẫn chương trình Python đọc:

<details>
<summary>Code (odd.cpp)</summary>

```cpp
// Parses one message per input line (hex) and prints the value of its field and
// the bytes that the class writes for it. odd.py runs this program.
//   bash mk.sh odd.cpp numbers.proto
#include <google/protobuf/text_format.h>

#include <iostream>
#include <string>
#include <vector>

#include "lab.hpp"
#include "numbers.pb.h"

int main() {
  std::string line;
  while (std::getline(std::cin, line)) {
    numbers::Numbers message;
    if (!message.ParseFromString(unhex(line))) {
      std::cout << "fails\n";
      continue;
    }
    std::vector<const google::protobuf::FieldDescriptor*> fields;
    message.GetReflection()->ListFields(message, &fields);
    std::string value;
    google::protobuf::TextFormat::PrintFieldValueToString(message, fields.at(0), -1,
                                                          &value);
    std::cout << value << " " << hex(message.SerializeAsString()) << "\n";
  }
}
```

</details>

<details>
<summary>Code (odd.py)</summary>

```python
"""Gives number bytes that no normal writer makes to ./odd and to pbdump.py.

  pb/bin/protoc -o numbers.desc numbers.proto && python3 odd.py
"""
import subprocess

import pbdump

CASES = (
    ("150 in 2, 3, 4 and 10 bytes",
     ("uint32", "96 01"),
     ("uint32", "96 81 00"),
     ("uint32", "96 81 80 00"),
     ("uint32", "96 81" + " 80" * 7 + " 00")),
    ("2^32 + 150",
     ("int32", "96 81 80 80 10"),
     ("int64", "96 81 80 80 10")),
    ("2^32 - 1 in 5 bytes, then -1 in 10 bytes",
     ("int32", "ff ff ff ff 0f"),
     ("int64", "ff ff ff ff 0f"),
     ("int32", "ff " * 9 + "01"),
     ("int64", "ff " * 9 + "01")),
    ("Byte 10 is larger than 1",
     ("uint64", "96 81" + " 80" * 7 + " 02"),
     ("int64", "ff " * 9 + "7f")),
    ("11 bytes",
     ("uint32", "96 81" + " 80" * 8 + " 00"),
     ("uint64", "96 81" + " 80" * 8 + " 00")),
    ("Bool: 2, 2^32, and 0 in 2 bytes",
     ("bool", "02"),
     ("bool", "80 80 80 80 10"),
     ("bool", "80 00")),
    ("ZigZag number 2^32 + 3",
     ("sint32", "83 80 80 80 10"),
     ("sint64", "83 80 80 80 10")),
    ("Enum: 7, 2^31, 2^32 + 1",
     ("enum", "07"),
     ("enum", "80 80 80 80 08"),
     ("enum", "81 80 80 80 10")),
)

schema = pbdump.load_schema("numbers.desc")
fields = {fld.name: (number, fld)
          for number, fld in schema["numbers.Numbers"].fields.items()}

def run_cpp(message):
    """The value and the payload written again, or ("fails", "")."""
    done = subprocess.run(["./odd"], input=message.hex(), capture_output=True,
                          text=True, check=True)
    value, _, written = done.stdout.strip().partition(" ")
    return value, written[3:]  # without the tag

def run_pbdump(message, fld):
    """The value, or "fails" and the reason."""
    try:
        value = pbdump.decode(message, schema, "numbers.Numbers")[fld.name]
        return pbdump.value_text(fld, value, schema), ""
    except pbdump.DecodeError as error:
        return "fails", error.reason

def show(*cells):
    print("  {:6}  {:32}  {:>11}  {:>11}  {}".format(*cells).rstrip())

total = same = 0
show("type", "payload", "C++", "pbdump", "payload written again by C++")
for title, *cases in CASES:
    print(title)
    for kind, payload in cases:
        number, fld = fields[kind + "_value"]
        message = bytes([number << 3]) + bytes.fromhex(payload)
        cpp, written = run_cpp(message)
        ours, reason = run_pbdump(message, fld)
        show(kind, payload, cpp, ours, written or f"({reason})")
        total += 1
        same += cpp == ours
print(f"{total} cases, C++ and pbdump agree on {same}")
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh odd.cpp numbers.proto
pb/bin/protoc -o numbers.desc numbers.proto
python3 odd.py
# ->   type    payload                                   C++       pbdump  payload written again by C++
# -> 150 in 2, 3, 4 and 10 bytes
# ->   uint32  96 01                                     150          150  96 01
# ->   uint32  96 81 00                                  150          150  96 01
# ->   uint32  96 81 80 00                               150          150  96 01
# ->   uint32  96 81 80 80 80 80 80 80 80 00             150          150  96 01
# -> 2^32 + 150
# ->   int32   96 81 80 80 10                            150          150  96 01
# ->   int64   96 81 80 80 10                     4294967446   4294967446  96 81 80 80 10
# -> 2^32 - 1 in 5 bytes, then -1 in 10 bytes
# ->   int32   ff ff ff ff 0f                             -1           -1  ff ff ff ff ff ff ff ff ff 01
# ->   int64   ff ff ff ff 0f                     4294967295   4294967295  ff ff ff ff 0f
# ->   int32   ff ff ff ff ff ff ff ff ff 01              -1           -1  ff ff ff ff ff ff ff ff ff 01
# ->   int64   ff ff ff ff ff ff ff ff ff 01              -1           -1  ff ff ff ff ff ff ff ff ff 01
# -> Byte 10 is larger than 1
# ->   uint64  96 81 80 80 80 80 80 80 80 02             150          150  96 01
# ->   int64   ff ff ff ff ff ff ff ff ff 7f              -1           -1  ff ff ff ff ff ff ff ff ff 01
# -> 11 bytes
# ->   uint32  96 81 80 80 80 80 80 80 80 80 00        fails        fails  (varint longer than 10 bytes)
# ->   uint64  96 81 80 80 80 80 80 80 80 80 00        fails        fails  (varint longer than 10 bytes)
# -> Bool: 2, 2^32, and 0 in 2 bytes
# ->   bool    02                                       true         true  01
# ->   bool    80 80 80 80 10                           true         true  01
# ->   bool    80 00                                   false        false  00
# -> ZigZag number 2^32 + 3
# ->   sint32  83 80 80 80 10                             -2           -2  03
# ->   sint64  83 80 80 80 10                    -2147483650  -2147483650  83 80 80 80 10
# -> Enum: 7, 2^31, 2^32 + 1
# ->   enum    07                                          7            7  07
# ->   enum    80 80 80 80 08                    -2147483648  -2147483648  80 80 80 80 f8 ff ff ff ff 01
# ->   enum    81 80 80 80 10                     LEVEL_HIGH   LEVEL_HIGH  01
# -> 22 cases, C++ and pbdump agree on 22
```

</details>

Hai bên cho cùng kết quả ở cả 22 ca. Thư viện C++ đọc varint theo năm quy tắc:

<div align="center">

| Quy tắc | Ví dụ trong output |
|:---|:---|
| Nhận dạng dài hơn cần thiết, tới 10 byte | `96 81 00` là 150, bằng `96 01` |
| Từ byte thứ 11 trở đi là lỗi | Parse thất bại |
| Field 32 bit chỉ giữ 32 bit thấp, không báo lỗi | $2^{32} + 150$ đọc vào `int32` ra 150 |
| Bit vượt quá 64 của byte thứ mười bị bỏ, không báo lỗi | Byte thứ mười `02`: kết quả vẫn là 150 |
| `bool` là đúng khi cả số 64 bit khác 0 | $2^{32}$ đọc vào `bool` ra `true` |

</div>

Quy tắc cắt còn 32 bit nằm trong tài liệu, ở phần nói về đổi kiểu field ([editions.md dòng 1081-1085](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1081-L1085)). Vòng lặp đọc dễ theo dõi nhất trong mã nguồn nằm ở [parse_context.cc dòng 505-535](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/parse_context.cc#L505-L535). Trên x86-64, class sinh ra dùng một bản khác của vòng lặp này, viết để chạy nhanh hơn ([varint_shuffle.h dòng 53-55](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/varint_shuffle.h#L53-L55)).

Cột cuối của output cho thấy một hệ quả. Class chỉ giữ con số, không giữ các byte đã đọc, nên khi serialize lại nó ghi dạng ngắn nhất. Parse rồi serialize lại vì vậy có thể cho ra byte khác, và mục 7.1 nói tiếp về chuyện này.

### 3.3. ZigZag

Số âm kiểu `int32` hay `int64` tốn đủ 10 byte. Cả hai kiểu ghi số âm ở dạng bù hai (two's complement) 64 bit, có bit cao nhất là 1 ([encoding.md dòng 171-173](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L171-L173)). Với `int32`, bên ghi mở rộng dấu thành 64 bit trước khi ghi ([coded_stream.h dòng 1227-1229](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/io/coded_stream.h#L1227-L1229)). Trong output ở mục 3.2, -1 kiểu `int32` là chín byte `ff` rồi tới `01`.

`sint32` và `sint64` tránh điều này bằng ZigZag: số âm và số dương được đánh số xen kẽ, nên số có trị tuyệt đối nhỏ cho varint nhỏ ([encoding.md dòng 187-200](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L187-L200)). Với $n$ là giá trị, số được ghi là

$$z(n) = 2n \;\; (n \ge 0), \qquad z(n) = -2n - 1 \;\; (n < 0)$$

Trong code, phép này là `(n << 1) ^ (n >> 31)` cho `sint32` và `(n << 1) ^ (n >> 63)` cho `sint64` ([dòng 203-216](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L203-L216)). Bảng dưới đây lấy số byte của giá trị, không kể tag, từ output ở mục 3.2:

<div align="center">

| Giá trị | ZigZag | `int32`, `int64` (byte) | `sint32`, `sint64` (byte) |
|---:|---:|---:|---:|
| 63 | 126 | 1 | 1 |
| 64 | 128 | 1 | 2 |
| -1 | 1 | 10 | 1 |
| -65 | 129 | 10 | 2 |
| -2147483648 | 4294967295 | 10 | 5 |

</div>

ZigZag dùng một bit cho dấu, nên số dương có thể dài thêm một byte, như 64. Vì vậy chọn `sint` khi field hay có giá trị âm ([editions.md dòng 349-351](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L349-L351)), và `int` khi giá trị gần như luôn dương. `delta` trong `Sample` là một thay đổi, có thể âm hay dương, nên dùng `sint64`: giá trị -3 của nó chỉ tốn một byte `05` (mục 3.8). Khi đọc, `sint32` cắt varint còn 32 bit trước rồi mới giải ZigZag ([editions.md dòng 1086-1092](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1086-L1092)). Trong output ở mục 3.2, $2^{32} + 3$ vì vậy đọc ra -2, giống như 3.

Enum được ghi như `int32` ([encoding.md dòng 160](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L160)). Giá trị enum âm vì vậy cũng tốn 10 byte, như dòng `enum -1` trong output.

> Hai kiểu số có cùng wire type không có nghĩa là đọc thay nhau được. Byte `05` là 5 với `int64` nhưng là -3 với `sint64`, và không byte nào cho biết bên ghi đã dùng kiểu nào. Mục 6.3 thử mọi cặp kiểu.

Tài liệu về wire format không nêu vì sao `int32` được mở rộng tới 64 bit thay vì dừng ở 5 byte. Lab đọc varint ở mục 3.2 gợi ý một lý do. Dạng 5 byte `ff ff ff ff 0f` cho ra -1 với bên đọc `int32`, nhưng cho ra 4294967295 với bên đọc `int64`. Dạng 10 byte cho ra -1 với cả hai. Nhờ đó một field `int32` đổi thành `int64` vẫn đọc đúng các số âm đã ghi trước đó.

### 3.4. Số cố định 32 và 64 bit

`fixed32`, `sfixed32` và `float` chiếm đúng 4 byte. `fixed64`, `sfixed64` và `double` chiếm đúng 8 byte. Tất cả là little-endian, nên `float` và `double` là chính các byte IEEE 754 trong bộ nhớ của máy x86 ([encoding.md dòng 531-537](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L531-L537)).

Dạng cố định ngắn hơn varint khi giá trị thường lớn. Mốc là $2^{28}$ với 4 byte và $2^{56}$ với 8 byte ([editions.md dòng 379-385](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L379-L385)), vì varint 4 byte chứa 28 bit và varint 8 byte chứa 56 bit. Output ở mục 3.2 có cả hai bên của mỗi mốc, tính theo byte và kể cả một byte tag:

<div align="center">

| Giá trị | Varint (byte) | Cố định (byte) |
|---:|---:|---:|
| $2^{28} - 1$, kiểu 32 bit | 5 | 5 |
| $2^{28}$, kiểu 32 bit | 6 | 5 |
| $2^{56} - 1$, kiểu 64 bit | 9 | 9 |
| $2^{56}$, kiểu 64 bit | 10 | 9 |
| 1798156800000000000, kiểu 64 bit | 10 | 9 |

</div>

Dòng cuối là thời điểm 2026-12-25 00:00:00 UTC tính bằng nano giây. Con số này có 61 bit, nên `fixed64` tiết kiệm một byte. Báo cáo ở mục 9 dùng `fixed64` cho mọi thời điểm, tính bằng nano giây.

`float` và `double` không đi qua dạng chữ số thập phân, nên bên đọc nhận lại đúng các bit mà bên ghi có. Trong output, 0.1 kiểu `double` là `9a 99 99 99 99 99 b9 3f`, giá trị gần 0.1 nhất mà `double` biểu diễn được.

### 3.5. String, bytes và message lồng

Wire type LEN ghi một độ dài dạng varint ngay sau tag, rồi đúng từng ấy byte ([encoding.md dòng 237-239](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L237-L239)). `string` và `bytes` được ghi giống nhau: nguyên các byte, không có ký tự thoát và không có byte 0 ở cuối. Khác biệt nằm ở quy tắc, không ở byte: `string` phải là UTF-8 hợp lệ, còn `bytes` chứa gì cũng được ([encoding.md dòng 579-584](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L579-L584)).

Message lồng (submessage) cũng là LEN. Phần sau độ dài là đúng các byte mà message đó có khi serialize riêng ([encoding.md dòng 290-292](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L290-L292)). Lab dưới đây kiểm điều này trên một `Sample` mang histogram độ trễ của một web server. Lab cũng ghi một `Event` dùng hai message có sẵn của Protobuf là `Timestamp` và `Any`:

<details>
<summary>Code (event.proto)</summary>

```cpp
// A message with two messages of the protobuf library inside.
edition = "2024";

package event;

import "google/protobuf/any.proto";
import "google/protobuf/timestamp.proto";

message Event {
  google.protobuf.Timestamp time = 1;
  google.protobuf.Any detail = 2;  // a message of any type
}
```

</details>

<details>
<summary>Code (nested.cpp)</summary>

```cpp
// The bytes of a message inside another message, and of a message inside Any.
//   bash mk.sh nested.cpp metrics.proto event.proto && ./nested
#include <iostream>
#include <string>

#include "event.pb.h"
#include "lab.hpp"
#include "metrics.pb.h"

void latency_sample() {
  metrics::Sample sample;
  sample.set_name("http_latency");
  sample.set_time_ms(1798156800000);  // 2026-12-25 00:00:00 UTC
  (*sample.mutable_labels())["host"] = "web";
  sample.set_unit(metrics::UNIT_SECONDS);
  for (double bound : {0.01, 0.1, 1.0}) {
    sample.mutable_histogram()->add_bounds(bound);
  }
  for (int count : {120, 35, 4, 1}) {
    sample.mutable_histogram()->add_counts(count);
  }

  std::string bytes = sample.SerializeAsString();
  std::string inner = sample.histogram().SerializeAsString();
  save("latency.binpb", bytes);
  size_t pos = bytes.find(inner);
  std::cout << "sample     " << bytes.size() << " bytes\n";
  std::cout << "histogram  " << inner.size() << " bytes, found in the sample at offset "
            << pos << ", after " << hex(bytes.substr(pos - 2, 2)) << "\n";
}

void event_with_any() {
  metrics::Sample sample;
  sample.set_name("queue_len");
  sample.set_delta(-3);

  event::Event event;
  event.mutable_time()->set_seconds(1798156800);  // 2026-12-25 00:00:00 UTC
  event.mutable_time()->set_nanos(500000000);
  bool packed = event.mutable_detail()->PackFrom(sample);
  save("event.binpb", event.SerializeAsString());

  metrics::Sample right;
  metrics::Histogram wrong;
  std::cout << std::boolalpha;
  std::cout << "PackFrom(sample)     " << packed << "\n";
  std::cout << "type_url()           " << event.detail().type_url() << "\n";
  std::cout << "UnpackTo(Sample)     " << event.detail().UnpackTo(&right) << ", name "
            << right.name() << ", delta " << right.delta() << "\n";
  std::cout << "UnpackTo(Histogram)  " << event.detail().UnpackTo(&wrong) << "\n";
}

int main() {
  latency_sample();
  event_with_any();
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh nested.cpp metrics.proto event.proto
./nested
# -> sample     70 bytes
# -> histogram  32 bytes, found in the sample at offset 38, after 3a 20
# -> PackFrom(sample)     true
# -> type_url()           type.googleapis.com/metrics.Sample
# -> UnpackTo(Sample)     true, name queue_len, delta -3
# -> UnpackTo(Histogram)  false
pb/bin/protoc -o metrics.desc --include_imports metrics.proto
python3 pbdump.py latency.binpb metrics.desc metrics.Sample
# -> off  tag   field  wire    len      payload                     value
# ->   0  0a        1  LEN     0c = 12  68 74 74 70 5f 6c 61 74 ..  name: string "http_latency"
# ->  14  10        2  VARINT           80 a0 fd d3 aa 34           time_ms: int64 1798156800000
# ->  21  1a        3  LEN     0b = 11                              labels: map entry
# ->  23    0a      1  LEN     04 = 4   68 6f 73 74                   key: string "host"
# ->  29    12      2  LEN     03 = 3   77 65 62                      value: string "web"
# ->  34  20        4  VARINT           01                          unit: Unit UNIT_SECONDS (1)
# ->  36  3a        7  LEN     20 = 32                              histogram: Histogram
# ->  38    0a      1  LEN     18 = 24  7b 14 ae 47 e1 7a 84 3f ..    bounds: repeated double packed [0.01, 0.1, 1]
# ->  64    12      2  LEN     04 = 4   78 23 04 01                   counts: repeated uint64 packed [120, 35, 4, 1]
pb/bin/protoc -o event.desc --include_imports event.proto
python3 pbdump.py event.binpb event.desc event.Event
# -> off  tag   field  wire    len      payload                     value
# ->   0  0a        1  LEN     0c = 12                              time: Timestamp
# ->   2    08      1  VARINT           80 e4 b6 d9 06                seconds: int64 1798156800
# ->   8    10      2  VARINT           80 ca b5 ee 01                nanos: int32 500000000
# ->  14  12        2  LEN     33 = 51                              detail: Any
# ->  16    0a      1  LEN     22 = 34  74 79 70 65 2e 67 6f 6f ..    type_url: string "type.googleapis.com/metrics.Sample"
# ->  52    12      2  LEN     0d = 13  0a 09 71 75 65 75 65 5f ..    value: bytes "\n\tqueue_len0\005"
python3 pbdump.py event.binpb
# -> off  tag       field  wire    len      payload                     value
# ->   0  0a            1  LEN     0c = 12                              message
# ->   2    08          1  VARINT           80 e4 b6 d9 06                1798156800
# ->   8    10          2  VARINT           80 ca b5 ee 01                500000000
# ->  14  12            2  LEN     33 = 51                              message
# ->  16    0a          1  LEN     22 = 34  74 79 70 65 2e 67 6f 6f ..    string "type.googleapis.com/metrics.Sample"
# ->  52    12          2  LEN     0d = 13                                message
# ->  54      0a        1  LEN     09 = 9                                   message
# ->  56        71     14  I64              75 65 75 65 5f 6c 65 6e           0x6e656c5f65756575
# ->  65      30        6  VARINT           05                              5
```

</details>

Histogram serialize riêng chiếm 32 byte. Chương trình tìm thấy đúng 32 byte đó trong `Sample`, ở offset 38, ngay sau tag `3a` và độ dài `20`, tức 32. Bên trong lại là hai record LEN: ba số `double` của `bounds` và bốn varint của `counts`, ghi theo dạng packed ở mục 3.6.

Độ dài đứng trước nội dung, nên bên ghi phải biết message lồng dài bao nhiêu trước khi ghi byte đầu tiên của nó. Ràng buộc này quyết định cách viết một bộ serialize, và mục 7.2 với 7.3 cho thấy hai cách giải quyết.

Chuỗi và message lồng dùng chung một wire type, nên không có schema thì không phân biệt được chúng. Mục 2.4 đã gặp trường hợp đó với bốn byte `68 6f 73 74` của `host`. Đọc như một message, `68` là tag của field 13 kiểu VARINT và `6f` là giá trị 111. `73` mở một group mang số hiệu 14, còn `74` đóng nó (mục 3.9). Bốn byte vừa khít một message, nên `protoc --decode_raw` in ra message ([text_format.cc dòng 3143-3148](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/text_format.cc#L3143-L3148)). `web` thì vẫn là chuỗi, vì byte đầu `77` có wire type 7, một mã không tồn tại.

Protobuf có sẵn một số message dùng chung, và chúng cũng chỉ là message thường:

- `google.protobuf.Timestamp` gồm `seconds` và `nanos` ([timestamp.proto dòng 134-144](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/timestamp.proto#L134-L144)). Nửa giây sau 2026-12-25 00:00:00 UTC là hai record VARINT, 1798156800 và 500000000, tổng cộng 12 byte.
- `google.protobuf.Any` chứa một message có kiểu bất kỳ: `type_url` mang tên kiểu, `value` mang các byte đã serialize của message đó ([any.proto dòng 42-43](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/any.proto#L42-L43)). Với schema của `Any`, `value` chỉ là `bytes`, nên bên nhận phải có schema của kiểu ghi trong `type_url`. `UnpackTo` so tên kiểu trước. Kiểu không khớp thì nó trả `false` và không đọc `value` ([any_lite.cc dòng 59-66](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/any_lite.cc#L59-L66)).

### 3.6. Repeated và packed

Một field `repeated` chứa danh sách giá trị, và có hai cách ghi:

<div align="center">

| Cách ghi | Byte | Dùng cho |
|:---|:---|:---|
| Expanded | Mỗi phần tử một record, cùng số hiệu | `string`, `bytes`, message lồng, và danh sách số của proto2 |
| Packed | Một record LEN chứa các giá trị nối liền nhau, không có tag riêng | Danh sách số, `bool` và enum, mặc định từ proto3 và edition 2023 |

</div>

Chỉ kiểu số, gồm cả `bool` và enum, mới ghi được dạng packed ([encoding.md dòng 307-315](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L307-L315), [dòng 348-349](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L348-L349)). Lab dưới đây ghi cùng một histogram theo cả hai cách, rồi cho mỗi class đọc byte của class kia:

<details>
<summary>Code (expanded.proto)</summary>

```cpp
// The fields of metrics.Histogram with one record per value, and a list of strings.
edition = "2024";

package expanded;

message Histogram {
  repeated double bounds = 1 [features.repeated_field_encoding = EXPANDED];
  repeated uint64 counts = 2 [features.repeated_field_encoding = EXPANDED];
}

message Hosts {
  repeated string names = 1;
}
```

</details>

<details>
<summary>Code (packed.cpp)</summary>

```cpp
// The bytes of repeated fields: packed, one record per value, and strings.
//   bash mk.sh packed.cpp metrics.proto expanded.proto && ./packed
#include <iostream>
#include <string>

#include "expanded.pb.h"
#include "lab.hpp"
#include "metrics.pb.h"

template <class Histogram>
std::string fill() {
  Histogram histogram;
  for (double bound : {0.01, 0.1, 1.0}) histogram.add_bounds(bound);
  for (int count : {120, 35, 4, 1}) histogram.add_counts(count);
  return histogram.SerializeAsString();
}

template <class Histogram>
void parse(const std::string& title, const std::string& bytes) {
  Histogram histogram;
  bool ok = histogram.ParseFromString(bytes);
  std::cout << title << (ok ? "  ok " : "  error ");
  for (double bound : histogram.bounds()) std::cout << " " << bound;
  std::cout << " |";
  for (uint64_t count : histogram.counts()) std::cout << " " << count;
  std::cout << "\n";
}

int main() {
  std::string packed = fill<metrics::Histogram>();
  std::string expanded = fill<expanded::Histogram>();
  save("packed.binpb", packed);
  save("expanded.binpb", expanded);
  std::cout << "packed    " << packed.size() << " bytes\n";
  std::cout << "expanded  " << expanded.size() << " bytes\n";
  parse<metrics::Histogram>("packed class, expanded bytes", expanded);
  parse<expanded::Histogram>("expanded class, packed bytes", packed);

  // counts in three records: packed 120 and 35, single 300, packed 4 and 1
  std::string mix = unhex("12 02 78 23   10 ac 02   12 02 04 01");
  save("mix.binpb", mix);
  parse<metrics::Histogram>("packed class, mixed bytes   ", mix);
  parse<expanded::Histogram>("expanded class, mixed bytes ", mix);

  expanded::Hosts hosts;
  for (const char* name : {"web", "", "router"}) hosts.add_names(name);
  save("hosts.binpb", hosts.SerializeAsString());

  std::cout << "empty: metrics.Histogram " << metrics::Histogram().ByteSizeLong()
            << " bytes, expanded.Histogram " << expanded::Histogram().ByteSizeLong()
            << " bytes, Hosts " << expanded::Hosts().ByteSizeLong() << " bytes\n";
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh packed.cpp metrics.proto expanded.proto
./packed
# -> packed    32 bytes
# -> expanded  35 bytes
# -> packed class, expanded bytes  ok  0.01 0.1 1 | 120 35 4 1
# -> expanded class, packed bytes  ok  0.01 0.1 1 | 120 35 4 1
# -> packed class, mixed bytes     ok  | 120 35 300 4 1
# -> expanded class, mixed bytes   ok  | 120 35 300 4 1
# -> empty: metrics.Histogram 0 bytes, expanded.Histogram 0 bytes, Hosts 0 bytes
pb/bin/protoc -o metrics.desc --include_imports metrics.proto
pb/bin/protoc -o expanded.desc --include_imports expanded.proto
python3 pbdump.py packed.binpb metrics.desc metrics.Histogram
# -> off  tag  field  wire  len      payload                     value
# ->   0  0a       1  LEN   18 = 24  7b 14 ae 47 e1 7a 84 3f ..  bounds: repeated double packed [0.01, 0.1, 1]
# ->  26  12       2  LEN   04 = 4   78 23 04 01                 counts: repeated uint64 packed [120, 35, 4, 1]
python3 pbdump.py expanded.binpb expanded.desc expanded.Histogram
# -> off  tag  field  wire    len  payload                  value
# ->   0  09       1  I64          7b 14 ae 47 e1 7a 84 3f  bounds: repeated double 0.01
# ->   9  09       1  I64          9a 99 99 99 99 99 b9 3f  bounds: repeated double 0.1
# ->  18  09       1  I64          00 00 00 00 00 00 f0 3f  bounds: repeated double 1
# ->  27  10       2  VARINT       78                       counts: repeated uint64 120
# ->  29  10       2  VARINT       23                       counts: repeated uint64 35
# ->  31  10       2  VARINT       04                       counts: repeated uint64 4
# ->  33  10       2  VARINT       01                       counts: repeated uint64 1
python3 pbdump.py mix.binpb metrics.desc metrics.Histogram
# -> off  tag  field  wire    len     payload  value
# ->   0  12       2  LEN     02 = 2  78 23    counts: repeated uint64 packed [120, 35]
# ->   4  10       2  VARINT          ac 02    counts: repeated uint64 300
# ->   7  12       2  LEN     02 = 2  04 01    counts: repeated uint64 packed [4, 1]
python3 pbdump.py mix.binpb
# -> off  tag   field  wire    len     payload  value
# ->   0  12        2  LEN     02 = 2           message
# ->   2    78     15  VARINT          23         35
# ->   4  10        2  VARINT          ac 02    300
# ->   7  12        2  LEN     02 = 2  04 01    string "\004\001"
python3 pbdump.py hosts.binpb expanded.desc expanded.Hosts
# -> off  tag  field  wire  len     payload            value
# ->   0  0a       1  LEN   03 = 3  77 65 62           names: repeated string "web"
# ->   5  0a       1  LEN   00 = 0                     names: repeated string ""
# ->   7  0a       1  LEN   06 = 6  72 6f 75 74 65 72  names: repeated string "router"
```

</details>

Dạng packed chiếm 32 byte, dạng expanded chiếm 35 byte. Với tag và độ dài một byte, packed tốn 2 byte ngoài phần giá trị, còn expanded tốn một byte tag cho mỗi phần tử. Packed vì vậy ngắn hơn từ phần tử thứ ba.

Bên đọc phải nhận cả hai cách, dù schema của nó khai báo cách nào ([encoding.md dòng 363-365](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L363-L365)). Nó cũng phải nối giá trị của nhiều record packed cùng số hiệu ([dòng 351-354](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L351-L354)). Trong lab, ba record `120 35`, `300` và `4 1` cho ra danh sách `120 35 300 4 1` ở cả hai class. Thứ tự các phần tử được giữ nguyên ([dòng 336-338](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L336-L338)).

Danh sách rỗng không ghi gì cả, kể cả độ dài 0. Bên đọc vì vậy không phân biệt được "danh sách rỗng" với "chưa đặt". Một phần tử rỗng thì vẫn được ghi: chuỗi rỗng trong danh sách `names` là `0a 00`.

### 3.7. Map

Wire format không có kiểu map. `map<string, string> labels = 3` được ghi như một danh sách message lồng, mỗi entry có key ở field 1 và value ở field 2 ([encoding.md dòng 404-428](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L404-L428)). Lab dưới đây đọc byte của map bằng một schema khai báo `repeated Label`, rồi thử năm dạng entry khác thường:

<details>
<summary>Code (label_list.proto)</summary>

```cpp
// Reads the field labels of metrics.Sample as a list of messages, not as a map.
edition = "2024";

package label_list;

message Label {
  string key = 1;
  string value = 2;
}

message Sample {
  repeated Label labels = 3;
}
```

</details>

<details>
<summary>Code (maps.cpp)</summary>

```cpp
// A map on the wire is a repeated message with the fields key = 1 and value = 2.
//   bash mk.sh maps.cpp metrics.proto label_list.proto && ./maps
#include <iostream>
#include <string>

#include "lab.hpp"
#include "label_list.pb.h"
#include "metrics.pb.h"

void parse(const std::string& name, const std::string& bytes) {
  save(name + ".binpb", bytes);
  metrics::Sample sample;
  bool ok = sample.ParseFromString(bytes);
  std::cout << name << (ok ? ": ok" : ": error") << "\n  in   " << hex(bytes)
            << "\n  map ";
  for (const auto& [key, value] : sample.labels()) {
    std::cout << " \"" << key << "\" -> \"" << value << "\"";
  }
  std::cout << "\n  out  " << hex(sample.SerializeAsString()) << "\n";
}

int main() {
  metrics::Sample sample;
  (*sample.mutable_labels())["host"] = "web";
  std::string bytes = sample.SerializeAsString();

  save("label.binpb", bytes);
  std::cout << "map bytes   " << hex(bytes) << "\n";

  label_list::Sample list;
  if (!list.ParseFromString(bytes)) return 1;
  for (const label_list::Label& label : list.labels()) {
    std::cout << "as a list   key " << label.key() << ", value " << label.value()
              << "\n";
  }
  std::cout << "list bytes  " << hex(list.SerializeAsString()) << "\n";

  // Entries that the class for metrics.proto never writes. 6b = k, 76 = v.
  parse("no_value", unhex("1a 03  0a 01 6b"));
  parse("no_key", unhex("1a 03  12 01 76"));
  parse("no_both", unhex("1a 00"));
  parse("twice", unhex("1a 06  0a 01 6b  12 01 76    1a 06  0a 01 6b  12 01 77"));
  parse("swapped", unhex("1a 06  12 01 76  0a 01 6b"));
}
```

</details>

<details>
<summary>Code (decode.py)</summary>

```python
"""Prints what pbdump.decode() reads from each file. Unknown records go under "?".

  python3 decode.py SCHEMA TYPE FILE ...
"""
import sys
import pbdump

schema_file, type_name, *files = sys.argv[1:]
schema = pbdump.load_schema(schema_file)
for name in files:
    with open(name, "rb") as stream:
        print(f"{name:18}", pbdump.decode(stream.read(), schema, type_name))
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh maps.cpp metrics.proto label_list.proto
./maps
# -> map bytes   1a 0b 0a 04 68 6f 73 74 12 03 77 65 62
# -> as a list   key host, value web
# -> list bytes  1a 0b 0a 04 68 6f 73 74 12 03 77 65 62
# -> no_value: ok
# ->   in   1a 03 0a 01 6b
# ->   map  "k" -> ""
# ->   out  1a 05 0a 01 6b 12 00
# -> no_key: ok
# ->   in   1a 03 12 01 76
# ->   map  "" -> "v"
# ->   out  1a 05 0a 00 12 01 76
# -> no_both: ok
# ->   in   1a 00
# ->   map  "" -> ""
# ->   out  1a 04 0a 00 12 00
# -> twice: ok
# ->   in   1a 06 0a 01 6b 12 01 76 1a 06 0a 01 6b 12 01 77
# ->   map  "k" -> "w"
# ->   out  1a 06 0a 01 6b 12 01 77
# -> swapped: ok
# ->   in   1a 06 12 01 76 0a 01 6b
# ->   map  "k" -> "v"
# ->   out  1a 06 0a 01 6b 12 01 76
pb/bin/protoc -o metrics.desc --include_imports metrics.proto
pb/bin/protoc -o label_list.desc --include_imports label_list.proto
python3 pbdump.py label.binpb metrics.desc metrics.Sample
# -> off  tag   field  wire  len      payload      value
# ->   0  1a        3  LEN   0b = 11               labels: map entry
# ->   2    0a      1  LEN   04 = 4   68 6f 73 74    key: string "host"
# ->   8    12      2  LEN   03 = 3   77 65 62       value: string "web"
python3 pbdump.py label.binpb label_list.desc label_list.Sample
# -> off  tag   field  wire  len      payload      value
# ->   0  1a        3  LEN   0b = 11               labels: repeated Label
# ->   2    0a      1  LEN   04 = 4   68 6f 73 74    key: string "host"
# ->   8    12      2  LEN   03 = 3   77 65 62       value: string "web"
python3 decode.py metrics.desc metrics.Sample no_value.binpb no_key.binpb no_both.binpb twice.binpb swapped.binpb
# -> no_value.binpb     {'?': [], 'labels': {'k': ''}}
# -> no_key.binpb       {'?': [], 'labels': {'': 'v'}}
# -> no_both.binpb      {'?': [], 'labels': {'': ''}}
# -> twice.binpb        {'?': [], 'labels': {'k': 'w'}}
# -> swapped.binpb      {'?': [], 'labels': {'k': 'v'}}
```

</details>

Map và danh sách message cho ra cùng 13 byte. Năm entry khác thường đều được nhận:

<div align="center">

| Entry nhận được | Kết quả | Quy tắc |
|:---|:---|:---|
| Thiếu value | `"k" -> ""` | Phần thiếu lấy giá trị mặc định |
| Thiếu key | `"" -> "v"` | Như trên |
| Rỗng, `1a 00` | `"" -> ""` | Như trên |
| Hai entry cùng key | `"k" -> "w"` | Entry đến sau thay entry đến trước ([editions.md dòng 1668-1669](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1668-L1669)) |
| Value đứng trước key | `"k" -> "v"` | Thứ tự hai record trong entry không quan trọng |

</div>

Khi ghi lại, C++ ghi đủ cả key lẫn value, kể cả khi chúng rỗng ([map_type_handler.h dòng 344-355](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/map_type_handler.h#L344-L355)). `1a 00` vì vậy thành `1a 04 0a 00 12 00`. Ngôn ngữ khác có thể bỏ value rỗng ([editions.md dòng 1671-1674](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1671-L1674)).

Key là số nguyên, `bool` hay `string`. Value là kiểu bất kỳ trừ map ([editions.md dòng 1648-1651](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1648-L1651)). Thứ tự của các entry trong byte không xác định, và mục 7.1 cho thấy hậu quả.

### 3.8. Oneof

Byte cũng không cho biết một field thuộc oneof. Mỗi field trong oneof, gọi là một member, được ghi như một field thường ([encoding.md dòng 369-371](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L369-L371)). Quy tắc "tối đa một member" do bên đọc giữ: member đến sau xóa member đến trước ([editions.md dòng 1572-1583](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1572-L1583)). Lab dưới đây đưa cho class và cho chương trình Python những message có nhiều member:

<details>
<summary>Code</summary>

```cpp
// The bytes of a oneof, and which value stays when the input holds several.
//   bash mk.sh oneof.cpp metrics.proto && ./oneof
#include <iostream>
#include <string>

#include "lab.hpp"
#include "metrics.pb.h"

void show(const std::string& title, const metrics::Sample& sample) {
  std::string bytes = sample.SerializeAsString();
  std::cout << title << "  value_case " << sample.value_case() << ", " << bytes.size()
            << " bytes  " << hex(bytes) << "\n";
}

void parse(const std::string& name, const std::string& bytes) {
  save(name + ".binpb", bytes);
  metrics::Sample sample;
  bool ok = sample.ParseFromString(bytes);
  std::cout << name << (ok ? ": ok" : ": error") << "\n  in   " << hex(bytes) << "\n";
  show("  out", sample);
}

int main() {
  metrics::Sample sample;
  show("no value ", sample);
  sample.set_gauge(0.0);
  show("gauge 0.0", sample);
  sample.set_delta(-3);
  show("delta -3 ", sample);

  std::string gauge = unhex("29  00 00 00 00 00 c0 44 40");  // 41.5
  std::string delta = unhex("30  05");                       // -3
  std::string first = unhex("3a 03  12 01 03");              // counts: 3
  std::string second = unhex("3a 04  12 02 05 01");          // counts: 5, 1
  parse("gauge_delta", gauge + delta);
  parse("delta_gauge", delta + gauge);
  parse("two_parts", first + second);
  parse("interrupted", first + gauge + second);
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh oneof.cpp metrics.proto
./oneof
# -> no value   value_case 0, 0 bytes
# -> gauge 0.0  value_case 5, 9 bytes  29 00 00 00 00 00 00 00 00
# -> delta -3   value_case 6, 2 bytes  30 05
# -> gauge_delta: ok
# ->   in   29 00 00 00 00 00 c0 44 40 30 05
# ->   out  value_case 6, 2 bytes  30 05
# -> delta_gauge: ok
# ->   in   30 05 29 00 00 00 00 00 c0 44 40
# ->   out  value_case 5, 9 bytes  29 00 00 00 00 00 c0 44 40
# -> two_parts: ok
# ->   in   3a 03 12 01 03 3a 04 12 02 05 01
# ->   out  value_case 7, 7 bytes  3a 05 12 03 03 05 01
# -> interrupted: ok
# ->   in   3a 03 12 01 03 29 00 00 00 00 00 c0 44 40 3a 04 12 02 05 01
# ->   out  value_case 7, 6 bytes  3a 04 12 02 05 01
pb/bin/protoc -o metrics.desc --include_imports metrics.proto
python3 pbdump.py interrupted.binpb metrics.desc metrics.Sample
# -> off  tag   field  wire  len     payload                  value
# ->   0  3a        7  LEN   03 = 3                           histogram: Histogram
# ->   2    12      2  LEN   01 = 1  03                         counts: repeated uint64 packed [3]
# ->   5  29        5  I64           00 00 00 00 00 c0 44 40  gauge: double 41.5
# ->  14  3a        7  LEN   04 = 4                           histogram: Histogram
# ->  16    12      2  LEN   02 = 2  05 01                      counts: repeated uint64 packed [5, 1]
python3 decode.py metrics.desc metrics.Sample gauge_delta.binpb delta_gauge.binpb two_parts.binpb interrupted.binpb
# -> gauge_delta.binpb  {'?': [], 'delta': -3}
# -> delta_gauge.binpb  {'?': [], 'gauge': 41.5}
# -> two_parts.binpb    {'?': [], 'histogram': {'?': [], 'counts': [3, 5, 1]}}
# -> interrupted.binpb  {'?': [], 'histogram': {'?': [], 'counts': [5, 1]}}
```

</details>

<div align="center">

| Message nhận được | Kết quả |
|:---|:---|
| `gauge` rồi `delta` | Chỉ còn `delta` = -3 |
| `delta` rồi `gauge` | Chỉ còn `gauge` = 41.5 |
| `histogram` [3] rồi `histogram` [5, 1] | Gộp thành [3, 5, 1] |
| `histogram` [3], `gauge`, `histogram` [5, 1] | Chỉ còn [5, 1] |

</div>

Hai dòng cuối theo cùng một quy tắc. Khi member kiểu message đang có sẵn, phần đến sau được gộp vào nó, như phép merge ở mục 4.3. Một member khác chen vào giữa thì xóa histogram đầu tiên, nên không còn gì để gộp ([generated_message_tctable_lite.cc dòng 1969-1979](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/generated_message_tctable_lite.cc#L1969-L1979)).

Member của oneof được ghi cả khi nó bằng giá trị mặc định ([editions.md dòng 1591-1593](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1591-L1593)). Trong output, `gauge` bằng 0.0 vẫn chiếm 9 byte, còn `Sample` không có giá trị nào là 0 byte. Bên đọc nhờ vậy phân biệt được "nhiệt độ là 0" với "không có số đo".

### 3.9. Group

Group là cách ghi message lồng không dùng độ dài: một tag SGROUP mở đầu, các record bên trong, rồi một tag EGROUP cùng số hiệu đóng lại ([encoding.md dòng 435-444](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L435-L444)). Tài liệu khuyên không dùng group nữa ([dòng 432-433](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L432-L433)), nhưng bên đọc vẫn phải hiểu nó. Edition gọi cách ghi này là `DELIMITED`, một giá trị của feature `message_encoding` ([features.md dòng 559-562](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/editions/features.md?plain=1#L559-L562)). Lab dưới đây ghi cùng một message theo hai cách:

<details>
<summary>Code (group.proto)</summary>

```cpp
// The same message type in fields with a length and in fields with an end tag.
edition = "2024";

package group;

message Note {
  string text = 1;
}

message Page {
  Note prefixed = 1;
  Note delimited = 2 [features.message_encoding = DELIMITED];

  // The same two with numbers above 15: a tag of two bytes.
  Note far_prefixed = 16;
  Note far_delimited = 17 [features.message_encoding = DELIMITED];
}
```

</details>

<details>
<summary>Code (group.cpp)</summary>

```cpp
// A nested message with a length in front, and as a group with an end tag.
//   bash mk.sh group.cpp group.proto && ./group
#include <iomanip>
#include <iostream>
#include <string>
#include <utility>

#include "group.pb.h"
#include "lab.hpp"

using Page = group::Page;
using Field = group::Note* (Page::*)();  // one of the mutable_...() methods

// A page with one note in one field. An empty text leaves the note empty.
std::string page_with(Field field, const std::string& text) {
  Page page;
  group::Note* note = (page.*field)();
  if (!text.empty()) note->set_text(text);
  return page.SerializeAsString();
}

void compare(const std::string& title, const std::string& text) {
  std::cout << title << "\n";
  std::pair<const char*, Field> fields[] = {
      {"prefixed     ", &Page::mutable_prefixed},
      {"delimited    ", &Page::mutable_delimited},
      {"far_prefixed ", &Page::mutable_far_prefixed},
      {"far_delimited", &Page::mutable_far_delimited}};
  for (const auto& [name, field] : fields) {
    std::string bytes = page_with(field, text);
    std::string shown = hex(bytes);
    if (bytes.size() > 16) {
      shown = hex(bytes.substr(0, 7)) + " .. " + hex(bytes.substr(bytes.size() - 3));
    }
    std::cout << "  " << name << std::setw(5) << bytes.size() << " bytes  " << shown
              << "\n";
  }
}

void parse(const std::string& title, const std::string& text) {
  bool ok = Page().ParseFromString(unhex(text));
  std::cout << title << (ok ? "  ok     " : "  error  ") << text << "\n";
}

int main() {
  compare("empty note", "");
  compare("note of 4 bytes", "hi");
  compare("note of 200 bytes", std::string(197, 'x'));

  Page page;
  page.mutable_prefixed()->set_text("hi");
  page.mutable_delimited()->set_text("hi");
  save("page.binpb", page.SerializeAsString());

  parse("end tag of field 2 ", "13  0a 02 68 69  14");
  parse("end tag of field 17", "13  0a 02 68 69  8c 01");
  parse("no end tag         ", "13  0a 02 68 69");
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh group.cpp group.proto
./group
# -> empty note
# ->   prefixed         2 bytes  0a 00
# ->   delimited        2 bytes  13 14
# ->   far_prefixed     3 bytes  82 01 00
# ->   far_delimited    4 bytes  8b 01 8c 01
# -> note of 4 bytes
# ->   prefixed         6 bytes  0a 04 0a 02 68 69
# ->   delimited        6 bytes  13 0a 02 68 69 14
# ->   far_prefixed     7 bytes  82 01 04 0a 02 68 69
# ->   far_delimited    8 bytes  8b 01 0a 02 68 69 8c 01
# -> note of 200 bytes
# ->   prefixed       203 bytes  0a c8 01 0a c5 01 78 .. 78 78 78
# ->   delimited      202 bytes  13 0a c5 01 78 78 78 .. 78 78 14
# ->   far_prefixed   204 bytes  82 01 c8 01 0a c5 01 .. 78 78 78
# ->   far_delimited  204 bytes  8b 01 0a c5 01 78 78 .. 78 8c 01
# -> end tag of field 2   ok     13  0a 02 68 69  14
# -> end tag of field 17  error  13  0a 02 68 69  8c 01
# -> no end tag           error  13  0a 02 68 69
pb/bin/protoc -o group.desc --include_imports group.proto
python3 pbdump.py page.binpb group.desc group.Page
# -> off  tag   field  wire    len     payload  value
# ->   0  0a        1  LEN     04 = 4           prefixed: Note
# ->   2    0a      1  LEN     02 = 2  68 69      text: string "hi"
# ->   6  13        2  SGROUP                   delimited: Note
# ->   7    0a      1  LEN     02 = 2  68 69      text: string "hi"
# ->  11  14        2  EGROUP                   end of group
python3 pbdump.py page.binpb
# -> off  tag     field  wire    len     payload  value
# ->   0  0a          1  LEN     04 = 4           message
# ->   2    0a        1  LEN     02 = 2             message
# ->   4      68     13  VARINT          69           105
# ->   6  13          2  SGROUP                   group
# ->   7    0a        1  LEN     02 = 2             message
# ->   9      68     13  VARINT          69           105
# ->  11  14          2  EGROUP                   end of group
```

</details>

Gọi $t$ là số byte của tag, $l$ là số byte dùng để ghi độ dài, và $n$ là số byte của nội dung. Dạng LEN tốn $t + l + n$ byte, còn group tốn $2t + n$ byte. Group chỉ ngắn hơn khi $l > t$. Trong output, message 200 byte có $l = 2$ và $t = 1$, nên hai dạng tốn 203 và 202 byte.

<div align="center">

| Phía | Dạng LEN | Group |
|:---|:---|:---|
| Bên ghi | Phải biết độ dài trước | Ghi ngay, không cần biết độ dài |
| Bên đọc muốn bỏ qua | Nhảy qua đúng số byte | Phải đọc từng record tới tag đóng |

</div>

Tag đóng phải mang đúng số hiệu của tag mở. Hai dòng `error` trong output là một group đóng bằng số hiệu 17 thay vì 2, và một group không có tag đóng. Cả hai làm việc parse thất bại ([parse_context.h dòng 1455-1470](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/parse_context.h#L1455-L1470)).

## 4. Parse

### 4.1. Vòng lặp parse

Parse là một vòng lặp chạy một lượt cho mỗi record: đọc tag, đọc giá trị theo wire type, tìm field trong schema, rồi ghi vào đối tượng. Hình dưới đây cho thấy các bước, và mỗi bước có thể kết thúc ở đâu:

<p align="center">
  <img src="images/parse_loop.svg" alt="Vòng lặp parse: đọc tag, đọc giá trị theo wire type, tìm field, ghi vào đối tượng, và các đường thoát">
</p>

Ba điều quyết định hành vi của vòng lặp này:

- **Message không có dấu kết thúc.** Bên gọi phải cho biết message dài bao nhiêu. Với message ngoài cùng, giới hạn là độ dài của chuỗi byte được đưa vào. Với message lồng, giới hạn là độ dài đứng sau tag. Riêng nội dung của một group kết thúc ở tag đóng của nó.
- **Thứ tự record tùy ý.** Bên đọc phải nhận field theo mọi thứ tự ([encoding.md dòng 472-476](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L472-L476)), nên không được dựa vào việc field 1 đứng trước field 2.
- **Record không khớp schema không phải là lỗi.** Nó được giữ lại làm unknown field, và vòng lặp đi tiếp. Bên đọc vẫn đọc giá trị của nó theo wire type, vì phải biết record kết thúc ở đâu. Một record lạ bị cắt ngắn vì vậy vẫn làm parse thất bại (mục 4.5).

Trong C++, class sinh ra không có vòng lặp riêng. Nó chứa một bảng mô tả các field, và thư viện chạy một vòng lặp chung trên bảng đó. Thư viện tìm field trước rồi mới đọc giá trị, vì hàm đọc được chọn theo field. Kết quả vẫn giống như trong hình. Việc tìm field có hai bước:

1. Vài bit trong hai byte đầu của record chọn một mục trong bảng ([generated_message_tctable_impl.h dòng 1107-1117](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/generated_message_tctable_impl.h#L1107-L1117)). Nhiều tag có thể rơi vào cùng một mục, nên hàm đọc của mục đó so tag trước khi đọc ([generated_message_tctable_lite.cc dòng 781-792](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/generated_message_tctable_lite.cc#L781-L792)).
2. Khi hai tag khác nhau, hàm `MiniParse` tìm field theo số hiệu. Không tìm thấy thì nó chuyển record cho hàm xử lý unknown field ([dòng 538-543](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/generated_message_tctable_lite.cc#L538-L543)).

### 4.2. Field không có trong schema

Record có số hiệu nằm ngoài schema trở thành một unknown field. Bên đọc không báo lỗi. Nó giữ nguyên các byte của record, và ghi lại chúng khi serialize ([editions.md dòng 1124-1130](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1124-L1130)). Nhờ vậy một chương trình trung gian dùng schema cũ vẫn chuyển tiếp được những field mới mà nó không biết.

Lab dưới đây có một chương trình với schema cũ, chỉ biết `name`, `time_ms`, `gauge` và `delta`. Nó đọc 41 byte của mục 2.2, đổi tên số đo, rồi ghi ra cho một chương trình có schema mới đọc. Sau đó nó thử những cách khác để chuyển dữ liệu:

<details>
<summary>Code (metrics_old.proto)</summary>

```cpp
// The schema of metrics.Sample before labels, unit and histogram were added.
edition = "2024";

package metrics_old;

message Sample {
  string name = 1;
  int64 time_ms = 2;
  oneof value {
    double gauge = 5;
    sint64 delta = 6;
  }
}
```

</details>

<details>
<summary>Code (unknown.cpp)</summary>

```cpp
// A program with an old schema changes a message of a new one. Which fields stay?
//   bash mk.sh unknown.cpp metrics.proto metrics_old.proto && ./unknown
// Needs cpu_temp.binpb, the 41 bytes that first.cpp writes.
#include <google/protobuf/json/json.h>
#include <google/protobuf/message.h>
#include <google/protobuf/unknown_field_set.h>

#include <iostream>
#include <string>

#include "lab.hpp"
#include "metrics.pb.h"
#include "metrics_old.pb.h"

void show(const std::string& title, const google::protobuf::Message& msg) {
  std::cout << title << msg.ByteSizeLong() << " bytes, unknown fields:";
  const auto& unknown = msg.GetReflection()->GetUnknownFields(msg);
  for (int i = 0; i < unknown.field_count(); i++) {
    std::cout << " " << unknown.field(i).number();
  }
  std::cout << (unknown.empty() ? " none\n" : "\n");
}

void parse(const std::string& name, const std::string& bytes) {
  save(name + ".binpb", bytes);
  metrics::Sample sample;
  bool ok = sample.ParseFromString(bytes);
  std::cout << name << (ok ? ": ok" : ": error") << "\n  in   " << hex(bytes)
            << "\n  out  " << hex(sample.SerializeAsString()) << "\n";
}

int main() {
  metrics_old::Sample old;
  if (!old.ParseFromString(load("cpu_temp.binpb"))) return 1;
  std::cout << "old program: " << old.name() << ", " << old.time_ms() << ", "
            << old.gauge() << "\n";
  show("as read               ", old);
  old.set_name("cpu_temp_c");
  show("new name              ", old);
  save("renamed.binpb", old.SerializeAsString());

  metrics::Sample sample;
  if (!sample.ParseFromString(load("renamed.binpb"))) return 1;
  std::cout << "new program: " << sample.name() << ", host "
            << sample.labels().at("host") << ", " << metrics::Unit_Name(sample.unit())
            << "\n";

  metrics_old::Sample copy = old;
  show("copy of the object    ", copy);

  metrics_old::Sample by_field;
  by_field.set_name(old.name());
  by_field.set_time_ms(old.time_ms());
  by_field.set_gauge(old.gauge());
  show("copy field by field   ", by_field);

  std::string json;
  metrics_old::Sample from_json;
  if (!google::protobuf::json::MessageToJsonString(old, &json).ok()) return 1;
  if (!google::protobuf::json::JsonStringToMessage(json, &from_json).ok()) return 1;
  show("through JSON          ", from_json);
  std::cout << "  " << json << "\n";

  copy.DiscardUnknownFields();
  show("DiscardUnknownFields  ", copy);

  // Field 3 with the value 7 (18 07) is in no schema: in a histogram, in a map entry.
  parse("in_histogram", unhex("3a 02  18 07"));
  parse("in_map_entry", unhex("1a 08  0a 01 6b  12 01 76  18 07"));
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh unknown.cpp metrics.proto metrics_old.proto
./unknown
# -> old program: cpu_temp, 1798156800000, 41.5
# -> as read               41 bytes, unknown fields: 3 4
# -> new name              43 bytes, unknown fields: 3 4
# -> new program: cpu_temp_c, host web, UNIT_CELSIUS
# -> copy of the object    43 bytes, unknown fields: 3 4
# -> copy field by field   28 bytes, unknown fields: none
# -> through JSON          28 bytes, unknown fields: none
# ->   {"name":"cpu_temp_c","timeMs":"1798156800000","gauge":41.5}
# -> DiscardUnknownFields  28 bytes, unknown fields: none
# -> in_histogram: ok
# ->   in   3a 02 18 07
# ->   out  3a 02 18 07
# -> in_map_entry: ok
# ->   in   1a 08 0a 01 6b 12 01 76 18 07
# ->   out  1a 06 0a 01 6b 12 01 76
pb/bin/protoc -o metrics.desc --include_imports metrics.proto
pb/bin/protoc -o metrics_old.desc --include_imports metrics_old.proto
python3 pbdump.py cpu_temp.binpb metrics_old.desc metrics_old.Sample
# -> off  tag     field  wire    len      payload                  value
# ->   0  0a          1  LEN     08 = 8   63 70 75 5f 74 65 6d 70  name: string "cpu_temp"
# ->  10  10          2  VARINT           80 a0 fd d3 aa 34        time_ms: int64 1798156800000
# ->  17  1a          3  LEN     0b = 11                           unknown message
# ->  19    0a        1  LEN     04 = 4                              message
# ->  21      68     13  VARINT           6f                           111
# ->  23      73     14  SGROUP                                        group
# ->  24      74     14  EGROUP                                        end of group
# ->  25    12        2  LEN     03 = 3   77 65 62                   string "web"
# ->  30  20          4  VARINT           03                       unknown 3
# ->  32  29          5  I64              00 00 00 00 00 c0 44 40  gauge: double 41.5
python3 pbdump.py renamed.binpb metrics.desc metrics.Sample
# -> off  tag   field  wire    len      payload                     value
# ->   0  0a        1  LEN     0a = 10  63 70 75 5f 74 65 6d 70 ..  name: string "cpu_temp_c"
# ->  12  10        2  VARINT           80 a0 fd d3 aa 34           time_ms: int64 1798156800000
# ->  19  29        5  I64              00 00 00 00 00 c0 44 40     gauge: double 41.5
# ->  28  1a        3  LEN     0b = 11                              labels: map entry
# ->  30    0a      1  LEN     04 = 4   68 6f 73 74                   key: string "host"
# ->  36    12      2  LEN     03 = 3   77 65 62                      value: string "web"
# ->  41  20        4  VARINT           03                          unit: Unit UNIT_CELSIUS (3)
python3 decode.py metrics.desc metrics.Sample in_histogram.binpb in_map_entry.binpb | fold -s -w 100
# -> in_histogram.binpb {'?': [], 'histogram': {'?': [Record(pos=2, number=3, wire=0, start=3, end=4,
# -> value=7, group=[])]}}
# -> in_map_entry.binpb {'?': [], 'labels': {'k': 'v'}}
```

</details>

Chương trình mới đọc lại được cả thay đổi của chương trình cũ lẫn `labels` và `unit`, hai field mà chương trình cũ không biết. Hai field này chỉ còn lại khi chương trình cũ làm việc với cả đối tượng:

<div align="center">

| Cách chuyển dữ liệu | Field 3 và 4 | Số byte |
|:---|:---|---:|
| Parse, sửa rồi serialize | còn | 43 |
| Chép cả đối tượng | còn | 43 |
| Chép từng field sang đối tượng mới | mất | 28 |
| Chuyển qua JSON | mất | 28 |
| Gọi `DiscardUnknownFields()` | mất | 28 |

</div>

Tên mới dài hơn hai ký tự, nên 41 byte thành 43. Mất `labels` 13 byte và `unit` 2 byte thì còn 28. Tài liệu cũng nêu hai cách làm mất unknown field là chuyển qua JSON và chép từng field ([editions.md dòng 1134-1144](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1134-L1144)). Không cách nào trong hai cách đó báo lỗi hay cảnh báo.

Các record cũng đổi chỗ. Class ghi những field nó biết trước, rồi mới tới unknown field ([serialization-not-canonical.md dòng 89-90](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/serialization-not-canonical.md?plain=1#L89-L90)), nên thứ tự số hiệu thành 1, 2, 5, 3, 4.

Có một ngoại lệ. Trong một entry của map, thư viện C++ bỏ mọi record không phải key hay value ([generated_message_tctable_lite.cc dòng 2888-2905](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/generated_message_tctable_lite.cc#L2888-L2905)). Trong output, record `18 07` nằm trong histogram thì còn (ca `in_histogram`), nằm trong entry của `labels` thì mất (ca `in_map_entry`).

Proto3 bản đầu bỏ unknown field. Từ [Protobuf 3.5.0](https://github.com/protocolbuffers/protobuf/releases/tag/v3.5.0) (tháng 11/2017), message proto3 giữ chúng như proto2 ở phần lớn các ngôn ngữ.

Extension là một field được khai báo ở ngoài message chứa nó, thường là ở một file khác ([editions.md dòng 1152-1153](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1152-L1153)). Message đó dành sẵn một dải số hiệu, như `extensions 100 to 199;` ([dòng 1182-1183](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1182-L1183)). Record của extension giống hệt record của một field thường ([dòng 1235-1238](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1235-L1238)), nên chương trình không có khai báo của extension chỉ thấy một unknown field ([extension_set.cc dòng 1145-1149](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/extension_set.cc#L1145-L1149)). Một tùy chọn có tên trong ngoặc tròn cũng là extension, của một message mô tả schema ([proto2.md dòng 2112-2115](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/proto2.md?plain=1#L2112-L2115)). Ví dụ là `(pb.cpp)` trong schema ở mục 4.6: nó thêm các lựa chọn riêng của C++ vào message chứa các feature ([cpp_features.proto dòng 14-16](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/cpp_features.proto#L14-L16)).

### 4.3. Field lặp lại và phép merge

Một field đơn vẫn có thể xuất hiện nhiều lần trong một message. Bên đọc không báo lỗi mà gộp các lần đó theo kiểu của field ([encoding.md dòng 373-384](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L373-L384)):

<div align="center">

| Kiểu field | Khi gặp thêm một record |
|:---|:---|
| Số, chuỗi, enum | Giá trị sau thay giá trị trước |
| Message lồng | Gộp từng field bên trong, theo chính bảng này |
| `repeated` | Nối thêm vào cuối |
| Map | Thêm key mới, hoặc thay value của key đã có |

</div>

Đây cũng là các quy tắc của `a.MergeFrom(b)`, hàm gộp message b vào message a. Vì vậy nối byte của hai message rồi parse một lần cho cùng kết quả với parse riêng từng message rồi gọi `MergeFrom`. Có một ngoại lệ, ở mục 5.2: field proto3 không khai báo `optional`, khi giá trị sau là 0. Lab dưới đây kiểm điều đó với hai `Sample` a và b, rồi nối hai số đo không liên quan tới nhau:

<details>
<summary>Code</summary>

```cpp
// What the parser does with a field that comes twice, and with two messages in a row.
//   bash mk.sh merge.cpp metrics.proto && ./merge
// Needs cpu_temp.binpb, the 41 bytes that first.cpp writes.
#include <google/protobuf/util/message_differencer.h>

#include <iostream>
#include <map>
#include <string>

#include "lab.hpp"
#include "metrics.pb.h"

using google::protobuf::util::MessageDifferencer;

void show(const std::string& title, const metrics::Sample& sample) {
  std::cout << title;
  if (sample.has_name()) std::cout << " name=" << sample.name();
  if (sample.has_time_ms()) std::cout << " time_ms=" << sample.time_ms();
  std::map<std::string, std::string> sorted(sample.labels().begin(),
                                            sample.labels().end());
  for (const auto& [key, value] : sorted) std::cout << " " << key << "=" << value;
  if (sample.has_unit()) std::cout << " " << metrics::Unit_Name(sample.unit());
  if (sample.has_gauge()) std::cout << " gauge=" << sample.gauge();
  if (sample.has_delta()) std::cout << " delta=" << sample.delta();
  for (uint64_t count : sample.histogram().counts()) std::cout << " count=" << count;
  std::cout << "\n";
}

metrics::Sample parse(const std::string& name, const std::string& bytes) {
  save(name + ".binpb", bytes);
  metrics::Sample sample;
  bool ok = sample.ParseFromString(bytes);
  std::string title = name + (ok ? ": ok, " : ": error, ");
  show(title + std::to_string(bytes.size()) + " bytes:", sample);
  return sample;
}

int main() {
  parse("name_twice", unhex("0a 03 63 70 75   0a 03 6d 65 6d"));  // cpu, mem

  metrics::Sample a;
  a.set_name("latency");
  a.set_time_ms(1000);
  (*a.mutable_labels())["host"] = "web";
  a.mutable_histogram()->add_counts(1);
  a.mutable_histogram()->add_counts(2);
  metrics::Sample b;
  b.set_time_ms(2000);
  (*b.mutable_labels())["disk"] = "sda";
  (*b.mutable_labels())["host"] = "db";
  b.mutable_histogram()->add_counts(3);
  b.mutable_histogram()->add_counts(4);
  show("a:", a);
  show("b:", b);
  std::string a_bytes = a.SerializeAsString();
  std::string b_bytes = b.SerializeAsString();
  metrics::Sample a_then_b = parse("a_then_b", a_bytes + b_bytes);
  metrics::Sample b_then_a = parse("b_then_a", b_bytes + a_bytes);
  a.MergeFrom(b);
  std::cout << std::boolalpha;
  std::cout << "a.MergeFrom(b) equals a_then_b: "
            << MessageDifferencer::Equals(a, a_then_b) << "\n";
  std::cout << "a.MergeFrom(b) equals b_then_a: "
            << MessageDifferencer::Equals(a, b_then_a) << "\n";

  metrics::Sample queue;
  queue.set_name("queue_len");
  queue.set_time_ms(1798156801000);
  (*queue.mutable_labels())["queue"] = "mail";
  queue.set_delta(-3);
  parse("two_metrics", load("cpu_temp.binpb") + queue.SerializeAsString());

  parse("empty", "");
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh merge.cpp metrics.proto
./merge
# -> name_twice: ok, 10 bytes: name=mem
# -> a: name=latency time_ms=1000 host=web count=1 count=2
# -> b: time_ms=2000 disk=sda host=db count=3 count=4
# -> a_then_b: ok, 65 bytes: name=latency time_ms=2000 disk=sda host=db count=1 count=2 count=3 count=4
# -> b_then_a: ok, 65 bytes: name=latency time_ms=1000 disk=sda host=web count=3 count=4 count=1 count=2
# -> a.MergeFrom(b) equals a_then_b: true
# -> a.MergeFrom(b) equals b_then_a: false
# -> two_metrics: ok, 76 bytes: name=queue_len time_ms=1798156801000 host=web queue=mail UNIT_CELSIUS delta=-3
# -> empty: ok, 0 bytes:
pb/bin/protoc -o metrics.desc --include_imports metrics.proto
python3 pbdump.py --text a_then_b.binpb metrics.desc metrics.Sample | paste -s -d ' ' | tr -s ' ' | fold -s -w 100
# -> name: "latency" time_ms: 2000 labels { key: "disk" value: "sda" } labels { key: "host" value: "db"
# -> } histogram { counts: 1 counts: 2 counts: 3 counts: 4 }
python3 pbdump.py --text b_then_a.binpb metrics.desc metrics.Sample | paste -s -d ' ' | tr -s ' ' | fold -s -w 100
# -> name: "latency" time_ms: 1000 labels { key: "disk" value: "sda" } labels { key: "host" value: "web"
# -> } histogram { counts: 3 counts: 4 counts: 1 counts: 2 }
python3 pbdump.py two_metrics.binpb metrics.desc metrics.Sample
# -> off  tag   field  wire    len      payload                     value
# ->   0  0a        1  LEN     08 = 8   63 70 75 5f 74 65 6d 70     name: string "cpu_temp"
# ->  10  10        2  VARINT           80 a0 fd d3 aa 34           time_ms: int64 1798156800000
# ->  17  1a        3  LEN     0b = 11                              labels: map entry
# ->  19    0a      1  LEN     04 = 4   68 6f 73 74                   key: string "host"
# ->  25    12      2  LEN     03 = 3   77 65 62                      value: string "web"
# ->  30  20        4  VARINT           03                          unit: Unit UNIT_CELSIUS (3)
# ->  32  29        5  I64              00 00 00 00 00 c0 44 40     gauge: double 41.5
# ->  41  0a        1  LEN     09 = 9   71 75 65 75 65 5f 6c 65 ..  name: string "queue_len"
# ->  52  10        2  VARINT           e8 a7 fd d3 aa 34           time_ms: int64 1798156801000
# ->  59  1a        3  LEN     0d = 13                              labels: map entry
# ->  61    0a      1  LEN     05 = 5   71 75 65 75 65                key: string "queue"
# ->  68    12      2  LEN     04 = 4   6d 61 69 6c                   value: string "mail"
# ->  74  30        6  VARINT           05                          delta: sint64 -3
python3 decode.py metrics.desc metrics.Sample name_twice.binpb two_metrics.binpb empty.binpb | fold -s -w 100
# -> name_twice.binpb   {'?': [], 'name': 'mem'}
# -> two_metrics.binpb  {'?': [], 'name': 'queue_len', 'time_ms': 1798156801000, 'labels': {'host':
# -> 'web', 'queue': 'mail'}, 'unit': 3, 'delta': -3}
# -> empty.binpb        {'?': []}
```

</details>

<div align="center">

| Field | a | b | a nối b |
|:---|:---|:---|:---|
| `name` | `latency` | chưa đặt | `latency` |
| `time_ms` | 1000 | 2000 | 2000 |
| `labels` | `host`: `web` | `host`: `db`, `disk`: `sda` | `host`: `db`, `disk`: `sda` |
| `counts` trong `histogram` | 1, 2 | 3, 4 | 1, 2, 3, 4 |

</div>

Thứ tự nối có ý nghĩa: b nối a cho `time_ms` bằng 1000 và `host` là `web`.

Ca `two_metrics` cho thấy mặt nguy hiểm. Hai số đo nối nhau trong một file, 41 byte của `cpu_temp` và 35 byte của `queue_len`, parse thành **một** số đo và không có lỗi nào. Độ dài hàng đợi -3 nhận đơn vị `UNIT_CELSIUS` và nhãn `host=web` của số đo nhiệt độ, vì `queue_len` không đặt hai thứ đó. Muốn để nhiều message trong một file thì phải ghi độ dài trước mỗi message, như ở mục 7.4.

Ca `empty` parse một chuỗi 0 byte. Đó là một message hợp lệ, trong đó chưa field nào được đặt. File rỗng vì vậy cũng parse thành công, và chương trình phải tự kiểm những field nó cần.

### 4.4. Wire type không khớp schema

Khi số hiệu đúng nhưng wire type không hợp với kiểu khai báo, record cũng thành unknown field ([generated_message_tctable_lite.cc dòng 2204-2207](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/generated_message_tctable_lite.cc#L2204-L2207)). Parse vẫn trả về `true`, không ghi log, và field được coi là chưa đặt. Điều này xảy ra khi hai bên khai báo hai kiểu khác wire type cho cùng một số hiệu. Hai kiểu có cùng wire type thì giá trị vẫn được đọc, và có thể sai (mục 6.3).

Trong lab dưới đây, ca đầu đúng schema, còn mỗi ca sau ghi một field bằng wire type khác. Hàm `count_unknown` đếm unknown field trong mọi message lồng nhau bằng reflection, API của thư viện cho phép duyệt các field lúc chạy:

<details>
<summary>Code</summary>

```cpp
// Records whose wire type is not the one of the schema, and how to notice them.
//   bash mk.sh mismatch.cpp metrics.proto && ./mismatch
#include <google/protobuf/message.h>
#include <google/protobuf/unknown_field_set.h>

#include <iostream>
#include <string>
#include <vector>

#include "lab.hpp"
#include "metrics.pb.h"

// Unknown fields of the message and of all messages inside it.
int count_unknown(const google::protobuf::Message& msg) {
  const google::protobuf::Reflection* reflection = msg.GetReflection();
  int count = reflection->GetUnknownFields(msg).field_count();
  std::vector<const google::protobuf::FieldDescriptor*> fields;
  reflection->ListFields(msg, &fields);
  for (const auto* field : fields) {
    if (field->message_type() == nullptr) continue;
    if (!field->is_repeated()) {
      count += count_unknown(reflection->GetMessage(msg, field));
      continue;
    }
    for (int i = 0; i < reflection->FieldSize(msg, field); i++) {
      count += count_unknown(reflection->GetRepeatedMessage(msg, field, i));
    }
  }
  return count;
}

void parse(const std::string& name, const std::string& bytes) {
  save(name + ".binpb", bytes);
  metrics::Sample sample;
  bool ok = sample.ParseFromString(bytes);
  std::cout << name << (ok ? ": ok" : ": error") << ", has_name " << sample.has_name()
            << ", has_time_ms " << sample.has_time_ms() << ", time_ms "
            << sample.time_ms() << ", counts_size " << sample.histogram().counts_size();
  for (const auto& [key, value] : sample.labels()) {
    std::cout << ", label \"" << key << "\" -> \"" << value << "\"";
  }
  std::cout << "\n  in   " << hex(bytes) << "\n  out  "
            << hex(sample.SerializeAsString()) << "\n  unknown fields: "
            << sample.unknown_fields().field_count() << " in the sample, "
            << count_unknown(sample) << " in all messages\n";
}

int main() {
  std::cout << std::boolalpha;
  const std::string name = "0a 03 63 70 75 ";           // cpu
  const std::string time_ms = "10 80 a0 fd d3 aa 34 ";  // 1798156800000
  parse("as_schema", unhex(name + time_ms));
  parse("time_i64", unhex(name + "11 00 50 7f aa a2 01 00 00"));  // the same number
  parse("name_varint", unhex("08 07 " + time_ms));
  parse("count_i64", unhex("3a 09  11 07 00 00 00 00 00 00 00"));
  parse("label_varint", unhex("1a 05  0a 01 6b  10 07"));
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh mismatch.cpp metrics.proto
./mismatch
# -> as_schema: ok, has_name true, has_time_ms true, time_ms 1798156800000, counts_size 0
# ->   in   0a 03 63 70 75 10 80 a0 fd d3 aa 34
# ->   out  0a 03 63 70 75 10 80 a0 fd d3 aa 34
# ->   unknown fields: 0 in the sample, 0 in all messages
# -> time_i64: ok, has_name true, has_time_ms false, time_ms 0, counts_size 0
# ->   in   0a 03 63 70 75 11 00 50 7f aa a2 01 00 00
# ->   out  0a 03 63 70 75 11 00 50 7f aa a2 01 00 00
# ->   unknown fields: 1 in the sample, 1 in all messages
# -> name_varint: ok, has_name false, has_time_ms true, time_ms 1798156800000, counts_size 0
# ->   in   08 07 10 80 a0 fd d3 aa 34
# ->   out  10 80 a0 fd d3 aa 34 08 07
# ->   unknown fields: 1 in the sample, 1 in all messages
# -> count_i64: ok, has_name false, has_time_ms false, time_ms 0, counts_size 0
# ->   in   3a 09 11 07 00 00 00 00 00 00 00
# ->   out  3a 09 11 07 00 00 00 00 00 00 00
# ->   unknown fields: 0 in the sample, 1 in all messages
# -> label_varint: ok, has_name false, has_time_ms false, time_ms 0, counts_size 0, label "k" -> ""
# ->   in   1a 05 0a 01 6b 10 07
# ->   out  1a 05 0a 01 6b 12 00
# ->   unknown fields: 0 in the sample, 0 in all messages
pb/bin/protoc -o metrics.desc --include_imports metrics.proto
python3 pbdump.py time_i64.binpb metrics.desc metrics.Sample
# -> off  tag  field  wire  len     payload                  value
# ->   0  0a       1  LEN   03 = 3  63 70 75                 name: string "cpu"
# ->   5  11       2  I64           00 50 7f aa a2 01 00 00  unknown 0x000001a2aa7f5000
python3 pbdump.py name_varint.binpb metrics.desc metrics.Sample
# -> off  tag  field  wire    len  payload            value
# ->   0  08       1  VARINT       07                 unknown 7
# ->   2  10       2  VARINT       80 a0 fd d3 aa 34  time_ms: int64 1798156800000
python3 pbdump.py count_i64.binpb metrics.desc metrics.Sample
# -> off  tag   field  wire  len     payload                  value
# ->   0  3a        7  LEN   09 = 9                           histogram: Histogram
# ->   2    11      2  I64           07 00 00 00 00 00 00 00    unknown 0x0000000000000007
python3 pbdump.py label_varint.binpb metrics.desc metrics.Sample
# -> off  tag   field  wire    len     payload  value
# ->   0  1a        3  LEN     05 = 5           labels: map entry
# ->   2    0a      1  LEN     01 = 1  6b         key: string "k"
# ->   5    10      2  VARINT          07         unknown 7
```

</details>

<div align="center">

| Field và byte gửi tới | Chương trình thấy | Đếm unknown field |
|:---|:---|:---|
| `time_ms` là số 8 byte (I64) | `time_ms` chưa đặt, đọc ra 0 | 1 |
| `name` là VARINT | `name` chưa đặt, đọc ra chuỗi rỗng | 1 |
| Phần tử của `counts` là số 8 byte (I64) | Danh sách rỗng | 1, nằm trong `histogram` |
| Value của một nhãn là VARINT | Nhãn có value rỗng | 0 |

</div>

Danh sách số nhận hai wire type, của phần tử và LEN cho dạng packed (mục 3.6). Mọi wire type khác đi theo đường unknown field.

> Số unknown field lớn hơn 0 cho biết hai bên lệch schema, còn giá trị trả về của parse thì không cho biết điều đó. Số đếm bằng 0 chưa chứng minh được hai schema khớp nhau. Có ba trường hợp lệch mà số đếm vẫn là 0: hai kiểu có cùng wire type (mục 6.3), số hiệu bị dùng lại với cùng wire type (mục 6.2), và record sai kiểu nằm trong một entry của map, như dòng cuối của bảng.

### 4.5. Các lỗi parse

Khi gặp byte sai, `ParseFromString` chỉ trả về `false`. Nó không cho biết lỗi gì và ở offset nào. Lab dưới đây đưa 36 chuỗi byte cho cả class C++ lẫn chương trình Python. Phần lớn ca sai có một ca đúng đứng cạnh để so. Chương trình Python in thêm lý do và offset:

<details>
<summary>Code (bad_bytes.txt)</summary>

```bash
# Bytes for the type metrics.Sample. One case per line: a name, then hex bytes.
empty

varint_ok        10 96 01
varint_cut       10 96
varint_10_bytes  10 96 81 80 80 80 80 80 80 80 00
varint_11_bytes  10 96 81 80 80 80 80 80 80 80 80 00
i64_ok           29 00 00 00 00 00 c0 44 40
i64_cut          29 00 00 00 00 00 c0 44

string_ok        0a 03 63 70 75
string_cut       0a 03 63 70
length_5_bytes   0a 83 80 80 80 00 63 70 75
length_6_bytes   0a 83 80 80 80 80 00 63 70 75
length_max       0a ff ff ff ff 07 63 70 75
inner_ok         3a 03 12 01 05 20 03
inner_too_long   3a 03 12 03 05 20 03
unknown_ok       4a 01 00
unknown_len_cut  4a 05 00
unknown_i64_cut  49 00

tag_5_bytes      90 80 80 80 00 05
tag_33_bits      90 80 80 80 10 05
tag_6_bytes      90 80 80 80 80 00 05
field_0_varint   00 05
field_0_len      02 00
wire_type_6      16 05
wire_type_7      17 05

group_ok         4b 08 05 4c
group_no_end     4b 08 05
group_wrong_end  4b 08 05 54
group_no_start   4c

packed_f64_ok    3a 0a 0a 08 00 00 00 00 00 00 f0 3f
packed_f64_cut   3a 09 0a 07 00 00 00 00 00 00 f0
packed_var_ok    3a 04 12 02 96 01
packed_var_cut   3a 03 12 01 96

utf8_ok          0a 02 c3 a9
utf8_bad         0a 02 c3 28
utf8_bad_label   1a 04 0a 02 c3 28
utf8_unknown     4a 02 c3 28
```

</details>

<details>
<summary>Code (bad_bytes.cpp)</summary>

```cpp
// Parses every case of bad_bytes.txt with the C++ class. true = accepted.
//   bash mk.sh bad_bytes.cpp metrics.proto && ./bad_bytes < bad_bytes.txt
#include <iostream>
#include <sstream>
#include <string>

#include "lab.hpp"
#include "metrics.pb.h"

int main() {
  std::cout << std::boolalpha;
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream in(line);
    std::string name, bytes;
    in >> name;
    std::getline(in, bytes);
    metrics::Sample sample;
    std::cout << name << " " << sample.ParseFromString(unhex(bytes)) << "\n";
  }
}
```

</details>

<details>
<summary>Code (bad_bytes.py)</summary>

```python
"""Parses every case of bad_bytes.txt with pbdump and compares with the C++ class.

  python3 bad_bytes.py bad_bytes.txt cpp.txt      cpp.txt: the output of ./bad_bytes
"""
import sys
import pbdump

TYPE = "metrics.Sample"
schema = pbdump.load_schema("metrics.desc")

def verdict(data):
    try:
        msg = pbdump.decode(data, schema, TYPE)
        lines = pbdump.text_lines(msg, schema[TYPE], schema)
        return " ".join(["ok", *(line.strip() for line in lines)])
    except pbdump.DecodeError as error:
        return f"offset {error.pos}: {error.reason}"

with open(sys.argv[1]) as cases, open(sys.argv[2]) as answers:
    names_and_bytes = [line.split(maxsplit=1) for line in cases
                       if line.strip() and not line.startswith("#")]
    cpp = dict(line.split() for line in answers)

agree = 0
print(f"{'case':16} {'bytes':36} {'C++':6} pbdump")
for name, *text in names_and_bytes:
    data = bytes.fromhex("".join(text))
    ours = verdict(data)
    agree += (cpp[name] == "true") == ours.startswith("ok")
    print(f"{name:16} {data.hex(' '):36} {cpp[name]:6} {ours}")
print(f"{len(names_and_bytes)} cases, C++ and pbdump agree on {agree}")
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh bad_bytes.cpp metrics.proto
pb/bin/protoc -o metrics.desc --include_imports metrics.proto
./bad_bytes < bad_bytes.txt > verdicts.txt 2> log.txt
python3 bad_bytes.py bad_bytes.txt verdicts.txt
# -> case             bytes                                C++    pbdump
# -> empty                                                 true   ok
# -> varint_ok        10 96 01                             true   ok time_ms: 150
# -> varint_cut       10 96                                false  offset 1: truncated varint
# -> varint_10_bytes  10 96 81 80 80 80 80 80 80 80 00     true   ok time_ms: 150
# -> varint_11_bytes  10 96 81 80 80 80 80 80 80 80 80 00  false  offset 1: varint longer than 10 bytes
# -> i64_ok           29 00 00 00 00 00 c0 44 40           true   ok gauge: 41.5
# -> i64_cut          29 00 00 00 00 00 c0 44              false  offset 1: truncated I64 value
# -> string_ok        0a 03 63 70 75                       true   ok name: "cpu"
# -> string_cut       0a 03 63 70                          false  offset 1: length 3, but only 2 bytes left
# -> length_5_bytes   0a 83 80 80 80 00 63 70 75           true   ok name: "cpu"
# -> length_6_bytes   0a 83 80 80 80 80 00 63 70 75        false  offset 1: length longer than 5 bytes
# -> length_max       0a ff ff ff ff 07 63 70 75           false  offset 1: length 2147483647, but only 3 bytes left
# -> inner_ok         3a 03 12 01 05 20 03                 true   ok unit: UNIT_CELSIUS histogram { counts: 5 }
# -> inner_too_long   3a 03 12 03 05 20 03                 false  offset 3: length 3, but only 1 bytes left
# -> unknown_ok       4a 01 00                             true   ok 9: "\000"
# -> unknown_len_cut  4a 05 00                             false  offset 1: length 5, but only 1 bytes left
# -> unknown_i64_cut  49 00                                false  offset 1: truncated I64 value
# -> tag_5_bytes      90 80 80 80 00 05                    true   ok time_ms: 5
# -> tag_33_bits      90 80 80 80 10 05                    true   ok time_ms: 5
# -> tag_6_bytes      90 80 80 80 80 00 05                 false  offset 0: tag longer than 5 bytes
# -> field_0_varint   00 05                                false  offset 0: field number 0
# -> field_0_len      02 00                                false  offset 0: field number 0
# -> wire_type_6      16 05                                false  offset 0: wire type 6 does not exist
# -> wire_type_7      17 05                                false  offset 0: wire type 7 does not exist
# -> group_ok         4b 08 05 4c                          true   ok 9 { 1: 5 }
# -> group_no_end     4b 08 05                             false  offset 3: group 9 has no end
# -> group_wrong_end  4b 08 05 54                          false  offset 3: end of group 10, which is not open
# -> group_no_start   4c                                   false  offset 0: end of group 9, which is not open
# -> packed_f64_ok    3a 0a 0a 08 00 00 00 00 00 00 f0 3f  true   ok histogram { bounds: 1 }
# -> packed_f64_cut   3a 09 0a 07 00 00 00 00 00 00 f0     false  offset 4: truncated I64 value
# -> packed_var_ok    3a 04 12 02 96 01                    true   ok histogram { counts: 150 }
# -> packed_var_cut   3a 03 12 01 96                       false  offset 4: truncated varint
# -> utf8_ok          0a 02 c3 a9                          true   ok name: "\303\251"
# -> utf8_bad         0a 02 c3 28                          false  offset 2: invalid UTF-8 in name
# -> utf8_bad_label   1a 04 0a 02 c3 28                    false  offset 4: invalid UTF-8 in key
# -> utf8_unknown     4a 02 c3 28                          true   ok 9: "\303("
# -> 36 cases, C++ and pbdump agree on 36
sed -E 's/^E[0-9]+ [0-9:.]+ +[0-9]+ /E /' log.txt | fold -s -w 100
# -> WARNING: All log messages before absl::InitializeLog() is called are written to STDERR
# -> E wire_format_lite.cc:578] String field 'metrics.Sample.name' contains invalid UTF-8 data when
# -> parsing a protocol buffer. Use the 'bytes' type if you intend to send raw bytes.
# -> E wire_format_lite.cc:578] String field 'metrics.Sample.labels' contains invalid UTF-8 data when
# -> parsing a protocol buffer. Use the 'bytes' type if you intend to send raw bytes.
echo "3a 03 12 03 05 20 03" | xxd -r -p > inner.binpb
pb/bin/protoc --decode=metrics.Sample metrics.proto < inner.binpb
# -> Failed to parse input.
pb/bin/protoc --decode_raw < inner.binpb
# -> 7: "\022\003\005"
# -> 4: 3
python3 pbdump.py inner.binpb metrics.desc metrics.Sample
# -> off  tag  field  wire  len     payload  value
# ->   0  3a       7  LEN   03 = 3           histogram: Histogram
# -> error at offset 3: length 3, but only 1 bytes left
```

</details>

Hai bên đồng ý ở cả 36 ca, trong đó 21 ca bị từ chối. Các ca đó thuộc sáu nhóm:

<div align="center">

| Nhóm | Quy tắc | Ca bị từ chối |
|:---|:---|:---|
| Thiếu byte | Giá trị nằm trọn trong message chứa nó | `varint_cut`, `i64_cut`, `string_cut`, `length_max`, `inner_too_long`, `unknown_len_cut`, `unknown_i64_cut` |
| Varint quá dài | Giá trị tối đa 10 byte, tag và độ dài tối đa 5 byte | `varint_11_bytes`, `length_6_bytes`, `tag_6_bytes` |
| Tag sai | Số hiệu khác 0, wire type từ 0 tới 5 | `field_0_varint`, `field_0_len`, `wire_type_6`, `wire_type_7` |
| Group | Mỗi tag mở có một tag đóng cùng số hiệu | `group_no_end`, `group_wrong_end`, `group_no_start` |
| Packed | Độ dài chứa trọn các phần tử | `packed_f64_cut`, `packed_var_cut` |
| UTF-8 | `string` là UTF-8 hợp lệ | `utf8_bad`, `utf8_bad_label` |

</div>

Một vài ca cần nói rõ hơn:

- **Giới hạn là message chứa giá trị, không phải cuối file.** Ở `inner_too_long`, `counts` đòi 3 byte và file còn đủ 3 byte, nhưng histogram chỉ còn 1.
- **Record lạ vẫn phải đủ byte.** Field 9 của `unknown_len_cut` và `unknown_i64_cut` không có trong schema. Bên đọc vẫn từ chối hai ca này, vì không tìm được chỗ record kết thúc.
- **Wire type 6 và 7 không bỏ qua được.** Bên đọc không biết record dài bao nhiêu, nên không giữ nó làm unknown field được ([parse_context.h dòng 1746-1789](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/parse_context.h#L1746-L1789)).
- **Tag và độ dài dùng giới hạn ngắn hơn giá trị**, 5 byte thay vì 10 ([parse_context.h dòng 1305-1310](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/parse_context.h#L1305-L1310), [parse_context.cc dòng 548-572](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/parse_context.cc#L548-L572)). Bit thứ 33 trở đi của tag bị bỏ, nên `tag_33_bits` vẫn đọc ra `time_ms`.
- **UTF-8 chỉ được kiểm ở field mà schema khai báo là `string`.** Hai byte sai `c3 28` ở field 9, số hiệu không có trong schema, vẫn được nhận.

Trong 21 ca, chỉ hai ca UTF-8 ghi log. Dòng log nêu tên field và gợi ý dùng `bytes` ([wire_format_lite.cc dòng 570-578](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/wire_format_lite.cc#L570-L578)). Output in lại hai dòng đó, sau khi bỏ ngày giờ và số process. Dòng `WARNING` đứng trước là của Abseil, và chỉ nói rằng chương trình chưa khởi tạo phần ghi log. Với schema proto2 còn một lý do nữa để parse thất bại, không nằm ở byte: message thiếu một field khai báo là `required` (mục 6.1).

Muốn tìm chỗ sai trong một file thì công cụ của Protobuf không giúp được nhiều. `protoc --decode` chỉ in `Failed to parse input.`. `protoc --decode_raw` còn chấp nhận file có lỗi trong message lồng, vì không có schema thì phần đó chỉ là một chuỗi. Chương trình ở mục 2.4, chạy với schema, in các record đọc được rồi tới offset của lỗi.

**Bên ghi không chặn chuỗi sai UTF-8.** Class C++ cũng kiểm field `string` khi serialize, nhưng khi thấy sai thì chỉ ghi log ([wire_format_lite.cc dòng 581-598](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/wire_format_lite.cc#L581-L598)). Code sinh ra không dùng kết quả của phép kiểm đó ([helpers.cc dòng 1476-1487](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/compiler/cpp/helpers.cc#L1476-L1487)), nên hàm serialize vẫn trả về `true`. Tên file là loại dữ liệu dễ gặp lỗi này. Mặc định, ext4 coi tên file là một dãy byte, không nhất thiết là UTF-8 ([ext4.rst dòng 128-129](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst?plain=1#L128-L129)). Lab dưới đây gửi một tên file viết theo bảng mã Latin-1, qua ba kiểu field:

<details>
<summary>Code (file_name.proto)</summary>

```cpp
// The name of a file, in three kinds of fields.
edition = "2024";

package scan;

message File {
  string name = 1;
  string name_unchecked = 2 [features.utf8_validation = NONE];  // the rule of proto2
  bytes name_bytes = 3;
}
```

</details>

<details>
<summary>Code (file_name.cpp)</summary>

```cpp
// Sends a file name that is not UTF-8 through three kinds of fields.
//   bash mk.sh file_name.cpp file_name.proto && ./file_name
#include <cstdio>
#include <string>

#include "file_name.pb.h"
#include "lab.hpp"

void send(const char* field, const scan::File& file) {
  std::string bytes;
  bool written = file.SerializeToString(&bytes);
  scan::File received;
  bool read = received.ParseFromString(bytes);
  std::printf("%-14s  %-17s  %s  %s\n", field, written ? "true" : "false",
              hex(bytes).c_str(), read ? "true" : "false");
}

int main() {
  // e9 is the letter e with an acute accent in Latin-1. ext4 accepts such a name.
  const std::string name = "caf\xe9.txt";
  scan::File text, unchecked, raw;
  text.set_name(name);
  unchecked.set_name_unchecked(name);
  raw.set_name_bytes(name);

  std::printf("%-14s  %-17s  %-29s  %s\n", "field", "SerializeToString", "bytes",
              "ParseFromString");
  send("name", text);
  send("name_unchecked", unchecked);
  send("name_bytes", raw);
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh file_name.cpp file_name.proto
./file_name 2> log.txt
# -> field           SerializeToString  bytes                          ParseFromString
# -> name            true               0a 08 63 61 66 e9 2e 74 78 74  false
# -> name_unchecked  true               12 08 63 61 66 e9 2e 74 78 74  true
# -> name_bytes      true               1a 08 63 61 66 e9 2e 74 78 74  true
sed -E 's/^E[0-9]+ [0-9:.]+ +[0-9]+ /E /' log.txt | fold -s -w 100
# -> WARNING: All log messages before absl::InitializeLog() is called are written to STDERR
# -> E wire_format_lite.cc:578] String field 'scan.File.name' contains invalid UTF-8 data when
# -> serializing a protocol buffer. Use the 'bytes' type if you intend to send raw bytes.
# -> E wire_format_lite.cc:578] String field 'scan.File.name' contains invalid UTF-8 data when parsing a
# -> protocol buffer. Use the 'bytes' type if you intend to send raw bytes.
```

</details>

Ở dòng `name`, bên gửi thấy thành công, còn bên nhận từ chối cả message. Lỗi vì vậy hiện ra ở một chương trình khác với chương trình gây ra nó. Chỉ dòng log `when serializing` của bên gửi cho biết nguồn gốc của lỗi.

Hai field còn lại nhận mọi byte. Dòng `name_unchecked` dùng `utf8_validation = NONE`, quy tắc của proto2, nên C++ không kiểm gì. Cách này có rủi ro khi bên nhận dùng ngôn ngữ khác, vì parser ở đó có thể thay các ký tự sai ([features.md dòng 705-707](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/editions/features.md?plain=1#L705-L707)).

> Dữ liệu có thể không phải UTF-8, như tên file hay output của một lệnh, thì khai báo là `bytes`.

**Đối tượng sau khi parse thất bại.** Hủy đối tượng hay gọi `Clear()` vẫn an toàn, nhưng nội dung của nó không xác định ([message_lite.h dòng 430-433](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.h#L430-L433)). Lab dưới đây parse 25 byte đầu của `Sample` ở mục 2.2, rồi dùng tiếp chính đối tượng đó:

<details>
<summary>Code</summary>

```cpp
// What is in the object after a failed parse, and how to use it again.
//   bash mk.sh after_error.cpp metrics.proto && ./after_error
// Needs cpu_temp.binpb, the 41 bytes that first.cpp writes.
#include <iostream>
#include <string>

#include "lab.hpp"
#include "metrics.pb.h"

void show(const std::string& step, bool ok, const metrics::Sample& sample) {
  std::cout << step << (ok ? "  true " : "  false") << "  name \"" << sample.name()
            << "\", time_ms " << sample.time_ms() << ", labels_size "
            << sample.labels_size() << ", unit " << sample.unit() << ", gauge "
            << sample.gauge() << "\n";
}

int main() {
  std::string good = load("cpu_temp.binpb");
  std::string broken = good.substr(0, 25);  // ends inside the key of the label
  std::string unit = unhex("20 02");        // a message with nothing but a unit
  save("broken.binpb", broken);

  metrics::Sample sample;
  bool ok = sample.ParseFromString(broken);
  show("Parse(broken)", ok, sample);
  ok = sample.MergeFromString(unit);
  show("Merge(unit)  ", ok, sample);
  ok = sample.ParseFromString(unit);
  show("Parse(unit)  ", ok, sample);
  ok = sample.ParseFromString(good);
  show("Parse(good)  ", ok, sample);
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh after_error.cpp metrics.proto
./after_error
# -> Parse(broken)  false  name "cpu_temp", time_ms 1798156800000, labels_size 0, unit 0, gauge 0
# -> Merge(unit)    true   name "cpu_temp", time_ms 1798156800000, labels_size 0, unit 2, gauge 0
# -> Parse(unit)    true   name "", time_ms 0, labels_size 0, unit 2, gauge 0
# -> Parse(good)    true   name "cpu_temp", time_ms 1798156800000, labels_size 1, unit 3, gauge 41.5
python3 pbdump.py broken.binpb metrics.desc metrics.Sample
# -> off  tag  field  wire    len     payload                  value
# ->   0  0a       1  LEN     08 = 8  63 70 75 5f 74 65 6d 70  name: string "cpu_temp"
# ->  10  10       2  VARINT          80 a0 fd d3 aa 34        time_ms: int64 1798156800000
# -> error at offset 18: length 11, but only 6 bytes left
```

</details>

Sau lần parse thất bại, đối tượng giữ `name` và `time_ms` đã đọc được trước chỗ lỗi. `MergeFromString` không xóa gì trước khi đọc, nên một message đúng chỉ có `unit` cho ra một số đo trộn với dữ liệu cũ, và hàm trả về `true`. `ParseFromString` xóa đối tượng trước khi đọc ([message_lite.h dòng 425-428](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.h#L425-L428)), nên không bị trộn. Vì vậy khi parse trả về `false` thì bỏ đối tượng đi, hoặc gọi `Clear()`.

**Hỏng dữ liệu mà không có lỗi.** Protobuf không có checksum. Lab dưới đây làm hỏng 41 byte đó theo 369 cách: cắt ngắn ở mọi vị trí, và lật từng bit một. Chương trình Python parse lại các message hỏng để đối chiếu, rồi đếm kết quả theo phần bị lật bit:

<details>
<summary>Code (damage.cpp)</summary>

```cpp
// Cuts a good message at every length and flips every bit, then parses the result.
//   bash mk.sh damage.cpp metrics.proto && ./damage
// Needs cpu_temp.binpb, the 41 bytes that first.cpp writes.
// Writes the C++ verdict and the bytes of every damaged message to damage.txt.
#include <google/protobuf/util/message_differencer.h>

#include <fstream>
#include <iostream>
#include <string>

#include "lab.hpp"
#include "metrics.pb.h"

using google::protobuf::util::MessageDifferencer;

std::string flip(std::string bytes, size_t offset, int bit) {
  bytes[offset] ^= 1 << bit;
  return bytes;
}

// Parses one damaged message and adds it to damage.txt.
bool parse(const std::string& bytes, metrics::Sample& sample, std::ostream& out) {
  bool ok = sample.ParseFromString(bytes);
  out << (ok ? "true " : "false ") << hex(bytes) << "\n";
  return ok;
}

void example(const std::string& good, size_t offset, int bit) {
  std::string bad = flip(good, offset, bit);
  metrics::Sample before, after;
  bool ok = before.ParseFromString(good) && after.ParseFromString(bad);
  std::cout << "offset " << offset << ", " << hex(good.substr(offset, 1)) << " -> "
            << hex(bad.substr(offset, 1)) << (ok ? ": accepted\n" : ": refused\n");
  std::string changes;
  MessageDifferencer differ;
  differ.ReportDifferencesToString(&changes);
  differ.Compare(before, after);
  std::cout << changes;
}

int main() {
  std::string good = load("cpu_temp.binpb");
  std::ofstream out("damage.txt");
  metrics::Sample original, sample;
  if (!original.ParseFromString(good)) return 1;

  std::cout << "cut to 0.." << good.size() - 1 << " bytes, accepted:";
  for (size_t size = 0; size < good.size(); size++) {
    if (parse(good.substr(0, size), sample, out)) std::cout << " " << size;
  }

  int refused = 0, changed = 0, same = 0;
  for (size_t offset = 0; offset < good.size(); offset++) {
    for (int bit = 0; bit < 8; bit++) {
      if (!parse(flip(good, offset, bit), sample, out)) {
        refused++;
      } else if (MessageDifferencer::Equals(original, sample)) {
        same++;
      } else {
        changed++;
      }
    }
  }
  std::cout << "\none bit flipped, " << good.size() * 8 << " messages: " << refused
            << " refused, " << changed << " accepted with other content, " << same
            << " unchanged\n";

  example(good, 38, 7);  // in the payload of gauge
  example(good, 10, 3);  // in the tag of time_ms
  example(good, 10, 5);  // in the same tag
  example(good, 12, 7);  // the continuation bit of the second byte of time_ms
}
```

</details>

<details>
<summary>Code (damage.py)</summary>

```python
"""Parses the messages of damage.txt with pbdump and compares with the C++ verdicts.
Then it counts the refused messages by the part of the message that was damaged.

  python3 damage.py
"""
from collections import Counter

import pbdump

TYPE = "metrics.Sample"
schema = pbdump.load_schema("metrics.desc")

def parts(buf, pos, end, message):
    """Says for every byte of a message which part it belongs to."""
    for rec in pbdump.read_records(buf, pos, end):
        fld = message.fields[rec.number]
        tag_end = pbdump.read_varint(buf, rec.pos, rec.start)[1]
        yield from ["tags"] * (tag_end - rec.pos)
        yield from ["lengths"] * (rec.start - tag_end)
        if fld.kind == "message":
            yield from parts(buf, rec.start, rec.end, schema[fld.type_name])
        else:
            part = "letters" if fld.kind == "string" else fld.name
            yield from [part] * (rec.end - rec.start)

def error(data):
    try:
        pbdump.decode(data, schema, TYPE)
        return ""
    except pbdump.DecodeError as err:
        return err.reason

cases = []
with open("damage.txt") as lines:
    for line in lines:
        cpp, _, text = line.partition(" ")
        cases.append((cpp == "true", error(bytes.fromhex(text))))
different = sum(accepted != (reason == "") for accepted, reason in cases)
print(f"{len(cases)} damaged messages, C++ and pbdump disagree on {different}")

with open("cpu_temp.binpb", "rb") as stream:
    good = stream.read()
count = Counter()
flips = cases[len(good):]  # the cut messages come first, then 8 flips per byte
for part, first in zip(parts(good, 0, len(good), schema[TYPE]), range(0, len(flips), 8)):
    for accepted, reason in flips[first:first + 8]:
        for row in (part, "sum"):
            count[row, "flips"] += 1
            count[row, "refused"] += not accepted
            count[row, "utf8"] += reason.startswith("invalid UTF-8")
            count[row, "accepted"] += accepted

print("bit flipped in  bytes  messages  refused  for UTF-8  accepted")
for row in ("tags", "lengths", "letters", "time_ms", "unit", "gauge", "sum"):
    print(f"{row:14}  {count[row, 'flips'] // 8:5}  {count[row, 'flips']:8}"
          f"  {count[row, 'refused']:7}  {count[row, 'utf8']:9}"
          f"  {count[row, 'accepted']:8}")
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh damage.cpp metrics.proto
python3 pbdump.py cpu_temp.binpb metrics.desc metrics.Sample
# -> off  tag   field  wire    len      payload                  value
# ->   0  0a        1  LEN     08 = 8   63 70 75 5f 74 65 6d 70  name: string "cpu_temp"
# ->  10  10        2  VARINT           80 a0 fd d3 aa 34        time_ms: int64 1798156800000
# ->  17  1a        3  LEN     0b = 11                           labels: map entry
# ->  19    0a      1  LEN     04 = 4   68 6f 73 74                key: string "host"
# ->  25    12      2  LEN     03 = 3   77 65 62                   value: string "web"
# ->  30  20        4  VARINT           03                       unit: Unit UNIT_CELSIUS (3)
# ->  32  29        5  I64              00 00 00 00 00 c0 44 40  gauge: double 41.5
./damage 2> /dev/null
# -> cut to 0..40 bytes, accepted: 0 10 17 30 32
# -> one bit flipped, 328 messages: 83 refused, 245 accepted with other content, 0 unchanged
# -> offset 38, c0 -> 40: accepted
# -> modified: gauge: 41.5 -> 40.5
# -> offset 10, 10 -> 18: accepted
# -> added: 3[0]: 1798156800000
# -> deleted: time_ms: 1798156800000
# -> offset 10, 10 -> 30: accepted
# -> deleted: time_ms: 1798156800000
# -> offset 12, a0 -> 20: accepted
# -> added: 2[0]: "web"
# -> added: 13[0]: 111
# -> added: 14[0]: { ... }
# -> added: 13718847[0]: 0x040a0b1a
# -> modified: time_ms: 1798156800000 -> 4096
# -> deleted: labels[host]: "web"
python3 damage.py
# -> 369 damaged messages, C++ and pbdump disagree on 0
# -> bit flipped in  bytes  messages  refused  for UTF-8  accepted
# -> tags                7        56       31          0        25
# -> lengths             4        32       31          0         1
# -> letters            15       120       15         15       105
# -> time_ms             6        48        5          0        43
# -> unit                1         8        1          0         7
# -> gauge               8        64        0          0        64
# -> sum                41       328       83         15       245
xxd -p cpu_temp.binpb | sed "s/80a0fd/8020fd/" | xxd -r -p > flipped.binpb
python3 pbdump.py flipped.binpb metrics.desc metrics.Sample
# -> off  tag             field  wire    len     payload                  value
# ->   0  0a                  1  LEN     08 = 8  63 70 75 5f 74 65 6d 70  name: string "cpu_temp"
# ->  10  10                  2  VARINT          80 20                    time_ms: int64 4096
# ->  13  fd d3 aa 34  13718847  I32             1a 0b 0a 04              unknown 0x040a0b1a
# ->  21  68                 13  VARINT          6f                       unknown 111
# ->  23  73                 14  SGROUP                                   unknown group
# ->  24  74                 14  EGROUP                                   end of group
# ->  25  12                  2  LEN     03 = 3  77 65 62                 unknown string "web"
# ->  30  20                  4  VARINT          03                       unit: Unit UNIT_CELSIUS (3)
# ->  32  29                  5  I64             00 00 00 00 00 c0 44 40  gauge: double 41.5
```

</details>

Message bị cắt đúng ở ranh giới giữa hai record vẫn hợp lệ: năm vị trí 0, 10, 17, 30 và 32 là offset của năm record. Bên đọc chỉ thấy các field sau đó chưa được đặt.

Với 328 lần lật một bit, 83 lần parse thất bại, còn 245 lần parse thành công với nội dung khác. Kết quả tùy vào phần bị lật:

<div align="center">

| Phần của message | Số byte | Số lần lật | Bị từ chối | Được nhận |
|:---|---:|---:|---:|---:|
| Tag | 7 | 56 | 31 | 25 |
| Độ dài | 4 | 32 | 31 | 1 |
| Chữ (`cpu_temp`, `host`, `web`) | 15 | 120 | 15 | 105 |
| Varint của `time_ms` | 6 | 48 | 5 | 43 |
| Varint của `unit` | 1 | 8 | 1 | 7 |
| 8 byte của `gauge` | 8 | 64 | 0 | 64 |
| **Cộng** | **41** | **328** | **83** | **245** |

</div>

Tag và độ dài cho biết các record sau bắt đầu ở đâu. Hỏng chúng thì parse thường gặp lỗi: 62 trong 88 lần. Trong 26 lần còn lại, 25 lần tag trở thành một tag hợp lệ khác, như hai ca trong bảng thứ hai. Lần cuối là độ dài của key từ 4 thành 0: bốn chữ `host` được đọc như các record, giống ở mục 3.5.

Byte của giá trị thì gần như không có gì để kiểm, nên chỉ 21 trong 240 lần bị từ chối:

- **Chữ.** Bộ parse chỉ kiểm UTF-8. Lật bit cao nhất của một chữ ASCII thì chuỗi không còn là UTF-8, và đó là cả 15 lần bị từ chối. Lật một trong bảy bit còn lại thì được một ký tự ASCII khác.
- **Varint.** Lật bit nối tiếp làm varint kết thúc sớm hơn, hoặc lấn sang byte sau. `time_ms` có sáu bit như vậy, và lật năm trong sáu bit đó làm parse thất bại. Khi `03` của `unit` thành `83`, varint lấy luôn tag của `gauge`. Byte `00` kế tiếp bị đọc thành một tag có số hiệu 0, nên parse thất bại.
- **Số cố định.** Tám byte bất kỳ luôn là một `double`, nên cả 64 lần đều được nhận.

Vài ca trong output cho thấy dữ liệu sai ra sao khi parse thành công:

<div align="center">

| Bit bị lật | Hậu quả |
|:---|:---|
| Trong giá trị của `gauge` | 41.5 thành 40.5 |
| Trong tag, field 2 thành field 3 | `time_ms` mất, record thành unknown field vì `labels` không phải VARINT |
| Trong tag, field 2 thành field 6 | Giá trị vào `delta`, rồi bị `gauge` cùng oneof thay thế |
| Bit nối tiếp ở byte thứ hai của `time_ms` | `time_ms` thành 4096, và nhãn `host` mất |

</div>

Ca cuối cho thấy một bit hỏng có thể lan sang các record sau. Varint kết thúc sớm ở `80 20`, tức 4096. Bốn byte còn lại của nó, `fd d3 aa 34`, trở thành một tag: field 13718847, wire type I32. Record đó lấy 4 byte tiếp theo làm giá trị, và 4 byte này gồm tag và độ dài của cả nhãn lẫn key. Phần còn lại của nhãn được đọc thành field 13, một group rỗng số 14, và một field 2 kiểu LEN mang chuỗi `web`. Cả ba đều thành unknown field, nên parse vẫn thành công.

> Parse trả về `true` không chứng minh dữ liệu nguyên vẹn. Độ dài và tính toàn vẹn phải do lớp bên ngoài bảo đảm: định dạng file, tiền tố độ dài (mục 7.4), checksum hay TLS.

### 4.6. Giới hạn

Có ba giới hạn cần biết khi thiết kế một message:

<div align="center">

| Giới hạn | Giá trị | Khi vượt |
|:---|:---|:---|
| Số hiệu field | 1 tới 536870911, trừ dải 19000-19999 | `protoc` từ chối schema |
| Số tầng lồng nhau khi parse | 100 với C++ và Java, 10000 với Go | Parse thất bại |
| Kích thước message | Dưới 2 GiB | Serialize hoặc parse thất bại |

</div>

Hai giới hạn sau lấy từ [proto-limits.md dòng 64-81](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/proto-limits.md?plain=1#L64-L81). Lab dưới đây chạm vào từng giới hạn:

<details>
<summary>Code (bad_numbers.proto)</summary>

```cpp
// The largest field number, the first one after it, and 0.
edition = "2024";

package bad_numbers;

message Numbers {
  bool zero = 0;
  bool largest = 536870911;  // 2^29 - 1
  bool too_large = 536870912;
}
```

</details>

<details>
<summary>Code (reserved_range.proto)</summary>

```cpp
// Both ends of the range that protobuf keeps for itself, and their neighbours.
edition = "2024";

package reserved_range;

message Numbers {
  bool before = 18999;
  bool first = 19000;
  bool last = 19999;
  bool after = 20000;
}
```

</details>

<details>
<summary>Code (limits.proto)</summary>

```cpp
// Messages that reach the limits of the C++ library.
edition = "2024";

package limits;

import option "google/protobuf/cpp_features.proto";

message Node {
  Node next = 1;
  map<string, Node> children = 2;
}

message Blob {
  // absl::Cord: a tree of chunks, and one chunk may be in it many times.
  bytes data = 1 [features.(pb.cpp).string_type = CORD];
}
```

</details>

<details>
<summary>Code (limits.cpp)</summary>

```cpp
// The limits of the C++ library: levels of nesting and the size of a message.
//   bash mk.sh limits.cpp limits.proto && ./limits
#include <google/protobuf/io/coded_stream.h>

#include <climits>
#include <iomanip>
#include <iostream>
#include <string>

#include "absl/strings/cord.h"
#include "limits.pb.h"

using google::protobuf::io::CodedInputStream;

// One level = one message inside another one. The outer message does not count.
std::string chain(int levels) {
  limits::Node root;
  limits::Node* node = &root;
  for (int i = 0; i < levels; i++) node = node->mutable_next();
  return root.SerializeAsString();
}

// The same through a map: a step enters a map entry, then the Node in the entry.
std::string map_chain(int steps) {
  limits::Node root;
  limits::Node* node = &root;
  for (int i = 0; i < steps; i++) node = &(*node->mutable_children())["a"];
  return root.SerializeAsString();
}

// Groups of field 9, which Node does not have: start tags 4b, then end tags 4c.
std::string groups(int levels) {
  return std::string(levels, 0x4b) + std::string(levels, 0x4c);
}

void parse(const std::string& title, const std::string& bytes, int limit = 100) {
  CodedInputStream input(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
  input.SetRecursionLimit(limit);
  limits::Node by_default, by_limit;
  std::cout << title << std::setw(10) << by_default.ParseFromString(bytes)
            << std::setw(7) << limit << std::setw(7)
            << by_limit.ParseFromCodedStream(&input) << "\n";
}

// A Cord of any size that holds the same 1 MiB over and over.
absl::Cord big_cord(size_t size) {
  const absl::Cord chunk(std::string(1 << 20, 'x'));
  absl::Cord cord;
  while (cord.size() + chunk.size() <= size) cord.Append(chunk);
  cord.Append(chunk.Subcord(0, size - cord.size()));
  return cord;
}

void big_message(size_t payload) {
  limits::Blob blob, copy;
  blob.set_data(big_cord(payload));
  absl::Cord bytes;
  bool written = blob.SerializeToString(&bytes);
  bool parsed = written && copy.ParseFromString(bytes);
  // The library writes the tag and the length as a chunk of their own.
  // The same bytes with 100 of them in the first chunk:
  absl::Cord joined(std::string(bytes.Subcord(0, 100)));
  joined.Append(bytes.Subcord(100, bytes.size()));
  bool parsed_joined = written && copy.ParseFromString(joined);
  std::cout << std::setw(10) << payload << std::setw(14) << blob.ByteSizeLong()
            << std::setw(12) << written << std::setw(8) << parsed << std::setw(20)
            << parsed_joined << std::endl;
}

int main() {
  std::cout << std::boolalpha;
  std::cout << "levels of nesting      by default  with SetRecursionLimit\n";
  parse("next, 100 levels       ", chain(100));
  parse("next, 101 levels       ", chain(101), 101);
  parse("next, 4 levels         ", chain(4), 3);
  parse("map, 50 steps          ", map_chain(50));
  parse("map, 51 steps          ", map_chain(51));
  parse("unknown, 100 groups    ", groups(100));
  parse("unknown, 101 groups    ", groups(101));

  std::cout << "\n   payload  ByteSizeLong  serialized  parsed  longer first chunk\n";
  big_message(INT_MAX - 17);
  big_message(INT_MAX - 16);
  big_message(INT_MAX - 15);
  big_message(INT_MAX - 6);  // 6 = 1 byte of tag + 5 bytes of length
  big_message(INT_MAX - 5);

  std::cout << "\nthe last message again, into a std::string" << std::endl;
  limits::Blob blob;
  blob.set_data(big_cord(INT_MAX - 5));
  std::string bytes;
  bool written = blob.SerializeToString(&bytes);
  std::cout << "SerializeToString  " << written << ", " << bytes.size() << " bytes"
            << std::endl;
  std::cout << "SerializeAsString  " << blob.SerializeAsString().size() << " bytes\n";
}
```

</details>

<details>
<summary>Output</summary>

```bash
pb/bin/protoc -o /dev/null bad_numbers.proto
# -> bad_numbers.proto:7:15: Field numbers must be positive integers.
# -> bad_numbers.proto:9:20: Field numbers cannot be greater than 536870911.
# -> bad_numbers.proto:7:15: Suggested field numbers for bad_numbers.Numbers: 1, 2
pb/bin/protoc -o /dev/null reserved_range.proto
# -> reserved_range.proto: Field numbers 19000 through 19999 are reserved for the protocol buffer library implementation.
# -> reserved_range.proto: Field numbers 19000 through 19999 are reserved for the protocol buffer library implementation.
bash mk.sh limits.cpp limits.proto
./limits 2>&1 | sed -E 's/^E[0-9]+ [0-9:.]+ +[0-9]+ /E /'
# -> levels of nesting      by default  with SetRecursionLimit
# -> next, 100 levels             true    100   true
# -> next, 101 levels            false    101   true
# -> next, 4 levels               true      3  false
# -> map, 50 steps                true    100   true
# -> map, 51 steps               false    100  false
# -> unknown, 100 groups          true    100   true
# -> unknown, 101 groups         false    100  false
# ->
# ->    payload  ByteSizeLong  serialized  parsed  longer first chunk
# -> 2147483630    2147483636        true    true                true
# -> 2147483631    2147483637        true   false                true
# -> 2147483632    2147483638        true   false               false
# -> 2147483641    2147483647        true   false               false
# -> WARNING: All log messages before absl::InitializeLog() is called are written to STDERR
# -> E message_lite.cc:684] Exceeded maximum protobuf size of 2GB: 2147483648
# -> 2147483642    2147483648       false   false               false
# ->
# -> the last message again, into a std::string
# -> E message_lite.cc:613] limits.Blob exceeded maximum protobuf size of 2GB: 2147483648
# -> SerializeToString  false, 0 bytes
# -> E message_lite.cc:613] limits.Blob exceeded maximum protobuf size of 2GB: 2147483648
# -> SerializeAsString  0 bytes
```

</details>

**Số hiệu field.** Tag có 32 bit, ba bit là wire type, nên số hiệu lớn nhất là $2^{29} - 1$ ([descriptor.h dòng 967-972](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/descriptor.h#L967-L972)).

**Số tầng lồng nhau.** Mỗi message hay group nằm trong một message khác là một tầng, không tính message ngoài cùng. Thư viện C++ đọc được 100 tầng và từ chối tầng thứ 101. Giới hạn này tồn tại để một message ác ý không làm tràn stack ([coded_stream.h dòng 387-394](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/io/coded_stream.h#L387-L394)). Map có value là message tốn hai tầng mỗi bước, một cho entry và một cho value, nên chỉ lồng được 50 bước. Group trong unknown field cũng bị đếm. `ParseFromString` không cho đổi giới hạn. Muốn đổi thì gọi `SetRecursionLimit` trên một `CodedInputStream`, rồi parse bằng `ParseFromCodedStream`, và kiểm thêm `ConsumedEntireMessage()` vì hàm này không báo khi còn byte thừa ([message_lite.h dòng 435-442](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.h#L435-L442)).

**Kích thước.** Serialize được message tới $2^{31} - 1$ byte, còn 2147483648 byte bị từ chối kèm một dòng log ([message_lite.cc dòng 610-616](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.cc#L610-L616)). Bên đọc dừng sớm hơn một chút, nên có message ghi được mà không đọc lại được. Nó từ chối mọi field dài hơn $2^{31} - 1 - 16 = 2147483631$ byte, để phép cộng độ dài với vị trí đang đọc không tràn số nguyên 32 bit ([parse_context.cc dòng 564-569](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/parse_context.cc#L564-L569)). Message trong lab dài hơn field `data` 6 byte, là một byte tag và 5 byte độ dài.

Ở sát giới hạn, kết quả còn tùy vào cách dữ liệu được chia thành đoạn. Cột `parsed` đọc đúng những gì thư viện ghi ra, trong đó đoạn đầu chỉ có 6 byte vừa nói. Với `data` dài 2147483631 byte, bộ đếm số byte còn được đọc khi đó về 0 đúng ở cuối message. Thư viện coi đó là dừng ở một giới hạn chứ không phải hết dữ liệu, nên trả về `false` ([parse_context.h dòng 473-487](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/parse_context.h#L473-L487), [message_lite.cc dòng 257-262](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.cc#L257-L262)). Cột `longer first chunk` đọc cùng các byte đó với đoạn đầu dài 100 byte, và thành công.

`SerializeAsString` không có cách nào báo lỗi. Nó trả về chuỗi rỗng, và chuỗi rỗng cũng là kết quả đúng của một message rỗng ([message_lite.cc dòng 657-666](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.cc#L657-L666)). Message có thể lớn thì nên dùng `SerializeToString` và kiểm giá trị trả về.

Các giới hạn trên là mức cứng. Tài liệu khuyên dừng sớm hơn nhiều: message lớn hơn khoảng một megabyte thì nên chọn cách khác, như chia thành nhiều message nhỏ ([techniques.md dòng 39-48](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/techniques.md?plain=1#L39-L48)).

## 5. Sự có mặt của field (field presence)

Field presence là khả năng phân biệt "field được đặt bằng 0" với "field chưa được đặt". Trong byte, hai trường hợp này có thể khác nhau: một bên có record mang giá trị 0, một bên không có record nào. Schema quyết định class có giữ được khác biệt đó hay không.

### 5.1. Implicit và explicit presence

Có hai kiểu presence ([implicit-presence.md dòng 32-42](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/design-decisions/implicit-presence.md?plain=1#L32-L42)):

<div align="center">

| Điểm so sánh | Implicit presence | Explicit presence |
|:---|:---|:---|
| Hàm `has_` | không có | có |
| Đặt field bằng 0 rồi serialize | không ghi gì | ghi một record mang giá trị 0 |
| Field đơn không phải message | proto3, khi không có `optional` | proto2, edition, và proto3 có `optional` |
| Message lồng, member của oneof | không bao giờ | trong mọi cú pháp |
| `repeated` và map | trong mọi cú pháp | không bao giờ |

</div>

Lab dưới đây khai báo cùng một luật cảnh báo theo ba cách, rồi in byte của giá trị 0 và của field chưa đặt:

<details>
<summary>Code (alert.proto)</summary>

```cpp
// An alert rule in proto3: without and with the label optional.
syntax = "proto3";

package alert;

message Rule {
  string metric = 1;
  double threshold = 2;
  bool enabled = 3;
}

message OptionalRule {
  optional string metric = 1;
  optional double threshold = 2;
  optional bool enabled = 3;
}
```

</details>

<details>
<summary>Code (alert_2024.proto)</summary>

```cpp
// The fields of alert.Rule in edition 2024.
edition = "2024";

package alert;

message EditionRule {
  string metric = 1;
  double threshold = 2;
  bool enabled = 3;
}
```

</details>

<details>
<summary>Code (presence.cpp)</summary>

```cpp
// The bytes of 0 and of "not set", with implicit and with explicit presence.
//   bash mk.sh presence.cpp alert.proto alert_2024.proto && ./presence
#include <iomanip>
#include <iostream>
#include <string>

#include "alert.pb.h"
#include "alert_2024.pb.h"
#include "lab.hpp"

void show(const std::string& title, const std::string& bytes) {
  std::cout << "  " << title << std::setw(4) << bytes.size() << " bytes  " << hex(bytes)
            << "\n";
}

template <class Rule>
void write(const std::string& title) {
  Rule none, zero, on, minus;
  zero.set_threshold(0);
  zero.set_enabled(false);
  on.set_threshold(80);
  on.set_enabled(true);
  minus.set_threshold(-0.0);

  std::cout << title << "\n";
  show("nothing set               ", none.SerializeAsString());
  show("threshold 0, enabled no   ", zero.SerializeAsString());
  show("threshold 80, enabled yes ", on.SerializeAsString());
  show("threshold -0.0            ", minus.SerializeAsString());
}

template <class Rule>
void read(const std::string& title, const std::string& bytes) {
  Rule rule;
  bool ok = rule.ParseFromString(bytes);
  std::cout << title << (ok ? "ok" : "error") << ", threshold " << rule.threshold()
            << ", has_threshold " << rule.has_threshold() << "\n";
}

int main() {
  write<alert::Rule>("proto3");
  write<alert::OptionalRule>("proto3 with optional");
  write<alert::EditionRule>("edition 2024");

  // read<alert::Rule>(...) does not compile:
  //   error: 'class alert::Rule' has no member named 'has_threshold'
  std::cout << std::boolalpha;
  std::string zero = unhex("11  00 00 00 00 00 00 00 00");
  read<alert::EditionRule>("edition 2024 reads 0 bytes: ", "");
  read<alert::EditionRule>("edition 2024 reads 9 bytes: ", zero);
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh presence.cpp alert.proto alert_2024.proto
./presence
# -> proto3
# ->   nothing set                  0 bytes
# ->   threshold 0, enabled no      0 bytes
# ->   threshold 80, enabled yes   11 bytes  11 00 00 00 00 00 00 54 40 18 01
# ->   threshold -0.0               9 bytes  11 00 00 00 00 00 00 00 80
# -> proto3 with optional
# ->   nothing set                  0 bytes
# ->   threshold 0, enabled no     11 bytes  11 00 00 00 00 00 00 00 00 18 00
# ->   threshold 80, enabled yes   11 bytes  11 00 00 00 00 00 00 54 40 18 01
# ->   threshold -0.0               9 bytes  11 00 00 00 00 00 00 00 80
# -> edition 2024
# ->   nothing set                  0 bytes
# ->   threshold 0, enabled no     11 bytes  11 00 00 00 00 00 00 00 00 18 00
# ->   threshold 80, enabled yes   11 bytes  11 00 00 00 00 00 00 54 40 18 01
# ->   threshold -0.0               9 bytes  11 00 00 00 00 00 00 00 80
# -> edition 2024 reads 0 bytes: ok, threshold 0, has_threshold false
# -> edition 2024 reads 9 bytes: ok, threshold 0, has_threshold true
grep '::has_' alert.pb.h
# -> inline bool OptionalRule::has_metric() const {
# -> inline bool OptionalRule::has_threshold() const {
# -> inline bool OptionalRule::has_enabled() const {
```

</details>

Với proto3 không có `optional`, `threshold` bằng 0 và `enabled` bằng `false` cho ra 0 byte, y như khi chưa đặt gì. Với `optional` hay edition 2024, cùng hai giá trị đó là 11 byte, và bên đọc thấy `has_threshold` là `true`. Class proto3 cũng không có hàm `has_threshold`, nên chương trình không thể hỏi câu đó.

Dòng `threshold -0.0` có 9 byte ở cả ba cách. Class proto3 so các bit của số với 0, không so giá trị (code ở mục 5.3), và -0.0 có bit dấu bằng 1.

Trang thiết kế của Protobuf gọi implicit presence là một quyết định mà nhóm phát triển hối tiếc, và khuyên không dùng nó cho field mới ([implicit-presence.md dòng 10-14](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/design-decisions/implicit-presence.md?plain=1#L10-L14)). Trong proto3, điều đó nghĩa là thêm `optional` trước field đơn. Đổi một field từ implicit sang explicit không làm hỏng các byte đã ghi ([field_presence.md dòng 263-275](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/field_presence.md?plain=1#L263-L275)).

### 5.2. Cập nhật một phần

Với implicit presence, bên gửi không gửi được lệnh "đặt field về 0". Lab dưới đây có một server giữ luật cảnh báo đang bật. Client gửi một message chỉ đặt `enabled = false`, và server gộp message đó vào luật đang giữ:

<details>
<summary>Code</summary>

```cpp
// An update that sets a field to false: with implicit presence nothing happens.
//   bash mk.sh patch.cpp alert.proto alert_2024.proto && ./patch
#include <iostream>
#include <string>

#include "alert.pb.h"
#include "alert_2024.pb.h"
#include "lab.hpp"

template <class Rule>
Rule stored_rule() {
  Rule rule;
  rule.set_metric("cpu_temp");
  rule.set_threshold(80);
  rule.set_enabled(true);
  return rule;
}

template <class Rule>
void print(const std::string& title, const Rule& rule) {
  std::cout << title << rule.metric() << ", " << rule.threshold() << ", "
            << (rule.enabled() ? "enabled" : "disabled") << "\n";
}

// The client sends enabled = false, the server merges it into the stored rule.
template <class Rule>
void update(const std::string& title) {
  Rule change;
  change.set_enabled(false);
  std::string bytes = change.SerializeAsString();

  Rule stored = stored_rule<Rule>();
  Rule patch;
  bool ok = patch.ParseFromString(bytes);
  stored.MergeFrom(patch);
  std::cout << title << "\n  patch   " << bytes.size() << " bytes  " << hex(bytes)
            << "\n  parse   " << (ok ? "ok" : "error") << "\n";
  print("  stored  ", stored);
}

int main() {
  update<alert::Rule>("proto3");
  update<alert::EditionRule>("edition 2024");

  // An explicit false on its way through a program with the implicit class.
  alert::EditionRule sent;
  sent.set_metric("cpu_temp");
  sent.set_enabled(false);
  alert::Rule relay;
  alert::EditionRule received;
  bool ok = relay.ParseFromString(sent.SerializeAsString()) &&
            received.ParseFromString(relay.SerializeAsString());
  std::cout << "edition 2024 -> proto3 -> edition 2024: " << (ok ? "ok" : "error")
            << std::boolalpha << "\n  sent      " << hex(sent.SerializeAsString())
            << "  has_enabled " << sent.has_enabled() << "\n  relayed   "
            << hex(relay.SerializeAsString()) << "        has_enabled "
            << received.has_enabled() << "\n";

  // The same two bytes on a proto3 server: merged as a message, or parsed in place.
  std::string bytes = unhex("18 00");
  alert::Rule patch;
  alert::Rule merged = stored_rule<alert::Rule>();
  alert::Rule in_place = stored_rule<alert::Rule>();
  ok = patch.ParseFromString(bytes) && in_place.MergeFromString(bytes);
  merged.MergeFrom(patch);
  std::cout << "proto3 server, patch 18 00: " << (ok ? "ok" : "error") << "\n";
  print("  ParseFromString + MergeFrom  ", merged);
  print("  MergeFromString              ", in_place);
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh patch.cpp alert.proto alert_2024.proto
./patch
# -> proto3
# ->   patch   0 bytes
# ->   parse   ok
# ->   stored  cpu_temp, 80, enabled
# -> edition 2024
# ->   patch   2 bytes  18 00
# ->   parse   ok
# ->   stored  cpu_temp, 80, disabled
# -> edition 2024 -> proto3 -> edition 2024: ok
# ->   sent      0a 08 63 70 75 5f 74 65 6d 70 18 00  has_enabled true
# ->   relayed   0a 08 63 70 75 5f 74 65 6d 70        has_enabled false
# -> proto3 server, patch 18 00: ok
# ->   ParseFromString + MergeFrom  cpu_temp, 80, enabled
# ->   MergeFromString              cpu_temp, 80, disabled
```

</details>

<div align="center">

| Tình huống | Byte của lệnh | Kết quả |
|:---|:---|:---|
| Hai bên dùng proto3 | 0 byte | Cảnh báo vẫn bật, không có lỗi nào |
| Hai bên dùng edition 2024 | `18 00` | Cảnh báo tắt |
| Lệnh đi qua một chương trình proto3 ở giữa | `18 00`, tới nơi còn 0 byte cho field này | Bên nhận thấy `enabled` chưa đặt |

</div>

Ở dòng cuối, chương trình ở giữa đọc được `false` nhưng không ghi lại nó. "Tắt" vì vậy biến thành "không nói gì".

Hai dòng cuối của output là ngoại lệ mà mục 4.3 nhắc tới. Server proto3 nhận `18 00`. Nếu nó parse vào một message riêng rồi gọi `MergeFrom`, số 0 bị bỏ qua. Nếu nó gọi `MergeFromString` thẳng trên luật đang giữ, số 0 ghi đè giá trị cũ. Tài liệu nêu đúng trường hợp này ([implicit-presence.md dòng 208-215](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/design-decisions/implicit-presence.md?plain=1#L208-L215)).

Cách sửa là dùng explicit presence. Không đổi được schema thì cần một cơ chế bên ngoài như `FieldMask`, danh sách tên những field mà bên gửi muốn đổi ([field_presence.md dòng 254-261](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/field_presence.md?plain=1#L254-L261)).

### 5.3. Has-bit trong code sinh ra

Trong C++, explicit presence là một bit cho mỗi field, gọi là has-bit. Các bit nằm trong mảng `_has_bits_`. Output dưới đây trích code mà `protoc` sinh cho `threshold` ở lab của mục 5.1:

<details>
<summary>Output</summary>

```bash
sed -n '/^inline bool EditionRule::has_threshold/,/^}/p' alert_2024.pb.h
# -> inline bool EditionRule::has_threshold() const {
# ->   bool value = CheckHasBit(_impl_._has_bits_[0], 0x00000002U);
# ->   return value;
# -> }
sed -n '/^inline void EditionRule::set_threshold/,/^}/p' alert_2024.pb.h
# -> inline void EditionRule::set_threshold(double value) {
# ->   _internal_set_threshold(value);
# ->   SetHasBit(_impl_._has_bits_[0], 0x00000002U);
# ->   // @@protoc_insertion_point(field_set:alert.EditionRule.threshold)
# -> }
sed -n '/^inline void EditionRule::clear_threshold/,/^}/p' alert_2024.pb.h
# -> inline void EditionRule::clear_threshold() {
# ->   ::google::protobuf::internal::TSanWrite(&_impl_);
# ->   _impl_.threshold_ = 0.;
# ->   ClearHasBit(_impl_._has_bits_[0], 0x00000002U);
# -> }
grep -m1 -A5 '^    // double threshold = 2;' alert_2024.pb.cc
# ->     // double threshold = 2;
# ->     if (CheckHasBit(cached_has_bits, 0x00000002U)) {
# ->       target = stream->EnsureSpace(target);
# ->       target = ::_pbi::WireFormatLite::WriteDoubleToArray(
# ->           2, this_._internal_threshold(), target);
# ->     }
grep -m1 -A7 '^    // double threshold = 2;' alert.pb.cc
# ->     // double threshold = 2;
# ->     if (CheckHasBit(cached_has_bits, 0x00000002U)) {
# ->       if (::absl::bit_cast<::uint64_t>(this_._internal_threshold()) != 0) {
# ->         target = stream->EnsureSpace(target);
# ->         target = ::_pbi::WireFormatLite::WriteDoubleToArray(
# ->             2, this_._internal_threshold(), target);
# ->       }
# ->     }
```

</details>

`_has_bits_[0]` là một số 32 bit, mỗi bit ứng với một field, và `0x2` là bit của `threshold`. `set_threshold` bật bit này với bất kỳ giá trị nào, kể cả 0. `clear_threshold` đưa giá trị về mặc định và tắt bit. Khi serialize, class của edition 2024 chỉ nhìn bit. Class của proto3 cũng có bit đó, nhưng còn so giá trị với 0.

Vì sao class proto3 vẫn có bit? Ở đó bit chỉ là gợi ý: bằng 0 thì field chắc chắn chưa đặt, bằng 1 thì mới là có thể, nên vẫn phải xem giá trị ([descriptor.h dòng 3361-3367](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/descriptor.h#L3361-L3367)). Bit này giúp class bỏ qua nhanh nhiều field chưa đặt cùng lúc ([implicit-presence.md dòng 145-149](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/design-decisions/implicit-presence.md?plain=1#L145-L149)), và không có hàm công khai nào đọc nó.

### 5.4. Giá trị mặc định

Giá trị mặc định thuộc về schema của bên đọc, không nằm trong byte. Khi field vắng mặt, mỗi bên tự trả giá trị mặc định ghi trong schema của mình. Lab dưới đây có hai phiên bản của một schema, với cổng mặc định 4317 và 4318:

<details>
<summary>Code (port.proto)</summary>

```cpp
// The same field with two default values: the address of a metrics collector.
edition = "2024";

package port;

message Collector {
  string host = 1;
  int32 port = 2 [default = 4317];
}

// The next version of the schema.
message NewCollector {
  string host = 1;
  int32 port = 2 [default = 4318];
}
```

</details>

<details>
<summary>Code (defaults.cpp)</summary>

```cpp
// A default value belongs to the schema of the reader, it is not in the bytes.
//   bash mk.sh defaults.cpp port.proto && ./defaults
#include <iostream>
#include <string>

#include "lab.hpp"
#include "port.pb.h"

template <class Collector>
void read(const std::string& title, const std::string& bytes) {
  Collector collector;
  bool ok = collector.ParseFromString(bytes);
  std::cout << title << (ok ? "ok" : "error") << ", port " << collector.port()
            << ", has_port " << collector.has_port() << "\n";
}

void send(const std::string& title, const port::Collector& collector) {
  std::string bytes = collector.SerializeAsString();
  std::cout << title << "  " << hex(bytes) << "\n";
  read<port::Collector>("  Collector     ", bytes);
  read<port::NewCollector>("  NewCollector  ", bytes);
}

int main() {
  std::cout << std::boolalpha;
  port::Collector collector;
  collector.set_host("otel");
  send("port not set ", collector);
  collector.set_port(4317);
  send("port set 4317", collector);
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh defaults.cpp port.proto
./defaults
# -> port not set   0a 04 6f 74 65 6c
# ->   Collector     ok, port 4317, has_port false
# ->   NewCollector  ok, port 4318, has_port false
# -> port set 4317  0a 04 6f 74 65 6c 10 dd 21
# ->   Collector     ok, port 4317, has_port true
# ->   NewCollector  ok, port 4317, has_port true
sed 's/^edition = "2024"/syntax = "proto3"/' port.proto > port_proto3.proto
pb/bin/protoc -o port.desc port_proto3.proto
# -> port_proto3.proto:8:29: Explicit default values are not allowed in proto3.
# -> port_proto3.proto:14:29: Explicit default values are not allowed in proto3.
```

</details>

Cùng sáu byte, một bên đọc ra 4317 còn bên kia đọc ra 4318. Khi bên gửi đặt cổng 4317 tường minh, giá trị nằm trong byte và hai bên đọc giống nhau. Vì vậy gần như không bao giờ nên đổi giá trị mặc định của một field đang dùng ([dos-donts.md dòng 232-238](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/best-practices/dos-donts.md?plain=1#L232-L238)). Proto3 không cho khai báo giá trị mặc định, như hai dòng lỗi cuối output.

### 5.5. Message lồng và ca OTLP

Message lồng luôn có explicit presence. Lab dưới đây cho thấy một histogram rỗng khác với không có histogram:

<details>
<summary>Code</summary>

```cpp
// A nested message without any value in it is still present.
//   bash mk.sh empty_message.cpp metrics.proto && ./empty_message
#include <iostream>
#include <string>

#include "lab.hpp"
#include "metrics.pb.h"

void send(const std::string& title, const metrics::Sample& sample) {
  std::string bytes = sample.SerializeAsString();
  metrics::Sample received;
  bool ok = received.ParseFromString(bytes);
  std::cout << title << bytes.size() << " bytes  " << hex(bytes) << "\n  reader: "
            << (ok ? "ok" : "error") << ", has_histogram " << received.has_histogram()
            << ", counts " << received.histogram().counts_size() << "\n";
}

int main() {
  std::cout << std::boolalpha;
  metrics::Sample sample;
  send("new sample           ", sample);
  sample.mutable_histogram();
  send("mutable_histogram()  ", sample);
  sample.clear_histogram();
  send("clear_histogram()    ", sample);
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh empty_message.cpp metrics.proto
./empty_message
# -> new sample           0 bytes
# ->   reader: ok, has_histogram false, counts 0
# -> mutable_histogram()  2 bytes  3a 00
# ->   reader: ok, has_histogram true, counts 0
# -> clear_histogram()    0 bytes
# ->   reader: ok, has_histogram false, counts 0
```

</details>

Gọi `mutable_histogram()` là đủ để field có mặt, dù chưa ghi gì vào trong. Nó tốn 2 byte: tag và độ dài 0. Hàm đọc `histogram()` thì không làm field có mặt: khi field chưa đặt, nó trả về một `Histogram` rỗng ([cpp-generated.md dòng 523-526](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/reference/cpp/cpp-generated.md?plain=1#L523-L526)).

Một lần đổi schema của OTLP cho thấy hai kiểu presence gặp nhau trong thực tế. OTLP là giao thức mà OpenTelemetry dùng để gửi số đo, trace và log, với message Protobuf. Ở bản 0.7.0, giá trị của một điểm đo là `double value = 4`, một field proto3 có implicit presence. Bản 0.8.0 đưa nó vào một oneof, giữ nguyên số hiệu và kiểu: `double as_double = 4`. Comment của oneof nói điểm đo không có giá trị nào là không hợp lệ. Lab dưới đây ghi điểm đo bằng schema 0.7.0, rồi đọc bằng schema 0.8.0:

<details>
<summary>Code</summary>

```bash
# Sends one data point from the OTLP 0.7.0 schema to the 0.8.0 schema.
#   bash otlp.sh get        downloads the .proto files of both versions
#   bash otlp.sh send 41.5  writes the point with 0.7.0 and reads it with 0.8.0
set -e
site=https://raw.githubusercontent.com/open-telemetry/opentelemetry-proto
metrics=opentelemetry/proto/metrics/v1/metrics.proto

get() {
  for version in 0.7.0 0.8.0; do
    # metrics.proto imports the other two.
    for name in metrics common resource; do
      file=opentelemetry/proto/$name/v1/$name.proto
      curl -sSf --create-dirs -o "otlp-$version/$file" "$site/v$version/$file"
    done
    curl -sSf -o "otlp-$version/CHANGELOG.md" "$site/v$version/CHANGELOG.md"
  done
}

send() {
  echo "time_unix_nano: 1798156800000000000 value: $1" |
    pb/bin/protoc -I otlp-0.7.0 $metrics \
      --encode=opentelemetry.proto.metrics.v1.DoubleDataPoint > point.binpb
  python3 pbdump.py point.binpb
  pb/bin/protoc -I otlp-0.8.0 $metrics \
    --decode=opentelemetry.proto.metrics.v1.NumberDataPoint < point.binpb
}

"$@"
```

</details>

<details>
<summary>Output</summary>

```bash
bash otlp.sh get
sed -n '339p;363,364p' otlp-0.7.0/opentelemetry/proto/metrics/v1/metrics.proto
# -> message DoubleDataPoint {
# ->   // value itself.
# ->   double value = 4;
sed -n '354p;378,383p' otlp-0.8.0/opentelemetry/proto/metrics/v1/metrics.proto
# -> message NumberDataPoint {
# ->   // The value itself.  A point is considered invalid when one of the recognized
# ->   // value fields is not present inside this oneof.
# ->   oneof value {
# ->     double as_double = 4;
# ->     sfixed64 as_int = 6;
# ->   }
grep -rn 'auge = 5;' otlp-0.7.0 otlp-0.8.0
# -> otlp-0.7.0/opentelemetry/proto/metrics/v1/metrics.proto:141:    DoubleGauge double_gauge = 5;
# -> otlp-0.8.0/opentelemetry/proto/metrics/v1/metrics.proto:134:    Gauge gauge = 5;
grep DoubleDataPoint otlp-0.8.0/CHANGELOG.md
# -> * :stop_sign: [BREAKING] Rename DoubleDataPoint to NumberDataPoint (#278)
bash otlp.sh send 41.5
# -> off  tag  field  wire  len  payload                  value
# ->   0  19       3  I64        00 00 74 22 15 56 f4 18  0x18f4561522740000
# ->   9  21       4  I64        00 00 00 00 00 c0 44 40  0x4044c00000000000
# -> time_unix_nano: 1798156800000000000
# -> as_double: 41.5
bash otlp.sh send 0
# -> off  tag  field  wire  len  payload                  value
# ->   0  19       3  I64        00 00 74 22 15 56 f4 18  0x18f4561522740000
# -> time_unix_nano: 1798156800000000000
```

</details>

Giá trị 41.5 tới nơi. Giá trị 0 thì không: bên gửi không ghi record nào cho nó, và bên nhận thấy một oneof trống, tức một điểm đo không hợp lệ. Lỗi kiểu này chỉ hiện ra khi số đo bằng đúng 0, nên dễ lọt qua lúc thử nghiệm. CHANGELOG của OTLP về sau có một ghi chú mô tả đúng sự cố này ([CHANGELOG.md dòng 408-422](https://github.com/open-telemetry/opentelemetry-proto/blob/v1.11.0/CHANGELOG.md?plain=1#L408-L422)).

## 6. Thay đổi schema

Byte cũ còn nằm trong file và log, và client với server không được cập nhật đúng cùng một lúc ([dos-donts.md dòng 9-12](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/best-practices/dos-donts.md?plain=1#L9-L12)). Trước khi đổi schema vì vậy cần trả lời hai câu hỏi: bên đọc mới hiểu byte cũ thế nào, và bên đọc cũ hiểu byte mới thế nào?

Bảng dưới đây dùng từ "an toàn" với nghĩa hẹp: parse không thất bại, và không byte nào bị hiểu sai. Bên đọc cũ vẫn không dùng được dữ liệu của một field mới, và mục 9.4 cho thấy hậu quả của điều đó.

<div align="center">

| Thay đổi | Kết quả với dạng nhị phân | Mục |
|:---|:---|:---|
| Thêm field với số hiệu mới | An toàn | 6.1 |
| Xóa field, giữ số hiệu trong `reserved` | An toàn | 6.1 |
| Bỏ field `required` của proto2 | Bên đọc cũ từ chối cả message | 6.1 |
| Đổi tên field, giữ số hiệu | An toàn | 6.1 |
| Đổi số hiệu, hoặc dùng lại số hiệu đã xóa | Hỏng dữ liệu, có thể không có lỗi nào | 6.2 |
| Đổi sang kiểu có cùng wire type | Parse được, giá trị giữ nguyên hoặc sai tùy cặp kiểu | 6.3 |
| Đổi sang kiểu có wire type khác | Giá trị thành unknown field | 6.3 |
| Thêm giá trị cho enum | An toàn với enum mở, có bẫy với enum đóng | 6.4 |

</div>

Bảng chỉ nói về dạng nhị phân. JSON và text format, dạng văn bản mà `protoc --decode` in ra, đều ghi tên field. Đổi tên một field vì vậy có thể làm hỏng dữ liệu ở hai dạng đó ([dos-donts.md dòng 282-290](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/best-practices/dos-donts.md?plain=1#L282-L290)).

### 6.1. Thêm và xóa field

Thêm field là an toàn theo cả hai chiều ([editions.md dòng 1043-1050](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1043-L1050)). Bên đọc cũ giữ field mới làm unknown field (mục 4.2). Bên đọc mới gặp byte cũ thì thấy field chưa được đặt, và chương trình phải tính tới trường hợp đó (mục 5).

Xóa field cũng an toàn, với một điều kiện: số hiệu của nó không được dùng lại ([editions.md dòng 1051-1055](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1051-L1055)). Câu lệnh `reserved` để `protoc` kiểm điều kiện này. Lab dưới đây xóa field `unit` khỏi schema ở mục 2.1, giữ lại số 4 và tên `unit`, rồi thử dùng lại chúng:

<details>
<summary>Code</summary>

```cpp
// metrics_v2.proto: the field unit was deleted, its number and its name are reserved.
edition = "2024";

package metrics;

message Histogram {
  repeated double bounds = 1;
  repeated uint64 counts = 2;
}

message Sample {
  reserved 4;
  reserved unit;

  string name = 1;
  int64 time_ms = 2;  // Unix time in milliseconds
  map<string, string> labels = 3;
  oneof value {
    double gauge = 5;   // current value
    sint64 delta = 6;   // change since the previous sample
    Histogram histogram = 7;
  }
}
```

</details>

<details>
<summary>Output</summary>

```bash
pb/bin/protoc --decode=metrics.Sample metrics_v2.proto < cpu_temp.binpb
# -> name: "cpu_temp"
# -> time_ms: 1798156800000
# -> labels {
# ->   key: "host"
# ->   value: "web"
# -> }
# -> gauge: 41.5
# -> 4: 3
sed 's/^  string name = 1;/&\n  uint32 retries = 4;/' metrics_v2.proto > number_again.proto
diff metrics_v2.proto number_again.proto
# -> 15a16
# -> >   uint32 retries = 4;
pb/bin/protoc -o /dev/null number_again.proto
# -> number_again.proto:12:12: Field "retries" uses reserved number 4.
# -> number_again.proto:12:12: Suggested field numbers for metrics.Sample: 8
sed 's/^  string name = 1;/&\n  string unit = 8;/' metrics_v2.proto > name_again.proto
diff metrics_v2.proto name_again.proto
# -> 15a16
# -> >   string unit = 8;
pb/bin/protoc -o /dev/null name_again.proto
# -> name_again.proto:16:10: Field name "unit" is reserved.
sed 's/reserved unit;/reserved "unit";/' metrics_v2.proto > quoted.proto
pb/bin/protoc -o /dev/null quoted.proto
# -> quoted.proto:13:12: Reserved names must be identifiers in editions, not string literals.
echo 'name: "web" unit: UNIT_CELSIUS' | pb/bin/protoc --encode=metrics.Sample metrics_v2.proto | xxd -p
# -> 0a03776562
sed '/reserved unit;/d' metrics_v2.proto > not_reserved.proto
echo 'name: "web" unit: UNIT_CELSIUS' | pb/bin/protoc --encode=metrics.Sample not_reserved.proto | xxd -p
# -> input:1:17: Message type "metrics.Sample" has no field named "unit".
# -> Failed to parse input.
```

</details>

Schema mới đọc được 41 byte cũ: record `20 03` của `unit` in ra dưới dạng unknown field `4: 3`. `protoc` từ chối một field mới mang số 4, và gợi ý số 8. Nó cũng từ chối một field mới tên `unit`, dù field đó mang số 8 còn trống.

Byte không chứa tên, vậy giữ tên để làm gì? JSON và text format có ghi tên field, nên một tên được dùng lại sẽ gây nhầm lẫn ở hai dạng đó ([editions.md dòng 265-267](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L265-L267)). Khi đọc text format, thư viện C++ còn bỏ qua field có tên đã giữ thay vì báo lỗi ([dòng 269-272](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L269-L272)). Hai lệnh cuối của output cho thấy khác biệt đó.

Trong edition, tên đứng sau `reserved` không có dấu ngoặc kép. Trong proto2 và proto3 thì phải có ([parser.cc dòng 1852-1869](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/compiler/parser.cc#L1852-L1869)).

**Field `required` của proto2.** Proto2 có thêm một cách khai báo là `required`: thiếu field đó thì cả message bị từ chối khi parse. Phép kiểm chạy sau khi vòng lặp parse đã đọc xong mọi byte ([message_lite.cc dòng 241-246](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.cc#L241-L246)). Lab dưới đây đổi field `name` từ `required` sang `optional`. Bên ghi mới gửi một danh sách hai máy, trong đó một máy không có tên. Sau đó bên ghi cũ cũng thử ghi một máy không có tên:

<details>
<summary>Code (hosts_v1.proto)</summary>

```cpp
// The hosts to monitor, in proto2: a host without a name is refused.
syntax = "proto2";

package hosts_v1;

message Host {
  required string name = 1;
  optional int32 port = 2;
}

message HostList {
  repeated Host hosts = 1;
}
```

</details>

<details>
<summary>Code (hosts_v2.proto)</summary>

```cpp
// The next version of the schema: the name is optional.
syntax = "proto2";

package hosts_v2;

message Host {
  optional string name = 1;
  optional int32 port = 2;
}

message HostList {
  repeated Host hosts = 1;
}
```

</details>

<details>
<summary>Code (required.cpp)</summary>

```cpp
// A new writer leaves out a field that the old reader calls required.
//   bash mk.sh required.cpp hosts_v1.proto hosts_v2.proto && ./required
#include <iostream>
#include <string>

#include "hosts_v1.pb.h"
#include "hosts_v2.pb.h"
#include "lab.hpp"

int main() {
  hosts_v2::HostList list;
  hosts_v2::Host* web = list.add_hosts();
  web->set_name("web");
  web->set_port(80);
  list.add_hosts()->set_port(5432);  // no name
  const std::string bytes = list.SerializeAsString();
  std::cout << "new writer  " << bytes.size() << " bytes  " << hex(bytes) << std::endl;

  hosts_v1::HostList reader;
  bool ok = reader.ParseFromString(bytes);
  std::cout << "old reader  ParseFromString         " << (ok ? "true" : "false")
            << std::endl;

  ok = reader.ParsePartialFromString(bytes);
  std::cout << "old reader  ParsePartialFromString  " << (ok ? "true" : "false");
  for (const hosts_v1::Host& host : reader.hosts()) {
    std::cout << ", port " << host.port() << (host.has_name() ? "" : " without a name");
  }
  std::cout << std::endl;

  hosts_v1::HostList incomplete;
  incomplete.add_hosts()->set_port(80);
  std::string out;
  ok = incomplete.SerializeToString(&out);
  std::cout << "old writer  SerializeToString       " << (ok ? "true" : "false") << ", "
            << hex(out) << "\n            IsInitialized           "
            << (incomplete.IsInitialized() ? "true" : "false") << std::endl;
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh required.cpp hosts_v1.proto hosts_v2.proto
./required 2>&1 | sed -E 's/^E[0-9]+ [0-9:.]+ +[0-9]+ /E /'
# -> new writer  14 bytes  0a 07 0a 03 77 65 62 10 50 0a 03 10 b8 2a
# -> WARNING: All log messages before absl::InitializeLog() is called are written to STDERR
# -> E message_lite.cc:199] Can't parse message of type "hosts_v1.HostList" because it is missing required fields: hosts[1].name
# -> old reader  ParseFromString         false
# -> old reader  ParsePartialFromString  true, port 80, port 5432 without a name
# -> old writer  SerializeToString       true, 0a 02 10 50
# ->             IsInitialized           false
```

</details>

Cả 14 byte đều đúng định dạng, nhưng một máy thiếu tên làm bên đọc cũ từ chối cả danh sách. Dòng log nêu đúng field bị thiếu, `hosts[1].name`. `ParsePartialFromString` bỏ qua phép kiểm này, và cho thấy cả hai máy đã được đọc. Khi còn một bên đọc cũ, một field `required` vì vậy gần như không thể xóa hay đổi một cách an toàn ([proto2.md dòng 173-180](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/proto2.md?plain=1#L173-L180)). Proto3 và edition không còn từ khóa này, và tài liệu khuyên kiểm field bắt buộc trong code của ứng dụng ([dòng 143-145](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/proto2.md?plain=1#L143-L145)).

Bên ghi thì không bị chặn. Trong hai dòng cuối của output, bên ghi cũ ghi một máy chỉ có `port`, dù schema của nó đòi `name`. `SerializeToString` vẫn trả về `true` và không ghi log, vì thư viện chỉ kiểm điều này trong bản debug ([message_lite.cc dòng 603-605](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.cc#L603-L605)). Muốn biết trước khi gửi thì gọi `IsInitialized()`, hàm cho biết mọi field `required` đã có giá trị hay chưa ([message_lite.h dòng 391-392](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.h#L391-L392)).

### 6.2. Dùng lại số hiệu

Wire format không có cách nào phát hiện một số hiệu bị dùng lại ([editions.md dòng 95-98](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L95-L98)). Trong lab dưới đây, ai đó đã xóa `labels` và `unit`, rồi cấp số 3 và 4 cho hai field mới là `note` và `retries`. Chương trình cho mỗi schema đọc byte của schema kia:

<details>
<summary>Code (reused.proto)</summary>

```cpp
// metrics.proto after a wrong change: the numbers 3 and 4 have new fields.
edition = "2024";

package reused;

message Histogram {
  repeated double bounds = 1;
  repeated uint64 counts = 2;
}

message Sample {
  string name = 1;
  int64 time_ms = 2;
  string note = 3;     // was: map<string, string> labels = 3;
  uint32 retries = 4;  // was: Unit unit = 4;
  oneof value {
    double gauge = 5;
    sint64 delta = 6;
    Histogram histogram = 7;
  }
}
```

</details>

<details>
<summary>Code (reuse.cpp)</summary>

```cpp
// The same bytes read by the old schema and by a schema that uses two numbers again.
//   bash mk.sh reuse.cpp metrics.proto reused.proto && ./reuse
// Needs cpu_temp.binpb, the 41 bytes that first.cpp writes.
#include <iostream>
#include <string>

#include "absl/strings/escaping.h"
#include "lab.hpp"
#include "metrics.pb.h"
#include "reused.pb.h"

void old_to_new() {
  std::string bytes = load("cpu_temp.binpb");
  reused::Sample sample;
  bool ok = sample.ParseFromString(bytes);
  std::cout << "written as metrics.Sample, read as reused.Sample: "
            << (ok ? "ok" : "error") << "\n"
            << "  retries  " << sample.retries() << "\n"
            << "  note     \"" << absl::CEscape(sample.note()) << "\"\n"
            << "  unknown  " << sample.unknown_fields().field_count() << " records\n"
            << "  written again: "
            << (sample.SerializeAsString() == bytes ? "the same bytes" : "other bytes")
            << "\n";
}

void new_to_old(const std::string& note) {
  reused::Sample written;
  written.set_note(note);
  written.set_retries(7);
  std::string bytes = written.SerializeAsString();
  save(note + ".binpb", bytes);

  metrics::Sample sample;
  bool ok = sample.ParseFromString(bytes);
  std::cout << "written as reused.Sample with note \"" << note
            << "\", read as metrics.Sample: " << (ok ? "ok" : "error") << "\n"
            << "  in      " << hex(bytes) << "\n";
  if (!ok) return;
  for (const auto& [key, value] : sample.labels()) {
    std::cout << "  labels  \"" << key << "\" -> \"" << value << "\"\n";
  }
  std::cout << "  unit    " << sample.unit() << ", name \""
            << metrics::Unit_Name(sample.unit()) << "\"\n"
            << "  out     " << hex(sample.SerializeAsString()) << "\n";
}

int main() {
  old_to_new();
  new_to_old("ok");
  new_to_old("hi");
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh reuse.cpp metrics.proto reused.proto
./reuse
# -> written as metrics.Sample, read as reused.Sample: ok
# ->   retries  3
# ->   note     "\n\004host\022\003web"
# ->   unknown  0 records
# ->   written again: the same bytes
# -> written as reused.Sample with note "ok", read as metrics.Sample: error
# ->   in      1a 02 6f 6b 20 07
# -> written as reused.Sample with note "hi", read as metrics.Sample: ok
# ->   in      1a 02 68 69 20 07
# ->   labels  "" -> ""
# ->   unit    7, name ""
# ->   out     1a 04 0a 00 12 00 20 07
pb/bin/protoc -o metrics.desc metrics.proto
pb/bin/protoc -o reused.desc reused.proto
python3 pbdump.py cpu_temp.binpb reused.desc reused.Sample
# -> off  tag  field  wire    len      payload                     value
# ->   0  0a       1  LEN     08 = 8   63 70 75 5f 74 65 6d 70     name: string "cpu_temp"
# ->  10  10       2  VARINT           80 a0 fd d3 aa 34           time_ms: int64 1798156800000
# ->  17  1a       3  LEN     0b = 11  0a 04 68 6f 73 74 12 03 ..  note: string "\n\004host\022\003web"
# ->  30  20       4  VARINT           03                          retries: uint32 3
# ->  32  29       5  I64              00 00 00 00 00 c0 44 40     gauge: double 41.5
python3 pbdump.py ok.binpb metrics.desc metrics.Sample
# -> off  tag  field  wire  len     payload  value
# ->   0  1a       3  LEN   02 = 2           labels: map entry
# -> error at offset 2: wire type 7 does not exist
python3 pbdump.py hi.binpb metrics.desc metrics.Sample
# -> off  tag   field  wire    len     payload  value
# ->   0  1a        3  LEN     02 = 2           labels: map entry
# ->   2    68     13  VARINT          69         unknown 105
# ->   4  20        4  VARINT          07       unit: Unit unlisted (7)
```

</details>

<div align="center">

| Bên ghi đặt | Bên đọc thấy | Lỗi |
|:---|:---|:---|
| `unit` = `UNIT_CELSIUS` | `retries` = 3 | không có |
| Nhãn `host` = `web` | `note` chứa các byte của một entry | không có |
| `note` = `hi` | Một nhãn có key và value rỗng | không có |
| `note` = `ok` | Không gì cả | parse thất bại |

</div>

Dòng đầu là ca khó phát hiện nhất, vì 3 là một số lần thử lại hợp lý. Hai dòng cuối cho thấy kết quả còn tùy vào nội dung của chuỗi. Bên đọc cũ coi chữ đầu tiên là một tag: `o` là byte `6f`, có wire type 7 nên cả message bị từ chối. `h` là byte `68`, một tag hợp lệ, nên bên đọc cũ nhận message và tạo ra một nhãn rỗng.

Tài liệu gọi lỗi parse là trường hợp tốt nhất, và kể thêm dữ liệu hỏng cùng việc lộ thông tin cá nhân ([editions.md dòng 100-106](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L100-L106)). Đổi số hiệu của một field đang dùng cũng cho hậu quả đó, vì nó tương đương với xóa field rồi thêm một field mới cùng kiểu ([dòng 1026-1028](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1026-L1028)). Một lý do hay gặp là đánh số lại cho đẹp ([dòng 110-113](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L110-L113)).

### 6.3. Đổi kiểu field

Byte chỉ cho biết wire type. Đổi sang một kiểu có cùng wire type thì vẫn parse được, nhưng giá trị có thể khác. Đổi sang wire type khác thì giá trị thành unknown field (mục 4.4). Hình dưới đây là kết quả của lab cho mọi cặp trong 17 kiểu:

<p align="center">
  <img src="images/type_matrix.svg" alt="Ma trận 17 kiểu ghi và 17 kiểu đọc, chia thành bốn khối theo wire type">
</p>

Lab ghi mỗi kiểu với vài giá trị, trong đó có các giá trị ở biên, rồi đọc byte bằng cả 17 kiểu. Chương trình Python tính lại từng ô bằng bộ mã hóa và giải mã riêng:

<details>
<summary>Code (matrix.proto)</summary>

```cpp
// One message per type; the only field of each message has the number 1.
edition = "2024";

package matrix;

message AsInt32 { int32 value = 1; }
message AsInt64 { int64 value = 1; }
message AsUint32 { uint32 value = 1; }
message AsUint64 { uint64 value = 1; }
message AsSint32 { sint32 value = 1; }
message AsSint64 { sint64 value = 1; }
message AsBool { bool value = 1; }
message AsEnum {
  enum Level {
    LEVEL_UNSPECIFIED = 0;
    LEVEL_HIGH = 1;
  }
  Level value = 1;
}
message AsFixed32 { fixed32 value = 1; }
message AsSfixed32 { sfixed32 value = 1; }
message AsFloat { float value = 1; }
message AsFixed64 { fixed64 value = 1; }
message AsSfixed64 { sfixed64 value = 1; }
message AsDouble { double value = 1; }
message AsString { string value = 1; }
message AsBytes { bytes value = 1; }
message AsMessage {
  message Inner {
    string name = 1;
    int64 count = 2;
  }
  Inner value = 1;
}
```

</details>

<details>
<summary>Code (values.txt)</summary>

```bash
# The values that ./matrix and matrix.py write, for each type of the writer.
# string, bytes and message: the bytes between quotes, with C escapes.
# A message has the fields string name = 1 and int64 count = 2.
int32     0 1 2 300 2147483647 -1 -2 -2147483648
int64     0 1 300 2147483648 4294967296 9223372036854775807 -1 -9223372036854775808
uint32    0 1 300 2147483647 2147483648 4294967295
uint64    0 1 300 4294967295 4294967296 9223372036854775808 18446744073709551615
sint32    0 1 2 300 2147483647 -1 -2 -2147483648
sint64    0 1 300 2147483648 4294967296 9223372036854775807 -1 -9223372036854775808
bool      false true
enum      0 1 2 300 2147483647 -1 -2147483648
fixed32   0 1 300 2147483647 2147483648 4294967295
sfixed32  0 1 300 2147483647 -1 -2147483648
float     0 1 41.5 0.1 -1 -0
fixed64   0 1 4294967296 9223372036854775807 9223372036854775808 18446744073709551615
sfixed64  0 1 4294967296 9223372036854775807 -1 -9223372036854775808
double    0 1 41.5 0.1 -1 -0
string    "" "web" "hi" "caf\303\251"
bytes     "" "web" "hi" "\377\000" "\n\003web" "\n\003web\020\310\001"
message   "" "\n\003web" "\n\003web\020\001" "\n\003web\020\310\001"
```

</details>

<details>
<summary>Code (matrix.cpp)</summary>

```cpp
// A field written with one type and read with another, for all pairs of 17 types.
//   bash mk.sh matrix.cpp matrix.proto && ./matrix values.txt
#include <google/protobuf/text_format.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "absl/strings/escaping.h"
#include "lab.hpp"
#include "matrix.pb.h"

using google::protobuf::FieldDescriptor;
using google::protobuf::Message;
using google::protobuf::TextFormat;

const char* const parse_error = "parse error";
const char* const unknown_field = "unknown field";

struct Type {
  std::string name;              // "int32"
  const FieldDescriptor* field;  // the field value of matrix.AsInt32
  const Message* prototype;      // an empty matrix.AsInt32
  std::vector<std::string> values;
};

std::vector<Type> load_types(const char* file) {
  std::map<std::string, std::vector<std::string>> values;
  std::ifstream in(file);
  for (std::string line; std::getline(in, line);) {
    std::istringstream words(line);
    std::string name, value;
    words >> name;
    while (words >> value) values[name].push_back(value);
  }
  std::vector<Type> types;
  auto* schema = matrix::AsInt32::descriptor()->file();
  for (int i = 0; i < schema->message_type_count(); i++) {
    auto* field = schema->message_type(i)->field(0);
    auto* factory = google::protobuf::MessageFactory::generated_factory();
    std::string name(field->type_name());
    types.push_back({name, field, factory->GetPrototype(schema->message_type(i)),
                     values.at(name)});
  }
  return types;
}

const Type& find(const std::vector<Type>& types, const std::string& name) {
  for (const Type& type : types) {
    if (type.name == name) return type;
  }
  throw std::invalid_argument(name);
}

// The record that the writer sends.
std::string write(const Type& type, const std::string& value) {
  std::unique_ptr<Message> message(type.prototype->New());
  bool ok;
  if (type.name == "message") {
    std::string bytes;
    auto* reflection = message->GetReflection();
    ok = absl::CUnescape(value.substr(1, value.size() - 2), &bytes) &&
         reflection->MutableMessage(message.get(), type.field)->ParseFromString(bytes);
  } else {
    ok = TextFormat::ParseFieldValueFromString(value, type.field, message.get());
  }
  if (!ok) throw std::invalid_argument(type.name + " " + value);
  return message->SerializeAsString();
}

// What the reader gets, as text: an enum as its number, a message as its bytes.
std::string read(const Type& type, const std::string& record) {
  std::unique_ptr<Message> message(type.prototype->New());
  if (!message->ParseFromString(record)) return parse_error;
  auto* reflection = message->GetReflection();
  if (!reflection->HasField(*message, type.field)) return unknown_field;
  if (type.name == "enum") {
    return std::to_string(reflection->GetEnumValue(*message, type.field));
  }
  if (type.name == "message") {
    auto& inner = reflection->GetMessage(*message, type.field);
    return "\"" + absl::CEscape(inner.SerializeAsString()) + "\"";
  }
  std::string text;
  TextFormat::PrintFieldValueToString(*message, type.field, -1, &text);
  return text;
}

std::string number(const std::string& text) {
  if (text == "false") return "0";
  if (text == "true") return "1";
  return text;
}

char cell(const Type& writer, const Type& reader) {
  bool error = false;
  bool changed = false;
  bool kept = false;  // a value other than 0 arrived the same
  for (const std::string& value : writer.values) {
    std::string record = write(writer, value);
    std::string sent = number(read(writer, record));
    std::string got = number(read(reader, record));
    if (got == unknown_field) return '-';
    if (got == parse_error) {
      error = true;
    } else if (got != sent) {
      changed = true;
    } else if (sent != "0") {
      kept = true;
    }
  }
  if (error) return '?';
  if (!changed) return '=';
  return kept ? '~' : 'x';
}

void print_matrix(const std::vector<Type>& types) {
  std::string names = "written ";
  std::string bits = "as      ";
  std::vector<int> widths;
  for (const Type& type : types) {
    size_t split = type.name.find_first_of("36");
    std::string name = type.name.substr(0, split);
    std::string size = split == std::string::npos ? "" : type.name.substr(split);
    widths.push_back(name.size() + 1);
    names += " " + name;
    bits += std::string(widths.back() - size.size(), ' ') + size;
  }
  std::printf("         read as\n%s\n%s\n", names.c_str(), bits.c_str());
  for (const Type& writer : types) {
    std::printf("%-8s", writer.name.c_str());
    for (size_t i = 0; i < types.size(); i++) {
      std::printf("%*c", widths[i], cell(writer, types[i]));
    }
    std::printf("\n");
  }
}

void print_example(const Type& writer, const std::string& value, const Type& reader) {
  std::string record = write(writer, value);
  std::printf("%c  %-8s  %-22s  %-32s  %-8s  %s\n", cell(writer, reader),
              writer.name.c_str(), value.c_str(), hex(record).c_str(),
              reader.name.c_str(), read(reader, record).c_str());
}

int main(int, char** argv) {
  std::vector<Type> types = load_types(argv[1]);
  print_matrix(types);
  std::printf(R"(
=  every value arrives the same (true is 1, an enum is its number,
   a string is its bytes, a message is its encoded bytes)
~  0 and some other values arrive the same, the rest arrives changed
x  every value arrives changed, except 0
?  some values are a parse error
-  other wire type: the value ends up in the unknown fields

   %-8s  %-22s  %-32s  %-8s  %s
)", "written", "value", "bytes", "read as", "value");
  const char* const examples[][3] = {
      {"int64", "-1", "int32"},
      {"int64", "2147483648", "int32"},
      {"int64", "4294967296", "int32"},
      {"int32", "-1", "uint32"},
      {"int32", "-1", "uint64"},
      {"uint32", "4294967295", "enum"},
      {"int32", "300", "bool"},
      {"sint32", "-1", "bool"},
      {"sint64", "2147483648", "sint32"},
      {"fixed32", "4294967295", "sfixed32"},
      {"int32", "2", "sint32"},
      {"sint32", "-1", "int32"},
      {"bool", "true", "sint32"},
      {"fixed32", "1", "float"},
      {"float", "1", "fixed32"},
      {"double", "41.5", "fixed64"},
      {"bytes", R"("\377\000")", "string"},
      {"message", R"("\n\003web\020\310\001")", "string"},
      {"string", R"("web")", "message"},
      {"string", R"("hi")", "message"},
      {"int32", "1", "fixed32"},
      {"int32", "1", "string"},
  };
  for (auto& [writer, value, reader] : examples) {
    print_example(find(types, writer), value, find(types, reader));
  }
}
```

</details>

<details>
<summary>Code (matrix.py)</summary>

```python
"""Computes the matrix and the examples of ./matrix again, with its own encoder.

  python3 matrix.py values.txt matrix.desc matrix.txt
The decoder is pbdump.decode; matrix.txt, the output of ./matrix, is only compared.
"""
import ast
import re
import struct
import sys

from pbdump import DecodeError, decode, load_schema

VARINT, I64, LEN, I32 = 0, 1, 2, 5
FIXED = dict(fixed32=(I32, "<I"), sfixed32=(I32, "<i"), float=(I32, "<f"),
             fixed64=(I64, "<Q"), sfixed64=(I64, "<q"), double=(I64, "<d"))
PARSE_ERROR, UNKNOWN_FIELD = "parse error", "unknown field"

def varint(number):
    number &= 0xFFFFFFFFFFFFFFFF  # -1 becomes 2^64 - 1
    out = bytearray()
    while number >= 0x80:
        out.append(number & 0x7F | 0x80)
        number >>= 7
    out.append(number)
    return bytes(out)

def value_of(text):
    """The text of a value as bool, bytes, int or float."""
    if text in ("false", "true"):
        return text == "true"
    if text.startswith('"'):
        return ast.literal_eval("b" + text)
    return int(text) if re.fullmatch(r"-?\d+", text) else float(text)

def encode(number, kind, value):
    if kind in FIXED:
        wire, code = FIXED[kind]
        return varint(number << 3 | wire) + struct.pack(code, value)
    if kind in ("string", "bytes", "message"):
        return varint(number << 3 | LEN) + varint(len(value)) + value
    if kind in ("sint32", "sint64"):
        value = value << 1 ^ value >> 63
    return varint(number << 3 | VARINT) + varint(value)

def encode_inner(inner):
    """The message in AsMessage: its two fields, then the unknown records."""
    out = b""
    if "name" in inner:
        out += encode(1, "string", inner["name"].encode())
    if "count" in inner:
        out += encode(2, "int64", inner["count"])
    return out + b"".join(rec.buf[rec.pos:rec.end] for rec in inner["?"])

def read(kind, record):
    try:
        message = decode(record, schema, "matrix.As" + kind.capitalize())
    except DecodeError:
        return PARSE_ERROR
    if "value" not in message:
        return UNKNOWN_FIELD
    value = message["value"]
    if kind == "message":
        return encode_inner(value)
    return value.encode() if kind == "string" else value

def cell(writer, reader):
    pairs = []
    for text in values[writer]:
        record = encode(1, writer, value_of(text))
        pairs.append((read(writer, record), read(reader, record)))
    if any(got == UNKNOWN_FIELD for _, got in pairs):
        return "-"
    if any(got == PARSE_ERROR for _, got in pairs):
        return "?"
    if all(sent == got for sent, got in pairs):
        return "="
    return "~" if any(sent == got != 0 for sent, got in pairs) else "x"

def same_example(line):
    letter, writer, text, record, reader, got = re.split(r" {2,}", line)
    data = encode(1, writer, value_of(text))
    result = read(reader, data)
    if got not in (PARSE_ERROR, UNKNOWN_FIELD):
        got = value_of(got)
        if reader == "float":  # the text is rounded, the value is not
            got = struct.unpack("<f", struct.pack("<f", got))[0]
    return (letter, record, got) == (cell(writer, reader), data.hex(" "), result)

schema = load_schema(sys.argv[2])
with open(sys.argv[1]) as lines:
    rows = [line.split() for line in lines if not line.startswith("#")]
values = {row[0]: row[1:] for row in rows}
kinds = list(values)

cells, examples = [], []
with open(sys.argv[3]) as lines:
    for line in lines.read().splitlines():
        words = line.split()
        if len(words) == 1 + len(kinds) and words[0] in kinds:
            cells += [cell(words[0], kind) == letter
                      for kind, letter in zip(kinds, words[1:])]
        elif re.match(r"[=~x?-]  \w+ +\S+ +[0-9a-f]{2} ", line):
            examples.append(same_example(line))
print(f"{len(cells)} cells computed again, {sum(cells)} equal")
print(f"{len(examples)} examples computed again, {sum(examples)} equal")
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh matrix.cpp matrix.proto
./matrix values.txt > matrix.txt 2> log.txt
cat matrix.txt
# ->          read as
# -> written  int int uint uint sint sint bool enum fixed sfixed float fixed sfixed double string bytes message
# -> as        32  64   32   64   32   64              32     32          64     64
# -> int32      =   =    ~    ~    x    x    ~    =     -      -     -     -      -      -      -     -       -
# -> int64      ~   =    ~    ~    x    x    ~    ~     -      -     -     -      -      -      -     -       -
# -> uint32     ~   =    =    =    x    x    ~    ~     -      -     -     -      -      -      -     -       -
# -> uint64     ~   ~    ~    =    x    x    ~    ~     -      -     -     -      -      -      -     -       -
# -> sint32     x   x    x    x    =    =    ~    x     -      -     -     -      -      -      -     -       -
# -> sint64     x   x    x    x    ~    =    ~    x     -      -     -     -      -      -      -     -       -
# -> bool       =   =    =    =    x    x    =    =     -      -     -     -      -      -      -     -       -
# -> enum       =   =    ~    ~    x    x    ~    =     -      -     -     -      -      -      -     -       -
# -> fixed32    -   -    -    -    -    -    -    -     =      ~     x     -      -      -      -     -       -
# -> sfixed32   -   -    -    -    -    -    -    -     ~      =     x     -      -      -      -     -       -
# -> float      -   -    -    -    -    -    -    -     x      x     =     -      -      -      -     -       -
# -> fixed64    -   -    -    -    -    -    -    -     -      -     -     =      ~      x      -     -       -
# -> sfixed64   -   -    -    -    -    -    -    -     -      -     -     ~      =      x      -     -       -
# -> double     -   -    -    -    -    -    -    -     -      -     -     x      x      =      -     -       -
# -> string     -   -    -    -    -    -    -    -     -      -     -     -      -      -      =     =       ?
# -> bytes      -   -    -    -    -    -    -    -     -      -     -     -      -      -      ?     =       ?
# -> message    -   -    -    -    -    -    -    -     -      -     -     -      -      -      ?     =       =
# ->
# -> =  every value arrives the same (true is 1, an enum is its number,
# ->    a string is its bytes, a message is its encoded bytes)
# -> ~  0 and some other values arrive the same, the rest arrives changed
# -> x  every value arrives changed, except 0
# -> ?  some values are a parse error
# -> -  other wire type: the value ends up in the unknown fields
# ->
# ->    written   value                   bytes                             read as   value
# -> ~  int64     -1                      08 ff ff ff ff ff ff ff ff ff 01  int32     -1
# -> ~  int64     2147483648              08 80 80 80 80 08                 int32     -2147483648
# -> ~  int64     4294967296              08 80 80 80 80 10                 int32     0
# -> ~  int32     -1                      08 ff ff ff ff ff ff ff ff ff 01  uint32    4294967295
# -> ~  int32     -1                      08 ff ff ff ff ff ff ff ff ff 01  uint64    18446744073709551615
# -> ~  uint32    4294967295              08 ff ff ff ff 0f                 enum      -1
# -> ~  int32     300                     08 ac 02                          bool      true
# -> ~  sint32    -1                      08 01                             bool      true
# -> ~  sint64    2147483648              08 80 80 80 80 10                 sint32    0
# -> ~  fixed32   4294967295              0d ff ff ff ff                    sfixed32  -1
# -> x  int32     2                       08 02                             sint32    1
# -> x  sint32    -1                      08 01                             int32     1
# -> x  bool      true                    08 01                             sint32    -1
# -> x  fixed32   1                       0d 01 00 00 00                    float     1.40129846e-45
# -> x  float     1                       0d 00 00 80 3f                    fixed32   1065353216
# -> x  double    41.5                    09 00 00 00 00 00 c0 44 40        fixed64   4631037423076245504
# -> ?  bytes     "\377\000"              0a 02 ff 00                       string    parse error
# -> ?  message   "\n\003web\020\310\001"  0a 08 0a 03 77 65 62 10 c8 01     string    parse error
# -> ?  string    "web"                   0a 03 77 65 62                    message   parse error
# -> ?  string    "hi"                    0a 02 68 69                       message   "hi"
# -> -  int32     1                       08 01                             fixed32   unknown field
# -> -  int32     1                       08 01                             string    unknown field
pb/bin/protoc -o matrix.desc matrix.proto
python3 matrix.py values.txt matrix.desc matrix.txt
# -> 289 cells computed again, 289 equal
# -> 22 examples computed again, 22 equal
```

</details>

Ma trận không đối xứng. Ghi `int32` rồi đọc `int64` thì giữ nguyên mọi giá trị trong lab, còn chiều ngược lại cắt mất 32 bit cao. Khi đổi kiểu cần xem cả hai ô, vì bên đọc cũ cũng gặp byte mới. Trong các cặp kiểu khác nhau, chỉ `int32` và enum mở giữ nguyên ở cả hai chiều. Vài ví dụ lấy từ output:

<div align="center">

| Ghi | Đọc | Kết quả | Lý do |
|:---|:---|:---|:---|
| `int64` | `int32` | 4294967296 thành 0 | Chỉ giữ 32 bit thấp |
| `int32` | `uint64` | -1 thành 18446744073709551615 | Số âm được ghi thành 64 bit |
| `int32` | `sint32` | 2 thành 1 | Chỉ một bên dùng ZigZag |
| `double` | `fixed64` | 41.5 thành 4631037423076245504 | Cùng 8 byte, hiểu theo hai cách |
| `bytes` | `string` | `ff 00` gây lỗi parse | Không phải UTF-8 |
| message | `string` | Message có `count` = 200 gây lỗi parse | 200 được ghi là `c8 01`, không phải UTF-8 |

</div>

Dòng cuối dễ lọt qua thử nghiệm. Với `count` từ 1 tới 127, giá trị là một byte ASCII, nên message đọc được như một chuỗi.

Tài liệu xếp các thay đổi này vào loại an toàn có điều kiện: hai bên vẫn parse được, nhưng có thể mất dữ liệu ([editions.md dòng 1063-1069](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1063-L1069)). Muốn đổi `int32` thành `int64` thì cập nhật schema ở mọi bên trước, và chỉ ghi giá trị vừa 32 bit cho tới khi xong ([dòng 1071-1075](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1071-L1075)). Nếu không quản được việc cập nhật ở các bên khác thì thêm một field mới với số hiệu mới, vì thêm field là an toàn (mục 6.1).

Đổi giữa field đơn và `repeated` cũng có bẫy riêng. Lab dưới đây thử việc đó, rồi chuyển hai field có sẵn vào một oneof:

<details>
<summary>Code (repeat.proto)</summary>

```cpp
// One has a singular field for every repeated field of Many. Choice has the fields
// of Pair inside a oneof.
edition = "2024";

package repeat;

message Range {
  int32 min = 1;
  int32 max = 2;
}

message One {
  int32 size = 1;
  int32 port = 2;
  string host = 3;
  Range range = 4;
}

message Many {
  repeated int32 size = 1;
  repeated int32 port = 2 [features.repeated_field_encoding = EXPANDED];
  repeated string host = 3;
  repeated Range range = 4;
}

message Pair {
  string host = 1;
  int32 id = 2;
}

message Choice {
  oneof target {
    string host = 1;
    int32 id = 2;
  }
}
```

</details>

<details>
<summary>Code (repeat.cpp)</summary>

```cpp
// A singular field read as repeated and back, and two fields that moved into a oneof.
//   bash mk.sh repeat.cpp repeat.proto && ./repeat
#include <google/protobuf/text_format.h>

#include <cstdio>
#include <stdexcept>
#include <string>

#include "lab.hpp"
#include "repeat.pb.h"

using google::protobuf::TextFormat;

std::string one_line(const google::protobuf::Message& message) {
  TextFormat::Printer printer;
  printer.SetSingleLineMode(true);
  std::string text;
  if (!printer.PrintToString(message, &text)) throw std::runtime_error("print");
  if (!text.empty()) text.pop_back();  // the space after the last field
  return text;
}

// Writes the message as Writer, reads the bytes as Reader.
template <class Writer, class Reader>
void row(const std::string& text, const std::string& file) {
  Writer written;
  if (!TextFormat::ParseFromString(text, &written)) throw std::invalid_argument(text);
  std::string bytes = written.SerializeAsString();
  save(file, bytes);
  Reader got;
  std::string result = got.ParseFromString(bytes) ? one_line(got) : "parse error";
  std::printf("%-6s  %-36s  %-29s  %-6s  %s\n",
              std::string(Writer::descriptor()->name()).c_str(), text.c_str(),
              hex(bytes).c_str(), std::string(Reader::descriptor()->name()).c_str(),
              result.c_str());
}

int main() {
  using namespace repeat;
  std::printf("%-6s  %-36s  %-29s  %-6s  %s\n", "writer", "message", "bytes", "reader",
              "message");
  row<Many, One>("size: [3, 5]", "sizes.binpb");
  row<Many, One>("port: [80, 443]", "ports.binpb");
  row<Many, One>("host: [\"web\", \"db\"]", "names.binpb");
  row<Many, One>("range {min: 1 max: 9} range {min: 4}", "ranges.binpb");
  row<One, Many>("size: 3", "size.binpb");
  row<One, Many>("host: \"web\"", "name.binpb");
  row<One, Many>("range {min: 1 max: 9}", "range.binpb");
  row<Pair, Choice>("host: \"web\" id: 7", "pair.binpb");
  row<Choice, Pair>("id: 7", "choice.binpb");
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh repeat.cpp repeat.proto
./repeat
# -> writer  message                               bytes                          reader  message
# -> Many    size: [3, 5]                          0a 02 03 05                    One     1: "\003\005"
# -> Many    port: [80, 443]                       10 50 10 bb 03                 One     port: 443
# -> Many    host: ["web", "db"]                   1a 03 77 65 62 1a 02 64 62     One     host: "db"
# -> Many    range {min: 1 max: 9} range {min: 4}  22 04 08 01 10 09 22 02 08 04  One     range { min: 4 max: 9 }
# -> One     size: 3                               08 03                          Many    size: 3
# -> One     host: "web"                           1a 03 77 65 62                 Many    host: "web"
# -> One     range {min: 1 max: 9}                 22 04 08 01 10 09              Many    range { min: 1 max: 9 }
# -> Pair    host: "web" id: 7                     0a 03 77 65 62 10 07           Choice  id: 7
# -> Choice  id: 7                                 10 07                          Pair    id: 7
pb/bin/protoc -o repeat.desc repeat.proto
for f in sizes ports names ranges; do echo $(python3 pbdump.py --text $f.binpb repeat.desc repeat.One); done
# -> 1: "\003\005"
# -> port: 443
# -> host: "db"
# -> range { min: 4 max: 9 }
for f in size name range; do echo $(python3 pbdump.py --text $f.binpb repeat.desc repeat.Many); done
# -> size: 3
# -> host: "web"
# -> range { min: 1 max: 9 }
python3 pbdump.py --text pair.binpb repeat.desc repeat.Choice
# -> id: 7
python3 pbdump.py --text choice.binpb repeat.desc repeat.Pair
# -> id: 7
python3 pbdump.py ranges.binpb repeat.desc repeat.One
# -> off  tag   field  wire    len     payload  value
# ->   0  22        4  LEN     04 = 4           range: Range
# ->   2    08      1  VARINT          01         min: int32 1
# ->   4    10      2  VARINT          09         max: int32 9
# ->   6  22        4  LEN     02 = 2           range: Range
# ->   8    08      1  VARINT          04         min: int32 4
```

</details>

<div align="center">

| Bên ghi khai báo | Bên đọc khai báo | Bên đọc thấy |
|:---|:---|:---|
| Field đơn | `repeated` | Danh sách một phần tử |
| `repeated string` | Field đơn | Phần tử cuối, các phần tử trước mất hẳn |
| `repeated` message | Field đơn | Một message gộp từ mọi phần tử |
| `repeated int32` (packed) | Field đơn | Field chưa đặt, cả danh sách nằm trong unknown field |
| Hai field đơn | Hai member của một oneof | Chỉ field có record đến sau |

</div>

Ở dòng thứ ba, lab ghi hai khoảng: một khoảng từ 1 tới 9, và một khoảng chỉ có `min` = 4. Bên đọc thấy một khoảng từ 4 tới 9 mà không ai đã ghi. Tài liệu coi đổi giữa đơn và `repeated` là tương thích với chuỗi và message, và không an toàn với số ([editions.md dòng 1097-1107](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1097-L1107)).

Đưa một field có explicit presence vào một oneof **mới** là an toàn ([editions.md dòng 1057-1058](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1057-L1058)). Đưa thêm field vào một oneof **có sẵn** thì không ([dòng 1029](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/editions.md?plain=1#L1029)). Field `value` của OTLP ở mục 5.5 không có explicit presence, nên không thuộc trường hợp đầu.

### 6.4. Enum mở và đóng

Khi enum có thêm giá trị mới, bên đọc cũ sẽ nhận một số không có trong enum của nó. Enum mở (open) giữ số đó trong field. Enum đóng (closed) đưa nó vào unknown field, và coi field là chưa đặt ([enum.md dòng 44-49](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/enum.md?plain=1#L44-L49)). Enum của proto2 là đóng. Enum của proto3 và edition là mở, và edition cho đổi lại bằng feature `enum_type` ([dòng 81-85](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/enum.md?plain=1#L81-L85)). Lab dưới đây đưa số 7 cho cả hai loại:

<details>
<summary>Code (enums.proto)</summary>

```cpp
// The same enum twice: open, which is the default, and closed.
edition = "2024";

package enums;

message Open {
  enum Unit {
    UNIT_UNSPECIFIED = 0;
    UNIT_SECONDS = 1;
    UNIT_BYTES = 2;
    UNIT_CELSIUS = 3;
  }
  Unit unit = 1;
  repeated Unit units = 2;
}

message Closed {
  enum Unit {
    option features.enum_type = CLOSED;
    UNIT_UNSPECIFIED = 0;
    UNIT_SECONDS = 1;
    UNIT_BYTES = 2;
    UNIT_CELSIUS = 3;
  }
  Unit unit = 1;
  repeated Unit units = 2;
}
```

</details>

<details>
<summary>Code (enums.cpp)</summary>

```cpp
// The value 7, which the enum does not list, read by an open and by a closed enum.
//   bash mk.sh enums.cpp enums.proto && ./enums
#include <cstdio>
#include <stdexcept>
#include <string>

#include "enums.pb.h"
#include "lab.hpp"

// Reads the bytes, prints what the reader sees, returns what it writes.
template <class Message>
std::string row(const std::string& reader, const std::string& bytes) {
  Message message;
  if (!message.ParseFromString(bytes)) throw std::invalid_argument(hex(bytes));
  std::string units, unknown;
  for (int unit : message.units()) units += std::to_string(unit) + " ";
  auto& fields = message.unknown_fields();
  for (int i = 0; i < fields.field_count(); i++) {
    auto& field = fields.field(i);
    unknown += std::to_string(field.number()) + ":";
    unknown += std::to_string(field.varint()) + " ";
  }
  std::string out = message.SerializeAsString();
  std::printf("  %-17s  %-8s  %4d  %-8s  %-8s  %s\n", reader.c_str(),
              message.has_unit() ? "true" : "false", int(message.unit()), units.c_str(),
              unknown.c_str(), hex(out).c_str());
  return out;
}

void read_by_all(const std::string& file, const std::string& bytes) {
  save(file + ".binpb", bytes);
  std::printf("%s\n  %-17s  has_unit  unit  %-8s  %-8s  written again\n",
              hex(bytes).c_str(), "reader", "units", "unknown");
  row<enums::Open>("open", bytes);
  std::string out = row<enums::Closed>("closed", bytes);
  save(file + "_closed.binpb", out);
  row<enums::Open>("closed, then open", out);
}

int main() {
  read_by_all("unit", unhex("08 07"));
  read_by_all("units", unhex("12 04 00 07 01 07"));
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh enums.cpp enums.proto
./enums
# -> 08 07
# ->   reader             has_unit  unit  units     unknown   written again
# ->   open               true         7                      08 07
# ->   closed             false        0            1:7       08 07
# ->   closed, then open  true         7                      08 07
# -> 12 04 00 07 01 07
# ->   reader             has_unit  unit  units     unknown   written again
# ->   open               false        0  0 7 1 7             12 04 00 07 01 07
# ->   closed             false        0  0 1       2:7 2:7   12 02 00 01 10 07 10 07
# ->   closed, then open  false        0  0 1 7 7             12 04 00 01 07 07
pb/bin/protoc -o enums.desc enums.proto
python3 pbdump.py --text unit.binpb enums.desc enums.Open
# -> unit: 7
python3 pbdump.py --text unit.binpb enums.desc enums.Closed
# -> 1: 7
echo $(python3 pbdump.py --text units.binpb enums.desc enums.Open)
# -> units: UNIT_UNSPECIFIED units: 7 units: UNIT_SECONDS units: 7
echo $(python3 pbdump.py --text units.binpb enums.desc enums.Closed)
# -> units: UNIT_UNSPECIFIED units: UNIT_SECONDS 2: 7 2: 7
python3 pbdump.py units_closed.binpb enums.desc enums.Closed
# -> off  tag  field  wire    len     payload  value
# ->   0  12       2  LEN     02 = 2  00 01    units: repeated Unit packed [UNIT_UNSPECIFIED (0), UNIT_SECONDS (1)]
# ->   4  10       2  VARINT          07       units: repeated Unit unlisted (7)
# ->   6  10       2  VARINT          07       units: repeated Unit unlisted (7)
sed '/UNIT_UNSPECIFIED/d' enums.proto > no_zero.proto
pb/bin/protoc -o /dev/null no_zero.proto
# -> no_zero.proto:8:20: The first enum value must be zero for open enums.
```

</details>

<div align="center">

| Giá trị gửi tới | Enum mở | Enum đóng |
|:---|:---|:---|
| 7, trong một field đơn | `unit` = 7, field có mặt | `unit` = 0, field chưa đặt |
| `0 7 1 7`, trong một danh sách | `0 7 1 7` | `0 1`, hai số 7 thành unknown field |
| Ghi lại danh sách đó | `0 7 1 7` | `0 1 7 7` |

</div>

Bên đọc dùng enum đóng không mất số 7, nhưng thứ tự của danh sách đã đổi. Tài liệu nêu cùng hệ quả này ([enum.md dòng 53-74](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/enum.md?plain=1#L53-L74)).

Với enum mở, chương trình phải tự xử lý giá trị lạ. `switch` cần nhánh `default`, và `Unit_Name(7)` trả chuỗi rỗng, như trong output ở mục 6.2. Enum mở cũng phải có giá trị đầu tiên bằng 0, như dòng lỗi cuối output. Enum đóng không bị `protoc` kiểm điều đó ([descriptor.cc dòng 8219-8224](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/descriptor.cc#L8219-L8224)). Khi xóa một giá trị enum thì giữ lại số của nó bằng `reserved`, như với field ([dos-donts.md dòng 36-44](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/best-practices/dos-donts.md?plain=1#L36-L44)).

Enum đóng còn hai trường hợp nữa. Với map có value là enum đóng, cả entry bị chuyển sang unknown field ([enum.md dòng 76-77](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/enum.md?plain=1#L76-L77)). Và khi một file proto2 dùng enum của một file proto3, thư viện C++ coi enum đó là đóng, trái với đặc tả ([dòng 111-112](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/enum.md?plain=1#L111-L112)). Lab dưới đây gửi số 7 vào cả hai chỗ, cho một schema proto2:

<details>
<summary>Code (unit.proto)</summary>

```cpp
// An enum in proto3, so it is open.
syntax = "proto3";

package unit;

enum Unit {
  UNIT_UNSPECIFIED = 0;
  UNIT_SECONDS = 1;
}
```

</details>

<details>
<summary>Code (old_report.proto)</summary>

```cpp
// An older schema in proto2. Its own enum is closed, the other one is from proto3.
syntax = "proto2";

package old_report;

import "unit.proto";

enum State {
  STATE_DOWN = 0;
  STATE_UP = 1;
}

message Report {
  map<string, State> states = 1;
  optional unit.Unit unit = 2;
}
```

</details>

<details>
<summary>Code (old_report.cpp)</summary>

```cpp
// The value 7, which no enum lists: in a map, and in an enum from a proto3 file.
//   bash mk.sh old_report.cpp old_report.proto unit.proto && ./old_report
#include <google/protobuf/text_format.h>

#include <iostream>
#include <string>

#include "lab.hpp"
#include "old_report.pb.h"

void read(const std::string& file, const std::string& bytes) {
  save(file, unhex(bytes));
  old_report::Report report;
  bool ok = report.ParseFromString(unhex(bytes));
  std::string text;
  google::protobuf::TextFormat::Printer printer;
  printer.SetSingleLineMode(true);
  ok = ok && printer.PrintToString(report, &text);
  std::cout << (ok ? "true  " : "false ") << text << "\n";
}

int main() {
  read("old_states.binpb", "0a 07 0a 03 77 65 62 10 01 0a 06 0a 02 64 62 10 07");
  read("old_unit.binpb", "10 07");
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh old_report.cpp old_report.proto unit.proto
./old_report
# -> true  states { key: "web" value: STATE_UP } 1 { 1: "db" 2: 7 }
# -> true  2: 7
pb/bin/protoc -o old_report.desc --include_imports old_report.proto
echo $(python3 pbdump.py --text old_states.binpb old_report.desc old_report.Report)
# -> states { key: "web" value: STATE_UP } 1 { 1: "db" 2: 7 }
python3 pbdump.py --text old_unit.binpb old_report.desc old_report.Report
# -> unit: 7
pb/bin/protoc --decode=old_report.Report old_report.proto < old_unit.binpb
# -> unit: 7
```

</details>

Trong map, entry `web` có value hợp lệ nên còn. Entry `db` mang số 7 thì thành unknown field 1, cả key lẫn value. Chương trình duyệt map vì vậy không biết là có `db`. Ở dòng thứ hai, số 7 của `unit` thành unknown field 2, dù enum `Unit` là của proto3.

Chương trình Python và `protoc --decode` lại in `unit: 7`. Chương trình Python làm theo đặc tả. `protoc` cũng dùng thư viện C++, nhưng cách xử lý trên nằm trong một feature riêng của C++ ([enum.md dòng 113-114](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/enum.md?plain=1#L113-L114)), và `protoc` chỉ nạp feature riêng của một ngôn ngữ khi nó sinh code cho ngôn ngữ đó ([command_line_interface.cc dòng 1907-1954](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/compiler/command_line_interface.cc#L1907-L1954)). Vì vậy kết quả của `protoc --decode` có thể khác với những gì class C++ đọc được.

## 7. Serialization

### 7.1. Thứ tự ghi và tính không chuẩn tắc

Cùng một message có thể cho ra nhiều chuỗi byte khác nhau. Nói cách khác, dạng byte của Protobuf không chuẩn tắc (canonical): không có một chuỗi byte duy nhất cho mỗi nội dung ([serialization-not-canonical.md dòng 20-22](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/serialization-not-canonical.md?plain=1#L20-L22)). Tài liệu không hứa thứ tự nào cho các field ([encoding.md dòng 472-476](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/encoding.md?plain=1#L472-L476)). Class C++ của bản 37.1 ghi các field đã biết theo số hiệu tăng dần ([message.cc dòng 4607-4611](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/compiler/cpp/message.cc#L4607-L4611)). Hai lab dưới đây cho thấy hai nguồn khác biệt còn lại: map và unknown field.

Lab đầu tiên ghi một `Sample` có 8 nhãn 200 lần theo bốn cách, rồi đếm số chuỗi byte khác nhau:

<details>
<summary>Code (order.cpp)</summary>

```cpp
// One message with 8 labels: are its bytes the same in every process?
//   bash mk.sh order.cpp metrics.proto
//   ./order default      the bytes as one line of hex text
//   ./order sorted       the same with deterministic serialization
//   ./order copies       a line for each of 200 copies of the message in one process
//   ./order compare      reads such lines from stdin and compares the messages
#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/io/zero_copy_stream_impl_lite.h>
#include <google/protobuf/util/message_differencer.h>

#include <iostream>
#include <set>
#include <string>
#include <vector>

#include "lab.hpp"
#include "metrics.pb.h"

using google::protobuf::util::MessageDifferencer;

metrics::Sample disk_used() {
  metrics::Sample sample;
  sample.set_name("disk_used");
  sample.set_unit(metrics::UNIT_BYTES);
  auto& labels = *sample.mutable_labels();
  labels["host"] = "web";
  labels["os"] = "linux";
  labels["region"] = "eu";
  labels["team"] = "shop";
  labels["job"] = "backup";
  labels["disk"] = "sda";
  labels["rack"] = "r12";
  labels["model"] = "x200";
  return sample;
}

std::string to_bytes(const metrics::Sample& sample, bool deterministic) {
  std::string bytes;
  {
    google::protobuf::io::StringOutputStream stream(&bytes);
    google::protobuf::io::CodedOutputStream out(&stream);
    out.SetSerializationDeterministic(deterministic);
    if (!sample.SerializeToCodedStream(&out)) return "";
  }  // the destructor of out cuts the string to the bytes that were written
  return bytes;
}

void compare(const metrics::Sample& expected) {
  std::set<size_t> sizes;
  int lines = 0;
  int equal = 0;
  for (std::string line; std::getline(std::cin, line); lines++) {
    std::string bytes = unhex(line);
    sizes.insert(bytes.size());
    metrics::Sample sample;
    if (!sample.ParseFromString(bytes)) continue;
    equal += MessageDifferencer::Equals(sample, expected);
  }
  std::cout << "messages equal: " << (equal == lines ? "all" : "not all") << ", sizes:";
  for (size_t size : sizes) std::cout << " " << size;
  std::cout << "\n";
}

int main(int argc, char** argv) {
  std::string mode = argc == 2 ? argv[1] : "default";
  metrics::Sample sample = disk_used();
  if (mode == "compare") {
    compare(sample);
    return 0;
  }
  std::vector<metrics::Sample> samples(mode == "copies" ? 200 : 1, sample);
  for (const auto& item : samples) {
    std::cout << hex(to_bytes(item, mode == "sorted")) << "\n";
  }
}
```

</details>

<details>
<summary>Code (order.sh)</summary>

```bash
# Counts the different byte strings that ./order makes from one message.
#   bash order.sh
set -e
pb/bin/protoc -o metrics.desc --include_imports metrics.proto

# runs COMMAND ...    the output of 200 processes
runs() {
  for i in $(seq 200); do "$@"; done
}

# count FILE TITLE
count() {
  printf '%-38s %8d  %s\n' "$2" "$(wc -l < "$1")" "$(sort -u "$1" | wc -l)"
}

runs ./order default > default.txt
runs ./order sorted > sorted.txt
runs setarch -R ./order default > fixed.txt
setarch -R ./order copies > copies.txt
printf '%-38s %8s  %s\n' "" messages "different byte strings"
count default.txt "200 processes"
count sorted.txt "200 processes, deterministic"
count fixed.txt "200 processes, addresses not random"
count copies.txt "1 process, addresses not random"
cat default.txt sorted.txt fixed.txt copies.txt | ./order compare

echo "labels in the bytes of three processes, then of a deterministic one:"
(head -n 3 default.txt; head -n 1 sorted.txt) | while read -r line; do
  xxd -r -p <<< "$line" > one.binpb
  python3 pbdump.py one.binpb metrics.desc metrics.Sample > one.txt
  echo " " $(grep -o 'key: .*' one.txt | cut -d '"' -f 2)
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh order.cpp metrics.proto
bash order.sh
# ->                                        messages  different byte strings
# -> 200 processes                               200  200
# -> 200 processes, deterministic                200  1
# -> 200 processes, addresses not random         200  1
# -> 1 process, addresses not random             200  199
# -> messages equal: all, sizes: 123
# -> labels in the bytes of three processes, then of a deterministic one:
# ->   model disk rack team os host job region
# ->   disk host team model os region rack job
# ->   region rack team os model host disk job
# ->   disk host job model os rack region team
```

</details>

<div align="center">

| 200 message bằng nhau, ghi bởi | Số chuỗi byte khác nhau |
|:---|---:|
| 200 process | 200 |
| 200 process, chế độ deterministic | 1 |
| 200 process, địa chỉ bộ nhớ không ngẫu nhiên | 1 |
| 1 process, 200 bản chép, địa chỉ không ngẫu nhiên | 199 |

</div>

Hai dòng cuối chạy bằng `setarch -R`, tức tắt việc ngẫu nhiên hóa địa chỉ bộ nhớ (ASLR). Mọi chuỗi đều dài 123 byte và parse ra cùng một nội dung. Chỉ thứ tự các entry của `labels` thay đổi. Class ghi map theo thứ tự duyệt bảng băm, và hàm băm trộn thêm địa chỉ của chính bảng đó ([map.h dòng 693-699](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/map.h#L693-L699), [dòng 1060-1061](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/map.h#L1060-L1061)). Địa chỉ khác nhau giữa các process, và giữa các bản chép trong một process. Con số 200 ở dòng đầu có thể thấp hơn một chút ở lần chạy khác, vì hai process vẫn có thể gặp cùng một thứ tự.

Chế độ deterministic sắp các entry theo key trước khi ghi ([map_field.cc dòng 289-290](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/compiler/cpp/field_generators/map_field.cc#L289-L290)). Lời hứa của nó hẹp hơn tên gọi: cùng byte cho cùng một file thực thi (executable) ([coded_stream.h dòng 1293-1310](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/io/coded_stream.h#L1293-L1310)). Đổi schema, đổi phiên bản thư viện hay build bằng cờ khác đều có thể cho byte khác ([serialization-not-canonical.md dòng 60-73](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/serialization-not-canonical.md?plain=1#L60-L73)).

Chế độ đó cũng không sắp lại unknown field, vì class ghi chúng sau các field đã biết ([serialization-not-canonical.md dòng 89-93](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/serialization-not-canonical.md?plain=1#L89-L93)). Lab dưới đây cho chương trình có schema cũ ở mục 4.2 chuyển tiếp 41 byte mà không sửa gì, ở cả chế độ thường lẫn chế độ deterministic:

<details>
<summary>Code</summary>

```cpp
// A program with an old schema reads a message and sends it on without a change.
//   bash mk.sh relay.cpp metrics.proto metrics_old.proto && ./relay
// Needs cpu_temp.binpb, the 41 bytes that first.cpp writes.
#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/io/zero_copy_stream_impl_lite.h>
#include <google/protobuf/util/message_differencer.h>

#include <iostream>
#include <string>

#include "lab.hpp"
#include "metrics.pb.h"
#include "metrics_old.pb.h"

std::string deterministic(const metrics_old::Sample& sample) {
  std::string bytes;
  {
    google::protobuf::io::StringOutputStream stream(&bytes);
    google::protobuf::io::CodedOutputStream out(&stream);
    out.SetSerializationDeterministic(true);
    if (!sample.SerializeToCodedStream(&out)) return "";
  }
  return bytes;
}

int main() {
  std::string received = load("cpu_temp.binpb");
  metrics_old::Sample old;
  if (!old.ParseFromString(received)) return 1;
  std::string sent = old.SerializeAsString();
  save("relayed.binpb", sent);

  metrics::Sample before;
  metrics::Sample after;
  if (!before.ParseFromString(received) || !after.ParseFromString(sent)) return 1;
  std::cout << std::boolalpha << "messages equal: "
            << google::protobuf::util::MessageDifferencer::Equals(before, after)
            << "\nbytes equal:    " << (received == sent)
            << "\ndeterministic mode writes the same bytes as the normal one: "
            << (deterministic(old) == sent) << "\n";
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh relay.cpp metrics.proto metrics_old.proto
./relay
# -> messages equal: true
# -> bytes equal:    false
# -> deterministic mode writes the same bytes as the normal one: true
for name in cpu_temp relayed; do xxd -p -c 41 $name.binpb; done
# -> 0a086370755f74656d701080a0fdd3aa341a0b0a04686f737412037765622003290000000000c04440
# -> 0a086370755f74656d701080a0fdd3aa34290000000000c044401a0b0a04686f737412037765622003
sha256sum cpu_temp.binpb relayed.binpb
# -> 17070a8aed36692a763920eda3ced5494242978155ac60580cac8f8db1bf2983  cpu_temp.binpb
# -> c24bbe0bc485906dbfd4178837f0dc1f7569e5d232efd7b09d9c0ca5a0928e89  relayed.binpb
```

</details>

Nội dung không đổi, độ dài không đổi, nhưng `labels` và `unit` đã chuyển ra sau `gauge`. Chế độ deterministic cũng ghi đúng thứ tự mới này. Hai giá trị SHA-256 vì vậy khác nhau. Tài liệu khuyên không dùng hash của các byte đã serialize làm dấu vân tay (fingerprint) cho một message ([serialization-not-canonical.md dòng 34-44](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/serialization-not-canonical.md?plain=1#L34-L44), [dòng 69-70](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/serialization-not-canonical.md?plain=1#L69-L70)).

> Muốn băm hay ký một message thì làm trên đúng các byte được gửi đi, và kiểm trên đúng các byte nhận được, trước khi parse. Bên nhận không được parse, serialize lại rồi mới kiểm. Muốn so hai message trong C++ thì dùng `MessageDifferencer::Equals`, như hai lab trên.

Tài liệu không nhắc tới chữ ký số. Phần đó là suy ra từ cùng một lý do: chữ ký cũng được tính trên từng byte.

### 7.2. Hai lượt ghi trong C++

Độ dài của message lồng đứng trước nội dung của nó (mục 3.5). Class C++ giải quyết bằng hai lượt. Lượt đầu, `ByteSizeLong()` tính kích thước của message và của mọi message bên trong, rồi lưu từng kết quả vào đối tượng ([message_lite.h dòng 683-684](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.h#L683-L684), [dòng 724-727](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.h#L724-L727)). Lượt hai ghi byte, và lấy các độ dài đã lưu. Hình dưới đây cho thấy hai lượt đó trên `Sample` mang histogram ở mục 3.5:

<p align="center">
  <img src="images/two_pass.svg" alt="Lượt 1 tính kích thước từ counts tới Sample, lượt 2 ghi byte với độ dài đã lưu">
</p>

Độ dài chỉ đúng khi message không đổi giữa hai lượt. Lab dưới đây cố ý thêm một phần tử vào `counts` ở giữa, rồi serialize bằng hai hàm khác nhau. Đầu output là ba đoạn của code sinh ra, nơi tính, lưu và dùng kích thước:

<details>
<summary>Code</summary>

```cpp
// A message that changes between the two passes of a serialization: ByteSizeLong()
// computes and stores the sizes, then the second pass writes them with the fields.
//   bash mk.sh two_pass.cpp metrics.proto
//   ./two_pass zero_copy      SerializeToZeroCopyStream
//   ./two_pass coded          SerializeToCodedStream
// Needs latency.binpb, the 70 bytes that nested.cpp writes.
#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/io/zero_copy_stream_impl_lite.h>

#include <iostream>
#include <string>

#include "lab.hpp"
#include "metrics.pb.h"

// Gives buffers of 32 bytes. The histogram starts at offset 36, so the second
// buffer is requested after ByteSizeLong() and before the histogram is written.
class changing_stream : public google::protobuf::io::ZeroCopyOutputStream {
 public:
  changing_stream(metrics::Sample* sample, char* data, int size)
      : sample_(sample), out_(data, size, 32) {}

  bool Next(void** data, int* size) override {
    calls_++;
    if (calls_ == 2) sample_->mutable_histogram()->add_counts(2);
    return out_.Next(data, size);
  }
  void BackUp(int count) override { out_.BackUp(count); }
  int64_t ByteCount() const override { return out_.ByteCount(); }

 private:
  metrics::Sample* sample_;
  google::protobuf::io::ArrayOutputStream out_;
  int calls_ = 0;
};

void show(const std::string& title, const metrics::Sample& sample) {
  std::cout << title << "sample " << sample.ByteSizeLong() << " bytes, histogram "
            << sample.histogram().ByteSizeLong() << " bytes, "
            << sample.histogram().counts_size() << " counts\n";
}

int main(int argc, char** argv) {
  std::cout << std::boolalpha << std::unitbuf;  // unitbuf: abort() loses no output
  metrics::Sample sample;
  if (argc != 2 || !sample.ParseFromString(load("latency.binpb"))) return 1;
  show("before  ", sample);

  char buffer[128];
  changing_stream stream(&sample, buffer, sizeof buffer);
  bool ok;
  if (std::string(argv[1]) == "coded") {
    google::protobuf::io::CodedOutputStream out(&stream);
    ok = sample.SerializeToCodedStream(&out);
  } else {
    ok = sample.SerializeToZeroCopyStream(&stream);
  }
  show("after   ", sample);

  std::string bytes(buffer, stream.ByteCount());
  save("broken.binpb", bytes);
  std::cout << "serialize returned " << ok << ", " << bytes.size() << " bytes\n";
  metrics::Sample copy;
  std::cout << "ParseFromString    " << copy.ParseFromString(bytes) << "\n";
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh two_pass.cpp metrics.proto
sed -n '/^::size_t Histogram::ByteSizeLong(const/,/^}/p' metrics.pb.cc | tail -n 3
# ->   return this_.MaybeComputeUnknownFieldsSize(total_size,
# ->                                              &this_._impl_._cached_size_);
# -> }
sed -n '/^::size_t Sample::ByteSizeLong(const/,/^}/p' metrics.pb.cc | grep -A 4 'case kHistogram'
# ->     case kHistogram: {
# ->       total_size +=
# ->           1 + ::google::protobuf::internal::WireFormatLite::MessageSize(*this_._impl_.value_.histogram_);
# ->       break;
# ->     }
grep -B 1 -A 1 'GetCachedSize()' metrics.pb.cc
# ->         target = ::google::protobuf::internal::WireFormatLite::InternalWriteMessage(
# ->             7, *sub, sub->GetCachedSize(), target, stream);
# ->       }
./two_pass zero_copy
# -> before  sample 70 bytes, histogram 32 bytes, 4 counts
# -> after   sample 71 bytes, histogram 33 bytes, 5 counts
# -> serialize returned true, 71 bytes
# -> ParseFromString    false
xxd -s 36 -g 1 broken.binpb
# -> 00000024: 3a 20 0a 18 7b 14 ae 47 e1 7a 84 3f 9a 99 99 99  : ..{..G.z.?....
# -> 00000034: 99 99 b9 3f 00 00 00 00 00 00 f0 3f 12 04 78 23  ...?.......?..x#
# -> 00000044: 04 01 02                                         ...
pb/bin/protoc -o metrics.desc --include_imports metrics.proto
python3 pbdump.py broken.binpb metrics.desc metrics.Sample | tail -n 5
# ->  34  20        4  VARINT           01                          unit: Unit UNIT_SECONDS (1)
# ->  36  3a        7  LEN     20 = 32                              histogram: Histogram
# ->  38    0a      1  LEN     18 = 24  7b 14 ae 47 e1 7a 84 3f ..    bounds: repeated double packed [0.01, 0.1, 1]
# ->  64    12      2  LEN     04 = 4   78 23 04 01                   counts: repeated uint64 packed [120, 35, 4, 1]
# -> error at offset 70: field number 0
./two_pass coded 2>&1 | sed -E 's/^F0000 [0-9:.]+ +[0-9]+ //' | fold -s -w 100; echo "exit status ${PIPESTATUS[0]}"
# -> before  sample 70 bytes, histogram 32 bytes, 4 counts
# -> WARNING: All log messages before absl::InitializeLog() is called are written to STDERR
# -> message_lite.cc:155] Check failed: byte_size_before_serialization == byte_size_after_serialization
# -> (70 vs. 71) metrics.Sample was modified concurrently during serialization.
# -> *** Check failure stack trace: ***
# -> exit status 134
```

</details>

Với `SerializeToZeroCopyStream`, hàm trả về `true` và 71 byte sai. Histogram ghi độ dài 32 trong khi 33 byte theo sau nó. Bên đọc dừng histogram ở offset 70, rồi coi byte thừa `02` là một tag có số hiệu 0, và parse thất bại.

Với `SerializeToCodedStream`, thư viện so số byte đã ghi với kích thước của lượt đầu. Chúng lệch nhau thì thư viện ghi log `was modified concurrently during serialization`, rồi dừng cả process với exit status 134, tức tín hiệu `SIGABRT`. Chỉ một nhóm hàm làm phép so này trong bản release:

<div align="center">

| Hàm serialize | Khi hai lượt lệch nhau | Mã nguồn |
|:---|:---|:---|
| `SerializeToCodedStream` | Dừng process | [message_lite.cc dòng 529-551](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.cc#L529-L551) |
| `SerializeToZeroCopyStream`, `SerializeToOstream`, `SerializeToFileDescriptor` | Không kiểm | [message_lite.cc dòng 560-595](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.cc#L560-L595) |
| `SerializeToString`, `SerializeAsString`, `SerializeToArray` | Chỉ bản debug kiểm | [message_lite.cc dòng 490-515](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.cc#L490-L515) |

</div>

Trong chương trình thật, thay đổi ở giữa thường đến từ một thread khác đang sửa message. Comment trong mã nguồn cũng coi khả năng đó lớn hơn khả năng thư viện có lỗi ([message_lite.cc dòng 145-149](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/message_lite.cc#L145-L149)). Gặp log đó thì tìm lỗi trong chương trình gọi thư viện: có code sửa message trong lúc nó đang được ghi.

### 7.3. Ghi độ dài sau nội dung

Cách thứ hai không cần lượt tính trước: chừa 4 byte cho độ dài, ghi nội dung, rồi quay lại điền. Độ dài khi đó phải chiếm đủ 4 byte dù giá trị nhỏ. Varint làm được việc này, vì bên đọc nhận dạng dài hơn cần thiết (mục 3.2): 32 được ghi là `a0 80 80 00` thay vì `20`. Lab dưới đây viết một bộ ghi như vậy, và tạo lại `Sample` 70 byte ở trên:

<details>
<summary>Code</summary>

```cpp
// Writes messages without knowing their sizes: 4 bytes reserved, filled in at the end.
//   bash mk.sh backfill.cpp metrics.proto && ./backfill
#include <iostream>
#include "lab.hpp"
#include "metrics.pb.h"

// The length as a varint of always 4 bytes: 32 -> a0 80 80 00
std::string padded(uint32_t length) {
  std::string out;
  for (int shift : {0, 7, 14}) out += static_cast<char>(length >> shift | 0x80);
  return out + static_cast<char>(length >> 21 & 0x7f);
}

struct Writer {
  std::string out;
  void varint(uint64_t value) {
    for (; value >= 0x80; value >>= 7) out += static_cast<char>(value | 0x80);
    out += static_cast<char>(value);
  }
  void number(int field, uint64_t value) { varint(field << 3); varint(value); }
  void text(int field, const std::string& value) {
    varint(field << 3 | 2);
    varint(value.size());
    out += value;
  }
  size_t begin_message(int field) {
    varint(field << 3 | 2);
    out.append(4, '\0');
    return out.size();
  }
  void end_message(size_t at) { out.replace(at - 4, 4, padded(out.size() - at)); }
};

int main() {
  Writer w;
  w.text(1, "http_latency");
  w.number(2, 1798156800000);          // time_ms
  size_t entry = w.begin_message(3);   // labels, host -> web
  w.text(1, "host");
  w.text(2, "web");
  w.end_message(entry);
  w.number(4, metrics::UNIT_SECONDS);
  size_t histogram = w.begin_message(7);
  size_t bounds = w.begin_message(1);  // packed
  for (double x : {0.01, 0.1, 1.0}) w.out.append(reinterpret_cast<char*>(&x), 8);
  w.end_message(bounds);
  size_t counts = w.begin_message(2);  // packed
  for (int count : {120, 35, 4, 1}) w.varint(count);
  w.end_message(counts);
  w.end_message(histogram);
  save("padded.binpb", w.out);
  metrics::Sample sample;
  if (!sample.ParseFromString(w.out)) return 1;
  std::string again = sample.SerializeAsString();
  std::cout << std::boolalpha << "padded.binpb: " << w.out.size() << " bytes\n"
            << "parsed and serialized again: " << again.size() << " bytes, equal to "
            << "latency.binpb: " << (again == load("latency.binpb")) << "\n";
  for (uint32_t length : {32u, (1u << 28) - 1, 1u << 28})
    std::cout << "length " << length << " -> " << hex(padded(length)) << "\n";
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh backfill.cpp metrics.proto
./backfill
# -> padded.binpb: 82 bytes
# -> parsed and serialized again: 70 bytes, equal to latency.binpb: true
# -> length 32 -> a0 80 80 00
# -> length 268435455 -> ff ff ff 7f
# -> length 268435456 -> 80 80 80 00
pb/bin/protoc -o metrics.desc --include_imports metrics.proto
python3 pbdump.py padded.binpb metrics.desc metrics.Sample
# -> off  tag   field  wire    len               payload                     value
# ->   0  0a        1  LEN     0c = 12           68 74 74 70 5f 6c 61 74 ..  name: string "http_latency"
# ->  14  10        2  VARINT                    80 a0 fd d3 aa 34           time_ms: int64 1798156800000
# ->  21  1a        3  LEN     8b 80 80 00 = 11                              labels: map entry
# ->  26    0a      1  LEN     04 = 4            68 6f 73 74                   key: string "host"
# ->  32    12      2  LEN     03 = 3            77 65 62                      value: string "web"
# ->  37  20        4  VARINT                    01                          unit: Unit UNIT_SECONDS (1)
# ->  39  3a        7  LEN     a6 80 80 00 = 38                              histogram: Histogram
# ->  44    0a      1  LEN     98 80 80 00 = 24  7b 14 ae 47 e1 7a 84 3f ..    bounds: repeated double packed [0.01, 0.1, 1]
# ->  73    12      2  LEN     84 80 80 00 = 4   78 23 04 01                   counts: repeated uint64 packed [120, 35, 4, 1]
```

</details>

Message dài 82 byte thay vì 70. Có bốn độ dài được chừa chỗ, mỗi độ dài thừa 3 byte. Class C++ đọc được message đó, và khi serialize lại thì cho đúng 70 byte ban đầu. Bốn byte varint chứa 28 bit, nên nội dung dài tối đa $2^{28} - 1$ = 268435455 byte. Thêm một byte nữa thì độ dài ghi ra là 0, và bộ ghi trong lab không báo gì.

Perfetto, hệ thống ghi trace của Google, dùng cách này trong thư viện ProtoZero. Trace là bản ghi các sự kiện theo thời gian, và một file trace là một danh sách `TracePacket` ([trace.proto dòng 23-30](https://github.com/google/perfetto/blob/v60.0/protos/perfetto/trace/trace.proto#L23-L30)). Chương trình được ghi trace viết thẳng từng field vào một vùng shared memory, không dựng đối tượng trước. Vì vậy lúc mở một message lồng thì chưa biết nó dài bao nhiêu ([protozero.md dòng 203-209](https://github.com/google/perfetto/blob/v60.0/docs/design-docs/protozero.md?plain=1#L203-L209), [dòng 321-329](https://github.com/google/perfetto/blob/v60.0/docs/design-docs/protozero.md?plain=1#L321-L329)).

Vùng shared memory được chia thành các đoạn gọi là chunk. Chunk đầy thì được giao cho tiến trình thu trace, và chương trình không sửa nó được nữa ([protozero.md dòng 335-339](https://github.com/google/perfetto/blob/v60.0/docs/design-docs/protozero.md?plain=1#L335-L339)).

Lab dưới đây ghi một giây trace bằng Perfetto 60.0, với bốn kích thước chunk, mỗi kích thước năm lần. Cứ 10 ms Perfetto đọc số liệu CPU của máy một lần. Mỗi lần đọc là một message `sys_stats`, trong đó mỗi CPU có một message `cpu_stat`. Chương trình Python đếm số byte mà các độ dài dùng thừa:

<details>
<summary>Code (record.sh)</summary>

```bash
# Records the CPU times of /proc/stat every 10 ms for one second. Needs no root.
# The recorded program writes its packets into chunks of PAGE_KB KiB.
#   bash record.sh FILE PAGE_KB     messages of tracebox go to tracebox.log
./perfetto-60.0/tracebox -c - --txt -o "$1" 2> tracebox.log <<END
duration_ms: 1000
buffers { size_kb: 1024 }
builtin_data_sources { disable_system_info: true }  # no kernel version in the trace
producers { producer_name: "perfetto.traced_probes" page_size_kb: $2 }
data_sources {
  config {
    name: "linux.sys_stats"
    sys_stats_config { stat_period_ms: 10 stat_counters: STAT_CPU_TIMES }
  }
}
END
```

</details>

<details>
<summary>Code (trace_lengths.py)</summary>

```python
"""How many bytes the lengths in a Perfetto trace take, and how many they need.

  python3 trace_lengths.py FILE        every level of one trace
  python3 trace_lengths.py FILE...     one line for each trace
The traces are recorded with record.sh.
"""
import sys

from pbdump import LEN, read_records, read_varint

SYS_STATS, TRACE_STATS = 7, 35  # field numbers in trace_packet.proto
CPU_STAT = 3                    # field number in sys_stats.proto

def inside(records):
    """The LEN records one level below, in the payloads of these records."""
    return [rec for outer in records
            for rec in read_records(outer.buf, outer.start, outer.end)
            if rec.wire == LEN]

def length_bytes(rec):
    """The bytes that the length of a record takes, and those that it needs."""
    tag_end = read_varint(rec.buf, rec.pos, rec.start)[1]
    needed = max(1, ((rec.end - rec.start).bit_length() + 6) // 7)
    return rec.start - tag_end, needed

def measure(file):
    """The size of the file, and rows of level, name and length_bytes."""
    with open(file, "rb") as stream:
        buf = stream.read()
    packets = read_records(buf, 0, len(buf))
    fields = inside(packets)
    sys_stats = [rec for rec in fields if rec.number == SYS_STATS]
    trace_stats = [rec for rec in fields if rec.number == TRACE_STATS]
    others = [rec for rec in fields if rec.number not in (SYS_STATS, TRACE_STATS)]
    cpu_stat = [rec for rec in inside(sys_stats) if rec.number == CPU_STAT]
    rows = ((1, "packet", packets), (2, "sys_stats", sys_stats),
            (2, "trace_stats", trace_stats), (2, "other", others),
            (3, "cpu_stat", cpu_stat))
    return len(buf), [(level, name, [length_bytes(rec) for rec in records])
                      for level, name, records in rows]

def useless(pairs):
    return sum(used - needed for used, needed in pairs)

def count(pairs, size):
    return sum(used == size for used, _ in pairs)

files = sys.argv[1:]
if len(files) == 1:
    size, rows = measure(files[0])
    print("level  LEN records   count  1 byte  2 bytes  4 bytes  useless bytes")
    for level, name, pairs in rows:
        print(f"{level:5}  {name:11}{len(pairs):8}{count(pairs, 1):8}"
              f"{count(pairs, 2):9}{count(pairs, 4):9}{useless(pairs):15}")
    total = sum(useless(pairs) for _, _, pairs in rows)
    print(f"useless: {total} of {size} bytes, {total / size:.2%}")
else:
    print("trace             packets  cpu_stat  with 4 bytes  useless     bytes")
    for file in files:
        size, rows = measure(file)
        packets, cpu_stat = rows[0][2], rows[-1][2]
        total = sum(useless(pairs) for _, _, pairs in rows)
        print(f"{file:16}{len(packets):9}{len(cpu_stat):10}{count(cpu_stat, 4):14}"
              f"{total:9}{size:10}")
```

</details>

<details>
<summary>Output</summary>

```bash
curl -sLO https://github.com/google/perfetto/releases/download/v60.0/linux-amd64.zip
sha256sum linux-amd64.zip
# -> 62c848fba22e66fb870e2832f697ba0a6a7ce91305b2b16454dadf20051d8e10  linux-amd64.zip
unzip -qjo linux-amd64.zip linux-amd64/tracebox -d perfetto-60.0
chmod +x perfetto-60.0/tracebox
for k in 32 16 8 4; do for i in 1 2 3 4 5; do bash record.sh ${k}k_$i.pftrace $k; done; done
python3 trace_lengths.py 32k_1.pftrace
# -> level  LEN records   count  1 byte  2 bytes  4 bytes  useless bytes
# ->     1  packet          115      13      102        0              0
# ->     2  sys_stats       101       0        0      101            202
# ->     2  trace_stats       1       0        0        1              2
# ->     2  other            13      13        0        0              0
# ->     3  cpu_stat       2222    2219        0        3              9
# -> useless: 213 of 114832 bytes, 0.19%
python3 pbdump.py 32k_1.pftrace | cut -c 1-58 > dump.txt
head -1 dump.txt
# ->    off  tag            field  wire    len
grep -m 1 -B 3 -A 1 ' 7  LEN .* 80 00 = ' dump.txt
# ->    622  0a                 1  LEN     e9 08 = 1129
# ->    625    b8 05           87  VARINT
# ->    628    40               8  VARINT
# ->    636    3a               7  LEN     cf 88 80 00 = 1103
# ->    641      1a             3  LEN     30 = 48
grep -m 1 -B 1 -A 1 ' 3  LEN .* 80 80 00 = ' dump.txt
# ->  33580        48           9  VARINT
# ->  33582      1a             3  LEN     b0 80 80 00 = 48
# ->  33587        08           1  VARINT
python3 trace_lengths.py {32,16,8,4}k_?.pftrace
# -> trace             packets  cpu_stat  with 4 bytes  useless     bytes
# -> 32k_1.pftrace         115      2222             3      213    114832
# -> 32k_2.pftrace         115      2222             3      213    114834
# -> 32k_3.pftrace         115      2222             3      213    114835
# -> 32k_4.pftrace         115      2222             3      213    114832
# -> 32k_5.pftrace         115      2222             3      213    114830
# -> 16k_1.pftrace         115      2222             6      222    114840
# -> 16k_2.pftrace         115      2222             6      222    114840
# -> 16k_3.pftrace         114      2200             6      220    113711
# -> 16k_4.pftrace         116      2222             6      222    114944
# -> 16k_5.pftrace         115      2222             6      222    114840
# -> 8k_1.pftrace          115      2222            13      243    114861
# -> 8k_2.pftrace          115      2222            13      243    114859
# -> 8k_3.pftrace          115      2222            13      243    114861
# -> 8k_4.pftrace          115      2222            13      243    114861
# -> 8k_5.pftrace          114      2200            13      241    113732
# -> 4k_1.pftrace          115      2222            23      273    114891
# -> 4k_2.pftrace          115      2222            23      273    114891
# -> 4k_3.pftrace          115      2222            23      273    114891
# -> 4k_4.pftrace          116      2222            23      273    114993
# -> 4k_5.pftrace          115      2222            23      273    114891
cat 32k_1.pftrace 4k_1.pftrace > both.pftrace
python3 trace_lengths.py 32k_1.pftrace 4k_1.pftrace both.pftrace
# -> trace             packets  cpu_stat  with 4 bytes  useless     bytes
# -> 32k_1.pftrace         115      2222             3      213    114832
# -> 4k_1.pftrace          115      2222            23      273    114891
# -> both.pftrace          230      4444            26      486    229723
```

</details>

Số byte thừa rất nhỏ, 213 trên 114832 byte ở lần ghi đầu, vì Perfetto rút phần lớn độ dài từ 4 byte xuống một byte. Khi đóng một message dài tối đa 127 byte, nó dời nội dung 3 byte về phía đầu vùng đệm, và chỉ để lại một byte độ dài ([message.cc dòng 143-164](https://github.com/google/perfetto/blob/v60.0/src/protozero/message.cc#L143-L164)). Việc dời này cần chỗ chừa còn nằm trong chunk đang ghi. Bảng dưới đây xếp các message của lần ghi đầu theo số byte mà độ dài chiếm:

<div align="center">

| Message | Kích thước | Độ dài chiếm | Lý do |
|:---|:---|:---|:---|
| 2219 `cpu_stat` | tối đa 127 byte | 1 byte | Nội dung được dời lại |
| 3 `cpu_stat` | tối đa 127 byte | 4 byte | Chunk đầy khi message còn mở |
| 101 `sys_stats`, 1 `trace_stats` | trên 127 byte | 4 byte | Quá dài cho một byte độ dài |
| 115 packet | ngắn hoặc dài hơn 127 byte | 1 hoặc 2 byte | Độ dài được ghi khi đã biết kích thước |

</div>

Packet là ngoại lệ, vì tag và độ dài của nó không do chương trình được ghi trace viết. Chúng được tạo sau, khi packet đã đầy đủ, nên độ dài luôn ở dạng ngắn nhất ([trace_packet.cc dòng 57-71](https://github.com/google/perfetto/blob/v60.0/src/tracing/core/trace_packet.cc#L57-L71)). `trace_stats` là số liệu về chính lần ghi trace, do tiến trình thu trace thêm vào ([tracing_service_impl.cc dòng 4244-4250](https://github.com/google/perfetto/blob/v60.0/src/tracing/service/tracing_service_impl.cc#L4244-L4250)).

Chunk càng nhỏ thì càng nhiều message bị cắt ngang. Số `cpu_stat` giữ độ dài 4 byte giống nhau ở cả năm lần ghi của mỗi kích thước:

<div align="center">

| Kích thước chunk | Số chunk trong file | `cpu_stat` giữ 4 byte | Byte thừa |
|---:|---:|---:|---:|
| 32 KiB | 3.5 | 3 | 213 |
| 16 KiB | 7 | 6 | 220 tới 222 |
| 8 KiB | 14 | 13 | 241 tới 243 |
| 4 KiB | 28 | 23 | 273 |

</div>

Cột thứ hai là kích thước file chia cho kích thước chunk. Mỗi chỗ hết chunk để lại tối đa một `cpu_stat` như vậy, và chỉ khi nó rơi vào giữa một `cpu_stat` đang mở. Chunk chứa chỗ chừa khi đó đã được giao đi, nên Perfetto gửi độ dài sau, trong một danh sách vá ([protozero.md dòng 341-346](https://github.com/google/perfetto/blob/v60.0/docs/design-docs/protozero.md?plain=1#L341-L346)). Số packet, kích thước file và offset thay đổi một chút giữa các lần ghi.

Hai lệnh cuối nối hai file trace bằng `cat`, và kết quả là một trace hợp lệ có 115 + 115 = 230 packet. File trace là một message chỉ có một field, `repeated TracePacket packet = 1`, nên nối byte là nối danh sách, theo quy tắc ở mục 4.3.

<div align="center">

| Điểm so sánh | Hai lượt | Điền sau |
|:---|:---|:---|
| Cần có trước khi ghi | Cả message trong bộ nhớ | Không cần gì |
| Độ dài | Dạng ngắn nhất | 4 byte, hoặc 1 byte nếu dời được nội dung |
| Message lồng dài tối đa | Dưới 2 GiB | Dưới 256 MiB |
| Phần đã ghi | Không phải sửa | Phải sửa được tới khi message đóng |

</div>

### 7.4. Nhiều message trong một luồng

Message không mang độ dài của chính nó, nên ghi nối nhiều message thì bên đọc thấy một message (mục 4.3). Gửi qua một kết nối TCP cũng vậy, vì TCP không giữ ranh giới giữa các lần ghi ([tcp.md mục 2](../../../../transport/tcp/tcp.md#2-luồng-byte-tin-cậy)). Cách đơn giản nhất là ghi độ dài trước mỗi message ([techniques.md dòng 27-36](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/techniques.md?plain=1#L27-L36)). Thư viện C++ có sẵn hai hàm cho việc này, với độ dài dạng varint ([delimited_message_util.h dòng 27-31](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/util/delimited_message_util.h#L27-L31)). Lab dưới đây ghi hai số đo vào một file, cắt file ở hai chỗ, rồi đọc lại bằng C++ và Python:

<details>
<summary>Code (stream.cpp)</summary>

```cpp
// Several messages in one file, each with its length in front.
//   bash mk.sh stream.cpp metrics.proto && ./stream
// Needs cpu_temp.binpb (first.cpp) and latency.binpb (nested.cpp).
#include <google/protobuf/io/zero_copy_stream_impl.h>
#include <google/protobuf/util/delimited_message_util.h>

#include <fstream>
#include <iostream>
#include <string>

#include "lab.hpp"
#include "metrics.pb.h"

using google::protobuf::util::ParseDelimitedFromZeroCopyStream;
using google::protobuf::util::SerializeDelimitedToOstream;

void read_all(const std::string& file) {
  std::cout << file << ", " << load(file).size() << " bytes\n";
  std::ifstream in(file, std::ios::binary);
  google::protobuf::io::IstreamInputStream stream(&in);
  while (true) {
    metrics::Sample sample;  // a new one each time: the parser merges into it
    bool clean_eof;
    if (!ParseDelimitedFromZeroCopyStream(&sample, &stream, &clean_eof)) {
      std::cout << "  stop, clean_eof " << clean_eof << "\n";
      return;
    }
    std::cout << "  " << sample.name() << ", " << sample.ByteSizeLong() << " bytes\n";
  }
}

int main() {
  std::cout << std::boolalpha;
  std::string both;  // without lengths
  {
    std::ofstream out("samples.bin", std::ios::binary);
    for (const char* file : {"cpu_temp.binpb", "latency.binpb"}) {
      metrics::Sample sample;
      if (!sample.ParseFromString(load(file))) return 1;
      if (!SerializeDelimitedToOstream(sample, &out)) return 1;
      both += sample.SerializeAsString();
    }
  }
  std::string bytes = load("samples.bin");
  save("cut_inside.bin", bytes.substr(0, 80));
  save("cut_between.bin", bytes.substr(0, 42));
  read_all("samples.bin");
  read_all("cut_inside.bin");
  read_all("cut_between.bin");

  metrics::Sample one;
  bool ok = one.ParseFromString(both);
  std::cout << "no lengths, " << both.size() << " bytes\n  ParseFromString " << ok
            << ": one message, " << one.name() << ", " << one.ByteSizeLong()
            << " bytes\n";
}
```

</details>

<details>
<summary>Code (read_stream.py)</summary>

```python
"""Reads a file in which each message has its length in front, as a varint.

  python3 read_stream.py SCHEMA TYPE FILE
"""
import sys
import pbdump

schema_file, type_name, file = sys.argv[1:]
schema = pbdump.load_schema(schema_file)
with open(file, "rb") as stream:
    buf = stream.read()
pos = 0
while pos < len(buf):
    size, start = pbdump.read_varint(buf, pos, len(buf))
    left = len(buf) - start
    if size > left:
        print(f"offset {pos}: length {size}, but only {left} bytes left")
        sys.exit(1)
    msg = pbdump.decode(buf[start:start + size], schema, type_name)
    print(f"offset {pos}: length {size}, {msg}")
    pos = start + size
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh stream.cpp metrics.proto
./stream
# -> samples.bin, 113 bytes
# ->   cpu_temp, 41 bytes
# ->   http_latency, 70 bytes
# ->   stop, clean_eof true
# -> cut_inside.bin, 80 bytes
# ->   cpu_temp, 41 bytes
# ->   stop, clean_eof false
# -> cut_between.bin, 42 bytes
# ->   cpu_temp, 41 bytes
# ->   stop, clean_eof true
# -> no lengths, 111 bytes
# ->   ParseFromString true: one message, http_latency, 70 bytes
xxd -g 1 samples.bin | head -n 4
# -> 00000000: 29 0a 08 63 70 75 5f 74 65 6d 70 10 80 a0 fd d3  )..cpu_temp.....
# -> 00000010: aa 34 1a 0b 0a 04 68 6f 73 74 12 03 77 65 62 20  .4....host..web
# -> 00000020: 03 29 00 00 00 00 00 c0 44 40 46 0a 0c 68 74 74  .)......D@F..htt
# -> 00000030: 70 5f 6c 61 74 65 6e 63 79 10 80 a0 fd d3 aa 34  p_latency......4
pb/bin/protoc -o metrics.desc --include_imports metrics.proto
python3 read_stream.py metrics.desc metrics.Sample samples.bin | fold -s -w 100
# -> offset 0: length 41, {'?': [], 'name': 'cpu_temp', 'time_ms': 1798156800000, 'labels': {'host':
# -> 'web'}, 'unit': 3, 'gauge': 41.5}
# -> offset 42: length 70, {'?': [], 'name': 'http_latency', 'time_ms': 1798156800000, 'labels':
# -> {'host': 'web'}, 'unit': 1, 'histogram': {'?': [], 'bounds': [0.01, 0.1, 1.0], 'counts': [120, 35,
# -> 4, 1]}}
python3 read_stream.py metrics.desc metrics.Sample cut_inside.bin | fold -s -w 100
# -> offset 0: length 41, {'?': [], 'name': 'cpu_temp', 'time_ms': 1798156800000, 'labels': {'host':
# -> 'web'}, 'unit': 3, 'gauge': 41.5}
# -> offset 42: length 70, but only 37 bytes left
python3 read_stream.py metrics.desc metrics.Sample cut_between.bin | fold -s -w 100
# -> offset 0: length 41, {'?': [], 'name': 'cpu_temp', 'time_ms': 1798156800000, 'labels': {'host':
# -> 'web'}, 'unit': 3, 'gauge': 41.5}
```

</details>

File dài 113 byte: 41 và 70 byte của hai message, cộng hai byte độ dài `0x29` = 41 và `0x46` = 70.

<div align="center">

| File | Đọc được | `clean_eof` | Kết luận |
|:---|:---|:---:|:---|
| Đủ, 113 byte | 2 message | `true` | Đúng |
| Cắt trong message thứ hai, 80 byte | 1 message | `false` | Phát hiện được |
| Cắt giữa hai message, 42 byte | 1 message | `true` | Không phát hiện được |
| Không ghi độ dài, 111 byte | 1 message trộn từ hai | - | Không phát hiện được |

</div>

Hàm đọc trả về `false` cả khi hết file lẫn khi gặp lỗi. `clean_eof` phân biệt hai trường hợp đó ([delimited_message_util.h dòng 55-60](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/util/delimited_message_util.h#L55-L60)). Nó không phát hiện được file bị cắt đúng giữa hai message, vì độ dài không nói có bao nhiêu message. Muốn phát hiện thì phải ghi thêm số message, hay một bản ghi kết thúc.

Hàm đọc còn gộp message mới vào đối tượng được truyền vào, không xóa nó trước ([delimited_message_util.cc dòng 60-67](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/util/delimited_message_util.cc#L60-L67)). Vì vậy lab khai báo `sample` bên trong vòng lặp.

gRPC giải quyết cùng vấn đề bằng một tiền tố 5 byte: một byte cho biết message có nén không, và 4 byte độ dài big-endian ([PROTOCOL-HTTP2.md dòng 95-97](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L95-L97)).

## 8. So sánh với JSON

Với cùng dữ liệu, Protobuf nhỏ hơn JSON vì không ghi tên field. Nén bằng gzip thì phần lớn khác biệt đó biến mất. Thời gian đọc và ghi tùy vào thư viện, dữ liệu và cách cấp phát bộ nhớ, và Protobuf không phải lúc nào cũng nhanh hơn.

JSON trong mục này là JSON gọn mà một API thường gửi. Protobuf cũng quy định một dạng JSON của riêng nó, gọi là ProtoJSON, và lab về kích thước đo cả hai.

### 8.1. Kích thước

Lab dưới đây ghi ba bộ dữ liệu ra ba định dạng. Đó là một số đo, một lô 1000 số đo hỗn hợp, và một lô 1000 histogram có các giá trị `bounds` dài 17 chữ số. Lô hỗn hợp có 500 `gauge`, 400 `delta` và 100 histogram. Hai chương trình Python tách một số đo thành từng field, rồi so kích thước trước và sau gzip:

<details>
<summary>Code (batch.proto)</summary>

```cpp
// Many samples in one message.
edition = "2024";

package metrics;

import "metrics.proto";

message Batch {
  repeated Sample samples = 1;
}
```

</details>

<details>
<summary>Code (batch.hpp)</summary>

```cpp
// The test data: plain C++ objects, made by a fixed rule, and their protobuf copy.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "batch.pb.h"

namespace plain {

struct Histogram {
  std::vector<double> bounds;
  std::vector<uint64_t> counts;
};

struct Sample {
  std::string name;
  int64_t time_ms = 0;
  std::map<std::string, std::string> labels;
  metrics::Unit unit = metrics::UNIT_UNSPECIFIED;  // unspecified: not written
  std::variant<double, int64_t, Histogram> value;  // gauge, delta, histogram
};

struct Batch {
  std::vector<Sample> samples;
};

// The names in JSON, by enum value.
inline const std::string unit_names[] = {"", "seconds", "bytes", "celsius"};

inline metrics::Unit unit_of(std::string_view name) {
  int unit = metrics::UNIT_CELSIUS;
  while (unit > 0 && unit_names[unit] != name) unit--;
  return static_cast<metrics::Unit>(unit);
}

inline const int64_t start_ms = 1798156800000;  // 2026-12-25 00:00:00 UTC

struct Metric {
  const char* name;
  metrics::Unit unit;
  enum { gauge_1, gauge_2, delta, histogram } kind;  // gauge_1: one decimal
};

inline const Metric metric_list[] = {
    {"cpu_temp", metrics::UNIT_CELSIUS, Metric::gauge_1},
    {"cpu_load", metrics::UNIT_UNSPECIFIED, Metric::gauge_2},
    {"context_switches", metrics::UNIT_UNSPECIFIED, Metric::delta},
    {"memory_percent", metrics::UNIT_UNSPECIFIED, Metric::gauge_1},
    {"disk_percent", metrics::UNIT_UNSPECIFIED, Metric::gauge_1},
    {"disk_read", metrics::UNIT_BYTES, Metric::delta},
    {"disk_written", metrics::UNIT_BYTES, Metric::delta},
    {"net_received", metrics::UNIT_BYTES, Metric::delta},
    {"net_sent", metrics::UNIT_BYTES, Metric::delta},
    {"disk_latency", metrics::UNIT_SECONDS, Metric::histogram},
    {"gpu_temp", metrics::UNIT_CELSIUS, Metric::gauge_1},
    {"fan_percent", metrics::UNIT_UNSPECIFIED, Metric::gauge_1},
    {"battery_percent", metrics::UNIT_UNSPECIFIED, Metric::gauge_1},
    {"swap_percent", metrics::UNIT_UNSPECIFIED, Metric::gauge_2},
    {"log_lines", metrics::UNIT_UNSPECIFIED, Metric::delta},
    {"http_requests", metrics::UNIT_UNSPECIFIED, Metric::delta},
    {"cpu_time", metrics::UNIT_SECONDS, Metric::gauge_2},
    {"files_opened", metrics::UNIT_UNSPECIFIED, Metric::delta},
    {"load_5min", metrics::UNIT_UNSPECIFIED, Metric::gauge_2},
    {"http_latency", metrics::UNIT_SECONDS, Metric::histogram},
};

inline std::vector<uint64_t> make_counts(std::mt19937_64& rng, size_t size) {
  std::vector<uint64_t> counts(size);
  for (uint64_t& count : counts) count = rng() % 1000;
  return counts;
}

// Sample i has metric i % 20 of host i / 20, 20 ms after sample i - 1.
inline Sample make_sample(int i) {
  char host[16];
  std::snprintf(host, sizeof host, "web-%02d", i / 20 % 50 + 1);
  Sample sample;
  sample.time_ms = start_ms + i * 20;
  sample.labels["host"] = host;
  return sample;
}

inline Batch make_batch() {
  std::mt19937_64 rng(1);  // the standard fixes its numbers
  Batch batch;
  for (int i = 0; i < 1000; i++) {
    const Metric& metric = metric_list[i % 20];
    Sample sample = make_sample(i);
    sample.name = metric.name;
    sample.unit = metric.unit;
    if (metric.kind == Metric::gauge_1) {
      sample.value = (rng() % 1000) / 10.0;
    } else if (metric.kind == Metric::gauge_2) {
      sample.value = (rng() % 10000) / 100.0;
    } else if (metric.kind == Metric::delta) {
      sample.value = static_cast<int64_t>(rng() % 50000);
    } else {
      sample.value = Histogram{
          {0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1, 2.5, 5, 10},
          make_counts(rng, 12)};
    }
    batch.samples.push_back(sample);
  }
  return batch;
}

// A number from low to low + 0.1 that needs 17 digits: 16 read back as another number.
inline double make_long_number(std::mt19937_64& rng, double low) {
  while (true) {
    double number = low + (rng() >> 11) / 9007199254740992.0 / 10;  // 53 bits / 2^53
    char text[32];
    std::snprintf(text, sizeof text, "%.16g", number);
    if (std::strtod(text, nullptr) != number) return number;
  }
}

// Only histograms, each with 10 bounds of 17 digits.
inline Batch make_histograms() {
  std::mt19937_64 rng(1);
  Batch batch;
  for (int i = 0; i < 1000; i++) {
    Sample sample = make_sample(i);
    sample.name = "latency";
    sample.unit = metrics::UNIT_SECONDS;
    Histogram histogram;
    for (int k = 0; k < 10; k++) {
      histogram.bounds.push_back(make_long_number(rng, 1 + k / 10.0));
    }
    histogram.counts = make_counts(rng, 11);
    sample.value = histogram;
    batch.samples.push_back(sample);
  }
  return batch;
}

inline metrics::Sample to_proto(const Sample& sample) {
  metrics::Sample out;
  out.set_name(sample.name);
  out.set_time_ms(sample.time_ms);
  for (const auto& [key, value] : sample.labels) (*out.mutable_labels())[key] = value;
  if (sample.unit != metrics::UNIT_UNSPECIFIED) out.set_unit(sample.unit);
  if (auto* gauge = std::get_if<double>(&sample.value)) {
    out.set_gauge(*gauge);
  } else if (auto* delta = std::get_if<int64_t>(&sample.value)) {
    out.set_delta(*delta);
  } else {
    const auto& [bounds, counts] = std::get<Histogram>(sample.value);
    out.mutable_histogram()->mutable_bounds()->Add(bounds.begin(), bounds.end());
    out.mutable_histogram()->mutable_counts()->Add(counts.begin(), counts.end());
  }
  return out;
}

inline metrics::Batch to_proto(const Batch& batch) {
  metrics::Batch out;
  for (const Sample& sample : batch.samples) *out.add_samples() = to_proto(sample);
  return out;
}

}  // namespace plain
```

</details>

<details>
<summary>Code (nlohmann_codec.hpp)</summary>

```cpp
// Plain objects to JSON text and back with nlohmann/json.
#pragma once

#include <string>
#include <string_view>

#include "batch.hpp"
#include "json.hpp"

namespace nlohmann_codec {

using json = nlohmann::ordered_json;  // keeps the order of the keys

inline json to_json(const plain::Sample& sample) {
  json out = {{"name", sample.name}, {"time_ms", sample.time_ms}};
  out["labels"] = sample.labels;
  if (sample.unit != metrics::UNIT_UNSPECIFIED) {
    out["unit"] = plain::unit_names[sample.unit];
  }
  if (auto* gauge = std::get_if<double>(&sample.value)) {
    out["gauge"] = *gauge;
  } else if (auto* delta = std::get_if<int64_t>(&sample.value)) {
    out["delta"] = *delta;
  } else {
    const auto& [bounds, counts] = std::get<plain::Histogram>(sample.value);
    out["histogram"] = {{"bounds", bounds}, {"counts", counts}};
  }
  return out;
}

inline std::string encode(const plain::Batch& batch) {
  json samples = json::array();
  for (const plain::Sample& sample : batch.samples) samples.push_back(to_json(sample));
  json out;
  out["samples"] = std::move(samples);
  return out.dump();
}

inline plain::Batch decode(std::string_view text) {
  plain::Batch batch;
  json in = json::parse(text);
  for (const json& item : in.at("samples")) {
    plain::Sample& sample = batch.samples.emplace_back();
    for (const auto& [key, value] : item.items()) {
      if (key == "name") {
        value.get_to(sample.name);
      } else if (key == "time_ms") {
        value.get_to(sample.time_ms);
      } else if (key == "labels") {
        value.get_to(sample.labels);
      } else if (key == "unit") {
        sample.unit = plain::unit_of(value.get_ref<const std::string&>());
      } else if (key == "gauge") {
        sample.value = value.get<double>();
      } else if (key == "delta") {
        sample.value = value.get<int64_t>();
      } else if (key == "histogram") {
        plain::Histogram& histogram = sample.value.emplace<plain::Histogram>();
        value.at("bounds").get_to(histogram.bounds);
        value.at("counts").get_to(histogram.counts);
      }
    }
  }
  return batch;
}

}  // namespace nlohmann_codec
```

</details>

<details>
<summary>Code (make_batch.cpp)</summary>

```cpp
// Writes the same data as JSON, ProtoJSON and protobuf: one sample, a batch of 1000
// samples and a batch of 1000 histograms.
//   bash mk.sh make_batch.cpp batch.proto metrics.proto && ./make_batch
#include <google/protobuf/json/json.h>

#include <cstdlib>
#include <iostream>
#include <string>

#include "batch.hpp"
#include "lab.hpp"
#include "nlohmann_codec.hpp"

void write(const std::string& name, const std::string& json,
           const google::protobuf::Message& msg) {
  std::string proto_json;
  if (!google::protobuf::json::MessageToJsonString(msg, &proto_json).ok()) std::exit(1);
  save(name + ".json", json);
  save(name + ".protojson", proto_json);
  save(name + ".binpb", msg.SerializeAsString());
  std::cout << name << ".json .protojson .binpb\n";
}

int main() {
  plain::Sample one;
  one.name = "cpu_temp";
  one.time_ms = plain::start_ms;
  one.labels["host"] = "web";
  one.unit = metrics::UNIT_CELSIUS;
  one.value = 41.5;
  write("cpu_temp", nlohmann_codec::to_json(one).dump(), to_proto(one));

  plain::Batch batch = plain::make_batch();
  write("batch", nlohmann_codec::encode(batch), to_proto(batch));
  plain::Batch histograms = plain::make_histograms();
  write("histograms", nlohmann_codec::encode(histograms), to_proto(histograms));
}
```

</details>

<details>
<summary>Code (one_sample.py)</summary>

```python
"""Where the bytes of one sample go, field by field, in JSON and in protobuf.

  python3 one_sample.py cpu_temp.json cpu_temp.binpb
"""
import json
import sys

import pbdump

text = open(sys.argv[1]).read()
data = open(sys.argv[2], "rb").read()
members = json.loads(text).items()
records = pbdump.read_records(data, 0, len(data))

row = "{:27}  {:>4} {:>5} {:>4}   {:38}  {:>3} {:>4} {:>4}"
print(row.format("JSON", "key", "value", "sum", "protobuf", "tag", "rest", "sum"))
keys = values = 0
for (name, value), rec in zip(members, records):
    key = json.dumps(name) + ":"
    value = json.dumps(value, separators=(",", ":"))
    record = data[rec.pos:rec.end]
    print(row.format(key + value, len(key), len(value), len(key + value),
                     record.hex(" "), 1, len(record) - 1, len(record)))
    keys += len(key)
    values += len(value)
marks = len(text) - keys - values
tags = len(records)
print(row.format("{ } and commas", "", "", marks, "", "", "", 0))
print(row.format("sum", keys, values, len(text), "", tags, len(data) - tags, len(data)))
```

</details>

<details>
<summary>Code (sizes.py)</summary>

```python
"""Sizes of the same data in three formats, raw and after gzip level 6.

  python3 sizes.py cpu_temp batch histograms
"""
import gzip
import sys

row = "{:11} {:10} {:>9} {:>11}  {:>9} {:>11}"
print(row.format("data", "format", "raw", "x protobuf", "gzip", "x protobuf"))
for name in sys.argv[1:]:
    sizes = {}
    for ext in ("json", "protojson", "binpb"):
        raw = open(f"{name}.{ext}", "rb").read()
        sizes[ext] = len(raw), len(gzip.compress(raw, 6, mtime=0))
    raw_base, gzip_base = sizes["binpb"]
    for ext, (raw, packed) in sizes.items():
        print(row.format(name, ext, raw, f"{raw / raw_base:.2f}",
                         packed, f"{packed / gzip_base:.2f}"))
```

</details>

<details>
<summary>Output</summary>

```bash
curl -sSLO https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp
sha256sum json.hpp
# -> aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63  json.hpp
bash mk.sh make_batch.cpp batch.proto metrics.proto
./make_batch
# -> cpu_temp.json .protojson .binpb
# -> batch.json .protojson .binpb
# -> histograms.json .protojson .binpb
cat cpu_temp.json
# -> {"name":"cpu_temp","time_ms":1798156800000,"labels":{"host":"web"},"unit":"celsius","gauge":41.5}
cat cpu_temp.protojson
# -> {"name":"cpu_temp","timeMs":"1798156800000","labels":{"host":"web"},"unit":"UNIT_CELSIUS","gauge":41.5}
python3 one_sample.py cpu_temp.json cpu_temp.binpb
# -> JSON                          key value  sum   protobuf                                tag rest  sum
# -> "name":"cpu_temp"               7    10   17   0a 08 63 70 75 5f 74 65 6d 70             1    9   10
# -> "time_ms":1798156800000        10    13   23   10 80 a0 fd d3 aa 34                      1    6    7
# -> "labels":{"host":"web"}         9    14   23   1a 0b 0a 04 68 6f 73 74 12 03 77 65 62    1   12   13
# -> "unit":"celsius"                7     9   16   20 03                                     1    1    2
# -> "gauge":41.5                    8     4   12   29 00 00 00 00 00 c0 44 40                1    8    9
# -> { } and commas                             6                                                       0
# -> sum                            41    50   97                                             5   36   41
python3 sizes.py cpu_temp batch histograms
# -> data        format           raw  x protobuf       gzip  x protobuf
# -> cpu_temp    json              97        2.37        105        1.78
# -> cpu_temp    protojson        103        2.51        112        1.90
# -> cpu_temp    binpb             41        1.00         59        1.00
# -> batch       json          106849        1.89      13137        1.22
# -> batch       protojson     112635        1.99      13499        1.25
# -> batch       binpb          56670        1.00      10806        1.00
# -> histograms  json          355760        2.48     122711        1.20
# -> histograms  protojson     383760        2.67     126231        1.23
# -> histograms  binpb         143575        1.00     102622        1.00
```

</details>

<div align="center">

| Dữ liệu | JSON (byte) | Protobuf (byte) | Tỉ lệ | Tỉ lệ sau gzip |
|:---|---:|---:|---:|---:|
| Một số đo | 97 | 41 | 2.37 | 1.78 |
| 1000 số đo hỗn hợp | 106849 | 56670 | 1.89 | 1.22 |
| 1000 histogram | 355760 | 143575 | 2.48 | 1.20 |

</div>

- **Tên field tạo ra phần lớn khác biệt.** Trong số đo 97 byte, tên field cùng dấu nháy và dấu hai chấm chiếm 41 byte. Protobuf thay chúng bằng 5 byte tag.
- **Giá trị thì không phải lúc nào cũng ngắn hơn.** Thời điểm 13 chữ số chỉ còn 6 byte varint. Nhưng 41.5 là 4 ký tự trong JSON và 8 byte trong `double`. Chuỗi thì chép nguyên ở cả hai bên.
- **gzip thu hẹp khoảng cách.** Ở lô hỗn hợp, hai bên cách nhau 50179 byte trước khi nén và 2331 byte sau khi nén, tức bớt 95%. Tên field lặp lại ở mỗi số đo, và gzip thay một đoạn đã gặp bằng một cặp độ dài và khoảng cách ([RFC 1951, mục 2](https://www.rfc-editor.org/rfc/rfc1951#section-2)).
- **Nén từng message nhỏ thì phản tác dụng.** Số đo 41 byte thành 59 byte, vì phần đầu và phần cuối của gzip chiếm 18 byte ([RFC 1952, mục 2.3](https://www.rfc-editor.org/rfc/rfc1952#section-2)). Nên nén cả lô.

ProtoJSON dài hơn JSON của API và khác ở ba điểm: tên field viết kiểu `timeMs`, enum mang tên trong schema, và số nguyên 64 bit nằm trong dấu nháy. Điểm cuối có lý do. Nhiều thư viện JSON đọc mọi số như `double`, nên đọc sai số nguyên lớn hơn $2^{53}$ mà không báo lỗi ([json.md dòng 360-371](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/programming-guides/json.md?plain=1#L360-L371)). Thời điểm tính bằng nano giây, như 1798156800000000000 ở mục 3.4, đã vượt mốc đó.

### 8.2. Thời gian

Lab dưới đây đo thời gian đổi 1000 số đo thành byte và ngược lại. Protobuf 37.1 được so với hai thư viện JSON cho C++ là nlohmann/json 3.12.0 và simdjson 5.5.0, thư viện viết riêng cho tốc độ. Cả ba xử lý cùng một nội dung, và chương trình dừng lại nếu kết quả khác nhau. Mỗi dòng của output là 11 lần đo, mỗi lần lặp công việc ít nhất 0.25 giây trên một nhân hiệu năng cao (performance core). Bên đọc tạo đối tượng C++ mới và hủy nó trong thời gian đo:

<details>
<summary>Code (simdjson_codec.hpp)</summary>

```cpp
// Plain objects to JSON text and back with simdjson.
#pragma once

#include <string>
#include <string_view>

#include "batch.hpp"
#include "simdjson.h"

namespace simdjson_codec {

using simdjson::builtin::builder::string_builder;
namespace ondemand = simdjson::ondemand;

template <typename T>
void append_array(string_builder& out, const std::vector<T>& values) {
  out.start_array();
  for (size_t i = 0; i < values.size(); i++) {
    if (i > 0) out.append_comma();
    out.append(values[i]);
  }
  out.end_array();
}

// The keys are constants without special characters: written raw, not escaped.
inline void append(string_builder& out, const plain::Sample& sample) {
  out.append_raw("{\"name\":");
  out.escape_and_append_with_quotes(sample.name);
  out.append_raw(",\"time_ms\":");
  out.append(sample.time_ms);
  out.append_raw(",\"labels\":{");
  bool first = true;
  for (const auto& [key, value] : sample.labels) {
    if (!first) out.append_comma();
    first = false;
    out.escape_and_append_with_quotes(key);
    out.append_colon();
    out.escape_and_append_with_quotes(value);
  }
  out.end_object();
  if (sample.unit != metrics::UNIT_UNSPECIFIED) {
    out.append_raw(",\"unit\":");
    out.escape_and_append_with_quotes(plain::unit_names[sample.unit]);
  }
  if (auto* gauge = std::get_if<double>(&sample.value)) {
    out.append_raw(",\"gauge\":");
    out.append(*gauge);
  } else if (auto* delta = std::get_if<int64_t>(&sample.value)) {
    out.append_raw(",\"delta\":");
    out.append(*delta);
  } else {
    const auto& [bounds, counts] = std::get<plain::Histogram>(sample.value);
    out.append_raw(",\"histogram\":{\"bounds\":");
    append_array(out, bounds);
    out.append_raw(",\"counts\":");
    append_array(out, counts);
    out.end_object();
  }
  out.end_object();
}

// The text is valid until the builder is used again.
inline std::string_view encode(const plain::Batch& batch, string_builder& out) {
  out.clear();
  out.append_raw("{\"samples\":[");
  bool first = true;
  for (const plain::Sample& sample : batch.samples) {
    if (!first) out.append_comma();
    first = false;
    append(out, sample);
  }
  out.append_raw("]}");
  return out.view();
}

inline void read(ondemand::object in, plain::Sample& sample) {
  for (auto member : in) {
    std::string_view key = member.escaped_key();
    ondemand::value value = member.value();
    if (key == "name") {
      sample.name = value.get_string().value();
    } else if (key == "time_ms") {
      sample.time_ms = value.get_int64();
    } else if (key == "labels") {
      for (auto label : value.get_object()) {
        std::string name(label.unescaped_key().value());
        sample.labels[name] = label.value().get_string().value();
      }
    } else if (key == "unit") {
      sample.unit = plain::unit_of(value.get_string());
    } else if (key == "gauge") {
      sample.value = value.get_double().value();
    } else if (key == "delta") {
      sample.value = value.get_int64().value();
    } else if (key == "histogram") {
      plain::Histogram& histogram = sample.value.emplace<plain::Histogram>();
      for (auto part : value.get_object()) {
        if (part.escaped_key().value() == "bounds") {
          for (double bound : part.value()) histogram.bounds.push_back(bound);
        } else {
          for (uint64_t count : part.value()) histogram.counts.push_back(count);
        }
      }
    }
  }
}

inline plain::Batch decode(const simdjson::padded_string& text,
                           ondemand::parser& parser) {
  plain::Batch batch;
  ondemand::document doc = parser.iterate(text);
  for (ondemand::object sample : doc["samples"]) {
    read(sample, batch.samples.emplace_back());
  }
  return batch;
}

}  // namespace simdjson_codec
```

</details>

<details>
<summary>Code (bench.cpp)</summary>

```cpp
// Time to turn 1000 samples into bytes and back, with three libraries.
//   bash bench.sh
#include <google/protobuf/arena.h>
#include <google/protobuf/util/message_differencer.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <new>
#include <string>
#include <vector>

#include "batch.hpp"
#include "nlohmann_codec.hpp"
#include "simdjson_codec.hpp"

// Counts the memory allocations of all three libraries.
size_t allocations = 0;

void* operator new(size_t size) {
  allocations++;
  if (void* memory = std::malloc(size)) return memory;
  throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, size_t) noexcept { std::free(memory); }

struct Case {
  const char* name;
  size_t bytes;              // size of the data in the format of this library
  std::function<void()> work;
  std::vector<double> runs;  // microseconds per call of work
};

// Keeps the compiler from removing work whose result is not used.
void keep(const void* result) { asm volatile("" : : "r"(result) : "memory"); }

void check(bool ok) {
  if (!ok) std::abort();
}

// Repeats the work for at least 0.25 s.
double measure(const std::function<void()>& work) {
  using clock = std::chrono::steady_clock;
  auto start = clock::now();
  std::chrono::duration<double, std::micro> elapsed{};
  int count = 0;
  while (elapsed.count() < 250000) {
    work();
    count++;
    elapsed = clock::now() - start;
  }
  return elapsed.count() / count;
}

void compare(const char* title, std::vector<Case> cases) {
  const int rounds = 11;
  for (Case& c : cases) measure(c.work);  // warm-up
  for (int i = 0; i < rounds; i++) {
    for (Case& c : cases) c.runs.push_back(measure(c.work));
  }
  std::printf("%-15s   bytes  median us   min to max us   MB/s  x protobuf  new\n",
              title);
  double base = 0;
  for (Case& c : cases) {
    std::sort(c.runs.begin(), c.runs.end());
    double median = c.runs[rounds / 2];
    if (base == 0) base = median;
    size_t before = allocations;
    c.work();
    std::printf("%-15s  %6zu  %9.0f  %5.0f to %5.0f  %5.0f  %10.2f  %zu\n", c.name,
                c.bytes, median, c.runs.front(), c.runs.back(), c.bytes / median,
                median / base, allocations - before);
  }
}

void bench(const char* title, const plain::Batch& batch) {
  const metrics::Batch msg = to_proto(batch);
  const std::string bytes = msg.SerializeAsString();
  const std::string json = nlohmann_codec::encode(batch);
  const simdjson::padded_string padded(json);  // simdjson reads past the end
  simdjson::builtin::builder::string_builder builder;
  simdjson::ondemand::parser parser;

  metrics::Batch parsed;
  check(parsed.ParseFromString(bytes));
  for (const metrics::Batch& decoded :
       {parsed, to_proto(nlohmann_codec::decode(json)),
        to_proto(simdjson_codec::decode(padded, parser))}) {
    check(google::protobuf::util::MessageDifferencer::Equals(decoded, msg));
  }
  check(simdjson_codec::encode(batch, builder) == json);
  std::printf("\n%s: decoded objects equal the source, JSON texts are equal\n", title);

  std::string out;
  compare("encode", {
      {"protobuf", bytes.size(), [&] {
         check(msg.SerializeToString(&out));
         keep(out.data());
       }, {}},
      {"nlohmann/json", json.size(), [&] {
         std::string text = nlohmann_codec::encode(batch);
         keep(text.data());
       }, {}},
      {"simdjson", json.size(), [&] {
         keep(simdjson_codec::encode(batch, builder).data());
       }, {}},
  });
  compare("decode", {
      {"protobuf", bytes.size(), [&] {
         metrics::Batch decoded;
         check(decoded.ParseFromString(bytes));
         keep(&decoded);
       }, {}},
      {"protobuf, arena", bytes.size(), [&] {
         google::protobuf::Arena arena;
         auto* decoded = google::protobuf::Arena::Create<metrics::Batch>(&arena);
         check(decoded->ParseFromString(bytes));
         keep(decoded);
       }, {}},
      {"nlohmann/json", json.size(), [&] {
         plain::Batch decoded = nlohmann_codec::decode(json);
         keep(&decoded);
       }, {}},
      {"simdjson", json.size(), [&] {
         plain::Batch decoded = simdjson_codec::decode(padded, parser);
         keep(&decoded);
       }, {}},
  });
}

std::string cpu_model() {
  std::ifstream in("/proc/cpuinfo");
  std::string line;
  while (std::getline(in, line) && line.rfind("model name", 0) != 0) {
  }
  return line.substr(line.find(": ") + 2);
}

int main() {
  std::cout << "CPU: " << cpu_model() << "\n"
            << "simdjson: " << simdjson::get_active_implementation()->name()
            << " chosen at run time, " << simdjson::builtin_implementation()->name()
            << " at compile time\n"
            << "median, min, max of 11 runs of at least 0.25 s, after a warm-up run\n"
            << "new: calls of operator new in one encode or decode\n";
  bench("batch", plain::make_batch());
  bench("histograms", plain::make_histograms());
}
```

</details>

<details>
<summary>Code (bench.sh)</summary>

```bash
# Builds bench.cpp with simdjson and runs it on CPU 2. Needs the generated files of
# batch.proto and metrics.proto, json.hpp, simdjson.h and simdjson.cpp.
set -e
flags="-std=c++17 -O2 -DNDEBUG -Wall"
libs=$(PKG_CONFIG_PATH=pb/lib/pkgconfig pkg-config --static --cflags --libs protobuf)
g++ $flags -c simdjson.cpp
g++ $flags ./bench.cpp batch.pb.cc metrics.pb.cc simdjson.o -o bench $libs
taskset -c 2 ./bench
```

</details>

<details>
<summary>Output</summary>

```bash
curl -sSLO https://github.com/simdjson/simdjson/releases/download/v5.5.0/simdjson.h
curl -sSLO https://github.com/simdjson/simdjson/releases/download/v5.5.0/simdjson.cpp
sha256sum simdjson.h simdjson.cpp
# -> 32ace8e818e47a9202539fbd7768c93ca9228f84c64ce0e6e7983f831181de4a  simdjson.h
# -> cbc8e29213bcc634a137667cdb1b50cf51ce4708334a6db9aec5e69f92f007fe  simdjson.cpp
bash bench.sh
# -> CPU: Intel(R) Core(TM) Ultra 7 165H
# -> simdjson: haswell chosen at run time, fallback at compile time
# -> median, min, max of 11 runs of at least 0.25 s, after a warm-up run
# -> new: calls of operator new in one encode or decode
# ->
# -> batch: decoded objects equal the source, JSON texts are equal
# -> encode            bytes  median us   min to max us   MB/s  x protobuf  new
# -> protobuf          56670         55     54 to    56   1037        1.00  0
# -> nlohmann/json    106849       1149   1143 to  1176     93       21.03  23590
# -> simdjson         106849         51     49 to    53   2105        0.93  0
# -> decode            bytes  median us   min to max us   MB/s  x protobuf  new
# -> protobuf          56670        230    228 to   235    246        1.00  4361
# -> protobuf, arena   56670        132    131 to   133    431        0.57  84
# -> nlohmann/json    106849       1414   1397 to  1445     76        6.14  16848
# -> simdjson         106849        170    168 to   176    627        0.74  2061
# ->
# -> histograms: decoded objects equal the source, JSON texts are equal
# -> encode            bytes  median us   min to max us   MB/s  x protobuf  new
# -> protobuf         143575         89     87 to    90   1618        1.00  0
# -> nlohmann/json    355760       2850   2812 to  2881    125       32.12  44042
# -> simdjson         355760        217    214 to   220   1642        2.44  0
# -> decode            bytes  median us   min to max us   MB/s  x protobuf  new
# -> protobuf         143575        324    319 to   365    443        1.00  7011
# -> protobuf, arena  143575        181    179 to   194    794        0.56  35
# -> nlohmann/json    355760       4196   4099 to  4394     85       12.95  39048
# -> simdjson         355760        491    481 to   549    724        1.52  11011
```

</details>

Hai dòng `protobuf, arena` đọc bằng arena, một vùng nhớ lớn mà Protobuf lấy chỗ cho mọi đối tượng, rồi giải phóng cả vùng một lần ([arenas.md dòng 20-36](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/reference/cpp/arenas.md?plain=1#L20-L36)). Lab chỉ thử arena ở chiều đọc. Cách dùng arena ở note sẽ viết `network/application/rpc/grpc/protobuf/arena/`.

Bảng dưới đây ghi thời gian cho cả lô 1000 số đo, tính bằng µs: trung vị của 11 lần đo, và trong ngoặc là lần nhanh nhất và chậm nhất. Cột `MB/s` của output tính theo số byte của chính định dạng đó. JSON dùng nhiều byte hơn cho cùng nội dung, nên phải so thời gian, không so `MB/s`.

<div align="center">

| Thư viện | Ghi, lô hỗn hợp | Đọc, lô hỗn hợp | Ghi, histogram | Đọc, histogram |
|:---|---:|---:|---:|---:|
| Protobuf | 55 (54-56) | 230 (228-235) | 89 (87-90) | 324 (319-365) |
| Protobuf với arena | - | 132 (131-133) | - | 181 (179-194) |
| nlohmann/json | 1149 (1143-1176) | 1414 (1397-1445) | 2850 (2812-2881) | 4196 (4099-4394) |
| simdjson | 51 (49-53) | 170 (168-176) | 217 (214-220) | 491 (481-549) |

</div>

- **Thứ hạng đổi theo dữ liệu.** Với lô hỗn hợp, simdjson đọc nhanh hơn Protobuf, 170 so với 230 µs. Khi ghi thì hai thư viện gần bằng nhau: simdjson nhanh hơn 7% ở đây, và chậm hơn 5% ở bản build lại ở cuối mục. Với histogram, Protobuf nhanh hơn ở cả hai chiều. Nguyên nhân có lẽ là lô đó có 10000 số dài 17 chữ số: simdjson phải đổi từng chuỗi chữ số thành `double`, còn Protobuf chép 8 byte cho mỗi số.
- **Arena giảm thời gian đọc của Protobuf 43%.** Với lô hỗn hợp, thời gian từ 230 µs còn 132 µs, và số lần cấp phát ở cột `new` từ 4361 còn 84. Phần giảm có lẽ chủ yếu đến từ việc cấp phát và giải phóng ít lần hơn, nhưng lab không đo riêng phần đó.
- **Hai thư viện JSON cách nhau rất xa.** Với lô hỗn hợp, thời gian đọc của nlohmann/json gấp 8.3 lần của simdjson, và thời gian ghi gấp 22.5 lần.

**4361 lần cấp phát.** Lab dưới đây đếm số lần gọi `new` khi parse những lô 1000 `Sample`, trong đó mỗi lô chỉ đặt một phần của `Sample`:

<details>
<summary>Code</summary>

```cpp
// What the parts of a Sample cost in memory allocations when a batch is parsed.
//   bash mk.sh allocations.cpp batch.proto metrics.proto && ./allocations
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>

#include "batch.hpp"

size_t allocations = 0;

void* operator new(size_t size) {
  allocations++;
  if (void* memory = std::malloc(size)) return memory;
  throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, size_t) noexcept { std::free(memory); }

void parse(const char* title, const metrics::Batch& batch) {
  const std::string bytes = batch.SerializeAsString();
  const size_t before = allocations;
  metrics::Batch parsed;
  if (!parsed.ParseFromString(bytes)) std::abort();
  std::printf("%-32s %6zu\n", title, allocations - before);
}

metrics::Batch thousand(const metrics::Sample& sample) {
  metrics::Batch batch;
  for (int i = 0; i < 1000; i++) *batch.add_samples() = sample;
  return batch;
}

int main() {
  const metrics::Batch mixed = to_proto(plain::make_batch());
  metrics::Sample name, long_name, label, gauge, histogram;
  name.set_name("cpu_temp");
  long_name.set_name("context_switches");
  (*label.mutable_labels())["host"] = "web-01";
  gauge.set_gauge(41.5);
  *histogram.mutable_histogram() = mixed.samples(9).histogram();

  std::printf("1000 samples with                   new\n");
  parse("nothing", thousand(metrics::Sample()));
  parse("a name of 8 characters", thousand(name));
  parse("a name of 16 characters", thousand(long_name));
  parse("one label", thousand(label));
  parse("a gauge", thousand(gauge));
  parse("a histogram", thousand(histogram));
  parse("the mixed batch", mixed);

  int long_names = 0, labels = 0, histograms = 0;
  for (const metrics::Sample& sample : mixed.samples()) {
    long_names += sample.name().size() >= 16;
    labels += sample.labels_size();
    histograms += sample.has_histogram();
  }
  std::printf("it has %d labels, %d histograms and %d names of 16 characters or more\n",
              labels, histograms, long_names);
}
```

</details>

<details>
<summary>Output</summary>

```bash
bash mk.sh allocations.cpp batch.proto metrics.proto
./allocations
# -> 1000 samples with                   new
# -> nothing                            1009
# -> a name of 8 characters             2009
# -> a name of 16 characters            3009
# -> one label                          3009
# -> a gauge                            1009
# -> a histogram                        4011
# -> the mixed batch                    4361
# -> it has 1000 labels, 100 histograms and 50 names of 16 characters or more
```

</details>

Lô 1000 `Sample` rỗng cần 1009 lần: 1000 đối tượng, và 9 lần cho danh sách con trỏ tới chúng, vì danh sách này lớn dần. Lấy các dòng khác trừ đi 1009 thì được chi phí của từng phần trong một `Sample`. Riêng dòng histogram còn dư 2 lần, và đoạn dưới bảng giải thích chúng:

<div align="center">

| Phần được đặt | Số lần `new` | Dành cho |
|:---|---:|:---|
| `gauge` | 0 | Số nằm ngay trong đối tượng `Sample` |
| `name` tới 15 ký tự | 1 | Một `std::string` |
| `name` từ 16 ký tự | 2 | Một `std::string`, và vùng nhớ chứa ký tự |
| Một nhãn | 2 | Bảng băm của map, và một node |
| Histogram | 3 | Đối tượng `Histogram`, và hai mảng `bounds`, `counts` |

</div>

Lô hỗn hợp có 1000 tên, trong đó 50 tên dài, cùng 1000 nhãn và 100 histogram. Tổng là $1009 + 1000 + 50 + 2 \cdot 1000 + 3 \cdot 100 + 2 = 4361$. Hai lần cuối thuộc về histogram cuối cùng của lô. Với một danh sách varint dài từ 16 byte, thư viện đếm trước số phần tử rồi cấp phát mảng một lần ([parse_context.h dòng 1589-1593](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/parse_context.h#L1589-L1593)). Phần nằm trong 16 byte cuối của dữ liệu thì được thêm từng phần tử một ([dòng 1656-1666](https://github.com/protocolbuffers/protobuf/blob/v37.1/src/google/protobuf/parse_context.h#L1656-L1666)). `counts` của histogram đó nằm ở đúng cuối dữ liệu, nên mảng của nó phải nới ra hai lần. Cùng cách tính, lô histogram cần $1009 + 1000 + 2 \cdot 1000 + 3 \cdot 1000 + 2 = 7011$ lần, đúng như cột `new` ở trên.

**Cách build simdjson.** Bản build ở trên chưa dùng hết tập lệnh của CPU cho simdjson. Build lại với `-march=haswell` chỉ làm đổi thứ hạng ở một chỗ mà hai thư viện vốn gần bằng nhau, là ghi lô hỗn hợp. Dòng `simdjson` ở đầu output cho biết phần nào còn thiếu. Phần tìm token được chọn lúc chạy theo CPU, nên là bản `haswell`, dùng các lệnh AVX2. Phần đọc từng giá trị được chọn lúc compile, nên là bản `fallback`, chạy được trên mọi CPU x86-64 ([ondemand_design.md dòng 303-308](https://github.com/simdjson/simdjson/blob/v5.5.0/doc/ondemand_design.md?plain=1#L303-L308), [dòng 751-757](https://github.com/simdjson/simdjson/blob/v5.5.0/doc/ondemand_design.md?plain=1#L751-L757)). Output dưới đây là của bản build lại:

<details>
<summary>Output</summary>

```bash
sed 's/-O2/-O2 -march=haswell/' bench.sh > bench_avx2.sh
bash bench_avx2.sh
# -> CPU: Intel(R) Core(TM) Ultra 7 165H
# -> simdjson: haswell chosen at run time, haswell at compile time
# -> median, min, max of 11 runs of at least 0.25 s, after a warm-up run
# -> new: calls of operator new in one encode or decode
# ->
# -> batch: decoded objects equal the source, JSON texts are equal
# -> encode            bytes  median us   min to max us   MB/s  x protobuf  new
# -> protobuf          56670         56     56 to    58   1006        1.00  0
# -> nlohmann/json    106849       1158   1123 to  1205     92       20.55  23590
# -> simdjson         106849         59     58 to    60   1811        1.05  0
# -> decode            bytes  median us   min to max us   MB/s  x protobuf  new
# -> protobuf          56670        235    231 to   241    241        1.00  4361
# -> protobuf, arena   56670        132    129 to   137    430        0.56  84
# -> nlohmann/json    106849       1375   1365 to  1414     78        5.86  16848
# -> simdjson         106849        171    168 to   176    627        0.73  2061
# ->
# -> histograms: decoded objects equal the source, JSON texts are equal
# -> encode            bytes  median us   min to max us   MB/s  x protobuf  new
# -> protobuf         143575         85     85 to    87   1686        1.00  0
# -> nlohmann/json    355760       2795   2769 to  2877    127       32.83  44042
# -> simdjson         355760        221    217 to   228   1613        2.59  0
# -> decode            bytes  median us   min to max us   MB/s  x protobuf  new
# -> protobuf         143575        321    318 to   338    448        1.00  7011
# -> protobuf, arena  143575        180    177 to   186    798        0.56  35
# -> nlohmann/json    355760       4007   3978 to  4300     89       12.49  39048
# -> simdjson         355760        474    470 to   498    751        1.48  11011
```

</details>

Với lô hỗn hợp, simdjson cần 1.05 lần thời gian ghi và 0.73 lần thời gian đọc của Protobuf. Với histogram, hai tỉ lệ đó là 2.59 và 1.48.

Trang giới thiệu của Protobuf viết rằng Protobuf nhỏ hơn và nhanh hơn JSON ([overview.md dòng 8-11](https://github.com/protocolbuffers/protocolbuffers.github.io/blob/7ebe57b81235ff57a7eff85c1938666c0f319be2/content/overview.md?plain=1#L8-L11)). Trong lab, "nhỏ hơn" đúng ở mọi dòng. "Nhanh hơn" chỉ đúng khi so với nlohmann/json, khi dữ liệu có nhiều số dài, hoặc khi đọc bằng arena. Các con số này là của ba thư viện, hai bộ dữ liệu và một CPU, và không gồm thời gian nén hay gửi qua mạng.

### 8.3. Chọn định dạng

Bảng dưới đây gom những điểm mà note đã đo hay đã cho thấy. Kích thước và thời gian của Protobuf được lấy làm mốc 1. Tỉ lệ thời gian lấy từ cột `x protobuf` của bản build đầu ở mục 8.2, mà chương trình đo tính trên số chưa làm tròn:

<div align="center">

| Tính chất | Protobuf | JSON | Mục |
|:---|:---|:---|:---|
| Kích thước một lô, chưa nén | 1 | 1.89 tới 2.48 | 8.1 |
| Kích thước một lô, sau gzip | 1 | 1.20 tới 1.22 | 8.1 |
| Thời gian đọc một lô | 1 | 0.74 tới 12.95, tùy thư viện và dữ liệu | 8.2 |
| Thời gian ghi một lô | 1 | 0.93 tới 32.12, tùy thư viện và dữ liệu | 8.2 |
| Đọc khi không có schema | Chỉ có số hiệu và byte | Có tên field và giá trị | 2.4 |
| Phân biệt 0 với chưa đặt | Được, nếu field có explicit presence | Được, key vắng mặt khác với key bằng 0 | 5.1 |
| Đổi tên field | An toàn | Bên đọc cũ không thấy field nữa | 6 |
| Field mà bên đọc không biết | Giữ lại và chuyển tiếp | Tùy chương trình đọc | 4.2 |
| Kiểm hash hay chữ ký trên bản serialize lại | Không được | Chỉ khi hai bên theo cùng một dạng chuẩn tắc, như [RFC 8785](https://www.rfc-editor.org/rfc/rfc8785) | 7.1 |

</div>

Chọn Protobuf khi hai bên dùng chung một schema, và dữ liệu phải đọc được qua nhiều phiên bản của chương trình. Chọn JSON khi người hay chương trình khác phải đọc được dữ liệu mà không có schema, như API công khai hay file cấu hình. Kích thước và thời gian không phải lý do mạnh nhất. Trong lab, gzip xóa phần lớn khác biệt về kích thước, và một thư viện JSON nhanh đọc lô hỗn hợp nhanh hơn Protobuf.

## 9. Ứng dụng trong MDD

Ca dưới đây lấy từ code của MetaDefender Drive (MDD), chép nguyên file vào [`code/mdd/`](code/mdd/). MDD quét file trên một máy tính để tìm malware và lỗ hổng.

**Bài toán.** MDD có phần telemetry, gửi số liệu về hoạt động của nó tới một collector. Khi phần này được bật với các lựa chọn mặc định, MDD gửi một báo cáo sau mỗi lần quét ([ReportPolicy.h L6-L10](code/mdd/mdd-drive-backend/telemetry/ReportPolicy.h#L6-L10)). Báo cáo cho biết đã quét bao nhiêu file, gặp bao nhiêu mối đe dọa, và một file thường mất bao lâu. Collector dùng chung cho nhiều sản phẩm, và được nâng cấp theo lịch riêng. Định dạng của báo cáo phải chịu được ba điều:

- Mỗi sản phẩm có số đo và nhãn riêng, nhưng tất cả đi qua cùng một schema.
- Số đo bằng 0 phải tới nơi, và phải khác với "không đo được".
- Bên gửi và bên nhận có thể dùng hai phiên bản của schema.

**Cách làm.** MDD dùng OTLP, giao thức của OpenTelemetry có message Protobuf (mục 5.5). `Catalog()` khai báo tên, đơn vị và mô tả của từng số đo ([TelemetryWindow.cpp L16-L32](code/mdd/mdd-drive-backend/telemetry/TelemetryWindow.cpp#L16-L32)). `Close()` tạo các điểm đo kèm nhãn ([L120-L164](code/mdd/mdd-drive-backend/telemetry/TelemetryWindow.cpp#L120-L164)). `IdentityAttributes()` tạo các thuộc tính mô tả bên gửi, như phiên bản và hệ điều hành ([TelemetryIdentity.cpp L13-L28](code/mdd/mdd-drive-backend/telemetry/TelemetryIdentity.cpp#L13-L28)). `Send()` đưa cả ba cho class `GaugeReport` ([Telemetry.cpp L55-L97](code/mdd/mdd-drive-backend/telemetry/Telemetry.cpp#L55-L97)), và class này xếp chúng vào cấu trúc dữ liệu của thư viện opentelemetry-cpp ([GaugeReport.cpp L17-L66](code/mdd/mdd-drive-optel-cpp/src/Services/GaugeReport.cpp#L17-L66)). Thư viện đổi cấu trúc đó sang message Protobuf, rồi gửi đi qua gRPC hoặc HTTP ([L68-L89](code/mdd/mdd-drive-optel-cpp/src/Services/GaugeReport.cpp#L68-L89)). Mỗi yêu cầu được giải quyết bằng một cơ chế của note:

<div align="center">

| Yêu cầu | Cơ chế | Mục |
|:---|:---|:---|
| Nhiều sản phẩm, một schema | Tên số đo và nhãn là chuỗi trong dữ liệu, không phải field | 9.2 |
| Số đo bằng 0 phải tới nơi | Giá trị nằm trong một oneof, nên 0 vẫn được ghi | 3.8, 5.5 |
| "Không đo được" khác với 0 | Không gửi điểm đo nào ([TelemetryWindow.cpp L138-L143](code/mdd/mdd-drive-backend/telemetry/TelemetryWindow.cpp#L138-L143)) | 5.1 |
| Hai phiên bản schema | Số hiệu cũ không dùng lại, record lạ không gây lỗi | 4.2, 6.2 |

</div>

### 9.1. Báo cáo của một lần quét

Lab dưới đây dùng đúng class `GaugeReport` của sản phẩm để dựng báo cáo của một lần quét 18250 file. Tên số đo và tên nhãn là của sản phẩm. Danh tính, thời điểm và các con số là giả. Script đầu tiên build opentelemetry-cpp 1.30.0 trên bản Protobuf ở mục 2.2, rồi đếm số thư viện tĩnh đã cài:

<details>
<summary>Code</summary>

```bash
# Builds opentelemetry-cpp 1.30.0 (static) with its OTLP/HTTP exporter into
# ./otel, on top of ./pb. Needs the package libcurl4-openssl-dev.
#   bash build_otel.sh
set -eu
ver=1.30.0
jobs=${JOBS:-4}
src=opentelemetry-cpp-$ver.tar.gz
[ -f "$src" ] || curl -fsSL -o "$src" \
  "https://github.com/open-telemetry/opentelemetry-cpp/archive/refs/tags/v$ver.tar.gz"
sha256sum "$src"
tar xzf "$src"
cmake -S "opentelemetry-cpp-$ver" -B otel-build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_STANDARD=17 -DBUILD_TESTING=OFF -DOTELCPP_WITH_EXAMPLES=OFF \
  -DOTELCPP_WITH_OTLP_HTTP=ON -DCMAKE_PREFIX_PATH="$PWD/pb" \
  -DCMAKE_INSTALL_PREFIX="$PWD/otel" > otel-cmake.log 2>&1
cmake --build otel-build -j "$jobs" > otel-build.log 2>&1
cmake --install otel-build > otel-install.log 2>&1
ls otel/lib | grep -c 'libopentelemetry.*\.a'
```

</details>

<details>
<summary>Output</summary>

```bash
bash build_otel.sh
# -> 85aae7a42d7b71d17e510ddebc85db622d9078cc6d29cf9fb7373014b063859f  opentelemetry-cpp-1.30.0.tar.gz
# -> 32
```

</details>

Các chương trình tiếp theo tải schema của OTLP, dựng báo cáo, rồi đọc nó bằng chương trình ở mục 2.4. Chúng chạy trong thư mục có `pb`, `otel` và bản chép của thư mục `code`:

<details>
<summary>Code (get_otlp.sh)</summary>

```bash
# Downloads the .proto files of OTLP 0.8.0 and 1.11.0 into otlp-0.8.0/ and
# otlp-1.11.0/. Files that are already there are replaced by the same files.
#   bash get_otlp.sh
set -e
site=https://github.com/open-telemetry/opentelemetry-proto/archive/refs/tags
for version in 0.8.0 1.11.0; do
  file=opentelemetry-proto-$version.tar.gz
  curl -fsSL -o "$file" "$site/v$version.tar.gz"
  sha256sum "$file"
  mkdir -p "otlp-$version"
  tar xzf "$file" -C "otlp-$version" --strip-components=1
done
```

</details>

<details>
<summary>Code (scan_report.cpp)</summary>

```cpp
// Builds the report of one finished scan with the product's own GaugeReport class
// and writes the bytes of the OTLP request to a file. The identity is made up.
//   bash report.sh && ./scan_report report.binpb
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "mdd_drive_optel/Services/GaugeReport.h"
#include "opentelemetry/exporters/otlp/otlp_metric_utils.h"
// The generated headers must stand between these two.
#include "opentelemetry/exporters/otlp/protobuf_include_prefix.h"
#include "opentelemetry/proto/collector/metrics/v1/metrics_service.pb.h"
#include "opentelemetry/exporters/otlp/protobuf_include_suffix.h"

using mdd_drive_optel::GaugeDescriptor;
using mdd_drive_optel::GaugePoint;

const std::string version = "4.4.13.5678";

// Who sends the report: the attributes of the resource.
opentelemetry::sdk::resource::ResourceAttributes identity() {
  opentelemetry::sdk::resource::ResourceAttributes attributes;
  attributes.SetAttribute("service.name", "mdd-drive");
  attributes.SetAttribute("deployment_id", "MSCL0123456789abcdef");
  attributes.SetAttribute("instance_id", "MSCL0123456789abcdef");
  attributes.SetAttribute("product_id", "mdd-drive");
  attributes.SetAttribute("version", version);
  attributes.SetAttribute("service.version", version);
  attributes.SetAttribute("os_type", "linux");
  attributes.SetAttribute("os", "Ubuntu 22.04.5 LTS");
  attributes.SetAttribute("total_logical_cpu_count", int64_t{8});
  attributes.SetAttribute("total_memory_in_bytes", int64_t{16777216000});
  attributes.SetAttribute("license_class", "commercial");
  return attributes;
}

// Name, unit, description, and whether the value is a double.
std::vector<GaugeDescriptor> catalog() {
  const std::string volume = "Scan workflow business volume";
  return {
      {"files.scanned.count", "files", volume, false},
      {"threat.detected.count", "files", volume, false},
      {"vulnerability.detected.count", "files", volume, false},
      {"files.blocked.count", "files", volume, false},
      {"files.skipped.count", "files", volume, false},
      {"p50_duration", "ms", "Median per-file scan time in the window", true},
      {"p95_duration", "ms", "95th-percentile per-file scan time in the window", true},
      // These four are off by default, so they get no point below.
      {"cpu_utilization", "1", "Average CPU busy ratio over the window", true},
      {"memory_utilization", "1", "Memory used ratio at the end of the window", true},
      {"data_storage_usage_bytes", "By", "Drive storage used", false},
      {"data_storage_capacity_bytes", "By", "Drive storage total", false},
      {"feature_enabled", "1", "Whether a scan technology is enabled and licensed",
       false},
  };
}

// Metric, labels, value: one scan of 18250 files.
std::vector<GaugePoint> points() {
  const std::vector<std::pair<std::string, std::string>> workflow = {
      {"workflow.name", "scan"},
      {"workflow.outcome", "completed"},
      {"product.version", version},
      {"environment", "prod"},
  };
  return {
      {"files.scanned.count", workflow, 18250},
      {"threat.detected.count", workflow, 2},
      {"vulnerability.detected.count", workflow, 5},
      {"files.blocked.count", workflow, 2},
      {"files.skipped.count", workflow, 11},
      {"p50_duration", {{"function", "scan"}}, 14},
      {"p95_duration", {{"function", "scan"}}, 212},
      {"feature_enabled", {{"feature", "metascan"}}, 1},
      {"feature_enabled", {{"feature", "vulnerability"}}, 1},
      {"feature_enabled", {{"feature", "dlp"}}, 0},
      {"feature_enabled", {{"feature", "coo"}}, 0},
  };
}

opentelemetry::common::SystemTimestamp at(int64_t unix_seconds) {
  return std::chrono::system_clock::time_point(std::chrono::seconds(unix_seconds));
}

int main(int argc, char** argv) {
  if (argc != 2) return 1;
  // The scan began 2026-12-25 02:00:00 UTC and took 412 s.
  const mdd_drive_optel::GaugeReport report(
      identity(), "opswat.metadefender.telemetry", "1.0.0", catalog(), points(),
      at(1798164000), at(1798164412));
  namespace otlp = opentelemetry::exporter::otlp;
  opentelemetry::proto::collector::metrics::v1::ExportMetricsServiceRequest request;
  otlp::OtlpMetricUtils::PopulateRequest(report.Data(), &request);
  const std::string bytes = request.SerializeAsString();
  std::ofstream(argv[1], std::ios::binary) << bytes;
  std::cout << bytes.size() << " bytes\n";
}
```

</details>

<details>
<summary>Code (report.sh)</summary>

```bash
# Builds scan_report from the product's GaugeReport class (code/, the folder next
# to the note), opentelemetry-cpp (./otel) and protobuf (./pb).
#   bash report.sh
set -e
mdd=code/mdd/mdd-drive-optel-cpp
export PKG_CONFIG_PATH=pb/lib/pkgconfig:otel/lib/pkgconfig

# Without the empty OPENTELEMETRY_PROTO_API the generated headers do not compile.
g++ -std=c++17 -O2 -DNDEBUG -Wall -DOPENTELEMETRY_PROTO_API= \
    -I "$mdd/include" -isystem otel/include \
    scan_report.cpp "$mdd/src/Services/GaugeReport.cpp" -o scan_report \
    $(pkg-config --libs opentelemetry_exporter_otlp_http_metric opentelemetry_metrics) \
    $(pkg-config --static --cflags --libs protobuf)
```

</details>

<details>
<summary>Code (request.sh)</summary>

```bash
# Reads or writes an ExportMetricsServiceRequest with the .proto files in DIR.
#   bash request.sh dump DIR FILE      one row per record, by pbdump.py
#   bash request.sh pbdump DIR FILE    text, by pbdump.py
#   bash request.sh protoc DIR FILE    text, by protoc
#   bash request.sh encode DIR FILE    the bytes of such a text, by protoc
set -e
mode=$1 dir=$2 file=$3
service=opentelemetry/proto/collector/metrics/v1/metrics_service.proto
request=opentelemetry.proto.collector.metrics.v1.ExportMetricsServiceRequest

pb/bin/protoc -I "$dir" --include_imports -o "$dir.fds" "$service"
case $mode in
  dump) python3 pbdump.py "$file" "$dir.fds" "$request" ;;
  pbdump) python3 pbdump.py --text "$file" "$dir.fds" "$request" ;;
  protoc) pb/bin/protoc -I "$dir" "$service" --decode="$request" < "$file" ;;
  encode) pb/bin/protoc -I "$dir" "$service" --encode="$request" < "$file" ;;
esac
```

</details>

<details>
<summary>Output</summary>

```bash
bash get_otlp.sh
# -> a75d571534c8973a8057ec4b2fd35d3eac4594a65ea350f58f2bb0831d9465de  opentelemetry-proto-0.8.0.tar.gz
# -> cefb4cf0dee432bdd0eb25af73ed4c996b16e80baea7f98285c413184c1b92ad  opentelemetry-proto-1.11.0.tar.gz
bash report.sh && ./scan_report report.binpb
# -> 2069 bytes
for i in $(seq 20); do ./scan_report again.binpb > /dev/null; sha256sum < again.binpb; done | sort | uniq -c
# ->      20 66c62d4f38debac4c57a740e170eb4f256ca5cf3bf24283fde0012a26cc9bb69  -
cmp report.binpb again.binpb && echo same
# -> same
bash request.sh dump otlp-1.11.0 report.binpb > dump.txt
wc -l < dump.txt
# -> 251
# Without the payload column: header and first attribute, then scope and first metric.
sed -n '1,7p' dump.txt | cut --complement -c54-81
# ->  off  tag               field  wire    len           value
# ->    0  0a                    1  LEN     92 10 = 2066  resource_metrics: repeated ResourceMetrics
# ->    3    0a                  1  LEN     be 03 = 446     resource: Resource
# ->    6      0a                1  LEN     21 = 33           attributes: repeated KeyValue
# ->    8        0a              1  LEN     15 = 21             key: string "telemetry.sdk.version"
# ->   31        12              2  LEN     08 = 8              value: AnyValue
# ->   33          0a            1  LEN     06 = 6                string_value: string "1.30.0"
sed -n '60,90p' dump.txt | cut --complement -c54-81
# ->  452    12                  2  LEN     ce 0c = 1614    scope_metrics: repeated ScopeMetrics
# ->  455      0a                1  LEN     26 = 38           scope: InstrumentationScope
# ->  457        0a              1  LEN     1d = 29             name: string "opswat.metadefender.telemetry"
# ->  488        12              2  LEN     05 = 5              version: string "1.0.0"
# ->  495      12                2  LEN     cf 01 = 207       metrics: repeated Metric
# ->  498        0a              1  LEN     13 = 19             name: string "files.scanned.count"
# ->  519        12              2  LEN     1d = 29             description: string "Scan workflow business volume"
# ->  550        1a              3  LEN     05 = 5              unit: string "files"
# ->  557        2a              5  LEN     91 01 = 145         gauge: Gauge
# ->  560          0a            1  LEN     8e 01 = 142           data_points: repeated NumberDataPoint
# ->  563            11          2  I64                             start_time_unix_nano: fixed64 1798164000000000000
# ->  572            19          3  I64                             time_unix_nano: fixed64 1798164412000000000
# ->  581            31          6  I64                             as_int: sfixed64 18250
# ->  590            3a          7  LEN     15 = 21                 attributes: repeated KeyValue
# ->  592              0a        1  LEN     0b = 11                   key: string "environment"
# ->  605              12        2  LEN     06 = 6                    value: AnyValue
# ->  607                0a      1  LEN     04 = 4                      string_value: string "prod"
# ->  613            3a          7  LEN     20 = 32                 attributes: repeated KeyValue
# ->  615              0a        1  LEN     0f = 15                   key: string "product.version"
# ->  632              12        2  LEN     0d = 13                   value: AnyValue
# ->  634                0a      1  LEN     0b = 11                     string_value: string "4.4.13.5678"
# ->  647            3a          7  LEN     17 = 23                 attributes: repeated KeyValue
# ->  649              0a        1  LEN     0d = 13                   key: string "workflow.name"
# ->  664              12        2  LEN     06 = 6                    value: AnyValue
# ->  666                0a      1  LEN     04 = 4                      string_value: string "scan"
# ->  672            3a          7  LEN     1f = 31                 attributes: repeated KeyValue
# ->  674              0a        1  LEN     10 = 16                   key: string "workflow.outcome"
# ->  692              12        2  LEN     0b = 11                   value: AnyValue
# ->  694                0a      1  LEN     09 = 9                      string_value: string "completed"
# ->  705      12                2  LEN     d1 01 = 209       metrics: repeated Metric
# ->  708        0a              1  LEN     15 = 21             name: string "threat.detected.count"
```

</details>

Báo cáo dài 2069 byte và gồm 250 record, kể cả record nằm trong message lồng. Hai mươi lần chạy cho cùng một hash, vì phần này của schema không có map và các thời điểm là hằng số. Phần đầu của file là `resource`, mô tả bên gửi. Phần còn lại là `scope_metrics`, chứa 8 message `Metric`. Mỗi `Metric` có tên, mô tả, đơn vị và các điểm đo, là những message `NumberDataPoint`. Tổng cộng có 11 điểm đo, và mỗi điểm đo có hai thời điểm, một giá trị và các nhãn. Hai số đếm này nằm ở output của mục 9.2.

### 9.2. Thành phần của báo cáo

Chương trình dưới đây in những record bao quanh một giá trị nhãn, rồi cộng số byte của báo cáo theo từng loại:

<details>
<summary>Code</summary>

```python
"""Shows where the bytes of the scan report go.

  python3 report_bytes.py nest FILE SCHEMA   the messages around one label value
  python3 report_bytes.py sum FILE SCHEMA    bytes by group, repeated strings, gzip
SCHEMA is the FileDescriptorSet that request.sh writes.
"""
import gzip
import sys
from collections import Counter

from pbdump import LEN, load_schema, read_records, read_varint

REQUEST = "opentelemetry.proto.collector.metrics.v1.ExportMetricsServiceRequest"
LABEL_VALUE = "gauge.data_points.attributes.value.string_value"
# Group -> how the path of its fields ends. Every leaf must be in exactly one group.
GROUPS = {
    "metric names": ("metrics.name",),
    "descriptions": ("metrics.description",),
    "units": ("metrics.unit",),
    "label keys": ("data_points.attributes.key",),
    "label values": (LABEL_VALUE,),
    "resource attributes": ("resource.attributes.key",
                            "resource.attributes.value.string_value",
                            "resource.attributes.value.int_value"),
    "scope name, version": ("scope.name", "scope.version"),
    "times": ("time_unix_nano",),
    "data point values": ("as_int", "as_double"),
}

def walk(records, message, schema, parents=()):
    """Yields (path, field, record, enclosing records) for every record."""
    for rec in records:
        fld = message.fields[rec.number]
        chain = parents + ((fld.name, rec),)
        yield ".".join(name for name, _ in chain), fld, rec, chain
        if fld.kind == "message":
            inner = read_records(rec.buf, rec.start, rec.end)
            yield from walk(inner, schema[fld.type_name], schema, chain)

def show_nesting(buf, rows):
    chain = next(chain for name, _, _, chain in rows if name.endswith(LABEL_VALUE))
    print("offset  tag  length bytes  length  payload       record")
    for level, (name, rec) in enumerate(chain):
        tag_end = read_varint(buf, rec.pos, rec.start)[1]
        tag = buf[rec.pos:tag_end].hex(" ")
        length = buf[tag_end:rec.start].hex(" ")
        print(f"{rec.pos:6}  {tag:3}  {length:12}  {rec.end - rec.start:6}"
              f"  {rec.start:4} to {rec.end:4}  {'  ' * level}{name}")

def show_groups(buf, rows):
    count, size = Counter(), Counter()
    for name, fld, rec, _ in rows:
        tag_end = read_varint(buf, rec.pos, rec.start)[1]
        count["tags"] += 1
        size["tags"] += tag_end - rec.pos
        if rec.wire == LEN:
            count["lengths"] += 1
            size["lengths"] += rec.start - tag_end
        if fld.kind != "message":
            group, = [key for key, ends in GROUPS.items() if name.endswith(ends)]
            count[group] += 1
            size[group] += rec.end - rec.start
    print("group                count  bytes  share")
    for group in ("tags", "lengths", *GROUPS):
        print(f"{group:19}  {count[group]:5}  {size[group]:5}"
              f"  {size[group] / len(buf):5.1%}")
    print(f"{'sum':19}  {'':5}  {sum(size.values()):5}   (file: {len(buf)} bytes)")

def show_strings(buf, rows):
    strings = Counter(buf[rec.start:rec.end].decode()
                      for _, fld, rec, _ in rows if fld.kind == "string")
    total = sum(len(text) * n for text, n in strings.items())
    once = sum(map(len, strings))
    print(f"\n{strings.total()} strings, {total} bytes; "
          f"{len(strings)} different ones, {once} bytes")
    print("times  bytes  string")
    by_bytes = sorted(strings.items(), key=lambda item: -len(item[0]) * item[1])
    for text, n in by_bytes[:8]:
        print(f"{n:5}  {len(text) * n:5}  {text}")

def main(mode, file, schema_file):
    with open(file, "rb") as stream:
        buf = stream.read()
    schema = load_schema(schema_file)
    rows = list(walk(read_records(buf, 0, len(buf)), schema[REQUEST], schema))
    if mode == "nest":
        show_nesting(buf, rows)
        return
    show_groups(buf, rows)
    show_strings(buf, rows)
    packed = len(gzip.compress(buf, 6, mtime=0))
    print(f"\ngzip -6: {packed} bytes, {packed / len(buf):.1%} of the file")

main(*sys.argv[1:])
```

</details>

<details>
<summary>Output</summary>

```bash
python3 report_bytes.py nest report.binpb otlp-1.11.0.fds
# -> offset  tag  length bytes  length  payload       record
# ->      0  0a   92 10           2066     3 to 2069  resource_metrics
# ->    452  12   ce 0c           1614   455 to 2069    scope_metrics
# ->    495  12   cf 01            207   498 to  705      metrics
# ->    557  2a   91 01            145   560 to  705        gauge
# ->    560  0a   8e 01            142   563 to  705          data_points
# ->    590  3a   15                21   592 to  613            attributes
# ->    605  12   06                 6   607 to  613              value
# ->    607  0a   04                 4   609 to  613                string_value
python3 report_bytes.py sum report.binpb otlp-1.11.0.fds
# -> group                count  bytes  share
# -> tags                   250    250  12.1%
# -> lengths                215    235  11.4%
# -> metric names             8    145   7.0%
# -> descriptions             8    281  13.6%
# -> units                    8     30   1.4%
# -> label keys              26    319  15.4%
# -> label values            26    175   8.5%
# -> resource attributes     28    336  16.2%
# -> scope name, version      2     34   1.6%
# -> times                   22    176   8.5%
# -> data point values       11     88   4.3%
# -> sum                          2069   (file: 2069 bytes)
# ->
# -> 104 strings, 1314 bytes; 53 different ones, 756 bytes
# -> times  bytes  string
# ->     5    145  Scan workflow business volume
# ->     5     80  workflow.outcome
# ->     7     77  4.4.13.5678
# ->     5     75  product.version
# ->     5     65  workflow.name
# ->     5     55  environment
# ->     1     49  Whether a scan technology is enabled and licensed
# ->     1     48  95th-percentile per-file scan time in the window
# ->
# -> gzip -6: 744 bytes, 36.0% of the file
```

</details>

Hình dưới đây vẽ phần đầu của output, từ cả file tới chuỗi `prod` trong nhãn đầu tiên:

<p align="center">
  <img src="images/report_nesting.svg" alt="Tám độ dài lồng nhau quanh chuỗi prod, vẽ theo ba tỉ lệ">
</p>

Độ dài 2066 ở đầu file bao trọn bảy độ dài còn lại. Thêm một ký tự vào `prod` thì cả tám độ dài phải tăng. Class C++ ghi từ đầu tới cuối với độ dài ngắn nhất, nên phải biết kích thước của cả tám tầng trước khi ghi. Đó là việc của lượt tính kích thước ở mục 7.2.

Phần sau của output cho biết 2069 byte đó là gì. Bảng dưới đây gộp các dòng của nó thành sáu nhóm:

<div align="center">

| Nhóm | Byte | Tỉ lệ |
|:---|---:|---:|
| Tên và giá trị của nhãn | 494 | 23.9% |
| Tag và độ dài | 485 | 23.4% |
| Tên, mô tả và đơn vị của `Metric` | 456 | 22.0% |
| Thông tin về bên gửi | 370 | 17.9% |
| Thời điểm | 176 | 8.5% |
| Giá trị của điểm đo | 88 | 4.3% |

</div>

Giá trị của các điểm đo chỉ chiếm 4.3% báo cáo. OTLP là schema chung cho mọi sản phẩm, nên tên `Metric` và tên nhãn là chuỗi trong dữ liệu, không phải field của schema. Chúng lặp lại ở từng điểm đo, giống như tên field trong JSON (mục 8.1). Báo cáo có 104 chuỗi dài 1314 byte, nhưng chỉ 53 chuỗi khác nhau, dài 756 byte. gzip tìm ra phần lặp lại, và báo cáo còn 744 byte, tức 36%.

Cấu trúc của một nhãn cũng có giá. Mỗi nhãn gồm bốn record: `attributes` chứa `key` và `value`, còn `value` chứa `string_value`. Mỗi record có một byte tag và một byte độ dài, tổng cộng 8 byte.

### 9.3. Thời điểm kiểu fixed64

OTLP khai báo các thời điểm là `fixed64`, tính bằng nano giây từ 1970 ([metrics.proto dòng 395-406](https://github.com/open-telemetry/opentelemetry-proto/blob/v1.11.0/opentelemetry/proto/metrics/v1/metrics.proto#L395-L406)). Lab dưới đây đổi chúng sang `uint64`, ghi lại cùng báo cáo, rồi so kích thước:

<details>
<summary>Output</summary>

```bash
bash request.sh protoc otlp-1.11.0 report.binpb > new.txt
# The same schema, but with uint64 times.
mkdir -p otlp-varint && cp -r otlp-1.11.0/opentelemetry otlp-varint/
sed -i -E 's/fixed64 ((start_)?time_unix_nano)/uint64 \1/' otlp-varint/opentelemetry/proto/metrics/v1/metrics.proto
bash request.sh encode otlp-1.11.0 new.txt > fixed.binpb
bash request.sh encode otlp-varint new.txt > varint.binpb
cmp report.binpb fixed.binpb && echo same
# -> same
wc -c fixed.binpb varint.binpb | head -2
# -> 2069 fixed.binpb
# -> 2091 varint.binpb
bash request.sh dump otlp-varint varint.binpb > varint_dump.txt
grep -m1 ' time_unix_nano' dump.txt | tr -s ' '
# ->  572 19 3 I64 00 58 02 71 01 5d f4 18 time_unix_nano: fixed64 1798164412000000000
grep -m1 ' time_unix_nano' varint_dump.txt | tr -s ' '
# ->  573 18 3 VARINT 80 b0 89 88 97 a0 97 fa 18 time_unix_nano: uint64 1798164412000000000
grep -c 'time_unix_nano' dump.txt
# -> 22
python3 -c 'print((1798164412000000000).bit_length(), "bits")'
# -> 61 bits
# The last day whose nanoseconds still fit into 56 bits, 8 varint bytes.
date -u -d @$((2**56 / 10**9)) +%F
# -> 1972-04-13
```

</details>

Báo cáo có 22 thời điểm, và bản dùng varint dài hơn đúng 22 byte. Số nano giây hiện nay cần 61 bit, nên varint tốn 9 byte, hơn `fixed64` một byte. Varint 8 byte chứa 56 bit, và chỉ đủ tới ngày 1972-04-13.

`fixed64` không lợi trong mọi trường hợp. Số đếm nằm trong `as_int` kiểu `sfixed64`, nên 2 mối đe dọa cũng chiếm 8 byte, trong khi varint chỉ cần một byte. Comment trong schema không nêu vì sao OTLP chọn hai kiểu này, nên các con số trên chỉ là kết quả đo. Cùng schema đó có một chỗ chọn varint và nói rõ lý do: `bucket_counts` của exponential histogram được dự kiến có nhiều số 0, nên có kiểu `uint64` ([dòng 604-608](https://github.com/open-telemetry/opentelemetry-proto/blob/v1.11.0/opentelemetry/proto/metrics/v1/metrics.proto#L604-L608)).

### 9.4. Collector dùng schema cũ

Giả sử collector còn dùng schema OTLP 0.8.0. Ở bản đó, nhãn của điểm đo nằm ở field 1, `labels`. Bản 0.9.0 thêm field 7, `attributes`, để thay thế ([CHANGELOG.md dòng 390](https://github.com/open-telemetry/opentelemetry-proto/blob/v1.11.0/CHANGELOG.md?plain=1#L390)). Bản 0.12.0 bỏ `labels` ([dòng 353](https://github.com/open-telemetry/opentelemetry-proto/blob/v1.11.0/CHANGELOG.md?plain=1#L353)). Lab dưới đây đọc cùng 2069 byte bằng schema 0.8.0 và bằng schema 1.11.0, bản mà opentelemetry-cpp 1.30.0 dùng ([third_party_release dòng 26](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/third_party_release#L26)):

<details>
<summary>Output</summary>

```bash
sed -n '354,356p;370p;376p;380,383p' otlp-0.8.0/opentelemetry/proto/metrics/v1/metrics.proto
# -> message NumberDataPoint {
# ->   // The set of labels that uniquely identify this timeseries.
# ->   repeated opentelemetry.proto.common.v1.StringKeyValue labels = 1;
# ->   fixed64 start_time_unix_nano = 2;
# ->   fixed64 time_unix_nano = 3;
# ->   oneof value {
# ->     double as_double = 4;
# ->     sfixed64 as_int = 6;
# ->   }
sed -n '385,386p;393p;400p;406p;410,413p' otlp-1.11.0/opentelemetry/proto/metrics/v1/metrics.proto
# -> message NumberDataPoint {
# ->   reserved 1;
# ->   repeated opentelemetry.proto.common.v1.KeyValue attributes = 7;
# ->   fixed64 start_time_unix_nano = 2;
# ->   fixed64 time_unix_nano = 3;
# ->   oneof value {
# ->     double as_double = 4;
# ->     sfixed64 as_int = 6;
# ->   }
bash request.sh protoc otlp-0.8.0 report.binpb > old.txt; echo "exit status $?"
# -> exit status 0
bash request.sh pbdump otlp-0.8.0 report.binpb | cmp - old.txt && echo same
# -> same
bash request.sh pbdump otlp-1.11.0 report.binpb | cmp - new.txt && echo same
# -> same
# The first data point: left 1.11.0, right 0.8.0.
for v in new old; do sed -n '/data_points/,/^        }/p; /^        }/q' $v.txt | cut -c9- > $v.point.txt; done
diff -y -t -W 96 new.point.txt old.point.txt
# -> data_points {                                     data_points {
# ->   start_time_unix_nano: 1798164000000000000         start_time_unix_nano: 1798164000000000000
# ->   time_unix_nano: 1798164412000000000               time_unix_nano: 1798164412000000000
# ->   as_int: 18250                                     as_int: 18250
# ->   attributes {                                 |    7 {
# ->     key: "environment"                         |      1: "environment"
# ->     value {                                    |      2 {
# ->       string_value: "prod"                     |        1: "prod"
# ->     }                                                 }
# ->   }                                                 }
# ->   attributes {                                 |    7 {
# ->     key: "product.version"                     |      1: "product.version"
# ->     value {                                    |      2 {
# ->       string_value: "4.4.13.5678"              |        1: "4.4.13.5678"
# ->     }                                                 }
# ->   }                                                 }
# ->   attributes {                                 |    7 {
# ->     key: "workflow.name"                       |      1: "workflow.name"
# ->     value {                                    |      2 {
# ->       string_value: "scan"                     |        1: "scan"
# ->     }                                                 }
# ->   }                                                 }
# ->   attributes {                                 |    7 {
# ->     key: "workflow.outcome"                    |      1: "workflow.outcome"
# ->     value {                                    |      2 {
# ->       string_value: "completed"                |        1: "completed"
# ->     }                                                 }
# ->   }                                                 }
# -> }                                                 }
# Data points, values, labels, unknown fields.
grep -c 'data_points {' new.txt old.txt
# -> new.txt:11
# -> old.txt:11
grep -c 'as_int:\|as_double:' new.txt old.txt
# -> new.txt:11
# -> old.txt:11
grep -c '^          \(attributes\|labels\) {' new.txt old.txt
# -> new.txt:26
# -> old.txt:0
grep -c '^          7 {' new.txt old.txt
# -> new.txt:0
# -> old.txt:26
# The attributes of the resource.
grep -c '^    attributes {' new.txt old.txt
# -> new.txt:14
# -> old.txt:14
# The values of feature_enabled in the text of the old schema.
echo $(sed -n '/"feature_enabled"/,$p' old.txt | grep as_int)
# -> as_int: 1 as_int: 1 as_int: 0 as_int: 0
# The renamed field.
grep -n '_metrics = 2;' otlp-0.8.0/opentelemetry/proto/metrics/v1/metrics.proto
# -> 34:  repeated InstrumentationLibraryMetrics instrumentation_library_metrics = 2;
grep -n '_metrics = 2;' otlp-1.11.0/opentelemetry/proto/metrics/v1/metrics.proto
# -> 74:  repeated ScopeMetrics scope_metrics = 2;
grep -n 'scope\|instrumentation_library' new.txt old.txt
# -> new.txt:88:  scope_metrics {
# -> new.txt:89:    scope {
# -> old.txt:88:  instrumentation_library_metrics {
# -> old.txt:89:    instrumentation_library {
grep '^ *452 ' dump.txt | tr -s ' '
# ->  452 12 2 LEN ce 0c = 1614 scope_metrics: repeated ScopeMetrics
bash request.sh dump otlp-0.8.0 report.binpb > old_dump.txt
grep '^ *452 ' old_dump.txt | tr -s ' '
# ->  452 12 2 LEN ce 0c = 1614 instrumentation_library_metrics: repeated InstrumentationLibraryMetrics
grep -ao 'scopeMetrics\|instrumentationLibraryMetrics' otlp-1.11.0.fds otlp-0.8.0.fds
# -> otlp-1.11.0.fds:scopeMetrics
# -> otlp-0.8.0.fds:instrumentationLibraryMetrics
# What a reader can check: records that its schema does not know.
grep -c unknown dump.txt old_dump.txt
# -> dump.txt:0
# -> old_dump.txt:26
```

</details>

<div align="center">

| Phần của báo cáo | Schema 1.11.0 | Schema 0.8.0 |
|:---|---:|---:|
| Điểm đo | 11 | 11 |
| Giá trị của điểm đo | 11 | 11 |
| Nhãn của điểm đo | 26 | 0 |
| Thuộc tính của bên gửi | 14 | 14 |
| Unknown field | 0 | 26 |

</div>

Việc đọc thành công, với exit status 0 và không có cảnh báo nào. Mọi giá trị tới nơi, kể cả hai giá trị 0 của `feature_enabled`. Nhưng collector mất cả 26 nhãn. Nó thấy 18250 file đã quét mà không biết lần quét kết thúc thế nào. Bốn điểm của `feature_enabled` tới nơi là 1, 1, 0, 0, không kèm tên tính năng.

OTLP đã theo đúng các quy tắc ở mục 6: nhãn kiểu mới có số hiệu mới, và schema 1.11.0 giữ số 1 bằng `reserved`. Nhờ vậy không byte nào bị hiểu sai. Nhưng dữ liệu mới vẫn mất với bên đọc cũ, và không bên nào được báo. Khi thêm một field mà bên đọc cần tới thì nên nâng cấp bên đọc trước, bên ghi sau.

Dấu vết duy nhất của việc mất nhãn là 26 unknown field. Chúng nằm trong các điểm đo, không nằm ở message ngoài cùng, nên phải đếm trong mọi message lồng nhau, như ở mục 4.4.

Cùng output cho thấy một thay đổi vô hại. Field 2 của `ResourceMetrics` đổi tên từ `instrumentation_library_metrics` thành `scope_metrics`, còn byte ở offset 452 vẫn là `12 ce 0c`. Với JSON thì đổi tên như vậy làm bên đọc cũ không tìm thấy các số đo nữa.

MDD gửi message này bằng gRPC hoặc bằng một request HTTP. Phần gRPC ở [note gRPC mục 8](../grpc.md#8-ứng-dụng-trong-mdd).

## 10. Sai lầm thường gặp

1. **Coi `true` từ hàm parse là bằng chứng dữ liệu đúng.** Record có số hiệu lạ hay sai wire type chỉ thành unknown field, và parse vẫn trả về `true` (mục 4.2, 4.4). Trong 328 lần lật một bit của một message 41 byte, 245 lần parse thành công với nội dung khác (mục 4.5). Số unknown field lớn hơn 0 cho biết hai bên lệch schema, nhưng bằng 0 thì chưa chứng minh được hai bên khớp nhau. Muốn phát hiện byte hỏng thì cần checksum hay TLS ở lớp ngoài.
2. **Đặt dữ liệu không phải UTF-8 vào field `string`.** Khi ghi, class C++ chỉ in một dòng log và vẫn trả về `true`. Khi đọc, nó từ chối cả message (mục 4.5). Lỗi vì vậy hiện ra ở bên nhận, không ở chương trình gây ra nó. Tên file trên Linux có thể không phải UTF-8, nên khai báo nó là `bytes`.
3. **Dùng lại số hiệu của một field đã xóa.** Byte không mang tên field, nên wire format không phát hiện được việc này. Trong lab, `unit` = `UNIT_CELSIUS` được đọc thành `retries` = 3 mà không có lỗi nào (mục 6.2). Khi xóa field thì giữ lại số hiệu và tên của nó bằng `reserved` (mục 6.1).
4. **Đổi kiểu field vì hai kiểu có cùng wire type.** Parse vẫn thành công, nhưng giá trị có thể khác. Số 2 ghi bằng `int32` đọc ra 1 với `sint32`, và 4294967296 ghi bằng `int64` đọc ra 0 với `int32` (mục 6.3). Nếu không quản được việc cập nhật ở các bên khác thì thêm một field mới với số hiệu mới.
5. **Cho giá trị 0 một ý nghĩa trong field proto3 không có `optional`.** Class không ghi record nào cho giá trị 0, nên bên đọc không phân biệt được 0 với chưa đặt. Lệnh `enabled = false` ở mục 5.2 dài 0 byte, và cảnh báo vẫn bật. Số đo bằng 0 ghi theo OTLP 0.7.0 tới bên đọc 0.8.0 thành một điểm đo không có giá trị (mục 5.5).
6. **Dùng `int32` hay `int64` cho field hay có giá trị âm.** Mỗi số âm khi đó chiếm 10 byte. Với `sint32` hay `sint64`, -1 chiếm một byte (mục 3.3). Phải chọn trước khi field được dùng, vì đổi `int` sang `sint` về sau làm sai các giá trị đã ghi.
7. **Ghi nối nhiều message mà không ghi độ dài.** Message không có dấu kết thúc, nên bên đọc gộp chúng thành một message và không báo lỗi. Ở mục 4.3, độ dài hàng đợi nhận đơn vị và nhãn của số đo nhiệt độ đứng trước nó. Phải ghi độ dài trước mỗi message (mục 7.4).
8. **Serialize lại rồi mới băm hay kiểm chữ ký.** Một `Sample` có 8 nhãn cho ra 200 chuỗi byte khác nhau ở 200 process (mục 7.1). Chế độ deterministic chỉ hứa cùng byte cho cùng một file thực thi (executable), và không sắp lại unknown field. Hãy băm, ký và kiểm trên đúng các byte được gửi đi.
9. **Chép từng field trong một chương trình trung gian.** Unknown field không được chép theo, và không có cảnh báo nào. Ở mục 4.2, message 43 byte chỉ còn 28 byte vì mất `labels` và `unit`. Chuyển qua JSON cũng làm mất như vậy. Hãy sửa thẳng trên đối tượng đã parse, hoặc chép cả đối tượng.
10. **Dùng tiếp đối tượng sau khi parse thất bại.** Đối tượng còn giữ những field đọc được trước chỗ lỗi. `MergeFromString` không xóa chúng, nên message kế tiếp bị trộn với dữ liệu cũ, và hàm vẫn trả về `true` (mục 4.5). Hãy bỏ đối tượng đó, hoặc gọi `Clear()`.
11. **Đổi giá trị mặc định của một field đang dùng.** Giá trị mặc định nằm trong schema của bên đọc, không nằm trong byte. Cùng sáu byte, một bên đọc ra cổng 4317 và bên kia đọc ra 4318 (mục 5.4).
12. **Sửa message trong lúc một thread khác đang serialize nó.** Class C++ tính các độ dài ở lượt đầu, rồi dùng chúng ở lượt ghi. Khi message đổi giữa hai lượt, `SerializeToCodedStream` dừng cả process, còn `SerializeToZeroCopyStream` trả về `true` kèm 71 byte sai (mục 7.2).
13. **Dùng `SerializeAsString` cho message có thể rất lớn.** Với message từ $2^{31}$ byte trở lên, hàm trả về chuỗi rỗng, và chuỗi rỗng cũng là kết quả đúng của một message rỗng (mục 4.6). Hãy dùng `SerializeToString` và kiểm giá trị trả về.
14. **Viết `switch` trên enum mà không có nhánh `default`.** Enum mở giữ cả những số mà schema của bên đọc không có, như số 7 trong field `unit` ở mục 6.4. Enum đóng thì chuyển số đó sang unknown field. Bên đọc thấy field chưa đặt, và danh sách `0 7 1 7` được ghi lại thành `0 1 7 7`.
15. **Tin rằng Protobuf lúc nào cũng nhỏ hơn nhiều và nhanh hơn JSON.** Sau gzip, lô số đo hỗn hợp chỉ còn chênh 1.22 lần (mục 8.1). simdjson đọc lô đó trong 170 µs, còn Protobuf cần 230 µs khi không dùng arena (mục 8.2). Kết quả tùy vào thư viện, dữ liệu và cách cấp phát bộ nhớ, nên phải đo trên dữ liệu của mình.
16. **Nâng cấp bên ghi trước bên đọc.** Khi schema có thêm một field mà bên đọc cần tới, bên đọc cũ coi field đó là unknown field và chạy tiếp. Collector dùng schema OTLP 0.8.0 ở mục 9.4 đọc báo cáo mới với exit status 0, nhưng mất cả 26 nhãn.

## 11. Tóm tắt nhanh (cheat sheet)

Bảng dưới đây tóm tắt sáu wire type, mỗi loại kèm một record trong output của các lab. Tag là số hiệu field nhân 8 cộng wire type (mục 3.1).

<div align="center">

| Wire type | Tên | Phần sau tag | Ví dụ | Mục |
|:---|:---|:---|:---|:---|
| 0 | VARINT | 1 tới 10 byte, mỗi byte 7 bit, nhóm thấp đứng trước | `20 03`: field 4, giá trị 3 | 3.2, 3.3 |
| 1 | I64 | 8 byte little-endian | `29 00 00 00 00 00 c0 44 40`: field 5, `double` 41.5 | 3.4 |
| 2 | LEN | Độ dài dạng varint, rồi đúng từng ấy byte | `12 03 77 65 62`: field 2, chuỗi `web` | 3.5 tới 3.7 |
| 3, 4 | SGROUP, EGROUP | Các record nằm giữa hai tag cùng số hiệu | `13 0a 02 68 69 14`: field 2, chứa một record | 3.9 |
| 5 | I32 | 4 byte little-endian | `5d 00 00 26 42`: field 11, `float` 41.5 | 3.4 |

</div>

Bảng dưới đây giúp chọn kiểu số. Số byte không kể tag.

<div align="center">

| Giá trị thường gặp | Kiểu | Số byte | Mục |
|:---|:---|:---|:---|
| Nhỏ và không âm | `int32`, `int64`, `uint32`, `uint64` | 1 khi dưới 128, tối đa 4 khi dưới $2^{28}$ | 3.2 |
| Hay âm, trị tuyệt đối nhỏ | `sint32`, `sint64` | 1 cho -1, thay vì 10 | 3.3 |
| Số 32 bit, thường từ $2^{28}$ trở lên | `fixed32`, `sfixed32` | 4 | 3.4 |
| Số 64 bit, thường từ $2^{56}$ trở lên | `fixed64`, `sfixed64` | 8 | 3.4, 9.3 |
| Số thực | `float`, `double` | 4, 8 | 3.4 |

</div>

Bảng dưới đây cho biết thư viện C++ làm gì với những byte khác với schema của nó, hoặc sai định dạng.

<div align="center">

| Byte nhận được | Kết quả | Parse trả về | Mục |
|:---|:---|:---:|:---|
| Số hiệu không có trong schema | Unknown field, được ghi lại sau các field đã biết | `true` | 4.2 |
| Wire type không hợp với kiểu | Unknown field, field coi như chưa đặt | `true` | 4.4 |
| Một field đơn xuất hiện nhiều lần | Giữ giá trị sau cùng, message lồng thì gộp lại | `true` | 4.3 |
| Thiếu một field | Giá trị mặc định trong schema của bên đọc | `true` | 5.4 |
| 0 byte, hoặc bị cắt đúng giữa hai record | Message hợp lệ, phần còn lại chưa đặt | `true` | 4.3, 4.5 |
| Giá trị enum lạ | Enum mở giữ số đó. Enum đóng đưa nó vào unknown field, với map thì đưa cả entry | `true` | 6.4 |
| Thiếu byte (kể cả trong record lạ), varint quá dài, số hiệu 0, wire type 6 hay 7, group đóng sai | Nội dung của đối tượng không xác định | `false` | 4.5 |
| `string` không phải UTF-8, trừ schema proto2 | Như trên, kèm một dòng log | `false` | 2.3, 4.5 |
| Thiếu một field `required` của proto2 | Như trên, dòng log nêu tên field | `false` | 6.1 |
| Message lồng quá 100 tầng | Như trên, không có log | `false` | 4.6 |

</div>

Bảng dưới đây cho biết giá trị 0 có được ghi hay không, tùy cách khai báo field.

<div align="center">

| Field | Đặt 0 rồi serialize | Hàm `has_` | Mục |
|:---|:---|:---|:---|
| Field đơn của proto3, không có `optional` | Không ghi gì | Không có | 5.1 |
| Field đơn của proto2, của edition, hoặc của proto3 có `optional` | Ghi một record | Có | 5.1 |
| Member của oneof | Ghi một record | Có | 3.8 |
| Message lồng rỗng | Ghi tag và độ dài 0 | Có | 5.5 |
| Danh sách và map rỗng | Không ghi gì | Không có | 3.6, 5.1 |

</div>

Bảng dưới đây gom các quy tắc khi đổi schema.

<div align="center">

| Việc cần làm | Cách làm | Mục |
|:---|:---|:---|
| Thêm field | Lấy số hiệu chưa từng dùng. Bên đọc cần field đó thì nâng cấp bên đọc trước | 6.1, 9.4 |
| Xóa field | Giữ số hiệu và tên bằng `reserved` | 6.1 |
| Đổi tên field | An toàn với dạng nhị phân, không an toàn với JSON và text format | 6 |
| Đổi kiểu field | Thêm field mới. Chỉ đổi tại chỗ khi cập nhật được schema ở mọi bên trước | 6.3 |
| Thêm giá trị enum | Bên đọc cần có nhánh `default` | 6.4 |
| Thêm `optional` cho field proto3 | Không làm hỏng các byte đã ghi | 5.1 |

</div>

Bảng dưới đây gom các hàm C++ mà note đã dùng, và điều cần nhớ về mỗi hàm.

<div align="center">

| Việc | Hàm | Điều cần nhớ | Mục |
|:---|:---|:---|:---|
| Parse một message | `ParseFromString` | Xóa đối tượng trước khi đọc. `false` không kèm lý do | 4.5 |
| Gộp vào đối tượng có sẵn | `MergeFromString` | Không xóa gì trước khi đọc | 4.5, 5.2 |
| Serialize | `SerializeToString` | Kiểm giá trị trả về. `true` không bảo đảm chuỗi là UTF-8, hay field `required` đã đủ | 4.5, 4.6, 6.1 |
| Kiểm field `required` trước khi gửi | `IsInitialized` | Bản release của thư viện không tự kiểm khi serialize | 6.1 |
| Serialize và so số byte của hai lượt | `SerializeToCodedStream` | Hai lượt lệch nhau thì process bị dừng | 7.2 |
| Ghi nhiều message vào một luồng | `SerializeDelimitedToOstream` | Ghi độ dài trước mỗi message | 7.4 |
| Đọc luồng đó | `ParseDelimitedFromZeroCopyStream` | Gộp vào đối tượng được truyền vào. Xem `clean_eof` khi hàm trả về `false` | 7.4 |
| So hai message | `MessageDifferencer::Equals` | So nội dung, không so byte | 7.1 |
| Đổi giới hạn số tầng | `SetRecursionLimit` | Dùng với `CodedInputStream` và `ParseFromCodedStream` | 4.6 |

</div>

Bảng dưới đây gom các lệnh để xem một file message. `x.proto` là schema, và `TYPE` là tên đầy đủ của kiểu message, như `metrics.Sample`.

<div align="center">

| Lệnh | Kết quả | Mục |
|:---|:---|:---|
| `protoc --decode_raw < FILE` | Số hiệu và giá trị. Chuỗi có thể bị đoán nhầm thành message | 2.4, 3.5 |
| `protoc --decode=TYPE x.proto < FILE` | Tên field và giá trị | 2.4 |
| `protoc --encode=TYPE x.proto < TEXT` | Byte của một message viết dạng text format | 6.1 |
| `protoc -o x.desc --include_imports x.proto` | Schema ở dạng `FileDescriptorSet` | 2.4 |
| `pbdump.py FILE x.desc TYPE` | Mỗi record một dòng, kèm offset, tới offset của lỗi | 2.4, 4.5 |

</div>

- Message là một dãy record, mỗi record gồm tag và giá trị. Message không mang tên field, độ dài của chính nó, dấu kết thúc hay checksum.
- Số hiệu là định danh của field trong byte. Đã dùng thì không đổi, và xóa field rồi cũng không dùng lại. Số hiệu 1 tới 15 chỉ tốn một byte tag.
- Record không khớp schema không gây lỗi parse, mà thành unknown field. Số unknown field lớn hơn 0 cho biết hai bên lệch schema, còn bằng 0 thì chưa chứng minh được hai bên khớp nhau.
- Field mà giá trị 0 có ý nghĩa cần explicit presence. Trong proto3 thì thêm `optional`.
- Nối byte của hai message là gộp chúng thành một. Muốn giữ riêng từng message thì ghi độ dài trước mỗi message.
- Cùng một nội dung có thể cho nhiều chuỗi byte khác nhau. Băm và ký trên đúng các byte được gửi đi.

## 12. Nguồn tham khảo

- Google, *Protocol Buffers Documentation*, 2026, mã nguồn của trang [protobuf.dev](https://protobuf.dev/) tại commit [7ebe57b8](https://github.com/protocolbuffers/protocolbuffers.github.io/tree/7ebe57b81235ff57a7eff85c1938666c0f319be2/content). Các trang được dùng:
  - [Encoding](https://protobuf.dev/programming-guides/encoding/): wire format, từ record tới group, và quy tắc gộp field lặp lại.
  - [Language Guide (editions)](https://protobuf.dev/programming-guides/editions/): số hiệu field, kiểu số, unknown field, oneof, map, extension, và các thay đổi schema.
  - [Language Guide (proto 2)](https://protobuf.dev/programming-guides/proto2/): field `required` và option tự định nghĩa.
  - [Field Presence](https://protobuf.dev/programming-guides/field_presence/) và [Implicit Presence](https://protobuf.dev/design-decisions/implicit-presence/): hai kiểu presence, và ý kiến của nhóm phát triển về implicit presence.
  - [Enum Behavior](https://protobuf.dev/programming-guides/enum/): enum mở và đóng.
  - [Proto Serialization Is Not Canonical](https://protobuf.dev/programming-guides/serialization-not-canonical/): vì sao không nên dựa vào byte đã serialize.
  - [Techniques](https://protobuf.dev/programming-guides/techniques/): nhiều message trong một luồng, message lớn, schema dạng `FileDescriptorSet`.
  - [Proto Limits](https://protobuf.dev/programming-guides/proto-limits/), [Proto Best Practices](https://protobuf.dev/best-practices/dos-donts/) và [Style Guide](https://protobuf.dev/programming-guides/style/).
  - [History](https://protobuf.dev/history/), [Overview](https://protobuf.dev/overview/), [Version Support](https://protobuf.dev/support/version-support/), [Cross-Version Runtime Guarantee](https://protobuf.dev/support/cross-version-runtime-guarantee/) và [Feature Settings for Editions](https://protobuf.dev/editions/features/).
  - [ProtoJSON Format](https://protobuf.dev/programming-guides/json/), [C++ Generated Code Guide](https://protobuf.dev/reference/cpp/cpp-generated/) và [C++ Arena Allocation Guide](https://protobuf.dev/reference/cpp/arenas/).
- Google, *Protocol Buffers*, bản 37.1, 2026, mã nguồn tại tag [v37.1](https://github.com/protocolbuffers/protobuf/tree/v37.1/src/google/protobuf). Phần dùng: vòng lặp parse trong `parse_context.h`, `parse_context.cc` và `generated_message_tctable_lite.cc`, các hàm serialize và giới hạn 2 GiB trong `message_lite.h` và `message_lite.cc`, thứ tự duyệt map trong `map.h`, chế độ deterministic và giới hạn số tầng trong `io/coded_stream.h`, luồng nhiều message trong `util/delimited_message_util.h`, phép kiểm UTF-8 trong `wire_format_lite.cc`, extension trong `extension_set.cc`, và phép kiểm edition trong `feature_resolver.cc`. Edition mới nhất của bản 35.1 lấy từ `compiler/code_generator.h` tại commit [35cd01f9](https://github.com/protocolbuffers/protobuf/tree/35cd01f9fe9afbeea38cc7b979a3b6bfcde82c03).
- Google, *Protocol Buffers v3.5.0*, ghi chú phát hành, 2017, về việc proto3 giữ unknown field. [github.com](https://github.com/protocolbuffers/protobuf/releases/tag/v3.5.0)
- Google, *Protocol Buffers v27.0*, *v32.0* và *v36.0*, trang phát hành, 2024 tới 2026, về ngày phát hành của ba edition. [27.0](https://github.com/protocolbuffers/protobuf/releases/tag/v27.0), [32.0](https://github.com/protocolbuffers/protobuf/releases/tag/v32.0), [36.0](https://github.com/protocolbuffers/protobuf/releases/tag/v36.0)
- OpenTelemetry, *opentelemetry-proto*, schema của OTLP. Bản [0.7.0](https://github.com/open-telemetry/opentelemetry-proto/tree/v0.7.0) và [0.8.0](https://github.com/open-telemetry/opentelemetry-proto/tree/v0.8.0), 2021, và bản [1.11.0](https://github.com/open-telemetry/opentelemetry-proto/tree/v1.11.0), 2026. Phần dùng: `opentelemetry/proto/metrics/v1/metrics.proto` và `CHANGELOG.md`.
- OpenTelemetry, *opentelemetry-cpp*, bản 1.30.0, 2026, thư viện tạo báo cáo trong lab ở mục 9. File `third_party_release` cho biết bản schema mà nó dùng. [github.com](https://github.com/open-telemetry/opentelemetry-cpp/tree/v1.30.0)
- Google, *Perfetto*, bản 60.0, 2026, mã nguồn tại tag [v60.0](https://github.com/google/perfetto/tree/v60.0). Phần dùng: `docs/design-docs/protozero.md`, `src/protozero/message.cc` và `protos/perfetto/trace/trace.proto`, về cách ghi độ dài sau nội dung; `src/tracing/core/trace_packet.cc` và `src/tracing/service/tracing_service_impl.cc`, về những phần do tiến trình thu trace ghi.
- gRPC Authors, *gRPC over HTTP2*, trong mã nguồn gRPC 1.86.1, 2026, về tiền tố 5 byte của mỗi message. [github.com](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md)
- Linux kernel, *tài liệu v6.8*, 2024: [*ext4 General Information*](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst), phần tìm tên file không phân biệt hoa thường, về tên file là một dãy byte.
- P. Deutsch, RFC 1951, *DEFLATE Compressed Data Format Specification version 1.3*, 1996, mục 2 về cặp độ dài và khoảng cách. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1951)
- P. Deutsch, RFC 1952, *GZIP file format specification version 4.3*, 1996, mục 2.3 về phần đầu và phần cuối của gzip. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1952)
- A. Rundgren, B. Jordan, S. Erdtman, RFC 8785, *JSON Canonicalization Scheme (JCS)*, 2020, về dạng chuẩn tắc của JSON. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8785)
- N. Lohmann, *JSON for Modern C++*, bản 3.12.0, 2025, và nhóm simdjson, *simdjson*, bản 5.5.0, 2026, hai thư viện JSON trong phép đo ở mục 8. Phần dùng: `doc/ondemand_design.md` của simdjson, về hai bước đọc và cách build. [nlohmann/json](https://github.com/nlohmann/json/tree/v3.12.0), [simdjson](https://github.com/simdjson/simdjson/tree/v5.5.0)
- OPSWAT, *MetaDefender Drive*, mã nguồn, 2026, chép nguyên file vào [`code/mdd/`](code/mdd/): `mdd-drive-optel-cpp` ở commit `2a7872ce` (`GaugeReport.h`, `GaugeReport.cpp`), `mdd-drive-backend` ở commit `f88377c3` (`Telemetry.cpp`, `TelemetryWindow.cpp`, `TelemetryIdentity.cpp`, `ReportPolicy.h`).
