# gRPC (gRPC Remote Procedure Calls)

> Đọc sau [2.md](../../http/version/2/2.md), note về frame, stream và cửa sổ của HTTP/2, và [protobuf.md](protobuf/protobuf.md), note về cách một message thành byte. Note này nói về phần nằm giữa hai thứ đó, theo đặc tả *gRPC over HTTP2* và thư viện C++ bản 1.86.1: byte của một lời gọi, bốn kiểu lời gọi, mã lỗi, deadline, và cách client giữ kết nối. Mục 8 theo lời gọi mà MetaDefender Drive (MDD), sản phẩm quét malware trên máy tính, dùng để gửi báo cáo. Bên trong server C++, chính sách retry và load balancing có note riêng, sẽ viết ở `network/application/rpc/grpc/cpp-server/`, `network/application/rpc/grpc/retry/` và `network/application/rpc/grpc/load-balancing/`.
>
> Điều đáng ngạc nhiên nhất: server C++ trả mã HTTP 200 cho mọi lời gọi, kể cả lời gọi thất bại. Kết quả thật là field `grpc-status` trong trailer, frame HEADERS cuối cùng của response (mục 3.4). Nó đứng ở cuối vì một lời gọi có thể hỏng sau khi nhiều message đã đi. Vì vậy công cụ giám sát chỉ đếm mã HTTP sẽ báo mọi thứ bình thường trong lúc lời gọi nào cũng hỏng.
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, CPU Intel Core Ultra 7 165H, g++ 11.4, Python 3.10, gRPC 1.86.1 kèm Protobuf 35.1, nginx 1.30.9, curl 7.81.0, OpenSSL 3.0.2, Wireshark 3.6 và opentelemetry-cpp 1.30.0. Các lab chạy trong network namespace và không cần root, phần lớn giữa hai máy có RTT 20 ms (mục 2.3).

## 1. Ý chính cần nắm

> gRPC cho chương trình gọi một hàm ở máy khác như gọi một hàm bình thường. Mỗi lời gọi là một stream của HTTP/2. Client gửi header rồi các message, server gửi header, các message, rồi trailer chở kết quả. Trước mỗi message có 5 byte: một cờ nén và độ dài. Phần khó không nằm ở các byte đó, mà ở những cách một lời gọi có thể kết thúc: hết deadline, bị hủy, kết nối đứt, server được thay. Trong phần lớn các cách đó, client không biết handler, hàm xử lý ở server, đã làm xong việc hay chưa.

- **Là gì**: một framework RPC mã nguồn mở, thế hệ sau của hệ thống nội bộ Stubby ở Google. Các hàm được khai báo trong file `.proto`, và công cụ sinh code cho cả client lẫn server (mục 2). Message được ghi bằng Protobuf, còn lời gọi chạy trên HTTP/2.
- **Để làm gì**: cho các chương trình gọi nhau qua một API có kiểu, kiểm tra được lúc compile. Các lời gọi từ một client tới một server đi chung một kết nối: với RTT 20 ms, lời gọi đầu mất 62 ms, các lời gọi sau mất 21 ms (mục 3.1). Một lời gọi chở được một hay nhiều message ở mỗi chiều (mục 4). Deadline và lệnh hủy đi theo được qua nhiều service (mục 6.4).
- **Vì sao cần hiểu cơ chế bên trong**: các mặc định của thư viện không che hết được các lỗi. Lời gọi không có deadline thì có thể chờ mãi (mục 6). Handler không tự dừng khi client đã bỏ đi (mục 6.2). `Write` trả `true` cho cả những message không bao giờ tới nơi (mục 4.2). Backend thêm vào sau một load balancer TCP không nhận được lời gọi nào (mục 7.8). Mã `UNAVAILABLE` không cho biết handler đã chạy hay chưa (mục 7.7). Trong MDD, khi collector, dịch vụ nhận báo cáo, trả `UNAVAILABLE` cho mọi request thì thread gửi báo cáo bị giữ khoảng 8 giây, dù code của MDD chỉ gọi một lần (mục 8).

## 2. Tổng quan

Lời gọi thủ tục từ xa (remote procedure call, RPC) là lời gọi một hàm chạy trong process khác, thường ở máy khác, bằng cú pháp của một lời gọi hàm bình thường. gRPC là một framework RPC mã nguồn mở ([faq.md dòng 9](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/what-is-grpc/faq.md?plain=1#L9)). Các hàm gọi được từ xa được khai báo trong file `.proto`. Từ file đó, công cụ sinh ra hàm để gọi ở client, và class để viết thân hàm ở server. Thư viện gRPC đổi mỗi lời gọi thành một request HTTP/2, rồi đổi response thành giá trị trả về.

Một lời gọi đi qua ba tầng. Note này nói về tầng giữa, và về cách nó dùng tầng dưới:

<div align="center">

| Tầng | Nhiệm vụ | Phần trên dây |
|:---|:---|:---|
| Protobuf | Đổi request và response thành byte | Nội dung của message |
| gRPC | Chọn hàm, tách các message, báo kết quả, giới hạn thời gian, hủy lời gọi | Các header field, 5 byte đứng trước mỗi message, và trailer |
| HTTP/2 | Chở nhiều lời gọi cùng lúc trên một kết nối TCP | Frame và stream |

</div>

Mỗi lời gọi chiếm một stream của HTTP/2 ([PROTOCOL-HTTP2.md dòng 208-209](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L208-L209)), trừ khi thư viện phải gửi lại nó (mục 7.7 và 8.3). Trong note này, "stream" luôn là stream của HTTP/2, còn "message" là một request hay một response mà ứng dụng gửi. Một lời gọi có thể chở nhiều message mỗi chiều. Protobuf là định dạng mặc định của message, và định dạng khác cũng dùng được ([core-concepts.md dòng 21-25](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/what-is-grpc/core-concepts.md?plain=1#L21-L25)).

gRPC là thế hệ sau của Stubby, hệ thống RPC nội bộ của Google ([trang giới thiệu gRPC, dòng 57-61](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/about/_index.md?plain=1#L57-L61)). Google không công bố Stubby vì nó không dựa trên chuẩn nào và gắn quá chặt với hạ tầng của Google ([principles.md dòng 13](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/blog/principles.md?plain=1#L13)). gRPC thì chạy trên HTTP/2, một chuẩn công khai. Vì vậy Wireshark đọc được một lời gọi gRPC (mục 3.1), và nginx chuyển tiếp được nó (mục 5.2). Bản đề xuất G2 của dự án gRPC giữ nguyên hình dạng đó cho HTTP/3 ([G2-http3-protocol.md dòng 40-41](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/G2-http3-protocol.md?plain=1#L40-L41)), nhưng note này chỉ nói về HTTP/2.

### 2.1. Service trong file .proto

Ví dụ của note nối tiếp note Protobuf. Ở [mục 2.1 của note đó](protobuf/protobuf.md#21-file-proto-và-số-hiệu-field), mỗi số đo là một message `Sample` gồm tên, thời điểm, nhãn, đơn vị và giá trị. Ở đây có một server giữ số đo mới nhất của mỗi tên. Client đọc và gửi số đo qua bốn method của server, khai báo trong một `service`:

```cpp
service MetricService {
  rpc Latest(LatestRequest) returns (Sample);
  rpc Watch(WatchRequest) returns (stream Sample);
  rpc Report(stream Sample) returns (ReportSummary);
  rpc Tail(stream WatchRequest) returns (stream Sample);
}
```

Method là một hàm gọi được từ xa. Mỗi dòng `rpc` ghi tên method, kiểu message của request và kiểu message của response. Từ khóa `stream` đứng trước một kiểu nghĩa là chiều đó chở một dãy message thay vì một. Nó không nói gì về stream của HTTP/2: mỗi lời gọi vẫn chiếm một stream, dù có từ khóa này hay không. Mỗi chiều có hay không có `stream`, nên có bốn kiểu lời gọi ([core-concepts.md dòng 43-71](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/what-is-grpc/core-concepts.md?plain=1#L43-L71)):

<div align="center">

| Method | Kiểu lời gọi | Request | Response | Công dụng |
|:---|:---|:---|:---|:---|
| `Latest` | unary | Một | Một | Đọc số đo mới nhất của một tên |
| `Watch` | server streaming | Một | Một dãy | Nhận số đo của một tên theo chu kỳ |
| `Report` | client streaming | Một dãy | Một | Gửi nhiều số đo, nhận một bản tổng kết |
| `Tail` | bidirectional streaming | Một dãy | Một dãy | Nhận số đo theo chu kỳ, đổi tên đang theo dõi giữa chừng |

</div>

Trên dây, pseudo-header `:path` cho biết method được gọi. Nó gồm dấu `/`, tên package và service, dấu `/`, rồi tên method ([PROTOCOL-HTTP2.md dòng 27-28](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L27-L28), [dòng 263](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L263)). Với `Latest`, đó là `/metrics.MetricService/Latest`. Vì vậy đổi tên package, service hay method là đổi địa chỉ của method. Client cũ vẫn gọi địa chỉ cũ và nhận status `UNIMPLEMENTED` (mục 3.7). Tên field của Protobuf thì khác: nó không nằm trong byte, nên đổi được.

File `.proto` đầy đủ có thêm ba message mới: request của `Latest`, request chung của `Watch` và `Tail`, và bản tổng kết của `Report`. Dòng `import` lấy `Sample` từ `metrics.proto`, file schema của note Protobuf, và dùng nguyên file đó:

<details>
<summary>Code (metric_service.proto)</summary>

```cpp
// The metrics service: machines report samples, dashboards read them.
edition = "2024";

package metrics;

import "metrics.proto";

message LatestRequest {
  string name = 1;
}

message WatchRequest {
  string name = 1;
  int32 count = 2;        // the server ends the call after this many samples
  int32 interval_ms = 3;  // pause between two samples
}

message ReportSummary {
  int32 accepted = 1;
}

service MetricService {
  rpc Latest(LatestRequest) returns (Sample);
  rpc Watch(WatchRequest) returns (stream Sample);
  rpc Report(stream Sample) returns (ReportSummary);
  rpc Tail(stream WatchRequest) returns (stream Sample);
}
```

</details>

### 2.2. Code sinh ra

`protoc` sinh class cho các message, và plugin `grpc_cpp_plugin` của gRPC sinh code cho service ([basics.md dòng 135-137](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/languages/cpp/basics.md?plain=1#L135-L137)). File `.proto` ở mục 2.1 thành bốn file ([dòng 155-161](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/languages/cpp/basics.md?plain=1#L155-L161)):

- `metric_service.pb.h` và `metric_service.pb.cc` chứa class của ba message mới.
- `metric_service.grpc.pb.h` và `metric_service.grpc.pb.cc` chứa class `MetricService`, gồm stub cho client và class cơ sở cho server.

Stub là đối tượng ở client có một hàm cho mỗi method. Ở server, chương trình kế thừa class cơ sở và viết đè từng hàm. Mỗi hàm viết đè đó gọi là handler. Đoạn dưới đây là hai phía của `Latest`, lấy từ hai chương trình của note:

```cpp
// Server: the library calls this function for every call of Latest.
grpc::Status Latest(grpc::ServerContext*, const metrics::LatestRequest* request,
                    Sample* response) override {
    std::string name(request->name());
    if (!find_sample(name, response)) return not_found(name);
    return grpc::Status::OK;
}

// Client: blocks until the call has ended.
grpc::Status status = stub->Latest(&context, request, &sample);
```

Kết quả của lời gọi nằm trong `grpc::Status`, gồm một mã và một câu mô tả. Response chỉ được gửi khi mã là `OK` ([method_handler.h dòng 72-75](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/support/method_handler.h#L72-L75)). Các đối tượng mà hai bên dùng:

<div align="center">

| Đối tượng | Bên | Vai trò |
|:---|:---|:---|
| Channel | Client | Đường tới một địa chỉ server. Channel tự mở, giữ và mở lại kết nối (mục 7) |
| Stub | Client | Các hàm của một service, gọi qua một channel |
| `ClientContext` | Client | Deadline, metadata và các tùy chọn của một lời gọi |
| Handler | Server | Hàm xử lý một method |
| `ServerContext` | Server | Deadline, metadata và trạng thái hủy của một lời gọi |
| `Status` | Hai bên | Mã và câu mô tả kết quả (mục 5) |

</div>

Deadline là thời điểm muộn nhất mà client còn chờ kết quả (mục 6). Metadata là các cặp tên và giá trị mà ứng dụng gửi kèm lời gọi (mục 3.5). Ba quy tắc dùng các đối tượng này:

- Dùng lại channel và stub cho mọi lời gọi tới cùng một server ([performance.md dòng 8](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/guides/performance.md?plain=1#L8)). Chương trình tạo rồi hủy channel cho từng lời gọi thì lời gọi nào cũng phải mở kết nối mới, mất thêm hai round trip (mục 3.1).
- Mỗi lời gọi cần một `ClientContext` mới ([client_context.h dòng 32](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/client_context.h#L32)).
- Handler chạy trên nhiều thread cùng lúc, nên dữ liệu chung của các lời gọi cần được bảo vệ ([basics.md dòng 231-234](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/languages/cpp/basics.md?plain=1#L231-L234)). Cách thư viện chia lời gọi cho các thread ở note sẽ viết `network/application/rpc/grpc/cpp-server/`.

Script dưới đây tải gRPC 1.86.1, rồi build thư viện C++ tĩnh, `protoc` và plugin vào thư mục `gr`. gRPC mang theo Protobuf 35.1 ([MODULE.bazel dòng 70](https://github.com/grpc/grpc/blob/v1.86.1/MODULE.bazel#L70)), nên `gr` có `protoc` và thư viện Protobuf riêng. Không trộn chúng với bản 37.1 của note Protobuf, vì code sinh ra và thư viện phải cùng phiên bản ([note Protobuf mục 2.2](protobuf/protobuf.md#22-code-sinh-ra-và-thư-viện)). Script tải và build cả các thư viện phụ thuộc, nên nó chạy lâu.

<details>
<summary>Code (build_grpc.sh)</summary>

```bash
# Builds gRPC 1.86.1 (static C++ library, protoc and the C++ plugin) with the
# dependency versions in its submodules (protobuf 35.1, Abseil, BoringSSL, ...)
# into ./gr.
#   bash build_grpc.sh
set -eu
ver=1.86.1
jobs=${JOBS:-5}
gr=${GR_PREFIX:-$PWD/gr}
[ -d "grpc-$ver" ] || git clone -q --depth 1 --recurse-submodules \
  --shallow-submodules -b "v$ver" https://github.com/grpc/grpc "grpc-$ver"
off=""
for p in CSHARP NODE OBJECTIVE_C PHP PYTHON RUBY; do
  off="$off -DgRPC_BUILD_GRPC_${p}_PLUGIN=OFF"
done
cmake -S "grpc-$ver" -B gr-build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_STANDARD=17 -DABSL_PROPAGATE_CXX_STD=ON -DgRPC_INSTALL=ON \
  -DgRPC_BUILD_TESTS=OFF $off -DCMAKE_INSTALL_PREFIX="$gr" > gr-cmake.log 2>&1
cmake --build gr-build -j "$jobs" > gr-build.log 2>&1
cmake --install gr-build > gr-install.log 2>&1
# grpc.pc requires re2 and openssl, but the bundled re2 and BoringSSL install
# no .pc file, so write them here.
printf 'Name: re2\nDescription: bundled with gRPC\nVersion: 1\nLibs: -lre2\n' \
  > "$gr/lib/pkgconfig/re2.pc"
printf 'Name: openssl\nDescription: BoringSSL\nVersion: 1\nLibs: -lssl -lcrypto\n' \
  > "$gr/lib/pkgconfig/openssl.pc"
"$gr/bin/protoc" --version
ls "$gr/bin/grpc_cpp_plugin" > /dev/null && echo "grpc_cpp_plugin ok"
```

</details>

<details>
<summary>Output</summary>

```bash
bash build_grpc.sh
# -> libprotoc 35.1
# -> grpc_cpp_plugin ok
```

</details>

Các chương trình C++ của note được build bằng script thứ hai. Script này sinh code từ các file `.proto`, compile code đó một lần, rồi compile từng chương trình với thư viện trong `gr`:

<details>
<summary>Code (mkgrpc.sh)</summary>

```bash
#!/bin/bash
# Generates the C++ code of the .proto files and builds programs against ./gr.
#   bash mkgrpc.sh server.cpp client.cpp      leaves ./server and ./client
# metrics.proto and metric_service.proto are always part of the programs. Any
# other .proto file on the command line is generated and linked in as well.
set -e
protos=(metrics.proto metric_service.proto)
programs=()
for f in "$@"; do
    case $f in
        *.proto) protos+=("$f") ;;
        *) programs+=("$f") ;;
    esac
done

# -isystem: warnings from the library's own headers are not ours.
# -DNDEBUG: the library is a Release build; its inline code must match.
compile="g++ -std=c++17 -O2 -DNDEBUG -Wall -isystem gr/include"
libs=$(PKG_CONFIG_PATH=gr/lib/pkgconfig pkg-config --static --libs grpc++ protobuf)

# NAME.proto becomes NAME.pb.cc (the messages) and NAME.grpc.pb.cc (the
# services). They compile slowly, so only once: again if NAME.proto is newer.
objects=()
for p in "${protos[@]}"; do
    name=${p%.proto}
    if [ ! "$name.grpc.pb.o" -nt "$p" ]; then
        gr/bin/protoc --cpp_out=. --grpc_out=. \
            --plugin=protoc-gen-grpc=gr/bin/grpc_cpp_plugin "$p"
        $compile -c "$name.pb.cc" -o "$name.pb.o"
        $compile -c "$name.grpc.pb.cc" -o "$name.grpc.pb.o"
    fi
    objects+=("$name.pb.o" "$name.grpc.pb.o")
done

for f in "${programs[@]}"; do
    $compile "$f" "${objects[@]}" $libs -o "${f%.cpp}"
done
```

</details>

Server giữ các số đo trong một map, và có sẵn một số đo khi khởi động. Đó là `cpu_temp` của máy `web`, 41.5 độ C, lúc 1798156800000 ms, tức 00:00:00 ngày 25/12/2026 theo UTC. Đây chính là `Sample` dài 41 byte mà [mục 3.1 của note Protobuf](protobuf/protobuf.md#31-record-và-tag) tách từng byte. Khi gửi một dãy số đo, server cộng thêm 1 giây và 0.5 đơn vị vào mỗi số đo sau, để các message khác nhau. Handler của `Tail` dùng hai thread: một thread đọc yêu cầu mới, một thread gửi số đo theo yêu cầu mới nhất.

<details>
<summary>Code (server.cpp)</summary>

```cpp
// The metrics server: keeps the latest sample of every metric in memory and
// serves the four methods of MetricService. SIGTERM stops it.
//   bash mkgrpc.sh server.cpp && ./server 127.0.0.1:50051
#include <grpcpp/grpcpp.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "metric_service.grpc.pb.h"

using metrics::Sample;
using metrics::WatchRequest;

std::mutex latest_mutex;                      // guards latest: calls run on several threads
std::map<std::string, Sample> latest;         // metric name -> its newest sample

bool find_sample(const std::string& name, Sample* sample) {
    std::lock_guard<std::mutex> lock(latest_mutex);
    auto found = latest.find(name);
    if (found == latest.end()) return false;
    *sample = found->second;
    return true;
}

grpc::Status not_found(const std::string& name) {
    return grpc::Status(grpc::StatusCode::NOT_FOUND, "no sample named " + name);
}

// Sample number i of a stream: the stored one, i seconds later and i * 0.5 higher.
Sample later(Sample sample, int i) {
    sample.set_time_ms(sample.time_ms() + i * 1000);
    sample.set_gauge(sample.gauge() + i * 0.5);
    return sample;
}

class metric_service final : public metrics::MetricService::Service {
    grpc::Status Latest(grpc::ServerContext*, const metrics::LatestRequest* request,
                        Sample* response) override {
        std::string name(request->name());
        if (!find_sample(name, response)) return not_found(name);
        return grpc::Status::OK;
    }

    grpc::Status Watch(grpc::ServerContext*, const WatchRequest* request,
                       grpc::ServerWriter<Sample>* writer) override {
        std::string name(request->name());
        Sample stored;
        if (!find_sample(name, &stored)) return not_found(name);
        for (int i = 0; i < request->count(); i++) {
            if (i > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(request->interval_ms()));
            }
            if (!writer->Write(later(stored, i))) break;    // the client is gone
        }
        return grpc::Status::OK;
    }

    grpc::Status Report(grpc::ServerContext*, grpc::ServerReader<Sample>* reader,
                        metrics::ReportSummary* response) override {
        Sample sample;
        int accepted = 0;
        while (reader->Read(&sample)) {       // false: the client has half-closed
            std::lock_guard<std::mutex> lock(latest_mutex);
            latest[std::string(sample.name())] = sample;
            accepted++;
        }
        response->set_accepted(accepted);
        return grpc::Status::OK;
    }

    // The newest request says what is sent. A name without a sample sends nothing.
    grpc::Status Tail(grpc::ServerContext*,
                      grpc::ServerReaderWriter<Sample, WatchRequest>* stream) override {
        WatchRequest wanted;
        if (!stream->Read(&wanted)) return grpc::Status::OK;
        bool finished = false;                // the client has half-closed
        std::mutex mutex;                     // guards wanted and finished
        std::condition_variable wake;
        std::thread reader([&] {
            WatchRequest next;
            while (stream->Read(&next)) {
                std::lock_guard<std::mutex> lock(mutex);
                wanted = next;
            }
            std::lock_guard<std::mutex> lock(mutex);
            finished = true;
            wake.notify_one();
        });
        std::unique_lock<std::mutex> lock(mutex);
        for (int i = 0; !finished; i++) {
            WatchRequest now = wanted;
            lock.unlock();                    // Write can block; the reader must go on
            Sample stored;
            if (find_sample(std::string(now.name()), &stored)) stream->Write(later(stored, i));
            lock.lock();
            wake.wait_for(lock, std::chrono::milliseconds(now.interval_ms()),
                          [&] { return finished; });
        }
        lock.unlock();
        reader.join();
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    Sample& first = latest["cpu_temp"];
    first.set_name("cpu_temp");
    first.set_time_ms(1798156800000);
    (*first.mutable_labels())["host"] = "web";
    first.set_unit(metrics::UNIT_CELSIUS);
    first.set_gauge(41.5);

    metric_service service;
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());    // no TLS
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    printf("listening on %s\n", argv[1]);
    fflush(stdout);
    server->Wait();
}
```

</details>

Client có một lệnh con cho mỗi kiểu lời gọi. Mỗi dòng nó in ra bắt đầu bằng thời gian tính từ lúc lời gọi bắt đầu. Lời gọi nào cũng có deadline 5 giây.

<details>
<summary>Code (client.cpp)</summary>

```cpp
// The metrics client: one channel, one subcommand per kind of call. Each line
// starts with the time since the call began.
//   bash mkgrpc.sh client.cpp
//   ./client ADDRESS latest NAME...                 unary, one call per NAME
//   ./client ADDRESS watch NAME COUNT INTERVAL_MS   server streaming
//   ./client ADDRESS report COUNT INTERVAL_MS       client streaming
//   ./client ADDRESS tail NAME1 NAME2               bidirectional streaming
#include <absl/status/status.h>
#include <absl/strings/str_format.h>
#include <grpcpp/grpcpp.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "metric_service.grpc.pb.h"

using metrics::MetricService;
using metrics::Sample;

std::chrono::steady_clock::time_point call_start;

void begin_call(grpc::ClientContext* context) {
    call_start = std::chrono::steady_clock::now();
    context->set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
}

void print_line(const std::string& text) {
    std::chrono::duration<double, std::milli> ms = std::chrono::steady_clock::now() - call_start;
    printf("%7.1f ms  %s\n", ms.count(), text.c_str());
}

void print_sample(const Sample& sample) {
    print_line(absl::StrFormat("%s time_ms=%d gauge=%.1f", sample.name(), sample.time_ms(),
                               sample.gauge()));
}

void print_status(const grpc::Status& status) {
    // The codes of gRPC and of absl::Status have the same numbers and names.
    auto code = static_cast<absl::StatusCode>(status.error_code());
    std::string text = absl::StatusCodeToString(code);
    if (!status.ok()) text += ": " + status.error_message();
    print_line(text);
}

void latest(MetricService::Stub* stub, const std::string& name) {
    grpc::ClientContext context;              // one per call, never reused
    begin_call(&context);
    metrics::LatestRequest request;
    request.set_name(name);
    Sample sample;
    grpc::Status status = stub->Latest(&context, request, &sample);
    if (status.ok()) print_sample(sample);
    else print_status(status);
}

void watch(MetricService::Stub* stub, const std::string& name, int count, int interval_ms) {
    grpc::ClientContext context;
    begin_call(&context);
    metrics::WatchRequest request;
    request.set_name(name);
    request.set_count(count);
    request.set_interval_ms(interval_ms);
    auto reader = stub->Watch(&context, request);
    Sample sample;
    while (reader->Read(&sample)) print_sample(sample);    // false: no more messages
    print_status(reader->Finish());
}

void report(MetricService::Stub* stub, int count, int interval_ms) {
    grpc::ClientContext context;
    begin_call(&context);
    metrics::ReportSummary summary;           // filled in when Finish returns
    auto writer = stub->Report(&context, &summary);
    for (int i = 0; i < count; i++) {
        if (i > 0) std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
        Sample sample;
        sample.set_name("disk_free");
        sample.set_time_ms(1798156800000 + i * 1000);
        sample.set_gauge(80 - i);             // percent
        if (!writer->Write(sample)) break;    // the call has already ended
        print_line("sent sample " + std::to_string(i + 1));
    }
    writer->WritesDone();                     // half-close: no more messages from here
    grpc::Status status = writer->Finish();
    if (status.ok()) print_line("accepted " + std::to_string(summary.accepted()));
    print_status(status);
}

void tail(MetricService::Stub* stub, const std::string& name1, const std::string& name2) {
    grpc::ClientContext context;
    begin_call(&context);
    auto stream = stub->Tail(&context);
    metrics::WatchRequest request;
    request.set_name(name1);
    request.set_interval_ms(50);
    stream->Write(request);
    int seen1 = 0;
    int seen2 = 0;
    Sample sample;
    while (stream->Read(&sample)) {
        print_sample(sample);
        if (sample.name() == name1 && ++seen1 == 3) {
            request.set_name(name2);
            stream->Write(request);
            print_line("asked for " + name2);
        }
        if (sample.name() == name2 && ++seen2 == 3) {
            stream->WritesDone();
            print_line("half-closed");
        }
    }
    print_status(stream->Finish());
}

int main(int argc, char** argv) {
    if (argc < 4) return 1;
    std::string command = argv[2];
    auto channel = grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials());
    auto stub = MetricService::NewStub(channel);
    if (command == "latest") {
        for (int i = 3; i < argc; i++) latest(stub.get(), argv[i]);
    }
    if (command == "watch" && argc == 6) watch(stub.get(), argv[3], atoi(argv[4]), atoi(argv[5]));
    if (command == "report" && argc == 5) report(stub.get(), atoi(argv[3]), atoi(argv[4]));
    if (command == "tail" && argc == 5) tail(stub.get(), argv[3], argv[4]);
}
```

</details>

Script dưới đây chạy server và client trên cùng một máy, qua 127.0.0.1, nên chưa có độ trễ mạng. Nó gọi cả bốn kiểu lời gọi, rồi dừng server:

<details>
<summary>Code (first.sh)</summary>

```bash
#!/bin/bash
# The first session: the server in the background, the four kinds of call
# from the client, then the server is stopped.
#   bash first.sh
./server 127.0.0.1:50051 &
server=$!
sleep 0.5
run() { echo "\$ ./client 127.0.0.1:50051 $*"; ./client 127.0.0.1:50051 "$@"; }
run latest cpu_temp fan_speed
run watch cpu_temp 3 100
run report 4 50
run tail cpu_temp disk_free
kill $server
wait $server
echo "server ended with status $?"
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh server.cpp client.cpp
bash first.sh
# -> listening on 127.0.0.1:50051
# -> $ ./client 127.0.0.1:50051 latest cpu_temp fan_speed
# ->     5.8 ms  cpu_temp time_ms=1798156800000 gauge=41.5
# ->     0.5 ms  NOT_FOUND: no sample named fan_speed
# -> $ ./client 127.0.0.1:50051 watch cpu_temp 3 100
# ->     1.9 ms  cpu_temp time_ms=1798156800000 gauge=41.5
# ->   102.4 ms  cpu_temp time_ms=1798156801000 gauge=42.0
# ->   202.6 ms  cpu_temp time_ms=1798156802000 gauge=42.5
# ->   202.6 ms  OK
# -> $ ./client 127.0.0.1:50051 report 4 50
# ->     1.5 ms  sent sample 1
# ->    51.7 ms  sent sample 2
# ->   101.9 ms  sent sample 3
# ->   152.4 ms  sent sample 4
# ->   153.2 ms  accepted 4
# ->   153.2 ms  OK
# -> $ ./client 127.0.0.1:50051 tail cpu_temp disk_free
# ->     2.8 ms  cpu_temp time_ms=1798156800000 gauge=41.5
# ->    53.0 ms  cpu_temp time_ms=1798156801000 gauge=42.0
# ->   103.4 ms  cpu_temp time_ms=1798156802000 gauge=42.5
# ->   103.5 ms  asked for disk_free
# ->   153.5 ms  disk_free time_ms=1798156806000 gauge=78.5
# ->   204.0 ms  disk_free time_ms=1798156807000 gauge=79.0
# ->   254.1 ms  disk_free time_ms=1798156808000 gauge=79.5
# ->   254.2 ms  half-closed
# ->   254.9 ms  OK
# -> server ended with status 143
```

</details>

Đọc output theo từng lệnh:

- **`latest`** gọi `Latest` hai lần trên một channel. Lời gọi đầu mất 5.8 ms, vì channel chỉ mở kết nối khi có lời gọi đầu tiên (mục 7.1). Lời gọi sau dùng lại kết nối đó và mất 0.5 ms. Server không có số đo nào tên `fan_speed`, nên handler trả mã `NOT_FOUND` kèm câu mô tả. Client nhận được đúng hai thứ đó.
- **`watch`** nhận ba số đo cách nhau khoảng 100 ms. Status `OK` tới cùng lúc với số đo cuối, vì handler kết thúc ngay sau lần ghi thứ ba.
- **`report`** gửi bốn số đo `disk_free` cách nhau 50 ms, có giá trị 80, 79, 78 và 77. Dòng `accepted 4` chỉ tới sau khi client báo hết message bằng `WritesDone()`.
- **`tail`** đổi yêu cầu sau số đo `cpu_temp` thứ ba. Số đo tiếp theo đã là `disk_free`, với giá trị 78.5. Đó là giá trị 77 mà `report` gửi cuối cùng, cộng 3 lần 0.5, vì đây là số đo thứ tư của lời gọi. Lời gọi kết thúc sau khi client gọi `WritesDone()`.
- **`status 143`** bằng 128 + 15: server bị dừng bởi SIGTERM, signal số 15.

### 2.3. Môi trường lab

Từ mục 3, client và server chạy trên hai máy của mạng văn phòng trong [note HTTP/2](../../http/version/2/2.md#31-mạng-nginx-và-các-file-dùng-chung). Client chạy trên `laptop`, sau một router làm NAT. Server chạy trên `web`, ở phía kia của Internet. Đường giữa router và ISP trễ 10 ms mỗi chiều, nên một round trip (RTT) mất 20 ms. Mỗi máy là một network namespace, và các lab không cần root.

Mọi lab của note chạy trong cùng một thư mục, theo thứ tự của note. Thư mục đó có sẵn `metrics.proto`, thư mục `gr` và các file của mục 2.2. Lab sau dùng lại chương trình và file capture của lab trước. Bốn file dưới đây dùng chung cho các lab:

1. Script dựng mạng văn phòng, chép nguyên từ note HTTP/2.
2. Chương trình bắt gói ra file pcap mà Wireshark mở được, cũng chép nguyên từ note HTTP/2.
3. Script thêm độ trễ, kèm các hàm chạy server trên `web`, chạy client trên `laptop` và bắt gói ở `laptop`.
4. Chương trình Python đọc và viết HTTP/2, HPACK và message của gRPC, chỉ dùng thư viện chuẩn.

<details>
<summary>Code (office.sh)</summary>

```bash
#!/bin/bash
# The network of the labs in this note: an office LAN behind a router that
# does NAT, the ISP's router, and a web server.
#   laptop 192.168.1.10 -- switch -- 192.168.1.1 router 203.0.113.2
#     -- 203.0.113.1 isp 198.51.100.1 -- 198.51.100.10 web
# The lab scripts start with ". ./office.sh" and run without root, e.g.
#   unshare --user --map-root-user --net --mount bash path.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
quiet() {                                     # a namespace whose interfaces send nothing by themselves
    ip netns add $1
    ip netns exec $1 sysctl -qw net.ipv6.conf.all.disable_ipv6=1 net.ipv6.conf.default.disable_ipv6=1
    ip -n $1 link set lo up
}
quiet sw
ip -n sw link add br0 type bridge
ip -n sw link set br0 up
for h in router:01:192.168.1.1 laptop:10:192.168.1.10; do
    IFS=: read n mac ip <<< $h
    quiet $n
    ip link add p$n netns sw type veth peer name eth0 netns $n
    ip -n sw link set p$n master br0 up
    ip -n $n link set eth0 address 02:00:00:00:00:$mac up
    ip -n $n addr add $ip/24 dev eth0
done
quiet isp
quiet web
ip link add eth1 netns router type veth peer name eth0 netns isp
ip link add eth1 netns isp type veth peer name eth0 netns web
ip -n router addr add 203.0.113.2/24 dev eth1;  ip -n router link set eth1 address 02:00:00:00:01:02 up
ip -n isp addr add 203.0.113.1/24 dev eth0;     ip -n isp link set eth0 address 02:00:00:00:01:01 up
ip -n isp addr add 198.51.100.1/24 dev eth1;    ip -n isp link set eth1 address 02:00:00:00:02:01 up
ip -n web addr add 198.51.100.10/24 dev eth0;   ip -n web link set eth0 address 02:00:00:00:02:10 up
ip -n laptop route add default via 192.168.1.1
ip -n router route add default via 203.0.113.1
ip -n web route add default via 198.51.100.1
for n in router isp; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=1; done
for n in laptop web; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=0; done
ip netns exec router iptables -t nat -A POSTROUTING -o eth1 -j MASQUERADE
while bridge -n sw link show | grep -q 'state disabled'; do sleep 0.1; done
sleep 1                                       # veth links reach the stack up to 1 s late
```

</details>

<details>
<summary>Code (capture.cpp)</summary>

```cpp
// Capture every frame of one interface, both directions, into a pcap file
// that Wireshark opens. The interface is given as namespace:interface, or
// namespace:any for every interface of the namespace. Each frame keeps the
// time the kernel saw it on the interface, in nanoseconds: for an outgoing
// frame, the moment it was handed to the driver.
//   g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
//   ./capture isp:any 3000 isp.pcap
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    std::string where = argv[1];
    auto colon = where.find(':');
    int home = open("/proc/self/ns/net", O_RDONLY);
    int there = open(("/run/netns/" + where.substr(0, colon)).c_str(), O_RDONLY);
    setns(there, CLONE_NEWNET);                   // the socket stays in this namespace
    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_TIMESTAMPNS, &one, sizeof one);   // kernel time of each frame
    sockaddr_ll sll{};
    sll.sll_family = AF_PACKET;
    sll.sll_protocol = htons(ETH_P_ALL);
    std::string dev = where.substr(colon + 1);
    sll.sll_ifindex = dev == "any" ? 0 : if_nametoindex(dev.c_str());   // 0: every interface
    bind(fd, reinterpret_cast<sockaddr*>(&sll), sizeof sll);
    setns(home, CLONE_NEWNET);

    FILE* out = fopen(argv[3], "wb");
    const uint32_t file_header[] = {0xa1b23c4d, 0x00040002, 0, 0, 65535, 1};   // pcap 2.4 in ns, Ethernet
    fwrite(file_header, sizeof file_header, 1, out);
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(atoi(argv[2]));
    static unsigned char frame[65536];
    for (;;) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
        pollfd p{fd, POLLIN, 0};
        if (left.count() <= 0 || poll(&p, 1, static_cast<int>(left.count())) <= 0) break;
        char control[64];
        iovec iov{frame, sizeof frame};
        msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control;
        msg.msg_controllen = sizeof control;
        ssize_t n = recvmsg(fd, &msg, 0);
        if (n < 14) continue;
        timespec ts{};
        for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_TIMESTAMPNS) memcpy(&ts, CMSG_DATA(c), sizeof ts);
        const uint32_t record[] = {static_cast<uint32_t>(ts.tv_sec), static_cast<uint32_t>(ts.tv_nsec),
                                   static_cast<uint32_t>(n), static_cast<uint32_t>(n)};
        fwrite(record, sizeof record, 1, out);
        fwrite(frame, n, 1, out);
    }
    fclose(out);
}
```

</details>

<details>
<summary>Code (grpclab.sh)</summary>

```bash
# What the gRPC labs add to the network of office.sh. A lab script starts with
#   . ./office.sh; . ./grpclab.sh
# and gets 10 ms of delay each way between the router and the ISP (RTT 20 ms),
# one TCP segment per captured frame, and these functions:
#   serve LOG PORT COMMAND...    start a server on web, wait until PORT listens;
#                                its output goes to LOG, its pid to $server
#   stop_server                  SIGTERM to $server, then wait for its end
#   on_laptop COMMAND...         run a command on the laptop
#   record MS FILE.pcap          capture on the laptop for MS milliseconds, in the
#                                background; "wait $capture" waits for its end
trap 'kill $(jobs -p) 2> /dev/null || true' EXIT     # nothing outlives the lab script
export LC_ALL=C
unset http_proxy https_proxy grpc_proxy HTTP_PROXY HTTPS_PROXY
ip netns exec router tc qdisc add dev eth1 root netem delay 10ms
ip netns exec isp tc qdisc add dev eth0 root netem delay 10ms
ip -n laptop link set eth0 gso_max_segs 1     # no 64 KB packets that the capture shows as one
ip -n web link set eth0 gso_max_segs 1
ip netns exec laptop ping -c 1 -q 198.51.100.10 > /dev/null     # fill the ARP caches

serve() {
    local log=$1 port=$2
    shift 2
    ip netns exec web "$@" > "$log" 2>&1 &
    server=$!
    until ip netns exec web ss -ltnH "sport = :$port" | grep -q .; do sleep 0.05; done
}

stop_server() {
    kill "$server" 2> /dev/null || true       # it may have ended by itself
    wait "$server" || true                    # the status is 143, 128 + SIGTERM
}

on_laptop() {
    ip netns exec laptop "$@"
}

record() {
    ./capture laptop:eth0 "$1" "$2" &
    capture=$!
    sleep 0.3                                 # the socket is open before the traffic starts
}
```

</details>

<details>
<summary>Code (h2grpc.py)</summary>

```python
# HTTP/2 frames, HPACK and gRPC messages with the standard library.
# As a command it prints the timeline of a pcap file (Ethernet, IPv4, TCP):
#   python3 h2grpc.py FILE.pcap [--all]
# one line per TCP segment, then one line per HTTP/2 frame that starts in it.
# --all prints every header field, not only :path, :status and grpc-*.
# As a module it is a client or server that sends exactly the bytes a lab builds,
# and never a frame on its own (no SETTINGS ACK, no PING ACK):
#   c = h2grpc.connect('198.51.100.10', 50051)    or  accept(listen(50051))
#   c.send(PREFACE, settings(), headers(1, fields), data(1, message(b'..'), end=True))
#                             all items in one write; send_each: one write per item
#   for f in c.read(until=1): print('%.1f' % f.ms, h2grpc.show(f))
# read() returns the frames up to the first one that matches until: a type name
# ('GOAWAY'), a stream id (END_STREAM or RST_STREAM on it) or a function of the frame.
# Without a match it stops when nothing comes for idle seconds or the connection ends;
# c.end is then 'open', 'FIN' or 'RST'. A frame has type, name, flags, sid, length,
# payload, and what its type carries: content, code, settings, last, debug, inc, fields
# [(name, value)] and parts [(offset, bytes, form, name, value)] of the field block.
import socket
import struct
import sys
import textwrap
import time

PREFACE = b'PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n'
TYPES = ['DATA', 'HEADERS', 'PRIORITY', 'RST_STREAM', 'SETTINGS', 'PUSH_PROMISE', 'PING',
         'GOAWAY', 'WINDOW_UPDATE', 'CONTINUATION']
SETTINGS = {1: 'HEADER_TABLE_SIZE', 2: 'ENABLE_PUSH', 3: 'MAX_CONCURRENT_STREAMS',
            4: 'INITIAL_WINDOW_SIZE', 5: 'MAX_FRAME_SIZE', 6: 'MAX_HEADER_LIST_SIZE',
            0xfe03: 'GRPC_ALLOW_TRUE_BINARY_METADATA',
            0xfe04: 'GRPC_PREFERRED_RECEIVE_MESSAGE_SIZE',
            0xfe05: 'GRPC_ALLOW_SECURITY_FRAME'}
ERRORS = ['NO_ERROR', 'PROTOCOL_ERROR', 'INTERNAL_ERROR', 'FLOW_CONTROL_ERROR',
          'SETTINGS_TIMEOUT', 'STREAM_CLOSED', 'FRAME_SIZE_ERROR', 'REFUSED_STREAM',
          'CANCEL', 'COMPRESSION_ERROR', 'CONNECT_ERROR', 'ENHANCE_YOUR_CALM',
          'INADEQUATE_SECURITY', 'HTTP_1_1_REQUIRED']
NAMES = {'192.168.1.10': 'laptop', '203.0.113.2': 'laptop', '198.51.100.10': 'web'}

# HPACK static table, RFC 7541 Appendix A; entry i is STATIC[i - 1]
STATIC = [(':authority', ''), (':method', 'GET'), (':method', 'POST'), (':path', '/'),
          (':path', '/index.html'), (':scheme', 'http'), (':scheme', 'https')] + \
    [(':status', s) for s in '200 204 206 304 400 404 500'.split()] + \
    [('accept-charset', ''), ('accept-encoding', 'gzip, deflate')] + \
    [(n, '') for n in '''accept-language accept-ranges accept access-control-allow-origin
    age allow authorization cache-control content-disposition content-encoding
    content-language content-length content-location content-range content-type cookie
    date etag expect expires from host if-match if-modified-since if-none-match if-range
    if-unmodified-since last-modified link location max-forwards proxy-authenticate
    proxy-authorization range referer refresh retry-after server set-cookie
    strict-transport-security transfer-encoding user-agent vary via
    www-authenticate'''.split()]

# Huffman code lengths of the symbols 0..256 (256 = EOS), RFC 7541 Appendix B, one
# base-36 digit each. In order of (length, symbol), each code is the previous one
# plus 1, shifted left when the length grows.
HUFF_LEN = ('dnsssssssoussussssssssusssssssss6aacd68baa8b8666555666666678f6ca'
            'd67777777777777777777777878djde6f56565666577666567655677777fbeds'
            'kmkkmmmnmnnnnnonoomnonnnnlmnmnnomlkmmnnlnmmolmnnllmlnmnnkmmmnmmn'
            'qqkjmnmpqqqrrqopjlqrrqrollqqsrrrkoklmllnmmppooqnqrqqrrrrrsrrrrrq'
            'u')
HUFFMAN = {}                                  # (length, code) -> symbol
code = bits = 0
for n, symbol in sorted((int(c, 36), i) for i, c in enumerate(HUFF_LEN)):
    code <<= n - bits
    bits = n
    HUFFMAN[n, code] = symbol
    code += 1

def huff_decode(data):
    out = bytearray()
    code = n = 0
    for bit in ''.join(format(b, '08b') for b in data):
        code = code << 1 | int(bit)
        n += 1
        if (n, code) in HUFFMAN:
            out.append(HUFFMAN[n, code])      # EOS is no byte: ValueError
            code = n = 0
    return bytes(out)                         # the bits left over are padding

def quote(s):                                 # printable ASCII as is, the rest escaped
    if isinstance(s, bytes):
        s = s.decode('latin-1')
    s = ''.join(c if ' ' <= c <= '~' and c not in '\\"' else '\\x%02x' % ord(c) for c in s)
    return '"%s"' % s if s == '' or ' ' in s else s

# ---- HPACK, RFC 7541. Names and values are str, one character per byte.

def get_int(block, p, n):                     # integer with an n-bit prefix -> value, next offset
    value = block[p] & (1 << n) - 1
    p += 1
    if value < (1 << n) - 1:
        return value, p
    shift = 0
    while block[p] & 0x80:
        value += (block[p] & 0x7f) << shift
        shift += 7
        p += 1
    return value + (block[p] << shift), p + 1

def get_str(block, p):
    huffman = block[p] & 0x80
    n, p = get_int(block, p, 7)
    if p + n > len(block):
        raise ValueError('string past the end of the field block')
    s = block[p:p + n]
    return (huff_decode(s) if huffman else s).decode('latin-1'), p + n

class hpack:                                  # the decoder of one direction
    def __init__(self):
        self.size = 4096                      # maximum of the dynamic table
        self.table = []                       # dynamic table, newest first

    def add(self, *entries):                  # then evict the oldest ones above the maximum
        self.table[:0] = entries
        while sum(len(n) + len(v) + 32 for n, v in self.table) > self.size:
            self.table.pop()

    def decode(self, block):                  # -> [(offset, bytes, form, name, value)]
        parts = []
        p = 0
        while p < len(block):
            start = p
            first = block[p]
            known = [None] + STATIC + self.table
            name = value = None               # as they stay for a table size update
            if first & 0x80:
                i, p = get_int(block, p, 7)
                name, value = known[i]
                form = 'indexed %d' % i
            elif first & 0xe0 == 0x20:
                self.size, p = get_int(block, p, 5)
                self.add()
                form = 'table size %d' % self.size
            else:
                i, p = get_int(block, p, 6 if first & 0x40 else 4)
                if i:
                    name = known[i][0]
                else:
                    name, p = get_str(block, p)
                value, p = get_str(block, p)
                form = 'literal name %d' % i if i else 'literal new name'
                if first & 0x40:
                    self.add((name, value))
                    form += ' added'
            parts.append((start, block[start:p], form, name, value))
        return parts

def put_int(value, n, pattern=0):             # pattern: the bits before the prefix
    limit = (1 << n) - 1
    if value < limit:
        return bytes([pattern | value])
    out = [pattern | limit]
    value -= limit
    while value >= 0x80:
        out.append(value & 0x7f | 0x80)
        value >>= 7
    return bytes(out + [value])

def put_str(s):
    return put_int(len(s), 7) + s.encode('latin-1')

def encode(fields):                           # static entries as an index, the rest never added
    out = b''
    for field in fields:
        if field in STATIC:
            out += put_int(STATIC.index(field) + 1, 7, 0x80)
        else:
            out += b'\x00' + put_str(field[0]) + put_str(field[1])
    return out

# ---- Building frames and gRPC messages

def u32(n):
    return n.to_bytes(4, 'big')

def message(payload, flag=0):                 # the 5-byte prefix and the message
    return bytes([flag]) + u32(len(payload)) + payload

def frame(type, flags, sid, payload=b''):
    return u32(len(payload))[1:] + bytes([type, flags]) + u32(sid) + payload

def data(sid, content=b'', end=False):
    return frame(0, int(end), sid, content)

def headers(sid, fields, end=False):          # fields: [(name, value)], or the block as bytes
    return frame(1, 4 | end, sid, fields if isinstance(fields, bytes) else encode(fields))

def rst_stream(sid, code):
    return frame(3, 0, sid, u32(code))

def settings(pairs=(), ack=False):            # pairs: [(id, value)]
    return frame(4, int(ack), 0, b''.join(struct.pack('>HI', i, v) for i, v in pairs))

def ping(payload=bytes(8), ack=False):
    return frame(6, int(ack), 0, payload)

def goaway(last, code=0, debug=b''):
    return frame(7, 0, 0, u32(last) + u32(code) + debug)

def window_update(sid, inc):
    return frame(8, 0, sid, u32(inc))

# ---- Reading frames and gRPC messages

class splitter:                               # the gRPC messages of one direction of a stream
    def __init__(self):
        self.messages = []                    # the whole messages: (flag, payload)
        self.rest = b''                       # what came after them, from the prefix on

    def feed(self, content):                  # -> what these bytes carry, in words
        seen = len(self.rest)                 # bytes of the unfinished message that came before
        buf = self.rest + content
        whole, words, flags = [], [], []      # whole: lengths of messages that are all in content
        while len(buf) > seen:
            number = len(self.messages) + 1
            length = int.from_bytes(buf[1:5], 'big')
            complete = len(buf) >= 5 and len(buf) >= 5 + length
            end = 5 + length if complete else len(buf)
            flags.append(str(buf[0]))
            if complete and seen == 0:
                whole.append(str(length))
                words.append('message %d whole' % number)
            elif end <= 5:
                words.append('message %d prefix bytes %d-%d' % (number, seen, end - 1))
            else:
                words.append('message %d bytes %d-%d of %d' % (
                    number, max(seen - 5, 0), end - 6, length))
            if not complete:
                break
            self.messages.append((buf[0], buf[5:end]))
            buf = buf[end:]
            seen = 0
        self.rest = buf
        text = ', '.join(words)
        if len(words) == len(whole) == 1:
            text = 'message %s bytes' % whole[0]
        elif len(words) == len(whole) > 1:
            text = '%d messages %s' % (len(whole), ' '.join(whole))
        if any(f != '0' for f in flags):
            text += ' flag ' + ' '.join(flags)
        return text

class h2frame:                                # the preface counts as a frame with type None
    def __init__(self, raw, reader):
        self.fields = None                    # HEADERS: [(name, value)] once the block is whole
        if raw == PREFACE:
            self.type, self.name, self.sid = None, 'preface', None
            return
        self.length = len(raw) - 9
        self.type, self.flags = raw[3], raw[4]
        self.sid = int.from_bytes(raw[5:9], 'big') & 0x7fffffff
        self.payload = raw[9:]
        self.name = TYPES[self.type] if self.type < len(TYPES) else 'type 0x%x' % self.type
        try:
            self.text = self.decode(self.payload, reader)
        except (ValueError, IndexError, struct.error) as e:
            self.text = 'malformed: %s' % e

    def decode(self, p, reader):              # set what the type carries -> its text
        if self.type in (0, 1) and self.flags & 8:                        # padding
            p = p[1:len(p) - p[0]]
        if self.type == 0:
            self.content = p
            return reader.streams.setdefault(self.sid, splitter()).feed(p)
        if self.type in (1, 9):
            reader.block += p[5:] if self.type == 1 and self.flags & 0x20 else p   # priority
            if self.flags & 4:
                block, reader.block = reader.block, b''
                self.parts = reader.hpack.decode(block)
                self.fields = [part[3:] for part in self.parts if part[3] is not None]
        if self.type == 3:
            self.code = struct.unpack('>I', p)[0]
            return error_name(self.code)
        if self.type == 4:
            self.settings = list(struct.iter_unpack('>HI', p))
            return ' '.join('%s=%d' % (SETTINGS.get(i, hex(i)), v) for i, v in self.settings)
        if self.type == 6:
            return p.hex()
        if self.type == 7:
            self.last, self.code = struct.unpack_from('>II', p)
            self.debug = p[8:]
            return 'last_stream_id=%d %s debug=%s' % (
                self.last, error_name(self.code), quote(self.debug))
        if self.type == 8:
            self.inc = struct.unpack('>I', p)[0]
            return '+%d' % self.inc
        return ''

def error_name(code):
    return ERRORS[code] if code < len(ERRORS) else hex(code)

def show(f, every=False):                     # one line; every: all header fields
    if f.type is None:
        return f.name
    words = ['%s[%d] %d' % (f.name, f.sid, f.length)]
    if f.type in (0, 1) and f.flags & 1:
        words.append('END_STREAM')
    if f.type in (4, 6) and f.flags & 1:
        words.append('ACK')
    if f.type in (1, 9) and not f.flags & 4:
        words.append('without END_HEADERS')
    if f.text:
        words.append(f.text)
    if f.fields is not None:
        shown = [(n, v) for n, v in f.fields
                 if every or n in (':path', ':status') or n.startswith('grpc-')]
        words += ['%s=%s' % (n, quote(v)) for n, v in shown]
        rest = len(f.fields) - len(shown)
        if rest:
            words.append('+%d field%s' % (rest, 's' * (rest > 1)))
    return ' '.join(words)

class reader:                                 # the frames of one direction of a connection
    def __init__(self):
        self.buf = b''                        # bytes that no frame has taken yet
        self.offset = 0                       # where buf starts in the byte stream
        self.hpack = hpack()
        self.block = b''                      # field block that waits for END_HEADERS
        self.streams = {}                     # stream id -> splitter

    def next(self):                           # -> the next whole frame, or None
        size = 9 + int.from_bytes(self.buf[:3], 'big')
        if self.offset == 0 and self.buf[:3] == PREFACE[:3]:
            size = len(PREFACE)
        if len(self.buf) < size:
            return None
        f = h2frame(self.buf[:size], self)
        f.offset = self.offset
        self.buf = self.buf[size:]
        self.offset += size
        return f

# ---- The timeline of a pcap file

class segment:
    def __init__(self, ns, ip):
        tcp = ip[(ip[0] & 15) * 4:]
        self.ns = ns
        self.sport, self.dport, self.seq = struct.unpack_from('>HHI', tcp)
        self.src, self.dst = socket.inet_ntoa(ip[12:16]), socket.inet_ntoa(ip[16:20])
        self.flags = tcp[13]
        self.payload = tcp[(tcp[12] >> 4) * 4:]
        self.frames = []                      # the frames that start in it

class flow:                                   # one direction of a TCP connection
    def __init__(self):
        self.seq = None                       # sequence number of the next byte in order
        self.waiting = []                     # segments after a hole
        self.owners = []                      # (offset of its new bytes in the stream, segment)
        self.reader = reader()

    def gap(self, s):                         # bytes missing before s; < 0: s repeats some
        return (s.seq - self.seq + 2 ** 31) % 2 ** 32 - 2 ** 31

    def add(self, s):
        if self.seq is None:
            self.seq = s.seq + (s.flags >> 1 & 1)                         # SYN counts as one byte
        s.again = self.gap(s) < 0 and len(s.payload) > 0
        self.waiting.append(s)
        self.waiting.sort(key=self.gap)
        while self.waiting and self.gap(self.waiting[0]) <= 0:
            first = self.waiting.pop(0)
            self.take(first, first.payload[-self.gap(first):])

    def take(self, s, new):
        if new:
            self.owners.append((self.reader.offset + len(self.reader.buf), s))
        self.reader.buf += new
        self.seq += len(new)
        f = self.reader.next()
        while f:
            [o for start, o in self.owners if start <= f.offset][-1].frames.append(f)
            f.end = s                         # the segment with its last byte
            f = self.reader.next()

def read_pcap(name):                          # -> the TCP segments, with their frames
    raw = open(name, 'rb').read()
    segments = []
    numbers = {}                              # the two ends -> number of the connection
    flows = {}
    p = 24
    while p < len(raw):
        sec, ns, size = struct.unpack_from('<3I', raw, p)
        packet = raw[p + 16:p + 16 + size]
        p += 16 + size
        if packet[12:14] != b'\x08\x00' or packet[23] != 6:                # not IPv4 with TCP
            continue
        s = segment(sec * 10 ** 9 + ns, packet[14:14 + int.from_bytes(packet[16:18], 'big')])
        segments.append(s)
        s.ms = (s.ns - segments[0].ns) / 1e6
        ends = (s.src, s.sport), (s.dst, s.dport)
        s.conn = numbers.setdefault(frozenset(ends), len(numbers) + 1)
        flows.setdefault(ends, flow()).add(s)
    return segments

def tcp_text(s):
    words = ['%d bytes' % len(s.payload)] if s.payload else []
    words += [name for bit, name in ((2, 'SYN'), (1, 'FIN'), (4, 'RST')) if s.flags & bit]
    if s.flags & 16 and not s.payload:
        words.append('ACK')
    return ' '.join(words + ['again'] * s.again)

def timeline(name, every):
    print('%6s  %4s  %-6s  %-10s  %s' % ('ms', 'conn', 'from', 'tcp', 'frames'))
    for s in read_pcap(name):
        left = '%6.1f  %4d  %-6s  %-10s  ' % (s.ms, s.conn, NAMES.get(s.src, s.src), tcp_text(s))
        lines = []
        for f in s.frames:
            text = show(f, every)
            if f.end is not s:
                text += ', ends at %.1f ms' % f.end.ms
            lines += textwrap.wrap(text, 78, subsequent_indent='  ', break_long_words=False,
                                   break_on_hyphens=False)
        for line in lines or ['']:
            print((left + line).rstrip())
            left = ' ' * len(left)

# ---- A connection for hand-written clients and servers

class conn:
    def __init__(self, sock):
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock = sock
        self.start = time.monotonic()
        self.reader = reader()
        self.end = 'open'

    def send(self, *items):
        try:
            self.sock.sendall(b''.join(items))
        except OSError:
            self.end = 'RST'

    def send_each(self, *items, gap=0):       # gap: seconds after each write
        for item in items:
            self.send(item)
            time.sleep(gap)

    def read(self, until=None, idle=1.0):
        self.sock.settimeout(idle)
        frames = []
        while not frames or not matches(until, frames[-1]):
            f = self.reader.next()
            if f:
                f.ms = (time.monotonic() - self.start) * 1000
                frames.append(f)
                continue
            try:
                chunk = self.sock.recv(65536)
            except socket.timeout:
                break
            except OSError:
                self.end = 'RST'
                break
            if not chunk:
                self.end = 'FIN'
                break
            self.reader.buf += chunk
        return frames

def matches(until, f):
    if isinstance(until, str):
        return f.name == until
    if isinstance(until, int):
        return f.sid == until and (f.type == 3 or f.type < 2 and f.flags & 1)
    return until is not None and until(f)

def connect(host, port):
    return conn(socket.create_connection((host, port)))

def listen(port):
    return socket.create_server(('0.0.0.0', port))

def accept(server):
    return conn(server.accept()[0])

if __name__ == '__main__':
    timeline(sys.argv[1], '--all' in sys.argv)
```

</details>

File Python này có hai cách dùng. Chạy như một lệnh, nó in các frame trong một file pcap theo thời gian. Dùng như một module, nó là client hay server gửi đúng những byte mà lab dựng, và không tự gửi frame nào. Phần frame và HPACK theo đúng cách của [client ở mục 3.2 của note HTTP/2](../../http/version/2/2.md#32-chương-trình-gửi-frame-thô). Phần thêm vào cho gRPC là hàm `message()`, đặt 5 byte trước một message, và class `splitter`, ghép các DATA frame lại thành message (mục 3.3).

Trừ mục 7.2 và phần cuối mục 8.6, các lab chạy HTTP/2 không mã hóa (h2c). Client gửi thẳng frame HTTP/2 vì biết trước server nói HTTP/2, gọi là prior knowledge ([http.md mục 9.3](../../http/http.md#93-chọn-phiên-bản)). Nhờ vậy capture đọc được ngay.

### 2.4. So sánh với HTTP và JSON

gRPC hợp với lời gọi giữa các chương trình mà hai đầu cùng sinh code được từ một file `.proto`. HTTP với JSON hợp với API cho trình duyệt hay cho bên thứ ba, vì bên gọi không cần file `.proto`.

<div align="center">

| Tiêu chí | gRPC | HTTP với JSON |
|:---|:---|:---|
| Mô tả API | File `.proto` là bắt buộc, và code của hai bên sinh ra từ nó | Không bắt buộc, mỗi bên tự viết code đọc và ghi |
| Nhiều message trong một lời gọi | Có sẵn bốn kiểu lời gọi và điều khiển luồng (mục 4) | Ứng dụng tự quy định cách tách message |
| Trình duyệt | Không gọi trực tiếp được, phải qua một proxy | Gọi trực tiếp được |
| Proxy đứng giữa | Phải chuyển tiếp HTTP/2 cùng trailer (mục 5.2) | Proxy HTTP bất kỳ |
| Đọc traffic | Cần Wireshark và file `.proto` (mục 3.1) | Đọc được bằng mắt |

</div>

Trình duyệt không gọi được gRPC vì API của nó không cho chương trình chạm tới frame HTTP/2 ([state-of-grpc-web.md dòng 40-44](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/blog/state-of-grpc-web.md?plain=1#L40-L44)). Trang web dùng gRPC-Web, một biến thể cần một proxy dịch qua lại giữa nó và gRPC ([dòng 50-57](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/blog/state-of-grpc-web.md?plain=1#L50-L57)). Kích thước và thời gian đọc ghi của Protobuf so với JSON ở [mục 8 của note Protobuf](protobuf/protobuf.md#8-so-sánh-với-json).

## 3. Một lời gọi trên HTTP/2

Mục này tách một lời gọi unary ra từng frame, rồi từng byte. Mục 3.1 tới 3.4 đi theo lời gọi trên dây: các frame, header của request, message, rồi phần trả lời. Mục 3.5 và 3.6 thêm hai phần tùy chọn là metadata và nén. Mục 3.7 dùng lại tất cả để viết client và server bằng tay.

### 3.1. Các frame của lời gọi unary

Request của lời gọi unary là một frame HEADERS và một frame DATA. Response là một frame HEADERS, một frame DATA, rồi một frame HEADERS nữa chở kết quả, gọi là trailer. Lab dưới đây gọi `Latest` hai lần trên một channel và bắt gói ở `laptop`:

<details>
<summary>Code (unary.sh)</summary>

```bash
#!/bin/bash
# Two unary calls on one channel, captured on the laptop.
#   unshare --user --map-root-user --net --mount bash unary.sh
. ./office.sh
. ./grpclab.sh
serve server.log 50051 ./server 0.0.0.0:50051
record 1500 unary.pcap
on_laptop ./client 198.51.100.10:50051 latest cpu_temp cpu_temp
wait $capture
stop_server
echo
python3 h2grpc.py unary.pcap
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash unary.sh
# ->    62.4 ms  cpu_temp time_ms=1798156800000 gauge=41.5
# ->    20.7 ms  cpu_temp time_ms=1798156800000 gauge=41.5
# ->
# ->     ms  conn  from    tcp         frames
# ->    0.0     1  laptop  SYN
# ->   20.1     1  web     SYN ACK
# ->   20.2     1  laptop  ACK
# ->   20.4     1  laptop  82 bytes    preface
# ->                                   SETTINGS[0] 36 ENABLE_PUSH=0 MAX_CONCURRENT_STREAMS=0
# ->                                     INITIAL_WINDOW_SIZE=4194304 MAX_FRAME_SIZE=4194304
# ->                                     MAX_HEADER_LIST_SIZE=16384 GRPC_ALLOW_TRUE_BINARY_METADATA=1
# ->                                   WINDOW_UPDATE[0] 4 +4128769
# ->   40.4     1  web     ACK
# ->   40.7     1  web     46 bytes    SETTINGS[0] 24 INITIAL_WINDOW_SIZE=4194304 MAX_FRAME_SIZE=4194304
# ->                                     MAX_HEADER_LIST_SIZE=16384 GRPC_ALLOW_TRUE_BINARY_METADATA=1
# ->                                   WINDOW_UPDATE[0] 4 +4128769
# ->   40.7     1  laptop  ACK
# ->   40.8     1  web     9 bytes     SETTINGS[0] 0 ACK
# ->   40.8     1  laptop  ACK
# ->   40.9     1  laptop  9 bytes     SETTINGS[0] 0 ACK
# ->   41.0     1  laptop  298 bytes   HEADERS[1] 239 :path=/metrics.MetricService/Latest
# ->                                     grpc-accept-encoding="identity, deflate, gzip" grpc-timeout=4960m +6 fields
# ->                                   WINDOW_UPDATE[1] 4 +5
# ->                                   DATA[1] 15 END_STREAM message 10 bytes
# ->                                   WINDOW_UPDATE[0] 4 +5
# ->   61.2     1  web     ACK
# ->   61.4     1  web     17 bytes    PING[0] 8 da17a8a188c88121
# ->   61.5     1  laptop  17 bytes    PING[0] 8 ACK da17a8a188c88121
# ->   61.6     1  web     179 bytes   HEADERS[1] 78 :status=200 grpc-accept-encoding="identity, deflate, gzip" +1
# ->                                     field
# ->                                   DATA[1] 46 message 41 bytes
# ->                                   HEADERS[1] 15 END_STREAM grpc-status=0
# ->                                   WINDOW_UPDATE[0] 4 +15
# ->   61.7     1  laptop  17 bytes    PING[0] 8 6df903472befd20d
# ->   61.9     1  laptop  87 bytes    HEADERS[3] 28 :path=/metrics.MetricService/Latest
# ->                                     grpc-accept-encoding="identity, deflate, gzip" grpc-timeout=5010m +6 fields
# ->                                   WINDOW_UPDATE[3] 4 +5
# ->                                   DATA[3] 15 END_STREAM message 10 bytes
# ->                                   WINDOW_UPDATE[0] 4 +46
# ->   81.9     1  web     ACK
# ->   82.0     1  web     30 bytes    PING[0] 8 ACK 6df903472befd20d
# ->                                   WINDOW_UPDATE[0] 4 +15
# ->   82.1     1  web     77 bytes    HEADERS[3] 3 :status=200 grpc-accept-encoding="identity, deflate, gzip" +1
# ->                                     field
# ->                                   DATA[3] 46 message 41 bytes
# ->                                   HEADERS[3] 1 END_STREAM grpc-status=0
# ->   82.2     1  laptop  ACK
# ->   83.4     1  laptop  FIN ACK
# ->  103.6     1  web     FIN ACK
# ->  103.6     1  laptop  ACK
```

</details>

Hai dòng đầu là của client. Sau đó, mỗi dòng có thời gian là một segment TCP: thời gian tính từ SYN đầu tiên, số thứ tự kết nối, máy gửi và số byte mà segment chở. Cột cuối là các frame bắt đầu trong segment đó, viết dạng `LOẠI[stream] độ_dài`. Độ dài không tính 9 byte header của frame. Vì vậy segment 82 byte gồm lời mở đầu (`preface`) 24 byte, SETTINGS 9 + 36 byte và WINDOW_UPDATE 9 + 4 byte.

Hình dưới đây vẽ lại cả 24 segment, mỗi mũi tên một segment. Mũi tên nét đứt là ACK của TCP, không chở dữ liệu:

<p align="center">
  <img src="images/unary_call.svg" alt="Sơ đồ tuần tự 24 segment TCP của hai lời gọi unary: mở kết nối TCP, trao đổi SETTINGS, lời gọi thứ nhất và lời gọi thứ hai, mỗi giai đoạn một round trip">
</p>

**Thời gian.** Lời gọi đầu mất 62 ms: ba round trip 20 ms và khoảng 2 ms xử lý. Round trip thứ nhất là bắt tay TCP, thứ hai là trao đổi SETTINGS, thứ ba là request và response. Lời gọi sau chỉ mất 21 ms, vì hai việc đầu đã xong. Script dưới đây lặp lại hai lời gọi đó mười lần, mỗi lần với server, client và kết nối mới. Nó cũng đếm các cách dồn frame vào segment:

<details>
<summary>Code (groups.py)</summary>

```python
# How the frames of one side are grouped into TCP segments, over several captures
# of the same calls: one line per grouping with the number of runs that had it.
#   python3 groups.py FILE.pcap...
import collections
import sys
import textwrap
import h2grpc

for side in ('laptop', 'web'):
    seen = collections.Counter()
    for name in sys.argv[1:]:
        groups = []
        for s in h2grpc.read_pcap(name):
            if h2grpc.NAMES[s.src] == side and s.frames:
                groups.append(' '.join(f.name + (' ACK' if f.type in (4, 6) and f.flags & 1 else '')
                                       for f in s.frames))
        seen[' | '.join(groups)] += 1
    print(side)
    for text, runs in seen.most_common():
        print(textwrap.fill('  %2d runs: %s' % (runs, text), 104, subsequent_indent=' ' * 11))
```

</details>

<details>
<summary>Code (unary_ten.sh)</summary>

```bash
#!/bin/bash
# The two calls of unary.sh ten times, each time with a new server, a new client
# and a new capture: the time of each call and the grouping of the frames.
#   unshare --user --map-root-user --net --mount bash unary_ten.sh
. ./office.sh
. ./grpclab.sh
runs=$(seq 10)
for i in $runs; do
    serve server.log 50051 ./server 0.0.0.0:50051
    record 700 ten_$i.pcap
    on_laptop ./client 198.51.100.10:50051 latest cpu_temp cpu_temp > ten_$i.log
    wait $capture
    stop_server
done
for line in 1 2; do
    for i in $runs; do sed -n "${line}p" ten_$i.log; done | sort -n |
        awk -v call=$line '{ t[NR] = $1 } END {
            printf "call %d: min %.0f, median %.0f, max %.0f ms\n", call, t[1], (t[5] + t[6]) / 2, t[NR] }'
done
echo
python3 groups.py ten_*.pcap
echo
for i in $runs; do
    python3 h2grpc.py ten_$i.pcap | grep -o 'grpc-timeout=[0-9A-Za-z]*' | paste -s -d ' '
done | sort | uniq -c
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash unary_ten.sh
# -> call 1: min 62, median 62, max 66 ms
# -> call 2: min 20, median 21, max 21 ms
# ->
# -> laptop
# ->   10 runs: preface SETTINGS WINDOW_UPDATE | SETTINGS ACK | HEADERS WINDOW_UPDATE DATA WINDOW_UPDATE |
# ->            PING ACK | PING | HEADERS WINDOW_UPDATE DATA WINDOW_UPDATE
# -> web
# ->    6 runs: SETTINGS WINDOW_UPDATE | SETTINGS ACK | PING | HEADERS DATA HEADERS WINDOW_UPDATE | PING ACK
# ->            | HEADERS DATA HEADERS WINDOW_UPDATE
# ->    4 runs: SETTINGS WINDOW_UPDATE | SETTINGS ACK | PING | HEADERS DATA HEADERS WINDOW_UPDATE | PING ACK
# ->            WINDOW_UPDATE | HEADERS DATA HEADERS
# ->
# ->      10 grpc-timeout=4960m grpc-timeout=5010m
```

</details>

Qua mười lần, lời gọi đầu mất 62 tới 66 ms (trung vị 62), lời gọi sau mất 20 tới 21 ms (trung vị 21). `laptop` gửi các frame theo cùng một thứ tự và cùng một cách dồn ở cả mười lần. `web` chỉ khác nhau ở WINDOW_UPDATE cuối cùng: sáu lần nó đi cùng response, bốn lần đi cùng PING ACK. Dòng cuối là giá trị `grpc-timeout` của hai lời gọi, và mục 6.1 giải thích chúng.

**Chờ SETTINGS của server.** Client của gRPC chỉ gửi request sau khi nhận được SETTINGS của server. HTTP/2 không đòi điều này: client được gửi request ngay sau lời mở đầu của mình ([RFC 9113 mục 3.4](https://www.rfc-editor.org/rfc/rfc9113#section-3.4)). Quy tắc nằm trong chttp2, phần cài đặt HTTP/2 mặc định của C-core. C-core là thư viện lõi mà gRPC cho C++, Python, Ruby và PHP dùng chung ([README.md dòng 80-93](https://github.com/grpc/grpc/blob/v1.86.1/README.md?plain=1#L80-L93)). Khi SETTINGS tới, chttp2 xếp SETTINGS ACK vào hàng đợi, rồi mới báo cho channel rằng kết nối đã sẵn sàng ([frame_settings.cc dòng 146-150](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/frame_settings.cc#L146-L150), [chttp2_connector.cc dòng 186-190](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/client/chttp2_connector.cc#L186-L190)).

Để thấy quy tắc đó, lab sau đổi đúng một điều. Server viết bằng Python gửi SETTINGS trễ 100 ms, rồi trả mã `UNIMPLEMENTED` cho mọi request:

<details>
<summary>Code (late_settings.py)</summary>

```python
# A server that sends its SETTINGS frame 100 ms after it has accepted the
# connection, then ends every call at once with UNIMPLEMENTED (12).
#   python3 late_settings.py
import time
import h2grpc

c = h2grpc.accept(h2grpc.listen(50051))
time.sleep(0.1)
c.send(h2grpc.settings())
while c.end == 'open':
    for f in c.read(until='HEADERS'):
        if f.name == 'SETTINGS' and not f.flags & 1:
            c.send(h2grpc.settings(ack=True))
        if f.name == 'HEADERS':
            c.send(h2grpc.headers(f.sid, [(':status', '200'), ('content-type', 'application/grpc'),
                                          ('grpc-status', '12')], end=True))
```

</details>

<details>
<summary>Code (late_settings.sh)</summary>

```bash
#!/bin/bash
# When does the C++ client send its first request? The server waits 100 ms
# before it sends SETTINGS.
#   unshare --user --map-root-user --net --mount bash late_settings.sh
. ./office.sh
. ./grpclab.sh
serve late_settings.log 50051 python3 late_settings.py
record 1500 late_settings.pcap
on_laptop ./client 198.51.100.10:50051 latest cpu_temp
wait $capture
stop_server
echo
python3 h2grpc.py late_settings.pcap
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash late_settings.sh
# ->   162.2 ms  UNIMPLEMENTED:
# ->
# ->     ms  conn  from    tcp         frames
# ->    0.0     1  laptop  SYN
# ->   20.1     1  web     SYN ACK
# ->   20.2     1  laptop  ACK
# ->   20.4     1  laptop  82 bytes    preface
# ->                                   SETTINGS[0] 36 ENABLE_PUSH=0 MAX_CONCURRENT_STREAMS=0
# ->                                     INITIAL_WINDOW_SIZE=4194304 MAX_FRAME_SIZE=4194304
# ->                                     MAX_HEADER_LIST_SIZE=16384 GRPC_ALLOW_TRUE_BINARY_METADATA=1
# ->                                   WINDOW_UPDATE[0] 4 +4128769
# ->   40.4     1  web     ACK
# ->  140.7     1  web     9 bytes     SETTINGS[0] 0
# ->  140.7     1  laptop  ACK
# ->  141.0     1  laptop  9 bytes     SETTINGS[0] 0 ACK
# ->  141.2     1  laptop  298 bytes   HEADERS[1] 239 :path=/metrics.MetricService/Latest
# ->                                     grpc-accept-encoding="identity, deflate, gzip" grpc-timeout=4860m +6 fields
# ->                                   WINDOW_UPDATE[1] 4 +5
# ->                                   DATA[1] 15 END_STREAM message 10 bytes
# ->                                   WINDOW_UPDATE[0] 4 +5
# ->  161.1     1  web     ACK
# ->  161.2     1  web     ACK
# ->  161.4     1  web     9 bytes     SETTINGS[0] 0 ACK
# ->  161.4     1  web     57 bytes    HEADERS[1] 48 END_STREAM :status=200 grpc-status=12 +1 field
# ->  161.5     1  laptop  ACK
# ->  162.8     1  laptop  FIN ACK
# ->  184.0     1  web     FIN ACK
# ->  184.0     1  laptop  ACK
```

</details>

SETTINGS tới lúc 140.7 ms thay vì 40.7 ms. Request rời client lúc 141.2 ms, và lời gọi mất 162 ms. Giá trị `grpc-timeout` cũng giảm từ `4960m` xuống `4860m`, vì nó chở số mili giây còn lại trước deadline (mục 6.1). Dòng `UNIMPLEMENTED:` không có câu mô tả vì server này chỉ gửi mã.

**SETTINGS.** Hai bên gửi các tham số sau, dấu `-` là không gửi:

<div align="center">

| Tham số | Client | Server | Ý nghĩa |
|:---|---:|---:|:---|
| `ENABLE_PUSH` | 0 | - | Server không được dùng PUSH_PROMISE |
| `MAX_CONCURRENT_STREAMS` | 0 | - | Server không được mở stream |
| `INITIAL_WINDOW_SIZE` | 4194304 | 4194304 | Cửa sổ ban đầu của mỗi stream là 4 MiB (mục 4.2) |
| `MAX_FRAME_SIZE` | 4194304 | 4194304 | Nhận được frame dài tới 4 MiB (mục 3.3) |
| `MAX_HEADER_LIST_SIZE` | 16384 | 16384 | Nhận khối header tới 16 KiB (mục 3.5) |
| `GRPC_ALLOW_TRUE_BINARY_METADATA` | 1 | 1 | Nhận metadata nhị phân không qua base64 (mục 3.5) |

</div>

Hai tham số đầu chỉ client gửi, bốn tham số sau cả hai bên gửi ([chttp2_transport.cc dòng 800-805](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L800-L805)). `INITIAL_WINDOW_SIZE` và `MAX_FRAME_SIZE` bằng nhau vì phần điều khiển luồng tính cả hai từ một con số ([flow_control.cc dòng 297-317](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/flow_control.cc#L297-L317)). Tham số cuối là của riêng gRPC, mang số hiệu 0xfe03 ([http2_settings.h dòng 47](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/http2_settings.h#L47), [dòng 129-131](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/http2_settings.h#L129-L131)). chttp2 không gửi tham số nào bằng giá trị mặc định của HTTP/2, trừ cửa sổ ban đầu trong frame đầu tiên ([http2_settings.cc dòng 33-65](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/http2_settings.cc#L33-L65)). Vì vậy, khi server không gửi `MAX_CONCURRENT_STREAMS`, nó không giới hạn số stream của client (mục 7.3).

**WINDOW_UPDATE.** Frame `WINDOW_UPDATE[0] +4128769` của mỗi bên đưa cửa sổ của cả kết nối lên 65535 + 4128769 = 4194304, cũng 4 MiB. SETTINGS không đổi được cửa sổ này ([note HTTP/2 mục 4.2](../../http/version/2/2.md#42-settings-và-window_update-đầu-tiên)). Các WINDOW_UPDATE còn lại:

- `WINDOW_UPDATE[1] +5` đi cùng request đầu tiên, dù cửa sổ 4 MiB của stream còn nguyên. Khi ứng dụng đang chờ đọc, chttp2 giữ cửa sổ của stream bằng giá trị ban đầu cộng số byte mà ứng dụng đang chờ, và cộng tối đa 1 MiB ([flow_control.cc dòng 365-380](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/flow_control.cc#L365-L380), [flow_control.h dòng 57-58](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/flow_control.h#L57-L58)). Ở đây client chờ response, và thứ đầu tiên nó cần là 5 byte đứng trước message (mục 3.3, [chttp2_transport.cc dòng 2409-2411](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L2409-L2411)). Vì vậy nó mở thêm đúng 5 byte. `WINDOW_UPDATE[0] +5` cùng segment cộng 5 byte đó vào cửa sổ của kết nối.
- `WINDOW_UPDATE[0] +15` của server trả lại 15 byte DATA của request.
- `WINDOW_UPDATE[0] +46` của client gồm 41 byte trả lại và 5 byte mở thêm cho stream 3. Response đầu có 46 byte DATA, nhưng 5 byte trong đó đã được mở từ trước.

**PING.** Hai PING trong capture không phải để giữ kết nối sống. chttp2 dùng chúng để đo tích băng thông và độ trễ (bandwidth-delay product, BDP), tức số byte nằm trên đường khi bên kia gửi hết tốc độ. Khi một DATA frame tới mà chưa có phép đo nào đang chạy, bên nhận gửi PING, rồi đếm số byte DATA tới trong lúc chờ PING ACK ([parsing.cc dòng 571-581](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/parsing.cc#L571-L581)). Từ số đếm trong một round trip đó, nó ước lượng BDP và nới cửa sổ (mục 4.2). Thư viện tự in các bước này khi bật trace `bdp_estimator`:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Why the client sends a PING: the trace of its bandwidth-delay product (BDP)
# estimator during the two calls of unary.sh.
#   unshare --user --map-root-user --net --mount bash bdp_trace.sh
. ./office.sh
. ./grpclab.sh
serve server.log 50051 ./server 0.0.0.0:50051
on_laptop env GRPC_VERBOSITY=debug GRPC_TRACE=bdp_estimator \
    ./client 198.51.100.10:50051 latest cpu_temp cpu_temp > bdp_trace.log 2>&1
stop_server
grep -o 'bdp\[.*' bdp_trace.log               # without time of day and thread id
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash bdp_trace.sh
# -> bdp[ipv4:198.51.100.10:50051]:sched acc=0 est=65536
# -> bdp[ipv4:198.51.100.10:50051]:start acc=46 est=65536
# -> bdp[ipv4:198.51.100.10:50051]:complete acc=92 est=65536 dt=0.0206329 bw=0.0356712Mbs bw_est=0Mbs
```

</details>

`est` là ước lượng hiện tại, bắt đầu từ 65536 byte. `acc` là số byte DATA đã đếm. PING rời client khi đã đếm 46 byte của response đầu. PING ACK về sau `dt` = 20.6 ms, một round trip. Lúc đó `acc` là 92, vì response thứ hai tới gần như cùng lúc với PING ACK. Ở lần chạy nào client đọc PING ACK trước response thứ hai thì `acc` chỉ gồm response đầu, tức 46. `bw` là `acc` chia cho `dt`, tính bằng Mbit/s. Ước lượng chỉ tăng khi `acc` vượt hai phần ba của `est` ([bdp_estimator.cc dòng 56-57](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/transport/bdp_estimator.cc#L56-L57)), nên các lời gọi nhỏ này không làm nó đổi.

**Đóng kết nối.** Client đóng channel khi chương trình kết thúc. Trên dây chỉ có FIN của TCP lúc 83.4 ms, không có GOAWAY.

**Xem bằng Wireshark.** File capture này mở được bằng Wireshark sau hai bước cấu hình. Thứ nhất, chỉ cho Wireshark rằng TCP port 50051 là HTTP2, trong Analyze > Decode As. Thứ hai, thêm thư mục chứa file `.proto` vào Preferences > Protocols > Protobuf > Protobuf search paths, để thấy tên field thay vì số hiệu. Wireshark 3.6 không đọc được `edition = "2024"`. Khi đó dùng một bản sao của hai file `.proto` với dòng đầu là `syntax = "proto3";`, vì số hiệu và kiểu của các field không đổi. Hình dưới đây là response đầu tiên:

<p align="center">
  <img src="images/unary_wireshark.svg" alt="Cửa sổ Wireshark với các frame của unary.pcap, và chi tiết của response đầu tiên: HEADERS, DATA, trailer grpc-status 0 và các field của Sample">
</p>

Segment được chọn có đủ các phần của response: HEADERS với `:status` 200, DATA 46 byte, trailer `grpc-status: 0`, rồi WINDOW_UPDATE. Wireshark tách 46 byte DATA thành cờ nén, độ dài 41 và message `Sample`. Ba mục sau đọc từng phần của lời gọi ở mức byte.

### 3.2. Header của request

Chương trình dưới đây in các frame HEADERS và DATA của một file capture theo từng field. Lệnh đầu tiên đọc hai request của lab trên:

<details>
<summary>Code</summary>

```python
# Prints the HEADERS and DATA frames that one side sent on some streams, byte by
# byte: every item of a field block with its offset, its length, its bytes, its
# HPACK form and the field; every gRPC message with its prefix.
#   python3 field_bytes.py FILE.pcap laptop|web STREAM...
# Of a long literal only the bytes around the strings are shown: the first byte,
# the length of a new name, the length of the value ("40 02 .. 08 ..").
import sys
import urllib.parse
import h2grpc

def short(raw):
    if len(raw) <= 6:
        return raw.hex(' ')
    index, p = h2grpc.get_int(raw, 0, 6 if raw[0] & 0x40 else 4)
    text = raw[:p].hex(' ')
    for _ in range(1 if index else 2):        # the value, or a new name and the value
        length, start = h2grpc.get_int(raw, p, 7)
        text += ' ' + raw[p:start].hex(' ') + ' ..'
        p = start + length
    return text

def print_fields(f):
    print('  %3s %4s  %-15s  %-22s  %s' % ('at', 'len', 'bytes', 'form', 'field'))
    for at, raw, form, name, value in f.parts:
        field = '' if name is None else '%s: %s' % (name, h2grpc.quote(value))
        print('  %3d %4d  %-15s  %-22s  %s' % (at, len(raw), short(raw), form, field))
        if name == 'grpc-message' and '%' in value:
            print('  %48s  decoded: %s' % ('', h2grpc.quote(urllib.parse.unquote_to_bytes(value))))

def print_message(content):                   # these labs send one whole message per DATA frame
    print('  prefix   %s  flag %d, length %d' % (
        content[:5].hex(' '), content[0], int.from_bytes(content[1:5], 'big')))
    label = 'message'
    for i in range(5, len(content), 24):
        print('  %-7s  %s' % (label, content[i:i + 24].hex(' ')))
        label = ''

sender = sys.argv[2]
streams = [int(s) for s in sys.argv[3:]]
for s in h2grpc.read_pcap(sys.argv[1]):
    for f in s.frames:
        if h2grpc.NAMES[s.src] != sender or f.sid not in streams or f.type > 1:
            continue
        print('%s[%d] length %d%s' % (f.name, f.sid, f.length, ' END_STREAM' * (f.flags & 1)))
        if f.type == 1:
            print_fields(f)
        elif f.content:
            print_message(f.content)
```

</details>

<details>
<summary>Output</summary>

```bash
python3 field_bytes.py unary.pcap laptop 1 3
# -> HEADERS[1] length 239
# ->    at  len  bytes            form                    field
# ->     0   37  40 05 .. 1d ..   literal new name added  :path: /metrics.MetricService/Latest
# ->    37   32  40 0a .. 13 ..   literal new name added  :authority: 198.51.100.10:50051
# ->    69    1  83               indexed 3               :method: POST
# ->    70    1  86               indexed 6               :scheme: http
# ->    71   31  40 0c .. 10 ..   literal new name added  content-type: application/grpc
# ->   102   13  40 02 .. 08 ..   literal new name added  te: trailers
# ->   115   46  40 14 .. 17 ..   literal new name added  grpc-accept-encoding: "identity, deflate, gzip"
# ->   161   20  40 0c .. 05 ..   literal new name added  grpc-timeout: 4960m
# ->   181   58  40 0a .. 2d ..   literal new name added  user-agent: "grpc-c++/1.86.1 grpc-c/59.0.0 (linux; chttp2)"
# -> DATA[1] length 15 END_STREAM
# ->   prefix   00 00 00 00 0a  flag 0, length 10
# ->   message  0a 08 63 70 75 5f 74 65 6d 70
# -> HEADERS[3] length 28
# ->    at  len  bytes            form                    field
# ->     0    1  c4               indexed 68              :path: /metrics.MetricService/Latest
# ->     1    1  c3               indexed 67              :authority: 198.51.100.10:50051
# ->     2    1  83               indexed 3               :method: POST
# ->     3    1  86               indexed 6               :scheme: http
# ->     4    1  c2               indexed 66              content-type: application/grpc
# ->     5    1  c1               indexed 65              te: trailers
# ->     6    1  c0               indexed 64              grpc-accept-encoding: "identity, deflate, gzip"
# ->     7   20  40 0c .. 05 ..   literal new name added  grpc-timeout: 5010m
# ->    27    1  bf               indexed 63              user-agent: "grpc-c++/1.86.1 grpc-c/59.0.0 (linux; chttp2)"
# -> DATA[3] length 15 END_STREAM
# ->   prefix   00 00 00 00 0a  flag 0, length 10
# ->   message  0a 08 63 70 75 5f 74 65 6d 70
```

</details>

Mỗi dòng của HEADERS là một field: vị trí trong khối, độ dài, các byte, cách biểu diễn trong HPACK, rồi tên và giá trị. Với field dài, cột `bytes` chỉ giữ byte đầu, độ dài của tên và độ dài của giá trị. Ví dụ dòng đầu là byte `40`, tên dài 5 byte và giá trị dài 0x1d = 29 byte. Cả field dài 1 + 1 + 5 + 1 + 29 = 37 byte.

<div align="center">

| Field | Ý nghĩa | Server C++ làm gì với nó |
|:---|:---|:---|
| `:path` | Method được gọi (mục 2.1) | Tìm method theo nó. Thiếu thì từ chối |
| `:authority` | Tên hay địa chỉ của server | Thiếu thì từ chối |
| `:method` | `POST` với mọi lời gọi | Khác `POST` thì từ chối |
| `:scheme` | `http`, hay `https` khi có TLS | Thiếu hay sai thì từ chối |
| `content-type` | `application/grpc`, có thể thêm đuôi như `+proto` | Không kiểm tra |
| `te` | `trailers` | Thiếu hay khác thì từ chối |
| `grpc-accept-encoding` | Các cách nén mà client giải được | Lưu lại. Chỉ dùng khi ứng dụng đặt mức nén (mục 3.6) |
| `grpc-timeout` | Thời gian còn lại trước deadline (mục 6.1) | Đặt deadline cho lời gọi |
| `user-agent` | Tên và phiên bản của thư viện | Chuyển cho ứng dụng (mục 3.5) |

</div>

Các phép từ chối nằm trong một hàm ([http_server_filter.cc dòng 74-139](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/filters/http/server/http_server_filter.cc#L74-L139)). Mục 3.7 gửi request thiếu từng field để xem server trả lời gì. Hai field cần nói thêm:

- `te: trailers` dùng để phát hiện proxy không tương thích ([PROTOCOL-HTTP2.md dòng 30](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L30)). Kết quả của lời gọi nằm trong trailer (mục 3.4), nên proxy nào bỏ trailer là bỏ mất kết quả.
- `grpc-timeout: 5010m` lớn hơn deadline 5 giây, vì client làm tròn lên (mục 6.1).

Khối HEADERS của lời gọi đầu dài 239 byte, của lời gọi sau chỉ 28 byte. Bảy field của lời gọi đầu được thêm vào bảng động của HPACK ([note HPACK mục 6.1](../../http/version/2/hpack/hpack.md#61-không-gian-index)). Sáu field trong đó quay lại ở lời gọi sau, mỗi field một byte. Chỉ `grpc-timeout` phải ghi lại đầy đủ, vì giá trị của nó đã đổi. chttp2 chỉ dùng bảng tĩnh cho `:method`, `:scheme` và `:status` ([hpack_encoder.cc dòng 430-500](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/hpack_encoder.cc#L430-L500)). Vì vậy cả `:path` và `:authority` cũng được ghi thành tên mới, dù bảng tĩnh có sẵn hai tên này.

### 3.3. Tiền tố độ dài của message

Trước mỗi message có 5 byte: một byte cờ nén, rồi bốn byte độ dài theo big-endian ([PROTOCOL-HTTP2.md dòng 95-97](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L95-L97)). DATA của request ở trên có đúng một message:

<div align="center">

| Offset | Độ dài | Byte | Ý nghĩa |
|---:|---:|:---|:---|
| 0 | 1 | `00` | Cờ nén: 0 là không nén, 1 là nén theo `grpc-encoding` (mục 3.6) |
| 1 | 4 | `00 00 00 0a` | Độ dài của message: 10 byte |
| 5 | 10 | `0a 08 63 70 75 5f 74 65 6d 70` | Message: field 1 dài 8 byte, chuỗi `cpu_temp` |

</div>

Bên nhận cần độ dài vì byte Protobuf không tự cho biết message kết thúc ở đâu ([note Protobuf mục 7.4](protobuf/protobuf.md#74-nhiều-message-trong-một-luồng)).

**Ranh giới của message không liên quan tới ranh giới của DATA frame** ([PROTOCOL-HTTP2.md dòng 212](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L212)). Một frame chở được nhiều message, và một message trải được qua nhiều frame. Bên nhận phải nối nội dung các DATA frame thành một dãy byte, rồi cắt dãy đó theo các tiền tố. Lab sau dùng một client viết tay để gửi cùng ba message tới `Report`. Mỗi lần, nó cắt 96 byte đó thành DATA frame theo một cách khác:

<details>
<summary>Code (cut_client.py)</summary>

```python
# A hand-written gRPC client: the same bytes of a call, cut into DATA frames in
# different ways.
#   python3 cut_client.py ADDRESS cuts   Report with three samples, five ways,
#                                        then a Latest that ends too early
#   python3 cut_client.py ADDRESS big    Report with one sample of about 40 KB,
#                                        then Latest of the same sample
import struct
import sys
import h2grpc

def varint(n):
    out = b''
    while n > 0x7f:
        out += bytes([n & 0x7f | 0x80])
        n >>= 7
    return out + bytes([n])

def field(number, payload):                   # a length-delimited Protobuf field
    return varint(number << 3 | 2) + varint(len(payload)) + payload

def disk_sample(i):                           # name, time_ms and gauge, like ./client report
    return (field(1, b'disk_free') + b'\x10' + varint(1798156800000 + i * 1000)
            + b'\x29' + struct.pack('<d', 80 - i))

def big_sample():                             # a histogram with 4500 bounds and 4501 counts
    bounds = b''.join(struct.pack('<d', i) for i in range(4500))
    histogram = field(1, bounds) + field(2, b'\x01' * 4501)
    return field(1, b'latency') + b'\x10' + varint(1798156800000) + field(7, histogram)

def connect(host):                            # returns after the server's SETTINGS
    c = h2grpc.connect(host, 50051)
    c.send(h2grpc.PREFACE, h2grpc.settings())
    c.read(until='SETTINGS')
    c.send(h2grpc.settings(ack=True))
    return c

def call(c, sid, method, contents):           # one DATA frame per item of contents
    fields = [(':method', 'POST'), (':scheme', 'http'),
              (':path', '/metrics.MetricService/' + method), (':authority', 'lab'),
              ('te', 'trailers'), ('content-type', 'application/grpc')]
    frames = [h2grpc.data(sid, part) for part in contents[:-1]]
    frames.append(h2grpc.data(sid, contents[-1], end=True))
    c.send(h2grpc.headers(sid, fields), *frames)
    last = c.read(until=sid)[-1]
    answer = c.reader.streams.get(sid, h2grpc.splitter())
    return [payload for flag, payload in answer.messages], h2grpc.show(last)

def cuts(host):
    whole = [h2grpc.message(disk_sample(i)) for i in range(3)]
    stream = b''.join(whole)
    ways = [('one DATA frame', [stream]),
            ('one per message', whole),
            ('7 bytes each', [stream[i:i + 7] for i in range(0, len(stream), 7)]),
            ('5 bytes missing', [stream[:-5]]),
            ('ends in a prefix', [stream[:-len(whole[2]) + 3]])]
    print('one message with its prefix: %d bytes, all three: %d' % (len(whole[0]), len(stream)))
    for label, parts in ways:
        c = connect(host)
        messages, status = call(c, 1, 'Report', parts)
        print('\n%s: DATA %s' % (label, ' '.join(str(len(p)) for p in parts)))
        for m in messages:
            print('  accepted %d' % m[1])     # ReportSummary: tag 08, then the number
        print('  ' + status)
        c.sock.close()
    c = connect(host)
    request = h2grpc.message(field(1, b'cpu_temp'))[:-5]
    messages, status = call(c, 1, 'Latest', [request])
    print('\nLatest, 5 bytes missing: DATA %d\n  %s' % (len(request), status))
    c.sock.close()

def big(host):
    sample = big_sample()
    c = connect(host)
    messages, status = call(c, 1, 'Report', [h2grpc.message(sample)])
    print('Report of %d bytes: %s' % (len(sample), status))
    messages, status = call(c, 3, 'Latest', [h2grpc.message(field(1, b'latency'))])
    print('Latest: the same bytes: %s, %s' % (messages[-1] == sample, status))
    c.sock.close()

if sys.argv[2] == 'cuts':
    cuts(sys.argv[1])
else:
    big(sys.argv[1])
```

</details>

<details>
<summary>Code (cuts.sh)</summary>

```bash
#!/bin/bash
# The same three messages in different DATA frames.
#   unshare --user --map-root-user --net --mount bash cuts.sh
. ./office.sh
. ./grpclab.sh
serve server.log 50051 ./server 0.0.0.0:50051
record 3000 cuts.pcap
on_laptop python3 cut_client.py 198.51.100.10 cuts
wait $capture
stop_server
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash cuts.sh
# -> one message with its prefix: 32 bytes, all three: 96
# ->
# -> one DATA frame: DATA 96
# ->   accepted 3
# ->   HEADERS[1] 15 END_STREAM grpc-status=0
# ->
# -> one per message: DATA 32 32 32
# ->   accepted 3
# ->   HEADERS[1] 15 END_STREAM grpc-status=0
# ->
# -> 7 bytes each: DATA 7 7 7 7 7 7 7 7 7 7 7 7 7 5
# ->   accepted 3
# ->   HEADERS[1] 15 END_STREAM grpc-status=0
# ->
# -> 5 bytes missing: DATA 91
# ->   accepted 2
# ->   HEADERS[1] 15 END_STREAM grpc-status=0
# ->
# -> ends in a prefix: DATA 67
# ->   accepted 2
# ->   HEADERS[1] 15 END_STREAM grpc-status=0
# ->
# -> Latest, 5 bytes missing: DATA 10
# ->   HEADERS[1] 101 END_STREAM :status=200 grpc-status=13 grpc-message="Couldn't initialize byte buffer reader" +1 field
```

</details>

Hình dưới đây đặt năm cách cắt cạnh nhau, cùng số message mà server nhận được:

<p align="center">
  <img src="images/message_frames.svg" alt="Cùng 96 byte của ba message được cắt thành DATA frame theo năm cách. Ba cách đủ byte cho 3 message, hai cách thiếu byte cho 2 message">
</p>

Ba cách đầu cho cùng kết quả `accepted 3`. Với frame 7 byte, ranh giới của frame rơi vào giữa tiền tố và giữa message, nhưng server không bị ảnh hưởng. Nó chờ đủ 5 byte tiền tố, rồi chờ đủ số byte mà tiền tố ghi ([frame_data.cc dòng 88-150](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/frame_data.cc#L88-L150)).

Hai cách sau kết thúc stream khi message thứ ba chưa đủ byte, và server **không báo lỗi**. Nó bỏ phần dở dang rồi báo hết message, giống như khi client kết thúc đúng cách ([chttp2_transport.cc dòng 2384-2388](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L2384-L2388)). Hàm `Read` trả `false`, và client nhận `OK` với `accepted 2`. Lỗi này đến từ một client viết sai: chttp2 chỉ kết thúc stream khi đã gửi hết các byte đang chờ ([writing.cc dòng 422-424](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/writing.cc#L422-L424)). Ứng dụng muốn biết có mất message hay không phải tự so số lượng, như `ReportSummary` cho phép.

Với lời gọi unary thì cùng lỗi đó được báo ra. Phần cuối của Output gửi `Latest` với request thiếu 5 byte. Handler cần đúng một message mà không có message nào, nên client nhận mã 13 (`INTERNAL`) với câu `Couldn't initialize byte buffer reader` ([proto_buffer_reader.h dòng 55-59](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/support/proto_buffer_reader.h#L55-L59)).

**Message lớn.** Message dài hơn `MAX_FRAME_SIZE` của bên nhận phải trải qua nhiều frame. Lab sau gửi một số đo dài 40528 byte lên server, rồi đọc lại bằng hai client. Client viết tay (kết nối 1) không gửi `MAX_FRAME_SIZE`, nên giới hạn là giá trị mặc định 16384. Client C++ (kết nối 2) cho phép 4 MiB:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# One message of about 40 KB, read by a client that announces no MAX_FRAME_SIZE
# (connection 1) and by the C++ client (connection 2).
#   unshare --user --map-root-user --net --mount bash big_answer.sh
. ./office.sh
. ./grpclab.sh
serve server.log 50051 ./server 0.0.0.0:50051
record 2000 big_answer.pcap
on_laptop python3 cut_client.py 198.51.100.10 big
on_laptop ./client 198.51.100.10:50051 latest latency
wait $capture
stop_server
echo
python3 - big_answer.pcap <<'END'
import sys
import h2grpc
for s in h2grpc.read_pcap(sys.argv[1]):
    for f in s.frames:
        text = h2grpc.show(f)
        if f.name == 'SETTINGS':
            text = 'SETTINGS MAX_FRAME_SIZE=%s' % dict(f.settings).get(5, 'absent')
        if f.end is not s:
            text += ', ends at %.1f' % f.end.ms
        if f.name == 'DATA' or f.name == 'SETTINGS' and not f.flags & 1:
            print('%6.1f  %d  %-6s  %s' % (s.ms, s.conn, h2grpc.NAMES[s.src], text))
END
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash big_answer.sh
# -> Report of 40528 bytes: HEADERS[1] 15 END_STREAM grpc-status=0
# -> Latest: the same bytes: True, HEADERS[3] 1 END_STREAM grpc-status=0
# ->    83.3 ms  latency time_ms=1798156800000 gauge=0.0
# ->
# ->   20.2  1  laptop  SETTINGS MAX_FRAME_SIZE=absent
# ->   40.5  1  web     SETTINGS MAX_FRAME_SIZE=4194304
# ->   40.7  1  laptop  DATA[1] 40533 END_STREAM message 40528 bytes, ends at 60.9
# ->   82.3  1  web     DATA[1] 7 message 2 bytes
# ->   82.6  1  laptop  DATA[3] 14 END_STREAM message 9 bytes
# ->  103.6  1  web     DATA[3] 16384 message 1 bytes 0-16378 of 40528, ends at 123.8
# ->  123.8  1  web     DATA[3] 16384 message 1 bytes 16379-32762 of 40528, ends at 123.8
# ->  123.8  1  web     DATA[3] 7765 message 1 bytes 32763-40527 of 40528, ends at 123.8
# ->  155.7  2  laptop  SETTINGS MAX_FRAME_SIZE=4194304
# ->  176.0  2  web     SETTINGS MAX_FRAME_SIZE=4194304
# ->  176.3  2  laptop  DATA[1] 14 END_STREAM message 9 bytes
# ->  196.9  2  web     DATA[1] 40533 message 40528 bytes, ends at 217.1
```

</details>

Cụm `ends at` cho biết lúc byte cuối của frame tới, khi frame trải qua nhiều segment. Client viết tay nhận ba frame dài 16384 + 16384 + 7765 = 40533 byte, tức 5 byte tiền tố và 40528 byte message. Client C++ nhận cả 40533 byte trong một frame. Số đo này chứa histogram thay vì `gauge`, nên client in giá trị mặc định 0.0.

Lời gọi của client C++ mất 83 ms thay vì 62 ms. Kết nối TCP mới chỉ được gửi 10 segment, tức 14480 byte, trước ACK đầu tiên ([congestion.md](../../../transport/tcp/congestion/congestion.md)). Response dài hơn mức đó nên cần thêm một round trip.

### 3.4. Header và trailer của response

Cùng chương trình đó đọc phần trả lời của hai lời gọi ở mục 3.1:

<details>
<summary>Output</summary>

```bash
python3 field_bytes.py unary.pcap web 1 3
# -> HEADERS[1] length 78
# ->    at  len  bytes            form                    field
# ->     0    1  88               indexed 8               :status: 200
# ->     1   31  40 0c .. 10 ..   literal new name added  content-type: application/grpc
# ->    32   46  40 14 .. 17 ..   literal new name added  grpc-accept-encoding: "identity, deflate, gzip"
# -> DATA[1] length 46
# ->   prefix   00 00 00 00 29  flag 0, length 41
# ->   message  0a 08 63 70 75 5f 74 65 6d 70 10 80 a0 fd d3 aa 34 1a 0b 0a 04 68 6f 73
# ->            74 12 03 77 65 62 20 03 29 00 00 00 00 00 c0 44 40
# -> HEADERS[1] length 15 END_STREAM
# ->    at  len  bytes            form                    field
# ->     0   15  40 0b .. 01 ..   literal new name added  grpc-status: 0
# -> HEADERS[3] length 3
# ->    at  len  bytes            form                    field
# ->     0    1  88               indexed 8               :status: 200
# ->     1    1  c0               indexed 64              content-type: application/grpc
# ->     2    1  bf               indexed 63              grpc-accept-encoding: "identity, deflate, gzip"
# -> DATA[3] length 46
# ->   prefix   00 00 00 00 29  flag 0, length 41
# ->   message  0a 08 63 70 75 5f 74 65 6d 70 10 80 a0 fd d3 aa 34 1a 0b 0a 04 68 6f 73
# ->            74 12 03 77 65 62 20 03 29 00 00 00 00 00 c0 44 40
# -> HEADERS[3] length 1 END_STREAM
# ->    at  len  bytes            form                    field
# ->     0    1  be               indexed 62              grpc-status: 0
```

</details>

Response có ba phần:

- **Header** chở `:status`, `content-type` và `grpc-accept-encoding` của server. `:status` là 200 cho mọi lời gọi, kể cả lời gọi thất bại ([http_server_filter.cc dòng 146](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/filters/http/server/http_server_filter.cc#L146)).
- **DATA** chở tiền tố với độ dài 0x29 = 41, rồi 41 byte của `Sample`.
- **Trailer** là frame HEADERS thứ hai, có END_STREAM. Nó chở `grpc-status: 0`, tức `OK`. Trailer phải có `grpc-status`, cả khi kết quả là `OK` ([PROTOCOL-HTTP2.md dòng 118](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L118)).

Kết quả nằm ở cuối vì server chỉ biết nó sau khi gửi xong các message. Một lời gọi streaming có thể hỏng sau khi nhiều message đã đi, và khi đó `:status` đã gửi từ lâu. Ở lời gọi sau, header chỉ còn 3 byte và trailer 1 byte, vì các field đã có trong bảng động.

**Lời gọi thất bại.** Khi có lỗi mà chưa có message nào, server gộp header và trailer vào một frame HEADERS có END_STREAM. Đặc tả gọi dạng này là Trailers-Only ([PROTOCOL-HTTP2.md dòng 106-109](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L106-L109)). Lab sau hỏi ba tên mà server không có. Tên thứ hai có dấu `%`, tên thứ ba có chữ tiếng Việt:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Three calls that fail at once: an unknown name, then two names whose error
# message needs percent-encoding, "%" and Vietnamese letters in UTF-8.
#   unshare --user --map-root-user --net --mount bash trailers_only.sh
. ./office.sh
. ./grpclab.sh
serve server.log 50051 ./server 0.0.0.0:50051
record 1500 trailers_only.pcap
on_laptop ./client 198.51.100.10:50051 latest fan_speed '100% load' \
    $'nhi\xe1\xbb\x87t \xc4\x91\xe1\xbb\x99' > trailers_only.log
wait $capture
stop_server
head -n 2 trailers_only.log                   # the third line is not ASCII
echo
python3 field_bytes.py trailers_only.pcap web 1 3 5
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash trailers_only.sh
# ->    61.9 ms  NOT_FOUND: no sample named fan_speed
# ->    20.5 ms  NOT_FOUND: no sample named 100% load
# ->
# -> HEADERS[1] length 87 END_STREAM
# ->    at  len  bytes            form                    field
# ->     0    1  88               indexed 8               :status: 200
# ->     1   31  40 0c .. 10 ..   literal new name added  content-type: application/grpc
# ->    32   15  40 0b .. 01 ..   literal new name added  grpc-status: 5
# ->    47   40  00 0c .. 19 ..   literal new name        grpc-message: "no sample named fan_speed"
# -> HEADERS[3] length 45 END_STREAM
# ->    at  len  bytes            form                    field
# ->     0    1  88               indexed 8               :status: 200
# ->     1    1  bf               indexed 63              content-type: application/grpc
# ->     2    1  be               indexed 62              grpc-status: 5
# ->     3   42  00 0c .. 1b ..   literal new name        grpc-message: "no sample named 100%25 load"
# ->                                                     decoded: "no sample named 100% load"
# -> HEADERS[5] length 63 END_STREAM
# ->    at  len  bytes            form                    field
# ->     0    1  88               indexed 8               :status: 200
# ->     1    1  bf               indexed 63              content-type: application/grpc
# ->     2    1  be               indexed 62              grpc-status: 5
# ->     3   60  00 0c .. 2d ..   literal new name        grpc-message: "no sample named nhi%E1%BB%87t %C4%91%E1%BB%99"
# ->                                                     decoded: "no sample named nhi\xe1\xbb\x87t \xc4\x91\xe1\xbb\x99"
```

</details>

`grpc-status: 5` là mã `NOT_FOUND`. `grpc-message` là câu mô tả, ghi theo percent-encoding. Byte từ 0x20 tới 0x7e được giữ nguyên, trừ dấu `%`. Mỗi byte còn lại, và dấu `%`, được ghi thành `%` với hai chữ số hex ([PROTOCOL-HTTP2.md dòng 112-116](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L112-L116)). `100% load` vì vậy thành `100%25 load`.

Tên thứ ba là "nhiệt độ". Ba chữ `ệ`, `đ` và `ộ` chiếm 8 byte trong UTF-8, và mỗi byte thành 3 ký tự. Câu mô tả dài 29 byte thành 29 + 8·2 = 45 ký tự, đúng độ dài 0x2d trong output. Thư viện mã hóa ở server và giải mã ở client, nên ứng dụng chỉ thấy câu gốc.

chttp2 dùng Trailers-Only khi handler chưa gửi message nào và ứng dụng không đặt metadata cho header ([writing.cc dòng 469-477](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/writing.cc#L469-L477)). Client nhận ra dạng này nhờ END_STREAM trên frame HEADERS đầu tiên ([parsing.cc dòng 857-868](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/parsing.cc#L857-L868)).

### 3.5. Metadata

Metadata là các cặp tên và giá trị mà ứng dụng gửi kèm lời gọi, như token xác thực hay mã định danh của request. Chúng đi thành các field của HTTP/2, bên ngoài message. Client gửi metadata trong header của request. Server gửi được ở hai chỗ: metadata đầu (initial metadata) trong header của response, và metadata cuối (trailing metadata) trong trailer.

Server và client dưới đây nhận metadata từ dòng lệnh, và in những gì bên kia gửi tới:

<details>
<summary>Code (meta_common.h)</summary>

```cpp
// Shared by meta_server.cpp and meta_client.cpp: metadata from the command
// line, and metadata on the screen. The value of a "-bin" key is hex in both.
#pragma once
#include <absl/strings/escaping.h>
#include <absl/strings/match.h>
#include <grpcpp/grpcpp.h>

#include <cstdio>
#include <map>
#include <string>

using metadata_map = std::multimap<grpc::string_ref, grpc::string_ref>;

inline std::string value_from_arg(const std::string& key, const std::string& text) {
    std::string bytes;
    if (absl::EndsWith(key, "-bin") && absl::HexStringToBytes(text, &bytes)) return bytes;
    return text;
}

inline void print_metadata(const char* title, const metadata_map& metadata) {
    printf("%s: %zu\n", title, metadata.size());
    for (const auto& [key, value] : metadata) {
        std::string name(key.data(), key.size());
        std::string text(value.data(), value.size());
        if (absl::EndsWith(name, "-bin")) text = absl::BytesToHexString(text);
        else text = '"' + absl::CHexEscape(text) + '"';
        if (text.size() > 80) text = std::to_string(value.size()) + " bytes";
        printf("  %s: %s\n", name.c_str(), text.c_str());
    }
    fflush(stdout);
}
```

</details>

<details>
<summary>Code (meta_server.cpp)</summary>

```cpp
// A metrics server that prints the metadata of every call and answers with the
// metadata of its command line. Only Latest is implemented; the one sample is
// cpu_temp. VALUE @name stands for the name in the request.
//   bash mkgrpc.sh meta_server.cpp
//   ./meta_server ADDRESS [initial|trailing KEY VALUE]...
#include <grpcpp/grpcpp.h>

#include <string>
#include <vector>

#include "meta_common.h"
#include "metric_service.grpc.pb.h"

struct extra_field {
    std::string where, key, value;
};
std::vector<extra_field> extra_fields;

class meta_service final : public metrics::MetricService::Service {
    grpc::Status Latest(grpc::ServerContext* context, const metrics::LatestRequest* request,
                        metrics::Sample* response) override {
        print_metadata("client_metadata", context->client_metadata());
        std::string name(request->name());
        for (const extra_field& f : extra_fields) {
            std::string value = f.value == "@name" ? name : value_from_arg(f.key, f.value);
            if (f.where == "initial") context->AddInitialMetadata(f.key, value);
            else context->AddTrailingMetadata(f.key, value);
        }
        if (name != "cpu_temp") {
            return grpc::Status(grpc::StatusCode::NOT_FOUND, "no sample named " + name);
        }
        response->set_name(name);
        response->set_gauge(41.5);
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    for (int i = 2; i + 2 < argc; i += 3) {
        extra_fields.push_back({argv[i], argv[i + 1], argv[i + 2]});
    }
    meta_service service;
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (meta_client.cpp)</summary>

```cpp
// One call of Latest with metadata from the command line. Prints the status and
// the two sets of metadata in the answer.
//   bash mkgrpc.sh meta_client.cpp
//   ./meta_client ADDRESS NAME [KEY VALUE]...
#include <grpcpp/grpcpp.h>

#include <chrono>
#include <cstdio>
#include <string>

#include "meta_common.h"
#include "metric_service.grpc.pb.h"

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    auto channel = grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials());
    auto stub = metrics::MetricService::NewStub(channel);
    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(5));
    for (int i = 3; i + 1 < argc; i += 2) {
        context.AddMetadata(argv[i], value_from_arg(argv[i], argv[i + 1]));
    }
    metrics::LatestRequest request;
    request.set_name(argv[2]);
    metrics::Sample sample;
    grpc::Status status = stub->Latest(&context, request, &sample);
    if (status.ok()) printf("status 0, gauge %.1f\n", sample.gauge());
    else printf("status %d: %s\n", status.error_code(), status.error_message().c_str());
    print_metadata("initial metadata", context.GetServerInitialMetadata());
    print_metadata("trailing metadata", context.GetServerTrailingMetadata());
}
```

</details>

<details>
<summary>Code (meta_call.sh)</summary>

```bash
#!/bin/bash
# One call with four metadata from the client, one initial and one trailing
# metadata from the server. The value of trace-bin holds 00, ff and a comma (2c).
#   unshare --user --map-root-user --net --mount bash meta_call.sh
. ./office.sh
. ./grpclab.sh
serve meta_server.log 50051 ./meta_server 0.0.0.0:50051 initial x-served-by web-1 \
    trailing x-cost-ms 3
record 800 meta_call.pcap
on_laptop ./meta_client 198.51.100.10:50051 cpu_temp x-tag office x-tag floor-2 \
    x-request-id 7f3a-0001 trace-bin 00ff2c7a81d3
wait $capture
stop_server
echo
cat meta_server.log
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh meta_server.cpp meta_client.cpp
unshare --user --map-root-user --net --mount bash meta_call.sh
# -> status 0, gauge 41.5
# -> initial metadata: 1
# ->   x-served-by: "web-1"
# -> trailing metadata: 1
# ->   x-cost-ms: "3"
# ->
# -> client_metadata: 5
# ->   trace-bin: 00ff2c7a81d3
# ->   user-agent: "grpc-c++/1.86.1 grpc-c/59.0.0 (linux; chttp2)"
# ->   x-request-id: "7f3a-0001"
# ->   x-tag: "office"
# ->   x-tag: "floor-2"
python3 field_bytes.py meta_call.pcap laptop 1
# -> HEADERS[1] length 311
# ->    at  len  bytes            form                    field
# ->     0   37  40 05 .. 1d ..   literal new name added  :path: /metrics.MetricService/Latest
# ->    37   32  40 0a .. 13 ..   literal new name added  :authority: 198.51.100.10:50051
# ->    69    1  83               indexed 3               :method: POST
# ->    70    1  86               indexed 6               :scheme: http
# ->    71   31  40 0c .. 10 ..   literal new name added  content-type: application/grpc
# ->   102   13  40 02 .. 08 ..   literal new name added  te: trailers
# ->   115   46  40 14 .. 17 ..   literal new name added  grpc-accept-encoding: "identity, deflate, gzip"
# ->   161   20  40 0c .. 05 ..   literal new name added  grpc-timeout: 4960m
# ->   181   58  40 0a .. 2d ..   literal new name added  user-agent: "grpc-c++/1.86.1 grpc-c/59.0.0 (linux; chttp2)"
# ->   239   19  00 09 .. 07 ..   literal new name        trace-bin: \x00\x00\xff,z\x81\xd3
# ->   258   24  00 0c .. 09 ..   literal new name        x-request-id: 7f3a-0001
# ->   282   14  00 05 .. 06 ..   literal new name        x-tag: office
# ->   296   15  00 05 .. 07 ..   literal new name        x-tag: floor-2
# -> DATA[1] length 15 END_STREAM
# ->   prefix   00 00 00 00 0a  flag 0, length 10
# ->   message  0a 08 63 70 75 5f 74 65 6d 70
python3 field_bytes.py meta_call.pcap web 1
# -> HEADERS[1] length 97
# ->    at  len  bytes            form                    field
# ->     0    1  88               indexed 8               :status: 200
# ->     1   31  40 0c .. 10 ..   literal new name added  content-type: application/grpc
# ->    32   46  40 14 .. 17 ..   literal new name added  grpc-accept-encoding: "identity, deflate, gzip"
# ->    78   19  00 0b .. 05 ..   literal new name        x-served-by: web-1
# -> DATA[1] length 24
# ->   prefix   00 00 00 00 13  flag 0, length 19
# ->   message  0a 08 63 70 75 5f 74 65 6d 70 29 00 00 00 00 00 c0 44 40
# -> HEADERS[1] length 28 END_STREAM
# ->    at  len  bytes            form                    field
# ->     0   15  40 0b .. 01 ..   literal new name added  grpc-status: 0
# ->    15   13  00 09 .. 01 ..   literal new name        x-cost-ms: 3
```

</details>

Metadata của ứng dụng đứng sau các field của thư viện. Trong output có ba điều:

- **Thứ tự.** Các tên khác nhau được xếp theo bảng chữ cái, không theo lúc thêm. Hai giá trị của `x-tag` thì giữ đúng thứ tự lúc thêm. Đặc tả chỉ bảo đảm điều thứ hai ([PROTOCOL-HTTP2.md dòng 70-72](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L70-L72)).
- **Chi phí.** Các field này mở đầu bằng byte `00`, tức không được thêm vào bảng động của HPACK ([hpack_encoder.cc dòng 422-428](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/hpack_encoder.cc#L422-L428)). Vì vậy chúng tốn đủ số byte ở mọi lời gọi, khác với các field của thư viện (mục 3.2).
- **Field của thư viện.** Ứng dụng ở server thấy cả `user-agent`, nhưng không thấy `te`, `content-type`, `grpc-timeout` hay các pseudo-header.

**Giá trị nhị phân.** Tên kết thúc bằng `-bin` cho phép giá trị là byte bất kỳ. HTTP/2 cấm ba byte 0, LF và CR trong giá trị của field ([RFC 9113 mục 8.2.1](https://www.rfc-editor.org/rfc/rfc9113#section-8.2.1)). Vì vậy mặc định giá trị được ghi bằng base64, và nên bỏ phần đệm `=` ([PROTOCOL-HTTP2.md dòng 68](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L68)). gRPC có một ngoại lệ do hai bên thỏa thuận. Bên nào gửi SETTINGS `GRPC_ALLOW_TRUE_BINARY_METADATA` bằng 1 thì chịu nhận byte thô, sau một byte 0 đánh dấu ([G1-true-binary-metadata.md dòng 39-51](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/G1-true-binary-metadata.md?plain=1#L39-L51)). C-core gửi tham số này theo mặc định, nên `trace-bin` trong output trên là byte 0 rồi sáu byte `00 ff 2c 7a 81 d3`.

Lab sau cho client gửi `trace-bin` tới một server không gửi tham số đó, rồi tới một server có gửi. Phần sau của lab gửi mười hai field viết tay tới server C++:

<details>
<summary>Code (meta_peer.py)</summary>

```python
# A hand-written gRPC server for one call. Its SETTINGS frame holds what the
# command line says, nothing by default. Prints the metadata of the request.
#   python3 meta_peer.py PORT [ID=VALUE]...
import base64
import sys
import h2grpc

pairs = [tuple(int(n, 0) for n in arg.split('=')) for arg in sys.argv[2:]]
c = h2grpc.accept(h2grpc.listen(int(sys.argv[1])))
c.send(h2grpc.settings(pairs))
frames = c.read(until=1)
request = [f for f in frames if f.name == 'HEADERS'][0]
total = sum(len(name) + len(value) + 32 for name, value in request.fields)
print('%s, %d fields, size %d' % (h2grpc.show(frames[-1]), len(request.fields), total))
for at, raw, form, name, value in request.parts:
    if name.endswith('-bin'):
        huffman = raw[1 + 1 + len(name)] & 0x80
        print('%s: %d characters, Huffman %s: %s' % (
            name, len(value), 'yes' if huffman else 'no', h2grpc.quote(value)))
        if value[0] != '\0':
            missing = -len(value) % 4                 # Python wants the padding
            print('  decoded: %s' % base64.b64decode(value + '=' * missing).hex())
c.send(h2grpc.settings(ack=True),
       h2grpc.headers(1, [(':status', '200'), ('content-type', 'application/grpc')]),
       h2grpc.data(1, h2grpc.message(b'\x0a\x08cpu_temp')),
       h2grpc.headers(1, [('grpc-status', '0')], end=True))
c.read()                                              # until the client is gone
```

</details>

<details>
<summary>Code (meta_raw.py)</summary>

```python
# A hand-written client: the forms in which a metadata value can arrive at the C++
# server, one call each. The server prints what its application sees.
#   python3 meta_raw.py ADDRESS
import sys
import h2grpc

CASES = [('trace-bin', 'AP8seoHT'), ('trace-bin', 'AP8seoE='), ('trace-bin', 'AP8seoE'),
         ('trace-bin', '\0\x00\xff\x2c'), ('trace-bin', 'AP8s,eoHT'), ('trace-bin', 'AP8*'),
         ('x-tag', 'office,floor-2'), ('x-tag', ' office '), ('x-tag', 'caf\xc3\xa9'),
         ('X-Tag', 'office'), ('x-note', 'a' * 17000), ('x-note', 'a')]
c = h2grpc.connect(sys.argv[1], 50051)
c.send(h2grpc.PREFACE, h2grpc.settings())
c.read(until='SETTINGS')
c.send(h2grpc.settings(ack=True))
for number, field in enumerate(CASES):
    sid = 2 * number + 1
    c.send(h2grpc.headers(sid, [
        (':method', 'POST'), (':scheme', 'http'), (':path', '/metrics.MetricService/Latest'),
        (':authority', 'lab'), ('te', 'trailers'), ('content-type', 'application/grpc'), field]),
        h2grpc.data(sid, h2grpc.message(b'\x0a\x08cpu_temp'), end=True))
    trailers = dict([f for f in c.read(until=sid) if f.sid == sid and f.fields][-1].fields)
    text = h2grpc.quote(field[1]) if len(field[1]) < 40 else '%d bytes' % len(field[1])
    print('%s: %s' % (field[0], text))
    print('  status %s %s' % (trailers['grpc-status'], trailers.get('grpc-message', '')))
```

</details>

<details>
<summary>Code (meta_forms.sh)</summary>

```bash
#!/bin/bash
# Binary metadata toward a server that does not announce 0xfe03, then toward one
# that does; then twelve hand-made fields toward the C++ server, on one connection.
#   unshare --user --map-root-user --net --mount bash meta_forms.sh
. ./office.sh
. ./grpclab.sh
for setting in '' 0xfe03=1; do
    echo "== server with SETTINGS: ${setting:-nothing}"
    serve meta_peer.log 50051 python3 meta_peer.py 50051 $setting
    on_laptop ./meta_client 198.51.100.10:50051 cpu_temp trace-bin 00ff2c7a81 | head -n 1
    wait $server
    cat meta_peer.log
done
echo
serve meta_server.log 50051 ./meta_server 0.0.0.0:50051
on_laptop python3 meta_raw.py 198.51.100.10
stop_server
echo
echo "== the application on the C++ server saw"
grep '^  ' meta_server.log
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash meta_forms.sh
# -> == server with SETTINGS: nothing
# -> status 0, gauge 0.0
# -> DATA[1] 15 END_STREAM message 10 bytes, 10 fields, size 574
# -> trace-bin: 7 characters, Huffman yes: AP8seoE
# ->   decoded: 00ff2c7a81
# -> == server with SETTINGS: 0xfe03=1
# -> status 0, gauge 0.0
# -> DATA[1] 15 END_STREAM message 10 bytes, 10 fields, size 573
# -> trace-bin: 6 characters, Huffman no: \x00\x00\xff,z\x81
# ->
# -> trace-bin: AP8seoHT
# ->   status 0
# -> trace-bin: AP8seoE=
# ->   status 0
# -> trace-bin: AP8seoE
# ->   status 0
# -> trace-bin: \x00\x00\xff,
# ->   status 0
# -> trace-bin: AP8s,eoHT
# ->   status 13 Error parsing 'trace-bin' metadata: illegal base64 encoding
# -> trace-bin: AP8*
# ->   status 13 Error parsing 'trace-bin' metadata: illegal base64 encoding
# -> x-tag: office,floor-2
# ->   status 0
# -> x-tag: " office "
# ->   status 0
# -> x-tag: caf\xc3\xa9
# ->   status 0
# -> X-Tag: office
# ->   status 13 Illegal header key: X-Tag
# -> x-note: 17000 bytes
# ->   status 8 received metadata size exceeds hard limit (value length 17000 vs. 16384)
# -> x-note: a
# ->   status 0
# ->
# -> == the application on the C++ server saw
# ->   trace-bin: 00ff2c7a81d3
# ->   trace-bin: 00ff2c7a81
# ->   trace-bin: 00ff2c7a81
# ->   trace-bin: 00ff2c
# ->   x-tag: "office,floor-2"
# ->   x-tag: " office "
# ->   x-tag: "caf\xc3\xa9"
# ->   x-note: "a"
```

</details>

Với server không gửi tham số, năm byte `00 ff 2c 7a 81` thành bảy ký tự `AP8seoE`. Base64 là loại chuỗi duy nhất mà chttp2 nén bằng mã Huffman của HPACK ([hpack_encoder.cc dòng 175-186](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/hpack_encoder.cc#L175-L186)). Với `0xfe03=1`, giá trị là byte 0 và năm byte thô. Server C++ xử lý các field viết tay như sau:

<div align="center">

| Field | Kết quả ở server C++ |
|:---|:---|
| `trace-bin`, base64 có đệm hay không đệm | Nhận, ứng dụng thấy các byte gốc |
| `trace-bin`, byte 0 rồi byte thô | Nhận, ứng dụng thấy phần sau byte 0 |
| `trace-bin: AP8s,eoHT` | Mã 13 (`INTERNAL`), sai base64 |
| `trace-bin: AP8*` | Mã 13, sai base64 |
| `x-tag: office,floor-2` | Nhận nguyên một giá trị, không tách ở dấu phẩy |
| `x-tag`, có dấu cách ở hai đầu | Nhận, giữ dấu cách |
| `x-tag`, có byte ngoài ASCII | Nhận |
| `X-Tag: office` | Mã 13, tên có chữ hoa |
| `x-note`, dài 17000 byte | Mã 8 (`RESOURCE_EXHAUSTED`), quá giới hạn kích thước |

</div>

Dòng thứ ba khác đặc tả: `AP8s,eoHT` là hai giá trị base64 đúng nối bằng dấu phẩy, và bên nhận phải tách chúng trước khi giải mã ([PROTOCOL-HTTP2.md dòng 73-74](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L73-L74)). C-core không tách. Lời gọi cuối cùng của lab thành công trên cùng kết nối, nên lỗi metadata chỉ làm hỏng một lời gọi.

**Tên và giá trị bị từ chối.** Tên chỉ gồm chữ thường, chữ số, `_`, `-` và `.`. Giá trị của tên không có đuôi `-bin` chỉ gồm byte từ 0x20 tới 0x7e ([PROTOCOL-HTTP2.md dòng 49-50](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L49-L50)). Lab sau thêm mỗi lần một cặp đúng hay sai, rồi xem trên dây có gì:

<details>
<summary>Code (meta_keys.py)</summary>

```python
# Prints the fields of the first request in a capture that have the name given.
#   python3 meta_keys.py FILE.pcap NAME
import sys
import h2grpc

requests = [f.fields for s in h2grpc.read_pcap(sys.argv[1]) for f in s.frames
            if f.name == 'HEADERS']
values = [value for name, value in requests[0] if name == sys.argv[2]] if requests else []
for value in values:
    print('  wire: %s: %s' % (sys.argv[2], h2grpc.quote(value)))
if not values:
    print('  wire: ' + ('request without this key' if requests else 'no request'))
```

</details>

<details>
<summary>Code (meta_bad.sh)</summary>

```bash
#!/bin/bash
# One metadata per client process, legal and illegal ones: the end of the
# process, the status, the log line, what was on the wire and what the
# application on the server saw.
#   unshare --user --map-root-user --net --mount bash meta_bad.sh
. ./office.sh
. ./grpclab.sh
serve meta_server.log 50051 ./meta_server 0.0.0.0:50051

try() {                                       # KEY VALUE
    echo "${1@Q}: ${2@Q}"
    local status=0 before
    before=$(wc -l < meta_server.log)
    record 500 meta_bad.pcap
    on_laptop ./meta_client 198.51.100.10:50051 cpu_temp "$1" "$2" > meta_bad.log 2>&1 || status=$?
    wait $capture
    echo "  exit $status, $(grep '^status' meta_bad.log)"
    grep '^E[0-9]' meta_bad.log | sed 's/^[^]]*\] /  log: /' || true
    python3 meta_keys.py meta_bad.pcap "$1"
    tail -n +$((before + 1)) meta_server.log | grep "^  $1:" | sed 's/^ /  server:/' || true
}

try x-note 'two words, 100%'
try x-note ''
try X-Note abc
try 'x note' abc
try x-note $'caf\xc3\xa9'
try x-note $'one\ntwo'
try '' abc
try :foo abc
try grpc-foo abc
try grpc-trace-bin 00ff
try te gzip
try content-type text/plain
try user-agent my-agent/1.0
try content-length 7
stop_server
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash meta_bad.sh
# -> 'x-note': 'two words, 100%'
# ->   exit 0, status 0, gauge 41.5
# ->   wire: x-note: "two words, 100%"
# ->   server: x-note: "two words, 100%"
# -> 'x-note': ''
# ->   exit 0, status 0, gauge 41.5
# ->   wire: x-note: ""
# ->   server: x-note: ""
# -> 'X-Note': 'abc'
# ->   exit 0, status 13: Invalid metadata
# ->   log: Metadata key 'X-Note' is invalid: INTERNAL: Illegal header key
# ->   wire: no request
# -> 'x note': 'abc'
# ->   exit 0, status 13: Invalid metadata
# ->   log: Metadata key 'x note' is invalid: INTERNAL: Illegal header key
# ->   wire: no request
# -> 'x-note': $'caf\303\251'
# ->   exit 0, status 13: Invalid metadata
# ->   log: Metadata value for key x-note is invalid: INTERNAL: Illegal header value
# ->   wire: no request
# -> 'x-note': $'one\ntwo'
# ->   exit 0, status 13: Invalid metadata
# ->   log: Metadata value for key x-note is invalid: INTERNAL: Illegal header value
# ->   wire: no request
# -> '': 'abc'
# ->   exit 0, status 13: Invalid metadata
# ->   log: Metadata key '' is invalid: INTERNAL: Metadata keys cannot be zero length
# ->   wire: no request
# -> ':foo': 'abc'
# ->   exit 0, status 13: Invalid metadata
# ->   log: Metadata key ':foo' is invalid: INTERNAL: Illegal header key
# ->   wire: no request
# -> 'grpc-foo': 'abc'
# ->   exit 0, status 0, gauge 41.5
# ->   wire: grpc-foo: abc
# ->   server: grpc-foo: "abc"
# -> 'grpc-trace-bin': '00ff'
# ->   exit 0, status 0, gauge 41.5
# ->   wire: grpc-trace-bin: \x00\x00\xff
# -> 'te': 'gzip'
# ->   exit 0, status 0, gauge 41.5
# ->   wire: te: trailers
# -> 'content-type': 'text/plain'
# ->   exit 0, status 0, gauge 41.5
# ->   wire: content-type: application/grpc
# -> 'user-agent': 'my-agent/1.0'
# ->   exit 0, status 0, gauge 41.5
# ->   wire: user-agent: "grpc-c++/1.86.1 grpc-c/59.0.0 (linux; chttp2)"
# ->   server: user-agent: "grpc-c++/1.86.1 grpc-c/59.0.0 (linux; chttp2)"
# -> 'content-length': '7'
# ->   exit 0, status 0, gauge 41.5
# ->   wire: request without this key
```

</details>

<div align="center">

| Ứng dụng thêm | Kết quả | Trên dây |
|:---|:---|:---|
| Tên có chữ hoa, dấu cách hay dấu `:`, hoặc tên rỗng | Mã 13, `Invalid metadata` | Không có request |
| Giá trị có byte ngoài khoảng cho phép | Mã 13, `Invalid metadata` | Không có request |
| `grpc-foo` | Thành công | Như ứng dụng thêm |
| `grpc-trace-bin` | Thành công, nhưng ứng dụng ở server không thấy | Như ứng dụng thêm |
| `te`, `content-type`, `user-agent` | Thành công, nhưng giá trị bị thay | Giá trị của thư viện |
| `content-length` | Thành công, nhưng field bị bỏ | Không có field này |

</div>

Thư viện kiểm tra khi lời gọi bắt đầu, không phải ở hàm thêm metadata, rồi hủy lời gọi ([call.cc dòng 515-534](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/surface/call.cc#L515-L534)). Câu `Invalid metadata` không nói tên nào sai. Tên đó chỉ nằm trong log của process đã thêm nó. Các tên bắt đầu bằng `grpc-` dành riêng cho gRPC ([PROTOCOL-HTTP2.md dòng 66](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L66)). Hai dòng về chúng cho thấy lý do: tên nào thư viện biết thì nó giữ lại, và không báo lỗi.

Lỗi này khó thấy hơn khi nó nằm ở server. Trong lab sau, handler chép tên trong request vào một giá trị metadata. Tên `cpu_temp` chạy bình thường, còn tên có chữ `ệ` làm hỏng lời gọi:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Illegal metadata from the server. First the handler copies the name of the
# request into a metadata value, and one client asks for a name with a letter
# outside ASCII; then the handler adds a key with upper-case letters.
#   unshare --user --map-root-user --net --mount bash meta_echo.sh
. ./office.sh
. ./grpclab.sh
run() {                                       # WHERE KEY VALUE
    echo "== handler adds: $*"
    serve meta_server.log 50051 ./meta_server 0.0.0.0:50051 "$@"
    record 1200 meta_echo.pcap
    for name in cpu_temp $'nhi\xe1\xbb\x87t' cpu_temp; do
        echo "${name@Q}: $(on_laptop ./meta_client 198.51.100.10:50051 "$name" | head -n 1)"
    done
    wait $capture
    kill -0 $server && echo "the server still runs"
    stop_server
    grep '^E[0-9]' meta_server.log | sed 's/^[^]]*\] /server log: /'
}
run initial x-name @name
python3 h2grpc.py meta_echo.pcap | grep -A 1 'grpc-status=13'
echo
run trailing X-Cost-Ms 3
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash meta_echo.sh
# -> == handler adds: initial x-name @name
# -> 'cpu_temp': status 0, gauge 41.5
# -> $'nhi\341\273\207t': status 13: Invalid metadata
# -> 'cpu_temp': status 0, gauge 41.5
# -> the server still runs
# -> server log: Metadata value for key x-name is invalid: INTERNAL: Illegal header value
# ->  134.0     2  web     126 bytes   HEADERS[1] 91 END_STREAM :status=200 grpc-status=13 grpc-message="Invalid
# ->                                     metadata" +1 field
# ->
# -> == handler adds: trailing X-Cost-Ms 3
# -> 'cpu_temp': status 13: Invalid metadata
# -> $'nhi\341\273\207t': status 13: Invalid metadata
# -> 'cpu_temp': status 13: Invalid metadata
# -> the server still runs
# -> server log: Metadata key 'X-Cost-Ms' is invalid: INTERNAL: Illegal header key
# -> server log: Metadata key 'X-Cost-Ms' is invalid: INTERNAL: Illegal header key
# -> server log: Metadata key 'X-Cost-Ms' is invalid: INTERNAL: Illegal header key
```

</details>

Client nhận mã 13 thay cho kết quả của handler, và không biết bên nào sai. Lý do chỉ có trong log của server. Ở lần chạy thứ hai, tên `X-Cost-Ms` có chữ hoa làm mọi lời gọi đều hỏng. Vì vậy chuỗi do người dùng nhập nên đi trong message, hay trong một field `-bin`.

**Lời gọi thất bại có metadata.** Metadata cũng quyết định dạng của response thất bại:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The same failed call three times: the handler adds no metadata, a trailing
# one, an initial one.
#   unshare --user --map-root-user --net --mount bash meta_trailers.sh
. ./office.sh
. ./grpclab.sh
for extra in '' 'trailing x-cost-ms 3' 'initial x-served-by web-1'; do
    echo "== handler adds: ${extra:-nothing}"
    serve meta_server.log 50051 ./meta_server 0.0.0.0:50051 $extra
    record 800 meta_trailers.pcap
    on_laptop ./meta_client 198.51.100.10:50051 fan_speed
    wait $capture
    stop_server
    python3 field_bytes.py meta_trailers.pcap web 1
done
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash meta_trailers.sh
# -> == handler adds: nothing
# -> status 5: no sample named fan_speed
# -> initial metadata: 0
# -> trailing metadata: 0
# -> HEADERS[1] length 87 END_STREAM
# ->    at  len  bytes            form                    field
# ->     0    1  88               indexed 8               :status: 200
# ->     1   31  40 0c .. 10 ..   literal new name added  content-type: application/grpc
# ->    32   15  40 0b .. 01 ..   literal new name added  grpc-status: 5
# ->    47   40  00 0c .. 19 ..   literal new name        grpc-message: "no sample named fan_speed"
# -> == handler adds: trailing x-cost-ms 3
# -> status 5: no sample named fan_speed
# -> initial metadata: 0
# -> trailing metadata: 1
# ->   x-cost-ms: "3"
# -> HEADERS[1] length 100 END_STREAM
# ->    at  len  bytes            form                    field
# ->     0    1  88               indexed 8               :status: 200
# ->     1   31  40 0c .. 10 ..   literal new name added  content-type: application/grpc
# ->    32   15  40 0b .. 01 ..   literal new name added  grpc-status: 5
# ->    47   40  00 0c .. 19 ..   literal new name        grpc-message: "no sample named fan_speed"
# ->    87   13  00 09 .. 01 ..   literal new name        x-cost-ms: 3
# -> == handler adds: initial x-served-by web-1
# -> status 5: no sample named fan_speed
# -> initial metadata: 1
# ->   x-served-by: "web-1"
# -> trailing metadata: 0
# -> HEADERS[1] length 97
# ->    at  len  bytes            form                    field
# ->     0    1  88               indexed 8               :status: 200
# ->     1   31  40 0c .. 10 ..   literal new name added  content-type: application/grpc
# ->    32   46  40 14 .. 17 ..   literal new name added  grpc-accept-encoding: "identity, deflate, gzip"
# ->    78   19  00 0b .. 05 ..   literal new name        x-served-by: web-1
# -> HEADERS[1] length 55 END_STREAM
# ->    at  len  bytes            form                    field
# ->     0   15  40 0b .. 01 ..   literal new name added  grpc-status: 5
# ->    15   40  00 0c .. 19 ..   literal new name        grpc-message: "no sample named fan_speed"
```

</details>

Metadata cuối đi chung được trong Trailers-Only: frame chỉ dài thêm 13 byte. Metadata đầu thì buộc server gửi hai frame HEADERS, dài 97 và 55 byte, theo quy tắc ở mục 3.4. Status mà client nhận được giống nhau ở cả ba lần.

**Giới hạn kích thước.** Kích thước của metadata là tổng của tên, giá trị và 32 byte trên mọi field, kể cả field của thư viện ([PROTOCOL-HTTP2.md dòng 88-90](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L88-L90)). C-core có hai ngưỡng, 8 KiB (soft limit) và 16 KiB (hard limit) ([metadata_info.h dòng 27-28](https://github.com/grpc/grpc/blob/v1.86.1/src/core/call/metadata_info.h#L27-L28)). Ở ngưỡng thấp trở xuống, bên nhận luôn nhận. Từ ngưỡng cao trở lên, nó luôn từ chối. Ở giữa, nó từ chối ngẫu nhiên với xác suất $(s - 8192) / 8192$, trong đó $s$ là kích thước tính bằng byte ([random_early_detection.cc dòng 23-29](https://github.com/grpc/grpc/blob/v1.86.1/src/core/util/random_early_detection.cc#L23-L29)). Chương trình dưới đây đếm số lời gọi bị từ chối:

<details>
<summary>Code (meta_size.cpp)</summary>

```cpp
// How often a request is rejected because of the size of its metadata. One
// value (x-note) grows until all fields together have SIZE bytes, counted as in
// HTTP/2: name + value + 32 per field. 200 calls per round, 40 at a time.
//   bash mkgrpc.sh meta_size.cpp
//   ./meta_size ADDRESS ROUNDS SIZE...
#include <grpc/grpc.h>
#include <grpcpp/grpcpp.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <future>
#include <string>
#include <vector>

#include "metric_service.grpc.pb.h"

struct result {
    grpc::Status status;
    double ms;
};

// Everything the client sends in HEADERS, without a deadline, except x-note's value.
size_t fixed_size(const std::string& address) {
    std::string agent = "grpc-c++/" + grpc::Version() + " grpc-c/" + grpc_version_string() +
                        " (linux; chttp2)";
    const std::vector<std::pair<std::string, std::string>> fields = {
        {":path", "/metrics.MetricService/Latest"}, {":authority", address},
        {":method", "POST"}, {":scheme", "http"}, {"content-type", "application/grpc"},
        {"te", "trailers"}, {"grpc-accept-encoding", "identity, deflate, gzip"},
        {"user-agent", agent}, {"x-note", ""}};
    size_t sum = 0;
    for (const auto& [name, value] : fields) sum += name.size() + value.size() + 32;
    return sum;
}

std::vector<result> some_calls(metrics::MetricService::Stub* stub, const std::string& note) {
    std::vector<result> results;
    for (int i = 0; i < 5; i++) {
        grpc::ClientContext context;
        context.AddMetadata("x-note", note);
        metrics::LatestRequest request;
        request.set_name("cpu_temp");
        metrics::Sample sample;
        auto start = std::chrono::steady_clock::now();
        grpc::Status status = stub->Latest(&context, request, &sample);
        std::chrono::duration<double, std::milli> ms = std::chrono::steady_clock::now() - start;
        results.push_back({status, ms.count()});
    }
    return results;
}

int main(int argc, char** argv) {
    if (argc < 4) return 1;
    auto channel = grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials());
    auto stub = metrics::MetricService::NewStub(channel);
    int rounds = atoi(argv[2]);
    for (int i = 3; i < argc; i++) {
        int size = atoi(argv[i]);
        std::string note(size - fixed_size(argv[1]), 'a');
        std::vector<double> rejected_ms;
        std::string per_round;
        grpc::Status last;
        for (int round = 0; round < rounds; round++) {
            size_t before = rejected_ms.size();
            std::vector<std::future<std::vector<result>>> workers;
            for (int w = 0; w < 40; w++) {
                workers.push_back(std::async(std::launch::async, some_calls, stub.get(), note));
            }
            for (auto& worker : workers) {
                for (const result& r : worker.get()) {
                    if (r.status.ok()) continue;
                    rejected_ms.push_back(r.ms);
                    last = r.status;
                }
            }
            per_round += " " + std::to_string(rejected_ms.size() - before);
        }
        double expected = std::clamp((size - 8192) / 8192.0 * 100, 0.0, 100.0);
        printf("size %d, value %zu: rejected%s of 200 = %.1f %%, expected %.1f %%\n", size,
               note.size(), per_round.c_str(), rejected_ms.size() / (rounds * 2.0), expected);
        if (rejected_ms.empty()) continue;
        std::sort(rejected_ms.begin(), rejected_ms.end());
        printf("  rejected after min %.0f, median %.0f, max %.0f ms\n", rejected_ms.front(),
               rejected_ms[rejected_ms.size() / 2], rejected_ms.back());
        printf("  status %d: %s\n", last.error_code(), last.error_message().c_str());
    }
}
```

</details>

<details>
<summary>Code (meta_size.sh)</summary>

```bash
#!/bin/bash
# Requests of growing size toward the C++ server. The status text goes on with
# the size of every field; sed cuts that part off.
#   unshare --user --map-root-user --net --mount bash meta_size.sh
. ./office.sh
. ./grpclab.sh
serve server.log 50051 ./server 0.0.0.0:50051
on_laptop ./meta_size 198.51.100.10:50051 1 8000 8192 16383 16384 17000 | sed 's/;  .*//'
echo
on_laptop ./meta_size 198.51.100.10:50051 5 9216 10240 12288 14336 | sed 's/;  .*//'
stop_server
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh meta_size.cpp
unshare --user --map-root-user --net --mount bash meta_size.sh
# -> size 8000, value 7485: rejected 0 of 200 = 0.0 %, expected 0.0 %
# -> size 8192, value 7677: rejected 0 of 200 = 0.0 %, expected 0.0 %
# -> size 16383, value 15868: rejected 200 of 200 = 100.0 %, expected 100.0 %
# ->   rejected after min 121, median 150, max 1008 ms
# ->   status 8: received metadata size exceeds soft limit (16383 vs. 8192)
# -> size 16384, value 15869: rejected 200 of 200 = 100.0 %, expected 100.0 %
# ->   rejected after min 121, median 139, max 991 ms
# ->   status 8: received metadata size exceeds hard limit (16384 vs. 16384)
# -> size 17000, value 16485: rejected 200 of 200 = 100.0 %, expected 100.0 %
# ->   rejected after min 121, median 154, max 970 ms
# ->   status 8: received metadata size exceeds hard limit (value length 16485 vs. 16384)
# ->
# -> size 9216, value 8701: rejected 22 23 31 27 24 of 200 = 12.7 %, expected 12.5 %
# ->   rejected after min 121, median 144, max 1053 ms
# ->   status 8: received metadata size exceeds soft limit (9216 vs. 8192)
# -> size 10240, value 9725: rejected 46 53 56 43 52 of 200 = 25.0 %, expected 25.0 %
# ->   rejected after min 121, median 143, max 1022 ms
# ->   status 8: received metadata size exceeds soft limit (10240 vs. 8192)
# -> size 12288, value 11773: rejected 102 106 106 102 95 of 200 = 51.1 %, expected 50.0 %
# ->   rejected after min 121, median 142, max 1015 ms
# ->   status 8: received metadata size exceeds soft limit (12288 vs. 8192)
# -> size 14336, value 13821: rejected 157 149 148 139 147 of 200 = 74.0 %, expected 75.0 %
# ->   rejected after min 121, median 148, max 1022 ms
# ->   status 8: received metadata size exceeds soft limit (14336 vs. 8192)
```

</details>

<div align="center">

| Kích thước (byte) | Số lời gọi | Bị từ chối (%) | Theo công thức (%) |
|---:|---:|---:|---:|
| 8192 | 200 | 0.0 | 0.0 |
| 9216 | 1000 | 12.7 | 12.5 |
| 10240 | 1000 | 25.0 | 25.0 |
| 12288 | 1000 | 51.1 | 50.0 |
| 14336 | 1000 | 74.0 | 75.0 |
| 16384 | 200 | 100.0 | 100.0 |

</div>

Vì vậy một chương trình có metadata lớn dần không hỏng hẳn khi qua 8 KiB. Nó mất một phần lời gọi, và phần đó tăng dần. Đúng 16384 byte đã bị từ chối, vì phép so sánh ở ngưỡng cao là `>=` ([random_early_detection.h dòng 37](https://github.com/grpc/grpc/blob/v1.86.1/src/core/util/random_early_detection.h#L37)). Kích thước 16383 cũng bị từ chối cả 200 lần, vì xác suất lúc đó là 8191/8192.

Lời gọi bị từ chối mất từ 121 ms tới hơn 1 giây, thay vì 20 ms. Server cố ý giữ câu trả lời cho request hỏng thêm 100 tới 1000 ms, và thư viện gọi cách này là tarpit ([chttp2_transport.cc dòng 493-504](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L493-L504), [dòng 2517-2524](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L2517-L2524)). Thời gian giữ là 100 ms cộng một phần ngẫu nhiên nghiêng về các số nhỏ ([transport_common.cc dòng 56-57](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/transport_common.cc#L56-L57)).

Phần ngẫu nhiên đó được rút theo lũy thừa của 2. Thư viện chọn đều một số $e$ từ 0 tới 10. Với $e = 0$ thì phần thêm bằng 0. Với $e$ khác 0, phần thêm được chọn đều từ $2^{e-1}$ tới $2^{e} - 1$, và không quá 900 ([log_uniform_int_distribution.h dòng 172-211](https://github.com/abseil/abseil-cpp/blob/20260526.0/absl/random/log_uniform_int_distribution.h#L172-L211)). Phần thêm dưới 100 ms khi $e$ từ 0 tới 6, hay khi $e = 7$ và rơi vào 36 trong 64 giá trị từ 64 tới 127. Xác suất là $(7 + 36/64)/11 \approx 69\,\%$, nên khoảng hai phần ba số lần giữ là dưới 200 ms. Trung vị theo cách tính này là 124 ms. Cộng một round trip thành 144 ms, khớp với các trung vị 139 tới 154 ms trong Output.

Chỉ bên nhận kiểm tra kích thước. Lab sau gửi 17000 byte metadata theo cả hai chiều:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Metadata of 17000 bytes in both directions: who checks its size, and what the
# other side sees. Prints the frames of the call without the pure ACKs.
#   unshare --user --map-root-user --net --mount bash meta_limits.sh
. ./office.sh
. ./grpclab.sh
note=$(printf '%17000s' '' | tr ' ' a)

show_call() {                                 # METADATA... for the client
    record 1800 meta_limits.pcap
    on_laptop ./meta_client 198.51.100.10:50051 cpu_temp "$@" | grep -v 'metadata: 0'
    wait $capture
    python3 h2grpc.py meta_limits.pcap | grep '\[1\]'
}

echo "== the client sends it"
serve meta_server.log 50051 ./meta_server 0.0.0.0:50051
show_call x-note "$note"
stop_server
echo
for where in initial trailing; do
    echo "== the server sends it as $where metadata"
    serve meta_server.log 50051 ./meta_server 0.0.0.0:50051 $where x-note "$note"
    show_call
    stop_server
    echo "lines about errors in the server log: $(grep -c '^[EW][0-9]' meta_server.log || true)"
    echo
done
echo "== the client sends 5000 bytes, the server has announced MAX_HEADER_LIST_SIZE = 1000"
serve meta_peer.log 50051 python3 meta_peer.py 50051 6=1000
on_laptop ./meta_client 198.51.100.10:50051 cpu_temp x-note "${note:0:5000}" | head -n 1
wait $server
cat meta_peer.log
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash meta_limits.sh
# -> == the client sends it
# -> status 8: received metadata size exceeds hard limit (value length 17000 vs. 16384)
# ->   40.8     1  laptop  1448 bytes  HEADERS[1] 17251 :path=/metrics.MetricService/Latest
# ->   61.0     1  laptop  1382 bytes  WINDOW_UPDATE[1] 4 +5
# ->                                   DATA[1] 15 END_STREAM message 10 bytes
# ->  164.5     1  web     181 bytes   HEADERS[1] 146 END_STREAM :status=200 grpc-status=8 grpc-message="received
# ->                                   RST_STREAM[1] 4 NO_ERROR
# ->
# -> == the server sends it as initial metadata
# -> status 8: Stream removed (received metadata size exceeds hard limit (value length 17000 vs. 16384))
# ->   40.8     1  laptop  298 bytes   HEADERS[1] 239 :path=/metrics.MetricService/Latest
# ->                                   WINDOW_UPDATE[1] 4 +5
# ->                                   DATA[1] 15 END_STREAM message 10 bytes
# ->   61.7     1  web     1448 bytes  HEADERS[1] 17090 :status=200 grpc-accept-encoding="identity, deflate, gzip" +2
# ->   62.9     1  laptop  13 bytes    RST_STREAM[1] 4 ENHANCE_YOUR_CALM
# ->   82.0     1  web     1241 bytes  DATA[1] 24 message 19 bytes
# ->                                   HEADERS[1] 15 END_STREAM grpc-status=0
# -> lines about errors in the server log: 0
# ->
# -> == the server sends it as trailing metadata
# -> status 8: Stream removed (received metadata size exceeds hard limit (value length 17000 vs. 16384))
# ->   40.8     1  laptop  298 bytes   HEADERS[1] 239 :path=/metrics.MetricService/Latest
# ->                                   WINDOW_UPDATE[1] 4 +5
# ->                                   DATA[1] 15 END_STREAM message 10 bytes
# ->   61.4     1  web     1448 bytes  HEADERS[1] 78 :status=200 grpc-accept-encoding="identity, deflate, gzip" +1
# ->                                   DATA[1] 24 message 19 bytes
# ->                                   HEADERS[1] 17027 END_STREAM grpc-status=0 +1 field, ends at 81.5 ms
# ->   61.7     1  laptop  43 bytes    RST_STREAM[1] 4 ENHANCE_YOUR_CALM
# -> lines about errors in the server log: 0
# ->
# -> == the client sends 5000 bytes, the server has announced MAX_HEADER_LIST_SIZE = 1000
# -> status 0, gauge 0.0
# -> DATA[1] 15 END_STREAM message 10 bytes, 10 fields, size 5564
```

</details>

- **Client gửi quá lớn.** Client gửi cả khối HEADERS 17251 byte, dù server đã báo `MAX_HEADER_LIST_SIZE` là 16384. Server trả mã 8.
- **Server gửi quá lớn.** Chính client tạo ra mã 8, rồi gửi RST_STREAM. Handler đã trả `OK`, và log của server không có dòng lỗi nào. Vì vậy chỉ client biết lời gọi đã hỏng.
- **Server viết tay báo giới hạn 1000 byte.** Client vẫn gửi 5564 byte, vì bên gửi không so với tham số của bên kia. Server này không kiểm tra kích thước, nên lời gọi thành công.

### 3.6. Nén message

Mỗi chiều của một lời gọi chọn thuật toán nén riêng. Trong chiều đó, từng message có thể được nén hoặc không. Bên gửi ghi thuật toán trong field `grpc-encoding` của header. Cờ nén trong tiền tố cho biết message đó có được nén hay không ([PROTOCOL-HTTP2.md dòng 100](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L100)). gRPC C++ mặc định không nén: các request ở mục 3.2 không có `grpc-encoding`.

Client dưới đây bật gzip rồi gửi bốn message trong một lời gọi `Report`. Đó là một số đo nhỏ, một số đo lớn, số đo lớn đó với `set_no_compression()`, rồi lại số đo lớn. Sau đó nó đọc lại hai số đo từ một server cũng bật gzip:

<details>
<summary>Code (gzip_server.cpp)</summary>

```cpp
// A metrics server that asks for gzip in every answer. It keeps the reported
// samples in memory; only Report and Latest are implemented.
//   off    the server does not accept gzip from clients
//   level  it asks for the level HIGH instead of gzip; the library picks the algorithm
//   bash mkgrpc.sh gzip_server.cpp && ./gzip_server ADDRESS [off|level]
#include <grpcpp/grpcpp.h>

#include <map>
#include <mutex>
#include <string>

#include "metric_service.grpc.pb.h"

class gzip_service final : public metrics::MetricService::Service {
public:
    explicit gzip_service(bool by_level) : by_level(by_level) {}

private:
    grpc::Status Latest(grpc::ServerContext* context, const metrics::LatestRequest* request,
                        metrics::Sample* response) override {
        if (by_level) context->set_compression_level(GRPC_COMPRESS_LEVEL_HIGH);
        else context->set_compression_algorithm(GRPC_COMPRESS_GZIP);
        std::lock_guard<std::mutex> lock(mutex);
        *response = latest[std::string(request->name())];
        return grpc::Status::OK;
    }

    grpc::Status Report(grpc::ServerContext*, grpc::ServerReader<metrics::Sample>* reader,
                        metrics::ReportSummary* response) override {
        metrics::Sample sample;
        int accepted = 0;
        while (reader->Read(&sample)) {
            std::lock_guard<std::mutex> lock(mutex);
            latest[std::string(sample.name())] = sample;
            accepted++;
        }
        response->set_accepted(accepted);
        return grpc::Status::OK;
    }

    const bool by_level;
    std::mutex mutex;                         // guards latest
    std::map<std::string, metrics::Sample> latest;
};

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    std::string option = argc == 3 ? argv[2] : "";
    gzip_service service(option == "level");
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    if (option == "off") {
        builder.SetCompressionAlgorithmSupportStatus(GRPC_COMPRESS_GZIP, false);
    }
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (gzip_client.cpp)</summary>

```cpp
// Three calls with gzip. Report sends four messages: a small sample, a large
// one, the large one again without compression, the large one again. Then Latest
// asks for both samples.
//   bash mkgrpc.sh gzip_client.cpp && ./gzip_client ADDRESS
#include <grpcpp/grpcpp.h>

#include <cstdio>
#include <string>

#include "metric_service.grpc.pb.h"

using metrics::Sample;

Sample cpu_temp() {
    Sample sample;
    sample.set_name("cpu_temp");
    sample.set_time_ms(1798156800000);
    (*sample.mutable_labels())["host"] = "web";
    sample.set_unit(metrics::UNIT_CELSIUS);
    sample.set_gauge(41.5);
    return sample;
}

Sample latency() {                            // 300 buckets of 5 ms with similar counts
    Sample sample;
    sample.set_name("latency");
    sample.set_time_ms(1798156800000);
    metrics::Histogram* histogram = sample.mutable_histogram();
    for (int i = 0; i < 300; i++) {
        if (i > 0) histogram->add_bounds(i * 0.005);
        histogram->add_counts(20 + i % 3);
    }
    return sample;
}

void report(metrics::MetricService::Stub* stub) {
    grpc::ClientContext context;
    context.set_compression_algorithm(GRPC_COMPRESS_GZIP);
    metrics::ReportSummary summary;
    auto writer = stub->Report(&context, &summary);
    writer->Write(cpu_temp());
    writer->Write(latency());
    writer->Write(latency(), grpc::WriteOptions().set_no_compression());
    writer->Write(latency());
    writer->WritesDone();
    grpc::Status status = writer->Finish();
    if (status.ok()) printf("Report: status 0, accepted %d\n", summary.accepted());
    else printf("Report: status %d: %s\n", status.error_code(), status.error_message().c_str());
}

void latest(metrics::MetricService::Stub* stub, const Sample& wanted) {
    grpc::ClientContext context;
    context.set_compression_algorithm(GRPC_COMPRESS_GZIP);
    metrics::LatestRequest request;
    request.set_name(wanted.name());
    Sample sample;
    grpc::Status status = stub->Latest(&context, request, &sample);
    bool same = sample.SerializeAsString() == wanted.SerializeAsString();
    printf("Latest: status %d, %zu bytes, the reported sample: %s\n", status.error_code(),
           sample.ByteSizeLong(), same ? "yes" : "no");
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    auto channel = grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials());
    auto stub = metrics::MetricService::NewStub(channel);
    report(stub.get());
    latest(stub.get(), cpu_temp());
    latest(stub.get(), latency());
}
```

</details>

<details>
<summary>Code (gzip_messages.py)</summary>

```python
# Prints grpc-encoding and the messages of every stream in a capture: the flag and
# the length in the prefix, the size after gzip.decompress, a short hash of the
# message as the application sees it, and its size if gzip compresses it.
#   python3 gzip_messages.py FILE.pcap
import gzip
import hashlib
import sys
import h2grpc

calls = {}                                    # (stream, sender) -> [encoding, splitter]
for s in h2grpc.read_pcap(sys.argv[1]):
    for f in s.frames:
        if f.type not in (0, 1):
            continue
        call = calls.setdefault((f.sid, h2grpc.NAMES[s.src]), ['', h2grpc.splitter()])
        if f.type == 0:
            call[1].feed(f.content)
        elif not call[0]:
            call[0] = dict(f.fields).get('grpc-encoding', 'absent')
for (sid, sender), (encoding, split) in sorted(calls.items()):
    print('stream %d from %s, grpc-encoding: %s' % (sid, sender, encoding))
    for flag, payload in split.messages:
        plain = gzip.decompress(payload) if flag else payload
        print('  flag %d  length %4d  decompressed %4d  sha256 %s  with gzip %3d' % (
            flag, len(payload), len(plain), hashlib.sha256(plain).hexdigest()[:8],
            len(gzip.compress(plain, 6))))
```

</details>

<details>
<summary>Code (gzip_calls.sh)</summary>

```bash
#!/bin/bash
# The calls of gzip_client in a capture, with the library's own trace of its
# decisions on the client.
#   unshare --user --map-root-user --net --mount bash gzip_calls.sh
. ./office.sh
. ./grpclab.sh
serve gzip_server.log 50051 ./gzip_server 0.0.0.0:50051
record 1200 gzip_calls.pcap
GRPC_TRACE=compression GRPC_VERBOSITY=debug \
    on_laptop ./gzip_client 198.51.100.10:50051 2> gzip_client.log
wait $capture
stop_server
echo
python3 gzip_messages.py gzip_calls.pcap
echo
grep -E '\] (Compressed|Algorithm|CompressMessage)' gzip_client.log | sed 's/^[^]]*\] //'
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh gzip_server.cpp gzip_client.cpp
unshare --user --map-root-user --net --mount bash gzip_calls.sh
# -> Report: status 0, accepted 4
# -> Latest: status 0, 41 bytes, the reported sample: yes
# -> Latest: status 0, 2717 bytes, the reported sample: yes
# ->
# -> stream 1 from laptop, grpc-encoding: gzip
# ->   flag 0  length   41  decompressed   41  sha256 17070a8a  with gzip  59
# ->   flag 1  length  828  decompressed 2717  sha256 961468ff  with gzip 828
# ->   flag 0  length 2717  decompressed 2717  sha256 961468ff  with gzip 828
# ->   flag 1  length  828  decompressed 2717  sha256 961468ff  with gzip 828
# -> stream 1 from web, grpc-encoding: absent
# ->   flag 0  length    2  decompressed    2  sha256 0c5490ca  with gzip  22
# -> stream 3 from laptop, grpc-encoding: gzip
# ->   flag 0  length   10  decompressed   10  sha256 f6b3051c  with gzip  30
# -> stream 3 from web, grpc-encoding: gzip
# ->   flag 0  length   41  decompressed   41  sha256 17070a8a  with gzip  59
# -> stream 5 from laptop, grpc-encoding: gzip
# ->   flag 0  length    9  decompressed    9  sha256 6151224f  with gzip  29
# -> stream 5 from web, grpc-encoding: gzip
# ->   flag 1  length  828  decompressed 2717  sha256 961468ff  with gzip 828
# ->
# -> CompressMessage: len=41 alg=2 flags=0
# -> Algorithm 'gzip' enabled but decided not to compress. Input size: 41
# -> CompressMessage: len=2717 alg=2 flags=0
# -> Compressed[gzip] 2717 bytes vs. 828 bytes (69.53% savings)
# -> CompressMessage: len=2717 alg=2 flags=2
# -> CompressMessage: len=2717 alg=2 flags=0
# -> Compressed[gzip] 2717 bytes vs. 828 bytes (69.53% savings)
# -> CompressMessage: len=10 alg=2 flags=0
# -> Algorithm 'gzip' enabled but decided not to compress. Input size: 10
# -> CompressMessage: len=9 alg=2 flags=0
# -> Algorithm 'gzip' enabled but decided not to compress. Input size: 9
```

</details>

Bốn message của `Report` là bốn dòng đầu của `stream 1`:

<div align="center">

| Message | Cờ nén | Độ dài trên dây (byte) | Độ dài sau khi giải nén (byte) |
|:---|---:|---:|---:|
| Số đo nhỏ | 0 | 41 | 41 |
| Số đo lớn | 1 | 828 | 2717 |
| Số đo lớn, với `set_no_compression()` | 0 | 2717 | 2717 |
| Số đo lớn, gửi lại | 1 | 828 | 2717 |

</div>

- Field `grpc-encoding: gzip` chỉ gửi một lần, còn cờ nén đổi theo từng message.
- Số đo nhỏ đi không nén, vì gzip sẽ làm nó dài thành 59 byte. Thư viện nén thử, và chỉ dùng kết quả khi nó ngắn hơn ([message_compress.cc dòng 133-135](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/compression/message_compress.cc#L133-L135)). Trace của thư viện ghi `decided not to compress`.
- Mỗi message được nén riêng, không dùng lại gì của message trước. Vì vậy hai lần gửi số đo lớn đều dài 828 byte. Một dãy message nhỏ giống nhau cũng không ngắn đi.
- Cột `sha256` là hash của message sau khi giải nén. Nó giống nhau ở ba lần gửi số đo lớn, nên cả ba lần chở cùng một dãy byte.

`set_no_compression()` dành cho message chứa dữ liệu bí mật cạnh dữ liệu mà người ngoài chọn được. Nén hai loại chung với nhau làm lộ dữ liệu bí mật qua độ dài, như tấn công CRIME ([note HPACK mục 10.1](../../http/version/2/hpack/hpack.md#101-crime-trên-deflate), [compression.md dòng 64-66](https://github.com/grpc/grpc/blob/v1.86.1/doc/compression.md?plain=1#L64-L66)).

**Danh sách của client.** Client ghi các thuật toán nó giải được trong `grpc-accept-encoding`. Server C++ có dùng danh sách đó hay không là do cách ứng dụng bật nén. Lab sau bật nén ở server theo hai cách. Với mỗi cách, một client viết tay đọc cùng một số đo năm lần, và chỉ đổi danh sách nó gửi:

<details>
<summary>Code (gzip_accept.py)</summary>

```python
# A hand-written client that asks for one large sample several times. Only the field
# grpc-accept-encoding changes. Prints how the server compressed each answer.
#   python3 gzip_accept.py ADDRESS
import sys
import h2grpc
from gzip_raw import sized

LARGE = h2grpc.message(sized(3000))           # only a name: valid as Sample and LatestRequest
LISTS = [None, 'identity', 'identity, deflate', 'identity, gzip', 'identity, deflate, gzip']

c = h2grpc.connect(sys.argv[1], 50051)
c.send(h2grpc.PREFACE, h2grpc.settings())
c.read(until='SETTINGS')
c.send(h2grpc.settings(ack=True))

def call(sid, method, accept):                # -> the fields and the message of the answer
    fields = [(':method', 'POST'), (':scheme', 'http'), (':authority', 'lab'),
              (':path', '/metrics.MetricService/' + method), ('te', 'trailers'),
              ('content-type', 'application/grpc')]
    if accept:
        fields.append(('grpc-accept-encoding', accept))
    c.send(h2grpc.headers(sid, fields), h2grpc.data(sid, LARGE, end=True))
    frames = [f for f in c.read(until=sid) if f.sid == sid]
    return dict(frames[0].fields), c.reader.streams[sid].messages[0]

call(1, 'Report', None)                       # the server keeps the sample
for number, accept in enumerate(LISTS, 1):
    fields, (flag, message) = call(2 * number + 1, 'Latest', accept)
    print('  %-25s grpc-encoding %-8s flag %d  %4d bytes' % (
        accept or '(no such field)', fields.get('grpc-encoding', '-'), flag, len(message)))
```

</details>

<details>
<summary>Code (gzip_accept.sh)</summary>

```bash
#!/bin/bash
# The server asks for gzip, then for the level HIGH. What the client accepts changes
# from call to call.
#   unshare --user --map-root-user --net --mount bash gzip_accept.sh
. ./office.sh
. ./grpclab.sh
try() {                                       # try "TEXT" [OPTION OF gzip_server]
    serve gzip_server.log 50051 ./gzip_server 0.0.0.0:50051 "${@:2}"
    echo "$1"
    on_laptop python3 gzip_accept.py 198.51.100.10
    stop_server
}
try 'set_compression_algorithm(GRPC_COMPRESS_GZIP):'
try 'set_compression_level(GRPC_COMPRESS_LEVEL_HIGH):' level
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash gzip_accept.sh
# -> set_compression_algorithm(GRPC_COMPRESS_GZIP):
# ->   (no such field)           grpc-encoding gzip     flag 1    43 bytes
# ->   identity                  grpc-encoding gzip     flag 1    43 bytes
# ->   identity, deflate         grpc-encoding gzip     flag 1    43 bytes
# ->   identity, gzip            grpc-encoding gzip     flag 1    43 bytes
# ->   identity, deflate, gzip   grpc-encoding gzip     flag 1    43 bytes
# -> set_compression_level(GRPC_COMPRESS_LEVEL_HIGH):
# ->   (no such field)           grpc-encoding -        flag 0  2998 bytes
# ->   identity                  grpc-encoding -        flag 0  2998 bytes
# ->   identity, deflate         grpc-encoding deflate  flag 1    31 bytes
# ->   identity, gzip            grpc-encoding gzip     flag 1    43 bytes
# ->   identity, deflate, gzip   grpc-encoding deflate  flag 1    31 bytes
```

</details>

- **Đặt thuật toán** bằng `set_compression_algorithm()`: server nén bằng gzip cả năm lần, kể cả khi client không ghi gzip. Bộ lọc nén lấy thẳng thuật toán được yêu cầu mà không xem danh sách ([compression_filter.cc dòng 216-227](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/filters/http/message_compress/compression_filter.cc#L216-L227)). Đặc tả thì đòi server gửi không nén trong trường hợp đó ([compression.md dòng 58-60](https://github.com/grpc/grpc/blob/v1.86.1/doc/compression.md?plain=1#L58-L60)).
- **Đặt mức nén** bằng `set_compression_level()`: server chỉ chọn trong danh sách của client ([call.cc dòng 301-309](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/surface/call.cc#L301-L309)). C-core xếp gzip trước deflate. Mức `LOW` lấy thuật toán đầu tiên mà client giải được, mức `HIGH` lấy thuật toán cuối, và không có thuật toán nào thì không nén ([compression_internal.cc dòng 130-151](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/compression/compression_internal.cc#L130-L151)). Vì vậy mức `HIGH` cho deflate khi client giải được cả hai.

Số đo trong lab có tên gồm 2995 chữ `a`, và dài 2998 byte khi không nén. gzip dài hơn deflate đúng 12 byte: vỏ của gzip dài 18 byte ([RFC 1952 mục 2.3](https://www.rfc-editor.org/rfc/rfc1952#section-2.3)), còn vỏ zlib mà C-core dùng cho deflate dài 6 byte ([RFC 1950 mục 2.2](https://www.rfc-editor.org/rfc/rfc1950#section-2.2)). Khi server không biết chắc mọi client giải được gzip thì nên đặt mức nén.

**Ca lỗi.** Lab sau gửi tới server C++ những message nén sai, và những message nén giải ra quá lớn:

<details>
<summary>Code (gzip_raw.py)</summary>

```python
# A hand-written client: messages whose compression is wrong or too large, one
# Report call each toward the C++ server. As a module: the messages.
#   python3 gzip_raw.py ADDRESS
import gzip
import sys
import textwrap
import h2grpc

SMALL = b'\x0a\x08cpu_temp'                   # a Sample with only a name
LIMIT = 4 * 1024 * 1024

def sized(size):                              # a Sample of this many bytes: a name of letters a
    length = size - 5                         # tag 1 byte, length 4 bytes of 7 bits
    groups = [length >> shift & 0x7f for shift in (0, 7, 14, 21)]
    return bytes([0x0a] + [g | 0x80 for g in groups[:3]] + groups[3:]) + b'a' * length

def zipped(size):
    return h2grpc.message(gzip.compress(sized(size)), flag=1)

def cases():                                  # (text, grpc-encoding, the bytes in DATA)
    small = gzip.compress(SMALL)
    yield 'correct gzip', 'gzip', h2grpc.message(small, flag=1)
    yield 'encoding br, flag 1', 'br', h2grpc.message(small, flag=1)
    yield 'encoding br, flag 0', 'br', h2grpc.message(SMALL)
    yield 'not gzip data', 'gzip', h2grpc.message(SMALL, flag=1)
    yield 'last 8 bytes missing', 'gzip', h2grpc.message(small[:-8], flag=1)
    yield 'flag 0, prefix says 4 MiB + 1', 'gzip', h2grpc.message(sized(LIMIT + 1))[:1000]
    for more in (0, 1, 1023, 1024):
        yield 'gzip of 4 MiB + %d' % more, 'gzip', zipped(LIMIT + more)

def main():
    c = h2grpc.connect(sys.argv[1], 50051)
    c.send(h2grpc.PREFACE, h2grpc.settings())
    c.read(until='SETTINGS')
    c.send(h2grpc.settings(ack=True))
    for number, (text, encoding, content) in enumerate(cases()):
        sid = 2 * number + 1
        fields = [(':method', 'POST'), (':scheme', 'http'), (':authority', 'lab'),
                  (':path', '/metrics.MetricService/Report'), ('te', 'trailers'),
                  ('content-type', 'application/grpc'), ('grpc-encoding', encoding)]
        c.send(h2grpc.headers(sid, fields), h2grpc.data(sid, content, end=True))
        print('%s: DATA of %d bytes' % (text, len(content)))
        for f in c.read(until=sid):
            if f.sid == sid:
                print(textwrap.fill(h2grpc.show(f), 100, initial_indent='  ',
                                    subsequent_indent='    ', break_on_hyphens=False))

if __name__ == '__main__':
    main()
```

</details>

<details>
<summary>Code (gzip_raw.sh)</summary>

```bash
#!/bin/bash
# Wrong and too large requests toward the C++ server.
#   unshare --user --map-root-user --net --mount bash gzip_raw.sh
. ./office.sh
. ./grpclab.sh
serve server.log 50051 ./server 0.0.0.0:50051
on_laptop python3 gzip_raw.py 198.51.100.10
stop_server
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash gzip_raw.sh
# -> correct gzip: DATA of 35 bytes
# ->   HEADERS[1] 78 :status=200 grpc-accept-encoding="identity, deflate, gzip" +1 field
# ->   DATA[1] 7 message 2 bytes
# ->   HEADERS[1] 15 END_STREAM grpc-status=0
# -> encoding br, flag 1: DATA of 35 bytes
# ->   HEADERS[3] 113 END_STREAM :status=200 grpc-status=13 grpc-message="Error parsing 'grpc-encoding'
# ->     metadata" +1 field
# -> encoding br, flag 0: DATA of 15 bytes
# ->   HEADERS[5] 113 END_STREAM :status=200 grpc-status=13 grpc-message="Error parsing 'grpc-encoding'
# ->     metadata" +1 field
# -> not gzip data: DATA of 15 bytes
# ->   HEADERS[7] 113 END_STREAM :status=200 grpc-status=13 grpc-message="Decompression failed due to
# ->     zlib error" +1 field
# -> last 8 bytes missing: DATA of 27 bytes
# ->   HEADERS[9] 113 END_STREAM :status=200 grpc-status=13 grpc-message="Decompression failed due to
# ->     data error" +1 field
# -> flag 0, prefix says 4 MiB + 1: DATA of 1000 bytes
# ->   HEADERS[11] 136 END_STREAM :status=200 grpc-status=8 grpc-message="SERVER: Received message larger
# ->     than max (4194305 vs. 4194304)" +1 field
# -> gzip of 4 MiB + 0: DATA of 4110 bytes
# ->   HEADERS[13] 3 :status=200 grpc-accept-encoding="identity, deflate, gzip" +1 field
# ->   DATA[13] 7 message 2 bytes
# ->   HEADERS[13] 1 END_STREAM grpc-status=0
# -> gzip of 4 MiB + 1: DATA of 4110 bytes
# ->   HEADERS[15] 136 END_STREAM :status=200 grpc-status=8 grpc-message="SERVER: Received message larger
# ->     than max (4194305 vs. 4194304)" +1 field
# -> gzip of 4 MiB + 1023: DATA of 4112 bytes
# ->   HEADERS[17] 136 END_STREAM :status=200 grpc-status=8 grpc-message="SERVER: Received message larger
# ->     than max (4195327 vs. 4194304)" +1 field
# -> gzip of 4 MiB + 1024: DATA of 4112 bytes
# ->   HEADERS[19] 110 END_STREAM :status=200 grpc-status=8 grpc-message="Decompressed message larger
# ->     than max" +1 field
```

</details>

<div align="center">

| Message | Mã | Câu mô tả |
|:---|---:|:---|
| `grpc-encoding: br`, cờ 0 hay 1 | 13 | `Error parsing 'grpc-encoding' metadata` |
| Cờ 1, nội dung không phải gzip | 13 | `Decompression failed due to zlib error` |
| Cờ 1, thiếu 8 byte cuối của gzip | 13 | `Decompression failed due to data error` |
| Giải nén ra đúng 4 MiB | 0 | |
| Giải nén ra 4 MiB + 1 tới 4 MiB + 1023 byte | 8 | `Received message larger than max` kèm hai con số |
| Giải nén ra từ 4 MiB + 1024 byte | 8 | `Decompressed message larger than max` |

</div>

Giới hạn nhận 4 MiB (mục 5.3) áp dụng cả cho message sau khi giải nén. Message nén trong lab chỉ dài khoảng 4100 byte mà giải ra 4 MiB. C-core dừng giải nén khi kết quả chạm 4 MiB + 1 KiB, nên một message nén nhỏ không chiếm được bộ nhớ vô hạn. Khoảng chênh 1 KiB là một buffer của vòng lặp giải nén ([message_compress.cc dòng 50-82](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/compression/message_compress.cc#L50-L82)).

`br` là thuật toán mà C-core không biết, và nó bị từ chối ngay ở header. Đặc tả đòi server trả `UNIMPLEMENTED` (mã 12) cho ca này ([compression.md dòng 44-46](https://github.com/grpc/grpc/blob/v1.86.1/doc/compression.md?plain=1#L44-L46)), còn C-core trả `INTERNAL`. Mã 12 chỉ có khi C-core biết thuật toán nhưng server đã tắt nó:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The same client toward a server that knows gzip but has switched it off.
#   unshare --user --map-root-user --net --mount bash gzip_off.sh
. ./office.sh
. ./grpclab.sh
serve gzip_server.log 50051 ./gzip_server 0.0.0.0:50051 off
record 1200 gzip_off.pcap
on_laptop ./gzip_client 198.51.100.10:50051
wait $capture
stop_server
echo
grep '^E[0-9]' gzip_server.log | sed 's/^[^]]*\] /server log: /'
echo
python3 h2grpc.py gzip_off.pcap | grep --no-group-separator -E -A 1 'path=|grpc-status'
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash gzip_off.sh
# -> Report: status 12: Compression algorithm 'gzip' is disabled.
# -> Latest: status 12, 0 bytes, the reported sample: no
# -> Latest: status 12, 0 bytes, the reported sample: no
# ->
# -> server log: Compression algorithm 'gzip' is disabled.
# -> server log: Compression algorithm 'gzip' is disabled.
# -> server log: Compression algorithm 'gzip' is disabled.
# ->
# ->   41.1     1  laptop  248 bytes   HEADERS[1] 239 :path=/metrics.MetricService/Report grpc-encoding=gzip
# ->                                     grpc-accept-encoding="identity, deflate, gzip" +6 fields
# ->   61.9     1  web     151 bytes   HEADERS[1] 116 END_STREAM :status=200 grpc-status=12 grpc-message="Compression
# ->                                     algorithm 'gzip' is disabled." +1 field
# ->   62.3     1  laptop  91 bytes    HEADERS[3] 45 :path=/metrics.MetricService/Latest grpc-encoding=gzip
# ->                                     grpc-accept-encoding="identity, deflate, gzip" +6 fields
# ->   82.7     1  web     151 bytes   HEADERS[3] 116 END_STREAM :status=200 grpc-status=12 grpc-message="Compression
# ->                                     algorithm 'gzip' is disabled." +1 field
# ->   83.1     1  laptop  54 bytes    HEADERS[5] 9 :path=/metrics.MetricService/Latest grpc-encoding=gzip
# ->                                     grpc-accept-encoding="identity, deflate, gzip" +6 fields
# ->  103.4     1  web     151 bytes   HEADERS[5] 116 END_STREAM :status=200 grpc-status=12 grpc-message="Compression
# ->                                     algorithm 'gzip' is disabled." +1 field
```

</details>

Header có `grpc-encoding: gzip` là đủ để bị từ chối, dù hai request `Latest` có cờ 0. Client không tự chuyển sang gửi không nén.

Chiều ngược lại cho cùng các mã đó. Trong lab sau, server viết tay trả về các response nén sai:

<details>
<summary>Code (gzip_peer.py)</summary>

```python
# A hand-written server for the C++ client: the name in the request selects an
# answer whose compression is wrong or too large.
#   python3 gzip_peer.py PORT
import gzip
import sys
import h2grpc
from gzip_raw import LIMIT, SMALL, zipped

small = gzip.compress(SMALL)
ANSWERS = {                                   # name -> (grpc-encoding, the bytes in DATA)
    'correct': ('gzip', h2grpc.message(small, flag=1)),
    'br_flag_1': ('br', h2grpc.message(small, flag=1)),
    'br_flag_0': ('br', h2grpc.message(SMALL)),
    'not_gzip': ('gzip', h2grpc.message(SMALL, flag=1)),
    'too_large': ('gzip', zipped(LIMIT + 1)),
    'much_too_large': ('gzip', zipped(2 * LIMIT))}
c = h2grpc.accept(h2grpc.listen(int(sys.argv[1])))
c.send(h2grpc.settings())
c.read(until='SETTINGS')
c.send(h2grpc.settings(ack=True))
sid = 1
while c.end == 'open':
    frames = c.read(until=lambda f: f.type == 0 and f.sid == sid)
    for f in frames:
        if f.name == 'RST_STREAM':
            print('  the client answered ' + h2grpc.show(f))
    if not frames or frames[-1].type != 0:
        continue
    name = c.reader.streams[sid].messages[0][1][2:].decode()
    encoding, content = ANSWERS[name]
    print('%s: grpc-encoding %s, flag %d, DATA of %d bytes' % (
        name, encoding, content[0], len(content)))
    c.send(h2grpc.headers(sid, [(':status', '200'), ('content-type', 'application/grpc'),
                                ('grpc-encoding', encoding)]),
           h2grpc.data(sid, content),
           h2grpc.headers(sid, [('grpc-status', '0')], end=True))
    sid += 2
```

</details>

<details>
<summary>Code (gzip_peer.sh)</summary>

```bash
#!/bin/bash
# Wrong and too large answers toward the C++ client: what the client reports,
# what the server hears of it.
#   unshare --user --map-root-user --net --mount bash gzip_peer.sh
. ./office.sh
. ./grpclab.sh
serve gzip_peer.log 50051 python3 gzip_peer.py 50051
on_laptop ./client 198.51.100.10:50051 latest correct br_flag_1 br_flag_0 not_gzip \
    too_large much_too_large > gzip_client.log 2> gzip_client.err
wait $server
echo "the client:"
sed 's/^.* ms//' gzip_client.log
grep '^E[0-9]' gzip_client.err | sed 's/^[^]]*\] /  log: /'
echo "the server:"
cat gzip_peer.log
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash gzip_peer.sh
# -> the client:
# ->   cpu_temp time_ms=0 gauge=0.0
# ->   INTERNAL: Stream removed (Error parsing 'grpc-encoding' metadata)
# ->   INTERNAL: Stream removed (Error parsing 'grpc-encoding' metadata)
# ->   INTERNAL: Decompression failed due to zlib error
# ->   RESOURCE_EXHAUSTED: CLIENT: Received message larger than max (4194305 vs. 4194304)
# ->   RESOURCE_EXHAUSTED: Decompressed message larger than max
# ->   log: Error parsing 'grpc-encoding' metadata: invalid value
# ->   log: Error parsing 'grpc-encoding' metadata: invalid value
# -> the server:
# -> correct: grpc-encoding gzip, flag 1, DATA of 35 bytes
# -> br_flag_1: grpc-encoding br, flag 1, DATA of 35 bytes
# ->   the client answered RST_STREAM[3] 4 INTERNAL_ERROR
# -> br_flag_0: grpc-encoding br, flag 0, DATA of 15 bytes
# ->   the client answered RST_STREAM[5] 4 INTERNAL_ERROR
# -> not_gzip: grpc-encoding gzip, flag 1, DATA of 15 bytes
# -> too_large: grpc-encoding gzip, flag 1, DATA of 4110 bytes
# -> much_too_large: grpc-encoding gzip, flag 1, DATA of 8187 bytes
```

</details>

Với `br`, client báo lỗi khi mới đọc header và gửi RST_STREAM. Với các lỗi còn lại, server không nhận được gì: nó đã gửi xong response trước khi client giải nén.

### 3.7. Client và server viết tay

Các mục trên đủ để tự viết một client và một server gRPC. Mục này làm việc đó, rồi bỏ hay sửa từng phần để thấy phần nào là bắt buộc.

**Client bằng curl.** Một lời gọi unary là một POST có body gồm tiền tố và message, nên curl gửi được nó. Lab dưới đây gửi `Latest` qua HTTP/2, rồi gửi cùng lệnh đó qua HTTP/1.1:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The call Latest("cpu_temp") by hand, with curl, against ./server: first over
# HTTP/2, then the same command over HTTP/1.1. Needs ./server and h2grpc.py.
#   unshare --user --map-root-user --net bash curl_call.sh
set -u
export LC_ALL=C
ip link set lo up
GRPC_VERBOSITY=debug GRPC_TRACE=http ./server 127.0.0.1:50051 > curl_server.log 2>&1 &
server=$!
until ss -ltnH 'sport = :50051' | grep -q .; do sleep 0.05; done

# prefix: flag 0, length 10; message: field 1, 8 bytes, cpu_temp
printf '\x00\x00\x00\x00\x0a\x0a\x08cpu_temp' > request.bin
url=http://127.0.0.1:50051/metrics.MetricService/Latest
call=(curl -sS --noproxy '*' -H 'te: trailers' -H 'content-type: application/grpc'
      --data-binary @request.bin)

echo 'HTTP/2:'
"${call[@]}" --http2-prior-knowledge -D - -o answer.bin $url | tr -d '\r'
echo "curl ends with status ${PIPESTATUS[0]}, answer.bin has $(stat -c %s answer.bin) bytes:"
xxd answer.bin

echo
echo 'HTTP/1.1:'
"${call[@]}" $url 2>&1
echo "curl ends with status $?"
echo 'HTTP/1.1, and curl takes an answer without a status line:'
"${call[@]}" --http0.9 -o answer1.bin $url 2>&1
echo "curl ends with status $?, answer1.bin holds the frames:"
python3 - <<'END' | fold -s -w 100
import h2grpc
reader = h2grpc.reader()
reader.buf = open('answer1.bin', 'rb').read()
frame = reader.next()
while frame:
    print('  ' + h2grpc.show(frame))
    frame = reader.next()
print('  bytes left over: %d' % len(reader.buf))
END
echo 'the log of the server:'
grep -o 'Connect string mismatch[^"]*at byte [0-9]*' curl_server.log | sort | uniq -c
kill $server
wait $server || true
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net bash curl_call.sh
# -> HTTP/2:
# -> HTTP/2 200
# -> content-type: application/grpc
# -> grpc-accept-encoding: identity, deflate, gzip
# ->
# -> grpc-status: 0
# -> curl ends with status 0, answer.bin has 46 bytes:
# -> 00000000: 0000 0000 290a 0863 7075 5f74 656d 7010  ....)..cpu_temp.
# -> 00000010: 80a0 fdd3 aa34 1a0b 0a04 686f 7374 1203  .....4....host..
# -> 00000020: 7765 6220 0329 0000 0000 00c0 4440       web .)......D@
# ->
# -> HTTP/1.1:
# -> curl: (1) Received HTTP/0.9 when not allowed
# -> curl ends with status 1
# -> HTTP/1.1, and curl takes an answer without a status line:
# -> curl ends with status 0, answer1.bin holds the frames:
# ->   SETTINGS[0] 24 INITIAL_WINDOW_SIZE=4194304 MAX_FRAME_SIZE=4194304 MAX_HEADER_LIST_SIZE=16384
# -> GRPC_ALLOW_TRUE_BINARY_METADATA=1
# ->   WINDOW_UPDATE[0] 4 +4128769
# ->   bytes left over: 0
# -> the log of the server:
# ->       2 Connect string mismatch: expected 'R' (82) got 'O' (79) at byte 1
```

</details>

Qua HTTP/2, body của response dài 46 byte, đúng các byte ở mục 3.4. curl in `grpc-status: 0` sau dòng trống vì đó là trailer. Script dùng curl phải đọc trailer này, vì mã HTTP 200 không cho biết lời gọi thành công hay không.

Qua HTTP/1.1, curl dừng với câu `Received HTTP/0.9 when not allowed`. Server gRPC gửi SETTINGS ngay khi có kết nối. curl chờ một dòng `HTTP/1.1 ...` mà nhận được các byte của frame đó. Lần cuối, `--http0.9` cho curl ghi các byte ra file, và chúng đúng là SETTINGS và WINDOW_UPDATE của server. Log của server cho biết phía kia sai ở đâu: lời mở đầu phải bắt đầu bằng `PRI`, còn curl gửi `POST`, nên byte thứ hai đã không khớp. Dòng này có hai lần vì curl đã kết nối hai lần.

**Server nhỏ nhất.** Server Python dưới đây trả lời mọi lời gọi bằng số đo `cpu_temp`. Script chạy client C++ với server đầy đủ, rồi mỗi lần bỏ bớt một phần:

<details>
<summary>Code (hand_server.py)</summary>

```python
# The smallest gRPC server for one method: it answers every call with the sample
# cpu_temp. Words after the port leave one thing out. Needs h2grpc.py.
#   python3 hand_server.py PORT [LEFT_OUT...]
# LEFT_OUT: settings, settings-ack, ping-ack, status (the field :status),
# content-type, headers (the whole first HEADERS frame), trailers (END_STREAM is
# then on the DATA frame). The word slow makes each answer wait 4 seconds.
# It never sends WINDOW_UPDATE.
import sys
import time
import h2grpc

SAMPLE = bytes.fromhex(                       # the 41 bytes of the sample cpu_temp
    '0a086370755f74656d70 1080a0fdd3aa34 1a0b0a04686f73741203776562 2003 290000000000c04440')
words = sys.argv[2:]

def answer(sid):
    fields = [(':status', '200'), ('content-type', 'application/grpc')]
    if 'status' in words:
        del fields[0]
    if 'content-type' in words:
        del fields[-1]
    end = 'trailers' in words
    frames = [h2grpc.headers(sid, fields), h2grpc.data(sid, h2grpc.message(SAMPLE), end)]
    if 'headers' in words:
        del frames[0]
    if not end:
        frames.append(h2grpc.headers(sid, [('grpc-status', '0')], end=True))
    return frames

server = h2grpc.listen(int(sys.argv[1]))
while True:
    c = h2grpc.accept(server)
    print('new connection', flush=True)
    if 'settings' not in words:
        c.send(h2grpc.settings())
    while c.end == 'open':
        for f in c.read(until=lambda f: True):              # one frame, or none in a second
            ack = f.type in (4, 6) and f.flags & 1
            if f.name == 'SETTINGS' and not ack and 'settings-ack' not in words:
                c.send(h2grpc.settings(ack=True))
            if f.name == 'PING' and not ack and 'ping-ack' not in words:
                c.send(h2grpc.ping(f.payload, ack=True))
            if f.name == 'DATA' and f.flags & 1:            # the request is complete
                if 'slow' in words:
                    time.sleep(4)
                c.send(*answer(f.sid))
    c.sock.close()
```

</details>

<details>
<summary>Code (hand_server.sh)</summary>

```bash
#!/bin/bash
# The C++ client against the hand-written server, first complete, then with one
# thing left out. Needs ./client, hand_server.py and h2grpc.py.
#   unshare --user --map-root-user --net bash hand_server.sh
set -eu
export LC_ALL=C
ip link set lo up

try() {                                       # try LABEL "WORDS FOR THE SERVER" NAME...
    local label=$1 words=$2
    shift 2
    python3 hand_server.py 50051 $words > hand_server.log &
    server=$!
    until ss -ltnH 'sport = :50051' | grep -q .; do sleep 0.05; done
    echo "$label"
    ./client 127.0.0.1:50051 latest "$@" 2> /dev/null | cut -c 13-
    kill $server
    wait $server || true
}
try 'complete server:' '' cpu_temp
try 'no content-type:' content-type cpu_temp
try 'no :status:' status cpu_temp
try 'no first HEADERS frame:' headers cpu_temp
try 'no trailers, END_STREAM on DATA:' trailers cpu_temp
try 'no SETTINGS frame:' settings cpu_temp
try 'no SETTINGS ACK, two calls:' settings-ack cpu_temp cpu_temp
try 'no PING ACK, two calls:' ping-ack cpu_temp cpu_temp
try 'no first HEADERS frame and no ACK at all, two calls:' 'headers settings-ack ping-ack' \
    cpu_temp cpu_temp
long_name() { head -c "$1" /dev/zero | tr '\0' x; }
try 'a request of 65535 bytes DATA:' '' "$(long_name 65526)"
try 'a request of 65536 bytes DATA:' '' "$(long_name 65527)"
echo
names=$(printf 'cpu_temp %.0s' $(seq 17))
start=$SECONDS
try 'no ACK at all, each answer 4 s late, the calls and their result:' \
    'settings-ack ping-ack slow' $names | uniq -c | sed 's/^ *1 no/no/'
echo "the calls took $((SECONDS - start)) s, connections: $(grep -c new hand_server.log)"
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net bash hand_server.sh
# -> complete server:
# -> cpu_temp time_ms=1798156800000 gauge=41.5
# -> no content-type:
# -> cpu_temp time_ms=1798156800000 gauge=41.5
# -> no :status:
# -> cpu_temp time_ms=1798156800000 gauge=41.5
# -> no first HEADERS frame:
# -> cpu_temp time_ms=1798156800000 gauge=41.5
# -> no trailers, END_STREAM on DATA:
# -> UNKNOWN: Stream removed (Data frame with END_STREAM flag received)
# -> no SETTINGS frame:
# -> DEADLINE_EXCEEDED: Deadline Exceeded
# -> no SETTINGS ACK, two calls:
# -> cpu_temp time_ms=1798156800000 gauge=41.5
# -> cpu_temp time_ms=1798156800000 gauge=41.5
# -> no PING ACK, two calls:
# -> cpu_temp time_ms=1798156800000 gauge=41.5
# -> cpu_temp time_ms=1798156800000 gauge=41.5
# -> no first HEADERS frame and no ACK at all, two calls:
# -> cpu_temp time_ms=1798156800000 gauge=41.5
# -> cpu_temp time_ms=1798156800000 gauge=41.5
# -> a request of 65535 bytes DATA:
# -> cpu_temp time_ms=1798156800000 gauge=41.5
# -> a request of 65536 bytes DATA:
# -> DEADLINE_EXCEEDED: Deadline Exceeded
# ->
# -> no ACK at all, each answer 4 s late, the calls and their result:
# ->      17 cpu_temp time_ms=1798156800000 gauge=41.5
# -> the calls took 69 s, connections: 1
```

</details>

<div align="center">

| Phần server không gửi | Kết quả ở client C++ |
|:---|:---|
| `content-type`, `:status`, hay cả frame HEADERS đầu | Thành công |
| SETTINGS ACK hay PING ACK | Thành công |
| Cả ba thứ trên cùng lúc: HEADERS đầu, SETTINGS ACK và PING ACK | Thành công |
| Trailer (END_STREAM đặt trên DATA) | `UNKNOWN`, dù message đã tới đủ |
| SETTINGS | `DEADLINE_EXCEEDED`, vì client không gửi request (mục 3.1) |
| WINDOW_UPDATE | Thành công với request có 65535 byte DATA, `DEADLINE_EXCEEDED` với 65536 byte |

</div>

Vậy server chỉ cần gửi ba thứ: SETTINGS, DATA có tiền tố, và trailer có `grpc-status`. Đây là mức mà client C++ chấp nhận, client khác có thể kiểm tra kỹ hơn. Server này không bao giờ mở thêm cửa sổ. Vì vậy request dừng đúng ở cửa sổ mặc định của HTTP/2 là 65535 byte ([note HTTP/2 mục 7.1](../../http/version/2/2.md#71-cửa-sổ-của-stream)).

Phần cuối của Output gửi 17 lời gọi, mỗi lời gọi 4 giây, tới một server không gửi ACK nào. Client không báo lỗi gì trong 69 giây, vì keepalive, cách gửi PING để kiểm tra kết nối, mặc định tắt ở client (mục 7.5). Khi keepalive tắt, thời hạn chờ PING ACK và thời hạn chờ SETTINGS ACK đều là vô hạn ([chttp2_transport.cc dòng 446-472](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L446-L472)). Server C++ thì chặt hơn. Lab sau cho ba client viết tay gọi nó một lần rồi im lặng, trong đó hai client thiếu ACK:

<details>
<summary>Code (no_ack.py)</summary>

```python
# Three hand-written clients at the same time against the C++ server: a complete one,
# one without SETTINGS ACK, one without PING ACK. Each makes one correct call, then
# waits for 70 seconds without traffic. Needs h2grpc.py.
#   python3 no_ack.py ADDRESS
import sys
import threading
import h2grpc

FIELDS = [(':method', 'POST'), (':scheme', 'http'), (':path', '/metrics.MetricService/Latest'),
          (':authority', 'lab'), ('te', 'trailers'), ('content-type', 'application/grpc')]
CLIENTS = ['complete', 'no SETTINGS ACK', 'no PING ACK']
lines = {}

def client(kind):
    c = h2grpc.connect(sys.argv[1], 50051)
    c.send(h2grpc.PREFACE, h2grpc.settings(), h2grpc.headers(1, FIELDS),
           h2grpc.data(1, h2grpc.message(b'\x0a\x08cpu_temp'), end=True))
    lines[kind] = []
    frames = c.read(until=lambda f: True, idle=70)          # one frame, or none in 70 s
    while frames:
        f = frames[0]
        if f.name == 'SETTINGS' and not f.flags & 1 and kind != 'no SETTINGS ACK':
            c.send(h2grpc.settings(ack=True))
        if f.name == 'PING' and not f.flags & 1 and kind != 'no PING ACK':
            c.send(h2grpc.ping(f.payload, ack=True))
        if f.name in ('PING', 'GOAWAY') or f.name == 'HEADERS' and f.flags & 1:
            text = 'PING' if f.name == 'PING' else h2grpc.show(f)     # its 8 bytes are random
            lines[kind].append('%6.1f s  %s' % (f.ms / 1000, text))
        frames = c.read(until=lambda f: True, idle=70)
    lines[kind].append('the connection: ' + c.end)
    c.sock.close()

threads = [threading.Thread(target=client, args=[kind]) for kind in CLIENTS]
for t in threads:
    t.start()
for t in threads:
    t.join()
for kind in CLIENTS:
    print(kind + ':')
    for line in lines[kind]:
        print('  ' + line)
```

</details>

<details>
<summary>Code (no_ack.sh)</summary>

```bash
#!/bin/bash
# Runs no_ack.py against ./server on loopback.
#   unshare --user --map-root-user --net bash no_ack.sh
set -eu
ip link set lo up
./server 127.0.0.1:50051 > /dev/null 2>&1 &
server=$!
until ss -ltnH 'sport = :50051' | grep -q .; do sleep 0.05; done
python3 no_ack.py 127.0.0.1
kill $server
wait $server || true
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net bash no_ack.sh
# -> complete:
# ->      0.0 s  PING
# ->      0.0 s  HEADERS[1] 15 END_STREAM grpc-status=0
# ->   the connection: open
# -> no SETTINGS ACK:
# ->      0.0 s  PING
# ->      0.0 s  HEADERS[1] 15 END_STREAM grpc-status=0
# ->     60.0 s  GOAWAY[0] 24 last_stream_id=1 SETTINGS_TIMEOUT debug=settings_timeout
# ->   the connection: FIN
# -> no PING ACK:
# ->      0.0 s  PING
# ->      0.0 s  HEADERS[1] 15 END_STREAM grpc-status=0
# ->     60.0 s  GOAWAY[0] 20 last_stream_id=1 ENHANCE_YOUR_CALM debug=ping_timeout
# ->   the connection: FIN
```

</details>

Server đóng kết nối thiếu SETTINGS ACK sau 60 giây, bằng GOAWAY `settings_timeout`. Kết nối thiếu PING ACK cũng bị đóng sau 60 giây, bằng GOAWAY `ping_timeout` ([chttp2_transport.cc dòng 453-472](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L453-L472)).

**Server C++ kiểm tra gì.** Client viết tay dưới đây gửi `Latest` tới server C++, và mỗi lần sửa đúng một chỗ của request. Server của lab đếm số lần handler chạy, và trả lại tên mà handler nhận được:

<details>
<summary>Code (count_server.cpp)</summary>

```cpp
// A server for the hand-written client bad_requests.py. It makes visible what
// ./server does not show: whether a handler ran, and with which deadline.
//   bash mkgrpc.sh count_server.cpp && ./count_server 127.0.0.1:50053
// Latest answers any name; gauge is the time left until the deadline in seconds,
// or -1 without a deadline. Report answers how many times Latest has run.
#include <grpcpp/grpcpp.h>

#include <atomic>
#include <chrono>
#include <string>

#include "metric_service.grpc.pb.h"

using std::chrono::system_clock;

class count_service final : public metrics::MetricService::Service {
    std::atomic<int> latest_runs{0};

    grpc::Status Latest(grpc::ServerContext* context, const metrics::LatestRequest* request,
                        metrics::Sample* response) override {
        latest_runs++;
        response->set_name(std::string(request->name()));
        response->set_gauge(-1);
        if (context->deadline() != system_clock::time_point::max()) {
            std::chrono::duration<double> left = context->deadline() - system_clock::now();
            response->set_gauge(left.count());
        }
        return grpc::Status::OK;
    }

    grpc::Status Report(grpc::ServerContext*, grpc::ServerReader<metrics::Sample>*,
                        metrics::ReportSummary* response) override {
        response->set_accepted(latest_runs);
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    count_service service;
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (bad_requests.py)</summary>

```python
# A hand-written client that breaks one rule of a gRPC request per case. The server
# is ./count_server, which tells whether its handler ran. Needs h2grpc.py.
#   python3 bad_requests.py ADDRESS table    every case once; then a correct call
#                                            on the same connection
#   python3 bad_requests.py ADDRESS repeat   cases that depend on timing, 20 runs
#   python3 bad_requests.py ADDRESS trace    only the two cases with flag 2, once
#   python3 bad_requests.py ADDRESS delay    time until the answer, 10 runs
import collections
import statistics
import struct
import sys
import time
import h2grpc

PATH = '/metrics.MetricService/Latest'
FIELDS = [(':method', 'POST'), (':scheme', 'http'), (':path', PATH), (':authority', 'lab'),
          ('te', 'trailers'), ('content-type', 'application/grpc')]
REQUEST = b'\x0a\x08cpu_temp'                 # LatestRequest: field 1, 8 bytes
MESSAGE = h2grpc.message(REQUEST)             # 15 bytes, with the prefix

def without(name):
    return [f for f in FIELDS if f[0] != name]

def change(name, value):
    return [(n, value if n == name else v) for n, v in FIELDS]

def call(fields=FIELDS, body=MESSAGE, end=True):
    return [h2grpc.headers(1, fields), h2grpc.data(1, body, end)]

def add(name, value, body=MESSAGE):
    return call(FIELDS + [(name, value)], body)

def prefix(length):                           # says length, the message has 10 bytes
    return call(body=b'\0' + h2grpc.u32(length) + REQUEST)

CASES = [
    ('nothing', call()),
    None,
    ('unknown method in :path', call(change(':path', '/metrics.MetricService/Nope'))),
    ('unknown service in :path', call(change(':path', '/metrics.Nope/Latest'))),
    (':path without the first /', call(change(':path', PATH[1:]))),
    ('no :path', call(without(':path'))),
    ('no te', call(without('te'))),
    ('te: gzip', call(change('te', 'gzip'))),
    ('no content-type', call(without('content-type'))),
    ('content-type: text/plain', call(change('content-type', 'text/plain'))),
    ('content-type: application/json', call(change('content-type', 'application/json'))),
    (':method: GET', call(change(':method', 'GET'))),
    ('no :scheme', call(without(':scheme'))),
    (':scheme: ftp', call(change(':scheme', 'ftp'))),
    ('no :authority', call(without(':authority'))),
    ('host instead of :authority', call(without(':authority') + [('host', 'lab')])),
    None,
    ('grpc-timeout: 100m', add('grpc-timeout', '100m')),
    ('grpc-timeout: abc', add('grpc-timeout', 'abc')),
    ('grpc-timeout: 5X', add('grpc-timeout', '5X')),
    ('grpc-timeout: 123456789m', add('grpc-timeout', '123456789m')),
    ('grpc-timeout: 1234567890m', add('grpc-timeout', '1234567890m')),
    ('grpc-encoding: snappy, flag 1',
     add('grpc-encoding', 'snappy', h2grpc.message(REQUEST, flag=1))),
    ('a field name X-Trace', add('X-Trace', '1')),
    ('connection: keep-alive', add('connection', 'keep-alive')),
    ('trace-bin: ***', add('trace-bin', '***')),
    ('a field value of 17000 bytes', add('x-big', 'a' * 17000)),
    None,
    ('flag 1, no grpc-encoding', call(body=h2grpc.message(REQUEST, flag=1))),
    ('flag 2', call(body=h2grpc.message(REQUEST, flag=2))),
    ('no prefix', call(body=REQUEST)),
    ('prefix says 11 of 10 bytes', prefix(11)),
    ('prefix says 9 of 10 bytes', prefix(9)),
    ('prefix says 4194304 bytes', prefix(4194304)),
    ('prefix says 4194305 bytes', prefix(4194305)),
    ('END_STREAM on HEADERS, no DATA', [h2grpc.headers(1, FIELDS, end=True)]),
    ('empty DATA', call(body=b'')),
    ('two messages', call(body=MESSAGE * 2)),
    ('a message of 0 bytes', call(body=h2grpc.message(b''))),
    ('a message that is no Protobuf', call(body=h2grpc.message(b'\x0a\xff'))),
    ('a name that is no UTF-8', call(body=h2grpc.message(b'\x0a\x04cpu\xff'))),
    ('no END_STREAM', call(end=False)),
    ('DATA with 0 bytes of padding',          # flags PADDED and END_STREAM, then Pad Length
     [h2grpc.headers(1, FIELDS), h2grpc.frame(0, 9, 1, b'\0' + MESSAGE)]),
    None,
    ('HEADERS twice, no END_STREAM', [h2grpc.headers(1, FIELDS), h2grpc.headers(1, FIELDS)]),
    ('HPACK index 100', [h2grpc.headers(1, b'\xe4')]),
    ('field block cut off', [h2grpc.headers(1, h2grpc.encode(FIELDS)[:-3])]),
]

def connect():
    c = h2grpc.connect(sys.argv[1], 50053)
    c.send(h2grpc.PREFACE, h2grpc.settings())
    c.read(until='SETTINGS')
    c.send(h2grpc.settings(ack=True))
    return c

def latest_runs():                            # one byte: this program stays below 128 runs
    c = connect()
    c.send(h2grpc.headers(1, change(':path', '/metrics.MetricService/Report'), end=True))
    c.read(until=1)
    payload = c.reader.streams[1].messages[0][1]             # tag 08 and the count, or empty
    c.sock.close()
    return payload[1] if payload else 0

def answer(c, sid):                           # its frames, also a RST_STREAM after the end
    frames = c.read(until=sid, idle=1.5) + c.read(idle=0.05)
    return [f for f in frames if f.sid == sid and f.type in (0, 1, 3) or f.name == 'GOAWAY']

def words(frames):                            # -> the frames in one line, grpc-message; HEADERS
                                              # is followed by the value of :status
    text, note = [], ''
    for f in frames:
        fields = dict(f.fields or [])
        note = fields.get('grpc-message', note)
        item = [f.name]
        if ':status' in fields:
            item.append(fields[':status'])
        if 'grpc-status' in fields:
            item.append('grpc-status=' + fields['grpc-status'])
        if f.type == 3:
            item.append(h2grpc.error_name(f.code))
        text.append(' '.join(item))
    return ', '.join(text) or 'nothing', note

def seen(c):                                  # what the handler got: name, time to the deadline
    payload = c.reader.streams[1].messages[0][1]
    size = payload[1]
    gauge = struct.unpack('<d', payload[3 + size:])[0]
    name = h2grpc.quote(payload[2:2 + size])
    return name if gauge == -1 else '%s %.1f s' % (name, round(gauge, 1) + 0.0)

def run(frames):                              # -> connection, answer, handler
    before = latest_runs()
    c = connect()
    c.send(*frames)
    frames = answer(c, 1)
    handler = 'ran' if latest_runs() > before else '-'
    if 1 in c.reader.streams:
        handler = seen(c)
    return c, frames, handler

def table():
    row = '%-30s  %-19s  %-4s  %s'
    print(row % ('changed', 'handler got', 'next', 'answer'))
    for case in CASES:
        if case is None:
            print()
            continue
        c, frames, handler = run(case[1])
        c.send(h2grpc.headers(3, FIELDS), h2grpc.data(3, MESSAGE, end=True))
        after = words(answer(c, 3))[0]
        text, note = words(frames)
        print(row % (case[0], handler, 'OK' if after.endswith('=0') else c.end, text))
        if note:
            print('    "%s"' % note)
        c.sock.close()

FLAG_2 = call(body=h2grpc.message(REQUEST, flag=2))
FLAG_2_CASES = [('flag 2, HEADERS and DATA in one write', [FLAG_2]),
                ('flag 2, DATA 20 ms after HEADERS', [FLAG_2[:1], FLAG_2[1:]])]

def trace():                                  # the log of the server tells the rest
    for _, writes in FLAG_2_CASES:
        c = connect()
        c.send_each(*[b''.join(w) for w in writes], gap=0.02)
        answer(c, 1)
        c.sock.close()

def repeat():
    cases = FLAG_2_CASES + [('grpc-timeout: 1n', [add('grpc-timeout', '1n')]),
                            ('grpc-timeout: 0m', [add('grpc-timeout', '0m')])]
    for label, writes in cases:
        counts = collections.Counter()
        before = latest_runs()
        for _ in range(20):
            c = connect()
            c.send_each(*[b''.join(w) for w in writes], gap=0.02)
            text, note = words(answer(c, 1))
            if 1 in c.reader.streams:
                note = 'handler got ' + seen(c)
            counts[text, note] += 1
            c.sock.close()
        print('%s: the handler ran %d times' % (label, latest_runs() - before))
        for (text, note), n in counts.most_common():
            print('  %2d of 20  %s; %s' % (n, text, note))

def delay():
    for label, frames in [('unknown method', call(change(':path', '/metrics.MetricService/Nope'))),
                          ('no te', call(without('te'))), ('te: gzip', call(change('te', 'gzip')))]:
        times = []
        for _ in range(10):
            c = connect()
            start = time.monotonic()
            c.send(*frames)
            c.read(until=1, idle=1.5)
            times.append((time.monotonic() - start) * 1000)
            c.sock.close()
        print('%-14s  %s  median %.0f ms, %.0f to %.0f' % (
            label, ' '.join('%4.0f' % t for t in times), statistics.median(times),
            min(times), max(times)))

{'table': table, 'repeat': repeat, 'trace': trace, 'delay': delay}[sys.argv[2]]()
```

</details>

<details>
<summary>Code (bad_requests.sh)</summary>

```bash
#!/bin/bash
# Runs bad_requests.py against ./count_server on loopback.
#   unshare --user --map-root-user --net bash bad_requests.sh table|repeat|trace|delay
set -eu
ip link set lo up
if [ "$1" = trace ]; then export GRPC_TRACE=http; fi
GRPC_VERBOSITY=debug ./count_server 127.0.0.1:50053 > count_server.log 2>&1 &
server=$!
until ss -ltnH 'sport = :50053' | grep -q .; do sleep 0.05; done
python3 bad_requests.py 127.0.0.1 "$1"
kill $server
wait $server || true
if [ "$1" = table ]; then
    echo
    echo 'the log of the server:'
    grep -oE '(Failed call creation|Error parsing|String field).*' count_server.log |
        cut -c 1-100 | sort | uniq -c
fi
if [ "$1" = trace ]; then                     # frames of stream 1, tries to read the message
    sed -nE 's/.*INCOMING\S+ (.*) id:0x00000001$/\1/p
             s/.*(RECV_MESSAGE)$/\1/p
             s/.*(maybe_complete_recv_message) \S+ \S+ (.*)/\1 \2/p
             s/.*(Deframe data frame: .*) \[.*/\1/p' count_server.log | sed '1!s/^HEAD/\n&/'
fi
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh count_server.cpp
unshare --user --map-root-user --net bash bad_requests.sh table
# -> changed                         handler got          next  answer
# -> nothing                         cpu_temp             OK    HEADERS 200, DATA, HEADERS grpc-status=0
# ->
# -> unknown method in :path         -                    OK    HEADERS 200 grpc-status=12
# -> unknown service in :path        -                    OK    HEADERS 200 grpc-status=12
# -> :path without the first /       -                    OK    HEADERS 200 grpc-status=12
# -> no :path                        -                    OK    RST_STREAM INTERNAL_ERROR
# -> no te                           -                    OK    RST_STREAM INTERNAL_ERROR
# -> te: gzip                        -                    OK    HEADERS 200 grpc-status=13, RST_STREAM NO_ERROR
# ->     "Error parsing 'te' metadata"
# -> no content-type                 cpu_temp             OK    HEADERS 200, DATA, HEADERS grpc-status=0
# -> content-type: text/plain        cpu_temp             OK    HEADERS 200, DATA, HEADERS grpc-status=0
# -> content-type: application/json  cpu_temp             OK    HEADERS 200, DATA, HEADERS grpc-status=0
# -> :method: GET                    -                    OK    RST_STREAM INTERNAL_ERROR
# -> no :scheme                      -                    OK    RST_STREAM INTERNAL_ERROR
# -> :scheme: ftp                    -                    OK    HEADERS 200 grpc-status=13, RST_STREAM NO_ERROR
# ->     "Error parsing ':scheme' metadata"
# -> no :authority                   -                    OK    RST_STREAM INTERNAL_ERROR
# -> host instead of :authority      cpu_temp             OK    HEADERS 200, DATA, HEADERS grpc-status=0
# ->
# -> grpc-timeout: 100m              cpu_temp 0.1 s       OK    HEADERS 200, DATA, HEADERS grpc-status=0
# -> grpc-timeout: abc               -                    OK    HEADERS 200 grpc-status=13, RST_STREAM NO_ERROR
# ->     "Error parsing 'grpc-timeout' metadata"
# -> grpc-timeout: 5X                -                    OK    HEADERS 200 grpc-status=13, RST_STREAM NO_ERROR
# ->     "Error parsing 'grpc-timeout' metadata"
# -> grpc-timeout: 123456789m        cpu_temp 123456.8 s  OK    HEADERS 200, DATA, HEADERS grpc-status=0
# -> grpc-timeout: 1234567890m       cpu_temp             OK    HEADERS 200, DATA, HEADERS grpc-status=0
# -> grpc-encoding: snappy, flag 1   -                    OK    HEADERS 200 grpc-status=13, RST_STREAM NO_ERROR
# ->     "Error parsing 'grpc-encoding' metadata"
# -> a field name X-Trace            -                    OK    HEADERS 200 grpc-status=13, RST_STREAM NO_ERROR
# ->     "Illegal header key: X-Trace"
# -> connection: keep-alive          cpu_temp             OK    HEADERS 200, DATA, HEADERS grpc-status=0
# -> trace-bin: ***                  -                    OK    HEADERS 200 grpc-status=13, RST_STREAM NO_ERROR
# ->     "Error parsing 'trace-bin' metadata: illegal base64 encoding"
# -> a field value of 17000 bytes    -                    OK    HEADERS 200 grpc-status=8, RST_STREAM NO_ERROR
# ->     "received metadata size exceeds hard limit (value length 17000 vs. 16384)"
# ->
# -> flag 1, no grpc-encoding        -                    OK    HEADERS 200 grpc-status=13, RST_STREAM NO_ERROR
# ->     "Compression bit set but no encoding configured"
# -> flag 2                          ""                   OK    HEADERS 200, DATA, HEADERS grpc-status=0
# -> no prefix                       ""                   OK    HEADERS 200, DATA, HEADERS grpc-status=0
# -> prefix says 11 of 10 bytes      -                    OK    HEADERS 200 grpc-status=13
# ->     "Couldn't initialize byte buffer reader"
# -> prefix says 9 of 10 bytes       -                    OK    HEADERS 200 grpc-status=13
# -> prefix says 4194304 bytes       -                    OK    HEADERS 200 grpc-status=13
# ->     "Couldn't initialize byte buffer reader"
# -> prefix says 4194305 bytes       -                    OK    HEADERS 200 grpc-status=8, RST_STREAM NO_ERROR
# ->     "SERVER: Received message larger than max (4194305 vs. 4194304)"
# -> END_STREAM on HEADERS, no DATA  -                    OK    HEADERS 200 grpc-status=13
# ->     "Couldn't initialize byte buffer reader"
# -> empty DATA                      -                    OK    HEADERS 200 grpc-status=13
# ->     "Couldn't initialize byte buffer reader"
# -> two messages                    cpu_temp             OK    HEADERS 200, DATA, HEADERS grpc-status=0
# -> a message of 0 bytes            ""                   OK    HEADERS 200, DATA, HEADERS grpc-status=0
# -> a message that is no Protobuf   -                    OK    HEADERS 200 grpc-status=13
# -> a name that is no UTF-8         -                    OK    HEADERS 200 grpc-status=13
# -> no END_STREAM                   cpu_temp             OK    HEADERS 200, DATA, HEADERS grpc-status=0, RST_STREAM NO_ERROR
# -> DATA with 0 bytes of padding    -                    OK    RST_STREAM PROTOCOL_ERROR, HEADERS 200 grpc-status=13
# ->     "Couldn't initialize byte buffer reader"
# ->
# -> HEADERS twice, no END_STREAM    -                    FIN   HEADERS 200 grpc-status=14, RST_STREAM NO_ERROR
# ->     "Failed parsing HTTP/2 (Trailing metadata frame received without an end-o-stream)"
# -> HPACK index 100                 -                    FIN   HEADERS 200 grpc-status=13, RST_STREAM NO_ERROR
# ->     "Failed parsing HTTP/2 (Invalid HPACK index received (100))"
# -> field block cut off             -                    FIN   HEADERS 200 grpc-status=13, RST_STREAM NO_ERROR
# ->     "Failed parsing HTTP/2 (Incomplete header at the end of a header/continuation sequence)"
# ->
# -> the log of the server:
# ->       1 Error parsing 'grpc-encoding' metadata: invalid value
# ->       2 Error parsing 'grpc-timeout' metadata: invalid value
# ->       1 Error parsing ':scheme' metadata: invalid value
# ->       1 Error parsing 'te' metadata: invalid value
# ->       1 Failed call creation: UNKNOWN:Bad method header
# ->       1 Failed call creation: UNKNOWN:Bad :scheme header
# ->       1 Failed call creation: UNKNOWN:Bad :te header
# ->       1 Failed call creation: UNKNOWN:Missing :authority header
# ->       1 Failed call creation: UNKNOWN:Missing :method header
# ->       1 Failed call creation: UNKNOWN:Missing :path header
# ->       1 Failed call creation: UNKNOWN:Missing :scheme header
# ->       1 Failed call creation: UNKNOWN:Missing :te header
# ->       1 String field 'metrics.LatestRequest.name' contains invalid UTF-8 data when parsing a protocol buffer
```

</details>

Cột `handler got` là tên mà handler nhận được, kèm thời gian còn lại nếu request có deadline. Dấu `-` là handler không chạy. Cột `next` là kết quả của một lời gọi đúng gửi ngay sau đó trên cùng kết nối, và `FIN` là server đã đóng kết nối. Dòng trong ngoặc kép là `grpc-message`. HEADERS đầu tiên của mỗi câu trả lời đều có `:status` 200. Các ca chia thành bảy nhóm theo phản ứng của server:

<div align="center">

| Phản ứng của server | Các ca |
|:---|:---|
| Chạy handler, trả `OK` | `content-type` sai hay thiếu, `host` thay cho `:authority`, `connection: keep-alive`, `grpc-timeout` quá 8 chữ số, hai message, message dài 0 byte, thiếu END_STREAM. Cờ nén 2 hay thiếu tiền tố, khi HEADERS và DATA tới cùng lúc (giải thích ở dưới) |
| `grpc-status` 12, không có câu mô tả | Method hay service không tồn tại, `:path` thiếu dấu `/` đầu |
| `RST_STREAM INTERNAL_ERROR` | Thiếu `:path`, `te`, `:scheme` hay `:authority`, và `:method` là `GET` |
| `grpc-status` 13 hay 8, kèm câu mô tả và RST_STREAM | Giá trị không đọc được, tên field có chữ hoa, cờ nén 1 mà thiếu `grpc-encoding`, field hay message quá lớn |
| `grpc-status` 13, không có RST_STREAM | Không có message, độ dài trong tiền tố sai, nội dung không phải Protobuf, chuỗi không phải UTF-8 |
| `RST_STREAM PROTOCOL_ERROR`, rồi `grpc-status` 13 | DATA có padding |
| Đóng cả kết nối | Lỗi HPACK, HEADERS thứ hai không có END_STREAM |

</div>

Nhóm thứ ba khó tìm lỗi nhất, vì RST_STREAM không chở lý do. Lý do như `Missing :te header` chỉ nằm trong log của server, và chỉ hiện khi đặt `GRPC_VERBOSITY=debug`. Nhóm cuối làm hỏng cả các lời gọi khác, vì sau lỗi HPACK hai phía không còn cùng một bảng động để giải mã các header tiếp theo. Bốn điều khác đáng chú ý:

- **Thiếu tiền tố.** Byte đầu của message, ở đây là `0a`, bị đọc thành cờ nén. C-core có kiểm tra cờ này ([frame_data.cc dòng 105-120](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/frame_data.cc#L105-L120)), nhưng lỗi không tới được ứng dụng khi HEADERS và DATA tới cùng lúc. Handler chạy với một request rỗng, và client nhận `OK`.
- **Hai message trong lời gọi unary.** Handler nhận message đầu. Message thứ hai bị bỏ mà không có lỗi nào.
- **Content-type.** Đặc tả nói server nên trả mã HTTP 415 khi `content-type` không bắt đầu bằng `application/grpc` ([PROTOCOL-HTTP2.md dòng 64](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L64)). C-core cố ý nhận mọi giá trị ([metadata_batch.cc dòng 145-147](https://github.com/grpc/grpc/blob/v1.86.1/src/core/call/metadata_batch.cc#L145-L147)).
- **Padding.** HTTP/2 cho phép DATA có padding ([note HTTP/2 mục 5.2](../../http/version/2/2.md#52-padding)), nhưng chttp2 từ chối mọi cờ khác END_STREAM trên DATA ([frame_data.cc dòng 40-43](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/frame_data.cc#L40-L43)). Nó hủy stream và bỏ frame đó, nên server còn trả mã 13 vì không có message.

Vài ca phụ thuộc vào thời điểm, nên lab chạy lại mỗi ca 20 lần. Lệnh thứ hai đo thời gian chờ câu trả lời, mỗi ca 10 lần:

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net bash bad_requests.sh repeat
# -> flag 2, HEADERS and DATA in one write: the handler ran 20 times
# ->   20 of 20  HEADERS 200, DATA, HEADERS grpc-status=0; handler got ""
# -> flag 2, DATA 20 ms after HEADERS: the handler ran 0 times
# ->   20 of 20  HEADERS 200 grpc-status=13; Couldn't initialize byte buffer reader
# -> grpc-timeout: 1n: the handler ran 20 times
# ->   19 of 20  HEADERS 200, DATA, HEADERS grpc-status=0; handler got cpu_temp 0.0 s
# ->    1 of 20  HEADERS 200 grpc-status=4, RST_STREAM NO_ERROR; Deadline Exceeded
# -> grpc-timeout: 0m: the handler ran 20 times
# ->   20 of 20  HEADERS 200 grpc-status=4, RST_STREAM NO_ERROR; Deadline Exceeded
unshare --user --map-root-user --net bash bad_requests.sh delay
# -> unknown method     0    0    0    0    0    0    0    0    0    0  median 0 ms, 0 to 0
# -> no te            112  102  102  131  105  126  847  104  173  117  median 115 ms, 102 to 847
# -> te: gzip         106  103  106  974  109  102  102  160  620  103  median 106 ms, 102 to 974
```

</details>

Request có cờ nén 2 chạy handler cả 20 lần khi HEADERS và DATA đi trong một lần ghi. Khi DATA tới sau HEADERS 20 ms, cả 20 lần đều nhận mã 13 và handler không chạy. Vì vậy cùng một client sai có thể lúc được lúc không, tùy cách các frame tới nơi. Hai ca `grpc-timeout` thuộc về mục 6.2.

Trace `http` của server cho thấy vì sao thứ tự đó quan trọng. Nhóm dòng đầu là ca một lần ghi, nhóm sau là ca DATA tới muộn:

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net bash bad_requests.sh trace
# -> HEADERS:END_HEADERS len:99
# -> DATA:END_STREAM len:15
# -> RECV_MESSAGE
# -> maybe_complete_recv_message seen_error=false
# -> Deframe data frame: UNKNOWN: Bad GRPC frame type 0x02
# ->
# -> HEADERS:END_HEADERS len:99
# -> RECV_MESSAGE
# -> maybe_complete_recv_message seen_error=false
# -> DATA:END_STREAM len:15
# -> maybe_complete_recv_message seen_error=false
# -> Deframe data frame: UNKNOWN: Bad GRPC frame type 0x02
# -> maybe_complete_recv_message seen_error=true
```

</details>

`RECV_MESSAGE` là lúc ứng dụng xin một message, `maybe_complete_recv_message` là mỗi lần chttp2 thử trả message đó, còn `Deframe data frame` là kết quả đọc tiền tố.

- **Một lần ghi.** Khi ứng dụng xin message, DATA và END_STREAM đã được đọc xong. chttp2 gặp cờ sai, ghi nhận lỗi vào `seen_error` và xóa các byte. Vì stream đã hết, lần xin vẫn được coi là xong mà không kèm lỗi ([chttp2_transport.cc dòng 2394-2398](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L2394-L2398), [dòng 2418-2427](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L2418-L2427)). Ứng dụng nhận một message rỗng, và handler chạy.
- **DATA tới muộn.** Ứng dụng đã xin message và đang chờ. chttp2 cũng gặp cờ sai và xóa các byte, nhưng lúc này nó chưa xử lý END_STREAM của frame đó, nên lần xin vẫn chờ ([frame_data.cc dòng 184-198](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/frame_data.cc#L184-L198)). Khi xử lý END_STREAM, nó không còn byte nào, nên báo là không có message ([chttp2_transport.cc dòng 2407-2408](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L2407-L2408)). Server trả mã 13, giống như khi request không có message.

Lỗi về method được trả lời ngay. Lỗi mà thư viện phát hiện trong header thì được trả lời sau 102 tới 974 ms, vì tarpit (mục 3.5). Client viết tay nhận lỗi chậm như vậy là dấu hiệu header của nó sai, không phải server chậm.

## 4. Bốn kiểu lời gọi

Cả bốn kiểu lời gọi dùng chung một khung trên dây: client gửi header rồi các message, server gửi header, các message, rồi trailer. Chúng chỉ khác số message ở mỗi chiều. Mục này xem các message đi theo thời gian, rồi xem điều gì giữ bên gửi lại khi bên nhận đọc chậm.

### 4.1. Luồng message theo thời gian

**Bốn kiểu trên dây.** Lab dưới đây bắt gói ở cả `laptop` và `web`, nên mỗi frame có hai thời điểm. Hai máy này là hai namespace của cùng một máy đo, dùng chung một đồng hồ, nên hai cột thời gian so được với nhau. Chương trình đầu ghép hai file capture thành các frame của từng lời gọi. Chương trình thứ hai thống kê thời gian qua năm lần chạy:

<details>
<summary>Code (call_frames.py)</summary>

```python
# The frames of every call in a pair of captures, taken on both ends at the same time.
#   python3 call_frames.py LAPTOP.pcap WEB.pcap [CALL...]
# Needs h2grpc.py. Only HEADERS, DATA and RST_STREAM. Each line has the time of the frame
# on the laptop and on the web server, in ms since the request HEADERS left the laptop.
# Equal frames within 1 ms share a line, with the times of the first: "9 x DATA ...".
# CALL: the numbers of the calls to print, counted from 1; without it all of them.
import sys
import h2grpc

SHOWN = (':path', ':status', 'grpc-status', 'grpc-message')

class pair:                                   # one frame, seen on both ends
    def __init__(self, frame, up, laptop_ns, web_ns):
        self.frame, self.up = frame, up       # up: from the laptop to the web server
        self.laptop_ns, self.web_ns = laptop_ns, web_ns
        self.last = frame.type < 2 and frame.flags & 1 == 1               # END_STREAM

def one_side(name):                           # -> {(connection, stream, up): [(frame, ns)]}
    found = {}
    numbers = {}                              # only connections with a call count: the end of
                                              # an older one can be in one of the two files
    for s in h2grpc.read_pcap(name):
        for f in s.frames:
            if f.type in (0, 1, 3):
                conn = numbers.setdefault(s.conn, len(numbers) + 1)
                key = conn, f.sid, s.dport == 50051
                found.setdefault(key, []).append((f, s.ns))
    return found

def read_calls(laptop, web):                  # -> one list of pairs per call, in time order
    calls = {}
    there = one_side(web)
    for key, frames in one_side(laptop).items():
        for (f, laptop_ns), (g, web_ns) in zip(frames, there[key], strict=True):
            calls.setdefault(key[:2], []).append(pair(f, key[2], laptop_ns, web_ns))
    return [sorted(calls[k], key=lambda p: p.laptop_ns) for k in sorted(calls)]

def text(f):
    words = [f.name, str(f.length)]
    if f.type < 2 and f.flags & 1:
        words.append('END_STREAM')
    if f.type == 1:
        words += ['%s=%s' % (n, h2grpc.quote(v)) for n, v in f.fields if n in SHOWN]
    else:
        words.append(f.text)
    if f.type == 0 and f.content[5:6] == b'\n':                           # field 1: the name
        words.append(f.content[7:7 + f.content[6]].decode() or '""')
    return ' '.join(words).rstrip()

def print_call(call):
    lines = []                                # [first pair, text, how many]
    for p in call:
        what = text(p.frame)
        if lines and lines[-1][1] == what and p.laptop_ns - lines[-1][0].laptop_ns < 1e6:
            lines[-1][2] += 1
        else:
            lines.append([p, what, 1])
    start = call[0].laptop_ns
    for p, what, count in lines:
        if count > 1:
            what = '%d x %s' % (count, what)
        print('%7.1f %s %7.1f   %s' % ((p.laptop_ns - start) / 1e6, '->' if p.up else '<-',
                                       (p.web_ns - start) / 1e6, what))

if __name__ == '__main__':
    calls = read_calls(sys.argv[1], sys.argv[2])
    print('%7s    %7s' % ('laptop', 'web'))
    for number in [int(a) for a in sys.argv[3:]] or range(1, len(calls) + 1):
        print('call %d' % number)
        print_call(calls[number - 1])
```

</details>

<details>
<summary>Code (kinds_times.py)</summary>

```python
# Times of the four calls over all runs of four_kinds.sh, in ms on the laptop's clock.
#   python3 kinds_times.py RUNS
# Needs call_frames.py and h2grpc.py.
import statistics
import sys
import call_frames

rows = {}                                     # what is measured -> one time per run
one_way = []                                  # every frame: from one interface to the other

def note(what, before, after):
    rows.setdefault(what, []).append((after.laptop_ns - before.laptop_ns) / 1e6)

for run in range(1, int(sys.argv[1]) + 1):
    calls = call_frames.read_calls('kinds_laptop_%d.pcap' % run, 'kinds_web_%d.pcap' % run)
    for kind, call in zip(('latest', 'watch', 'report', 'tail'), calls, strict=True):
        answer = next(p for p in call if not p.up)
        half_close = next(p for p in call if p.up and p.last)
        trailers = next(p for p in call if not p.up and p.last)
        note(kind + ': request to response HEADERS', call[0], answer)
        note(kind + ': client END_STREAM to trailers', half_close, trailers)
        one_way += [abs(p.web_ns - p.laptop_ns) / 1e6 for p in call]

def spread(times):
    return 'median %.1f, %.1f to %.1f' % (statistics.median(times), min(times), max(times))

for what, times in rows.items():
    print('%-39s %s  %s' % (what, ' '.join('%5.1f' % t for t in times), spread(times)))
print('one way, %d frames: %s' % (len(one_way), spread(one_way)))
```

</details>

<details>
<summary>Code (four_kinds.sh)</summary>

```bash
#!/bin/bash
# The four kinds of call, five times, captured on both ends: the client's output and
# the frames of the first run, then the times of all runs.
#   unshare --user --map-root-user --net --mount bash four_kinds.sh
. ./office.sh
. ./grpclab.sh
serve server.log 50051 ./server 0.0.0.0:50051
for run in 1 2 3 4 5; do
    ./capture web:eth0 2500 kinds_web_$run.pcap &
    web_capture=$!
    record 2500 kinds_laptop_$run.pcap
    for call in "latest cpu_temp" "watch cpu_temp 3 100" "report 4 50" "tail cpu_temp disk_free"; do
        echo "\$ ./client 198.51.100.10:50051 $call"
        on_laptop ./client 198.51.100.10:50051 $call
    done > kinds_client_$run.log
    wait $capture $web_capture
done
stop_server
cat kinds_client_1.log
echo
python3 call_frames.py kinds_laptop_1.pcap kinds_web_1.pcap
echo
python3 kinds_times.py 5
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash four_kinds.sh
# -> $ ./client 198.51.100.10:50051 latest cpu_temp
# ->    62.1 ms  cpu_temp time_ms=1798156800000 gauge=41.5
# -> $ ./client 198.51.100.10:50051 watch cpu_temp 3 100
# ->    61.7 ms  cpu_temp time_ms=1798156800000 gauge=41.5
# ->   162.2 ms  cpu_temp time_ms=1798156801000 gauge=42.0
# ->   262.4 ms  cpu_temp time_ms=1798156802000 gauge=42.5
# ->   262.5 ms  OK
# -> $ ./client 198.51.100.10:50051 report 4 50
# ->    41.4 ms  sent sample 1
# ->    91.5 ms  sent sample 2
# ->   141.8 ms  sent sample 3
# ->   191.9 ms  sent sample 4
# ->   212.9 ms  accepted 4
# ->   212.9 ms  OK
# -> $ ./client 198.51.100.10:50051 tail cpu_temp disk_free
# ->    65.5 ms  cpu_temp time_ms=1798156800000 gauge=41.5
# ->   115.7 ms  cpu_temp time_ms=1798156801000 gauge=42.0
# ->   165.8 ms  cpu_temp time_ms=1798156802000 gauge=42.5
# ->   165.9 ms  asked for disk_free
# ->   216.1 ms  disk_free time_ms=1798156806000 gauge=78.5
# ->   266.2 ms  disk_free time_ms=1798156807000 gauge=79.0
# ->   316.4 ms  disk_free time_ms=1798156808000 gauge=79.5
# ->   316.5 ms  half-closed
# ->   337.1 ms  OK
# ->
# ->  laptop        web
# -> call 1
# ->     0.0 ->    10.0   HEADERS 239 :path=/metrics.MetricService/Latest
# ->     0.0 ->    10.0   DATA 15 END_STREAM message 10 bytes cpu_temp
# ->    20.5 <-    10.4   HEADERS 78 :status=200
# ->    20.5 <-    10.4   DATA 46 message 41 bytes cpu_temp
# ->    20.5 <-    10.4   HEADERS 15 END_STREAM grpc-status=0
# -> call 2
# ->     0.0 ->    10.0   HEADERS 238 :path=/metrics.MetricService/Watch
# ->     0.0 ->    10.0   DATA 19 END_STREAM message 14 bytes cpu_temp
# ->    20.3 <-    10.3   HEADERS 78 :status=200
# ->    20.3 <-    10.3   DATA 46 message 41 bytes cpu_temp
# ->   120.6 <-   110.5   DATA 46 message 41 bytes cpu_temp
# ->   220.8 <-   210.7   DATA 46 message 41 bytes cpu_temp
# ->   220.8 <-   210.8   HEADERS 15 END_STREAM grpc-status=0
# -> call 3
# ->     0.0 ->    10.0   HEADERS 239 :path=/metrics.MetricService/Report
# ->     0.1 ->    10.1   DATA 32 message 27 bytes disk_free
# ->    50.2 ->    60.3   DATA 32 message 27 bytes disk_free
# ->   100.4 ->   110.5   DATA 32 message 27 bytes disk_free
# ->   150.7 ->   160.7   DATA 32 message 27 bytes disk_free
# ->   150.7 ->   160.7   DATA 0 END_STREAM
# ->   171.2 <-   161.2   HEADERS 78 :status=200
# ->   171.2 <-   161.2   DATA 7 message 2 bytes
# ->   171.2 <-   161.2   HEADERS 15 END_STREAM grpc-status=0
# -> call 4
# ->     0.0 ->    10.0   HEADERS 237 :path=/metrics.MetricService/Tail
# ->     0.1 ->    10.1   DATA 17 message 12 bytes cpu_temp
# ->    20.5 <-    10.5   HEADERS 78 :status=200
# ->    20.5 <-    10.5   DATA 46 message 41 bytes cpu_temp
# ->    70.7 <-    60.7   DATA 46 message 41 bytes cpu_temp
# ->   120.8 <-   110.8   DATA 46 message 41 bytes cpu_temp
# ->   121.2 ->   131.2   DATA 18 message 13 bytes disk_free
# ->   170.9 <-   160.9   DATA 32 message 27 bytes disk_free
# ->   221.1 <-   211.1   DATA 32 message 27 bytes disk_free
# ->   271.4 <-   261.3   DATA 32 message 27 bytes disk_free
# ->   271.7 ->   281.8   DATA 0 END_STREAM
# ->   292.2 <-   282.2   HEADERS 15 END_STREAM grpc-status=0
# ->
# -> latest: request to response HEADERS      20.5  20.4  20.3  20.7  20.4  median 20.4, 20.3 to 20.7
# -> latest: client END_STREAM to trailers    20.5  20.4  20.3  20.7  20.4  median 20.4, 20.3 to 20.7
# -> watch: request to response HEADERS       20.3  20.2  20.4  20.5  20.4  median 20.4, 20.2 to 20.5
# -> watch: client END_STREAM to trailers    220.8 220.7 220.7 221.7 220.8  median 220.8, 220.7 to 221.7
# -> report: request to response HEADERS     171.2 170.9 171.0 171.2 171.0  median 171.0, 170.9 to 171.2
# -> report: client END_STREAM to trailers    20.5  20.2  20.3  20.5  20.3  median 20.3, 20.2 to 20.5
# -> tail: request to response HEADERS        20.5  20.4  20.5  20.3  20.5  median 20.5, 20.3 to 20.5
# -> tail: client END_STREAM to trailers      20.5  20.4  20.6  20.7  20.7  median 20.6, 20.4 to 20.7
# -> one way, 165 frames: median 10.0, 10.0 to 10.1
```

</details>

Mũi tên `->` là frame do client gửi. Mốc 0 là lúc HEADERS của request rời `laptop`, và số đứng sau tên frame là độ dài payload. Chương trình bỏ qua SETTINGS, PING và WINDOW_UPDATE, đã giải thích ở mục 3.1. Hình dưới đây vẽ bốn lời gọi của lần chạy đầu, và cũng bỏ các segment chỉ có ACK của TCP:

<p align="center">
  <img src="images/four_kinds.svg" alt="Bốn kiểu lời gọi theo thời gian: unary có một request và một response, server streaming có ba DATA cách nhau 100 ms từ server, client streaming có bốn DATA cách nhau 50 ms từ client, bidirectional streaming có DATA ở cả hai chiều">
</p>

Mỗi chiều của lời gọi có điểm bắt đầu và điểm kết thúc riêng:

<div align="center">

| Kiểu lời gọi | Client gửi END_STREAM | Server gửi HEADERS đầu |
|:---|:---|:---|
| Unary | Cùng request | Khi handler trả về |
| Server streaming | Cùng request | Cùng message đầu tiên |
| Client streaming | Khi gọi `WritesDone()` | Khi handler trả về |
| Bidirectional streaming | Khi gọi `WritesDone()` | Cùng message đầu tiên |

</div>

Ba quy tắc giải thích bảng này và phần cuối của mỗi lời gọi:

- **`WritesDone()` gửi một DATA frame rỗng.** `Write` gửi message ngay, vì thư viện không biết đó có phải message cuối không. Sau đó `WritesDone()` chỉ còn cách đặt END_STREAM lên một DATA frame dài 0 byte ([writing.cc dòng 584-588](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/writing.cc#L584-L588)). Với `Latest` và `Watch`, stub biết trước chỉ có một message, nên END_STREAM nằm ngay trên frame chở message đó.
- **Header của response đi cùng message đầu tiên.** `Write` ở server tự thêm header nếu chúng chưa được gửi ([sync_stream.h dòng 677-678](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/support/sync_stream.h#L677-L678)). Handler của `Report` không ghi gì trước khi đọc hết, nên client không thấy gì từ handler trong 171 ms đầu.
- **Server kết thúc bằng trailer**, vì status nằm trong đó. Với `Report` và `Tail`, trailer tới một round trip sau END_STREAM của client. Với `Watch`, chiều của client đã đóng từ đầu, còn server gửi thêm 221 ms nữa. Đây là trạng thái half-closed của stream ([note HTTP/2 mục 6.2](../../http/version/2/2.md#62-trạng-thái-của-stream)), và gRPC dùng nó như một giai đoạn bình thường của lời gọi.

**Thời điểm của header và END_STREAM.** Hai hàm cho ứng dụng đổi các thời điểm trên. Lab dưới đây gọi `Watch` hai lần, có và không có `SendInitialMetadata()` ở server. Sau đó nó gọi `Report` hai lần, message cuối gửi bằng `Write` rồi `WritesDone()`, hay bằng `WriteLast()`. Mỗi số đo mang theo thời điểm nó được ghi, để đo thời gian đi đường. File header đầu tiên dùng chung cho các client còn lại của mục này:

<details>
<summary>Code (stream_log.h)</summary>

```cpp
// What the clients of the streaming labs share: a clock that starts at the call,
// one printed line per event, and the text of a status.
#include <absl/status/status.h>
#include <grpcpp/grpcpp.h>

#include <chrono>
#include <cstdio>
#include <string>

inline std::chrono::steady_clock::time_point call_start;

inline void begin_call(grpc::ClientContext* context, int deadline_ms) {
    call_start = std::chrono::steady_clock::now();
    context->set_deadline(std::chrono::system_clock::now() +
                          std::chrono::milliseconds(deadline_ms));
}

inline void print_line(const std::string& text) {
    std::chrono::duration<double, std::milli> ms = std::chrono::steady_clock::now() - call_start;
    printf("%7.1f ms  %s\n", ms.count(), text.c_str());
}

inline std::string status_text(const grpc::Status& status) {
    // The codes of gRPC and of absl::Status have the same numbers and names.
    auto code = static_cast<absl::StatusCode>(status.error_code());
    std::string text = absl::StatusCodeToString(code);
    if (!status.ok()) text += ": " + status.error_message();
    return text;
}
```

</details>

<details>
<summary>Code (stream_server.cpp)</summary>

```cpp
// Watch and Report for stream_client.cpp. The gauge of every sample is the time of its
// Write, in ms of the monotonic clock, which client and server share on one machine.
//   bash mkgrpc.sh stream_server.cpp && ./stream_server 0.0.0.0:50051
#include <grpcpp/grpcpp.h>

#include <chrono>
#include <cstdio>
#include <thread>

#include "metric_service.grpc.pb.h"

using metrics::Sample;

double now_ms() {
    std::chrono::duration<double, std::milli> ms =
        std::chrono::steady_clock::now().time_since_epoch();
    return ms.count();
}

class stream_service final : public metrics::MetricService::Service {
    // Pauses before every sample, also before the first one.
    grpc::Status Watch(grpc::ServerContext*, const metrics::WatchRequest* request,
                       grpc::ServerWriter<Sample>* writer) override {
        if (request->name() == "early") writer->SendInitialMetadata();
        for (int i = 0; i < request->count(); i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(request->interval_ms()));
            Sample sample;
            sample.set_name("clock");
            sample.set_gauge(now_ms());
            if (!writer->Write(sample)) {
                printf("server: Write %d returned false\n", i + 1);
                fflush(stdout);
                break;
            }
        }
        return grpc::Status::OK;
    }

    grpc::Status Report(grpc::ServerContext*, grpc::ServerReader<Sample>* reader,
                        metrics::ReportSummary* response) override {
        Sample sample;
        int accepted = 0;
        while (reader->Read(&sample)) {
            accepted++;
            printf("server read sample %d, %.1f ms after its Write\n", accepted,
                   now_ms() - sample.gauge());
        }
        fflush(stdout);
        response->set_accepted(accepted);
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    stream_service service;
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (stream_client.cpp)</summary>

```cpp
// When do the first and the last frame of a direction leave? Calls stream_server.cpp.
//   bash mkgrpc.sh stream_client.cpp
//   ./stream_client ADDRESS late     Watch, the headers go with the first message
//   ./stream_client ADDRESS early    Watch, the server calls SendInitialMetadata() first
//   ./stream_client ADDRESS done     Report, the last message by Write, then WritesDone
//   ./stream_client ADDRESS last     Report, the last message by WriteLast
#include <absl/strings/str_format.h>

#include <thread>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

using metrics::MetricService;
using metrics::Sample;

double now_ms() {
    std::chrono::duration<double, std::milli> ms =
        std::chrono::steady_clock::now().time_since_epoch();
    return ms.count();
}

void watch(MetricService::Stub* stub, const std::string& name) {
    grpc::ClientContext context;
    begin_call(&context, 5000);
    metrics::WatchRequest request;
    request.set_name(name);
    request.set_count(5);
    request.set_interval_ms(50);
    auto reader = stub->Watch(&context, request);
    reader->WaitForInitialMetadata();
    print_line("response headers");
    Sample sample;
    while (reader->Read(&sample)) {
        print_line(absl::StrFormat("read a sample, %.1f ms after its Write",
                                   now_ms() - sample.gauge()));
    }
    print_line(status_text(reader->Finish()));
}

void report(MetricService::Stub* stub, bool write_last) {
    grpc::ClientContext context;
    begin_call(&context, 5000);
    metrics::ReportSummary summary;
    auto writer = stub->Report(&context, &summary);
    for (int i = 1; i <= 5; i++) {
        if (i > 1) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        Sample sample;
        sample.set_name("clock");
        sample.set_gauge(now_ms());
        if (write_last && i == 5) writer->WriteLast(sample, grpc::WriteOptions());
        else writer->Write(sample);
    }
    if (!write_last) writer->WritesDone();
    print_line(status_text(writer->Finish()));
}

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    std::string mode = argv[2];
    auto stub = MetricService::NewStub(
        grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials()));
    if (mode == "late" || mode == "early") watch(stub.get(), mode);
    else report(stub.get(), mode == "last");
}
```

</details>

<details>
<summary>Code (stream_edges.sh)</summary>

```bash
#!/bin/bash
# When the response headers leave, and which frame ends the client's direction. Five runs;
# the client's output and the frames are those of the first one.
#   unshare --user --map-root-user --net --mount bash stream_edges.sh
. ./office.sh
. ./grpclab.sh
serve stream_server.log 50051 ./stream_server 0.0.0.0:50051
./capture web:eth0 3000 edges_web.pcap &
web_capture=$!
record 3000 edges_laptop.pcap
for run in 1 2 3 4 5; do
    for mode in late early done last; do
        on_laptop ./stream_client 198.51.100.10:50051 $mode > edges_${mode}_$run.log
    done
    if [ $run = 1 ]; then wait $capture $web_capture; fi
done
stop_server
for mode in late early; do
    echo "\$ ./stream_client 198.51.100.10:50051 $mode"
    cat edges_${mode}_1.log
done
echo
for mode in late early; do
    awk -v mode=$mode '/headers/ {all = all " " $1} END {print mode ": headers after" all " ms"}' \
        edges_${mode}_?.log
done
write_to_read() {                             # 5 runs, 2 calls each, 5 samples per call
    sed -nE 's/.*, (.*) ms after its Write/\1/p' "$@" | sort -n | awk '
        {t[NR] = $1}
        END {print NR " samples, median " (t[NR / 2] + t[NR / 2 + 1]) / 2 ", " \
                   t[1] " to " t[NR] " ms"}'
}
echo "Write to Read, server to client: $(write_to_read edges_*.log)"
echo "Write to Read, client to server: $(write_to_read stream_server.log)"
echo
python3 call_frames.py edges_laptop.pcap edges_web.pcap
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh stream_server.cpp stream_client.cpp
unshare --user --map-root-user --net --mount bash stream_edges.sh
# -> $ ./stream_client 198.51.100.10:50051 late
# ->   115.6 ms  response headers
# ->   115.8 ms  read a sample, 10.8 ms after its Write
# ->   165.9 ms  read a sample, 10.5 ms after its Write
# ->   215.9 ms  read a sample, 10.3 ms after its Write
# ->   266.1 ms  read a sample, 10.4 ms after its Write
# ->   316.2 ms  read a sample, 10.4 ms after its Write
# ->   316.3 ms  OK
# -> $ ./stream_client 198.51.100.10:50051 early
# ->    61.7 ms  response headers
# ->   112.1 ms  read a sample, 10.4 ms after its Write
# ->   162.3 ms  read a sample, 10.5 ms after its Write
# ->   212.3 ms  read a sample, 10.3 ms after its Write
# ->   262.7 ms  read a sample, 10.5 ms after its Write
# ->   312.8 ms  read a sample, 10.4 ms after its Write
# ->   312.8 ms  OK
# ->
# -> late: headers after 115.6 115.7 112.1 112.2 112.0 ms
# -> early: headers after 61.7 61.8 61.6 62.0 61.9 ms
# -> Write to Read, server to client: 50 samples, median 10.4, 10.2 to 10.8 ms
# -> Write to Read, client to server: 50 samples, median 10.3, 10.2 to 10.5 ms
# ->
# ->  laptop        web
# -> call 1
# ->     0.0 ->    10.0   HEADERS 238 :path=/metrics.MetricService/Watch
# ->     0.0 ->    10.0   DATA 15 END_STREAM message 10 bytes late
# ->    71.6 <-    61.5   HEADERS 78 :status=200
# ->    71.6 <-    61.5   DATA 21 message 16 bytes clock
# ->   121.8 <-   111.8   DATA 21 message 16 bytes clock
# ->   171.9 <-   161.9   DATA 21 message 16 bytes clock
# ->   222.1 <-   212.0   DATA 21 message 16 bytes clock
# ->   272.2 <-   262.2   DATA 21 message 16 bytes clock
# ->   272.3 <-   262.3   HEADERS 15 END_STREAM grpc-status=0
# -> call 2
# ->     0.0 ->    10.0   HEADERS 238 :path=/metrics.MetricService/Watch
# ->     0.0 ->    10.0   DATA 16 END_STREAM message 11 bytes early
# ->    20.3 <-    10.3   HEADERS 78 :status=200
# ->    70.4 <-    60.4   DATA 21 message 16 bytes clock
# ->   120.6 <-   110.6   DATA 21 message 16 bytes clock
# ->   170.8 <-   160.7   DATA 21 message 16 bytes clock
# ->   220.9 <-   210.9   DATA 21 message 16 bytes clock
# ->   271.1 <-   261.0   DATA 21 message 16 bytes clock
# ->   271.1 <-   261.1   HEADERS 15 END_STREAM grpc-status=0
# -> call 3
# ->     0.0 ->    10.0   HEADERS 239 :path=/metrics.MetricService/Report
# ->     0.1 ->    10.2   DATA 21 message 16 bytes clock
# ->    50.3 ->    60.3   DATA 21 message 16 bytes clock
# ->   100.4 ->   110.4   DATA 21 message 16 bytes clock
# ->   150.5 ->   160.5   DATA 21 message 16 bytes clock
# ->   200.6 ->   210.7   DATA 21 message 16 bytes clock
# ->   200.7 ->   210.7   DATA 0 END_STREAM
# ->   221.0 <-   211.0   HEADERS 78 :status=200
# ->   221.0 <-   211.0   DATA 7 message 2 bytes
# ->   221.0 <-   211.0   HEADERS 15 END_STREAM grpc-status=0
# -> call 4
# ->     0.0 ->    10.0   HEADERS 239 :path=/metrics.MetricService/Report
# ->     0.1 ->    10.1   DATA 21 message 16 bytes clock
# ->    50.3 ->    60.3   DATA 21 message 16 bytes clock
# ->   100.5 ->   110.5   DATA 21 message 16 bytes clock
# ->   150.7 ->   160.7   DATA 21 message 16 bytes clock
# ->   200.9 ->   210.9   DATA 21 END_STREAM message 16 bytes clock
# ->   221.3 <-   211.2   HEADERS 78 :status=200
# ->   221.3 <-   211.2   DATA 7 message 2 bytes
# ->   221.3 <-   211.2   HEADERS 15 END_STREAM grpc-status=0
```

</details>

- `SendInitialMetadata()` gửi header ngay, không chờ message đầu. Client biết handler đã chạy sau 62 ms, thay vì 112 tới 116 ms. Khoảng chênh là 50 ms mà server nghỉ trước số đo đầu. Các số đo vẫn tới vào lúc cũ.
- `WriteLast()` đặt END_STREAM lên chính message cuối (lời gọi 4), nên không còn DATA frame rỗng của lời gọi 3.
- Từ lúc gọi `Write` tới lúc `Read` ở phía kia trả về mất 10.4 ms theo chiều từ server, và 10.3 ms theo chiều từ client. Đó gần bằng độ trễ 10 ms của đường truyền. Message sau không chờ trả lời cho message trước.

**Server kết thúc trước.** Server có thể trả status khi client chưa gửi hết ([core-concepts.md dòng 185-186](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/what-is-grpc/core-concepts.md?plain=1#L185-L186)). Trong lab dưới đây, handler của `Report` trả `INVALID_ARGUMENT` khi gặp một số đo không có tên. Client gửi tám số đo cách nhau 20 ms, và số đo thứ ba không có tên. Client cố ý gửi tiếp sau khi `Write` thất bại, để thấy mỗi hàm trả về gì. Lời gọi thứ sáu làm handler ném exception, lời gọi thứ bảy gửi tám số đo đúng:

<details>
<summary>Code (early_server.cpp)</summary>

```cpp
// Report that checks every sample: a sample without a name ends the call at once, and a
// sample named "boom" makes the handler throw.
//   bash mkgrpc.sh early_server.cpp && ./early_server 0.0.0.0:50051
#include <grpcpp/grpcpp.h>

#include <cstdio>
#include <stdexcept>
#include <string>

#include "metric_service.grpc.pb.h"

class early_service final : public metrics::MetricService::Service {
    grpc::Status Report(grpc::ServerContext*, grpc::ServerReader<metrics::Sample>* reader,
                        metrics::ReportSummary* response) override {
        metrics::Sample sample;
        int number = 0;
        while (reader->Read(&sample)) {
            number++;
            if (!sample.name().empty() && sample.name() != "boom") continue;
            printf("handler stops at sample %d\n", number);
            fflush(stdout);
            if (sample.name() == "boom") throw std::runtime_error("cannot store boom");
            return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                                "sample " + std::to_string(number) + " has no name");
        }
        printf("handler has read all %d samples\n", number);
        fflush(stdout);
        response->set_accepted(number);
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    early_service service;
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (early_client.cpp)</summary>

```cpp
// Sends 8 samples, 20 ms apart. The third one gets the name from the command line. Goes on
// after a failed Write, to show what each later call returns.
//   bash mkgrpc.sh early_client.cpp && ./early_client ADDRESS NAME
#include <absl/strings/str_format.h>

#include <thread>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    auto stub = metrics::MetricService::NewStub(
        grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials()));
    grpc::ClientContext context;
    begin_call(&context, 5000);
    metrics::ReportSummary summary;
    auto writer = stub->Report(&context, &summary);
    for (int i = 1; i <= 8; i++) {
        if (i > 1) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        metrics::Sample sample;
        sample.set_name(i == 3 ? argv[2] : "cpu_temp");
        sample.set_gauge(40 + i);
        bool written = writer->Write(sample);
        print_line(absl::StrFormat("Write %d: %v", i, written));
    }
    bool done = writer->WritesDone();
    print_line(absl::StrFormat("WritesDone: %v", done));
    grpc::Status status = writer->Finish();
    print_line("Finish: " + status_text(status));
    if (status.ok()) printf("accepted %d\n", summary.accepted());
}
```

</details>

<details>
<summary>Code (early.sh)</summary>

```bash
#!/bin/bash
# The server ends a Report call before the client has sent everything: five runs with a
# third sample without a name, then one that makes the handler throw, then a correct one.
#   unshare --user --map-root-user --net --mount bash early.sh
. ./office.sh
. ./grpclab.sh
serve early_server.log 50051 ./early_server 0.0.0.0:50051
./capture web:eth0 4500 early_web.pcap &
web_capture=$!
record 4500 early_laptop.pcap
for run in 1 2 3 4 5; do
    on_laptop ./early_client 198.51.100.10:50051 "" > early_client_$run.log
done
on_laptop ./early_client 198.51.100.10:50051 boom > early_boom.log
on_laptop ./early_client 198.51.100.10:50051 cpu_temp > early_good.log
wait $capture $web_capture
stop_server
echo '$ ./early_client 198.51.100.10:50051 ""'
cat early_client_1.log
echo
python3 call_frames.py early_laptop.pcap early_web.pcap 1 6
echo
grep -m1 -H false early_client_?.log
echo '$ ./early_client 198.51.100.10:50051 boom'
cat early_boom.log
echo '$ ./early_client 198.51.100.10:50051 cpu_temp'
cat early_good.log
cat early_server.log
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh early_server.cpp early_client.cpp
unshare --user --map-root-user --net --mount bash early.sh
# -> $ ./early_client 198.51.100.10:50051 ""
# ->    44.1 ms  Write 1: true
# ->    64.2 ms  Write 2: true
# ->    84.4 ms  Write 3: true
# ->   104.6 ms  Write 4: true
# ->   124.7 ms  Write 5: false
# ->   144.8 ms  Write 6: false
# ->   164.9 ms  Write 7: false
# ->   185.0 ms  Write 8: false
# ->   185.0 ms  WritesDone: true
# ->   185.1 ms  Finish: INVALID_ARGUMENT: sample 3 has no name
# ->
# ->  laptop        web
# -> call 1
# ->     0.0 ->    10.0   HEADERS 239 :path=/metrics.MetricService/Report
# ->     0.2 ->    10.3   DATA 24 message 19 bytes cpu_temp
# ->    20.4 ->    30.4   DATA 24 message 19 bytes cpu_temp
# ->    40.5 ->    50.5   DATA 16 message 11 bytes ""
# ->    60.7 ->    70.8   DATA 24 message 19 bytes cpu_temp
# ->    61.1 <-    51.0   HEADERS 82 END_STREAM :status=200 grpc-status=3 grpc-message="sample 3 has no name"
# ->    61.1 <-    51.0   RST_STREAM 4 NO_ERROR
# -> call 6
# ->     0.0 ->    10.0   HEADERS 239 :path=/metrics.MetricService/Report
# ->     0.2 ->    10.2   DATA 24 message 19 bytes cpu_temp
# ->    20.4 ->    30.5   DATA 24 message 19 bytes cpu_temp
# ->    40.6 ->    50.6   DATA 20 message 15 bytes boom
# ->    60.8 ->    70.8   DATA 24 message 19 bytes cpu_temp
# ->    61.3 <-    51.3   HEADERS 94 END_STREAM :status=200 grpc-status=2 grpc-message="Unexpected error in RPC handling"
# ->    61.3 <-    51.3   RST_STREAM 4 NO_ERROR
# ->
# -> early_client_1.log:  124.7 ms  Write 5: false
# -> early_client_2.log:  122.1 ms  Write 5: false
# -> early_client_3.log:  122.1 ms  Write 5: false
# -> early_client_4.log:  122.7 ms  Write 5: false
# -> early_client_5.log:  122.2 ms  Write 5: false
# -> $ ./early_client 198.51.100.10:50051 boom
# ->    41.4 ms  Write 1: true
# ->    61.7 ms  Write 2: true
# ->    81.8 ms  Write 3: true
# ->   102.0 ms  Write 4: true
# ->   122.1 ms  Write 5: false
# ->   142.3 ms  Write 6: false
# ->   162.4 ms  Write 7: false
# ->   182.6 ms  Write 8: false
# ->   182.6 ms  WritesDone: true
# ->   182.7 ms  Finish: UNKNOWN: Unexpected error in RPC handling
# -> $ ./early_client 198.51.100.10:50051 cpu_temp
# ->    41.5 ms  Write 1: true
# ->    61.6 ms  Write 2: true
# ->    81.8 ms  Write 3: true
# ->   102.0 ms  Write 4: true
# ->   122.1 ms  Write 5: true
# ->   142.3 ms  Write 6: true
# ->   162.4 ms  Write 7: true
# ->   182.6 ms  Write 8: true
# ->   182.6 ms  WritesDone: true
# ->   203.5 ms  Finish: OK
# -> accepted 8
# -> handler stops at sample 3
# -> handler stops at sample 3
# -> handler stops at sample 3
# -> handler stops at sample 3
# -> handler stops at sample 3
# -> handler stops at sample 3
# -> handler has read all 8 samples
```

</details>

Handler dừng ở số đo thứ ba. Server gửi ngay một HEADERS chứa cả status, kèm RST_STREAM với mã NO_ERROR. RST_STREAM này bảo client đừng gửi nữa vì kết quả đã đủ ([RFC 9113 mục 8.1](https://www.rfc-editor.org/rfc/rfc9113#section-8.1)). Bốn điều cần nhớ khi viết chương trình:

- **`Write` trả `true` không có nghĩa là handler đã đọc.** Số đo thứ tư rời `laptop` 0.4 ms trước khi status tới, nên `Write` trả `true`. Tới `web`, nó bị bỏ mà client không được báo. `true` chỉ nghĩa là thư viện đã nhận message để gửi ([flow-control.md dòng 20-24](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/guides/flow-control.md?plain=1#L20-L24)).
- **`Write` trả `false` nghĩa là lời gọi đã kết thúc** ([sync_stream.h dòng 116-117](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/support/sync_stream.h#L116-L117)). Client nên ngừng gửi và gọi `Finish()` để lấy lý do. Lần `Write` nào thất bại đầu tiên thì tùy RTT và nhịp gửi, ở đây là lần thứ năm.
- **`WritesDone()` không dùng để kiểm tra được.** Ở đây nó trả `true` sau bốn lần `Write` thất bại, vì chttp2 báo thành công cho một END_STREAM rỗng trên stream đã đóng ([chttp2_transport.cc dòng 1779-1788](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L1779-L1788)).
- **Exception trong handler thành mã `UNKNOWN`** với câu cố định `Unexpected error in RPC handling` ([method_handler.h dòng 42-53](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/support/method_handler.h#L42-L53)). Nội dung của exception không tới client, và cũng không vào log của server. Server vẫn chạy tiếp, nên lời gọi thứ bảy thành công.

**Client không đọc hết.** `Finish()` chờ status của lời gọi. Nó được viết cho lúc không còn message nào để nhận ([sync_stream.h dòng 49-51](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/support/sync_stream.h#L49-L51)). Lab dưới đây làm sai điều đó: server gửi 20 số đo liền nhau, client đọc một số đo rồi gọi `Finish()`. Script thứ hai in trace của chttp2 trong lúc `Finish()` chờ:

<details>
<summary>Code (unread_client.cpp)</summary>

```cpp
// Reads READ samples of a Watch call and then ends it, although more may be on the way.
//   bash mkgrpc.sh unread_client.cpp
//   ./unread_client ADDRESS COUNT INTERVAL_MS READ finish|cancel DEADLINE_MS
// COUNT and INTERVAL_MS go to the server. cancel: TryCancel() before Finish().
#include <cstdlib>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

int main(int argc, char** argv) {
    if (argc != 7) return 1;
    auto stub = metrics::MetricService::NewStub(
        grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials()));
    metrics::WatchRequest request;
    request.set_name("cpu_temp");
    request.set_count(atoi(argv[2]));
    request.set_interval_ms(atoi(argv[3]));
    grpc::ClientContext context;
    begin_call(&context, atoi(argv[6]));
    auto reader = stub->Watch(&context, request);
    metrics::Sample sample;
    for (int i = 0; i < atoi(argv[4]); i++) reader->Read(&sample);
    print_line("has read " + std::string(argv[4]) + " of " + argv[2]);
    if (std::string(argv[5]) == "cancel") context.TryCancel();
    grpc::Status status = reader->Finish();
    print_line("Finish: " + status_text(status));
}
```

</details>

<details>
<summary>Code (unread.sh)</summary>

```bash
#!/bin/bash
# Finish() while samples are unread, with other deadlines and counts, and after TryCancel().
# Every line of arguments five times; the frames are those of three first runs.
#   unshare --user --map-root-user --net --mount bash unread.sh
. ./office.sh
. ./grpclab.sh

five_runs() {
    echo "\$ ./unread_client 198.51.100.10:50051 $*"
    for run in 1 2 3 4 5; do
        on_laptop ./unread_client 198.51.100.10:50051 "$@" > unread_$run.log
    done
    cat unread_1.log
    echo "   Finish in 5 runs:" $(awk '/Finish/ {print $1}' unread_?.log | sort -n) "ms," \
        $(sed -nE 's/.*Finish: ([A-Z_]+).*/\1/p' unread_?.log | sort | uniq -c)
}

serve server.log 50051 ./server 0.0.0.0:50051
./capture web:eth0 16000 unread_web.pcap &
web_capture=$!
record 16000 unread_laptop.pcap
five_runs 20 0 1 finish 500                   # calls 1 to 5
five_runs 20 0 1 finish 1000                  # 6 to 10
five_runs 2 0 1 finish 500                    # 11 to 15
five_runs 1 0 1 finish 500                    # 16 to 20
five_runs 20 0 20 finish 500                  # 21 to 25
five_runs 20 0 1 cancel 500                   # 26 to 30
echo "web starts TCP connections with a congestion window of 40 segments instead of 10:"
ip -n web route change default via 198.51.100.1 initcwnd 40
five_runs 20 0 20 finish 500                  # 31 to 35
stop_server
serve stream_server.log 50051 ./stream_server 0.0.0.0:50051
echo "stream_server, which pauses before every sample:"
five_runs 20 50 1 cancel 500                  # 36 to 40
wait $capture $web_capture
stop_server
cat stream_server.log
echo
python3 call_frames.py unread_laptop.pcap unread_web.pcap 1 26 36
```

</details>

<details>
<summary>Code (unread_trace.sh)</summary>

```bash
#!/bin/bash
# What the client's transport waits for while Finish() hangs: its own trace, from the moment
# the server's trailers are read. The last number is the count of unread bytes.
#   unshare --user --map-root-user --net --mount bash unread_trace.sh
. ./office.sh
. ./grpclab.sh
serve server.log 50051 ./server 0.0.0.0:50051
on_laptop env GRPC_TRACE=http GRPC_VERBOSITY=debug \
    ./unread_client 198.51.100.10:50051 20 0 1 finish 500 2> unread_trace.log
stop_server
grep -E 'perform_stream_op_locked.*CANCEL|recv_trailing_metadata cli=true.*read_closed=true' \
    unread_trace.log | sed -E 's/^.*\] //; s/\[s=.*\]//; s/; on_complete.*//; s/ s=0x[0-9a-f]+//
                               s/closure=0x[0-9a-f]+/closure=set/'
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh unread_client.cpp
unshare --user --map-root-user --net --mount bash unread.sh
# -> $ ./unread_client 198.51.100.10:50051 20 0 1 finish 500
# ->    64.0 ms  has read 1 of 20
# ->   502.5 ms  Finish: DEADLINE_EXCEEDED: Stream removed (Deadline Exceeded)
# ->    Finish in 5 runs: 501.6 502.0 502.5 502.6 502.9 ms, 5 DEADLINE_EXCEEDED
# -> $ ./unread_client 198.51.100.10:50051 20 0 1 finish 1000
# ->    62.2 ms  has read 1 of 20
# ->  1002.3 ms  Finish: DEADLINE_EXCEEDED: Stream removed (Deadline Exceeded)
# ->    Finish in 5 runs: 1002.1 1002.3 1002.6 1002.8 1003.0 ms, 5 DEADLINE_EXCEEDED
# -> $ ./unread_client 198.51.100.10:50051 2 0 1 finish 500
# ->    61.9 ms  has read 1 of 2
# ->   502.1 ms  Finish: DEADLINE_EXCEEDED: Stream removed (Deadline Exceeded)
# ->    Finish in 5 runs: 502.1 502.3 502.3 502.3 503.5 ms, 5 DEADLINE_EXCEEDED
# -> $ ./unread_client 198.51.100.10:50051 1 0 1 finish 500
# ->    61.8 ms  has read 1 of 1
# ->    61.9 ms  Finish: OK
# ->    Finish in 5 runs: 61.5 61.9 62.0 62.1 64.9 ms, 5 OK
# -> $ ./unread_client 198.51.100.10:50051 20 0 20 finish 500
# ->    81.6 ms  has read 20 of 20
# ->    81.6 ms  Finish: OK
# ->    Finish in 5 runs: 81.6 81.7 81.8 81.8 81.9 ms, 5 OK
# -> $ ./unread_client 198.51.100.10:50051 20 0 1 cancel 500
# ->    61.7 ms  has read 1 of 20
# ->    61.9 ms  Finish: CANCELLED: Stream removed (CANCELLED)
# ->    Finish in 5 runs: 61.8 61.9 61.9 62.1 62.2 ms, 5 CANCELLED
# -> web starts TCP connections with a congestion window of 40 segments instead of 10:
# -> $ ./unread_client 198.51.100.10:50051 20 0 20 finish 500
# ->    62.0 ms  has read 20 of 20
# ->    62.1 ms  Finish: OK
# ->    Finish in 5 runs: 61.8 61.8 62.1 62.1 65.1 ms, 5 OK
# -> stream_server, which pauses before every sample:
# -> $ ./unread_client 198.51.100.10:50051 20 50 1 cancel 500
# ->   112.3 ms  has read 1 of 20
# ->   112.4 ms  Finish: CANCELLED: Stream removed (CANCELLED)
# ->    Finish in 5 runs: 111.7 111.9 112.0 112.0 112.4 ms, 5 CANCELLED
# -> server: Write 2 returned false
# -> server: Write 2 returned false
# -> server: Write 2 returned false
# -> server: Write 2 returned false
# -> server: Write 2 returned false
# ->
# ->  laptop        web
# -> call 1
# ->     0.0 ->    10.0   HEADERS 237 :path=/metrics.MetricService/Watch
# ->     0.0 ->    10.0   DATA 19 END_STREAM message 14 bytes cpu_temp
# ->    20.7 <-    10.7   HEADERS 78 :status=200
# ->    20.7 <-    10.7   8 x DATA 46 message 41 bytes cpu_temp
# ->    40.7 <-    30.7   12 x DATA 46 message 41 bytes cpu_temp
# ->    40.7 <-    30.7   HEADERS 15 END_STREAM grpc-status=0
# -> call 26
# ->     0.0 ->    10.0   HEADERS 237 :path=/metrics.MetricService/Watch
# ->     0.0 ->    10.0   DATA 19 END_STREAM message 14 bytes cpu_temp
# ->    20.2 <-    10.2   HEADERS 78 :status=200
# ->    20.2 <-    10.2   9 x DATA 46 message 41 bytes cpu_temp
# ->    20.6 ->    30.6   RST_STREAM 4 CANCEL
# ->    40.4 <-    30.3   11 x DATA 46 message 41 bytes cpu_temp
# ->    40.4 <-    30.3   HEADERS 15 END_STREAM grpc-status=0
# -> call 36
# ->     0.0 ->    10.0   HEADERS 237 :path=/metrics.MetricService/Watch
# ->     0.0 ->    10.0   DATA 19 END_STREAM message 14 bytes cpu_temp
# ->    70.5 <-    60.5   HEADERS 78 :status=200
# ->    70.5 <-    60.5   DATA 21 message 16 bytes clock
# ->    70.9 ->    80.9   RST_STREAM 4 CANCEL
unshare --user --map-root-user --net --mount bash unread_trace.sh
# ->    63.0 ms  has read 1 of 20
# ->   502.1 ms  Finish: DEADLINE_EXCEEDED: Stream removed (Deadline Exceeded)
# -> maybe_complete_recv_trailing_metadata cli=true closure=set read_closed=true write_closed=true 874
# -> perform_stream_op_locked:  CANCEL:DEADLINE_EXCEEDED:Deadline Exceeded
# -> maybe_complete_recv_trailing_metadata cli=true closure=set read_closed=true write_closed=true 874
# -> maybe_complete_recv_trailing_metadata cli=true closure=0 read_closed=true write_closed=true 0
```

</details>

Ở lời gọi 1, server đã gửi đủ 20 số đo và `grpc-status=0`, và tất cả tới `laptop` sau 41 ms. `Finish()` vẫn chờ tới hết deadline rồi trả `DEADLINE_EXCEEDED`. Đổi deadline từ 500 thành 1000 ms thì thời gian chờ đổi theo. Một số đo chưa đọc là đủ để treo. Server gửi hai số đo mà client đọc một thì lời gọi hết deadline. Server gửi một và client đọc một thì lời gọi trả `OK` ngay.

Nguyên nhân là chttp2 chỉ giao trailer cho ứng dụng khi bộ đệm message của lời gọi đã rỗng ([chttp2_transport.cc dòng 2474](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L2474)). Trong trace, `closure=set` là `Finish()` đang chờ, và số cuối dòng là số byte chưa đọc. 874 byte là 19 message, mỗi message 46 byte tính cả tiền tố. Có hai cách kết thúc đúng:

- Đọc tới khi `Read` trả `false`, rồi mới gọi `Finish()`.
- Khi không cần phần còn lại, gọi `TryCancel()` trước `Finish()`. Client nhận `CANCELLED` ngay và gửi `RST_STREAM CANCEL`. Ở server, lần `Write` tiếp theo của handler trả `false`. Vì vậy vòng lặp gửi trong handler phải kiểm tra kết quả của `Write`, nếu không nó gửi tiếp vào một lời gọi đã hủy.

Đọc đủ 20 số đo mất 82 ms. Lời gọi chỉ có một số đo mất 62 ms, ít hơn một round trip. Nguyên nhân là TCP: cửa sổ tắc nghẽn ban đầu là 10 segment ([note điều khiển tắc nghẽn mục 2.1](../../../transport/tcp/congestion/congestion.md#21-cwnd-ssthresh-và-bdp)), và mỗi message ở đây nằm trong một segment riêng. Nhóm đầu có 8 hay 9 message, nhóm sau phải chờ ACK. Khi cửa sổ ban đầu là 40 segment, cả 20 số đo tới trong một round trip, và lời gọi còn 62 ms.

**Hai chiều độc lập.** Thứ tự message được giữ trong từng chiều ([core-concepts.md dòng 74-75](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/what-is-grpc/core-concepts.md?plain=1#L74-L75)), nhưng giữa hai chiều thì không có thứ tự nào. Trong lab dưới đây, client của `Tail` đọc mười số đo `cpu_temp` rồi xin `disk_free`. Nó đếm số `cpu_temp` còn tới sau đó:

<details>
<summary>Code (switch_client.cpp)</summary>

```cpp
// Tail: after 10 samples of cpu_temp it asks for disk_free, and counts the samples of
// cpu_temp that still arrive before the first disk_free.
//   bash mkgrpc.sh switch_client.cpp && ./switch_client ADDRESS INTERVAL_MS
#include <absl/strings/str_format.h>

#include <cstdlib>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    auto stub = metrics::MetricService::NewStub(
        grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials()));
    grpc::ClientContext context;
    begin_call(&context, 5000);
    auto stream = stub->Tail(&context);
    metrics::WatchRequest request;
    request.set_name("cpu_temp");
    request.set_interval_ms(atoi(argv[2]));
    stream->Write(request);
    metrics::Sample sample;
    for (int i = 0; i < 10; i++) stream->Read(&sample);
    request.set_name("disk_free");
    stream->Write(request);
    auto asked = std::chrono::steady_clock::now();
    int more = 0;
    while (stream->Read(&sample) && sample.name() == "cpu_temp") more++;
    std::chrono::duration<double, std::milli> wait = std::chrono::steady_clock::now() - asked;
    printf("%d more cpu_temp, first disk_free after %.1f ms\n", more, wait.count());
    stream->WritesDone();
    while (stream->Read(&sample)) {}          // what is still on the way, up to the status
    grpc::Status status = stream->Finish();
    if (!status.ok()) printf("%s\n", status_text(status).c_str());
}
```

</details>

<details>
<summary>Code (switch_times.py)</summary>

```python
# For every call of switch_client: when the second request reached the web server, and when
# the samples of cpu_temp after the tenth left it. Times in ms since the tenth one left.
#   python3 switch_times.py LAPTOP.pcap WEB.pcap
# Needs call_frames.py and h2grpc.py.
import statistics
import sys
import call_frames

print('%-4s  %-15s  %s' % ('call', 'request arrives', 'cpu_temp leaves'))
counts = []
for number, call in enumerate(call_frames.read_calls(sys.argv[1], sys.argv[2]), 1):
    requests = [p for p in call if p.up and p.frame.type == 0]
    samples = [p for p in call if not p.up and call_frames.text(p.frame).endswith('cpu_temp')]
    start = samples[9].web_ns
    times = ['%5.1f' % ((p.web_ns - start) / 1e6) for p in samples[10:]]
    counts.append(len(times))
    print('%4d  %15.1f  %s' % (number, (requests[1].web_ns - start) / 1e6, ' '.join(times)))
for first in range(0, len(counts), 5):
    five = counts[first:first + 5]
    print('calls %d to %d: median %d more samples, %d to %d' % (
        first + 1, first + 5, statistics.median(five), min(five), max(five)))
```

</details>

<details>
<summary>Code (switch.sh)</summary>

```bash
#!/bin/bash
# How many samples of the old kind arrive after the client has asked for another one: five
# calls with 5 ms between two samples, five with 10 ms.
#   unshare --user --map-root-user --net --mount bash switch.sh
. ./office.sh
. ./grpclab.sh
serve server.log 50051 ./server 0.0.0.0:50051
on_laptop ./client 198.51.100.10:50051 report 4 50 > /dev/null     # stores disk_free
./capture web:eth0 4000 switch_web.pcap &
web_capture=$!
record 4000 switch_laptop.pcap
for interval in 5 10; do
    echo "\$ ./switch_client 198.51.100.10:50051 $interval"
    for run in 1 2 3 4 5; do on_laptop ./switch_client 198.51.100.10:50051 $interval; done
done | tee switch.log
wait $capture $web_capture
stop_server
echo
python3 switch_times.py switch_laptop.pcap switch_web.pcap
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh switch_client.cpp
unshare --user --map-root-user --net --mount bash switch.sh
# -> $ ./switch_client 198.51.100.10:50051 5
# -> 3 more cpu_temp, first disk_free after 20.4 ms
# -> 4 more cpu_temp, first disk_free after 25.3 ms
# -> 4 more cpu_temp, first disk_free after 25.5 ms
# -> 4 more cpu_temp, first disk_free after 25.3 ms
# -> 4 more cpu_temp, first disk_free after 25.2 ms
# -> $ ./switch_client 198.51.100.10:50051 10
# -> 2 more cpu_temp, first disk_free after 29.9 ms
# -> 2 more cpu_temp, first disk_free after 30.1 ms
# -> 2 more cpu_temp, first disk_free after 30.5 ms
# -> 2 more cpu_temp, first disk_free after 30.3 ms
# -> 2 more cpu_temp, first disk_free after 30.3 ms
# ->
# -> call  request arrives  cpu_temp leaves
# ->    1             20.1    5.1  10.2  15.2
# ->    2             20.5    5.2  10.3  15.4  20.5
# ->    3             20.3    5.2  10.3  15.4  20.5
# ->    4             20.3    5.1  10.2  15.3  20.4
# ->    5             20.4    5.1  10.2  15.3  20.3
# ->    6             20.6   10.1  20.2
# ->    7             20.4   10.1  20.2
# ->    8             20.3   10.2  20.3
# ->    9             20.3   10.1  20.2
# ->   10             20.3   10.1  20.2
# -> calls 1 to 5: median 4 more samples, 3 to 4
# -> calls 6 to 10: median 2 more samples, 2 to 2
```

</details>

Khi server gửi mỗi 5 ms, client còn nhận 3 hay 4 số đo cũ. Khi server gửi mỗi 10 ms, client còn nhận 2. Con số này gần bằng RTT chia cho chu kỳ gửi, tức 20 / 5 và 20 / 10. Lúc client đọc số đo thứ mười, các số đo của 10 ms gần nhất đã ở trên đường. Yêu cầu mới lại cần 10 ms để tới server, và trong lúc đó server vẫn gửi theo yêu cầu cũ. Ca 5 ms có lúc 3 lúc 4, vì số đo thứ tư rời server đúng vào lúc yêu cầu tới.

Vì vậy trong một lời gọi hai chiều, mỗi message phải tự cho biết nó trả lời yêu cầu nào. Ở đây client nhìn field `name`.

### 4.2. Điều khiển luồng

Khi bên nhận đọc chậm, `Write` của bên gửi chờ lại. Thứ giữ nó là cửa sổ của stream trong HTTP/2, tức số byte DATA mà bên nhận còn chịu nhận thêm ([note HTTP/2 mục 7.1](../../http/version/2/2.md#71-cửa-sổ-của-stream)). gRPC chỉ mở thêm cửa sổ này khi ứng dụng gọi `Read`. Nhờ vậy bên gửi không làm đầy bộ nhớ của bên nhận, mà ứng dụng không phải viết gì thêm.

**`Write` chờ điều gì.** `Write` trả về khi byte cuối của message đã qua được cửa sổ ([call_op_set.h dòng 174-176](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/impl/call_op_set.h#L174-L176)). Mỗi lần ghi, chttp2 lấy số nhỏ nhất trong kích thước frame tối đa, cửa sổ của stream, cửa sổ của kết nối và lượng còn được ghi trong lần đó (mục 5.3, [writing.cc dòng 406-414](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/writing.cc#L406-L414)). Lab dưới đây cho handler của `Report` đọc vài message rồi ngủ 2 giây, trong khi client gửi liên tục các message 16384 byte. File header đầu tiên dùng chung cho các chương trình của mục này. Đường lên của văn phòng được đặt ở 400 Mbit/s, để capture không sót frame nào:

<details>
<summary>Code (flow_log.h)</summary>

```cpp
// Shared by the flow_* programs: the time since the start of the program, one
// lock for the lines of several threads, and a name that makes a message have
// exactly the wanted number of bytes.
#pragma once
#include <absl/status/status.h>
#include <grpcpp/grpcpp.h>

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>

const int prefix = 5;                         // gRPC puts 5 bytes before every message

inline double now_ms() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
        .count();
}

__attribute__((format(printf, 1, 2))) inline void log_line(const char* format, ...) {
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    printf("%7.1f ms  ", now_ms());
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    printf("\n");
    fflush(stdout);
}

inline std::string status_text(const grpc::Status& status) {
    std::string text = absl::StatusCodeToString(static_cast<absl::StatusCode>(status.error_code()));
    if (!status.ok()) text += ": " + status.error_message();
    return text;
}

// Sets message.name so that the encoded message has size bytes.
template <typename message_type>
void fill(message_type* message, size_t size) {
    std::string name(size - 4, 'x');          // tag and length take 2 to 4 bytes
    message->set_name(name);
    while (message->ByteSizeLong() < size) message->set_name(name += 'x');
}
```

</details>

<details>
<summary>Code (flow_server.cpp)</summary>

```cpp
// A Report handler that is slow, stops, or dies.
//   bash mkgrpc.sh flow_server.cpp                 needs flow_log.h
//   ./flow_server ADDRESS WINDOW hold N      reads N messages, sleeps 2 s, reads the rest
//   ./flow_server ADDRESS WINDOW pause MS    sleeps after every message
//   ./flow_server ADDRESS WINDOW die N       SIGKILL to itself after N messages
// WINDOW is the size of the stream window in bytes; 0 keeps the defaults of gRPC.
#include <signal.h>
#include <unistd.h>

#include <cstdlib>
#include <thread>

#include "flow_log.h"
#include "metric_service.grpc.pb.h"

std::string mode;
int value = 0;

void sleep_ms(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

class slow_service final : public metrics::MetricService::Service {
    grpc::Status Report(grpc::ServerContext*, grpc::ServerReader<metrics::Sample>* reader,
                        metrics::ReportSummary* response) override {
        metrics::Sample sample;
        int accepted = 0;
        for (;; accepted++) {
            if (mode == "hold" && accepted == value) sleep_ms(2000);
            if (mode == "die" && accepted == value) kill(getpid(), SIGKILL);
            if (!reader->Read(&sample)) break;
            if (mode == "pause") sleep_ms(value);
        }
        response->set_accepted(accepted);
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc != 5) return 1;
    int window = atoi(argv[2]);
    mode = argv[3];
    value = atoi(argv[4]);
    slow_service service;
    grpc::ServerBuilder builder;
    if (window > 0) {
        builder.AddChannelArgument(GRPC_ARG_HTTP2_BDP_PROBE, 0);
        builder.AddChannelArgument(GRPC_ARG_HTTP2_STREAM_LOOKAHEAD_BYTES, window);
    }
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    auto server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (flow_client.cpp)</summary>

```cpp
// Writes messages as fast as Write lets it and prints every Write that took at
// least SLOW_MS, with the bytes that were accepted before it (messages and
// their 5-byte prefixes).
//   bash mkgrpc.sh flow_client.cpp                 needs flow_log.h
//   ./flow_client ADDRESS SIZE COUNT SLOW_MS STREAMS    STREAMS calls on one channel
#include <cstdlib>
#include <thread>
#include <vector>

#include "flow_log.h"
#include "metric_service.grpc.pb.h"

void report(metrics::MetricService::Stub* stub, int number, int size, int count,
            double slow_ms) {
    metrics::Sample sample;
    fill(&sample, size);
    grpc::ClientContext context;
    metrics::ReportSummary summary;
    double start = now_ms();
    auto writer = stub->Report(&context, &summary);
    for (int i = 1; i <= count; i++) {
        double before = now_ms();
        if (!writer->Write(sample)) break;
        double took = now_ms() - before;
        if (took >= slow_ms) {
            log_line("call %d: Write %d took %.0f ms; accepted before it: %d messages, %d bytes",
                     number, i, took, i - 1, (i - 1) * (size + prefix));
        }
    }
    log_line("call %d: all writes returned", number);
    writer->WritesDone();
    grpc::Status status = writer->Finish();
    double seconds = (now_ms() - start) / 1000;
    log_line("call %d: %s, server read %d messages, %.1f MB/s", number, status_text(status).c_str(),
             summary.accepted(), double(size + prefix) * count / 1e6 / seconds);
}

int main(int argc, char** argv) {
    if (argc != 6) return 1;
    auto channel = grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials());
    channel->WaitForConnected(std::chrono::system_clock::now() + std::chrono::seconds(5));
    auto stub = metrics::MetricService::NewStub(channel);
    now_ms();                                 // time 0: the connection is ready
    std::vector<std::thread> calls;
    for (int i = 1; i <= atoi(argv[5]); i++) {
        calls.emplace_back(report, stub.get(), i, atoi(argv[2]), atoi(argv[3]),
                           atof(argv[4]));
    }
    for (std::thread& call : calls) call.join();
}
```

</details>

<details>
<summary>Code (flow_hold.py)</summary>

```python
# One row per stream of a run of flow_hold.sh: what the client's Write accepted,
# and the credit and the DATA bytes that the capture shows up to that moment.
#   python3 flow_hold.py RUN FILE.log FILE.pcap MEMORY_KIB RECV_Q SEND_Q
import re
import sys
import h2grpc

run, log, pcap, memory, recv_q, send_q = sys.argv[1:]
accepted = {}                                 # call -> (messages, bytes) before the long Write
for m in re.finditer(r'call (\d+): Write .* before it: (\d+) messages, (\d+) bytes',
                     open(log).read()):
    accepted.setdefault(int(m[1]), (int(m[2]), int(m[3])))

initial = 0                                   # SETTINGS_INITIAL_WINDOW_SIZE of the server
credit = {}                                   # stream -> bytes added by WINDOW_UPDATE
sent = {}                                     # stream -> DATA bytes
for s in h2grpc.read_pcap(pcap):
    if s.ms > 1500:                           # nothing moves from about 600 to 2000 ms
        break
    for f in s.frames:
        if f.name == 'SETTINGS' and h2grpc.NAMES[s.src] == 'web':
            initial = dict(f.settings).get(4, initial)
        if f.name == 'WINDOW_UPDATE' and f.sid and h2grpc.NAMES[s.src] == 'web':
            credit[f.sid] = credit.get(f.sid, 0) + f.inc
        if f.name == 'DATA':
            sent[f.sid] = sent.get(f.sid, 0) + f.length

for (messages, size), sid in zip(sorted(accepted.values()), sorted(sent, key=sent.get)):
    print('%3s %6d %9d %9d + %7d = %7d %9d %8s %7s %7s' % (
        run, messages, size, initial, credit.get(sid, 0), initial + credit.get(sid, 0), sent[sid],
        memory, recv_q, send_q))
```

</details>

<details>
<summary>Code (flow_hold.sh)</summary>

```bash
#!/bin/bash
# The handler reads READ_FIRST messages and then sleeps 2 s. How many bytes does
# Write accept, and where are they after 1.2 s? The uplink of the office has
# 400 Mbit/s. Five runs, each with a new server and a new client.
#   unshare --user --map-root-user --net --mount \
#       bash flow_hold.sh WINDOW READ_FIRST STREAMS COUNT
. ./office.sh
. ./grpclab.sh
ip netns exec router tc qdisc change dev eth1 root netem delay 10ms rate 400mbit
queue() {                                     # QUEUE COLUMN of the gRPC connection on a host
    ip netns exec $1 ss -tnH state established |
        awk -v c=$2 '/:50051/ { n += $c } END { print n + 0 }'
}
memory() { awk '/^RssAnon/ { print $2 }' /proc/$server/status; }
echo "    ---- accepted --- ------ credit of the stream -----  DATA on   server  Recv-Q  Send-Q"
echo "run  msgs     bytes   initial + updates =   total   the wire  mem KiB     web  laptop"
for i in 1 2 3 4 5; do
    serve flow_server.log 50051 ./flow_server 0.0.0.0:50051 $1 hold $2
    before=$(memory)
    record 3000 hold_$1_$2_$3_$i.pcap
    on_laptop ./flow_client 198.51.100.10:50051 16384 $4 500 $3 > hold_$1_$2_$3_$i.log &
    client=$!
    sleep 1.2
    grown=$(($(memory) - before))
    recv_q=$(queue web 1)
    send_q=$(queue laptop 2)
    wait $client
    wait $capture
    stop_server
    python3 flow_hold.py $i hold_$1_$2_$3_$i.log hold_$1_$2_$3_$i.pcap $grown $recv_q $send_q
done
echo
cat hold_$1_$2_$3_5.log
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh flow_server.cpp flow_client.cpp
unshare --user --map-root-user --net --mount bash flow_hold.sh 65536 0 1 100
# ->     ---- accepted --- ------ credit of the stream -----  DATA on   server  Recv-Q  Send-Q
# -> run  msgs     bytes   initial + updates =   total   the wire  mem KiB     web  laptop
# ->   1      3     49167     65536 +       0 =   65536     65536        0       0       0
# ->   2      3     49167     65536 +       0 =   65536     65536        0       0       0
# ->   3      3     49167     65536 +       0 =   65536     65536        0       0       0
# ->   4      3     49167     65536 +       0 =   65536     65536        0       0       0
# ->   5      3     49167     65536 +       0 =   65536     65536        0       0       0
# ->
# ->  2021.7 ms  call 1: Write 4 took 2021 ms; accepted before it: 3 messages, 49167 bytes
# ->  2516.5 ms  call 1: all writes returned
# ->  2537.3 ms  call 1: OK, server read 100 messages, 0.6 MB/s
unshare --user --map-root-user --net --mount bash flow_hold.sh 65536 1 1 100
# ->     ---- accepted --- ------ credit of the stream -----  DATA on   server  Recv-Q  Send-Q
# -> run  msgs     bytes   initial + updates =   total   the wire  mem KiB     web  laptop
# ->   1      5     81945     65536 +   32773 =   98309     98309        0       0       0
# ->   2      5     81945     65536 +   32773 =   98309     98309        0       0       0
# ->   3      5     81945     65536 +   32773 =   98309     98309        0       0       0
# ->   4      5     81945     65536 +   32773 =   98309     98309        0       0       0
# ->   5      5     81945     65536 +   32773 =   98309     98309        0       0       0
# ->
# ->  2041.4 ms  call 1: Write 6 took 2000 ms; accepted before it: 5 messages, 81945 bytes
# ->  2514.2 ms  call 1: all writes returned
# ->  2534.6 ms  call 1: OK, server read 100 messages, 0.6 MB/s
unshare --user --map-root-user --net --mount bash flow_hold.sh 4194304 0 1 600
# ->     ---- accepted --- ------ credit of the stream -----  DATA on   server  Recv-Q  Send-Q
# -> run  msgs     bytes   initial + updates =   total   the wire  mem KiB     web  laptop
# ->   1    255   4179195   4194304 +       0 = 4194304   4194304     3168       0       0
# ->   2    255   4179195   4194304 +       0 = 4194304   4194304     2992       0       0
# ->   3    255   4179195   4194304 +       0 = 4194304   4194304     2992       0       0
# ->   4    255   4179195   4194304 +       0 = 4194304   4194304     3520       0       0
# ->   5    255   4179195   4194304 +       0 = 4194304   4194304     3344       0       0
# ->
# ->  2021.7 ms  call 1: Write 256 took 1855 ms; accepted before it: 255 messages, 4179195 bytes
# ->  2226.3 ms  call 1: all writes returned
# ->  2263.0 ms  call 1: OK, server read 600 messages, 4.3 MB/s
unshare --user --map-root-user --net --mount bash flow_hold.sh 4194304 1 1 600
# ->     ---- accepted --- ------ credit of the stream -----  DATA on   server  Recv-Q  Send-Q
# -> run  msgs     bytes   initial + updates =   total   the wire  mem KiB     web  laptop
# ->   1    383   6276987   4194304 + 2097787 = 6292091   6292091     4928       0       0
# ->   2    383   6276987   4194304 + 2097787 = 6292091   6292091     5632       0       0
# ->   3    383   6276987   4194304 + 2097787 = 6292091   6292091     5104       0       0
# ->   4    383   6276987   4194304 + 2097787 = 6292091   6292091     5280       0       0
# ->   5    383   6276987   4194304 + 2097787 = 6292091   6292091     5632       0       0
# ->
# ->  2043.6 ms  call 1: Write 384 took 1816 ms; accepted before it: 383 messages, 6276987 bytes
# ->  2203.5 ms  call 1: all writes returned
# ->  2241.7 ms  call 1: OK, server read 600 messages, 4.4 MB/s
unshare --user --map-root-user --net --mount bash flow_hold.sh 4194304 0 2 600
# ->     ---- accepted --- ------ credit of the stream -----  DATA on   server  Recv-Q  Send-Q
# -> run  msgs     bytes   initial + updates =   total   the wire  mem KiB     web  laptop
# ->   1    255   4179195   4194304 +       0 = 4194304   4194304     7216       0       0
# ->   1    255   4179195   4194304 +       0 = 4194304   4194304     7216       0       0
# ->   2    255   4179195   4194304 +       0 = 4194304   4194304     7568       0       0
# ->   2    255   4179195   4194304 +       0 = 4194304   4194304     7568       0       0
# ->   3    255   4179195   4194304 +       0 = 4194304   4194304     7568       0       0
# ->   3    255   4179195   4194304 +       0 = 4194304   4194304     7568       0       0
# ->   4    255   4179195   4194304 +       0 = 4194304   4194304     7920       0       0
# ->   4    255   4179195   4194304 +       0 = 4194304   4194304     7920       0       0
# ->   5    255   4179195   4194304 +       0 = 4194304   4194304     7392       0       0
# ->   5    255   4179195   4194304 +       0 = 4194304   4194304     7392       0       0
# ->
# ->  2023.6 ms  call 1: Write 256 took 1772 ms; accepted before it: 255 messages, 4179195 bytes
# ->  2023.7 ms  call 2: Write 256 took 1773 ms; accepted before it: 255 messages, 4179195 bytes
# ->  2343.7 ms  call 1: all writes returned
# ->  2344.4 ms  call 2: all writes returned
# ->  2381.9 ms  call 1: OK, server read 600 messages, 4.1 MB/s
# ->  2383.8 ms  call 2: OK, server read 600 messages, 4.1 MB/s
unshare --user --map-root-user --net --mount bash flow_hold.sh 0 0 1 1500
# ->     ---- accepted --- ------ credit of the stream -----  DATA on   server  Recv-Q  Send-Q
# -> run  msgs     bytes   initial + updates =   total   the wire  mem KiB     web  laptop
# ->   1    511   8374779   8388608 +       0 = 8388608   8388608     7216       0       0
# ->   2    511   8374779   8388608 +       0 = 8388608   8388608     7392       0       0
# ->   3    255   4179195   4194304 +       0 = 4194304   4194304     3168       0       0
# ->   4    511   8374779   8388608 +       0 = 8388608   8388608     7216       0       0
# ->   5    255   4179195   4194304 +       0 = 4194304   4194304     3168       0       0
# ->
# ->  2022.3 ms  call 1: Write 256 took 1867 ms; accepted before it: 255 messages, 4179195 bytes
# ->  2522.5 ms  call 1: all writes returned
# ->  2575.7 ms  call 1: OK, server read 1500 messages, 9.5 MB/s
```

</details>

Mỗi dòng của output là một lần chạy, đo lúc handler đang ngủ. `accepted` là các message mà `Write` đã trả về. `initial` là cửa sổ ghi trong SETTINGS của server, `updates` là phần cộng thêm bằng WINDOW_UPDATE. Bảng dưới đây gom lại sáu cấu hình. Mỗi message chiếm 16384 + 5 = 16389 byte, vì tiền tố cũng tính vào cửa sổ. Cột cuối là số byte DATA trên dây, trừ đi các message mà handler đã đọc:

<div align="center">

| Cửa sổ | Message đã đọc trước khi ngủ | Số lời gọi | Message mà `Write` đã nhận | Cửa sổ được trả lại (byte) | Byte chưa đọc ở server |
|---:|---:|---:|---:|---:|---:|
| 64 KiB | 0 | 1 | 3 | 0 | 65536 |
| 64 KiB | 1 | 1 | 5 | 32773 | 81920 |
| 4 MiB | 0 | 1 | 255 | 0 | 4194304 |
| 4 MiB | 1 | 1 | 383 | 2097787 | 6275702 |
| 4 MiB | 0 | 2 | 255 mỗi lời gọi | 0 | 4194304 mỗi lời gọi |
| Mặc định | 0 | 1 | 511 hay 255 | 0 | 8388608 hay 4194304 |

</div>

Với cửa sổ 64 KiB và handler chưa đọc gì, bốn message cần 65556 byte, thiếu 20 byte. Vì vậy ba message được nhận, còn `Write` thứ tư chờ, dù 16369 byte đầu của nó đã tới server. Nó chờ 2021 ms, bằng 2 giây ngủ của handler cộng một round trip. Với cửa sổ 4 MiB, 255 message được nhận và message 256 thiếu 1280 byte. Hình dưới đây cho thấy các byte nằm ở đâu trong lúc đó:

<p align="center">
  <img src="images/write_path.svg" alt="Write thứ 256 chờ ở laptop, 1280 byte của message đó còn trong chttp2 của client, hai buffer của kernel rỗng, 4194304 byte chưa đọc nằm trong chttp2 của server, WINDOW_UPDATE của stream chỉ được gửi sau khi handler gọi Read">
</p>

Bảng và output cho thấy thêm bốn điều:

- **Byte chưa đọc nằm trong process của server.** `Recv-Q` và `Send-Q` đều bằng 0, nên kernel không giữ gì. chttp2 đọc hết socket ngay, rồi cất byte vào buffer của stream. Cột `mem` cho thấy bộ nhớ của server tăng theo: 2992 tới 3520 KiB cho 4096 KiB chưa đọc, và 7216 tới 7920 KiB cho 8192 KiB. Cả hai đều thấp hơn lượng chưa đọc 0.3 tới 1.1 MiB. Phần đó nằm trong các trang nhớ mà process đã có sẵn trước lời gọi, nên không tăng theo dữ liệu.
- **Mỗi lời gọi chậm tốn một cửa sổ riêng.** Khi có hai lời gọi, hai stream trên cùng kết nối giữ 4 MiB mỗi stream, dù cửa sổ của kết nối cũng chỉ là 4 MiB. chttp2 trả lại cửa sổ của kết nối theo số byte đã tới, không chờ handler đọc ([flow_control.cc dòng 130-139](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/flow_control.cc#L130-L139)). Vì vậy một stream chậm không chặn các stream khác, nhưng tổng bộ nhớ tăng theo số lời gọi.
- **Sau một lần `Read`, stream giữ được khoảng 1.5 cửa sổ.** Handler chỉ đọc một message, nhưng byte tới sau lần `Read` đó cũng được cộng vào phần cần trả, dù chưa ai đọc ([flow_control.cc dòng 366-377](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/flow_control.cc#L366-L377)). chttp2 gửi WINDOW_UPDATE khi phần này vượt nửa cửa sổ ([dòng 387-396](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/flow_control.cc#L387-L396)), rồi không trả thêm cho tới lần `Read` sau ([dòng 357-360](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/flow_control.cc#L357-L360)). Trong capture, mỗi message đi thành hai DATA frame, dài 16384 và 5 byte. Với cửa sổ 64 KiB, nửa cửa sổ bị vượt sau một message và một frame: 16389 + 16384 = 32773 byte. Với 4 MiB, đó là 127 message và một frame: 127 × 16389 + 16384 = 2097787 byte.
- **Cửa sổ mặc định không cố định.** Khi server dùng giá trị mặc định, cửa sổ là 8 MiB trong ba lần chạy, 4 MiB trong hai lần. Phép đo BDP ở mục 3.1 đã nâng nó lên giữa chừng.

**Trả cửa sổ theo từng nửa.** Theo quy tắc nửa cửa sổ ở trên, chttp2 không gửi WINDOW_UPDATE sau mỗi `Read`. Khi nửa cửa sổ nhỏ hơn 8 KiB thì ngưỡng là 8 KiB. Lab dưới đây cho handler đọc đều đặn, và xem `Write` nào phải chờ:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The handler is slow but steady: it sleeps after every message. Which Write calls
# wait, and which WINDOW_UPDATE frames of the server let them go on?
#   unshare --user --map-root-user --net --mount bash flow_pace.sh
. ./office.sh
. ./grpclab.sh
ip netns exec router tc qdisc change dev eth1 root netem delay 10ms rate 400mbit
echo "window 64 KiB, one message every 100 ms: every Write that took 5 ms or more"
serve flow_server.log 50051 ./flow_server 0.0.0.0:50051 65536 pause 100
record 2500 pace.pcap
on_laptop ./flow_client 198.51.100.10:50051 16384 20 5 1
wait $capture
stop_server
echo "and the WINDOW_UPDATE frames for the stream, from the server"
python3 h2grpc.py pace.pcap | grep -F 'WINDOW_UPDATE[1]'
echo
echo "window 4 MiB, one message every 10 ms, 800 messages: every Write that took 500 ms or more"
serve flow_server.log 50051 ./flow_server 0.0.0.0:50051 4194304 pause 10
for i in 1 2 3 4 5; do
    on_laptop ./flow_client 198.51.100.10:50051 16384 800 500 1 > pace_$i.log
    grep -o 'Write .* ms;' pace_$i.log | paste -s -d ' ' | sed "s/^/run $i: /; s/ took/:/g"
done
grep -oh 'took [0-9]*' pace_?.log | sort -k2n |
    awk '{ t[NR] = $2 } END { print NR " writes: min " t[1] ", median " t[int((NR + 1) / 2)] \
                              ", max " t[NR] " ms" }'
stop_server
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash flow_pace.sh
# -> window 64 KiB, one message every 100 ms: every Write that took 5 ms or more
# ->    41.1 ms  call 1: Write 4 took 41 ms; accepted before it: 3 messages, 49167 bytes
# ->   341.7 ms  call 1: Write 6 took 300 ms; accepted before it: 5 messages, 81945 bytes
# ->   542.1 ms  call 1: Write 8 took 200 ms; accepted before it: 7 messages, 114723 bytes
# ->   742.6 ms  call 1: Write 10 took 200 ms; accepted before it: 9 messages, 147501 bytes
# ->   942.8 ms  call 1: Write 12 took 200 ms; accepted before it: 11 messages, 180279 bytes
# ->  1143.4 ms  call 1: Write 14 took 200 ms; accepted before it: 13 messages, 213057 bytes
# ->  1343.3 ms  call 1: Write 16 took 200 ms; accepted before it: 15 messages, 245835 bytes
# ->  1543.8 ms  call 1: Write 18 took 200 ms; accepted before it: 17 messages, 278613 bytes
# ->  1744.5 ms  call 1: Write 20 took 201 ms; accepted before it: 19 messages, 311391 bytes
# ->  1744.6 ms  call 1: all writes returned
# ->  2045.1 ms  call 1: OK, server read 20 messages, 0.2 MB/s
# -> and the WINDOW_UPDATE frames for the stream, from the server
# ->   81.9     1  web     26 bytes    WINDOW_UPDATE[1] 4 +32773
# ->  382.3     1  web     26 bytes    WINDOW_UPDATE[1] 4 +32783
# ->  582.7     1  web     13 bytes    WINDOW_UPDATE[1] 4 +32778
# ->  783.0     1  web     13 bytes    WINDOW_UPDATE[1] 4 +32778
# ->  983.3     1  web     13 bytes    WINDOW_UPDATE[1] 4 +32778
# -> 1183.9     1  web     13 bytes    WINDOW_UPDATE[1] 4 +32778
# -> 1384.1     1  web     13 bytes    WINDOW_UPDATE[1] 4 +32778
# -> 1584.4     1  web     13 bytes    WINDOW_UPDATE[1] 4 +32778
# -> 1785.0     1  web     13 bytes    WINDOW_UPDATE[1] 4 +32778
# ->
# -> window 4 MiB, one message every 10 ms, 800 messages: every Write that took 500 ms or more
# -> run 1: Write 298: 1561 ms; Write 453: 1418 ms; Write 619: 1518 ms; Write 788: 1548 ms;
# -> run 2: Write 298: 1543 ms; Write 469: 1583 ms; Write 625: 1419 ms; Write 779: 1407 ms;
# -> run 3: Write 298: 1537 ms; Write 469: 1575 ms; Write 623: 1400 ms; Write 777: 1403 ms;
# -> run 4: Write 298: 1537 ms; Write 444: 1323 ms; Write 596: 1400 ms; Write 750: 1408 ms;
# -> run 5: Write 297: 1528 ms; Write 444: 1333 ms; Write 597: 1408 ms; Write 753: 1420 ms;
# -> 20 writes: min 1323, median 1419, max 1583 ms
```

</details>

Handler đọc một message mỗi 100 ms, nhưng `Write` trả về từng cặp, mỗi cặp cách nhau 200 ms. Nửa cửa sổ là 32768 byte, một message 16389 byte chưa vượt nó, hai message thì vượt. Vì vậy cứ hai lần `Read` mới có một `WINDOW_UPDATE +32778`. `Write` 8, 10, 12 phải chờ, còn `Write` 9, 11, 13 được nhận ngay nên không được in ra. `Write` thứ sáu chờ lâu hơn, 300 ms, vì lần trả đầu đã gồm cả 16384 byte chưa đọc như ở trên.

Với cửa sổ 4 MiB, nửa cửa sổ là 128 message. Handler đọc mỗi 10 ms, mà `Write` dừng 1.3 tới 1.6 giây rồi nhận hơn một trăm message liền. Bên gửi thấy từng đợt dài như vậy là bình thường, không phải lỗi mạng.

**`Write` xong chưa phải là tới nơi.** Khi cửa sổ còn rộng, `Write` trả về ngay. Lab dưới đây gửi 50 message nhỏ, mỗi 5 ms một message, với ba kiểu `WriteOptions`. Script cuối cho server tự hủy process của nó sau khi đọc message thứ mười:

<details>
<summary>Code (flow_small.cpp)</summary>

```cpp
// Writes COUNT messages of 100 bytes, one every GAP_MS, until Write returns
// false. One line: how long the Write calls took, how many returned true, and
// the status of the call.
//   bash mkgrpc.sh flow_small.cpp                  needs flow_log.h
//   ./flow_small ADDRESS COUNT GAP_MS OPTION       plain | through | hint
#include <algorithm>
#include <cstdlib>
#include <thread>
#include <vector>

#include "flow_log.h"
#include "metric_service.grpc.pb.h"

int main(int argc, char** argv) {
    if (argc != 5) return 1;
    int count = atoi(argv[2]);
    int gap_ms = atoi(argv[3]);
    std::string option = argv[4];
    grpc::WriteOptions options;
    if (option == "through") options.set_write_through();
    if (option == "hint") options.set_buffer_hint();

    auto channel = grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials());
    channel->WaitForConnected(std::chrono::system_clock::now() + std::chrono::seconds(5));
    auto stub = metrics::MetricService::NewStub(channel);
    metrics::Sample sample;
    fill(&sample, 100);
    grpc::ClientContext context;
    metrics::ReportSummary summary;
    auto writer = stub->Report(&context, &summary);
    std::vector<double> took;                 // of the Write calls that returned true, in us
    for (int i = 0; i < count; i++) {
        if (i > 0) std::this_thread::sleep_for(std::chrono::milliseconds(gap_ms));
        double before = now_ms();
        if (!writer->Write(sample, options)) break;
        took.push_back((now_ms() - before) * 1000);
    }
    int returned_true = took.size();
    bool done = writer->WritesDone();
    grpc::Status status = writer->Finish();
    std::sort(took.begin(), took.end());
    printf("Write: min %3.0f, median %3.0f, max %3.0f us; true %d times; WritesDone %s; %s\n",
           took.front(), took[took.size() / 2], took.back(), returned_true,
           done ? "true" : "false", status_text(status).c_str());
}
```

</details>

<details>
<summary>Code (flow_small.py)</summary>

```python
# When the DATA frames of a call left the laptop, counted from its HEADERS frame.
#   python3 flow_small.py FILE.pcap
import sys
import h2grpc

start = 0
times = []                                    # one entry per DATA frame
for s in h2grpc.read_pcap(sys.argv[1]):
    if h2grpc.NAMES[s.src] != 'laptop':
        continue
    if any(f.name == 'HEADERS' for f in s.frames):
        start = s.ms
    times += [s.ms - start for f in s.frames if f.name == 'DATA' and f.length]
print('       DATA frames: %d, the first after %.0f ms, the last after %.0f ms' % (
    len(times), times[0], times[-1]))
```

</details>

<details>
<summary>Code (flow_small.sh)</summary>

```bash
#!/bin/bash
# 50 small messages, one every 5 ms, on a path with an RTT of 20 ms: how long Write
# takes, and when the first and the last DATA frame leave the laptop. Five calls for
# each kind of WriteOptions.
#   unshare --user --map-root-user --net --mount bash flow_small.sh
. ./office.sh
. ./grpclab.sh
serve flow_server.log 50051 ./flow_server 0.0.0.0:50051 0 pause 0
for option in plain through hint; do
    echo "$option"
    for i in 1 2 3 4 5; do
        record 1000 small.pcap
        on_laptop taskset -c 2 ./flow_small 198.51.100.10:50051 50 5 $option
        wait $capture
        python3 flow_small.py small.pcap
    done
done
stop_server
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh flow_small.cpp
unshare --user --map-root-user --net --mount bash flow_small.sh
# -> plain
# -> Write: min  19, median  44, max 259 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 50, the first after 0 ms, the last after 256 ms
# -> Write: min  17, median  26, max 146 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 50, the first after 0 ms, the last after 253 ms
# -> Write: min  16, median  24, max 138 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 50, the first after 0 ms, the last after 249 ms
# -> Write: min  15, median  21, max  61 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 50, the first after 0 ms, the last after 249 ms
# -> Write: min  18, median  45, max 157 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 50, the first after 0 ms, the last after 250 ms
# -> through
# -> Write: min  18, median  27, max 120 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 50, the first after 0 ms, the last after 253 ms
# -> Write: min  17, median  24, max 107 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 50, the first after 0 ms, the last after 249 ms
# -> Write: min  20, median  44, max 144 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 50, the first after 0 ms, the last after 251 ms
# -> Write: min  17, median  26, max 104 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 50, the first after 0 ms, the last after 251 ms
# -> Write: min  17, median  32, max 136 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 50, the first after 0 ms, the last after 254 ms
# -> hint
# -> Write: min   5, median  21, max  71 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 1, the first after 249 ms, the last after 249 ms
# -> Write: min   4, median   9, max  71 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 1, the first after 249 ms, the last after 249 ms
# -> Write: min   4, median  11, max  71 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 1, the first after 249 ms, the last after 249 ms
# -> Write: min   5, median  20, max 156 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 1, the first after 252 ms, the last after 252 ms
# -> Write: min   4, median  10, max 115 us; true 50 times; WritesDone true; OK
# ->        DATA frames: 1, the first after 252 ms, the last after 252 ms
```

</details>

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The server kills itself after it has read 10 messages; the client sends one
# message every 2 ms. Which Write calls return true, and what does the call end with?
#   unshare --user --map-root-user --net --mount bash flow_die.sh
. ./office.sh
. ./grpclab.sh
for i in 1 2 3 4 5; do
    serve flow_server.log 50051 ./flow_server 0.0.0.0:50051 0 die 10
    disown $server                            # the shell does not report the kill
    record 1000 die.pcap
    on_laptop ./flow_small 198.51.100.10:50051 50 2 plain | sed 's/ WritesDone/\n      &/'
    wait $capture
done
echo
python3 h2grpc.py die.pcap | awk '/HEADERS\[1\]/ { on = 1 } on' |
    grep -vE '(laptop|web) +ACK$' | head -31
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash flow_die.sh
# -> Write: min   7, median  20, max 355 us; true 21 times;
# ->        WritesDone true; UNAVAILABLE: Stream removed (recvmsg:Connection reset by peer (104))
# -> Write: min  12, median  22, max  36 us; true 20 times;
# ->        WritesDone true; UNAVAILABLE: Stream removed (recvmsg:Connection reset by peer (104))
# -> Write: min   8, median  18, max  41 us; true 20 times;
# ->        WritesDone true; UNAVAILABLE: Stream removed (recvmsg:Connection reset by peer (104))
# -> Write: min  12, median  19, max  68 us; true 20 times;
# ->        WritesDone true; UNAVAILABLE: Stream removed (recvmsg:Connection reset by peer (104))
# -> Write: min  16, median  62, max  78 us; true 20 times;
# ->        WritesDone true; UNAVAILABLE: Stream removed (recvmsg:Connection reset by peer (104))
# ->
# ->   41.1     1  laptop  228 bytes   HEADERS[1] 219 :path=/metrics.MetricService/Report
# ->                                     grpc-accept-encoding="identity, deflate, gzip" +6 fields
# ->   41.2     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   43.3     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   45.5     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   47.6     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   49.7     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   51.9     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   54.0     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   56.1     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   61.4     1  laptop  228 bytes   DATA[1] 105 message 100 bytes
# ->                                   DATA[1] 105 message 100 bytes
# ->   61.5     1  web     17 bytes    PING[0] 8 da19b3f2536e804c
# ->   61.7     1  laptop  17 bytes    PING[0] 8 ACK da19b3f2536e804c
# ->   62.5     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   64.6     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   66.8     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   68.9     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   71.0     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   73.1     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   75.2     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   77.3     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   79.4     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   81.5     1  laptop  114 bytes   DATA[1] 105 message 100 bytes
# ->   82.6     1  web     RST ACK
# ->   84.7     1  web     RST
# ->   86.8     1  web     RST
# ->   88.9     1  web     RST
# ->   91.1     1  web     RST
# ->   93.2     1  web     RST
# ->   95.3     1  web     RST
```

</details>

- **Kiểu mặc định** trả về sau 21 tới 45 µs (trung vị), trong khi một round trip mất 20000 µs. Vậy `Write` không chờ bên kia.
- **`set_write_through()`** chờ tới khi byte được ghi vào socket. Kết quả ở đây giống kiểu mặc định, vì buffer của socket còn trống. Nó cũng không phải lời xác nhận của bên kia.
- **`set_buffer_hint()`** cho phép giữ message lại để gộp. Cả 50 message rời `laptop` trong một DATA frame, sau khoảng 250 ms, lúc `WritesDone()` được gọi. Kiểu này không có đồng hồ nào đẩy message đi. Message chỉ rời máy khi buffer vượt 65535 byte ([chttp2_transport.cc dòng 1757-1761](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L1757-L1761)), hoặc khi có thao tác tiếp theo không kèm gợi ý này.
- **Server chết giữa chừng.** Handler đọc được 10 message, còn `Write` trả `true` 20 hay 21 lần. Khoảng mười message cuối mất mà client không biết message nào. Đó là các message rời `laptop` trong một round trip trước khi RST về tới: 20 ms, mỗi 2 ms một message. `Finish()` trả `UNAVAILABLE`, còn `WritesDone()` vẫn trả `true` như ở mục 4.1.

Vì vậy chỉ câu trả lời của ứng dụng mới cho biết message đã được xử lý. Với `Report`, đó là bản tổng kết kèm status `OK`. Với một luồng dài, server cần xác nhận từng phần qua chiều ngược lại, như trong một lời gọi hai chiều.

**Cửa sổ và tốc độ.** Bên gửi chỉ có tối đa một cửa sổ trên đường trong mỗi RTT, nên tốc độ không vượt quá cửa sổ chia cho RTT. Lab dưới đây đo một lời gọi `Report` được đọc hết tốc độ, với RTT 20 ms và không giới hạn băng thông:

<details>
<summary>Code (flow_speed.py)</summary>

```python
# One row of flow_speed.sh from speed_1.log to speed_5.log and speed_1.ss to speed_5.ss.
#   python3 flow_speed.py TITLE WINDOW
import re
import statistics
import sys

rows = []                                     # per run: MB/s, then numbers of ss
for i in range(1, 6):
    speed = float(re.search(r'([\d.]+) MB/s', open('speed_%d.log' % i).read())[1])
    text = open('speed_%d.ss' % i).read()
    info = dict(re.findall(r'(mss|cwnd|unacked):(\d+)', text))
    held = re.search(r'rwnd_limited:\d+ms\(([\d.]+)%\)', text)
    mss = int(info['mss']) / 1000             # KB
    rows.append((speed, int(info.get('unacked', 0)) * mss, int(info['cwnd']) * mss,
                 float(held[1]) if held else 0))
speeds, flight, allowed, waits = zip(*rows)
window = int(sys.argv[2])
limit = '%.1f' % (window / 0.020 / 1e6) if window else '-'
print('%-23s %6.1f %6.1f %6.1f %11s %7.0f KB %8.0f KB %9.0f %%' % (
    sys.argv[1], min(speeds), statistics.median(speeds), max(speeds), limit,
    *map(statistics.median, (flight, allowed, waits))))
```

</details>

<details>
<summary>Code (flow_speed.sh)</summary>

```bash
#!/bin/bash
# Throughput of one Report call that is read at full speed, for several stream windows
# of the server. Five runs per setting. One second after the start, ss on the laptop
# shows how much is in flight, how much the congestion window of TCP allows, and for how
# much of the time TCP had to wait for the receive window of web. The last two rows
# change the queue of the line, then also the largest send buffer of a socket (default
# 4 MiB).
#   unshare --user --map-root-user --net --mount bash flow_speed.sh
. ./office.sh
. ./grpclab.sh
speed() {                                     # speed TITLE WINDOW MESSAGE_SIZE COUNT
    serve flow_server.log 50051 ./flow_server 0.0.0.0:50051 $2 pause 0
    for i in 1 2 3 4 5; do
        on_laptop ./flow_client 198.51.100.10:50051 $3 $4 100000 1 > speed_$i.log &
        client=$!
        sleep 1.1
        on_laptop ss -tniH state established > speed_$i.ss
        wait $client
    done
    stop_server
    python3 flow_speed.py "$1" $2
}
printf '%-23s   %-54s %s\n' '' 'MB/s in five runs' 'waits for'
printf '%-23s %6s %6s %6s %11s %10s %11s %11s\n' '' min median max window/RTT \
    'in flight' 'TCP allows' 'recv window'
speed "64 KiB, messages 16 KiB" 65536 16384 512
speed "64 KiB, messages 64 KiB" 65536 65536 128
speed "1 MiB" 1048576 16384 8192
speed "default" 0 16384 16384
ip netns exec router tc qdisc change dev eth1 root netem delay 10ms limit 100000
speed "default, long queue" 0 16384 16384
on_laptop sysctl -qw net.ipv4.tcp_wmem='4096 16384 67108864'
speed "same, large send buffer" 0 16384 16384
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash flow_speed.sh
# ->                           MB/s in five runs                                      waits for
# ->                            min median    max  window/RTT  in flight  TCP allows recv window
# -> 64 KiB, messages 16 KiB    3.0    3.0    3.1         3.3      71 KB      180 KB         0 %
# -> 64 KiB, messages 64 KiB    3.4    3.8    4.0         3.3      68 KB      281 KB         2 %
# -> 1 MiB                     39.4   40.4   41.3        52.4     668 KB     2260 KB         0 %
# -> default                   57.7   60.9   61.4           -    1316 KB     1316 KB         2 %
# -> default, long queue      102.6  103.6  103.9           -    2011 KB     5374 KB         0 %
# -> same, large send buffer  169.2  170.5  212.7           -    3882 KB     7176 KB        79 %
```

</details>

MB ở đây là $10^6$ byte. `in flight` là lượng đang trên đường, `TCP allows` là mức mà cửa sổ tắc nghẽn của TCP cho phép. Cột cuối là phần thời gian mà TCP phải chờ cửa sổ nhận của `web`. Mỗi dòng bị chặn bởi một thứ khác nhau:

<div align="center">

| Cửa sổ của stream | Tốc độ trung vị | Thứ giới hạn tốc độ |
|:---|---:|:---|
| 64 KiB, message 16 KiB | 3.0 MB/s | Cửa sổ: công thức cho 3.3 MB/s, còn TCP cho phép nhiều hơn |
| 64 KiB, message 64 KiB | 3.8 MB/s | Cửa sổ, được mở thêm cho message đang đọc dở |
| 1 MiB | 40.4 MB/s | Cửa sổ: công thức cho 52.4 MB/s |
| Mặc định | 60.9 MB/s | Cửa sổ tắc nghẽn của TCP: lượng đang trên đường bằng đúng mức TCP cho phép |
| Mặc định, hàng đợi dài | 103.6 MB/s | Buffer gửi của socket trên `laptop`, tối đa 4 MiB |
| Như trên, buffer gửi tối đa 64 MiB | 170.5 MB/s | Cửa sổ nhận của TCP ở `web`: TCP chờ nó 79 % thời gian |

</div>

Cửa sổ lớn gấp 16 lần cho tốc độ gấp 13 lần. Với 1 MiB, tốc độ thấp hơn công thức 23 %. Đó là vì có lúc tới nửa cửa sổ đã được đọc mà chưa được trả. Cửa sổ thật sự dùng được nằm giữa 512 KiB và 1 MiB, tức 26.2 tới 52.4 MB/s, và số đo nằm trong khoảng này. Với message 64 KiB, tốc độ vượt công thức một chút. `Read` đang chờ một message dài hơn phần cửa sổ còn lại, nên chttp2 mở thêm cho đủ message đó, theo quy tắc ở mục 3.1.

Ở ba dòng cuối, cửa sổ của gRPC không còn là giới hạn. Dòng thứ năm chỉ đổi hàng đợi của đường truyền giả lập, từ 1000 lên 100000 gói, nên TCP cho phép 5374 KB trên đường. Dòng cuối chỉ đổi thêm mức tối đa của buffer gửi (`net.ipv4.tcp_wmem`), và tốc độ lên từ 103.6 tới 170.5 MB/s. Vậy buffer gửi là thứ đã giới hạn dòng thứ năm.

**Cách chọn cửa sổ mặc định.** chttp2 đặt mục tiêu là số lớn hơn trong 4 MiB và hai lần BDP đo được ([flow_control.cc dòng 202](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/flow_control.cc#L202), [dòng 240-242](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/flow_control.cc#L240-L242)). Quy tắc này áp dụng khi áp lực bộ nhớ (memory pressure) còn dưới 20 % ([dòng 237](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/flow_control.cc#L237)). Áp lực đó là phần đã dùng của hạn mức bộ nhớ mà ứng dụng đặt cho thư viện. Mặc định hạn mức này coi như vô hạn ([memory_quota.h dòng 376](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/resource_quota/memory_quota.h#L376), [dòng 388](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/resource_quota/memory_quota.h#L388)), nên quy tắc luôn áp dụng, trừ khi ứng dụng tự đặt hạn mức. Kết quả được làm tròn lên lũy thừa của 2 ([dòng 297-299](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/flow_control.cc#L297-L299)). Lab dưới đây in từng phép đo BDP của server trong lúc nó nhận 256 MiB, với hai cỡ buffer gửi của `laptop`:

<details>
<summary>Code (flow_bdp.py)</summary>

```python
# Reduces the bdp_estimator and flowctl trace of a server.
#   python3 flow_bdp.py table FILE.log     one row per finished probe
#   python3 flow_bdp.py line FILE.log      one line: how estimate and window grew
import re
import sys

mode, name = sys.argv[1:]
start = None
row = None                                    # the probe that has just finished
rows = []
window = estimate = 0
for line in open(name, errors='replace'):
    m = re.match(r'I0000 00:00:(\d+\.\d+)', line)
    if not m:
        continue
    now = float(m[1])
    if 'sched acc' in line and start is None:
        start = now                           # the first DATA frame
    if m := re.search(r'complete acc=(\d+) est=(\d+) dt=([\d.e-]+)', line):
        estimate = int(m[2])
        row = [(now - start) * 1000, int(m[1]), float(m[3]) * 1000, estimate, '', window]
        rows.append(row)
    if m := re.search(r'estimate increased to (\d+)', line):
        row[3] = estimate = int(m[1])
    if m := re.search(r'update_inter_time to (\d+)ms', line):
        row[4] = m[1] + ' ms'
    if m := re.search(r'INITIAL_WINDOW_SIZE from \d+ to (\d+)', line):
        window = int(m[1])
        if row:
            row[5] = window
if mode == 'table':
    print('    ms  arrived in probe  probe took   estimate  next probe      window')
    for ms, arrived, took, estimate, wait, window in rows:
        print('%6.0f  %16d  %7.1f ms  %9d  %10s  %10d' % (ms, arrived, took, estimate,
                                                       wait or 'same', window))
else:
    windows = [rows[0][5]] + [b[5] for a, b in zip(rows, rows[1:]) if a[5] != b[5]]
    print('%d probes, estimate 65536 -> %d, window %s' % (
        len(rows), rows[-1][3], ' -> '.join('%d MiB' % (w >> 20) for w in windows)))
```

</details>

<details>
<summary>Code (flow_bdp.sh)</summary>

```bash
#!/bin/bash
# The BDP estimator of the server while it reads 256 MiB at full speed, five runs.
# One input changes: the largest TCP send buffer of the laptop (the third number of
# net.ipv4.tcp_wmem). At the end every finished probe of the first run.
#   unshare --user --map-root-user --net --mount bash flow_bdp.sh
. ./office.sh
. ./grpclab.sh
for max in 4194304 1048576; do
    ip netns exec laptop sysctl -qw net.ipv4.tcp_wmem="4096 16384 $max"
    echo "send buffer of the laptop up to $max bytes"
    for i in 1 2 3 4 5; do
        log=bdp_${max}_$i.log
        serve $log 50051 env GRPC_VERBOSITY=debug GRPC_TRACE=bdp_estimator,flowctl \
            ./flow_server 0.0.0.0:50051 0 pause 0
        on_laptop ./flow_client 198.51.100.10:50051 16384 16384 100000 1 > bdp_client.log
        stop_server
        echo "$(python3 flow_bdp.py line $log), $(grep -o '[0-9.]* MB/s' bdp_client.log)"
    done
done
echo
python3 flow_bdp.py table bdp_4194304_1.log
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash flow_bdp.sh
# -> send buffer of the laptop up to 4194304 bytes
# -> 14 probes, estimate 65536 -> 5244480, window 4 MiB -> 8 MiB -> 16 MiB, 64.9 MB/s
# -> 16 probes, estimate 65536 -> 5375592, window 4 MiB -> 8 MiB -> 16 MiB, 56.6 MB/s
# -> 14 probes, estimate 65536 -> 5080590, window 4 MiB -> 8 MiB -> 16 MiB, 60.2 MB/s
# -> 15 probes, estimate 65536 -> 5080590, window 4 MiB -> 8 MiB -> 16 MiB, 62.3 MB/s
# -> 15 probes, estimate 65536 -> 4982256, window 4 MiB -> 8 MiB -> 16 MiB, 59.5 MB/s
# -> send buffer of the laptop up to 1048576 bytes
# -> 20 probes, estimate 65536 -> 1376676, window 4 MiB, 29.5 MB/s
# -> 19 probes, estimate 65536 -> 1278342, window 4 MiB, 29.7 MB/s
# -> 21 probes, estimate 65536 -> 1278342, window 4 MiB, 29.6 MB/s
# -> 19 probes, estimate 65536 -> 1278342, window 4 MiB, 29.8 MB/s
# -> 20 probes, estimate 65536 -> 1376676, window 4 MiB, 29.8 MB/s
# ->
# ->     ms  arrived in probe  probe took   estimate  next probe      window
# ->     61            163890     60.3 ms     163890       50 ms     4194304
# ->    143           1016118     30.0 ms    1016118       25 ms     4194304
# ->    223           2622240     54.2 ms    2622240       12 ms     8388608
# ->    282           2556684     46.0 ms    5244480        6 ms    16777216
# ->    332           2655018     42.3 ms    5244480        same    16777216
# ->    381           2917242     40.8 ms    5244480      147 ms    16777216
# ->    574           2605851     44.2 ms    5244480        same    16777216
# ->    754           2146959     32.0 ms    5244480      326 ms    16777216
# ->   1107           2294460     26.3 ms    5244480        same    16777216
# ->   1469           2605851     33.4 ms    5244480      459 ms    16777216
# ->   1966           2474739     37.5 ms    5244480        same    16777216
# ->   2461           2523906     35.1 ms    5244480      560 ms    16777216
# ->   3057           2589462     34.9 ms    5244480        same    16777216
# ->   3643           1999458     22.0 ms    5244480      737 ms    16777216
```

</details>

Trong bảng cuối, `arrived in probe` là số byte DATA tới trong lúc chờ PING ACK. Ước lượng tăng khi số byte đó vượt hai phần ba ước lượng cũ và băng thông cao hơn trước ([bdp_estimator.cc dòng 56-58](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/transport/bdp_estimator.cc#L56-L58)). Giá trị mới là số lớn hơn trong số byte vừa tới và hai lần ước lượng cũ. Vì vậy nó đi từ 65536 qua 163890, 1016118, 2622240 tới 5244480, và cửa sổ thành 4, 8 rồi 16 MiB.

Đường này thật ra chỉ cần khoảng 1.2 MB, tức 60 MB/s nhân 20 ms. Ước lượng cao hơn nhiều vì PING ACK đi chung luồng TCP với DATA, nên phải chờ mọi byte đứng trước nó trong buffer gửi của client. Vì vậy một phép đo mất 22 tới 60 ms thay vì 20 ms. Khi buffer gửi giảm từ 4 MiB xuống 1 MiB, ước lượng còn khoảng 1.3 MB, và cửa sổ giữ nguyên 4 MiB trong cả năm lần. Tốc độ cũng giảm một nửa, vì lúc này chính buffer gửi là giới hạn.

Muốn giới hạn bộ nhớ cho mỗi lời gọi ở server, phải đặt cả hai tham số như server của lab: tắt `GRPC_ARG_HTTP2_BDP_PROBE` và đặt `GRPC_ARG_HTTP2_STREAM_LOOKAHEAD_BYTES`. Nếu chỉ đặt tham số sau, chttp2 thay nó bằng mục tiêu ở trên trước khi gửi SETTINGS đầu tiên ([chttp2_transport.cc dòng 822-826](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L822-L826)).

**Hai bên cùng ghi.** Trong một lời gọi hai chiều, nếu cả hai bên gửi hết rồi mới đọc, cả hai có thể chờ nhau mãi ([flow-control.md dòng 56-58](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/guides/flow-control.md?plain=1#L56-L58)). Lab dưới đây cho mỗi bên gửi một số message 16384 byte với cửa sổ cố định 4 MiB:

<details>
<summary>Code (flow_tail_server.cpp)</summary>

```cpp
// A Tail handler that writes COUNT samples of 16 KiB first and only then reads
// the client's requests. The stream window is fixed at 4 MiB.
//   bash mkgrpc.sh flow_tail_server.cpp            needs flow_log.h
//   ./flow_tail_server ADDRESS COUNT
#include <cstdlib>

#include "flow_log.h"
#include "metric_service.grpc.pb.h"

int count = 0;

class eager_service final : public metrics::MetricService::Service {
    grpc::Status Tail(grpc::ServerContext*,
                      grpc::ServerReaderWriter<metrics::Sample, metrics::WatchRequest>* stream)
        override {
        double start = now_ms();
        metrics::Sample sample;
        fill(&sample, 16384);
        int written = 0;
        while (written < count && stream->Write(sample)) written++;
        double wrote = now_ms() - start;
        int read = 0;
        metrics::WatchRequest request;
        while (stream->Read(&request)) read++;
        printf("server: %4d writes returned true, over at %4.0f ms; read %d messages\n",
               written, wrote, read);
        fflush(stdout);
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    count = atoi(argv[2]);
    eager_service service;
    grpc::ServerBuilder builder;
    builder.AddChannelArgument(GRPC_ARG_HTTP2_BDP_PROBE, 0);
    builder.AddChannelArgument(GRPC_ARG_HTTP2_STREAM_LOOKAHEAD_BYTES, 4 * 1024 * 1024);
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    auto server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (flow_tail_client.cpp)</summary>

```cpp
// Writes COUNT requests of 16 KiB on a Tail call and reads the samples of the
// server: after its last Write (after), or at the same time in a second thread
// (thread). The stream window is fixed at 4 MiB, the deadline is 3 s.
//   bash mkgrpc.sh flow_tail_client.cpp            needs flow_log.h
//   ./flow_tail_client ADDRESS COUNT after|thread
#include <cstdlib>
#include <thread>

#include "flow_log.h"
#include "metric_service.grpc.pb.h"

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    int count = atoi(argv[2]);
    bool second_thread = std::string(argv[3]) == "thread";
    grpc::ChannelArguments args;
    args.SetInt(GRPC_ARG_HTTP2_BDP_PROBE, 0);
    args.SetInt(GRPC_ARG_HTTP2_STREAM_LOOKAHEAD_BYTES, 4 * 1024 * 1024);
    auto channel = grpc::CreateCustomChannel(argv[1], grpc::InsecureChannelCredentials(), args);
    channel->WaitForConnected(std::chrono::system_clock::now() + std::chrono::seconds(5));
    auto stub = metrics::MetricService::NewStub(channel);
    double start = now_ms();
    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(3));
    auto stream = stub->Tail(&context);

    int read = 0;
    auto read_all = [&] {
        metrics::Sample sample;
        while (stream->Read(&sample)) read++;
    };
    std::thread reader;
    if (second_thread) reader = std::thread(read_all);

    metrics::WatchRequest request;
    fill(&request, 16384);
    int written = 0;
    while (written < count && stream->Write(request)) written++;
    double wrote = now_ms() - start;
    stream->WritesDone();
    if (second_thread) reader.join();
    else read_all();
    grpc::Status status = stream->Finish();
    printf("client: %4d writes returned true, over at %4.0f ms; read %d messages; %s\n",
           written, wrote, read, status_text(status).c_str());
}
```

</details>

<details>
<summary>Code (flow_tail.sh)</summary>

```bash
#!/bin/bash
# Client and server of a Tail call both write COUNT messages of 16 KiB (16389 bytes
# with the prefix), five calls per setting.
#   unshare --user --map-root-user --net --mount bash flow_tail.sh
. ./office.sh
. ./grpclab.sh
for setting in "255 after" "256 after" "256 thread"; do
    set -- $setting
    echo "COUNT $1, the client reads: $2"
    for i in 1 2 3 4 5; do
        serve flow_tail_server.log 50051 ./flow_tail_server 0.0.0.0:50051 $1
        on_laptop ./flow_tail_client 198.51.100.10:50051 $1 $2
        sleep 0.1                             # the handler sees the end 10 ms later
        stop_server
        cat flow_tail_server.log
    done
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh flow_tail_server.cpp flow_tail_client.cpp
unshare --user --map-root-user --net --mount bash flow_tail.sh
# -> COUNT 255, the client reads: after
# -> client:  255 writes returned true, over at  148 ms; read 255 messages; OK
# -> server:  255 writes returned true, over at  186 ms; read 255 messages
# -> client:  255 writes returned true, over at  147 ms; read 255 messages; OK
# -> server:  255 writes returned true, over at  167 ms; read 255 messages
# -> client:  255 writes returned true, over at  166 ms; read 255 messages; OK
# -> server:  255 writes returned true, over at  147 ms; read 255 messages
# -> client:  255 writes returned true, over at  166 ms; read 255 messages; OK
# -> server:  255 writes returned true, over at  166 ms; read 255 messages
# -> client:  255 writes returned true, over at  148 ms; read 255 messages; OK
# -> server:  255 writes returned true, over at  203 ms; read 255 messages
# -> COUNT 256, the client reads: after
# -> client:  255 writes returned true, over at 3003 ms; read 0 messages; DEADLINE_EXCEEDED: Deadline Exceeded
# -> server:  255 writes returned true, over at 3003 ms; read 0 messages
# -> client:  255 writes returned true, over at 3002 ms; read 0 messages; DEADLINE_EXCEEDED: Deadline Exceeded
# -> server:  255 writes returned true, over at 3002 ms; read 0 messages
# -> client:  255 writes returned true, over at 3002 ms; read 0 messages; DEADLINE_EXCEEDED: Deadline Exceeded
# -> server:  255 writes returned true, over at 3001 ms; read 0 messages
# -> client:  255 writes returned true, over at 3002 ms; read 0 messages; DEADLINE_EXCEEDED: Deadline Exceeded
# -> server:  255 writes returned true, over at 3002 ms; read 0 messages
# -> client:  255 writes returned true, over at 3003 ms; read 0 messages; DEADLINE_EXCEEDED: Deadline Exceeded
# -> server:  255 writes returned true, over at 3003 ms; read 0 messages
# -> COUNT 256, the client reads: thread
# -> client:  256 writes returned true, over at  224 ms; read 256 messages; OK
# -> server:  256 writes returned true, over at  166 ms; read 256 messages
# -> client:  256 writes returned true, over at  224 ms; read 256 messages; OK
# -> server:  256 writes returned true, over at  167 ms; read 256 messages
# -> client:  256 writes returned true, over at  206 ms; read 256 messages; OK
# -> server:  256 writes returned true, over at  148 ms; read 256 messages
# -> client:  256 writes returned true, over at  207 ms; read 256 messages; OK
# -> server:  256 writes returned true, over at  149 ms; read 256 messages
# -> client:  256 writes returned true, over at  204 ms; read 256 messages; OK
# -> server:  256 writes returned true, over at  147 ms; read 256 messages
```

</details>

Với 255 message mỗi bên, mọi thứ vừa cửa sổ và lời gọi xong trong khoảng 0.2 giây. Thêm một message nữa, lời gọi đứng yên tới hết deadline ở cả năm lần. Mỗi bên chờ bên kia đọc, mà không bên nào đọc. Status `DEADLINE_EXCEEDED` không nói gì về nguyên nhân này.

Cách sửa là đọc trong một thread khác. Một thread được gọi `Read` trong lúc thread kia gọi `Write` trên cùng lời gọi ([sync_stream.h dòng 110-111](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/support/sync_stream.h#L110-L111)). Chỉ client làm vậy cũng đủ: server ghi xong thì quay sang đọc. Với cửa sổ mặc định, lỗi này khó thấy hơn, vì cửa sổ có thể tăng kịp lúc. Chương trình chạy đúng với ít dữ liệu, rồi đứng khi dữ liệu nhiều hơn.

## 5. Status và lỗi

Mỗi lời gọi kết thúc bằng một status, gồm một mã và một câu mô tả. Mã do handler trả về, hoặc do thư viện ở một trong hai bên tự đặt. Muốn xử lý lỗi đúng, chương trình cần biết mã nào do ai đặt, và trong trường hợp nào.

### 5.1. Mã status

gRPC định nghĩa 17 mã ([statuscodes.md dòng 6-24](https://github.com/grpc/grpc/blob/v1.86.1/doc/statuscodes.md?plain=1#L6-L24)). Thư viện cũng tự đặt một số mã, và cột cuối ghi các trường hợp chính ([dòng 43-74](https://github.com/grpc/grpc/blob/v1.86.1/doc/statuscodes.md?plain=1#L43-L74)). Hai bảng ở mục 5.2 ghi các mã mà client suy ra từ mã HTTP và từ RST_STREAM.

<div align="center">

| Mã | Số | Ý nghĩa | Thư viện tự đặt khi |
|:---|---:|:---|:---|
| `OK` | 0 | Thành công | Không, do handler trả về |
| `CANCELLED` | 1 | Lời gọi bị hủy, thường do bên gọi | Client hủy lời gọi (mục 6.3), hay server đang dừng (mục 7.6) |
| `UNKNOWN` | 2 | Lỗi không rõ loại | Handler ném exception (mục 4.1), hay response không có `grpc-status` |
| `INVALID_ARGUMENT` | 3 | Tham số sai, dù hệ thống ở trạng thái nào | Không bao giờ |
| `DEADLINE_EXCEEDED` | 4 | Hết deadline trước khi có kết quả | Hết deadline (mục 6.2) |
| `NOT_FOUND` | 5 | Không có thứ được hỏi | Không bao giờ |
| `ALREADY_EXISTS` | 6 | Thứ cần tạo đã có sẵn | Không bao giờ |
| `PERMISSION_DENIED` | 7 | Biết bên gọi là ai, nhưng không cho phép | Response có mã HTTP 403 |
| `RESOURCE_EXHAUSTED` | 8 | Hết một tài nguyên, như hạn mức hay ổ đĩa | Message hay metadata vượt giới hạn |
| `FAILED_PRECONDITION` | 9 | Hệ thống chưa ở trạng thái cần thiết | Không bao giờ |
| `ABORTED` | 10 | Xung đột với một thao tác chạy cùng lúc | Không bao giờ |
| `OUT_OF_RANGE` | 11 | Ra ngoài phạm vi hiện có, như đọc quá cuối file | Không bao giờ |
| `UNIMPLEMENTED` | 12 | Server không có method này | Không tìm thấy method, và vài ca ở mục 5.2 |
| `INTERNAL` | 13 | Một quy tắc bên trong bị vi phạm | Byte sai đặc tả, hay message không đọc được |
| `UNAVAILABLE` | 14 | Tạm thời không phục vụ được | Không nối được tới server, hay kết nối đứt |
| `DATA_LOSS` | 15 | Dữ liệu mất hay hỏng, không khôi phục được | Không bao giờ |
| `UNAUTHENTICATED` | 16 | Thiếu thông tin xác thực hợp lệ | Thông tin xác thực hỏng, hay response có mã HTTP 401 |

</div>

Bảy mã có ô cuối là "Không bao giờ" chỉ có thể đến từ ứng dụng. Chiều ngược lại thì không đúng: handler cũng trả được `UNAVAILABLE` hay `INTERNAL`, và client không phân biệt được chúng với mã do thư viện đặt ([dòng 32-37](https://github.com/grpc/grpc/blob/v1.86.1/doc/statuscodes.md?plain=1#L32-L37)). Ba mã dễ chọn nhầm khi viết handler khác nhau ở việc client nên làm gì tiếp ([dòng 17](https://github.com/grpc/grpc/blob/v1.86.1/doc/statuscodes.md?plain=1#L17)):

- **`UNAVAILABLE`**: client thử lại đúng lời gọi đó sau một lúc.
- **`ABORTED`**: client làm lại từ một bước trước đó, ví dụ đọc lại giá trị rồi mới ghi.
- **`FAILED_PRECONDITION`**: client không nên thử lại cho tới khi có người sửa trạng thái của hệ thống.

Hai điều cần nhớ khi định thử lại. `DEADLINE_EXCEEDED` không có nghĩa là việc chưa làm: server có thể đã làm xong mà câu trả lời tới trễ ([dòng 12](https://github.com/grpc/grpc/blob/v1.86.1/doc/statuscodes.md?plain=1#L12)). Và không có danh sách mã cố định nào được thử lại cho mọi ứng dụng, vì cùng một mã có thể đến từ nhiều nguyên nhân ([dòng 76](https://github.com/grpc/grpc/blob/v1.86.1/doc/statuscodes.md?plain=1#L76)).

### 5.2. Status khi thiếu grpc-status

Client vẫn trả về một status khi response không có `grpc-status`. Đặc tả đòi nó tự tạo ra status đó ([PROTOCOL-HTTP2.md dòng 122](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L122)). Client C++ suy ra status từ thứ nó thấy được: mã HTTP, mã của RST_STREAM, hay lỗi của kết nối. Trong thực tế, thứ gửi các response này thường là một proxy, hay một server không nói gRPC.

Server viết tay dưới đây chọn cách trả lời theo tên trong request. Script gọi nó bằng client C++ cho mọi ca trong một nhóm, trên cùng một channel:

<details>
<summary>Code (bad_answers.py)</summary>

```python
# A hand-written gRPC server that breaks one rule per answer. The metric name in the
# request selects the case. Needs h2grpc.py.
#   python3 bad_answers.py PORT          serve until SIGTERM; one line per call goes to
#                                        stdout: connection, case, what was sent
#   python3 bad_answers.py names GROUP   the cases of a group, one per line
#   python3 bad_answers.py merge RUNS    stdin: the lines of the server, each followed by
#                                        a tab and the client's line; prints every
#                                        different result with its number of runs
import collections
import socket
import struct
import sys
import h2grpc

SAMPLE = bytes.fromhex(                       # the 41 bytes of the sample cpu_temp
    '0a086370755f74656d70 1080a0fdd3aa34 1a0b0a04686f73741203776562 2003 290000000000c04440')
MESSAGE = h2grpc.message(SAMPLE)
TYPE = ('content-type', 'application/grpc')
HTML = ('content-type', 'text/html')
OK = [(':status', '200'), TYPE]
END = [('grpc-status', '0')]

# An answer is a list: a list of fields is a HEADERS frame, bytes are a DATA frame,
# a number is a RST_STREAM frame with this code, last(...) adds END_STREAM. FIN and
# RESET close the TCP connection.
FIN, RESET = 'FIN', 'RESET'

def last(item):
    return (item,)

def full(headers=OK, body=MESSAGE, trailers=END):
    return [headers, body, last(trailers)]

def only(*fields):                            # Trailers-Only
    return [last(OK + list(fields))]

GROUPS = {
    'http': {
        'correct answer': full(),
        'content-type text/html': full([(':status', '200'), HTML]),
        'no content-type': full([(':status', '200')]),
        '200, no grpc-status': only(),
        '200, message, no trailers': [OK, last(MESSAGE)],
        '200, message, trailer x-a': full(trailers=[('x-a', 'b')]),
        '200, an HTML page': [[(':status', '200'), HTML], last(b'<html>Log in</html>')],
        '503, an HTML page': [[(':status', '503'), HTML], last(b'<html>Busy</html>')],
        '503 with grpc-status 5': [last([(':status', '503'), ('grpc-status', '5')])],
    },
    'rst': {'code %d' % code: [code] for code in range(14)},
    'message': {
        'status 0, no message': [OK, last(END)],
        'two messages': full(body=MESSAGE * 2),
        'message cut off': full(body=MESSAGE[:-5]),
        'no Protobuf': full(body=h2grpc.message(b'\x0a\xff')),
        'flag 1, no grpc-encoding': full(body=h2grpc.message(SAMPLE, flag=1)),
        'flag 2': full(body=h2grpc.message(SAMPLE, flag=2)),
        'prefix says 4194305': full(body=b'\0' + h2grpc.u32(4194305) + SAMPLE),
        'message and status 5': full(trailers=[('grpc-status', '5')]),
    },
    'status': {
        'status 99': only(('grpc-status', '99')),
        'status abc': only(('grpc-status', 'abc')),
        'status empty': only(('grpc-status', '')),
        'encoded %': only(('grpc-status', '8'), ('grpc-message', '100%25 load')),
        'bare %': only(('grpc-status', '8'), ('grpc-message', '100% load')),
        '%zz': only(('grpc-status', '8'), ('grpc-message', '%zz')),
        'raw UTF-8': only(('grpc-status', '8'), ('grpc-message', 'qu\xc3\xa1 t\xe1\xba\xa3i')),
    },
    'connection': {
        'FIN, no answer': [FIN],
        'FIN after HEADERS': [OK, FIN],
        'TCP RST, no answer': [RESET],
        'trailers, no END_STREAM': [OK, MESSAGE, END],
        'correct answer': full(),
    },
}
for code in (400, 401, 403, 404, 429, 500, 502, 503, 504):
    GROUPS['http'][str(code)] = [last([(':status', str(code)), HTML])]
GROUPS['rst'].update({
    'code 8 after a message': [OK, MESSAGE, 8],
    'code 0 after a message': [OK, MESSAGE, 0],
    'code 0 after the trailers': full() + [0],
    'code 8 after the trailers': full() + [8],
})
CASES = {name: answer for group in GROUPS.values() for name, answer in group.items()}

def build(sid, answer):                       # -> the frames as bytes, the same in words
    raw, words = b'', []
    for item in answer:
        end = isinstance(item, tuple)
        if end:
            item = item[0]
        if isinstance(item, str):
            words.append(item)
        elif isinstance(item, int):
            raw += h2grpc.rst_stream(sid, item)
            words.append('RST_STREAM ' + h2grpc.error_name(item))
        elif isinstance(item, bytes):
            raw += h2grpc.data(sid, item, end)
            words.append('DATA' + ' END_STREAM' * end)
        else:
            raw += h2grpc.headers(sid, item, end)
            text = ['HEADERS'] + [v for n, v in item if n == ':status']
            text += ['%s=%s' % (n, h2grpc.quote(v)) for n, v in item if n.startswith('grpc-')]
            words.append(' '.join(text) + ' END_STREAM' * end)
    return raw, ', '.join(words)

def serve(c, number):                         # one connection
    line = None                               # printed when the call is over
    c.send(h2grpc.settings())
    while c.end == 'open':
        for f in c.read(until=lambda f: True):
            if f.name == 'SETTINGS' and not f.flags & 1:
                c.send(h2grpc.settings(ack=True))
            if f.name == 'PING' and not f.flags & 1:
                c.send(h2grpc.ping(f.payload, ack=True))
            if f.name == 'RST_STREAM':
                line += ' <- RST_STREAM ' + h2grpc.error_name(f.code)
            if f.name == 'DATA':              # the whole request
                if line:
                    print(line, flush=True)
                name = f.content[7:].decode()
                raw, words = build(f.sid, CASES[name])
                line = '%d\t%s\t%s' % (number, name, words)
                c.send(raw)
                if CASES[name][-1] == RESET:  # close() then sends RST
                    c.sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))
                if CASES[name][-1] in (FIN, RESET):
                    c.end = 'closed'
    print(line, flush=True)
    c.sock.close()

def merge(runs):
    counts = collections.Counter()
    for line in sys.stdin.buffer:
        *left, right = line.decode('ascii', 'backslashreplace').rstrip().split('\t')
        ms, text = right.split(' ms  ')
        if float(ms) > 1000:
            text += '  (after %.0f s)' % (float(ms) / 1000)
        counts[tuple(left + [text])] += 1
    for (number, name, sent, text), n in counts.items():
        times = '%d of %d  ' % (n, runs) if runs > 1 else ''
        sent, *reply = sent.split(' <- ')     # what the client sent back
        print('%sconn %s  %-26s  %s' % (times, number, name, sent))
        for frame in reply:
            print('      the client sends ' + frame)
        print('      ' + text)

if sys.argv[1] == 'names':
    print('\n'.join(GROUPS[sys.argv[2]]))
elif sys.argv[1] == 'merge':
    merge(int(sys.argv[2]))
else:
    server = h2grpc.listen(int(sys.argv[1]))
    number = 0
    while True:
        number += 1
        serve(h2grpc.accept(server), number)
```

</details>

<details>
<summary>Code (bad_answers.sh)</summary>

```bash
#!/bin/bash
# The C++ client on the laptop asks bad_answers.py on web for every case of a group,
# all on one channel. Under each case: what the server sent, then the client's line.
# Needs ./client, bad_answers.py, h2grpc.py, office.sh and grpclab.sh.
#   unshare --user --map-root-user --net --mount bash bad_answers.sh GROUP RUNS
. ./office.sh
. ./grpclab.sh
mapfile -t cases < <(python3 bad_answers.py names "$1")
for run in $(seq "$2"); do
    serve bad_answers.log 50051 python3 bad_answers.py 50051
    on_laptop ./client 198.51.100.10:50051 latest "${cases[@]}" > bad_client.log 2> bad_client.err
    sleep 0.2                                 # the last line of the server
    stop_server
    paste bad_answers.log bad_client.log
done | python3 bad_answers.py merge "$2"
if grep -q 'Error parsing' bad_client.err; then
    echo 'the log of the client:'
    grep -oE 'Error parsing.*' bad_client.err
fi
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash bad_answers.sh http 1
# -> conn 1  correct answer              HEADERS 200, DATA, HEADERS grpc-status=0 END_STREAM
# ->       cpu_temp time_ms=1798156800000 gauge=41.5
# -> conn 1  content-type text/html      HEADERS 200, DATA, HEADERS grpc-status=0 END_STREAM
# ->       cpu_temp time_ms=1798156800000 gauge=41.5
# -> conn 1  no content-type             HEADERS 200, DATA, HEADERS grpc-status=0 END_STREAM
# ->       cpu_temp time_ms=1798156800000 gauge=41.5
# -> conn 1  200, no grpc-status         HEADERS 200 END_STREAM
# ->       UNKNOWN: No status received
# -> conn 1  200, message, no trailers   HEADERS 200, DATA END_STREAM
# ->       UNKNOWN: Stream removed (Data frame with END_STREAM flag received)
# -> conn 1  200, message, trailer x-a   HEADERS 200, DATA, HEADERS END_STREAM
# ->       UNKNOWN: No status received
# -> conn 1  200, an HTML page           HEADERS 200, DATA END_STREAM
# ->       UNKNOWN: Stream removed (Data frame with END_STREAM flag received)
# -> conn 1  503, an HTML page           HEADERS 503, DATA END_STREAM
# ->       UNAVAILABLE: Received http2 header with status: 503
# -> conn 1  503 with grpc-status 5      HEADERS 503 grpc-status=5 END_STREAM
# ->       NOT_FOUND:
# -> conn 1  400                         HEADERS 400 END_STREAM
# ->       INTERNAL: Received http2 header with status: 400
# -> conn 1  401                         HEADERS 401 END_STREAM
# ->       UNAUTHENTICATED: Received http2 header with status: 401
# -> conn 1  403                         HEADERS 403 END_STREAM
# ->       PERMISSION_DENIED: Received http2 header with status: 403
# -> conn 1  404                         HEADERS 404 END_STREAM
# ->       UNIMPLEMENTED: Received http2 header with status: 404
# -> conn 1  429                         HEADERS 429 END_STREAM
# ->       UNAVAILABLE: Received http2 header with status: 429
# -> conn 1  500                         HEADERS 500 END_STREAM
# ->       UNKNOWN: Received http2 header with status: 500
# -> conn 1  502                         HEADERS 502 END_STREAM
# ->       UNAVAILABLE: Received http2 header with status: 502
# -> conn 1  503                         HEADERS 503 END_STREAM
# ->       UNAVAILABLE: Received http2 header with status: 503
# -> conn 1  504                         HEADERS 504 END_STREAM
# ->       UNAVAILABLE: Received http2 header with status: 504
```

</details>

Mỗi ca có hai dòng: thứ server gửi, rồi kết quả ở client. Số sau `conn` là số thứ tự của kết nối TCP mà server nhận.

**Mã HTTP.** Khi `:status` khác 200 và không có `grpc-status`, client đổi mã HTTP thành status theo bảng của đặc tả ([http-grpc-status-mapping.md dòng 14-24](https://github.com/grpc/grpc/blob/v1.86.1/doc/http-grpc-status-mapping.md?plain=1#L14-L24)). Câu mô tả chỉ có con số, còn nội dung trang lỗi bị bỏ:

<div align="center">

| Mã HTTP | Status |
|:---|:---|
| 400 | `INTERNAL` |
| 401 | `UNAUTHENTICATED` |
| 403 | `PERMISSION_DENIED` |
| 404 | `UNIMPLEMENTED` |
| 429, 502, 503, 504 | `UNAVAILABLE` |
| Mã khác, như 500 | `UNKNOWN` |

</div>

Ba ca khác đáng nhớ của nhóm này:

- Có `grpc-status` thì mã HTTP bị bỏ qua: 503 với `grpc-status: 5` cho `NOT_FOUND` ([http_client_filter.cc dòng 65-74](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/filters/http/client/http_client_filter.cc#L65-L74)).
- Mã 200 mà thiếu `grpc-status` cho `UNKNOWN` với câu `No status received` ([filter_stack_call.cc dòng 471-473](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/surface/filter_stack_call.cc#L471-L473)).
- Một trang HTML với mã 200, như trang đăng nhập của một proxy, cho `UNKNOWN` với câu `Stream removed (Data frame with END_STREAM flag received)`. Client C++ không kiểm tra `content-type`, nên câu này không nhắc gì tới HTML. Dấu hiệu duy nhất là stream kết thúc bằng DATA thay vì trailer.

**Mã của RST_STREAM.** Nhóm thứ hai kết thúc stream bằng RST_STREAM:

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash bad_answers.sh rst 1
# -> conn 1  code 0                      RST_STREAM NO_ERROR
# ->       INTERNAL: Stream removed (RST_STREAM (Received RST_STREAM with error code 0))
# -> conn 1  code 1                      RST_STREAM PROTOCOL_ERROR
# ->       INTERNAL: Stream removed (RST_STREAM (Received RST_STREAM with error code 1))
# -> conn 1  code 2                      RST_STREAM INTERNAL_ERROR
# ->       INTERNAL: Stream removed (RST_STREAM (Received RST_STREAM with error code 2))
# -> conn 1  code 3                      RST_STREAM FLOW_CONTROL_ERROR
# ->       INTERNAL: Stream removed (RST_STREAM (Received RST_STREAM with error code 3))
# -> conn 1  code 4                      RST_STREAM SETTINGS_TIMEOUT
# ->       INTERNAL: Stream removed (RST_STREAM (Received RST_STREAM with error code 4))
# -> conn 1  code 5                      RST_STREAM STREAM_CLOSED
# ->       INTERNAL: Stream removed (RST_STREAM (Received RST_STREAM with error code 5))
# -> conn 1  code 6                      RST_STREAM FRAME_SIZE_ERROR
# ->       INTERNAL: Stream removed (RST_STREAM (Received RST_STREAM with error code 6))
# -> conn 1  code 7                      RST_STREAM REFUSED_STREAM
# ->       UNAVAILABLE: Stream removed (RST_STREAM (Received RST_STREAM with error code 7))
# -> conn 1  code 8                      RST_STREAM CANCEL
# ->       CANCELLED: Stream removed (RST_STREAM (Received RST_STREAM with error code 8))
# -> conn 1  code 9                      RST_STREAM COMPRESSION_ERROR
# ->       INTERNAL: Stream removed (RST_STREAM (Received RST_STREAM with error code 9))
# -> conn 1  code 10                     RST_STREAM CONNECT_ERROR
# ->       INTERNAL: Stream removed (RST_STREAM (Received RST_STREAM with error code 10))
# -> conn 1  code 11                     RST_STREAM ENHANCE_YOUR_CALM
# ->       RESOURCE_EXHAUSTED: Stream removed (RST_STREAM (Received RST_STREAM with error code 11))
# -> conn 1  code 12                     RST_STREAM INADEQUATE_SECURITY
# ->       PERMISSION_DENIED: Stream removed (RST_STREAM (Received RST_STREAM with error code 12))
# -> conn 1  code 13                     RST_STREAM HTTP_1_1_REQUIRED
# ->       INTERNAL: Stream removed (RST_STREAM (Received RST_STREAM with error code 13))
# -> conn 1  code 8 after a message      HEADERS 200, DATA, RST_STREAM CANCEL
# ->       CANCELLED: Stream removed (RST_STREAM (Received RST_STREAM with error code 8))
# -> conn 1  code 0 after a message      HEADERS 200, DATA, RST_STREAM NO_ERROR
# ->       INTERNAL: Stream removed (RST_STREAM (Received RST_STREAM with error code 0))
# -> conn 1  code 0 after the trailers   HEADERS 200, DATA, HEADERS grpc-status=0 END_STREAM, RST_STREAM NO_ERROR
# ->       cpu_temp time_ms=1798156800000 gauge=41.5
# -> conn 1  code 8 after the trailers   HEADERS 200, DATA, HEADERS grpc-status=0 END_STREAM, RST_STREAM CANCEL
# ->       cpu_temp time_ms=1798156800000 gauge=41.5
```

</details>

<div align="center">

| Mã của RST_STREAM | Status |
|:---|:---|
| `REFUSED_STREAM` (7) | `UNAVAILABLE` |
| `CANCEL` (8) | `CANCELLED`, hay `DEADLINE_EXCEEDED` nếu deadline đã qua |
| `ENHANCE_YOUR_CALM` (11) | `RESOURCE_EXHAUSTED` |
| `INADEQUATE_SECURITY` (12) | `PERMISSION_DENIED` |
| Các mã khác, kể cả `NO_ERROR` (0) | `INTERNAL` |

</div>

Đây là bảng đổi mã của C-core ([status_conversion.cc dòng 30-38](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/transport/status_conversion.cc#L30-L38), [http2_status.h dòng 61-75](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/http2_status.h#L61-L75)). RST_STREAM tới sau trailer thì không đổi được gì, vì status đã có. RST_STREAM tới sau message nhưng trước trailer thì làm mất cả message, dù message đã tới đủ. Thư viện không gửi lại lời gọi nào ở đây, kể cả với `REFUSED_STREAM` (mục 7.7).

**Message không khớp với lời gọi.** Nhóm thứ ba trả `grpc-status: 0` nhưng message sai. Script thứ hai in trace của client trong ca có hai message:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Why the C++ client waits when a unary answer has two messages: the state of the
# stream, from the client's own trace, each time it checks whether the call is over.
# Needs ./client, bad_answers.py and h2grpc.py.
#   unshare --user --map-root-user --net bash two_messages.sh
set -eu
ip link set lo up
python3 bad_answers.py 50051 > bad_answers.log &
server=$!
until ss -ltnH 'sport = :50051' | grep -q .; do sleep 0.05; done
for name in 'correct answer' 'two messages'; do
    echo "$name:"
    GRPC_VERBOSITY=debug GRPC_TRACE=http ./client 127.0.0.1:50051 latest "$name" 2>&1 |
        grep -E 'maybe_complete_recv_trailing.*read_closed=true| CANCEL:.*on_complete| ms  ' |
        sed -E 's/^I.*(read_closed=true write_closed=true) (.*)/  \1, bytes not read: \2/
                s/^I.*(CANCEL:[^;]*);.*/  \1/'
done
kill $server
wait $server || true
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash bad_answers.sh message 1
# -> conn 1  status 0, no message        HEADERS 200, HEADERS grpc-status=0 END_STREAM
# ->       UNIMPLEMENTED: No message returned for unary request
# -> conn 1  two messages                HEADERS 200, DATA, HEADERS grpc-status=0 END_STREAM
# ->       DEADLINE_EXCEEDED: Stream removed (Deadline Exceeded)  (after 5 s)
# -> conn 1  message cut off             HEADERS 200, DATA, HEADERS grpc-status=0 END_STREAM
# ->       UNIMPLEMENTED: No message returned for unary request
# -> conn 1  no Protobuf                 HEADERS 200, DATA, HEADERS grpc-status=0 END_STREAM
# ->       UNIMPLEMENTED: No message returned for unary request
# -> conn 1  flag 1, no grpc-encoding    HEADERS 200, DATA, HEADERS grpc-status=0 END_STREAM
# ->       INTERNAL: Compression bit set but no encoding configured
# -> conn 1  flag 2                      HEADERS 200, DATA, HEADERS grpc-status=0 END_STREAM
# ->       UNIMPLEMENTED: No message returned for unary request
# -> conn 1  prefix says 4194305         HEADERS 200, DATA, HEADERS grpc-status=0 END_STREAM
# ->       the client sends RST_STREAM ENHANCE_YOUR_CALM
# ->       RESOURCE_EXHAUSTED: Stream removed (CLIENT: Received message larger than max (4194305 vs. 4194304))
# -> conn 1  message and status 5        HEADERS 200, DATA, HEADERS grpc-status=5 END_STREAM
# ->       NOT_FOUND:
unshare --user --map-root-user --net bash two_messages.sh
# -> correct answer:
# ->   read_closed=true write_closed=true, bytes not read: 0
# ->     1.5 ms  cpu_temp time_ms=1798156800000 gauge=41.5
# -> two messages:
# ->   read_closed=true write_closed=true, bytes not read: 46
# ->   CANCEL:DEADLINE_EXCEEDED:Deadline Exceeded
# ->   read_closed=true write_closed=true, bytes not read: 46
# ->   read_closed=true write_closed=true, bytes not read: 0
# ->  5002.1 ms  DEADLINE_EXCEEDED: Stream removed (Deadline Exceeded)
```

</details>

- Bốn lỗi khác nhau cho cùng một kết quả `UNIMPLEMENTED: No message returned for unary request`: không có message, message bị cắt, nội dung không phải Protobuf, và cờ nén 2. Lớp C++ chỉ thấy "status là `OK` mà không có message", rồi đặt mã này ([client_unary_call.h dòng 89-91](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/impl/client_unary_call.h#L89-L91)). Ở đây nó không có nghĩa là server thiếu method.
- **Hai message trong response unary làm client chờ tới hết deadline**, dù `grpc-status: 0` tới ngay. Nguyên nhân giống ca `Finish()` ở mục 4.1: client chỉ đọc một message, nên 46 byte của message thứ hai nằm lại trong buffer và giữ status lại.
- Status khác `OK` thắng message: ca cuối cho `NOT_FOUND`, còn message bị bỏ.

**Giá trị của `grpc-status` và `grpc-message`.** Nhóm thứ tư gửi các giá trị lạ:

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash bad_answers.sh status 1
# -> conn 1  status 99                   HEADERS 200 grpc-status=99 END_STREAM
# ->       UNKNOWN:
# -> conn 1  status abc                  HEADERS 200 grpc-status=abc END_STREAM
# ->       the client sends RST_STREAM INTERNAL_ERROR
# ->       INTERNAL: Stream removed (Error parsing 'grpc-status' metadata)
# -> conn 1  status empty                HEADERS 200 grpc-status="" END_STREAM
# ->       the client sends RST_STREAM INTERNAL_ERROR
# ->       INTERNAL: Stream removed (Error parsing 'grpc-status' metadata)
# -> conn 1  encoded %                   HEADERS 200 grpc-status=8 grpc-message="100%25 load" END_STREAM
# ->       RESOURCE_EXHAUSTED: 100% load
# -> conn 1  bare %                      HEADERS 200 grpc-status=8 grpc-message="100% load" END_STREAM
# ->       RESOURCE_EXHAUSTED: 100% load
# -> conn 1  %zz                         HEADERS 200 grpc-status=8 grpc-message=%zz END_STREAM
# ->       RESOURCE_EXHAUSTED: %zz
# -> conn 1  raw UTF-8                   HEADERS 200 grpc-status=8 grpc-message="qu\xc3\xa1 t\xe1\xba\xa3i" END_STREAM
# ->       RESOURCE_EXHAUSTED: qu\xc3\xa1 t\xe1\xba\xa3i
# -> the log of the client:
# -> Error parsing 'grpc-status' metadata: not an integer
# -> Error parsing 'grpc-status' metadata: not an integer
```

</details>

Số ngoài 17 mã thành `UNKNOWN`. Giá trị không phải số làm cả lời gọi hỏng với `INTERNAL`. Với `grpc-message`, client chấp nhận cả giá trị sai: dấu `%` không theo sau bởi hai chữ số hex được giữ nguyên, và byte UTF-8 chưa mã hóa cũng đi qua. Script in các byte đó thành `\x..`, client thì in đúng chuỗi gốc.

**Kết nối đứt.** Nhóm cuối đóng kết nối ở các thời điểm khác nhau, chạy năm lần:

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash bad_answers.sh connection 5
# -> 5 of 5  conn 1  FIN, no answer              FIN
# ->       UNAVAILABLE: Stream removed (Socket closed)
# -> 5 of 5  conn 2  FIN after HEADERS           HEADERS 200, FIN
# ->       UNAVAILABLE: Stream removed (Socket closed)
# -> 5 of 5  conn 3  TCP RST, no answer          RESET
# ->       UNAVAILABLE: Stream removed (recvmsg:Connection reset by peer (104))
# -> 5 of 5  conn 4  trailers, no END_STREAM     HEADERS 200, DATA, HEADERS grpc-status=0
# ->       the client sends RST_STREAM INTERNAL_ERROR
# ->       UNKNOWN: Stream removed (Failed parsing HTTP/2 (Trailing metadata frame received without an end-o-stream))
# -> 5 of 5  conn 5  correct answer              HEADERS 200, DATA, HEADERS grpc-status=0 END_STREAM
# ->       cpu_temp time_ms=1798156800000 gauge=41.5
```

</details>

FIN và RST của TCP đều cho `UNAVAILABLE`, chỉ câu mô tả là khác. Ca thứ tư gửi trailer mà quên END_STREAM. HTTP/2 coi response đó là sai ([RFC 9113 mục 8.1](https://www.rfc-editor.org/rfc/rfc9113#section-8.1)). Client C++ đóng cả kết nối ([parsing.cc dòng 884-887](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/parsing.cc#L884-L887)), và lời gọi nhận `UNKNOWN`. Sau mỗi ca, channel tự mở kết nối mới cho lời gọi tiếp theo, vì vậy số sau `conn` tăng dần.

**Port không nói HTTP/2.** Lab dưới đây cho client gọi tới một server HTTP/1.1, ở đây là server có sẵn trong Python:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The C++ client with the port of an HTTP/1.1 service: Python's file server on web.
# Needs ./client, ./capture, h2grpc.py, office.sh and grpclab.sh.
#   unshare --user --map-root-user --net --mount bash http1_peer.sh
. ./office.sh
. ./grpclab.sh
mkdir /run/empty
serve http1_peer.log 50052 python3 -m http.server 50052 --bind 198.51.100.10 --directory /run/empty
record 700 http1_peer.pcap
echo '$ ./client 198.51.100.10:50052 latest cpu_temp cpu_temp'
on_laptop ./client 198.51.100.10:50052 latest cpu_temp cpu_temp 2> /dev/null |
    fold -s -w 100
wait $capture
stop_server
echo 'the first bytes that web sent on each connection:'
python3 - <<'END'
import h2grpc
seen = set()
for s in h2grpc.read_pcap('http1_peer.pcap'):
    if h2grpc.NAMES[s.src] == 'web' and s.payload and s.conn not in seen:
        seen.add(s.conn)
        print('%6.1f ms  connection %d: %s' % (s.ms, s.conn, h2grpc.quote(s.payload[:60])))
END
echo 'the log of the HTTP/1.1 server:'
sed -E 's/^.*\] //' http1_peer.log
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash http1_peer.sh
# -> $ ./client 198.51.100.10:50052 latest cpu_temp cpu_temp
# ->    42.4 ms  UNAVAILABLE: failed to connect to all addresses; last error: UNAVAILABLE:
# -> ipv4:198.51.100.10:50052: Failed parsing HTTP/2 (Expected SETTINGS frame as the first frame, got
# -> frame type 79)
# ->     0.1 ms  UNAVAILABLE: failed to connect to all addresses; last error: UNAVAILABLE:
# -> ipv4:198.51.100.10:50052: Failed parsing HTTP/2 (Expected SETTINGS frame as the first frame, got
# -> frame type 79)
# -> the first bytes that web sent on each connection:
# ->   41.2 ms  connection 1: "<!DOCTYPE HTML PUBLIC \x22-//W3C//DTD HTML 4.01//EN\x22\x0a        \x22h"
# -> the log of the HTTP/1.1 server:
# -> code 505, message Invalid HTTP version (2.0)
# -> "PRI * HTTP/2.0" 505 -
```

</details>

Client đọc các byte đầu tiên như header của một frame, trong đó byte thứ tư là loại frame. Trong `<!DOCTYPE`, byte thứ tư là chữ `O`, có mã 79, nên câu lỗi có `got frame type 79`. Nếu server trả lời bằng `HTTP/1.1 400`, như nginx ở lab sau, thì byte thứ tư là chữ `P`, có mã 80. Khi đó câu lỗi có thêm `Trying to connect an http1.x server`. Lời gọi thứ hai thất bại sau 0.1 ms mà không mở kết nối nào, vì channel đang chờ trước khi thử lại (mục 7.4).

**nginx đứng giữa.** Proxy phải chuyển tiếp được cả trailer. nginx làm việc này bằng chỉ thị `grpc_pass`. Lab dưới đây đặt nginx trước server, rồi gây ra các lỗi thường gặp. nginx được build bằng script ở [mục 2.3 của http.md](../../http/http.md#23-môi-trường-lab):

<details>
<summary>Code (proxy.conf)</summary>

```bash
# nginx in front of the metrics server, without TLS. Used by proxy.sh.
daemon off;
pid /run/nginx/nginx.pid;
events {}
http {
    access_log off;
    server {
        listen 8080;
        http2 on;
        client_max_body_size 1k;
        location /metrics.MetricService/ {
            grpc_pass grpc://127.0.0.1:50051;
        }
    }
    server {                                  # nobody has added the service here
        listen 8081;
        http2 on;
        location /other.Service/ {
            grpc_pass grpc://127.0.0.1:50051;
        }
    }
    server {
        listen 8082;                          # http2 is off by default: HTTP/1.1 only
    }
}
```

</details>

<details>
<summary>Code (proxy.sh)</summary>

```bash
#!/bin/bash
# The C++ client behind nginx: each case prints the client's line and the frames
# that nginx sent for the call. Needs ./client, ./server, ./capture, ./nginx (built
# as in http.md section 2.3), proxy.conf, h2grpc.py, office.sh and grpclab.sh.
#   unshare --user --map-root-user --net --mount bash proxy.sh
. ./office.sh
. ./grpclab.sh
mkdir -p /run/nginx
# nginx runs as uid 1000 of a nested user namespace: started as root, it would
# switch its workers to the user nobody, which this lab does not map.
serve proxy_nginx.log 8080 unshare --user --map-user=1000 --map-group=1000 \
    ./nginx -p /run/nginx/ -c "$PWD/proxy.conf" -e /run/nginx/error.log
nginx=$server

try() {                                       # try LABEL PORT NAME
    n=$((n + 1))
    echo "$1:"
    record 500 "proxy_$n.pcap"
    on_laptop ./client "198.51.100.10:$2" latest "$3" 2> /dev/null | fold -s -w 100
    wait $capture
    python3 - "proxy_$n.pcap" <<'END' | fold -s -w 100
import sys
import h2grpc
for s in h2grpc.read_pcap(sys.argv[1]):
    if h2grpc.NAMES[s.src] != 'web':
        continue
    if s.payload[:5] == b'HTTP/':
        print('    nginx: %s ...' % h2grpc.quote(s.payload[:s.payload.index(b'\r')]))
    for f in s.frames:
        if f.sid and f.type == 0 and f.content[:1] == b'<':
            print('    nginx: DATA %s ...' % h2grpc.quote(f.content[:34]))
        elif f.sid and f.type == 1:
            fields = [x for x in f.fields if x[0] not in ('server', 'date')]
            words = ['%s=%s' % (name, h2grpc.quote(value)) for name, value in fields]
            print('    nginx: HEADERS ' + ' '.join(words))
        elif f.sid and f.type < 4:
            print('    nginx: %s %s' % (f.name, f.text))
END
}
n=0
serve proxy_server.log 50051 ./server 127.0.0.1:50051
try 'the server is up' 8080 cpu_temp
try 'the server answers with an error' 8080 fan_speed
try 'a request of more than 1024 bytes' 8080 "$(head -c 1100 /dev/zero | tr '\0' x)"
try 'no location for the service' 8081 cpu_temp
try 'a port with HTTP/1.1 only' 8082 cpu_temp
stop_server
try 'the server is down' 8080 cpu_temp
echo 'the error log of nginx:'
grep -oE '(connect\(\)|client intended|open\(\)).*' /run/nginx/error.log | cut -c 1-100
kill $nginx
wait $nginx
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash proxy.sh
# -> the server is up:
# ->    63.1 ms  cpu_temp time_ms=1798156800000 gauge=41.5
# ->     nginx: HEADERS :status=200 content-type=application/grpc grpc-accept-encoding="identity,
# -> deflate, gzip"
# ->     nginx: DATA message 41 bytes
# ->     nginx: HEADERS grpc-status=0
# -> the server answers with an error:
# ->    62.2 ms  NOT_FOUND: no sample named fan_speed
# ->     nginx: HEADERS :status=200 content-type=application/grpc content-length=0 grpc-status=5
# -> grpc-message="no sample named fan_speed"
# -> a request of more than 1024 bytes:
# ->    61.9 ms  UNKNOWN: Received http2 header with status: 413
# ->     nginx: HEADERS :status=413 content-type=text/html content-length=183
# ->     nginx: DATA "<html>\x0d\x0a<head><title>413 Request E" ...
# -> no location for the service:
# ->    61.7 ms  UNIMPLEMENTED: Received http2 header with status: 404
# ->     nginx: HEADERS :status=404 content-type=text/html content-length=153
# ->     nginx: DATA "<html>\x0d\x0a<head><title>404 Not Found" ...
# ->     nginx: RST_STREAM NO_ERROR
# -> a port with HTTP/1.1 only:
# ->    41.6 ms  UNAVAILABLE: failed to connect to all addresses; last error: INTERNAL:
# -> ipv4:198.51.100.10:8082: Failed parsing HTTP/2 (Expected SETTINGS frame as the first frame, got
# -> frame type 80) (Trying to connect an http1.x server (HTTP status 400))
# ->     nginx: "HTTP/1.1 400 Bad Request" ...
# -> the server is down:
# ->    62.0 ms  UNAVAILABLE: Received http2 header with status: 502
# ->     nginx: HEADERS :status=502 content-type=text/html content-length=157
# ->     nginx: DATA "<html>\x0d\x0a<head><title>502 Bad Gatew" ...
# -> the error log of nginx:
# -> client intended to send too large chunked body: 1108 bytes while sending request to upstream, client
# -> open() "/run/nginx/html/metrics.MetricService/Latest" failed (2: No such file or directory), client:
# -> connect() failed (111: Connection refused) while connecting to upstream, client: 203.0.113.2, server
```

</details>

<div align="center">

| Tình huống | nginx trả về | Client nhận |
|:---|:---|:---|
| Handler trả lỗi | 200 và `grpc-status` của server | Đúng status của server |
| Request lớn hơn giới hạn của nginx | 413 | `UNKNOWN` |
| Không có `location` cho service | 404 | `UNIMPLEMENTED` |
| Port chỉ bật HTTP/1.1 | `HTTP/1.1 400` | `UNAVAILABLE` |
| Server phía sau đã dừng | 502 | `UNAVAILABLE` |

</div>

Hai dòng hay gây hiểu nhầm:

- `UNIMPLEMENTED` có hai nguồn. Với câu `Received http2 header with status: 404`, proxy không biết service này. Với câu rỗng, chính server gRPC không có method.
- Giới hạn body mặc định của nginx là 1 MiB ([ngx_http_core_module.c dòng 3857-3858](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/ngx_http_core_module.c#L3857-L3858)), nhỏ hơn giới hạn 4 MiB của gRPC (mục 5.3). Message ở giữa hai mức này bị nginx chặn với 413, và client chỉ thấy `UNKNOWN`. Sửa bằng `client_max_body_size` trong cấu hình.

### 5.3. Giới hạn kích thước message

Mỗi bên từ chối message dài hơn 4 MiB mà nó nhận được. Chiều gửi thì không có giới hạn mặc định ([grpc_types.h dòng 178-179](https://github.com/grpc/grpc/blob/v1.86.1/include/grpc/impl/grpc_types.h#L178-L179)). Message vượt giới hạn làm lời gọi kết thúc với mã 8 (`RESOURCE_EXHAUSTED`). Lab dưới đây gửi và nhận các message có đúng số byte cần thử. Các handler in ra những gì chúng thấy:

<details>
<summary>Code (limit_common.h)</summary>

```cpp
// Shared by limit_server.cpp and limit_client.cpp: messages with an exact size,
// and the arguments receive=BYTES and send=BYTES. Needs the generated code of
// metric_service.proto.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <string>

#include "metric_service.grpc.pb.h"

// Grows the name until the serialized message has exactly size bytes.
template <typename Message>
void fill(Message* message, size_t size) {
    message->set_name(std::string(size, 'a'));
    size_t too_many = message->ByteSizeLong() - size;
    message->set_name(std::string(size - too_many, 'a'));
    if (message->ByteSizeLong() == size) return;
    fprintf(stderr, "no message of %zu bytes\n", size);
    exit(1);
}

// "send=1048576" with key "send" gives 1048576; an argument with another key gives 0.
inline int number_after(const std::string& argument, const std::string& key) {
    if (argument.rfind(key + "=", 0) != 0) return 0;
    return atoi(argument.c_str() + key.size() + 1);
}
```

</details>

<details>
<summary>Code (limit_server.cpp)</summary>

```cpp
// A server that tells what its handlers see of large messages. Latest answers
// with as many bytes as the name of the request says ("4194305"); a name that is
// no number gets a small answer. receive= and send= set the two limits, in bytes.
//   bash mkgrpc.sh limit_server.cpp
//   ./limit_server ADDRESS [receive=BYTES] [send=BYTES]
#include <grpcpp/grpcpp.h>

#include <algorithm>
#include <cstdio>

#include "limit_common.h"

class limit_service final : public metrics::MetricService::Service {
    grpc::Status Latest(grpc::ServerContext*, const metrics::LatestRequest* request,
                        metrics::Sample* response) override {
        size_t size = std::max(20, atoi(std::string(request->name()).c_str()));
        response->set_gauge(41.5);
        fill(response, size);
        printf("Latest: request %zu bytes, returns OK and %zu bytes\n", request->ByteSizeLong(),
               response->ByteSizeLong());
        return grpc::Status::OK;
    }

    grpc::Status Report(grpc::ServerContext* context, grpc::ServerReader<metrics::Sample>* reader,
                        metrics::ReportSummary* response) override {
        metrics::Sample sample;
        int accepted = 0;
        size_t bytes = 0;
        while (reader->Read(&sample)) {
            accepted++;
            bytes += sample.ByteSizeLong();
        }
        printf("Report: Read gave %d messages, %zu bytes, then false; IsCancelled %d\n", accepted,
               bytes, context->IsCancelled());
        response->set_accepted(accepted);
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);      // SIGTERM must not lose a line
    limit_service service;
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    for (int i = 2; i < argc; i++) {
        int receive = number_after(argv[i], "receive");
        int send = number_after(argv[i], "send");
        if (receive) builder.SetMaxReceiveMessageSize(receive);
        if (send) builder.SetMaxSendMessageSize(send);
    }
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (limit_client.cpp)</summary>

```cpp
// Calls with messages of an exact size, all on one connection, one after the
// other. receive= and send= set the two limits of the channel, in bytes.
//   bash mkgrpc.sh limit_client.cpp
//   ./limit_client ADDRESS [receive=BYTES] [send=BYTES] CALL...
// CALL: request=BYTES   Latest with a request of this size and a small answer
//       answer=BYTES    Latest with a small request and an answer of this size
//       report=BYTES    Report with one sample of this size
//       hundred=BYTES   Report with 100 samples of this size
#include <grpcpp/grpcpp.h>

#include <cstdio>
#include <string>

#include "limit_common.h"

void print_status(const grpc::Status& status) {
    printf("status %d\n", status.error_code());
    if (!status.ok()) printf("    %s\n", status.error_message().c_str());
}

void latest(metrics::MetricService::Stub* stub, const metrics::LatestRequest& request) {
    grpc::ClientContext context;
    metrics::Sample sample;
    grpc::Status status = stub->Latest(&context, request, &sample);
    printf("request %zu bytes, answer %zu bytes, ", request.ByteSizeLong(), sample.ByteSizeLong());
    print_status(status);
}

void report(metrics::MetricService::Stub* stub, int count, int size) {
    grpc::ClientContext context;
    metrics::ReportSummary summary;
    metrics::Sample sample;
    fill(&sample, size);
    auto writer = stub->Report(&context, &summary);
    int written = 0;
    while (written < count && writer->Write(sample)) written++;
    bool half_closed = writer->WritesDone();
    grpc::Status status = writer->Finish();
    printf("%d x %d bytes: Write true %d times, WritesDone %d, accepted %d, ", count, size,
           written, half_closed, summary.accepted());
    print_status(status);
}

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    grpc::ChannelArguments arguments;
    for (int i = 2; i < argc; i++) {
        int receive = number_after(argv[i], "receive");
        int send = number_after(argv[i], "send");
        if (receive) arguments.SetMaxReceiveMessageSize(receive);
        if (send) arguments.SetMaxSendMessageSize(send);
    }
    auto channel =
        grpc::CreateCustomChannel(argv[1], grpc::InsecureChannelCredentials(), arguments);
    auto stub = metrics::MetricService::NewStub(channel);
    for (int i = 2; i < argc; i++) {
        metrics::LatestRequest request;
        if (int size = number_after(argv[i], "request")) {
            fill(&request, size);
            latest(stub.get(), request);
        }
        if (int size = number_after(argv[i], "answer")) {
            request.set_name(std::to_string(size));
            latest(stub.get(), request);
        }
        if (int size = number_after(argv[i], "report")) report(stub.get(), 1, size);
        if (int size = number_after(argv[i], "hundred")) report(stub.get(), 100, size);
    }
}
```

</details>

<details>
<summary>Code (limit_calls.sh)</summary>

```bash
#!/bin/bash
# Messages around the default limit of 4 MiB = 4194304 bytes. Prints what the
# client gets, then what the handlers on the server saw.
#   unshare --user --map-root-user --net --mount bash limit_calls.sh
. ./office.sh
. ./grpclab.sh
serve limit_server.log 50051 ./limit_server 0.0.0.0:50051
echo "client:"
on_laptop ./limit_client 198.51.100.10:50051 request=4194304 request=4194305 \
    answer=4194304 answer=4194305 report=4194304 report=4194305 hundred=65536
stop_server
echo
echo "server:"
cat limit_server.log
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh limit_server.cpp limit_client.cpp
unshare --user --map-root-user --net --mount bash limit_calls.sh
# -> client:
# -> request 4194304 bytes, answer 20 bytes, status 0
# -> request 4194305 bytes, answer 0 bytes, status 8
# ->     SERVER: Received message larger than max (4194305 vs. 4194304)
# -> request 9 bytes, answer 4194304 bytes, status 0
# -> request 9 bytes, answer 0 bytes, status 8
# ->     Stream removed (CLIENT: Received message larger than max (4194305 vs. 4194304))
# -> 1 x 4194304 bytes: Write true 1 times, WritesDone 1, accepted 1, status 0
# -> 1 x 4194305 bytes: Write true 1 times, WritesDone 1, accepted 0, status 8
# ->     SERVER: Received message larger than max (4194305 vs. 4194304)
# -> 100 x 65536 bytes: Write true 100 times, WritesDone 1, accepted 100, status 0
# ->
# -> server:
# -> Latest: request 4194304 bytes, returns OK and 20 bytes
# -> Latest: request 9 bytes, returns OK and 4194304 bytes
# -> Latest: request 9 bytes, returns OK and 4194305 bytes
# -> Report: Read gave 1 messages, 4194304 bytes, then false; IsCancelled 0
# -> Report: Read gave 0 messages, 0 bytes, then false; IsCancelled 1
# -> Report: Read gave 100 messages, 6553600 bytes, then false; IsCancelled 0
```

</details>

- **Ranh giới.** 4194304 byte đi qua, 4194305 byte thì không, vì phép so là "lớn hơn" ([frame_data.cc dòng 127-138](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/frame_data.cc#L127-L138)). Số này là độ dài message sau khi serialize, không tính 5 byte tiền tố.
- **Bên từ chối.** Câu lỗi chứa `SERVER:` hay `CLIENT:`, là bên không chịu nhận. Số đầu trong ngoặc là độ dài message, số sau là giới hạn.
- **Giới hạn tính theo từng message.** 100 message, mỗi message 65536 byte, đi qua trong một lời gọi.
- **Handler của `Latest` không chạy** với request quá dài, vì handler unary chỉ chạy khi có đủ request. Log của server vì vậy chỉ có ba dòng `Latest` cho bốn lời gọi.
- **Handler của `Report` thì chạy, và dễ hiểu nhầm.** `Read` trả `false` như khi client gửi xong bình thường. Chỉ `IsCancelled()` cho biết lời gọi đã hỏng, nên handler cần kiểm tra nó trước khi coi dữ liệu là đủ.
- **Response quá dài thì handler không biết gì.** Nó đã trả `OK`, còn client nhận mã 8.

**Thời điểm từ chối.** Bên nhận quyết định ngay khi đọc xong 5 byte tiền tố. Client viết tay dưới đây chỉ gửi tiền tố, không gửi byte nào của message:

<details>
<summary>Code (limit_prefix.py)</summary>

```python
# A hand-written client that sends only the 5-byte prefix of a message, or a part
# of it, and never a byte of the message. After each part it prints the frames that
# the server sends on this stream in the next 2 seconds. Needs h2grpc.py.
#   python3 limit_prefix.py ADDRESS
import sys
import textwrap
import h2grpc

def open_call(method):                        # returns after the server's SETTINGS
    c = h2grpc.connect(sys.argv[1], 50051)
    c.send(h2grpc.PREFACE, h2grpc.settings())
    c.read(until='SETTINGS')
    fields = [(':method', 'POST'), (':scheme', 'http'),
              (':path', '/metrics.MetricService/' + method), (':authority', 'lab'),
              ('te', 'trailers'), ('content-type', 'application/grpc')]
    c.send(h2grpc.settings(ack=True), h2grpc.headers(1, fields))
    return c

def send_part(c, part):
    c.send(h2grpc.data(1, part))
    print('  sent ' + part.hex(' '))
    for f in c.read(until=1, idle=2):
        if f.sid == 1:
            print(textwrap.fill(h2grpc.show(f), 100, initial_indent='    ',
                                subsequent_indent='      '))

for method, length, cut in [('Latest', 4194304, 5), ('Latest', 4194305, 5),
                            ('Latest', 4194305, 4), ('Latest', 0xffffffff, 5),
                            ('Report', 4194305, 5)]:
    print('%s, the prefix says %d' % (method, length))
    prefix = b'\0' + h2grpc.u32(length)
    c = open_call(method)
    send_part(c, prefix[:cut])
    if cut < 5:
        send_part(c, prefix[cut:])
    c.sock.close()
```

</details>

<details>
<summary>Code (limit_prefix.sh)</summary>

```bash
#!/bin/bash
# Only the prefix of a message that is too large, sent by hand.
#   unshare --user --map-root-user --net --mount bash limit_prefix.sh
. ./office.sh
. ./grpclab.sh
serve limit_server.log 50051 ./limit_server 0.0.0.0:50051
on_laptop python3 limit_prefix.py 198.51.100.10
stop_server
echo
echo "server:"
cat limit_server.log
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash limit_prefix.sh
# -> Latest, the prefix says 4194304
# ->   sent 00 00 40 00 00
# ->     WINDOW_UPDATE[1] 4 +1048581
# -> Latest, the prefix says 4194305
# ->   sent 00 00 40 00 01
# ->     HEADERS[1] 136 END_STREAM :status=200 grpc-status=8 grpc-message="SERVER: Received message
# ->       larger than max (4194305 vs. 4194304)" +1 field
# -> Latest, the prefix says 4194305
# ->   sent 00 00 40 00
# ->     WINDOW_UPDATE[1] 4 +5
# ->   sent 01
# ->     HEADERS[1] 136 END_STREAM :status=200 grpc-status=8 grpc-message="SERVER: Received message
# ->       larger than max (4194305 vs. 4194304)" +1 field
# -> Latest, the prefix says 4294967295
# ->   sent 00 ff ff ff ff
# ->     HEADERS[1] 139 END_STREAM :status=200 grpc-status=8 grpc-message="SERVER: Received message
# ->       larger than max (4294967295 vs. 4194304)" +1 field
# -> Report, the prefix says 4194305
# ->   sent 00 00 40 00 01
# ->     HEADERS[1] 136 END_STREAM :status=200 grpc-status=8 grpc-message="SERVER: Received message
# ->       larger than max (4194305 vs. 4194304)" +1 field
# ->
# -> server:
# -> Report: Read gave 0 messages, 0 bytes, then false; IsCancelled 1
```

</details>

Với bốn byte `00 00 40 00`, server chỉ gửi WINDOW_UPDATE và chờ. Byte thứ năm là `01` đưa độ dài lên 0x400001 = 4194305, và lời từ chối tới dù message chưa có byte nào. Với 4194304, server mở thêm cửa sổ để nhận: trả lại 5 byte của tiền tố, và cộng 1 MiB, mức cộng thêm tối đa ở mục 3.1.

Lời từ chối được quyết định sớm nhưng gửi đi muộn, vì tarpit (mục 3.5) giữ nó thêm 100 tới 1000 ms. Trong lúc đó client vẫn gửi. Lab dưới đây gửi một request quá dài giữa hai lời gọi nhỏ, trên đường 100 Mbit/s, 20 lần:

<details>
<summary>Code (limit_early.py)</summary>

```python
# What happens around the moment when a message is refused. Every connection in
# the capture has three calls: small (stream 1), too large (3), small (5).
#   python3 limit_early.py FILE.pcap request|answer frames|runs
# request: the server refuses, with HEADERS. answer: the client refuses, with RST_STREAM.
# frames: streams 3 and 5 of the connection where the refusal took the shortest time.
# runs: one line per connection, then median, min and max of every column.
import statistics
import sys
import textwrap
import h2grpc

SIDES = {'request': ('laptop', 'web', 'HEADERS'), 'answer': ('web', 'laptop', 'RST_STREAM')}
sender, judge, refusal = SIDES[sys.argv[2]]

class timeline:                               # one connection
    def __init__(self, segments):
        self.segments = segments
        self.frames = [(s, h2grpc.NAMES[s.src], f) for s in segments for f in s.frames]

    def first(self, host, sid, name='HEADERS'):              # when this frame passed
        return [s.ms for s, src, f in self.frames if (src, f.name, f.sid) == (host, name, sid)][0]

    def print_frames(self):
        start = self.first('laptop', 3)
        for s, src, f in self.frames:
            if f.sid not in (3, 5):
                continue
            text = h2grpc.show(f)
            if f.end is not s:
                text += ', ends at %.1f' % (f.end.ms - start)
            left = '%6.1f  %-6s  ' % (s.ms - start, src)
            for line in textwrap.wrap(text, 88, subsequent_indent='  ', break_long_words=False):
                print(left + line)
                left = ' ' * len(left)

    def numbers(self):
        start, refused = self.first(sender, 3), self.first(judge, 3, refusal)
        early = sum(len(s.payload) for s in self.segments
                    if h2grpc.NAMES[s.src] == sender and start <= s.ms < refused)
        total = sum(f.length for _, src, f in self.frames
                    if (src, f.name, f.sid) == (sender, 'DATA', 3))
        before = self.first('web', 1) - self.first('laptop', 1)
        return refused - start, early, total, before, self.first('web', 5) - refused

    def window_raised(self):                  # did the server allow more during call 3?
        return any(src == 'web' and f.name == 'SETTINGS'
                   and self.first('laptop', 3) < s.ms < self.first('laptop', 5)
                   for s, src, f in self.frames)

connections = {}
for s in h2grpc.read_pcap(sys.argv[1]):
    connections.setdefault(s.conn, []).append(s)
lines = [timeline(segments) for segments in connections.values()]
if sys.argv[3] == 'frames':
    min(lines, key=lambda line: line.numbers()[0]).print_frames()
else:
    show = '%-7s %12s  %16s  %15s  %15s  %14s'
    print(show % ('run', 'refused, ms', 'TCP bytes before', 'all DATA bytes', 'call before, ms',
                  'call after, ms'))
    rows = [line.numbers() for line in lines]
    number = lambda n: '%.1f' % n if n < 1 else '%.0f' % n
    for i, row in enumerate(rows):
        print(show % (i + 1, *map(number, row)))
    for name, pick in ('median', statistics.median), ('min', min), ('max', max):
        print(show % (name, *(number(pick(column)) for column in zip(*rows))))
    raised = [str(i + 1) for i, line in enumerate(lines) if line.window_raised()]
    if sender == 'laptop':
        print('runs with SETTINGS from the server during the large call: ' +
              (' '.join(raised) or 'none'))
```

</details>

<details>
<summary>Code (limit_early.sh)</summary>

```bash
#!/bin/bash
# A request that is too large on a line of 100 Mbit/s, between two small calls:
# twenty runs in numbers, and the fastest refusal frame by frame. Then the same for an
# answer that is too large.
#   unshare --user --map-root-user --net --mount bash limit_early.sh
. ./office.sh
. ./grpclab.sh
ip netns exec router tc qdisc change dev eth1 root netem delay 10ms rate 100mbit limit 10000
ip netns exec isp tc qdisc change dev eth0 root netem delay 10ms rate 100mbit limit 10000
serve limit_server.log 50051 ./limit_server 0.0.0.0:50051

record 40000 limit_request.pcap
for i in {1..20}; do
    on_laptop ./limit_client 198.51.100.10:50051 answer=20 request=4194305 answer=20
done > limit_early.log
wait $capture
echo "== the sixty calls"
sort limit_early.log | uniq -c
echo
echo "== request of 4194305 bytes, the run that was refused fastest"
python3 limit_early.py limit_request.pcap request frames
echo
python3 limit_early.py limit_request.pcap request runs
echo

record 12000 limit_answer.pcap
for i in {1..20}; do
    on_laptop ./limit_client 198.51.100.10:50051 answer=20 answer=4194305 answer=20
done > limit_early.log
wait $capture
stop_server
echo "== answer of 4194305 bytes: the sixty calls"
sort limit_early.log | uniq -c
echo
python3 limit_early.py limit_answer.pcap answer frames
echo
python3 limit_early.py limit_answer.pcap answer runs
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash limit_early.sh
# -> == the sixty calls
# ->      20     SERVER: Received message larger than max (4194305 vs. 4194304)
# ->      40 request 4 bytes, answer 20 bytes, status 0
# ->      20 request 4194305 bytes, answer 0 bytes, status 8
# ->
# -> == request of 4194305 bytes, the run that was refused fastest
# ->    0.0  laptop  HEADERS[3] 8 :path=/metrics.MetricService/Latest grpc-accept-encoding="identity,
# ->                   deflate, gzip" +6 fields
# ->    0.0  laptop  WINDOW_UPDATE[3] 4 +5
# ->    0.0  laptop  DATA[3] 131042 message 1 bytes 0-131036 of 4194305, ends at 61.3
# ->   61.3  laptop  DATA[3] 131072 message 1 bytes 131037-262108 of 4194305, ends at 81.4
# ->   81.4  laptop  DATA[3] 196608 message 1 bytes 262109-458716 of 4194305, ends at 94.6
# ->   94.6  laptop  DATA[3] 196608 message 1 bytes 458717-655324 of 4194305, ends at 106.6
# ->  106.6  laptop  DATA[3] 294912 message 1 bytes 655325-950236 of 4194305, ends at 125.7
# ->  121.1  web     HEADERS[3] 136 END_STREAM :status=200 grpc-status=8 grpc-message="SERVER: Received
# ->                   message larger than max (4194305 vs. 4194304)" +1 field
# ->  121.1  web     RST_STREAM[3] 4 NO_ERROR
# ->  125.7  laptop  DATA[3] 294912 message 1 bytes 950237-1245148 of 4194305, ends at 149.2
# ->  149.2  laptop  DATA[3] 442368 message 1 bytes 1245149-1687516 of 4194305, ends at 184.3
# ->  184.3  laptop  DATA[3] 442368 message 1 bytes 1687517-2129884 of 4194305, ends at 219.7
# ->  219.7  laptop  HEADERS[5] 8 :path=/metrics.MetricService/Latest grpc-accept-encoding="identity,
# ->                   deflate, gzip" +6 fields
# ->  219.7  laptop  WINDOW_UPDATE[5] 4 +5
# ->  219.7  laptop  DATA[5] 9 END_STREAM message 4 bytes
# ->  258.1  web     HEADERS[5] 3 :status=200 grpc-accept-encoding="identity, deflate, gzip" +1 field
# ->  258.1  web     DATA[5] 25 message 20 bytes
# ->  258.1  web     HEADERS[5] 1 END_STREAM grpc-status=0
# ->
# -> run      refused, ms  TCP bytes before   all DATA bytes  call before, ms  call after, ms
# -> 1                127            964368          2129890               21             131
# -> 2                770           4194487          4194310               20              21
# -> 3                126            948440          1687522               21              96
# -> 4                956           4194472          4194304               20              21
# -> 5                146           1211976          2129890               20             111
# -> 6                124            886176          2129890               20             137
# -> 7                139           1127992          2572258               21             155
# -> 8                122            858664          1687522               20             103
# -> 9                122            905000          1687522               20              99
# -> 10               147           1216320          2129890               20             111
# -> 11               338           3615656          4194310               20              93
# -> 12               560           4194472          4194304               20              21
# -> 13               121            893416          2129890               20             137
# -> 14               459           4194487          4194310               20              21
# -> 15               133           1049800          2129890               20             125
# -> 16               219           2127112          3235810               20             131
# -> 17               124            929616          2129890               20             134
# -> 18               135           1074416          2129890               20             123
# -> 19               234           2264672          3899362               20             176
# -> 20               123            918032          2129890               20             135
# -> median           137           1101204          2129890               20             117
# -> min              121            858664          1687522               20              21
# -> max              956           4194487          4194310               21             176
# -> runs with SETTINGS from the server during the large call: 2 11 14
# ->
# -> == answer of 4194305 bytes: the sixty calls
# ->      20     Stream removed (CLIENT: Received message larger than max (4194305 vs. 4194304))
# ->      40 request 4 bytes, answer 20 bytes, status 0
# ->      20 request 9 bytes, answer 0 bytes, status 8
# ->
# ->    0.0  laptop  HEADERS[3] 8 :path=/metrics.MetricService/Latest grpc-accept-encoding="identity,
# ->                   deflate, gzip" +6 fields
# ->    0.0  laptop  WINDOW_UPDATE[3] 4 +5
# ->    0.0  laptop  DATA[3] 14 END_STREAM message 9 bytes
# ->   26.5  web     HEADERS[3] 3 :status=200 grpc-accept-encoding="identity, deflate, gzip" +1 field
# ->   26.5  web     DATA[3] 131060 message 1 bytes 0-131054 of 4194305, ends at 90.4
# ->   26.7  laptop  RST_STREAM[3] 4 ENHANCE_YOUR_CALM
# ->   26.9  laptop  HEADERS[5] 8 :path=/metrics.MetricService/Latest grpc-accept-encoding="identity,
# ->                   deflate, gzip" +6 fields
# ->   26.9  laptop  WINDOW_UPDATE[5] 4 +5
# ->   26.9  laptop  DATA[5] 9 END_STREAM message 4 bytes
# ->   90.4  web     HEADERS[5] 3 :status=200 grpc-accept-encoding="identity, deflate, gzip" +1 field
# ->   90.4  web     DATA[5] 25 message 20 bytes
# ->   90.4  web     HEADERS[5] 1 END_STREAM grpc-status=0
# ->
# -> run      refused, ms  TCP bytes before   all DATA bytes  call before, ms  call after, ms
# -> 1                0.3              4344           131060               20              63
# -> 2                0.3              4344           131060               20              63
# -> 3                0.4              5792           131060               21              63
# -> 4                0.4              5792           131060               20              63
# -> 5                0.4              5792           131060               21              63
# -> 6                0.3              4344           131060               21              63
# -> 7                0.3              4344           131060               20              66
# -> 8                0.4              7240           131060               21              63
# -> 9                0.3              4344           131060               20              64
# -> 10               0.3              4344           131060               20              64
# -> 11               0.3              4344           131060               21              63
# -> 12               0.5              7240           131060               20              63
# -> 13               0.4              5792           131060               20              63
# -> 14               0.4              5792           131060               20              63
# -> 15               0.2              2896           131060               20              63
# -> 16               0.2              2896           131060               20              64
# -> 17               0.4              5792           131060               20              63
# -> 18               0.3              4344           131060               20              63
# -> 19               0.3              5792           131060               20              63
# -> 20               0.3              4344           131060               20              63
# -> median           0.3              4344           131060               20              63
# -> min              0.2              2896           131060               20              63
# -> max              0.5              7240           131060               21              66
```

</details>

Trong bảng, `refused` là thời gian từ lúc gửi header tới lúc nhận lời từ chối, trung vị 137 ms. Thời gian giữ là ngẫu nhiên, nên 20 lần chạy khác sẽ cho trung vị khác. Tới lúc đó, khoảng 1.1 MB (trung vị) đã rời `laptop`. Ở bốn lần bị giữ lâu nhất, 459 tới 956 ms, cả 4 MiB đã đi hết. Các frame mà chttp2 đã giao cho socket thì không rút lại được, nên DATA còn đi tiếp khoảng 100 ms sau lời từ chối. Cột `all DATA bytes` gồm cả phần đó. Lời gọi nhỏ đứng sau phải chờ chúng: 117 ms (trung vị) thay vì 20 ms. Dòng cuối của bảng liệt kê các lần mà server kịp nâng cửa sổ trong lúc đó (mục 4.2). Vì vậy giới hạn ở server bảo vệ bộ nhớ của server, không tiết kiệm băng thông.

**Kích thước mỗi lần ghi.** Tổng 2129890 byte lặp lại ở nhiều lần chạy, vì chttp2 chia dữ liệu theo một quy tắc cố định. Mỗi lần ghi nhắm tới 128 KiB. Cứ hai lần ghi liền nhau xong dưới 100 ms thì mục tiêu được nhân 1.5 ([write_size_policy.cc dòng 38-48](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/write_size_policy.cc#L38-L48), [write_size_policy.h dòng 28-35](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/write_size_policy.h#L28-L35)). Vì vậy các DATA frame ở trên dài 128, 192, 288 rồi 432 KiB, mỗi cỡ hai frame: 2 × (131072 + 196608 + 294912 + 442368) = 2129920 byte. Frame đầu ngắn hơn 30 byte, vì lần ghi đó còn chở HEADERS (9 + 8 byte) và WINDOW_UPDATE (9 + 4 byte). Các tổng khác trong bảng, như 1687522 và 2572258, ít hơn hay nhiều hơn đúng một frame 442368 byte.

Chiều response bị từ chối nhanh hơn nhiều, vì tarpit chỉ có ở server. Client gửi `RST_STREAM ENHANCE_YOUR_CALM` 0.3 ms (trung vị của 20 lần) sau khi header của response tới. Cả 20 lần, server chỉ gửi đúng một lần ghi: 131060 byte DATA, tức 128 KiB trừ 12 byte của HEADERS đi cùng. Lời gọi nhỏ đứng sau vẫn phải chờ frame đó, và mất 63 ms.

**Đổi giới hạn.** Lab dưới đây đặt các giới hạn khác, mỗi lần ở một phía:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Other limits than the default: on the receiving side, on the sending side, and
# a limit for sending. Then the frames of the calls that the sending limit stops.
#   unshare --user --map-root-user --net --mount bash limit_change.sh
. ./office.sh
. ./grpclab.sh

series() {                                    # SERVER_LIMIT ARGUMENTS_OF_THE_CLIENT...
    local limit=$1
    shift
    serve limit_server.log 50051 ./limit_server 0.0.0.0:50051 $limit
    echo "== server: ${limit:-default}, client: $*"
    on_laptop ./limit_client 198.51.100.10:50051 "$@"
    stop_server
    sed 's/^/server: /' limit_server.log
    echo
}

series receive=8388608 request=4194305 report=4194305
series "" send=8388608 request=4194305
series "" receive=8388608 answer=4194305
series send=8388608 answer=4194305
series receive=-1 request=20000000
series send=1048576 send=1048576 request=1048576 answer=1048576
record 1500 limit_send.pcap
series send=1048576 send=1048576 request=1048577 report=1048577 answer=1048577 answer=20
wait $capture
python3 - limit_send.pcap <<'END'
import sys
import h2grpc
frames = [(s, f) for s in h2grpc.read_pcap(sys.argv[1]) for f in s.frames
          if f.name in ('HEADERS', 'DATA', 'RST_STREAM')]
for s, f in frames:
    print('%6.1f  %-6s  %s' % (s.ms - frames[0][0].ms, h2grpc.NAMES[s.src], h2grpc.show(f)[:88]))
END
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash limit_change.sh
# -> == server: receive=8388608, client: request=4194305 report=4194305
# -> request 4194305 bytes, answer 20 bytes, status 0
# -> 1 x 4194305 bytes: Write true 1 times, WritesDone 1, accepted 1, status 0
# -> server: Latest: request 4194305 bytes, returns OK and 20 bytes
# -> server: Report: Read gave 1 messages, 4194305 bytes, then false; IsCancelled 0
# ->
# -> == server: default, client: send=8388608 request=4194305
# -> request 4194305 bytes, answer 0 bytes, status 8
# ->     SERVER: Received message larger than max (4194305 vs. 4194304)
# ->
# -> == server: default, client: receive=8388608 answer=4194305
# -> request 9 bytes, answer 4194305 bytes, status 0
# -> server: Latest: request 9 bytes, returns OK and 4194305 bytes
# ->
# -> == server: send=8388608, client: answer=4194305
# -> request 9 bytes, answer 0 bytes, status 8
# ->     Stream removed (CLIENT: Received message larger than max (4194305 vs. 4194304))
# -> server: Latest: request 9 bytes, returns OK and 4194305 bytes
# ->
# -> == server: receive=-1, client: request=20000000
# -> request 20000000 bytes, answer 20 bytes, status 0
# -> server: Latest: request 20000000 bytes, returns OK and 20 bytes
# ->
# -> == server: send=1048576, client: send=1048576 request=1048576 answer=1048576
# -> request 1048576 bytes, answer 20 bytes, status 0
# -> request 9 bytes, answer 1048576 bytes, status 0
# -> server: Latest: request 1048576 bytes, returns OK and 20 bytes
# -> server: Latest: request 9 bytes, returns OK and 1048576 bytes
# ->
# -> == server: send=1048576, client: send=1048576 request=1048577 report=1048577 answer=1048577 answer=20
# -> request 1048577 bytes, answer 0 bytes, status 8
# ->     CLIENT: Sent message larger than max (1048577 vs. 1048576)
# -> 1 x 1048577 bytes: Write true 0 times, WritesDone 0, accepted 0, status 8
# ->     CLIENT: Sent message larger than max (1048577 vs. 1048576)
# -> request 9 bytes, answer 0 bytes, status 8
# ->     SERVER: Sent message larger than max (1048577 vs. 1048576)
# -> request 4 bytes, answer 20 bytes, status 0
# -> server: Report: Read gave 0 messages, 0 bytes, then false; IsCancelled 1
# -> server: Latest: request 9 bytes, returns OK and 1048577 bytes
# -> server: Latest: request 4 bytes, returns OK and 20 bytes
# ->
# ->    0.0  laptop  HEADERS[1] 219 :path=/metrics.MetricService/Report grpc-accept-encoding="identity, defla
# ->    0.5  laptop  RST_STREAM[1] 4 ENHANCE_YOUR_CALM
# ->    0.6  laptop  HEADERS[3] 44 :path=/metrics.MetricService/Latest grpc-accept-encoding="identity, deflat
# ->    0.6  laptop  DATA[3] 14 END_STREAM message 9 bytes
# ->   22.9  web     HEADERS[3] 132 END_STREAM :status=200 grpc-status=8 grpc-message="SERVER: Sent message l
# ->   22.9  web     RST_STREAM[3] 4 NO_ERROR
# ->   23.1  laptop  HEADERS[5] 8 :path=/metrics.MetricService/Latest grpc-accept-encoding="identity, deflate
# ->   23.1  laptop  DATA[5] 9 END_STREAM message 4 bytes
# ->   43.3  web     HEADERS[5] 78 :status=200 grpc-accept-encoding="identity, deflate, gzip" +1 field
# ->   43.3  web     DATA[5] 25 message 20 bytes
# ->   43.3  web     HEADERS[5] 15 END_STREAM grpc-status=0
```

</details>

Muốn nhận message lớn hơn, phải đổi ở bên nhận. Với request, đó là `ServerBuilder::SetMaxReceiveMessageSize` ở server. Với response, đó là `ChannelArguments::SetMaxReceiveMessageSize` ở client. Đổi giới hạn gửi của bên kia không có tác dụng gì. Giá trị -1 bỏ hẳn giới hạn ([channel_arg_names.h dòng 40-41](https://github.com/grpc/grpc/blob/v1.86.1/include/grpc/impl/channel_arg_names.h#L40-L41)), và khi đó một message có thể chiếm bộ nhớ tùy ý.

`SetMaxSendMessageSize` chặn message ở chính bên gửi, trước khi có byte nào của nó rời máy. Với `Latest`, client không gửi frame nào, và capture không có gì của lời gọi đó. Với `Report`, header đã đi trước `Write` đầu tiên, nên client phải hủy stream bằng RST_STREAM. Câu lỗi lúc này là `Sent message larger than max`.

<div align="center">

| Message quá dài | Bên từ chối | Câu lỗi ở client | Handler thấy gì |
|:---|:---|:---|:---|
| Request của `Latest` | Server | `SERVER: Received message ...` | Không chạy |
| Message của `Report` | Server | `SERVER: Received message ...` | `Read` trả `false`, `IsCancelled()` là true |
| Response | Client | `Stream removed (CLIENT: Received message ...)` | Không biết gì, đã trả `OK` |
| Vượt giới hạn gửi của client | Client | `CLIENT: Sent message ...` | `Latest` không chạy, `Report` thấy `IsCancelled()` là true |
| Vượt giới hạn gửi của server | Server | `SERVER: Sent message ...` | Không biết gì, đã trả `OK` |

</div>

Cả năm dòng đều là mã 8, và ứng dụng cũng dùng mã này cho hạn mức của nó. Chỉ câu mô tả phân biệt được chúng.

### 5.4. Chi tiết lỗi

Một mã và một câu mô tả không cho chương trình biết số đo nào sai, ở field nào. gRPC cho phép gửi kèm byte tùy ý trong trailer `grpc-status-details-bin` ([PROTOCOL-HTTP2.md dòng 113](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L113)). Với Protobuf, các byte đó là message `google.rpc.Status` ([dòng 266](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L266)). Nó gồm mã, câu mô tả và một dãy `Any`, kiểu chứa được message bất kỳ ([note Protobuf mục 3.5](protobuf/protobuf.md#35-string-bytes-và-message-lồng)). Note này gọi message đó là lớp vỏ (envelope), vì nó bọc các chi tiết của ứng dụng.

Trong lab dưới đây, `Report` từ chối số đo không có đơn vị, và cho biết đó là số đo thứ mấy. File đầu là schema của lớp vỏ, lấy từ mã nguồn gRPC. File thứ hai khai báo chi tiết của ứng dụng. `SetErrorDetails` ghi lớp vỏ vào status ở server, `ExtractErrorDetails` đọc nó ở client:

<details>
<summary>Code (status.proto)</summary>

```cpp
// The envelope of error details: src/proto/grpc/status/status.proto of gRPC 1.86.1,
// without its long comments and the options for other languages.
// Copyright 2016 Google Inc. Licensed under the Apache License, Version 2.0,
// http://www.apache.org/licenses/LICENSE-2.0
syntax = "proto3";

package google.rpc;

import "google/protobuf/any.proto";

message Status {
  int32 code = 1;                             // the same number as grpc-status
  string message = 2;                         // the same text as grpc-message
  repeated google.protobuf.Any details = 3;   // messages of any type, each with its name
}
```

</details>

<details>
<summary>Code (details.proto)</summary>

```cpp
// What the metrics server says about a sample that it refuses.
edition = "2024";

package metrics;

message BadSample {
  int32 index = 1;    // position in the stream, from 0
  string field = 2;   // name of the field in Sample
  string reason = 3;
}
```

</details>

<details>
<summary>Code (details_server.cpp)</summary>

```cpp
// A metrics server that checks the samples of Report. At the first bad one it ends
// the call with INVALID_ARGUMENT and says in the error details which sample and
// which field was wrong.
//   bash mkgrpc.sh status.proto details.proto details_server.cpp
//   ./details_server ADDRESS
#include <grpcpp/grpcpp.h>
#include <grpcpp/support/error_details.h>

#include <string>

#include "details.pb.h"
#include "metric_service.grpc.pb.h"
#include "status.pb.h"

grpc::Status refuse(int index, const std::string& field, const std::string& reason) {
    metrics::BadSample bad;
    bad.set_index(index);
    bad.set_field(field);
    bad.set_reason(reason);
    google::rpc::Status envelope;
    envelope.set_code(grpc::StatusCode::INVALID_ARGUMENT);
    envelope.set_message("bad sample");
    if (!envelope.add_details()->PackFrom(bad)) envelope.clear_details();
    grpc::Status status;
    grpc::SetErrorDetails(envelope, &status);    // code, text and the serialized envelope
    return status;
}

class details_service final : public metrics::MetricService::Service {
    grpc::Status Report(grpc::ServerContext*, grpc::ServerReader<metrics::Sample>* reader,
                        metrics::ReportSummary* response) override {
        metrics::Sample sample;
        for (int i = 0; reader->Read(&sample); i++) {
            std::string name(sample.name());
            if (name.size() > 100) return refuse(i, "name", "longer than 100 bytes: " + name);
            if (sample.unit() == metrics::UNIT_UNSPECIFIED) return refuse(i, "unit", "is not set");
            response->set_accepted(i + 1);
        }
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    details_service service;
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (details_client.cpp)</summary>

```cpp
// A client that reads error details.
//   bash mkgrpc.sh status.proto details.proto details_client.cpp
//   ./details_client ADDRESS report              two samples, the second has no unit
//   ./details_client ADDRESS latest NAME...      one call per name
//   ./details_client ADDRESS long BYTES ROUNDS   rounds of 100 reports, each with one
//                                                sample whose name has BYTES bytes
#include <grpcpp/grpcpp.h>
#include <grpcpp/support/error_details.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "details.pb.h"
#include "metric_service.grpc.pb.h"
#include "status.pb.h"

using metrics::MetricService;

void print_status(const grpc::Status& status) {
    printf("  status %d \"%s\", error_details %zu bytes\n", status.error_code(),
           status.error_message().c_str(), status.error_details().size());
    google::rpc::Status envelope;
    grpc::Status extracted = grpc::ExtractErrorDetails(status, &envelope);
    printf("  ExtractErrorDetails returns %d: code %d \"%s\", %d details\n",
           extracted.error_code(), envelope.code(), envelope.message().c_str(),
           envelope.details_size());
    if (extracted.ok() && envelope.code() != status.error_code()) {
        printf("  code %d in the details is not the status %d\n", envelope.code(),
               status.error_code());
    }
    for (const google::protobuf::Any& detail : envelope.details()) {
        metrics::BadSample bad;
        if (!detail.UnpackTo(&bad)) continue;    // a type that this client does not know
        printf("  BadSample: index %d, field %s, reason \"%s\"\n", bad.index(),
               std::string(bad.field()).c_str(), std::string(bad.reason()).c_str());
    }
}

grpc::Status report(MetricService::Stub* stub, const std::vector<metrics::Sample>& samples,
                    metrics::ReportSummary* summary) {
    grpc::ClientContext context;
    auto writer = stub->Report(&context, summary);
    for (const metrics::Sample& sample : samples) {
        if (!writer->Write(sample)) break;
    }
    writer->WritesDone();
    return writer->Finish();
}

void two_samples(MetricService::Stub* stub) {
    metrics::Sample good;
    good.set_name("cpu_temp");
    good.set_unit(metrics::UNIT_CELSIUS);
    metrics::Sample bad;
    bad.set_name("fan_speed");
    metrics::ReportSummary summary;
    summary.set_accepted(-1);                 // to see whether the call touches it
    print_status(report(stub, {good, bad}, &summary));
    printf("  accepted %d\n", summary.accepted());
}

void latest(MetricService::Stub* stub, const std::string& name) {
    grpc::ClientContext context;
    metrics::LatestRequest request;
    request.set_name(name);
    metrics::Sample sample;
    grpc::Status status = stub->Latest(&context, request, &sample);
    printf("%s\n  gauge %.1f, grpc-status-details-bin in the trailing metadata: %zu\n",
           name.c_str(), sample.gauge(),
           context.GetServerTrailingMetadata().count("grpc-status-details-bin"));
    print_status(status);
}

void long_name(MetricService::Stub* stub, int bytes, int rounds) {
    metrics::Sample sample;
    sample.set_name(std::string(bytes, 'a'));
    printf("name of %d bytes: INVALID_ARGUMENT", bytes);
    grpc::Status other;
    int all_kept = 0;
    for (int round = 0; round < rounds; round++) {
        int kept = 0;
        for (int i = 0; i < 100; i++) {
            metrics::ReportSummary summary;
            grpc::Status status = report(stub, {sample}, &summary);
            if (status.error_code() == grpc::StatusCode::INVALID_ARGUMENT) kept++;
            else other = status;
        }
        printf(" %d", kept);
        all_kept += kept;
    }
    printf(" of 100 = %.1f %%\n", all_kept * 1.0 / rounds);
    if (other.ok()) return;
    printf("  the others: status %d, error_details %zu bytes\n    %s\n", other.error_code(),
           other.error_details().size(), other.error_message().c_str());
}

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    std::string command = argv[2];
    auto channel = grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials());
    auto stub = MetricService::NewStub(channel);
    if (command == "report") two_samples(stub.get());
    if (command == "latest") {
        for (int i = 3; i < argc; i++) latest(stub.get(), argv[i]);
    }
    if (command == "long" && argc == 5) long_name(stub.get(), atoi(argv[3]), atoi(argv[4]));
}
```

</details>

<details>
<summary>Code (details_decode.py)</summary>

```python
# Decodes grpc-status-details-bin by hand. Sends a Report with one sample without a
# unit to ./details_server, first without and then with the setting that allows raw
# bytes in "-bin" values. Needs h2grpc.py.
#   python3 details_decode.py ADDRESS
import base64
import sys
import h2grpc

NAMES = {'Status': {1: 'code', 2: 'message', 3: 'details'}, 'Any': {1: 'type_url', 2: 'value'},
         'BadSample': {1: 'index', 2: 'field', 3: 'reason'}}
INSIDE = {'details': 'Any', 'value': 'BadSample'}    # fields that hold a message

def varint(buf, p):                           # -> value, next offset
    value = shift = 0
    while buf[p] & 0x80:
        value |= (buf[p] & 0x7f) << shift
        shift += 7
        p += 1
    return value | buf[p] << shift, p + 1

def print_message(buf, kind, indent):
    p = 0
    while p < len(buf):
        start = p
        tag, p = varint(buf, p)
        name = NAMES[kind][tag >> 3]
        value, p = varint(buf, p)             # the number itself, or the length
        head = buf[start:p].hex(' ')
        if tag & 7 == 0:
            print('%s%-9s %s = %d' % (indent, head, name, value))
            continue
        content = buf[p:p + value]
        p += value
        if name in INSIDE:
            print('%s%-9s %s, %d bytes:' % (indent, head, name, value))
            print_message(content, INSIDE[name], indent + '  ')
        else:
            print('%s%-9s %s = "%s"' % (indent, head, name, content.decode()))

def refused_report(pairs):                    # -> the fields of the trailers
    c = h2grpc.connect(sys.argv[1], 50051)
    c.send(h2grpc.PREFACE, h2grpc.settings(pairs))
    c.read(until='SETTINGS')
    fields = [(':method', 'POST'), (':scheme', 'http'),
              (':path', '/metrics.MetricService/Report'), (':authority', 'lab'),
              ('te', 'trailers'), ('content-type', 'application/grpc')]
    sample = b'\x0a\x08cpu_temp'              # only the name
    c.send(h2grpc.settings(ack=True), h2grpc.headers(1, fields),
           h2grpc.data(1, h2grpc.message(sample), end=True))
    trailers = [f for f in c.read(until=1) if f.name == 'HEADERS'][-1]
    c.sock.close()
    return dict(trailers.fields)

for label, pairs in ('nothing', []), ('0xfe03=1', [(0xfe03, 1)]):
    fields = refused_report(pairs)
    value = fields['grpc-status-details-bin'].encode('latin-1')
    print('client announces %s: grpc-status %s, value of %d characters' % (
        label, fields['grpc-status'], len(value)))
    if value[0] == 0:
        envelope = value[1:]
        print('  a zero byte, then the bytes themselves')
    else:
        print('  ' + value.decode())
        envelope = base64.b64decode(value + b'=' * (-len(value) % 4))
    print('  google.rpc.Status, %d bytes:' % len(envelope))
    print_message(envelope, 'Status', '    ')
```

</details>

<details>
<summary>Code (details_report.sh)</summary>

```bash
#!/bin/bash
# A refused sample: what a client that reads the details prints, what the first
# client of this note prints, and the answer of the server byte by byte.
#   unshare --user --map-root-user --net --mount bash details_report.sh
. ./office.sh
. ./grpclab.sh
serve details_server.log 50051 ./details_server 0.0.0.0:50051
record 1500 details_report.pcap
echo "== details_client"
on_laptop ./details_client 198.51.100.10:50051 report
echo "== client"
on_laptop ./client 198.51.100.10:50051 report 1 0
wait $capture
echo
python3 field_bytes.py details_report.pcap web 1 | sed -n 1,7p | fold -w 108
echo
on_laptop python3 details_decode.py 198.51.100.10
stop_server
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh status.proto details.proto details_server.cpp details_client.cpp
unshare --user --map-root-user --net --mount bash details_report.sh
# -> == details_client
# ->   status 3 "bad sample", error_details 77 bytes
# ->   ExtractErrorDetails returns 0: code 3 "bad sample", 1 details
# ->   BadSample: index 1, field unit, reason "is not set"
# ->   accepted -1
# -> == client
# ->    44.3 ms  sent sample 1
# ->    64.7 ms  INVALID_ARGUMENT: bad sample
# ->
# -> HEADERS[1] length 176 END_STREAM
# ->    at  len  bytes            form                    field
# ->     0    1  88               indexed 8               :status: 200
# ->     1   31  40 0c .. 10 ..   literal new name added  content-type: application/grpc
# ->    32   15  40 0b .. 01 ..   literal new name added  grpc-status: 3
# ->    47   25  00 0c .. 0a ..   literal new name        grpc-message: "bad sample"
# ->    72  104  00 17 .. 4e ..   literal new name        grpc-status-details-bin: "\x00\x08\x03\x12\x0abad sampl
# -> e\x1a=\x0a%type.googleapis.com/metrics.BadSample\x12\x14\x08\x01\x12\x04unit\x1a\x0ais not set"
# ->
# -> client announces nothing: grpc-status 3, value of 103 characters
# ->   CAMSCmJhZCBzYW1wbGUaPQoldHlwZS5nb29nbGVhcGlzLmNvbS9tZXRyaWNzLkJhZFNhbXBsZRIUCAASBHVuaXQaCmlzIG5vdCBzZXQ
# ->   google.rpc.Status, 77 bytes:
# ->     08 03     code = 3
# ->     12 0a     message = "bad sample"
# ->     1a 3d     details, 61 bytes:
# ->       0a 25     type_url = "type.googleapis.com/metrics.BadSample"
# ->       12 14     value, 20 bytes:
# ->         08 00     index = 0
# ->         12 04     field = "unit"
# ->         1a 0a     reason = "is not set"
# -> client announces 0xfe03=1: grpc-status 3, value of 78 characters
# ->   a zero byte, then the bytes themselves
# ->   google.rpc.Status, 77 bytes:
# ->     08 03     code = 3
# ->     12 0a     message = "bad sample"
# ->     1a 3d     details, 61 bytes:
# ->       0a 25     type_url = "type.googleapis.com/metrics.BadSample"
# ->       12 14     value, 20 bytes:
# ->         08 00     index = 0
# ->         12 04     field = "unit"
# ->         1a 0a     reason = "is not set"
```

</details>

Client đọc được `index 1`, `unit` và `is not set`, nên biết số đo thứ hai thiếu đơn vị. Client của mục 2.2 không biết gì về chi tiết, và vẫn nhận đúng mã cùng câu mô tả, vì hai thứ này có field riêng. Bốn chi tiết trong output:

- `accepted -1` là giá trị mà client đặt trước khi gọi. Handler đã đếm được 1, nhưng response chỉ được gửi khi status là `OK` ([method_handler.h dòng 177-180](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/support/method_handler.h#L177-L180)). Điều gì client phải biết khi có lỗi thì phải nằm trong status.
- Field cuối dài 104 byte: ba byte cho loại field và hai độ dài, 23 byte tên, một byte 0, và 77 byte của lớp vỏ. Byte 0 cho biết phần sau là byte thô (mục 3.5).
- Client không gửi SETTINGS `0xfe03` thì nhận cùng 77 byte đó dưới dạng base64, dài 103 ký tự.
- `type_url` trong `Any` ghi tên kiểu `metrics.BadSample`. Client dùng nó để biết phải parse 20 byte phía sau bằng class nào.

**Chi tiết quá dài.** Chi tiết là metadata, nên chịu giới hạn 8 KiB và 16 KiB của mục 3.5. Server trên chép lại tên số đo vào chi tiết khi tên dài quá 100 byte. Lab dưới đây gửi tên ngày càng dài, mỗi độ dài 500 lần:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The server repeats a name that is too long in the error details.
#   unshare --user --map-root-user --net --mount bash details_large.sh
. ./office.sh
. ./grpclab.sh
serve details_server.log 50051 ./details_server 0.0.0.0:50051
for bytes in 7000 9000 20000; do
    on_laptop ./details_client 198.51.100.10:50051 long $bytes 5 | sed 's/;  .*//'
done
stop_server
echo "lines in the log of the server: $(wc -l < details_server.log)"
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash details_large.sh
# -> name of 7000 bytes: INVALID_ARGUMENT 100 100 100 100 100 of 100 = 100.0 %
# -> name of 9000 bytes: INVALID_ARGUMENT 88 86 88 89 85 of 100 = 87.2 %
# ->   the others: status 8, error_details 9093 bytes
# ->     Stream removed (received metadata size exceeds soft limit (9349 vs. 8192)
# -> name of 20000 bytes: INVALID_ARGUMENT 0 0 0 0 0 of 100 = 0.0 %
# ->   the others: status 8, error_details 0 bytes
# ->     Stream removed (received metadata size exceeds hard limit (value length 20097 vs. 16384))
# -> lines in the log of the server: 0
```

</details>

Với tên dài 7000 byte, lời gọi nào cũng nhận đúng `INVALID_ARGUMENT`. Với 9000 byte, metadata dài 9349 byte, nên bị từ chối với xác suất (9349 - 8192) / 8192 = 14 %. Với 20000 byte thì không lời gọi nào nhận đúng. Khi bị từ chối, client thấy mã 8 thay cho mã 3 mà handler đã trả, và server không biết điều đó. Client nào thử lại khi gặp mã 8 sẽ gửi lại mãi một số đo sai. Vì vậy phải cắt ngắn mọi chuỗi lấy từ request trước khi đưa vào chi tiết.

**Dùng sai.** Server cuối cùng cố ý làm sai theo sáu cách:

<details>
<summary>Code (details_broken.cpp)</summary>

```cpp
// A server that uses error details wrongly. The name in the request of Latest picks
// the mistake. Every envelope holds one BadSample.
//   bash mkgrpc.sh status.proto details.proto details_broken.cpp
//   ./details_broken ADDRESS
#include <grpcpp/grpcpp.h>
#include <grpcpp/support/error_details.h>

#include <string>

#include "details.pb.h"
#include "metric_service.grpc.pb.h"
#include "status.pb.h"

google::rpc::Status envelope_with(int code) {
    metrics::BadSample bad;
    bad.set_field("unit");
    google::rpc::Status envelope;
    envelope.set_code(code);
    envelope.set_message("in the envelope");
    if (!envelope.add_details()->PackFrom(bad)) envelope.clear_details();
    return envelope;
}

grpc::Status from_envelope(int code) {
    grpc::Status status;
    grpc::SetErrorDetails(envelope_with(code), &status);
    return status;
}

class broken_service final : public metrics::MetricService::Service {
    grpc::Status Latest(grpc::ServerContext* context, const metrics::LatestRequest* request,
                        metrics::Sample* response) override {
        std::string name(request->name());
        std::string envelope = envelope_with(3).SerializeAsString();
        response->set_gauge(41.5);
        if (name == "no_details") return grpc::Status(grpc::StatusCode::NOT_FOUND, "text");
        if (name == "other_code") {
            return grpc::Status(grpc::StatusCode::NOT_FOUND, "text", envelope);
        }
        if (name == "no_envelope") {
            return grpc::Status(grpc::StatusCode::NOT_FOUND, "text", "just a string");
        }
        if (name == "code_99") return from_envelope(99);
        if (name == "code_0") return from_envelope(0);
        context->AddTrailingMetadata("grpc-status-details-bin", envelope);    // ok_by_hand
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    broken_service service;
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (details_broken.sh)</summary>

```bash
#!/bin/bash
# Wrong use of error details: what the client makes of it, and what the server sent.
#   unshare --user --map-root-user --net --mount bash details_broken.sh
. ./office.sh
. ./grpclab.sh
serve details_broken.log 50051 ./details_broken 0.0.0.0:50051
record 1500 details_broken.pcap
on_laptop ./details_client 198.51.100.10:50051 latest \
    no_details other_code no_envelope code_99 code_0 ok_by_hand
wait $capture
stop_server
echo
python3 - details_broken.pcap <<'END'
import sys
import h2grpc
for s in h2grpc.read_pcap(sys.argv[1]):
    for f in s.frames:
        if h2grpc.NAMES[s.src] == 'web' and f.name in ('HEADERS', 'DATA'):
            print(h2grpc.show(f)[:110])
END
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh status.proto details.proto details_broken.cpp
unshare --user --map-root-user --net --mount bash details_broken.sh
# -> no_details
# ->   gauge 0.0, grpc-status-details-bin in the trailing metadata: 0
# ->   status 5 "text", error_details 0 bytes
# ->   ExtractErrorDetails returns 0: code 0 "", 0 details
# ->   code 0 in the details is not the status 5
# -> other_code
# ->   gauge 0.0, grpc-status-details-bin in the trailing metadata: 1
# ->   status 5 "text", error_details 68 bytes
# ->   ExtractErrorDetails returns 0: code 3 "in the envelope", 1 details
# ->   code 3 in the details is not the status 5
# ->   BadSample: index 0, field unit, reason ""
# -> no_envelope
# ->   gauge 0.0, grpc-status-details-bin in the trailing metadata: 1
# ->   status 5 "text", error_details 13 bytes
# ->   ExtractErrorDetails returns 3: code 0 "", 0 details
# -> code_99
# ->   gauge 0.0, grpc-status-details-bin in the trailing metadata: 1
# ->   status 2 "in the envelope", error_details 68 bytes
# ->   ExtractErrorDetails returns 0: code 99 "in the envelope", 1 details
# ->   code 99 in the details is not the status 2
# ->   BadSample: index 0, field unit, reason ""
# -> code_0
# ->   gauge 41.5, grpc-status-details-bin in the trailing metadata: 0
# ->   status 0 "", error_details 0 bytes
# ->   ExtractErrorDetails returns 0: code 0 "", 0 details
# -> ok_by_hand
# ->   gauge 41.5, grpc-status-details-bin in the trailing metadata: 1
# ->   status 0 "", error_details 0 bytes
# ->   ExtractErrorDetails returns 0: code 0 "", 0 details
# ->
# -> HEADERS[1] 66 END_STREAM :status=200 grpc-status=5 grpc-message=text +1 field
# -> HEADERS[3] 117 END_STREAM :status=200 grpc-status=5 grpc-message=text grpc-status-details-bin="\x00\x08\x03\x1
# -> HEADERS[5] 62 END_STREAM :status=200 grpc-status=5 grpc-message=text grpc-status-details-bin="\x00just a strin
# -> HEADERS[7] 142 END_STREAM :status=200 grpc-status=2 grpc-message="in the envelope" grpc-status-details-bin="\x
# -> HEADERS[9] 48 :status=200 grpc-accept-encoding="identity, deflate, gzip" +1 field
# -> DATA[9] 14 message 9 bytes
# -> HEADERS[9] 15 END_STREAM grpc-status=0
# -> HEADERS[11] 3 :status=200 grpc-accept-encoding="identity, deflate, gzip" +1 field
# -> DATA[11] 14 message 9 bytes
# -> HEADERS[11] 96 END_STREAM grpc-status=0 grpc-status-details-bin="\x00\x08\x03\x12\x0fin the envelope\x1a/\x0a%
```

</details>

<div align="center">

| Ca | Server làm gì | Status ở client | `ExtractErrorDetails` cho |
|:---|:---|:---|:---|
| `no_details` | Không gửi chi tiết | 5 | `OK`, lớp vỏ rỗng |
| `other_code` | Status 5, lớp vỏ ghi mã 3 | 5 | `OK`, lớp vỏ có mã 3 |
| `no_envelope` | Gửi một chuỗi thay cho lớp vỏ | 5 | `INVALID_ARGUMENT`, vì không parse được |
| `code_99` | Lớp vỏ ghi mã 99 | 2 (`UNKNOWN`) | `OK`, lớp vỏ có mã 99 |
| `code_0` | Lớp vỏ ghi mã 0 | 0 (`OK`) | `OK`, lớp vỏ rỗng |
| `ok_by_hand` | Tự thêm trailer vào lời gọi thành công | 0 (`OK`) | `OK`, lớp vỏ rỗng |

</div>

- **Quên `set_code` biến lỗi thành thành công.** Với mã 0, `SetErrorDetails` tạo ra một status `OK` ([error_details.h dòng 61-72](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/support/error_details.h#L61-L72)). Client nhận response như bình thường, và chi tiết biến mất. Đây là lỗi nặng nhất trong bảng.
- **Client phải tự so hai mã.** Đặc tả cấm mã trong lớp vỏ trái với `grpc-status`, và bắt bên nhận kiểm tra ([PROTOCOL-HTTP2.md dòng 142-145](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L142-L145)). `ExtractErrorDetails` không làm việc đó. Dòng `code 3 in the details is not the status 5` là phép so của client trong lab.
- **`OK` của `ExtractErrorDetails` không có nghĩa là có chi tiết.** Chuỗi rỗng cũng là một message hợp lệ, nên hãy xem `error_details()` có rỗng không trước.

## 6. Deadline và hủy lời gọi

Deadline là thời điểm muộn nhất mà client còn chờ kết quả. gRPC không đặt deadline nào theo mặc định, nên một lời gọi có thể chờ mãi ([deadlines.md dòng 25-27](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/guides/deadlines.md?plain=1#L25-L27)). Vì vậy client nên đặt deadline cho mọi lời gọi. Khi deadline qua, hay khi client hủy lời gọi, cả hai bên đều biết lời gọi đã kết thúc. Nhưng thư viện không dừng được handler: handler phải tự xem lời gọi còn sống không.

### 6.1. Header grpc-timeout

Ứng dụng đưa cho `set_deadline` một thời điểm tuyệt đối ([client_context.h dòng 279-280](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/client_context.h#L279-L280)). Trên dây, client gửi thời gian còn lại trong field `grpc-timeout`: tối đa 8 chữ số, rồi một chữ chỉ đơn vị ([PROTOCOL-HTTP2.md dòng 31-39](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L31-L39)). Đồng hồ của hai máy có thể lệch nhau, và gửi khoảng thời gian thì không phụ thuộc vào độ lệch đó ([deadlines.md dòng 61-63](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/guides/deadlines.md?plain=1#L61-L63)). Sáu đơn vị là `H`, `M`, `S`, `m`, `u` và `n`, từ giờ xuống nano giây. Chữ `M` là phút, chữ `m` là mili giây.

Lab dưới đây gọi `Latest` với nhiều deadline, rồi so header trong capture với cùng quy tắc làm tròn viết lại bằng Python. Phần thứ hai lặp lại bốn deadline nằm sát ranh giới giữa hai kết quả, mỗi deadline trên 20 kết nối. Hai phần cuối gửi các deadline gần nhau trên cùng một kết nối:

<details>
<summary>Code (timeout_server.cpp)</summary>

```cpp
// Latest tells the client what the server made of grpc-timeout: time_ms is the server's
// deadline (Unix time in ms), gauge the ms left when the handler starts. A call without
// a deadline gets neither.
//   bash mkgrpc.sh timeout_server.cpp && ./timeout_server 0.0.0.0:50051
#include <grpcpp/grpcpp.h>

#include <chrono>

#include "metric_service.grpc.pb.h"

using std::chrono::system_clock;

class timeout_service final : public metrics::MetricService::Service {
    grpc::Status Latest(grpc::ServerContext* context, const metrics::LatestRequest* request,
                        metrics::Sample* response) override {
        response->set_name(request->name());
        system_clock::time_point deadline = context->deadline();
        if (deadline == system_clock::time_point::max()) return grpc::Status::OK;
        std::chrono::duration<double, std::milli> left = deadline - system_clock::now();
        std::chrono::duration<double, std::milli> unix_time = deadline.time_since_epoch();
        response->set_time_ms(static_cast<int64_t>(unix_time.count()));
        response->set_gauge(left.count());
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    timeout_service service;
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (timeout_client.cpp)</summary>

```cpp
// One connection, one Latest call per deadline. The first call has no deadline and
// opens the connection; the others have the deadlines of the command line in ms. The
// name in each request says what was asked for, so a capture explains itself. Prints
// how much later the server's deadline is (both programs read the same clock here).
//   bash mkgrpc.sh timeout_client.cpp && ./timeout_client ADDRESS MS...
#include <grpcpp/grpcpp.h>

#include <chrono>
#include <cstdio>
#include <string>

#include "metric_service.grpc.pb.h"

using std::chrono::system_clock;

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    auto channel = grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials());
    auto stub = metrics::MetricService::NewStub(channel);
    metrics::LatestRequest request;
    metrics::Sample sample;
    grpc::ClientContext first;                // no set_deadline: may wait forever
    request.set_name("none");
    if (!stub->Latest(&first, request, &sample).ok()) return 1;
    for (int i = 2; i < argc; i++) {
        grpc::ClientContext context;
        request.set_name(argv[i]);
        auto deadline = system_clock::now() + std::chrono::milliseconds(std::stoll(argv[i]));
        context.set_deadline(deadline);
        if (!stub->Latest(&context, request, &sample).ok()) return 1;
        std::chrono::duration<double, std::milli> unix_time = deadline.time_since_epoch();
        printf("asked %5s ms: %7.1f ms left at the server, its deadline is %3.0f ms later\n",
               argv[i], sample.gauge(), sample.time_ms() - unix_time.count());
    }
}
```

</details>

<details>
<summary>Code (timeout_table.py)</summary>

```python
# Compares the grpc-timeout headers in captures with the rounding rules of gRPC 1.86.1
# (src/core/lib/transport/timeout_encoding.cc), written here a second time.
#   python3 timeout_table.py FILE.pcap            one line per call
#   python3 timeout_table.py --count FILE.pcap... how often each value was sent
# The request name says what the client asked for, in ms. Needs h2grpc.py.
import collections
import sys
import h2grpc

UNIT_MS = {'n': 1e-6, 'u': 1e-3, 'm': 1, 'S': 1000, 'M': 60000, 'H': 3600000}

def up(value, step):                          # rounded up to a multiple of step
    return (value + step - 1) // step * step

def encode(ms):                               # the time left, in whole ms -> grpc-timeout
    if ms <= 0:
        return '1n'
    if ms < 1000:
        return '%dm' % ms
    for limit, step in (10000, 10), (100000, 100):
        if ms < limit:
            ms = up(ms, step)
            if ms % 1000:
                return '%dm' % ms
            break                             # whole seconds
    seconds = up(ms, 1000) // 1000
    for limit, step in (1000, 1), (10000, 10), (100000, 100):
        if seconds < limit:
            seconds = up(seconds, step)
            if seconds % 60:
                return '%dS' % seconds
            break                             # whole minutes
    minutes = up(seconds, 60) // 60
    for limit, step in (1000, 1), (10000, 10), (100000, 100):
        if minutes < limit:
            minutes = up(minutes, step)
            if minutes % 60:
                return '%dM' % minutes
            break                             # whole hours
    return '%dH' % min(up(minutes, 60) // 60, 27000)

def calls(name):                              # -> [(asked, grpc-timeout, its HPACK part)]
    sent = {}                                 # stream -> grpc-timeout, HPACK part
    found = []
    for s in h2grpc.read_pcap(name):
        if h2grpc.NAMES[s.src] != 'laptop':
            continue
        for f in s.frames:
            if f.name == 'HEADERS':
                sent[f.sid] = next(((p[4], p) for p in f.parts if p[3] == 'grpc-timeout'),
                                   ('-', None))
            if f.name == 'DATA' and f.content:
                asked = f.content[7:].decode()            # after prefix, tag and length
                found.append((asked,) + sent[f.sid])
    return found

def table(name):
    print('%12s  %-12s  %-8s  %15s  %7s  %s' % ('asked ms', 'by the rules', 'sent',
                                                'sent - asked ms', '', 'HPACK'))
    for asked, value, part in calls(name):
        if part is None:
            print('%12s  %-12s  %s' % (asked, '-', 'no grpc-timeout'))
            continue
        ms = int(asked)
        more = int(value[:-1]) * UNIT_MS[value[-1]] - ms
        print('%12d  %-12s  %-8s  %+15d  %+6.2f%%  %2d B, %s' % (
            ms, encode(ms), value, more, 100 * more / ms, len(part[1]), part[2]))

def count(names):
    values = collections.defaultdict(collections.Counter)
    for name in names:
        for asked, value, _ in calls(name):
            values[asked][value] += 1
    for asked, seen in values.items():
        if asked == 'none':
            continue
        ms = int(asked)
        print('%8d ms: %-22s  by the rules %s for %d ms left, %s for %d' % (
            ms, ', '.join('%2d x %s' % (n, v) for v, n in sorted(seen.items())),
            encode(ms), ms, encode(ms + 1), ms + 1))

if sys.argv[1] == '--count':
    count(sys.argv[2:])
else:
    table(sys.argv[1])
```

</details>

<details>
<summary>Code (timeout_header.sh)</summary>

```bash
#!/bin/bash
# The header grpc-timeout: one deadline per branch of the rounding rules, then values on a
# border between two results (20 connections), then the reuse of an earlier value.
#   unshare --user --map-root-user --net --mount bash timeout_header.sh
. ./office.sh
. ./grpclab.sh
serve timeout_server.log 50051 ./timeout_server 0.0.0.0:50051
record 2000 timeout_rules.pcap
on_laptop ./timeout_client 198.51.100.10:50051 1234 1995 12345 99850 100500 119500 1000500 \
    3595000 10000500 86350000 100000500 600030000 6000030000 157680000000 > /dev/null
wait $capture
for run in $(seq 20); do
    record 700 timeout_border_$run.pcap
    on_laptop ./timeout_client 198.51.100.10:50051 250 999 5000 3600000 > /dev/null
    wait $capture
done
for list in "9995 9795 9595 10195" "9995 9705 9695"; do
    record 1000 "timeout_reuse_${list// /_}.pcap"
    on_laptop ./timeout_client 198.51.100.10:50051 $list > "timeout_reuse_${list// /_}.log"
    wait $capture
done
stop_server
python3 timeout_table.py timeout_rules.pcap
echo
python3 timeout_table.py --count timeout_border_{1..20}.pcap
for list in 9995_9795_9595_10195 9995_9705_9695; do
    echo
    python3 timeout_table.py timeout_reuse_$list.pcap
    cat timeout_reuse_$list.log
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh timeout_server.cpp timeout_client.cpp
unshare --user --map-root-user --net --mount bash timeout_header.sh
# ->     asked ms  by the rules  sent      sent - asked ms           HPACK
# ->         none  -             no grpc-timeout
# ->         1234  1240m         1240m                  +6   +0.49%  20 B, literal new name added
# ->         1995  2S            2S                     +5   +0.25%  17 B, literal new name added
# ->        12345  12400m        12400m                +55   +0.45%  21 B, literal new name added
# ->        99850  99900m        99900m                +50   +0.05%  21 B, literal new name added
# ->       100500  101S          101S                 +500   +0.50%  19 B, literal new name added
# ->       119500  2M            2M                   +500   +0.42%  17 B, literal new name added
# ->      1000500  1010S         1010S               +9500   +0.95%  20 B, literal new name added
# ->      3595000  1H            1H                  +5000   +0.14%  17 B, literal new name added
# ->     10000500  10100S        10100S             +99500   +0.99%  21 B, literal new name added
# ->     86350000  24H           24H                +50000   +0.06%  18 B, literal new name added
# ->    100000500  1670M         1670M             +199500   +0.20%  20 B, literal new name added
# ->    600030000  10100M        10100M           +5970000   +0.99%  21 B, literal new name added
# ->   6000030000  1667H         1667H            +1170000   +0.02%  20 B, literal new name added
# -> 157680000000  27000H        27000H       -60480000000  -38.36%  21 B, literal new name added
# ->
# ->      250 ms:  1 x 250m, 19 x 251m    by the rules 250m for 250 ms left, 251m for 251
# ->      999 ms: 18 x 1S,  2 x 999m      by the rules 999m for 999 ms left, 1S for 1000
# ->     5000 ms: 18 x 5010m,  2 x 5S     by the rules 5S for 5000 ms left, 5010m for 5001
# ->  3600000 ms:  1 x 1H, 19 x 3610S     by the rules 1H for 3600000 ms left, 3610S for 3600001
# ->
# ->     asked ms  by the rules  sent      sent - asked ms           HPACK
# ->         none  -             no grpc-timeout
# ->         9995  10S           10S                    +5   +0.05%  18 B, literal new name added
# ->         9795  9800m         10S                  +205   +2.09%   1 B, indexed 62
# ->         9595  9600m         9600m                  +5   +0.05%  20 B, literal new name added
# ->        10195  10200m        10200m                 +5   +0.05%  21 B, literal new name added
# -> asked  9995 ms:  9999.1 ms left at the server, its deadline is  14 ms later
# -> asked  9795 ms:  9999.0 ms left at the server, its deadline is 214 ms later
# -> asked  9595 ms:  9599.1 ms left at the server, its deadline is  14 ms later
# -> asked 10195 ms: 10199.1 ms left at the server, its deadline is  14 ms later
# ->
# ->     asked ms  by the rules  sent      sent - asked ms           HPACK
# ->         none  -             no grpc-timeout
# ->         9995  10S           10S                    +5   +0.05%  18 B, literal new name added
# ->         9705  9710m         10S                  +295   +3.04%   1 B, indexed 62
# ->         9695  9700m         9700m                  +5   +0.05%  20 B, literal new name added
# -> asked  9995 ms:  9999.4 ms left at the server, its deadline is  14 ms later
# -> asked  9705 ms:  9999.5 ms left at the server, its deadline is 304 ms later
# -> asked  9695 ms:  9699.7 ms left at the server, its deadline is  14 ms later
```

</details>

Cột `asked` là deadline mà ứng dụng xin, cột `sent` là giá trị trên dây. Thư viện luôn làm tròn lên, và bước làm tròn lớn dần theo thời gian còn lại ([timeout_encoding.cc dòng 166-230](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/transport/timeout_encoding.cc#L166-L230)):

<div align="center">

| Thời gian còn lại | Làm tròn lên bội của | Ví dụ trong output |
|:---|:---|:---|
| Dưới 1 giây | 1 ms | 250 ms thành `250m` hay `251m` |
| 1 tới 10 giây | 10 ms | 1234 ms thành `1240m` |
| 10 tới 100 giây | 100 ms | 12345 ms thành `12400m` |
| 100 tới 1000 giây | 1 giây | 100500 ms thành `101S` |
| 1000 tới 10000 giây | 10 giây | 1000500 ms thành `1010S` |
| 10000 tới 100000 giây | 100 giây | 10000500 ms thành `10100S` |
| Trên 100000 giây, tới 10000 phút | 10 phút | 100000500 ms thành `1670M` |
| 10000 tới 100000 phút | 100 phút | 600030000 ms thành `10100M` |
| Trên 100000 phút | 1 giờ, tối đa 27000 giờ | 6000030000 ms thành `1667H` |

</div>

Kết quả nào chia hết cho đơn vị lớn hơn thì được ghi bằng đơn vị đó. Vì vậy 1995 ms thành `2S`, và 3595 giây thành `1H`. Từ 1 giây trở lên, phần thêm vào luôn dưới 1 %. Dòng cuối là ngoại lệ: 5 năm bị cắt xuống 27000 giờ, ngắn hơn deadline thật.

**Deadline tròn số nằm ngay trên ranh giới.** Ứng dụng xin 5000 ms, nhưng header thường là `5010m`. Thư viện làm tròn deadline lên mili giây ([channel.cc dòng 169](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/surface/channel.cc#L169)) và làm tròn đồng hồ xuống ([time.cc dòng 42-44](https://github.com/grpc/grpc/blob/v1.86.1/src/core/util/time.cc#L42-L44)), nên thời gian còn lại thường là 5001 ms, và số đó làm tròn thành 5010. Trong 20 kết nối, 18 lần header là `5010m`, 2 lần là `5S`. Với 1 giờ, 19 lần là `3610S`. Đây không phải lỗi của client.

**Dùng lại giá trị cũ.** Mỗi kết nối nhớ năm giá trị gần nhất đã gửi. Khi giá trị mới ngắn hơn một giá trị cũ và chênh lệch dưới 3 %, client gửi lại giá trị cũ, vì giá trị đó chỉ tốn một byte trong HPACK ([hpack_encoder.cc dòng 540-551](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/hpack_encoder.cc#L540-L551)). Chênh lệch được tính từ hai giá trị đã làm tròn và chia cho giá trị cũ ([timeout_encoding.cc dòng 52-61](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/transport/timeout_encoding.cc#L52-L61)). Trong output, 9795 ms được gửi thành `10S`, còn 9595 ms thì không, vì chênh lệch đã là 4 %. Hai ca cuối nằm ở hai bên ranh giới. 9705 ms làm tròn thành 9710, kém 10000 là 2.9 %, nên được gửi thành `10S`. 9695 ms làm tròn thành 9700, kém đúng 3 %, nên không. Cột phần trăm của lab chia cho deadline mà ứng dụng xin, vì vậy ca 9705 ms ghi 3.04 %. Client chỉ dùng lại giá trị dài hơn, để server không hết giờ trước client. Deadline ở server vì vậy muộn hơn ở client 214 ms trong ca 9795 ms. Các ca không dùng lại chỉ muộn hơn 14 ms: 10 ms trên đường và phần làm tròn.

Chiều ngược lại, server lấy đồng hồ của nó lúc nhận header, cộng thời gian trong header, và được deadline của nó ([metadata_batch.cc dòng 185-192](https://github.com/grpc/grpc/blob/v1.86.1/src/core/call/metadata_batch.cc#L185-L192)). Lab dưới đây gửi header bằng tay, với mọi đơn vị:

<details>
<summary>Code (timeout_raw.py)</summary>

```python
# Sends grpc-timeout in every unit by hand and prints how much time the handler of
# timeout_server has left when it starts: five calls per value, min and max.
#   python3 timeout_raw.py ADDRESS
# Needs h2grpc.py.
import struct
import sys
import h2grpc

FIELDS = [(':method', 'POST'), (':scheme', 'http'), (':path', '/metrics.MetricService/Latest'),
          (':authority', 'lab'), ('te', 'trailers'), ('content-type', 'application/grpc')]

def time_left(sample):                        # gauge: the last field, tag 29 and a double
    if sample[-9:-8] != b'\x29':
        return None
    return struct.unpack('<d', sample[-8:])[0]

c = h2grpc.connect(sys.argv[1], 50051)
c.send(h2grpc.PREFACE, h2grpc.settings())
c.read(until='SETTINGS')
c.send(h2grpc.settings(ack=True))
sid = 1
for value in '100m', '100000u', '100000000n', '100001u', '2S', '1M', '1H', None:
    fields = FIELDS + ([('grpc-timeout', value)] if value else [])
    left = []
    for _ in range(5):
        c.send(h2grpc.headers(sid, fields),
               h2grpc.data(sid, h2grpc.message(b'\x0a\x03raw'), end=True))
        c.read(until=sid)
        left.append(time_left(c.reader.streams[sid].messages[0][1]))
        sid += 2
    if value is None:
        print('no grpc-timeout: no deadline in %d of 5 calls' % left.count(None))
    else:
        print('grpc-timeout: %-10s  %9.1f to %9.1f ms left' % (value, min(left), max(left)))
```

</details>

<details>
<summary>Code (timeout_raw.sh)</summary>

```bash
#!/bin/bash
# Runs timeout_raw.py on the laptop against ./timeout_server on web.
#   unshare --user --map-root-user --net --mount bash timeout_raw.sh
. ./office.sh
. ./grpclab.sh
serve timeout_server.log 50051 ./timeout_server 0.0.0.0:50051
on_laptop python3 timeout_raw.py 198.51.100.10
stop_server
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash timeout_raw.sh
# -> grpc-timeout: 100m             99.0 to      99.7 ms left
# -> grpc-timeout: 100000u          99.0 to      99.6 ms left
# -> grpc-timeout: 100000000n       98.9 to      99.2 ms left
# -> grpc-timeout: 100001u         100.0 to     100.6 ms left
# -> grpc-timeout: 2S             1998.9 to    1999.5 ms left
# -> grpc-timeout: 1M            59999.1 to   59999.8 ms left
# -> grpc-timeout: 1H          3599998.9 to 3599999.7 ms left
# -> no grpc-timeout: no deadline in 5 of 5 calls
```

</details>

`100m`, `100000u` và `100000000n` cho cùng một deadline. `100001u` cho thêm 1 ms, vì server làm tròn micro giây và nano giây lên mili giây ([timeout_encoding.cc dòng 259-267](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/transport/timeout_encoding.cc#L259-L267)). Không có header thì không có deadline ([PROTOCOL-HTTP2.md dòng 62](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md?plain=1#L62)).

Giá trị `100000000n` có 9 chữ số, dài hơn mức 8 chữ số của đặc tả. C-core vẫn đọc giá trị có 9 chữ số, như trong bảng ở mục 3.7. Từ 10 chữ số, trừ 1000000000, nó coi như không có deadline ([timeout_encoding.cc dòng 243-249](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/transport/timeout_encoding.cc#L243-L249)). Vì vậy `1234567890m` ở mục 3.7 không bị từ chối, mà thành một lời gọi không có deadline.

### 6.2. Hết deadline

Khi deadline qua, client không chờ server. Đồng hồ của chính nó kết thúc lời gọi với `DEADLINE_EXCEEDED` ([call.cc dòng 404-411](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/surface/call.cc#L404-L411)), rồi nó gửi `RST_STREAM CANCEL`. Server có đồng hồ riêng, đặt theo `grpc-timeout`. Trong lab dưới đây, việc của handler dài hơn deadline. Một kiểu handler xem `IsCancelled()` mỗi 5 ms, kiểu kia thì không xem:

<details>
<summary>Code (slow_server.cpp)</summary>

```cpp
// Latest with work that takes time. The name says how long, in ms, and what the
// handler does about the end of the call:
//   work_300      looks at IsCancelled() every 5 ms and stops when it is true
//   stubborn_300  does not look, works to the end
//   cancel_300    cancels the call itself after 300 ms
// Every line of the log has the name and the time since the start of that handler.
//   bash mkgrpc.sh slow_server.cpp && ./slow_server 0.0.0.0:50051
#include <grpcpp/grpcpp.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>

#include "metric_service.grpc.pb.h"

using std::chrono::steady_clock;
using std::chrono::system_clock;
using ms = std::chrono::duration<double, std::milli>;

void log_line(const std::string& name, steady_clock::time_point start, const std::string& text) {
    printf("%-13s %6.1f ms  %s\n", name.c_str(), ms(steady_clock::now() - start).count(),
           text.c_str());
    fflush(stdout);
}

std::string time_left(const grpc::ServerContext& context) {
    if (context.deadline() == system_clock::time_point::max()) return "no deadline";
    ms left = context.deadline() - system_clock::now();
    return std::to_string(std::lround(left.count())) + " ms left";
}

class slow_service final : public metrics::MetricService::Service {
    grpc::Status Latest(grpc::ServerContext* context, const metrics::LatestRequest* request,
                        metrics::Sample* response) override {
        steady_clock::time_point start = steady_clock::now();
        std::string name(request->name());
        size_t underscore = name.find('_');
        std::string kind = name.substr(0, underscore);
        std::chrono::milliseconds work(std::stoi(name.substr(underscore + 1)));
        std::chrono::milliseconds step(5);
        log_line(name, start, "start, " + time_left(*context));
        for (auto next = start + step; next <= start + work; next += step) {
            std::this_thread::sleep_until(next);              // one step of the work
            if (kind == "work" && context->IsCancelled()) {
                log_line(name, start, "IsCancelled() is true, stops");
                return grpc::Status(grpc::StatusCode::CANCELLED, "stopped");
            }
        }
        if (kind == "cancel") {
            context->TryCancel();
            log_line(name, start, "TryCancel()");
        }
        std::string cancelled = context->IsCancelled() ? "true" : "false";
        log_line(name, start, "work done, returns OK, IsCancelled() is " + cancelled);
        response->set_name(name);
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    slow_service service;
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (slow_client.cpp)</summary>

```cpp
// Latest calls with a deadline, one after another on one connection. The connection is
// open before the first call. Prints the time since the start of the call and its status.
// Needs stream_log.h from the streaming labs.
//   bash mkgrpc.sh slow_client.cpp && ./slow_client ADDRESS DEADLINE_MS NAME...
#include <string>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

int main(int argc, char** argv) {
    if (argc < 4) return 1;
    auto channel = grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials());
    auto stub = metrics::MetricService::NewStub(channel);
    channel->WaitForConnected(std::chrono::system_clock::now() + std::chrono::seconds(5));
    for (int i = 3; i < argc; i++) {
        grpc::ClientContext context;
        metrics::LatestRequest request;
        request.set_name(argv[i]);
        metrics::Sample sample;
        begin_call(&context, std::stoi(argv[2]));
        grpc::Status status = stub->Latest(&context, request, &sample);
        print_line(status_text(status));
    }
}
```

</details>

<details>
<summary>Code (slow_times.py)</summary>

```python
# When each side learns that a call is over. One line per call, then median and min-max
# per request name. All times in ms since the request HEADERS left the laptop.
#   python3 slow_times.py LAPTOP.pcap WEB.pcap SERVER.log CLIENT.log...
# client: the call returned (from the client's log: since the start of the call, which is
# a fraction of a ms earlier). leaves, arrives: the client's RST_STREAM, or the FIN of a
# client that was killed. answers: the server sent the status. handler: it ended (time in
# the server's log plus the arrival of the request; the handler starts a few tenths of a ms
# after the arrival, so this is a little too early). Needs h2grpc.py.
import re
import statistics
import sys
import h2grpc

COLUMNS = 'client', 'leaves', 'arrives', 'answers', 'handler'

def calls(name):                              # -> one dict of times in ns per call
    found = {}                                # (connection, stream) -> call
    for s in h2grpc.read_pcap(name):
        up = h2grpc.NAMES[s.src] == 'laptop'
        for f in s.frames:
            call = found.setdefault((s.conn, f.sid), {}) if f.type in (0, 1, 3) else {}
            if f.name == 'HEADERS' and up:
                call['start'] = s.ns
            if f.name == 'DATA' and up:
                call['name'] = f.content[7:].decode()     # after prefix, tag and length
            if f.name == 'RST_STREAM' and up:
                call['sign'] = s.ns
            if f.name == 'HEADERS' and not up and f.flags & 1:
                call['answers'] = s.ns
        if up and s.flags & 1:                # FIN: news only for calls that are still open
            for (conn, _), call in found.items():
                if conn == s.conn and 'sign' not in call and 'answers' not in call:
                    call['sign'] = s.ns
    return list(found.values())

laptop, web = calls(sys.argv[1]), calls(sys.argv[2])
ends = {}                                     # name -> times in the handler, in order
for line in open(sys.argv[3], errors='replace'):
    m = re.match(r'(\w+) +([\d.]+) ms  (IsCancelled|work done)', line)
    if m:
        ends.setdefault(m[1], []).append(float(m[2]))
returned = []
for name in sys.argv[4:]:
    returned += [float(line.split()[0]) for line in open(name) if 'TryCancel()' not in line]

rows = {}                                     # name -> rows of times, None: no such event
for here, there in zip(laptop, web, strict=True):
    start = here['start']
    ms = lambda call, key: (call[key] - start) / 1e6 if key in call else None
    row = [returned.pop(0) if returned else None, ms(here, 'sign'), ms(there, 'sign'),
           ms(there, 'answers'), ms(there, 'start') + ends[here['name']].pop(0)]
    rows.setdefault(here['name'], []).append(row)

def line(label, cells):
    print(('%-14s' % label + ''.join('%15s' % c for c in cells)).rstrip())

line('', COLUMNS)
for name, table in rows.items():
    for row in table:
        line(name, ['-' if t is None else '%.1f' % t for t in row])
    columns = [[t for t in column if t is not None] for column in zip(*table)]
    line('  median', ['%.1f' % statistics.median(c) if c else '-' for c in columns])
    line('  min-max', ['%.1f-%.1f' % (min(c), max(c)) if c else '-' for c in columns])
```

</details>

<details>
<summary>Code (slow_lab.sh)</summary>

```bash
# What the scripts slow_*.sh share. They start with
#   . ./office.sh; . ./grpclab.sh; . ./slow_lab.sh
#   record_both MS NAME          capture on both ends: NAME_laptop.pcap, NAME_web.pcap
#   report NAME CLIENT.log       wait for the captures, stop the server (its log is
#                                NAME.log), print the frames of the first call and the times
record_both() {
    ./capture web:eth0 "$1" "$2_web.pcap" &
    web_capture=$!
    record "$1" "$2_laptop.pcap"
}

report() {
    wait $capture $web_capture
    stop_server
    grep -a '^[a-z]*_[0-9]' "$1.log" | head -2                # the handler of the first call
    python3 call_frames.py "$1_laptop.pcap" "$1_web.pcap" 1
    echo
    python3 slow_times.py "$1_laptop.pcap" "$1_web.pcap" "$1.log" "$2"
}
```

</details>

<details>
<summary>Code (slow_deadline.sh)</summary>

```bash
#!/bin/bash
# The deadline passes while the handler works: five runs with 100 ms, five with 1234 ms.
#   unshare --user --map-root-user --net --mount bash slow_deadline.sh
. ./office.sh
. ./grpclab.sh
. ./slow_lab.sh
serve slow_deadline.log 50051 ./slow_server 0.0.0.0:50051
record_both 14500 slow_deadline
for run in 1 2 3 4 5; do
    on_laptop ./slow_client 198.51.100.10:50051 100 work_300 stubborn_300
    sleep 0.4                                 # the stubborn handler ends
done > slow_client_100.log
for run in 1 2 3 4 5; do
    on_laptop ./slow_client 198.51.100.10:50051 1234 work_2000
done > slow_client_1234.log
wait $capture $web_capture
stop_server
echo '$ ./slow_client 198.51.100.10:50051 100 work_300 stubborn_300'
head -2 slow_client_100.log
head -4 slow_deadline.log
echo
echo '$ ./slow_client 198.51.100.10:50051 1234 work_2000'
head -1 slow_client_1234.log
grep -m 2 work_2000 slow_deadline.log
echo
python3 call_frames.py slow_deadline_laptop.pcap slow_deadline_web.pcap 1 2 11
echo
python3 slow_times.py slow_deadline_laptop.pcap slow_deadline_web.pcap slow_deadline.log \
    slow_client_100.log slow_client_1234.log
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh slow_server.cpp slow_client.cpp
unshare --user --map-root-user --net --mount bash slow_deadline.sh
# -> $ ./slow_client 198.51.100.10:50051 100 work_300 stubborn_300
# ->   102.8 ms  DEADLINE_EXCEEDED: Deadline Exceeded
# ->   102.5 ms  DEADLINE_EXCEEDED: Deadline Exceeded
# -> work_300         0.0 ms  start, 100 ms left
# -> stubborn_300     0.0 ms  start, 100 ms left
# -> work_300       105.1 ms  IsCancelled() is true, stops
# -> stubborn_300   300.1 ms  work done, returns OK, IsCancelled() is true
# ->
# -> $ ./slow_client 198.51.100.10:50051 1234 work_2000
# ->  1235.7 ms  DEADLINE_EXCEEDED: Deadline Exceeded
# -> work_2000        0.0 ms  start, 1240 ms left
# -> work_2000     1240.1 ms  IsCancelled() is true, stops
# ->
# ->  laptop        web
# -> call 1
# ->     0.0 ->    10.0   HEADERS 238 :path=/metrics.MetricService/Latest
# ->     0.0 ->    10.0   DATA 15 END_STREAM message 10 bytes work_300
# ->   102.1 ->   112.2   RST_STREAM 4 CANCEL
# -> call 2
# ->     0.0 ->    10.0   HEADERS 9 :path=/metrics.MetricService/Latest
# ->     0.0 ->    10.0   DATA 19 END_STREAM message 14 bytes stubborn_300
# ->   102.3 ->   112.4   RST_STREAM 4 CANCEL
# -> call 11
# ->     0.0 ->    10.0   HEADERS 239 :path=/metrics.MetricService/Latest
# ->     0.0 ->    10.0   DATA 16 END_STREAM message 11 bytes work_2000
# ->  1235.6 ->  1245.6   RST_STREAM 4 CANCEL
# ->
# ->                        client         leaves        arrives        answers        handler
# -> work_300                102.8          102.1          112.2              -          115.1
# -> work_300                102.4          102.2          112.3              -          115.1
# -> work_300                102.3          102.1          112.1              -          115.1
# -> work_300                102.7          102.5          112.6          112.1          115.1
# -> work_300                102.7          102.5          112.6          112.8          115.1
# ->   median                102.7          102.2          112.3          112.4          115.1
# ->   min-max         102.3-102.8    102.1-102.5    112.1-112.6    112.1-112.8    115.1-115.1
# -> stubborn_300            102.5          102.3          112.4              -          310.1
# -> stubborn_300            102.4          102.3          112.3          112.3          310.1
# -> stubborn_300            102.3          102.2          112.2          112.3          310.1
# -> stubborn_300            102.4          102.2          112.3              -          310.1
# -> stubborn_300            102.6          102.4          112.5              -          310.0
# ->   median                102.4          102.3          112.3          112.3          310.1
# ->   min-max         102.3-102.6    102.2-102.4    112.2-112.5    112.3-112.3    310.0-310.1
# -> work_2000              1235.7         1235.6         1245.6              -         1250.1
# -> work_2000              1236.2         1235.9         1246.0              -         1250.1
# -> work_2000              1236.3         1236.1         1246.1              -         1250.1
# -> work_2000              1236.2         1235.9         1246.0              -         1250.1
# -> work_2000              1236.3         1236.1         1246.1              -         1250.1
# ->   median               1236.2         1235.9         1246.0              -         1250.1
# ->   min-max       1235.7-1236.3  1235.6-1236.1  1245.6-1246.1              -  1250.1-1250.1
```

</details>

Bảng cuối tính theo mili giây từ lúc request rời `laptop`: client trả về, RST_STREAM rời `laptop`, RST_STREAM tới `web`, server tự gửi status, và handler kết thúc. Dấu `-` là không có sự kiện đó. Hình dưới đây vẽ trung vị của ca 100 ms:

<p align="center">
  <img src="images/deadline_timers.svg" alt="Với deadline 100 ms, client trả về lúc 102.7 ms, lời gọi hết ở server lúc 112.3 ms, handler có xem IsCancelled dừng lúc 115.1 ms, handler không xem làm tới 310.1 ms">
</p>

- **Client trả về sau 102.3 tới 102.8 ms**, không phải đúng 100 ms. Deadline được làm tròn lên mili giây, và timer của thư viện cộng thêm 1 ms ([utils.cc dòng 41-47](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/event_engine/utils.cc#L41-L47)).
- **Ở server, hai sự kiện xảy ra gần cùng lúc.** Đồng hồ của server bắt đầu muộn hơn 10 ms, và RST_STREAM cũng cần 10 ms để tới nơi. Trong bảng, cột `answers` có số khi đồng hồ của server thắng, và là `-` khi RST_STREAM thắng. Với deadline 1234 ms, header là `1240m`, nên RST_STREAM tới trước cả năm lần.
- **Handler có xem `IsCancelled()` dừng ở 115.1 ms**, trong lần xem kế tiếp sau khi lời gọi kết thúc.
- **Handler không xem làm việc đủ 300 ms.** 198 ms cuối là làm cho một lời gọi đã kết thúc. Nó trả `OK`, nhưng không có frame nào mang kết quả đó đi. Thư viện không có cách nào ngắt một handler đang chạy ([cancellation.md dòng 37-42](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/guides/cancellation.md?plain=1#L37-L42)).

**Hai cách server biết lời gọi đã hết.** Đồng hồ của server và RST_STREAM đều đủ để kết thúc lời gọi ở server. Lab dưới đây tách riêng từng cách. Phần đầu dừng process client bằng SIGSTOP trước khi hết deadline, nên client không gửi được gì. Phần sau dùng một client viết tay, báo timeout 5 giây rồi gửi RST_STREAM sau 103 ms:

<details>
<summary>Code (slow_raw.py)</summary>

```python
# A hand-written client that gives a call up long before its deadline: grpc-timeout is 5S,
# RST_STREAM CANCEL follows after 103 ms. Five calls on one connection.
#   python3 slow_raw.py ADDRESS
# Needs h2grpc.py and ./slow_server. Prints what the server sends on each stream.
import sys
import time
import h2grpc

FIELDS = [(':method', 'POST'), (':scheme', 'http'), (':path', '/metrics.MetricService/Latest'),
          (':authority', 'lab'), ('te', 'trailers'), ('content-type', 'application/grpc'),
          ('grpc-timeout', '5S')]
CANCEL = 8

c = h2grpc.connect(sys.argv[1], 50051)
c.send(h2grpc.PREFACE, h2grpc.settings())
c.read(until='SETTINGS')
c.send(h2grpc.settings(ack=True))
for sid in 1, 3, 5, 7, 9:
    c.send(h2grpc.headers(sid, FIELDS),
           h2grpc.data(sid, h2grpc.message(b'\x0a\x09work_1000'), end=True))
    time.sleep(0.103)                         # arrives between two looks of the handler
    c.send(h2grpc.rst_stream(sid, CANCEL))
    answer = [f for f in c.read(until=sid, idle=0.3) if f.sid == sid]
    print('stream %d: %d frames from the server' % (sid, len(answer)))
```

</details>

<details>
<summary>Code (slow_stopped.sh)</summary>

```bash
#!/bin/bash
# What tells the server that the call is over? First only its own timer can: the client
# process is frozen before the deadline and goes on 600 ms later. Then only RST_STREAM
# can: the timeout is 5 s and the client gives up after 103 ms. GRPC_TRACE=call logs a
# line when a deadline timer fires.
#   unshare --user --map-root-user --net --mount bash slow_stopped.sh
. ./office.sh
. ./grpclab.sh
. ./slow_lab.sh

fired() {                                     # how many deadline timers, from a trace
    grep -a -c 'deadline expired' "$1" || true
}

export GRPC_TRACE=call GRPC_VERBOSITY=debug

echo '$ ./slow_client 198.51.100.10:50051 400 work_1000        frozen from 200 ms to 800 ms'
serve slow_stopped.log 50051 ./slow_server 0.0.0.0:50051
record_both 5500 slow_stopped
for run in 1 2 3 4 5; do
    ip netns exec laptop ./slow_client 198.51.100.10:50051 400 work_1000 &
    client=$!
    sleep 0.2                                 # the request has left
    kill -STOP $client
    sleep 0.6
    kill -CONT $client
    wait $client
done > slow_stopped_client.log 2> slow_stopped_trace.log
head -1 slow_stopped_client.log
report slow_stopped slow_stopped_client.log
echo "deadline timers that fired: $(fired slow_stopped.log) in the server," \
    "$(fired slow_stopped_trace.log) in the clients"

echo
echo '$ python3 slow_raw.py 198.51.100.10'
serve slow_given_up.log 50051 ./slow_server 0.0.0.0:50051
record_both 3500 slow_given_up
on_laptop python3 slow_raw.py 198.51.100.10
report slow_given_up /dev/null
echo "deadline timers that fired: $(fired slow_given_up.log) in the server"
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash slow_stopped.sh
# -> $ ./slow_client 198.51.100.10:50051 400 work_1000        frozen from 200 ms to 800 ms
# ->   756.5 ms  DEADLINE_EXCEEDED: Deadline Exceeded
# -> work_1000        0.0 ms  start, 399 ms left
# -> work_1000      405.1 ms  IsCancelled() is true, stops
# ->  laptop        web
# -> call 1
# ->     0.0 ->    10.0   HEADERS 238 :path=/metrics.MetricService/Latest
# ->     0.0 ->    10.0   DATA 16 END_STREAM message 11 bytes work_1000
# ->   421.5 <-   411.5   HEADERS 91 END_STREAM :status=200 grpc-status=4 grpc-message="Deadline Exceeded"
# ->   421.5 <-   411.5   RST_STREAM 4 NO_ERROR
# ->
# ->                        client         leaves        arrives        answers        handler
# -> work_1000               756.5              -              -          411.5          415.1
# -> work_1000               753.7              -              -          411.3          415.1
# -> work_1000               756.6              -              -          412.2          415.1
# -> work_1000               756.0              -              -          413.7          415.1
# -> work_1000               755.1              -              -          412.4          415.1
# ->   median                756.0              -              -          412.2          415.1
# ->   min-max         753.7-756.6              -              -    411.3-413.7    415.1-415.1
# -> deadline timers that fired: 5 in the server, 4 in the clients
# ->
# -> $ python3 slow_raw.py 198.51.100.10
# -> stream 1: 0 frames from the server
# -> stream 3: 0 frames from the server
# -> stream 5: 0 frames from the server
# -> stream 7: 0 frames from the server
# -> stream 9: 0 frames from the server
# -> work_1000        0.0 ms  start, 4999 ms left
# -> work_1000      105.1 ms  IsCancelled() is true, stops
# ->  laptop        web
# -> call 1
# ->     0.0 ->    10.0   HEADERS 116 :path=/metrics.MetricService/Latest
# ->     0.0 ->    10.0   DATA 16 END_STREAM message 11 bytes work_1000
# ->   103.2 ->   113.2   RST_STREAM 4 CANCEL
# ->
# ->                        client         leaves        arrives        answers        handler
# -> work_1000                   -          103.2          113.2              -          115.1
# -> work_1000                   -          103.2          113.2              -          115.1
# -> work_1000                   -          103.2          113.2              -          115.1
# -> work_1000                   -          103.1          113.1              -          115.2
# -> work_1000                   -          103.2          113.2              -          115.1
# ->   median                    -          103.2          113.2              -          115.1
# ->   min-max                   -    103.1-103.2    113.1-113.2              -    115.1-115.2
# -> deadline timers that fired: 0 in the server
```

</details>

Ở phần đầu, đồng hồ của server hết ở khoảng 412 ms, và server gửi `grpc-status=4`. Trace có đúng năm lần hết giờ ở server cho năm lời gọi. Phía client có bốn, và số này đổi theo lần chạy: khi được chạy tiếp, một client có thể đọc status của server trước khi đồng hồ của nó kịp báo. Ở phần sau, không đồng hồ nào của server hết giờ. Handler vẫn dừng ở lần xem đầu tiên sau khi RST_STREAM tới, dù timeout còn gần 4.9 giây.

**Hai bên kết luận khác nhau.** Trong lab dưới đây, handler xong việc ngay trước deadline, nhưng response cần 10 ms để về tới client. Phần cuối gọi với một deadline đã qua một giây:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Ten calls whose work ends shortly before the deadline, so that the answer is still on
# its way when the client gives up. Then five calls whose deadline is already over.
#   unshare --user --map-root-user --net --mount bash slow_late.sh
. ./office.sh
. ./grpclab.sh
. ./slow_lab.sh
echo '$ ./slow_client 198.51.100.10:50051 100 work_85          ten times'
serve slow_late.log 50051 ./slow_server 0.0.0.0:50051
record_both 4000 slow_late
for run in $(seq 10); do
    on_laptop ./slow_client 198.51.100.10:50051 100 work_85
done > slow_late_client.log
report slow_late slow_late_client.log
echo 'the clients:'
cut -c 13- slow_late_client.log | sort | uniq -c
echo 'the server:'
grep done slow_late.log | cut -c 26- | sort | uniq -c

echo
echo '$ ./slow_client 198.51.100.10:50051 -1000 work_85        five times'
serve slow_past.log 50051 ./slow_server 0.0.0.0:50051
record 2500 slow_past.pcap
for run in 1 2 3 4 5; do
    on_laptop ./slow_client 198.51.100.10:50051 -1000 work_85
done
wait $capture
stop_server
python3 h2grpc.py slow_past.pcap > slow_past.txt
echo "connections: $(grep -c preface slow_past.txt)," \
    "HEADERS frames: $(grep -c HEADERS slow_past.txt || true)," \
    "handlers started: $(grep -c start slow_past.log || true)"
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash slow_late.sh
# -> $ ./slow_client 198.51.100.10:50051 100 work_85          ten times
# -> work_85          0.0 ms  start, 99 ms left
# -> work_85         85.2 ms  work done, returns OK, IsCancelled() is false
# ->  laptop        web
# -> call 1
# ->     0.0 ->    10.0   HEADERS 238 :path=/metrics.MetricService/Latest
# ->     0.0 ->    10.0   DATA 14 END_STREAM message 9 bytes work_85
# ->   102.1 ->   112.1   RST_STREAM 4 CANCEL
# ->   106.4 <-    96.4   HEADERS 78 :status=200
# ->   106.4 <-    96.4   DATA 14 message 9 bytes work_85
# ->   106.4 <-    96.4   HEADERS 15 END_STREAM grpc-status=0
# ->
# ->                        client         leaves        arrives        answers        handler
# -> work_85                 102.3          102.1          112.1           96.4           95.2
# -> work_85                 102.4          102.1          112.1           95.9           95.3
# -> work_85                 102.5          102.2          112.3           95.7           95.2
# -> work_85                 102.4          102.3          112.4           95.6           95.2
# -> work_85                 102.6          102.5          112.5           95.6           95.2
# -> work_85                 102.4          102.2          112.3           95.7           95.2
# -> work_85                 102.4          102.2          112.2           95.6           95.2
# -> work_85                 102.4          102.3          112.4           95.6           95.2
# -> work_85                 101.6          101.5          111.5           95.6           95.2
# -> work_85                 102.3          102.2          112.2           95.5           95.2
# ->   median                102.4          102.2          112.3           95.6           95.2
# ->   min-max         101.6-102.6    101.5-102.5    111.5-112.5      95.5-96.4      95.2-95.3
# -> the clients:
# ->      10 DEADLINE_EXCEEDED: Deadline Exceeded
# -> the server:
# ->      10 work done, returns OK, IsCancelled() is false
# ->
# -> $ ./slow_client 198.51.100.10:50051 -1000 work_85        five times
# ->     0.1 ms  DEADLINE_EXCEEDED: Deadline Exceeded
# ->     0.1 ms  DEADLINE_EXCEEDED: Deadline Exceeded
# ->     0.1 ms  DEADLINE_EXCEEDED: Deadline Exceeded
# ->     0.1 ms  DEADLINE_EXCEEDED: Deadline Exceeded
# ->     0.1 ms  DEADLINE_EXCEEDED: Deadline Exceeded
# -> connections: 5, HEADERS frames: 0, handlers started: 0
```

</details>

Cả mười lần, server trả `OK` còn client nhận `DEADLINE_EXCEEDED`. RST_STREAM và response đi ngược chiều nhau trên đường, và client bỏ response tới muộn. Vì vậy `DEADLINE_EXCEEDED` không có nghĩa là việc chưa làm ([core-concepts.md dòng 181-185](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/what-is-grpc/core-concepts.md?plain=1#L181-L185)). Gửi lại lời gọi có thể làm việc đó hai lần, nên thao tác đổi dữ liệu cần một mã định danh để server nhận ra lần gửi lại.

Với deadline đã qua, thư viện trả lỗi sau 0.1 ms và không gửi frame nào ([call.cc dòng 375-380](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/surface/call.cc#L375-L380)). Client viết tay thì gửi được `grpc-timeout: 0m`, như ca ở mục 3.7. Khi đó client nhận mã 4 ngay, mà handler vẫn chạy đủ 20 lần. Server không xem deadline trước khi gọi handler.

### 6.3. Hủy lời gọi

Client hủy một lời gọi bằng `ClientContext::TryCancel()`, gọi từ một thread khác khi hàm của stub đang chờ. Lab dưới đây kết thúc lời gọi theo bốn cách: client hủy, process client bị dừng bằng SIGKILL, server hủy, và client hủy sau khi đã có kết quả:

<details>
<summary>Code (slow_cancel.cpp)</summary>

```cpp
// One Latest call with a deadline of 5 s that a second thread cancels after CANCEL_MS.
// Prints the time since the start of the call and its status. Needs stream_log.h.
//   bash mkgrpc.sh slow_cancel.cpp && ./slow_cancel ADDRESS CANCEL_MS NAME
#include <string>
#include <thread>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    auto channel = grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials());
    auto stub = metrics::MetricService::NewStub(channel);
    channel->WaitForConnected(std::chrono::system_clock::now() + std::chrono::seconds(5));
    grpc::ClientContext context;
    metrics::LatestRequest request;
    request.set_name(argv[3]);
    metrics::Sample sample;
    begin_call(&context, 5000);
    std::thread canceller([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::stoi(argv[2])));
        context.TryCancel();
    });
    grpc::Status status = stub->Latest(&context, request, &sample);
    print_line(status_text(status));
    canceller.join();
    print_line("TryCancel() has returned");
}
```

</details>

<details>
<summary>Code (slow_ends.sh)</summary>

```bash
#!/bin/bash
# Calls that end before their deadline, five times each: the client cancels, the client is
# killed, the server cancels. At the end one TryCancel() after the call has finished.
# 103 ms: the handler looks every 5 ms, so the news arrives between two looks.
#   unshare --user --map-root-user --net --mount bash slow_ends.sh
. ./office.sh
. ./grpclab.sh
. ./slow_lab.sh
web=198.51.100.10:50051

echo "$ ./slow_cancel $web 103 work_300"
serve slow_cancelled.log 50051 ./slow_server 0.0.0.0:50051
record_both 3000 slow_cancelled
for run in 1 2 3 4 5; do
    on_laptop ./slow_cancel $web 103 work_300
done > slow_cancelled_client.log
head -2 slow_cancelled_client.log
report slow_cancelled slow_cancelled_client.log

echo
echo "$ ./slow_client $web 5000 work_1000        killed after 200 ms"
serve slow_killed.log 50051 ./slow_server 0.0.0.0:50051
record_both 3000 slow_killed
for run in 1 2 3 4 5; do
    ip netns exec laptop ./slow_client $web 5000 work_1000 &
    client=$!
    sleep 0.2
    kill -KILL $client
    wait $client || true
done 2> /dev/null                             # bash reports the killed process
report slow_killed /dev/null
python3 h2grpc.py slow_killed_web.pcap > slow_killed.txt
grep -m 1 -A 7 'laptop  FIN' slow_killed.txt  # the end of the first connection

echo
echo "$ ./slow_client $web 5000 cancel_100"
serve slow_refused.log 50051 ./slow_server 0.0.0.0:50051
record_both 3000 slow_refused
for run in 1 2 3 4 5; do
    on_laptop ./slow_client $web 5000 cancel_100
done > slow_refused_client.log
head -1 slow_refused_client.log
report slow_refused slow_refused_client.log

echo
echo "$ ./slow_cancel $web 100 work_0"
serve slow_finished.log 50051 ./slow_server 0.0.0.0:50051
record_both 1000 slow_finished
on_laptop ./slow_cancel $web 100 work_0 | tee slow_finished_client.log
report slow_finished slow_finished_client.log
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh slow_cancel.cpp
unshare --user --map-root-user --net --mount bash slow_ends.sh
# -> $ ./slow_cancel 198.51.100.10:50051 103 work_300
# ->   103.5 ms  CANCELLED: CANCELLED
# ->   103.6 ms  TryCancel() has returned
# -> work_300         0.0 ms  start, 5010 ms left
# -> work_300       105.1 ms  IsCancelled() is true, stops
# ->  laptop        web
# -> call 1
# ->     0.0 ->    10.0   HEADERS 239 :path=/metrics.MetricService/Latest
# ->     0.0 ->    10.0   DATA 15 END_STREAM message 10 bytes work_300
# ->   102.8 ->   112.8   RST_STREAM 4 CANCEL
# ->
# ->                        client         leaves        arrives        answers        handler
# -> work_300                103.5          102.8          112.8              -          115.1
# -> work_300                103.3          103.1          113.1              -          115.0
# -> work_300                103.7          103.5          113.6              -          115.1
# -> work_300                103.4          103.1          113.2              -          115.1
# -> work_300                103.4          103.2          113.3              -          115.1
# ->   median                103.4          103.1          113.2              -          115.1
# ->   min-max         103.3-103.7    102.8-103.5    112.8-113.6              -    115.0-115.1
# ->
# -> $ ./slow_client 198.51.100.10:50051 5000 work_1000        killed after 200 ms
# -> work_1000        0.0 ms  start, 5010 ms left
# -> work_1000      155.1 ms  IsCancelled() is true, stops
# ->  laptop        web
# -> call 1
# ->     0.0 ->    10.0   HEADERS 239 :path=/metrics.MetricService/Latest
# ->     0.0 ->    10.0   DATA 16 END_STREAM message 11 bytes work_1000
# ->   175.1 <-   165.0   HEADERS 88 END_STREAM :status=200 grpc-status=14 grpc-message="Socket closed"
# ->   175.1 <-   165.0   RST_STREAM 4 NO_ERROR
# ->
# ->                        client         leaves        arrives        answers        handler
# -> work_1000                   -          154.9          164.9          165.0          165.1
# -> work_1000                   -          155.7          165.7          165.8          170.1
# -> work_1000                   -          154.4          164.4          164.5          165.1
# -> work_1000                   -          155.4          165.4          165.6          170.1
# -> work_1000                   -          154.7          164.7          164.9          165.1
# ->   median                    -          154.9          164.9          165.0          165.1
# ->   min-max                   -    154.4-155.7    164.4-165.7    164.5-165.8    165.1-170.1
# ->  196.0     1  laptop  FIN ACK
# ->  196.1     1  web     123 bytes   HEADERS[1] 88 END_STREAM :status=200 grpc-status=14 grpc-message="Socket
# ->                                     closed" +1 field
# ->                                   RST_STREAM[1] 4 NO_ERROR
# ->                                   WINDOW_UPDATE[0] 4 +16
# ->  196.2     1  web     FIN ACK
# ->  202.4     2  laptop  SYN
# ->  202.5     2  web     SYN ACK
# ->
# -> $ ./slow_client 198.51.100.10:50051 5000 cancel_100
# ->   121.7 ms  CANCELLED: Cancelled on the server side
# -> cancel_100       0.0 ms  start, 4999 ms left
# -> cancel_100     100.5 ms  TryCancel()
# ->  laptop        web
# -> call 1
# ->     0.0 ->    10.0   HEADERS 236 :path=/metrics.MetricService/Latest
# ->     0.0 ->    10.0   DATA 17 END_STREAM message 12 bytes cancel_100
# ->   121.1 <-   111.1   HEADERS 102 END_STREAM :status=200 grpc-status=1 grpc-message="Cancelled on the server side"
# ->   121.1 <-   111.1   RST_STREAM 4 NO_ERROR
# ->
# ->                        client         leaves        arrives        answers        handler
# -> cancel_100              121.7              -              -          111.1          110.6
# -> cancel_100              121.0              -              -          110.4          110.2
# -> cancel_100              120.9              -              -          110.5          110.2
# -> cancel_100              121.1              -              -          110.5          110.3
# -> cancel_100              120.8              -              -          110.4          110.2
# ->   median                121.0              -              -          110.5          110.2
# ->   min-max         120.8-121.7              -              -    110.4-111.1    110.2-110.6
# ->
# -> $ ./slow_cancel 198.51.100.10:50051 100 work_0
# ->    21.7 ms  OK
# ->   100.3 ms  TryCancel() has returned
# -> work_0           0.0 ms  start, 5009 ms left
# -> work_0           0.2 ms  work done, returns OK, IsCancelled() is false
# ->  laptop        web
# -> call 1
# ->     0.0 ->    10.0   HEADERS 239 :path=/metrics.MetricService/Latest
# ->     0.0 ->    10.0   DATA 13 END_STREAM message 8 bytes work_0
# ->    20.6 <-    10.6   HEADERS 78 :status=200
# ->    20.6 <-    10.6   DATA 13 message 8 bytes work_0
# ->    20.6 <-    10.6   HEADERS 15 END_STREAM grpc-status=0
# ->
# ->                        client         leaves        arrives        answers        handler
# -> work_0                   21.7              -              -           10.6           10.2
# ->   median                 21.7              -              -           10.6           10.2
# ->   min-max           21.7-21.7              -              -      10.6-10.6      10.2-10.2
```

</details>

<div align="center">

| Cách kết thúc | Trên dây | Client nhận | Handler |
|:---|:---|:---|:---|
| Client gọi `TryCancel()` | `RST_STREAM CANCEL` | `CANCELLED: CANCELLED`, chưa tới 1 ms sau khi hủy | Thấy `IsCancelled()` ở lần xem kế tiếp |
| Process client bị SIGKILL | FIN, do kernel đóng socket | Không còn ai nhận | Thấy `IsCancelled()` ở lần xem kế tiếp |
| Server gọi `ServerContext::TryCancel()` | HEADERS với `grpc-status=1` | `CANCELLED: Cancelled on the server side` | Trả `OK` sau đó, nhưng status đầu tiên thắng |
| `TryCancel()` sau khi có kết quả | Không có gì | `OK` như cũ | Đã xong từ trước |

</div>

RST_STREAM của lệnh hủy và của deadline giống hệt nhau, đều có mã CANCEL ([http2_status.h dòng 87-90](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/http2_status.h#L87-L90)). Handler vì vậy không phân biệt được hai trường hợp bằng `IsCancelled()`. Nó chỉ có thể so `context->deadline()` với đồng hồ. Trong ca SIGKILL, server vẫn gửi `grpc-status=14` vào kết nối đang đóng, nhưng không còn ai đọc.

`TryCancel()` không bảo đảm gì về phía server ([client_context.h dòng 394-398](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/client_context.h#L394-L398)). Khi client nhận `CANCELLED`, việc có thể đã làm xong, đang làm, hay chưa bắt đầu. Ca SIGKILL được báo ngay vì kernel của máy client còn chạy và gửi FIN. Nếu cả máy hay mạng biến mất thì không có FIN nào. Khi đó server chỉ biết khi hết deadline, khi dữ liệu nó gửi không được ACK trong khoảng 20 giây, hay nhờ keepalive (mục 7.5).

### 6.4. Truyền deadline qua nhiều service

Khi một service gọi tiếp service khác, deadline của lời gọi đầu phải đi theo. Nếu không, service phía sau làm việc cho một client đã bỏ đi. Trong C++, việc này không tự xảy ra ([deadlines.md dòng 54-56](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/guides/deadlines.md?plain=1#L54-L56)). Chương trình tạo `ClientContext` cho lời gọi tiếp theo bằng `ClientContext::FromServerContext` ([client_context.h dòng 208-220](https://github.com/grpc/grpc/blob/v1.86.1/include/grpcpp/client_context.h#L208-L220)):

```cpp
std::unique_ptr<grpc::ClientContext> onward =
    grpc::ClientContext::FromServerContext(*context);    // context: the incoming call
grpc::Status status = stub->Latest(onward.get(), *request, response);
```

Lab dưới đây có một service đứng trước, chuyển câu hỏi cho service phía sau, là server chậm của mục 6.2. Việc ở phía sau mất 1000 ms. Client có deadline 300 ms, hay hủy sau 103 ms. Mỗi ca chạy với một `ClientContext` mới (`plain`) và với `FromServerContext` (`pass`):

<details>
<summary>Code (hop_server.cpp)</summary>

```cpp
// A front service: Latest asks the same question to a backend and passes its answer on.
//   plain  the call to the backend has a new ClientContext
//   pass   its context is made from the ServerContext of the incoming call
// Every line of the log has the name and the time since the start of that handler.
// Needs stream_log.h.
//   bash mkgrpc.sh hop_server.cpp && ./hop_server ADDRESS BACKEND plain|pass
#include <string>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

class hop_service final : public metrics::MetricService::Service {
public:
    hop_service(const std::string& backend, bool pass)
        : stub(metrics::MetricService::NewStub(
              grpc::CreateChannel(backend, grpc::InsecureChannelCredentials()))),
          pass(pass) {}

private:
    grpc::Status Latest(grpc::ServerContext* context, const metrics::LatestRequest* request,
                        metrics::Sample* response) override {
        auto start = std::chrono::steady_clock::now();
        std::unique_ptr<grpc::ClientContext> onward;
        if (pass) onward = grpc::ClientContext::FromServerContext(*context);
        else onward = std::make_unique<grpc::ClientContext>();
        grpc::Status status = stub->Latest(onward.get(), *request, response);
        std::chrono::duration<double, std::milli> ms = std::chrono::steady_clock::now() - start;
        std::string name(request->name());
        printf("%-13s %6.1f ms  backend: %s\n", name.c_str(), ms.count(),
               status_text(status).c_str());
        fflush(stdout);
        return status;
    }

    std::unique_ptr<metrics::MetricService::Stub> stub;
    bool pass;
};

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    hop_service service(argv[2], std::string(argv[3]) == "pass");
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (hop_table.py)</summary>

```python
# Follows the calls laptop -> front service (web, port 50052) -> backend (web, port 50051)
# in a capture of all interfaces of web and in the two logs. One line per call, all times
# in ms since the request reached web.
#   python3 hop_table.py WEB.pcap FRONT.log BACKEND.log
# in, out: grpc-timeout that the front received and sent on. gone: RST_STREAM of the laptop
# reached the front, or the front's own answer left, whichever is first. cancel: RST_STREAM
# from the front to the backend. front, backend: the handler ended (from the logs; a handler
# starts a few tenths of a ms after the arrival, so both are a little too early).
# wasted: work of the backend after "gone".
# Needs h2grpc.py.
import re
import statistics
import sys
import h2grpc

FRONT, BACKEND = 50052, 50051

def frames(port):                             # -> per call {event: value}, in order
    found = {}
    for s in h2grpc.read_pcap(sys.argv[1]):
        if port not in (s.sport, s.dport):
            continue
        for f in s.frames:
            if f.type not in (1, 3):
                continue
            call = found.setdefault((s.conn, f.sid), {})
            if s.dport == port and f.type == 1:
                call['start'] = s.ns
                call['timeout'] = dict(f.fields).get('grpc-timeout', '-')
            if s.dport == port and f.type == 3:
                call['cancel'] = s.ns
            if s.sport == port and f.flags & 1 and f.type == 1:
                call['answer'] = s.ns
    return list(found.values())

def ends(name, pattern):                      # time of the last log line of each call
    lines = [re.match(r'\w+ +([\d.]+) ms  ' + pattern, line) for line in open(name)]
    return [float(m[1]) for m in lines if m]

HEAD = 'in', 'out', 'gone', 'cancel', 'front', 'backend', 'wasted'
print(''.join('%9s' % h for h in HEAD))
columns = [[] for _ in HEAD[2:]]
for front, back, front_end, back_end in zip(frames(FRONT), frames(BACKEND),
                                            ends(sys.argv[2], 'backend'),
                                            ends(sys.argv[3], '(IsCancelled|work done)'),
                                            strict=True):
    start = front['start']
    gone = min(front[e] for e in ('cancel', 'answer') if e in front)
    end = (back['start'] - start) / 1e6 + back_end
    times = [(gone - start) / 1e6, (back['cancel'] - start) / 1e6 if 'cancel' in back else None,
             front_end, end, end - (gone - start) / 1e6]
    print('%9s%9s' % (front['timeout'], back['timeout'])
          + ''.join('%9s' % ('-' if t is None else '%.1f' % t) for t in times))
    for column, t in zip(columns, times):
        if t is not None:
            column.append(t)
print('%18s' % 'median' + ''.join('%9s' % ('%.1f' % statistics.median(c) if c else '-')
                                  for c in columns))
print('%18s' % 'min' + ''.join('%9s' % ('%.1f' % min(c) if c else '-') for c in columns))
print('%18s' % 'max' + ''.join('%9s' % ('%.1f' % max(c) if c else '-') for c in columns))
```

</details>

<details>
<summary>Code (hop.sh)</summary>

```bash
#!/bin/bash
# Two services on web: hop_server on port 50052 asks slow_server on 127.0.0.1:50051. The
# work takes 1000 ms. The laptop has a deadline of 300 ms, or cancels after 103 ms. Each
# case five times with a new ClientContext (plain) and with FromServerContext (pass).
#   unshare --user --map-root-user --net --mount bash hop.sh
. ./office.sh
. ./grpclab.sh
front_address=198.51.100.10:50052

lab() {                                       # plain|pass CLIENT_PROGRAM ARGUMENT
    local name=hop_$1_$2
    serve $name.backend.log 50051 ./slow_server 127.0.0.1:50051
    local backend=$server
    serve $name.front.log 50052 ./hop_server 0.0.0.0:50052 127.0.0.1:50051 $1
    ./capture web:any 8000 $name.pcap &
    capture=$!
    sleep 0.3
    for run in 1 2 3 4 5; do
        on_laptop ./$2 $front_address $3 work_1000
        sleep 1                               # the backend ends
    done > $name.client.log
    wait $capture
    stop_server
    server=$backend
    stop_server
    echo "hop_server $1: ./$2 $front_address $3 work_1000"
    sed 's/.* ms  /laptop: /' $name.client.log | grep -v TryCancel | sort | uniq -c
    sed 's/.* ms  backend: /front, status from the backend: /' $name.front.log | sort | uniq -c
    grep -v start $name.backend.log | sed 's/.* ms  /backend: /' | sort | uniq -c
    python3 hop_table.py $name.pcap $name.front.log $name.backend.log
}

lab plain slow_client 300
echo
lab pass slow_client 300
echo
lab plain slow_cancel 103
echo
lab pass slow_cancel 103
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh hop_server.cpp
unshare --user --map-root-user --net --mount bash hop.sh
# -> hop_server plain: ./slow_client 198.51.100.10:50052 300 work_1000
# ->       5 laptop: DEADLINE_EXCEEDED: Deadline Exceeded
# ->       5 front, status from the backend: OK
# ->       5 backend: work done, returns OK, IsCancelled() is false
# ->        in      out     gone   cancel    front  backend   wasted
# ->      301m        -    302.2        -   1003.4   1003.5    701.3
# ->      300m        -    301.6        -   1001.2   1000.7    699.1
# ->      301m        -    302.3        -   1001.5   1000.9    698.6
# ->      301m        -    301.9        -   1001.5   1000.5    698.6
# ->      300m        -    301.4        -   1001.0   1000.6    699.2
# ->             median    301.9        -   1001.5   1000.7    699.1
# ->                min    301.4        -   1001.0   1000.5    698.6
# ->                max    302.3        -   1003.4   1003.5    701.3
# ->
# -> hop_server pass: ./slow_client 198.51.100.10:50052 300 work_1000
# ->       5 laptop: DEADLINE_EXCEEDED: Deadline Exceeded
# ->       5 front, status from the backend: CANCELLED: CANCELLED
# ->       5 backend: IsCancelled() is true, stops
# ->        in      out     gone   cancel    front  backend   wasted
# ->      301m     299m    301.9    301.9    301.6    306.8      4.9
# ->      301m     300m    302.3        -    302.0    305.7      3.4
# ->      301m     301m    302.2    302.2    301.9    305.5      3.3
# ->      301m     300m    301.8    301.9    301.6    305.5      3.7
# ->      301m     300m    301.9    301.9    301.7    305.4      3.6
# ->             median    301.9    301.9    301.7    305.5      3.6
# ->                min    301.8    301.9    301.6    305.4      3.3
# ->                max    302.3    302.2    302.0    306.8      4.9
# ->
# -> hop_server plain: ./slow_cancel 198.51.100.10:50052 103 work_1000
# ->       5 laptop: CANCELLED: CANCELLED
# ->       5 front, status from the backend: OK
# ->       5 backend: work done, returns OK, IsCancelled() is false
# ->        in      out     gone   cancel    front  backend   wasted
# ->        5S        -    103.2        -   1002.0   1001.7    898.5
# ->     5010m        -    103.1        -   1000.9   1000.7    897.6
# ->     5010m        -    103.2        -   1001.1   1000.5    897.3
# ->     5010m        -    103.1        -   1001.0   1000.5    897.4
# ->     5010m        -    103.1        -   1001.1   1000.7    897.5
# ->             median    103.1        -   1001.1   1000.7    897.5
# ->                min    103.1        -   1000.9   1000.5    897.3
# ->                max    103.2        -   1002.0   1001.7    898.5
# ->
# -> hop_server pass: ./slow_cancel 198.51.100.10:50052 103 work_1000
# ->       5 laptop: CANCELLED: CANCELLED
# ->       5 front, status from the backend: CANCELLED: CANCELLED
# ->       5 backend: IsCancelled() is true, stops
# ->        in      out     gone   cancel    front  backend   wasted
# ->     5010m    5010m    103.2    103.4    103.0    106.9      3.7
# ->     5010m    5010m    103.1    103.4    103.1    105.4      2.3
# ->     5010m    5010m    103.1    103.2    103.0    105.5      2.4
# ->     5010m    5010m    103.2    103.3    103.1    105.4      2.3
# ->     5010m    5010m    103.1    103.3    103.0    105.5      2.4
# ->             median    103.1    103.3    103.0    105.5      2.4
# ->                min    103.1    103.2    103.0    105.4      2.3
# ->                max    103.2    103.4    103.1    106.9      3.7
```

</details>

Cột `in` và `out` là `grpc-timeout` mà service đứng trước nhận và gửi tiếp. `gone` là lúc nó biết lời gọi của client đã kết thúc, và `wasted` là thời gian service phía sau còn làm việc sau lúc đó:

<div align="center">

| Ca | `ClientContext` mới | `FromServerContext` |
|:---|---:|---:|
| Deadline 300 ms | 699.1 ms làm thừa | 3.6 ms làm thừa |
| Hủy sau 103 ms | 897.5 ms làm thừa | 2.4 ms làm thừa |

</div>

Với context mới, lời gọi thứ hai không có `grpc-timeout`, và lệnh hủy dừng lại ở service đứng trước. Handler của service này cũng bị giữ tới hết việc, cùng với thread của nó. Với `FromServerContext`, lời gọi con nhận deadline sớm hơn trong hai deadline ([call.cc dòng 188-189](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/surface/call.cc#L188-L189)), và bị hủy khi lời gọi cha kết thúc ([dòng 269-271](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/surface/call.cc#L269-L271)).

Ở ca deadline 300 ms, service đứng trước thấy `CANCELLED` từ phía sau, dù nguyên nhân là deadline. Lời gọi cha hết giờ thì hủy lời gọi con với mã đó. Có một dòng mà cột `cancel` trống: đồng hồ của chính service phía sau hết trước, nên không cần RST_STREAM.

Đồng hồ của lời gọi con cũng có thể hết trước lệnh hủy, và khi đó mã là `DEADLINE_EXCEEDED`. Lab sau gọi 200 lần với deadline 50 ms, rồi đếm các mã mà service đứng trước nhận được:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The deadline of the laptop ends 200 calls that go through two services. Which status does
# the front service get from the backend?
# Needs ./slow_server, ./hop_server, ./slow_client, office.sh and grpclab.sh.
#   unshare --user --map-root-user --net --mount bash hop_codes.sh
. ./office.sh
. ./grpclab.sh
serve codes_backend.log 50051 ./slow_server 127.0.0.1:50051
backend=$server
serve codes_front.log 50052 ./hop_server 0.0.0.0:50052 127.0.0.1:50051 pass
on_laptop ./slow_client 198.51.100.10:50052 50 $(printf 'work_90 %.0s' {1..200}) > codes.log
sleep 0.2                                     # the last handler ends
stop_server
server=$backend
stop_server
sed 's/.* ms  backend: /front, status from the backend: /' codes_front.log | sort | uniq -c
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash hop_codes.sh
# ->     162 front, status from the backend: CANCELLED: CANCELLED
# ->      38 front, status from the backend: DEADLINE_EXCEEDED: Deadline Exceeded
```

</details>

Cả hai mã đều xuất hiện, `CANCELLED` 162 lần và `DEADLINE_EXCEEDED` 38 lần, dù nguyên nhân là một. Vì vậy service đứng trước phải xử lý cả hai mã như nhau.

## 7. Kết nối

Theo mặc định, mọi lời gọi trên một channel đi chung một kết nối TCP. Mục 7.3 và 7.8 nói về các ngoại lệ. Channel tự mở kết nối đó, và tự mở lại khi nó đứt. Mục này xem kết nối được mở lúc nào, chở được bao nhiêu lời gọi, được kiểm tra và đóng lại thế nào. Mục cuối xem một hệ quả: load balancer làm việc theo kết nối không chia đều được các lời gọi.

### 7.1. Channel và trạng thái kết nối

Channel không phải là một kết nối. Tạo channel không gửi gói nào, và kết nối chỉ được mở khi có lời gọi cần tới nó. Trạng thái của kết nối đọc được bằng `channel->GetState()`. Hình dưới đây vẽ bốn trạng thái và điều kiện chuyển giữa chúng:

<p align="center">
  <img src="images/channel_states.svg" alt="Bốn trạng thái của channel: IDLE, CONNECTING, READY và TRANSIENT_FAILURE, cùng điều kiện chuyển giữa chúng">
</p>

Trạng thái thứ năm, SHUTDOWN, là lúc channel đang bị hủy. Trong C++, chương trình không còn channel nào để hỏi trạng thái đó.

Lab dưới đây đi qua cả bốn trạng thái trong một lần chạy. Lời gọi 1 bắt đầu sau 500 ms. Server bị dừng sau 1500 ms, lúc không có lời gọi nào. Lời gọi 2 và 3 gặp máy `web` không có server. Lời gọi 4 đặt `wait_for_ready`, tức xin chờ tới khi nối được, và server chạy lại sau 3500 ms. Script Python ghép log của client với capture của năm lần chạy:

<details>
<summary>Code (state_client.cpp)</summary>

```cpp
// One channel, its state changes, and calls at chosen moments. A second thread
// prints every change of the channel's state. Each line starts with the Unix time
// in ms, so that state_lines.py can merge the output with a packet capture.
//   bash mkgrpc.sh state_client.cpp
//   ./state_client ADDRESS IDLE_TIMEOUT_MS STEP...
// A step is AT:call, AT:wait (a call with wait_for_ready) or AT:end, where AT is
// the time in ms since the channel was created. Needs stream_log.h.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

using std::chrono::milliseconds;
using std::chrono::system_clock;

void print_event(const std::string& text) {
    std::chrono::duration<double, std::milli> now = system_clock::now().time_since_epoch();
    printf("%.3f %s\n", now.count(), text.c_str());
    fflush(stdout);
}

const char* state_name(grpc_connectivity_state state) {
    const char* names[] = {"IDLE", "CONNECTING", "READY", "TRANSIENT_FAILURE", "SHUTDOWN"};
    return names[state];
}

void print_states(grpc::Channel* channel, system_clock::time_point end) {
    grpc_connectivity_state state = channel->GetState(false);    // false: only look
    print_event(std::string("state ") + state_name(state));
    while (channel->WaitForStateChange(state, end)) {
        state = channel->GetState(false);
        print_event(std::string("state ") + state_name(state));
    }
}

int main(int argc, char** argv) {
    if (argc < 4) return 1;
    grpc::ChannelArguments args;
    args.SetInt(GRPC_ARG_CLIENT_IDLE_TIMEOUT_MS, atoi(argv[2]));
    auto channel = grpc::CreateCustomChannel(argv[1], grpc::InsecureChannelCredentials(), args);
    auto stub = metrics::MetricService::NewStub(channel);
    auto start = system_clock::now();
    auto end = start + milliseconds(atoi(argv[argc - 1]));
    std::thread watcher(print_states, channel.get(), end);
    for (int i = 3; i < argc - 1; i++) {
        std::this_thread::sleep_until(start + milliseconds(atoi(argv[i])));
        std::string step = argv[i];
        std::string kind = step.substr(step.find(':') + 1);
        std::string call = kind + " " + std::to_string(i - 2);
        grpc::ClientContext context;
        begin_call(&context, 30000);
        context.set_wait_for_ready(kind == "wait");
        metrics::LatestRequest request;
        request.set_name("cpu_temp");
        metrics::Sample sample;
        print_event(call + " starts");
        grpc::Status status = stub->Latest(&context, request, &sample);
        print_event(call + " ends: " + status_text(status));
    }
    watcher.join();                           // returns at the time of AT:end
    print_event("client ends");
}
```

</details>

<details>
<summary>Code (state_lines.py)</summary>

```python
# Merges the output of state_client with a packet capture, for several runs of one
# scenario: one row per event with its time in every run, in ms since the channel
# was created, then the median and the range; below it, how long each call took.
#   python3 state_lines.py RUN...      reads RUN.log and RUN.pcap of every run
# From the capture come SYN, RST, FIN, GOAWAY and the HEADERS that open a stream.
# Needs h2grpc.py.
import statistics
import sys
import textwrap
import h2grpc

def wire_events(name):                        # -> [(Unix time in ms, text)]
    events = []
    for s in h2grpc.read_pcap(name):
        up = s.dst == '198.51.100.10'
        names = [flag for bit, flag in ((2, 'SYN'), (4, 'RST'), (1, 'FIN')) if s.flags & bit]
        if s.flags & 2 and not up:
            names = []                        # the SYN+ACK says nothing new
        names += [f.name for f in s.frames if f.type == 7 or f.type == 1 and up]
        way = 'laptop -> web' if up else 'laptop <- web'
        events += [(s.ns / 1e6, '    %s  %s' % (way, n)) for n in names]
    return events

def number_events(events, start):             # -> {(text, how many equal ones before it): ms}
    numbered = {}
    seen = []
    for ms, text in sorted(events):
        numbered[text, seen.count(text)] = ms - start
        seen.append(text)
    return numbered

def read_run(name):                           # -> numbered events, {call: status message}
    events = wire_events(name + '.pcap')
    messages = {}
    for line in open(name + '.log'):
        ms, text = line.rstrip('\n').split(' ', 1)
        text, _, message = text.partition(': ')
        if message:
            code, _, messages[text] = message.partition(': ')
            text += ': ' + code
        events.append((float(ms), text))
    start = min(ms for ms, text in events if text == 'state IDLE')
    return number_events(events, start), messages

def median(values):
    return statistics.median(v for v in values if v is not None)

def print_row(values, text):
    cells = ''.join('     -' if v is None else '%6d' % round(v) for v in values)
    known = [round(v) for v in values if v is not None]
    print('%s |%6d %6d..%-6d %s' % (cells, median(known), min(known), max(known), text))

def print_table(runs):                        # numbered events of each run -> the rows
    head = ''.join('%6s' % ('run %d' % n) for n in range(1, len(runs) + 1))
    print('%s |%6s %14s' % (head, 'median', 'min..max    '))
    rows = {key: [run.get(key) for run in runs] for run in runs for key in run}
    for key in sorted(rows, key=lambda k: median(rows[k])):
        print_row(rows[key], key[0])
    return rows

if __name__ == '__main__':
    runs, messages = zip(*[read_run(name) for name in sys.argv[1:]])
    rows = print_table(runs)
    print('duration of each call')
    for key in rows:
        if key[0].endswith(' starts'):
            call = key[0][:-7]
            end = next(k for k in rows if k[0].startswith(call + ' ends'))
            print_row([b - a for a, b in zip(rows[key], rows[end])], call)
    for call, message in messages[0].items():
        if message:
            print(textwrap.fill(call + ': ' + message, 100, subsequent_indent='    '))
```

</details>

<details>
<summary>Code (state_walk.sh)</summary>

```bash
# Five runs of one scenario: a call on a new channel, a server that dies while no
# call runs, calls while nobody listens, and a server that comes back.
#   unshare --user --map-root-user --net --mount bash state_walk.sh
# Needs server, capture, office.sh, grpclab.sh, state_client, state_lines.py, h2grpc.py.
. ./office.sh; . ./grpclab.sh
address=198.51.100.10:50051
note() { echo "$(date +%s%3N) $*" >> "$log"; }
for run in 1 2 3 4 5; do
    log=state_walk$run.log
    : > "$log"
    serve state_server.log 50051 ./server $address
    record 7500 state_walk$run.pcap
    on_laptop ./state_client $address 1800000 \
        500:call 2000:call 2200:call 2500:wait 6000:end >> "$log" &
    client=$!
    sleep 1.5
    note "server killed"
    stop_server
    sleep 2
    note "server started again"
    serve state_server.log 50051 ./server $address
    wait $client $capture
    stop_server
done
python3 state_lines.py state_walk1 state_walk2 state_walk3 state_walk4 state_walk5
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh state_client.cpp
unshare --user --map-root-user --net --mount bash state_walk.sh
# ->  run 1 run 2 run 3 run 4 run 5 |median   min..max
# ->      0     0     0     0     0 |     0      0..0      state IDLE
# ->    500   500   500   500   500 |   500    500..500    call 1 starts
# ->    503   501   501   501   501 |   501    501..503    state CONNECTING
# ->    504   501   501   501   501 |   501    501..504        laptop -> web  SYN
# ->    545   542   542   542   542 |   542    542..545    state READY
# ->    546   542   542   542   542 |   542    542..546        laptop -> web  HEADERS
# ->    567   562   563   563   563 |   563    562..567    call 1 ends: OK
# ->   1492  1496  1496  1496  1496 |  1496   1492..1496   server killed
# ->   1504  1508  1508  1508  1508 |  1508   1504..1508       laptop <- web  FIN
# ->   1504  1508  1508  1508  1508 |  1508   1504..1508       laptop -> web  FIN
# ->   1504  1508  1508  1508  1508 |  1508   1504..1508   state IDLE
# ->   2000  2000  2000  2000  2000 |  2000   2000..2000   call 2 starts
# ->   2000  2000  2000  2000  2000 |  2000   2000..2000       laptop -> web  SYN
# ->   2001  2001  2001  2001  2001 |  2001   2001..2001   state CONNECTING
# ->   2021  2021  2021  2020  2021 |  2021   2020..2021       laptop <- web  RST
# ->   2021  2021  2021  2021  2021 |  2021   2021..2021   state TRANSIENT_FAILURE
# ->   2021  2021  2021  2021  2021 |  2021   2021..2021   call 2 ends: UNAVAILABLE
# ->   2200  2200  2200  2200  2200 |  2200   2200..2200   call 3 starts
# ->   2200  2200  2200  2200  2200 |  2200   2200..2200   call 3 ends: UNAVAILABLE
# ->   2500  2500  2500  2500  2500 |  2500   2500..2500   wait 4 starts
# ->   2860  2912  3038  3070  2853 |  2912   2853..3070       laptop -> web  SYN
# ->   2880  2932  3058  3090  2873 |  2932   2873..3090       laptop <- web  RST
# ->   3496  3500  3501  3501  3500 |  3500   3496..3501   server started again
# ->   4598  4218  4347  4663  4137 |  4347   4137..4663       laptop -> web  SYN
# ->   4639  4259  4387  4704  4178 |  4387   4178..4704   state READY
# ->   4639  4259  4387  4704  4178 |  4387   4178..4704       laptop -> web  HEADERS
# ->   4660  4280  4408  4725  4198 |  4408   4198..4725   wait 4 ends: OK
# ->   6002  6002  6002  6001  6003 |  6002   6001..6003   client ends
# ->   6003  6004  6003  6003  6003 |  6003   6003..6004       laptop -> web  FIN
# ->   6024  6024  6024  6023  6023 |  6024   6023..6024       laptop <- web  FIN
# -> duration of each call
# ->     67    62    63    63    63 |    63     62..67     call 1
# ->     21    21    21    21    21 |    21     21..21     call 2
# ->      0     0     0     0     0 |     0      0..0      call 3
# ->   2160  1780  1908  2225  1698 |  1908   1698..2225   wait 4
# -> call 2 ends: failed to connect to all addresses; last error: UNKNOWN: ipv4:198.51.100.10:50051:
# ->     Failed to connect to remote host: Connection refused
# -> call 3 ends: failed to connect to all addresses; last error: UNKNOWN: ipv4:198.51.100.10:50051:
# ->     Failed to connect to remote host: Connection refused
```

</details>

Mỗi dòng là một sự kiện, với thời điểm của nó trong năm lần chạy, trung vị và khoảng thay đổi. Các dòng cách nhau 1 ms đến từ các thread khác nhau, nên thứ tự giữa chúng không có ý nghĩa.

<div align="center">

| Sự kiện | Trạng thái | Điều xảy ra |
|:---|:---|:---|
| Tạo channel | IDLE | Không có gói nào |
| Lời gọi 1 | CONNECTING, rồi READY | Nối trong 41 ms, lời gọi mất 63 ms |
| Server bị dừng | IDLE | Client đóng phía của nó, và không nối lại |
| Lời gọi 2 | CONNECTING, rồi TRANSIENT_FAILURE | Nhận RST sau một RTT, `UNAVAILABLE` sau 21 ms |
| Lời gọi 3 | TRANSIENT_FAILURE | `UNAVAILABLE` sau chưa tới 1 ms, không có gói nào |
| Lời gọi 4, `wait_for_ready` | TRANSIENT_FAILURE, rồi READY | Chờ 1.7 tới 2.2 giây, rồi `OK` |

</div>

- **Kết nối đứt thì channel về IDLE.** Nó không nối lại trước khi có lời gọi mới ([load-balancing.md dòng 79-83](https://github.com/grpc/grpc/blob/v1.86.1/doc/load-balancing.md?plain=1#L79-L83)). Đây là cách làm của `pick_first`, chính sách mặc định: mọi lời gọi đi tới địa chỉ đầu tiên nối được ([dòng 67-79](https://github.com/grpc/grpc/blob/v1.86.1/doc/load-balancing.md?plain=1#L67-L79)).
- **Lời gọi 2 không dùng tới deadline 30 giây.** Nó thất bại cùng lúc với lần nối đầu tiên.
- **Câu lỗi của lời gọi 3 là câu lỗi cũ.** Channel giữ lỗi của lần nối gần nhất, và trả nó cho mọi lời gọi trong TRANSIENT_FAILURE ([client_channel_filter.cc dòng 2522-2530](https://github.com/grpc/grpc/blob/v1.86.1/src/core/client_channel/client_channel_filter.cc#L2522-L2530)). Vì vậy một lỗi "Connection refused" có thể đã xảy ra từ trước đó nhiều giây.
- **`wait_for_ready` làm lời gọi chờ thay vì thất bại.** Nó không rút ngắn khoảng chờ nối lại của channel. Server chạy lại ở giây 3.5, nhưng client chỉ biết điều đó ở lần thử tiếp theo, từ 4.1 tới 4.7 giây. Mục 7.4 tính các khoảng chờ này.

`GetState()` không cho thấy mọi việc. Trong lab trên, SYN ở khoảng 2.9 giây không làm trạng thái đổi. Lab dưới đây in trace của thư viện, gồm trạng thái của channel và của subchannel. Subchannel là phần của channel giữ kết nối tới một địa chỉ:

<details>
<summary>Code (state_trace.py)</summary>

```python
# Reduces a trace of state_client to the order of the state changes, without times
# and pointers. "channel" is what GetState reports, "subchannel" is one address of it.
# SHUTDOWN is left out: the program can end before the library has printed that line.
#   GRPC_VERBOSITY=debug GRPC_TRACE=connectivity_state,subchannel,client_idle_filter \
#       ./state_client ... 2>&1 | python3 state_trace.py
import re
import sys

WANTED = [(r'client_channel\[.*\]: (\w+ -> \w+) ', 'channel      %s'),
          (r' reporting connectivity state (\w+)', '  subchannel   %s'),
          (r': backoff delay elapsed()', '  subchannel   the pause is over%s'),
          (r'client idle filter\) timer has (started)', 'idle timer %s'),
          (r'^[\d.]+ (\w+ \d starts|\w+ \d ends: \w+)', '%s')]

for line in sys.stdin:
    for pattern, text in WANTED:
        found = re.search(pattern, line)
        if found and 'notifying' not in line and 'SHUTDOWN' not in line:
            print(text % found[1])
```

</details>

<details>
<summary>Code (state_trace.sh)</summary>

```bash
# The state of the channel and of its subchannel, from the library's trace: first
# with nobody listening, then with a server and an idle timeout of 1000 ms.
#   unshare --user --map-root-user --net --mount bash state_trace.sh
# Needs server, office.sh, grpclab.sh, state_client, state_trace.py.
. ./office.sh; . ./grpclab.sh
address=198.51.100.10:50051
export GRPC_VERBOSITY=debug GRPC_TRACE=connectivity_state,subchannel,client_idle_filter

echo "== nobody listens: one call, then no call for 2000 ms"
on_laptop ./state_client $address 1800000 0:call 2000:end 2>&1 | python3 state_trace.py
echo "== a server, idle timeout 1000 ms: two calls 2000 ms apart, then none for 3000 ms"
serve state_server.log 50051 ./server $address
on_laptop ./state_client $address 1000 0:call 2000:call 5000:end 2>&1 | python3 state_trace.py
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash state_trace.sh
# -> == nobody listens: one call, then no call for 2000 ms
# -> call 1 starts
# -> channel      IDLE -> CONNECTING
# ->   subchannel   CONNECTING
# ->   subchannel   TRANSIENT_FAILURE
# -> channel      CONNECTING -> TRANSIENT_FAILURE
# -> idle timer started
# -> call 1 ends: UNAVAILABLE
# ->   subchannel   the pause is over
# ->   subchannel   IDLE
# ->   subchannel   CONNECTING
# ->   subchannel   TRANSIENT_FAILURE
# -> == a server, idle timeout 1000 ms: two calls 2000 ms apart, then none for 3000 ms
# -> call 1 starts
# -> channel      IDLE -> CONNECTING
# ->   subchannel   CONNECTING
# ->   subchannel   READY
# -> channel      CONNECTING -> READY
# -> idle timer started
# -> call 1 ends: OK
# -> channel      READY -> IDLE
# ->   subchannel   IDLE
# -> call 2 starts
# -> channel      IDLE -> CONNECTING
# ->   subchannel   CONNECTING
# ->   subchannel   READY
# -> channel      CONNECTING -> READY
# -> call 2 ends: OK
```

</details>

Ở phần đầu, subchannel tự nối lại khi hết khoảng chờ, dù không có lời gọi nào. Trong lúc đó channel vẫn báo TRANSIENT_FAILURE, để các lời gọi tiếp tục thất bại ngay ([pick_first.cc dòng 979-995](https://github.com/grpc/grpc/blob/v1.86.1/src/core/load_balancing/pick_first/pick_first.cc#L979-L995)). Vì vậy từ IDLE, channel chỉ nối khi có lời gọi, còn từ TRANSIENT_FAILURE thì nó tự nối lại.

**Kết nối rảnh.** Khi không có lời gọi nào trong 30 phút, client tự đóng kết nối và về IDLE ([channel_arg_names.h dòng 62-64](https://github.com/grpc/grpc/blob/v1.86.1/include/grpc/impl/channel_arg_names.h#L62-L64)). Lab dưới đây rút thời gian đó xuống 1000 ms:

<details>
<summary>Code</summary>

```bash
# The idle timeout set to 1000 ms instead of 30 minutes: calls far apart, then
# calls close together, five runs each.
#   unshare --user --map-root-user --net --mount bash state_idle.sh
# Needs server, capture, office.sh, grpclab.sh, state_client, state_lines.py, h2grpc.py.
. ./office.sh; . ./grpclab.sh
address=198.51.100.10:50051
serve state_server.log 50051 ./server $address

five_runs() {
    local name=$1
    shift
    for run in 1 2 3 4 5; do
        record 6500 $name$run.pcap
        on_laptop ./state_client $address 1000 "$@" > $name$run.log
        wait $capture
    done
    python3 state_lines.py ${name}1 ${name}2 ${name}3 ${name}4 ${name}5
}

echo "== two calls, 2300 ms apart"
five_runs state_far 200:call 2500:call 6000:end
echo
echo "== three calls, 600 and 400 ms apart"
five_runs state_near 200:call 800:call 1200:call 3500:end
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash state_idle.sh
# -> == two calls, 2300 ms apart
# ->  run 1 run 2 run 3 run 4 run 5 |median   min..max
# ->      0     0     0     0     0 |     0      0..0      state IDLE
# ->    200   200   200   200   200 |   200    200..200    call 1 starts
# ->    200   201   201   201   201 |   201    200..201    state CONNECTING
# ->    201   201   201   201   201 |   201    201..201        laptop -> web  SYN
# ->    242   242   242   242   242 |   242    242..242    state READY
# ->    242   242   242   242   242 |   242    242..242        laptop -> web  HEADERS
# ->    262   263   263   263   263 |   263    262..263    call 1 ends: OK
# ->   1264  1264  1265  1263  1263 |  1264   1263..1265       laptop -> web  FIN
# ->   1264  1264  1265  1263  1264 |  1264   1263..1265   state IDLE
# ->   1284  1284  1285  1284  1284 |  1284   1284..1285       laptop <- web  FIN
# ->   2500  2500  2500  2500  2500 |  2500   2500..2500   call 2 starts
# ->   2501  2501  2501  2501  2501 |  2501   2501..2501   state CONNECTING
# ->   2501  2501  2501  2501  2501 |  2501   2501..2501       laptop -> web  SYN
# ->   2542  2542  2542  2542  2542 |  2542   2542..2542       laptop -> web  HEADERS
# ->   2541  2542  2542  2542  2542 |  2542   2541..2542   state READY
# ->   2562  2563  2563  2563  2563 |  2563   2562..2563   call 2 ends: OK
# ->   6002  6003  6003  6001  6002 |  6002   6001..6003   client ends
# ->   6002  6004  6004  6003  6004 |  6004   6002..6004       laptop -> web  FIN
# ->   6022  6025  6024  6023  6024 |  6024   6022..6025       laptop <- web  FIN
# -> duration of each call
# ->     62    63    63    63    63 |    63     62..63     call 1
# ->     62    63    63    63    62 |    63     62..63     call 2
# ->
# -> == three calls, 600 and 400 ms apart
# ->  run 1 run 2 run 3 run 4 run 5 |median   min..max
# ->      0     0     0     0     0 |     0      0..0      state IDLE
# ->    200   200   200   200   200 |   200    200..200    call 1 starts
# ->    200   201   200   201   201 |   201    200..201    state CONNECTING
# ->    201   201   201   201   201 |   201    201..201        laptop -> web  SYN
# ->    242   242   242   242   242 |   242    242..242        laptop -> web  HEADERS
# ->    242   242   242   242   242 |   242    242..242    state READY
# ->    263   263   263   262   262 |   263    262..263    call 1 ends: OK
# ->    800   800   800   800   800 |   800    800..800    call 2 starts
# ->    800   800   800   800   800 |   800    800..800        laptop -> web  HEADERS
# ->    821   821   821   821   821 |   821    821..821    call 2 ends: OK
# ->   1200  1200  1200  1200  1200 |  1200   1200..1200   call 3 starts
# ->   1200  1200  1200  1200  1200 |  1200   1200..1200       laptop -> web  HEADERS
# ->   1221  1221  1221  1221  1222 |  1221   1221..1222   call 3 ends: OK
# ->   2266  2265  2265  2264  2265 |  2265   2264..2266       laptop -> web  FIN
# ->   2266  2265  2265  2264  2265 |  2265   2264..2266   state IDLE
# ->   2286  2285  2285  2285  2286 |  2285   2285..2286       laptop <- web  FIN
# ->   3503  3502  3502  3503  3503 |  3503   3502..3503   client ends
# -> duration of each call
# ->     63    63    63    62    62 |    63     62..63     call 1
# ->     21    21    21    21    21 |    21     21..21     call 2
# ->     21    21    21    21    22 |    21     21..22     call 3
```

</details>

- Client đóng bằng FIN của TCP, không gửi GOAWAY. Lời gọi tiếp theo mở kết nối mới, nên lại mất ba RTT.
- Thời gian rảnh thật dài từ một tới hai lần giá trị đã đặt. Ở bảng thứ hai, IDLE tới 1044 ms sau lời gọi cuối. Timer không chạy lại từ đầu sau mỗi lời gọi. Nó hết giờ, thấy có lời gọi mới trong lúc đó, rồi chạy thêm một lần nữa ([idle_filter_state.cc dòng 62-90](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/filters/channel_idle/idle_filter_state.cc#L62-L90)).
- Mỗi channel chỉ tự đóng kết nối rảnh một lần. Ở bảng đầu, kết nối thứ hai im lặng 3.4 giây mà không bị đóng. Trace ở trên cũng chỉ có một dòng `idle timer started`, ở phần thứ hai của nó. Nguyên nhân nằm ở class giữ timer. Lệnh đóng kết nối rảnh cũng đi qua class này ([legacy_channel_idle_filter.cc dòng 285-291](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/filters/channel_idle/legacy_channel_idle_filter.cc#L285-L291)). Class xử lý nó như lệnh hủy channel: tăng số lời gọi đang mở thêm một ([dòng 232-244](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/filters/channel_idle/legacy_channel_idle_filter.cc#L232-L244)). Số này không bao giờ về 0 nữa, nên timer không được đặt lại. Một người dùng đã báo việc này từ bản 1.60.0 ([issue 35825](https://github.com/grpc/grpc/issues/35825)).

Tài liệu về trạng thái của channel, `connectivity-semantics-and-api.md`, khác với bản 1.86.1 ở ba chỗ:

<div align="center">

| Tình huống | Tài liệu | Bản C++ 1.86.1 |
|:---|:---|:---|
| Kết nối đang dùng bị đứt | Sang TRANSIENT_FAILURE ([dòng 83-84](https://github.com/grpc/grpc/blob/v1.86.1/doc/connectivity-semantics-and-api.md?plain=1#L83-L84)) | Về IDLE |
| Hết khoảng chờ, bắt đầu nối lại | Sang CONNECTING ([dòng 89-90](https://github.com/grpc/grpc/blob/v1.86.1/doc/connectivity-semantics-and-api.md?plain=1#L89-L90)) | Vẫn TRANSIENT_FAILURE cho tới khi nối được |
| Thời gian rảnh mặc định | 5 phút ([dòng 49](https://github.com/grpc/grpc/blob/v1.86.1/doc/connectivity-semantics-and-api.md?plain=1#L49)) | 30 phút, theo comment trong header |

</div>

**Khi nào hai channel dùng chung kết nối.** Subchannel nằm trong một kho chung của cả process. Khóa của kho là địa chỉ cùng mọi tham số của channel ([subchannel_pool_interface.cc dòng 41-47](https://github.com/grpc/grpc/blob/v1.86.1/src/core/client_channel/subchannel_pool_interface.cc#L41-L47)). Hai channel có cùng địa chỉ và cùng tham số thì dùng chung một subchannel, nên dùng chung một kết nối. Lab dưới đây đếm kết nối cho vài cách tạo channel:

<details>
<summary>Code (pool_client.cpp)</summary>

```cpp
// Calls on one channel or on a new channel per call, one after the other. Prints
// the total time of the calls, without the time to load the program.
//   bash mkgrpc.sh pool_client.cpp
//   ./pool_client ADDRESS CALLS HOW      HOW is one of
//     one        one channel for all calls
//     equal      a new channel per call, equal arguments, all kept until the end
//     argument   the same, but every channel has another value of a channel argument
//     local      the same as equal, but every channel has its own subchannel pool
//     drop       the same as equal, but every channel is destroyed after its call
// Needs stream_log.h.
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    std::string how = argv[3];
    std::vector<std::shared_ptr<grpc::Channel>> channels;
    auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < atoi(argv[2]); i++) {
        if (how != "one" || i == 0) {
            grpc::ChannelArguments args;
            if (how == "argument") args.SetInt("lab.channel_number", i);
            if (how == "local") args.SetInt(GRPC_ARG_USE_LOCAL_SUBCHANNEL_POOL, 1);
            if (how == "drop") channels.clear();
            channels.push_back(grpc::CreateCustomChannel(
                argv[1], grpc::InsecureChannelCredentials(), args));
        }
        auto stub = metrics::MetricService::NewStub(channels.back());
        grpc::ClientContext context;
        begin_call(&context, 5000);
        metrics::LatestRequest request;
        request.set_name("cpu_temp");
        metrics::Sample sample;
        grpc::Status status = stub->Latest(&context, request, &sample);
        if (!status.ok()) print_line(status_text(status));
    }
    std::chrono::duration<double, std::milli> ms = std::chrono::steady_clock::now() - start;
    printf("%.1f\n", ms.count());
}
```

</details>

<details>
<summary>Code (pool_count.py)</summary>

```python
# Connections and calls in captures of pool_client, and the time that it printed:
# one line per kind of run, with the value of every run.
#   python3 pool_count.py NAME RUNS      reads NAME1.pcap, NAME1.log, NAME2.pcap, ...
# Needs h2grpc.py.
import statistics
import sys
import h2grpc

name = sys.argv[1]
calls = []                                    # one text per run: calls on each connection
times = []
for run in range(1, int(sys.argv[2]) + 1):
    opened = {}                               # connection -> number of request HEADERS
    for s in h2grpc.read_pcap('%s%d.pcap' % (name, run)):
        if s.dst == '198.51.100.10':
            opened.setdefault(s.conn, 0)
            opened[s.conn] += sum(f.type == 1 for f in s.frames)
    calls.append(' '.join(str(n) for n in opened.values()))
    times.append(float(open('%s%d.log' % (name, run)).read()))
print('%-15s connections: %2d, calls on each: %s' % (name.rstrip('_'), len(opened), calls[-1]))
assert len(set(calls)) == 1, calls
print('%15s ms:%s, median %.0f, %.0f..%.0f' % ('', ''.join('%5.0f' % t for t in times),
                                               statistics.median(times), min(times), max(times)))
```

</details>

<details>
<summary>Code (pool.sh)</summary>

```bash
# When channels share a connection, and what a new channel per call costs.
#   unshare --user --map-root-user --net --mount bash pool.sh
# Needs server, capture, office.sh, grpclab.sh, pool_client, pool_count.py, h2grpc.py.
. ./office.sh; . ./grpclab.sh
serve pool_server.log 50051 ./server 198.51.100.10:50051

five_runs() {
    local calls=$1 how=$2 name=pool_$2_$1_
    for run in 1 2 3 4 5; do
        record 1500 $name$run.pcap
        on_laptop ./pool_client 198.51.100.10:50051 $calls $how > $name$run.log
        wait $capture
    done
    python3 pool_count.py $name 5
}

echo "== one call on each of two channels, both alive"
for how in equal argument local; do five_runs 2 $how; done
echo "== ten calls"
for how in one equal drop; do five_runs 10 $how; done
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh pool_client.cpp
unshare --user --map-root-user --net --mount bash pool.sh
# -> == one call on each of two channels, both alive
# -> pool_equal_2    connections:  1, calls on each: 2
# ->                 ms:   89   85   85   85   84, median 85, 84..89
# -> pool_argument_2 connections:  2, calls on each: 1 1
# ->                 ms:  125  126  126  127  128, median 126, 125..128
# -> pool_local_2    connections:  2, calls on each: 1 1
# ->                 ms:  126  126  126  125  126, median 126, 125..126
# -> == ten calls
# -> pool_one_10     connections:  1, calls on each: 10
# ->                 ms:  251  252  250  252  252, median 252, 250..252
# -> pool_equal_10   connections:  1, calls on each: 10
# ->                 ms:  256  254  256  255  253, median 255, 253..256
# -> pool_drop_10    connections: 10, calls on each: 1 1 1 1 1 1 1 1 1 1
# ->                 ms:  619  622  619  620  622, median 620, 619..622
```

</details>

<div align="center">

| Cách tạo channel | Số lời gọi | Số kết nối | Tổng thời gian, trung vị |
|:---|---:|---:|---:|
| Hai channel giống nhau (`equal`) | 2 | 1 | 85 ms |
| Hai channel khác một tham số (`argument`) | 2 | 2 | 126 ms |
| Hai channel, mỗi channel một kho riêng (`local`) | 2 | 2 | 126 ms |
| Một channel cho mọi lời gọi (`one`) | 10 | 1 | 252 ms |
| Mỗi lời gọi một channel, giữ tới cuối (`equal`) | 10 | 1 | 255 ms |
| Mỗi lời gọi một channel, hủy ngay sau đó (`drop`) | 10 | 10 | 620 ms |

</div>

Tham số `lab.channel_number` là tên mà gRPC không biết, nhưng nó vẫn làm hai khóa khác nhau. Dòng cuối là sai lầm hay gặp: tạo rồi hủy channel trong mỗi lời gọi. Mỗi lời gọi khi đó mất 62 ms thay vì 21 ms, và nhiều hơn nữa khi có TLS (mục 7.2). Giữ một channel giống hệt còn sống thì tránh được điều này, vì kết nối vẫn nằm trong kho.

### 7.2. TLS và ALPN

Khi có TLS, hai bên phải chọn HTTP/2 ngay trong handshake. Bước chọn đó là ALPN (application-layer protocol negotiation), một extension của ClientHello: client ghi tên các giao thức nó nói được, server chọn một tên. gRPC chỉ ghi một tên là `h2` ([alpn.cc dòng 27](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/alpn/alpn.cc#L27)). Server không chọn tên đó thì kết nối bị bỏ, và lời gọi nhận `UNAVAILABLE`. TLS làm lời gọi đầu tiên của mỗi kết nối lâu thêm một round trip. Các lời gọi sau thì không.

Lab dưới đây tạo một CA (certificate authority, bên ký chứng chỉ) riêng và ba chứng chỉ: một chứng chỉ đúng, một cho tên khác, một đã hết hạn. Client gọi `metrics.example.com` và chỉ tin CA đó. Phần đầu xem một lời gọi thành công trên dây. Phần sau so thời gian của nó với cùng lời gọi không có TLS:

<details>
<summary>Code (tls_cert.sh)</summary>

```bash
#!/bin/bash
# The certificates of the TLS labs: a small CA, and three server certificates that it
# signs: a good one, one for another name and one that has expired. And a second CA
# that has signed nothing.
#   bash tls_cert.sh      writes ca.pem other_ca.pem {good,name,old}.{pem,key}
set -e
new_ca() {                                    # new_ca FILE COMMON_NAME
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 30 \
        -subj "/CN=$2" -keyout "$1.key" -out "$1.pem" 2> /dev/null
}
new_cert() {                                  # new_cert FILE DNS_NAME DAYS
    openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes \
        -subj "/CN=$2" -keyout "$1.key" -out "$1.csr" 2> /dev/null
    openssl x509 -req -in "$1.csr" -CA ca.pem -CAkey ca.key -CAcreateserial -days "$3" \
        -extfile <(echo "subjectAltName=DNS:$2") -out "$1.pem" 2> /dev/null
}
new_ca ca 'Lab CA'
new_ca other_ca 'Other CA'
new_cert good metrics.example.com 30
new_cert name reports.example.com 30
new_cert old metrics.example.com -1
for f in good name old; do
    name=$(openssl x509 -in $f.pem -noout -ext subjectAltName | tail -1)
    verdict=$(openssl verify -CAfile ca.pem $f.pem 2>&1 |
              sed -n 's/^.*: OK/valid/p; s/^error 10 .*: //p')
    printf '%-9s %-24s %s\n' $f.pem $name "$verdict"
done
```

</details>

<details>
<summary>Code (tls_server.cpp)</summary>

```cpp
// A metrics server with TLS: answers every Latest call with one sample.
//   bash mkgrpc.sh tls_server.cpp
//   ./tls_server ADDRESS CERT.pem KEY.pem      with TLS
//   ./tls_server ADDRESS                       plaintext, to compare
#include <grpcpp/grpcpp.h>

#include <fstream>
#include <sstream>
#include <string>

#include "metric_service.grpc.pb.h"

std::string read_file(const char* name) {
    std::ostringstream text;
    text << std::ifstream(name).rdbuf();
    return text.str();
}

class one_sample final : public metrics::MetricService::Service {
    grpc::Status Latest(grpc::ServerContext*, const metrics::LatestRequest* request,
                        metrics::Sample* response) override {
        response->set_name(request->name());
        response->set_gauge(41.5);
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc != 2 && argc != 4) return 1;
    std::shared_ptr<grpc::ServerCredentials> credentials = grpc::InsecureServerCredentials();
    if (argc == 4) {
        grpc::SslServerCredentialsOptions options;       // no client certificate wanted
        options.pem_key_cert_pairs.push_back({read_file(argv[3]), read_file(argv[2])});
        credentials = grpc::SslServerCredentials(options);
    }
    one_sample service;
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], credentials);
    builder.RegisterService(&service);
    auto server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (tls_client.cpp)</summary>

```cpp
// CALLS Latest calls on one channel; each prints its time and its status.
//   bash mkgrpc.sh tls_client.cpp                  needs stream_log.h
//   ./tls_client ADDRESS CA.pem CALLS      TLS, trusts the certificates of this CA
//   ./tls_client ADDRESS plain CALLS       no TLS
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    std::string trust = argv[2];
    std::shared_ptr<grpc::ChannelCredentials> credentials = grpc::InsecureChannelCredentials();
    if (trust != "plain") {
        std::ostringstream ca;
        ca << std::ifstream(trust).rdbuf();
        grpc::SslCredentialsOptions options;
        options.pem_root_certs = ca.str();
        credentials = grpc::SslCredentials(options);
    }
    auto channel = grpc::CreateChannel(argv[1], credentials);
    auto stub = metrics::MetricService::NewStub(channel);
    for (int i = 0; i < atoi(argv[3]); i++) {
        grpc::ClientContext context;
        begin_call(&context, 30000);
        metrics::LatestRequest request;
        request.set_name("cpu_temp");
        metrics::Sample sample;
        print_line(status_text(stub->Latest(&context, request, &sample)));
    }
}
```

</details>

<details>
<summary>Code (tls_wire.py)</summary>

```python
# The TLS records of a capture: one line per TCP segment that carries bytes, SYN, FIN
# or RST, with the records that start in it. "encrypted" gives the sizes of the records
# whose type cannot be seen. Bytes that are not TLS are printed as text.
#   python3 tls_wire.py FILE.pcap          needs h2grpc.py
import sys

import h2grpc

RECORDS = {20: 'ChangeCipherSpec', 21: 'Alert', 22: 'Handshake', 23: 'encrypted'}
MESSAGES = {1: 'ClientHello', 2: 'ServerHello'}
ALERTS = {120: 'no_application_protocol'}

def client_hello(body):                       # -> the extensions server_name, ALPN, key_share
    p = 38 + 1 + body[38]                                      # version, random, session id
    p += 2 + int.from_bytes(body[p:p + 2], 'big')              # cipher suites
    p += 1 + body[p] + 2                                       # compression, extensions length
    words = []
    while p < len(body):
        kind, size = int.from_bytes(body[p:p + 2], 'big'), int.from_bytes(body[p + 2:p + 4], 'big')
        value = body[p + 4:p + 4 + size]
        if kind == 0:
            words.append('server_name ' + value[5:].decode())
        if kind == 16:                                         # list of (length, name)
            names, q = [], 2
            while q < len(value):
                names.append(value[q + 1:q + 1 + value[q]].decode())
                q += 1 + value[q]
            words.append('ALPN ' + ','.join(names))
        if kind == 51:                                         # list of (group, length, key)
            shares, q = [], 2
            while q < len(value):
                length = int.from_bytes(value[q + 2:q + 4], 'big')
                shares.append('0x%s %d' % (value[q:q + 2].hex(), length))
                q += 4 + length
            words.append('key_share ' + ' + '.join(shares))
        p += 4 + size
    return words

def record_text(kind, body):
    if kind == 21 and len(body) == 2:
        return 'Alert %d %s' % (body[1], ALERTS[body[1]])
    if kind == 22:
        words = [MESSAGES[body[0]]]
        if body[0] == 1:
            words += client_hello(body)
        return ' '.join(words)
    return RECORDS[kind] + ('' if kind == 20 else ' %d' % len(body))

print('%6s  %4s  %-6s  %-12s %s' % ('ms', 'conn', 'from', 'tcp', 'records'))
segments = h2grpc.read_pcap(sys.argv[1])
streams = {}                                  # (connection, sender) -> [bytes, segment starts]
for s in segments:
    s.records = []
    if s.payload and not s.again:
        stream = streams.setdefault((s.conn, s.src), [b'', []])
        stream[1].append((len(stream[0]), s))
        stream[0] += s.payload

for data, starts in streams.values():
    p = 0
    while p < len(data):
        if data[p] not in RECORDS or data[p + 1] != 3:         # not TLS: all of it as it is
            text, end = 'not TLS: ' + h2grpc.quote(data[p:p + 14]), len(data)
        else:
            end = p + 5 + int.from_bytes(data[p + 3:p + 5], 'big')
            text = record_text(data[p], data[p + 5:end])
        [s for start, s in starts if start <= p][-1].records.append(text)
        p = end

for s in segments:
    if s.payload or s.flags & 7:
        left = '%6.1f  %4d  %-6s  %-12s ' % (s.ms, s.conn, h2grpc.NAMES[s.src],
                                             h2grpc.tcp_text(s))
        text = ', '.join(s.records).replace(', encrypted ', ' + ')
        for line in text.replace(' key_share', '\n  key_share').split('\n'):
            print((left + line).rstrip())
            left = ' ' * len(left)
```

</details>

<details>
<summary>Code (tls_first.py)</summary>

```python
# Runs tls_client five times with TLS and five times without, in turn, three calls each,
# and prints the time of every call. tls_first.sh runs it on the laptop.
#   python3 tls_first.py HOST TLS_PORT PLAIN_PORT
import statistics
import subprocess
import sys

host, tls_port, plain_port = sys.argv[1:]

def calls(port, trust):                       # -> the times of the three calls
    done = subprocess.run(['./tls_client', host + ':' + port, trust, '3'], capture_output=True,
                          text=True, check=True)
    lines = done.stdout.splitlines()
    assert all(line.endswith('ms  OK') for line in lines)
    return [float(line.split()[0]) for line in lines]

print('%9s  %-23s  %s' % ('', 'TLS: call 1, 2, 3 (ms)', 'plaintext: call 1, 2, 3 (ms)'))
tls, plain = [], []
for run in range(1, 6):
    tls.append(calls(tls_port, 'ca.pem'))
    plain.append(calls(plain_port, 'plain'))
    print('run %d      %s        %s' % (run, ' '.join('%5.1f' % ms for ms in tls[-1]),
                                        ' '.join('%5.1f' % ms for ms in plain[-1])))
for name, row in (('median', statistics.median), ('min', min), ('max', max)):
    print('%-9s  %s        %s' % (name, ' '.join('%5.1f' % row(c) for c in zip(*tls)),
                                  ' '.join('%5.1f' % row(c) for c in zip(*plain))))
extra = [t[0] - p[0] for t, p in zip(tls, plain)]
print('call 1, TLS minus plaintext: median %.1f ms (%.1f to %.1f)'
      % (statistics.median(extra), min(extra), max(extra)))
```

</details>

<details>
<summary>Code (tls_first.sh)</summary>

```bash
#!/bin/bash
# The good case: a gRPC call with TLS. What the two sides agree on, and what it costs.
# Needs the files of tls_cert.sh, tls_server and tls_client.
#   unshare --user --map-root-user --net --mount bash tls_first.sh     leaves tls_good.pcap
. ./office.sh
. ./grpclab.sh
echo '198.51.100.10 metrics.example.com' > tls_hosts
mount --bind tls_hosts /etc/hosts             # only inside this lab
serve tls_good.log 50051 ./tls_server 0.0.0.0:50051 good.pem good.key
serve tls_plain.log 50052 ./tls_server 0.0.0.0:50052

record 1000 tls_good.pcap
on_laptop ./tls_client metrics.example.com:50051 ca.pem 1
wait $capture
python3 tls_wire.py tls_good.pcap

echo
echo 'openssl s_client -alpn h2 -ciphersuites TLS_AES_128_GCM_SHA256 -msg:'
sleep 0.2 | on_laptop openssl s_client -alpn h2 -ciphersuites TLS_AES_128_GCM_SHA256 -msg \
    -connect metrics.example.com:50051 -CAfile ca.pem 2>&1 |
    grep -aE '^New|ALPN|^Verification|NewSessionTicket'

echo
on_laptop python3 tls_first.py metrics.example.com 50051 50052
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh tls_server.cpp tls_client.cpp
bash tls_cert.sh
# -> good.pem  DNS:metrics.example.com  valid
# -> name.pem  DNS:reports.example.com  valid
# -> old.pem   DNS:metrics.example.com  certificate has expired
unshare --user --map-root-user --net --mount bash tls_first.sh
# ->    87.9 ms  OK
# ->     ms  conn  from    tcp          records
# ->    0.0     1  laptop  SYN
# ->   20.2     1  web     SYN ACK
# ->   20.4     1  laptop  1448 bytes   ClientHello server_name metrics.example.com ALPN h2
# ->                                      key_share 0x11ec 1216 + 0x001d 32
# ->   20.5     1  laptop  31 bytes
# ->   41.2     1  web     1448 bytes   ServerHello, ChangeCipherSpec + 571
# ->   41.2     1  web     349 bytes
# ->   42.1     1  laptop  64 bytes     ChangeCipherSpec + 53
# ->   42.3     1  laptop  104 bytes    encrypted 99
# ->   62.5     1  web     486 bytes    encrypted 413 + 63
# ->   62.6     1  web     31 bytes     encrypted 26
# ->   62.7     1  laptop  31 bytes     encrypted 26
# ->   62.9     1  laptop  324 bytes    encrypted 319
# ->   83.2     1  web     39 bytes     encrypted 34
# ->   83.4     1  web     179 bytes    encrypted 174
# ->   83.6     1  laptop  69 bytes     encrypted 64
# ->   85.0     1  laptop  FIN ACK
# ->  103.8     1  web     39 bytes     encrypted 34
# ->  103.8     1  laptop  RST
# ->  105.2     1  web     FIN ACK
# ->  105.2     1  laptop  RST
# ->
# -> openssl s_client -alpn h2 -ciphersuites TLS_AES_128_GCM_SHA256 -msg:
# -> Verification: OK
# -> New, TLSv1.3, Cipher is TLS_AES_128_GCM_SHA256
# -> ALPN protocol: h2
# -> <<< TLS 1.3, Handshake [length 00c6], NewSessionTicket
# -> <<< TLS 1.3, Handshake [length 00c6], NewSessionTicket
# ->
# ->            TLS: call 1, 2, 3 (ms)   plaintext: call 1, 2, 3 (ms)
# -> run 1       85.1  21.3  21.1         62.5  20.5  21.0
# -> run 2       84.5  20.6  21.0         62.4  20.8  21.0
# -> run 3       84.3  21.1  20.9         62.1  20.9  20.7
# -> run 4       84.7  21.0  20.9         62.3  20.8  20.9
# -> run 5       84.5  20.8  20.7         62.1  20.6  20.9
# -> median      84.5  21.0  20.9         62.3  20.8  20.9
# -> min         84.3  20.6  20.7         62.1  20.5  20.7
# -> max         85.1  21.3  21.1         62.5  20.9  21.0
# -> call 1, TLS minus plaintext: median 22.4 ms (22.1 to 22.6)
```

</details>

Lời gọi đầu tiên mất bốn round trip, thay vì ba như ở mục 3.1:

<div align="center">

| Thời điểm | `laptop` gửi | `web` trả lời |
|:---|:---|:---|
| 0 tới 20 ms | SYN | SYN ACK |
| 20 tới 42 ms | ClientHello | ServerHello, chứng chỉ |
| 42 tới 63 ms | Lời mở đầu, SETTINGS | SETTINGS |
| 63 tới 83 ms | Request | Response |

</div>

- **Tên giao thức đi trước khi có khóa.** ClientHello chở tên server và ALPN `h2` dưới dạng chữ rõ. Câu trả lời của server nằm trong phần đã mã hóa, nên capture chỉ cho thấy độ dài của các record. `openssl s_client` nối tới cùng server đó và in ra `ALPN protocol: h2`.
- **ClientHello chiếm hai segment.** Client gửi sẵn khóa cho hai nhóm. Riêng khóa lai hậu lượng tử X25519MLKEM768 (`0x11ec`) đã dài 1216 byte ([note ECDHE mục 8](../../../../security/key-exchange/ecdhe/ecdhe.md#8-trao-đổi-khóa-lai-hậu-lượng-tử)).
- **Bên trong là các frame quen thuộc.** TLS thêm 17 byte vào mỗi record. Record 99 byte của client vì vậy là 82 byte mở đầu ở mục 3.1. Theo cùng cách tính, record 63 byte là SETTINGS và WINDOW_UPDATE của server (46 byte), record 26 byte là SETTINGS ACK (9 byte), và record 34 byte là một PING (17 byte).
- **Record 413 byte không phải của gRPC.** Nó chở hai NewSessionTicket, message mà server TLS gửi sau handshake để client dùng cho lần nối sau ([note về nối lại phiên TLS mục 2](../../tls/resumption/resumption.md#2-session-ticket)). `openssl s_client -msg` in độ dài mỗi message là 0xc6 = 198 byte, và 2 × 198 + 17 = 413.
- **Phần thêm là 22.4 ms**, trung vị của năm lần từ 22.1 tới 22.6 ms. Lời gọi đầu mất 84.5 ms thay vì 62.3 ms. Trong đó 20 ms là round trip thêm. Phần lớn 2.4 ms còn lại là thời gian tính toán, và capture cho thấy nó nằm ở đâu. Server mất 0.8 ms để trả lời ClientHello (41.2 - 20.4 - 20). Client mất 0.9 ms để kiểm chứng chỉ và gửi Finished (42.1 - 41.2). Lời gọi thứ hai và thứ ba mất khoảng 21 ms ở cả hai bên.

**Khi hai bên không khớp nhau.** Mọi cấu hình sai trong lab dưới đây đều cho mã `UNAVAILABLE`, với phần đầu `failed to connect to all addresses; last error:`. Chỉ phần sau của câu mô tả cho biết nguyên nhân. Mỗi cấu hình chạy năm lần. Server gRPC chạy với `GRPC_TRACE=handshaker,http` để in lý do ở phía nó:

<details>
<summary>Code (tls_nginx.conf)</summary>

```bash
# nginx in front of the plaintext metrics server, with TLS. Used by tls_cases.sh.
daemon off;
pid /run/nginx/nginx.pid;
events {}
http {
    access_log off;
    ssl_certificate good.pem;                 # relative to the directory of this file
    ssl_certificate_key good.key;
    server {
        listen 8443 ssl;
        http2 on;                             # offers h2 through ALPN
        location / { grpc_pass grpc://127.0.0.1:50052; }
    }
    server {
        listen 8444 ssl;                      # http2 is off by default: only http/1.1
        location / { grpc_pass grpc://127.0.0.1:50052; }
    }
}
```

</details>

<details>
<summary>Code (tls_cases.py)</summary>

```python
# One wrong setup after the other: runs tls_client five times against a port and prints
# the status of the call, its time, and how the handshake ended for a gRPC server.
# tls_cases.sh runs it on the laptop.
#   python3 tls_cases.py NAME PORT TRUST [SERVER_LOG]     TRUST as for tls_client
import re
import statistics
import subprocess
import sys
import textwrap
import time

name, port, trust = sys.argv[1:4]

def show(who, text):
    print(textwrap.fill(text, 106, initial_indent='  %-8s' % who, subsequent_indent=' ' * 10,
                        break_on_hyphens=False))

def last_words(log):                          # what the trace of the server says about it
    failed = re.findall(r'(?:Failed with error: |CANCEL PINGS: )(.*pars.*|\w+: .*)', log)
    if not failed:
        return 'handshake done, no error'
    return failed[0].replace('\x16', '\\x16')       # a raw byte in the message of the server

times, texts, server = [], set(), set()
log = open(sys.argv[4], errors='backslashreplace') if len(sys.argv) > 4 else None
for run in range(5):
    if log:
        log.read()                            # skip what earlier runs have left
    line = subprocess.run(['./tls_client', 'metrics.example.com:' + port, trust, '1'],
                          stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True).stdout
    ms, text = line.strip().split(' ms  ')
    times.append(float(ms))
    texts.add(text)
    if log:
        time.sleep(0.2)
        server.add(last_words(log.read()))
print('%s: %.1f ms (%.1f to %.1f)' % (name, statistics.median(times), min(times), max(times)))
for text in sorted(texts):
    show('client', text)
for text in sorted(server):
    show('server', text)
```

</details>

<details>
<summary>Code (tls_cases.sh)</summary>

```bash
#!/bin/bash
# Setups where TLS or ALPN does not fit: five calls each, with the median time and its
# range, then one more call of some setups in a capture. The gRPC servers run with a
# trace that says how each handshake ended. Needs the files of tls_cert.sh, tls_server,
# tls_client and ./nginx.
#   unshare --user --map-root-user --net --mount bash tls_cases.sh
. ./office.sh
. ./grpclab.sh
echo '198.51.100.10 metrics.example.com' > tls_hosts
mount --bind tls_hosts /etc/hosts             # only inside this lab
mkdir /run/nginx                              # /run is private to this lab, too

trace='env GRPC_VERBOSITY=info GRPC_TRACE=handshaker,http'
serve tls_good.log 50051 $trace ./tls_server 0.0.0.0:50051 good.pem good.key
serve tls_plain.log 50052 $trace ./tls_server 0.0.0.0:50052
serve tls_name.log 50053 $trace ./tls_server 0.0.0.0:50053 name.pem name.key
serve tls_old.log 50054 $trace ./tls_server 0.0.0.0:50054 old.pem old.key
serve tls_none.log 50055 openssl s_server -accept 50055 -cert good.pem -key good.key -quiet
# In a user namespace where it is not root nginx does not try to change its user.
serve tls_nginx.log 8443 unshare --user --map-user=1000 --map-group=1000 \
    ./nginx -p /run/nginx/ -c "$PWD/tls_nginx.conf" -e /run/nginx/error.log

try() { on_laptop python3 tls_cases.py "$@"; }
try 'nginx, http2 on' 8443 ca.pem
try 'nginx, no http2' 8444 ca.pem
try 'openssl s_server, no ALPN at all' 50055 ca.pem
try 'plaintext client, TLS port' 50051 plain tls_good.log
try 'TLS client, plaintext port' 50052 ca.pem tls_plain.log
try 'unknown CA' 50051 other_ca.pem tls_good.log
try 'certificate for another name' 50053 ca.pem tls_name.log
try 'expired certificate' 50054 ca.pem tls_old.log

wire() {                                      # wire NAME PORT TRUST: one call in a capture
    record 700 "tls_$1.pcap"
    on_laptop ./tls_client metrics.example.com:$2 $3 1 > /dev/null 2>&1 || true
    wait $capture
}
wire http1 8444 ca.pem
wire noalpn 50055 ca.pem
wire plain2tls 50051 plain
wire tls2plain 50052 ca.pem
wire oldcert 50054 ca.pem

echo 'openssl s_client without -alpn, TLS port:'
record 1500 tls_client_noalpn.pcap
sleep 1 | on_laptop openssl s_client -connect metrics.example.com:50051 -CAfile ca.pem 2>&1 |
    grep -E 'ALPN|^Verification|eof' |
    sed 's/.*:error:/  client  error:/; s/:\.\..*//; s/^[NV]/  client  &/'
wait $capture
grep -o 'Failed with error: .*' tls_good.log | tail -1 | sed 's/Failed with error:/  server /'
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash tls_cases.sh
# -> nginx, http2 on: 90.0 ms (85.1 to 97.3)
# ->   client  OK
# -> nginx, no http2: 41.9 ms (41.6 to 44.0)
# ->   client  UNAVAILABLE: failed to connect to all addresses; last error: UNKNOWN: ipv4:198.51.100.10:8444:
# ->           Ssl handshake failed (TSI_PROTOCOL_FAILURE): SSL_ERROR_SSL: error:10000460:SSL
# ->           routines:OPENSSL_internal:TLSV1_ALERT_NO_APPLICATION_PROTOCOL: OK
# -> openssl s_server, no ALPN at all: 43.1 ms (42.6 to 46.2)
# ->   client  UNAVAILABLE: failed to connect to all addresses; last error: UNKNOWN: ipv4:198.51.100.10:50055:
# ->           Cannot check peer: missing selected ALPN property.
# -> plaintext client, TLS port: 42.4 ms (41.9 to 44.5)
# ->   client  UNAVAILABLE: failed to connect to all addresses; last error: UNAVAILABLE:
# ->           ipv4:198.51.100.10:50051: Socket closed
# ->   server  UNKNOWN: Ssl handshake failed (TSI_PROTOCOL_FAILURE): SSL_ERROR_SSL: error:100000f7:SSL
# ->           routines:OPENSSL_internal:WRONG_VERSION_NUMBER: OK
# -> TLS client, plaintext port: 42.1 ms (41.9 to 42.6)
# ->   client  UNAVAILABLE: failed to connect to all addresses; last error: UNKNOWN: ipv4:198.51.100.10:50052:
# ->           Ssl handshake failed (TSI_PROTOCOL_FAILURE): SSL_ERROR_SSL: error:100000f7:SSL
# ->           routines:OPENSSL_internal:WRONG_VERSION_NUMBER: OK
# ->   server  UNKNOWN:Failed parsing HTTP/2 (Connect string mismatch: expected 'P' (80) got '\x16' (22) at
# ->           byte 0)
# -> unknown CA: 42.9 ms (42.2 to 45.6)
# ->   client  UNAVAILABLE: failed to connect to all addresses; last error: UNKNOWN: ipv4:198.51.100.10:50051:
# ->           Ssl handshake failed (TSI_PROTOCOL_FAILURE): SSL_ERROR_SSL: error:1000007d:SSL
# ->           routines:OPENSSL_internal:CERTIFICATE_VERIFY_FAILED: unable to get local issuer certificate: OK
# ->   server  UNAVAILABLE: Handshake read failed (Socket closed)
# -> certificate for another name: 44.7 ms (43.8 to 46.6)
# ->   client  UNAVAILABLE: failed to connect to all addresses; last error: UNKNOWN: ipv4:198.51.100.10:50053:
# ->           Peer name metrics.example.com is not in peer certificate
# ->   server  handshake done, no error
# -> expired certificate: 45.5 ms (42.6 to 48.0)
# ->   client  UNAVAILABLE: failed to connect to all addresses; last error: UNKNOWN: ipv4:198.51.100.10:50054:
# ->           Ssl handshake failed (TSI_PROTOCOL_FAILURE): SSL_ERROR_SSL: error:1000007d:SSL
# ->           routines:OPENSSL_internal:CERTIFICATE_VERIFY_FAILED: certificate has expired: OK
# ->   server  UNAVAILABLE: Handshake read failed (Socket closed)
# -> openssl s_client without -alpn, TLS port:
# ->   client  Verification: OK
# ->   client  No ALPN negotiated
# ->   client  error:0A000126:SSL routines:ssl3_read_n:unexpected eof while reading
# ->   server  UNKNOWN: Cannot check peer: missing selected ALPN property.
```

</details>

<div align="center">

| Cấu hình | Câu mô tả ở client | Phía server |
|:---|:---|:---|
| nginx có `http2 on` | Không có lỗi | Lời gọi thành công |
| nginx không có `http2` | `TLSV1_ALERT_NO_APPLICATION_PROTOCOL` | Gửi alert 120 rồi đóng |
| Server TLS không biết ALPN | `missing selected ALPN property` | Handshake xong, rồi client đóng |
| Client không TLS, server có TLS | `Socket closed` | `WRONG_VERSION_NUMBER` |
| Client có TLS, server không TLS | `WRONG_VERSION_NUMBER` | `Connect string mismatch` |
| Chứng chỉ do CA lạ ký | `unable to get local issuer certificate` | `Handshake read failed` |
| Chứng chỉ hết hạn | `certificate has expired` | `Handshake read failed` |
| Chứng chỉ cho tên khác | `Peer name ... is not in peer certificate` | Handshake xong, không thấy lỗi |

</div>

Lỗi tới sau 42 tới 48 ms, tức hai round trip. Không ca nào phải chờ deadline 30 giây.

Với server gRPC, cột cuối của bảng là điều mà trace cho thấy. Log mặc định của nó nói ít hơn nhiều. Lab dưới đây chạy lại các ca đó với server không bật trace:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# What a gRPC server logs by itself, without GRPC_TRACE and GRPC_VERBOSITY, when a
# client does not fit: one call for each wrong setup of tls_cases.sh.
#   unshare --user --map-root-user --net --mount bash tls_quiet.sh
. ./office.sh
. ./grpclab.sh
unset GRPC_TRACE GRPC_VERBOSITY
echo '198.51.100.10 metrics.example.com' > tls_hosts
mount --bind tls_hosts /etc/hosts             # only inside this lab
serve quiet_50051.log 50051 ./tls_server 0.0.0.0:50051 good.pem good.key
serve quiet_50052.log 50052 ./tls_server 0.0.0.0:50052
serve quiet_50053.log 50053 ./tls_server 0.0.0.0:50053 name.pem name.key
serve quiet_50054.log 50054 ./tls_server 0.0.0.0:50054 old.pem old.key

logged() {                                    # logged NAME PORT COMMAND...
    local name=$1 log=quiet_$2.log
    local before=$(wc -l < $log)
    shift 2
    on_laptop "$@" < <(sleep 1) > /dev/null 2>&1 || true     # s_client ends with its input
    sleep 0.5
    echo "$name:"
    tail -n +$((before + 1)) $log | sed -E '/^WARNING: All log messages before/d;
        s/^([IWEF])[0-9]+ [0-9:.]+ +[0-9]+ /\1 /' | grep . || echo nothing
}
call() { logged "$1" $2 ./tls_client metrics.example.com:$2 $3 1; }
{
    call 'plaintext client, TLS port' 50051 plain
    call 'TLS client, plaintext port' 50052 ca.pem
    call 'unknown CA' 50051 other_ca.pem
    call 'certificate for another name' 50053 ca.pem
    call 'expired certificate' 50054 ca.pem
    logged 'openssl s_client without -alpn' 50051 \
        openssl s_client -connect metrics.example.com:50051 -CAfile ca.pem
} | fold -s -w 100 | sed '/:$/!s/^/  /; s/ $//'
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash tls_quiet.sh
# -> plaintext client, TLS port:
# ->   I ssl_transport_security.cc:2696] Handshake failed with error SSL_ERROR_SSL: error:100000f7:SSL
# ->   routines:OPENSSL_internal:WRONG_VERSION_NUMBER
# -> TLS client, plaintext port:
# ->   nothing
# -> unknown CA:
# ->   nothing
# -> certificate for another name:
# ->   E ssl_transport_security.cc:3376] No match found for server name: metrics.example.com
# -> expired certificate:
# ->   nothing
# -> openssl s_client without -alpn:
# ->   nothing
```

</details>

Chỉ hai trong sáu ca để lại một dòng. Dòng thứ hai không nói về việc client từ chối, mà về tên trong ClientHello: server không có chứng chỉ nào cho tên đó. Nó vẫn gửi chứng chỉ đang có. Vì vậy khi tìm lỗi TLS, câu mô tả ở client là nơi đọc đầu tiên.

Capture của các ca đó cho thấy bên nào dừng trước:

<details>
<summary>Output</summary>

```bash
python3 tls_wire.py tls_http1.pcap
# ->     ms  conn  from    tcp          records
# ->    0.0     1  laptop  SYN
# ->   20.1     1  web     SYN ACK
# ->   20.3     1  laptop  1448 bytes   ClientHello server_name metrics.example.com ALPN h2
# ->                                      key_share 0x11ec 1216 + 0x001d 32
# ->   20.3     1  laptop  31 bytes
# ->   40.5     1  web     7 bytes      Alert 120 no_application_protocol
# ->   40.6     1  web     FIN ACK
# ->   40.7     1  laptop  FIN ACK
python3 tls_wire.py tls_noalpn.pcap
# ->     ms  conn  from    tcp          records
# ->    0.0     1  laptop  SYN
# ->   20.2     1  web     SYN ACK
# ->   20.4     1  laptop  1448 bytes   ClientHello server_name metrics.example.com ALPN h2
# ->                                      key_share 0x11ec 1216 + 0x001d 32
# ->   20.4     1  laptop  31 bytes
# ->   41.2     1  web     763 bytes    ServerHello, ChangeCipherSpec + 23 + 437 + 97 + 53
# ->   41.7     1  laptop  64 bytes     ChangeCipherSpec + 53
# ->   41.8     1  laptop  FIN ACK
# ->   62.0     1  web     239 bytes    encrypted 234
# ->   62.0     1  laptop  RST
# ->   62.0     1  web     239 bytes    encrypted 234
# ->   62.0     1  laptop  RST
# ->   62.0     1  web     24 bytes     encrypted 19
# ->   62.0     1  laptop  RST
# ->   62.0     1  web     FIN ACK
# ->   62.0     1  laptop  RST
python3 tls_wire.py tls_client_noalpn.pcap
# ->     ms  conn  from    tcp          records
# ->    0.0     1  laptop  SYN
# ->   20.1     1  web     SYN ACK
# ->   20.4     1  laptop  321 bytes    ClientHello server_name metrics.example.com
# ->                                      key_share 0x001d 32
# ->   41.1     1  web     716 bytes    ServerHello, ChangeCipherSpec + 578
# ->   42.3     1  laptop  80 bytes     ChangeCipherSpec + 69
# ->   62.9     1  web     FIN ACK
# ->   63.0     1  laptop  24 bytes     encrypted 19
# ->   63.0     1  laptop  FIN ACK
# ->   83.1     1  web     RST
# ->   83.1     1  web     RST
python3 tls_wire.py tls_plain2tls.pcap
# ->     ms  conn  from    tcp          records
# ->    0.0     1  laptop  SYN
# ->   20.1     1  web     SYN ACK
# ->   20.4     1  laptop  82 bytes     not TLS: "PRI * HTTP/2.0"
# ->   40.9     1  web     FIN ACK
# ->   41.1     1  laptop  FIN ACK
python3 tls_wire.py tls_tls2plain.pcap
# ->     ms  conn  from    tcp          records
# ->    0.0     1  laptop  SYN
# ->   20.1     1  web     SYN ACK
# ->   20.4     1  laptop  1448 bytes   ClientHello server_name metrics.example.com ALPN h2
# ->                                      key_share 0x11ec 1216 + 0x001d 32
# ->   20.4     1  laptop  31 bytes
# ->   41.0     1  web     46 bytes     not TLS: \x00\x00\x18\x04\x00\x00\x00\x00\x00\x00\x04\x00@\x00
# ->   41.3     1  laptop  FIN ACK
# ->   41.3     1  web     FIN ACK
python3 tls_wire.py tls_oldcert.pcap
# ->     ms  conn  from    tcp          records
# ->    0.0     1  laptop  SYN
# ->   20.1     1  web     SYN ACK
# ->   20.3     1  laptop  1448 bytes   ClientHello server_name metrics.example.com ALPN h2
# ->                                      key_share 0x11ec 1216 + 0x001d 32
# ->   20.3     1  laptop  31 bytes
# ->   41.4     1  web     1448 bytes   ServerHello, ChangeCipherSpec + 573
# ->   41.4     1  web     351 bytes
# ->   42.1     1  laptop  FIN ACK
# ->   62.4     1  web     FIN ACK
```

</details>

- **Có hai cách từ chối ALPN.** nginx không có `http2` chỉ nhận `http/1.1` và các bản cũ hơn. Không có tên chung thì nó cắt handshake bằng alert 120, `no_application_protocol` ([ngx_http_ssl_module.c dòng 525-530](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/modules/ngx_http_ssl_module.c#L525-L530)). Server không biết ALPN thì hoàn tất handshake như thường. Chính client đóng kết nối, vì không thấy câu trả lời cho ALPN ([ssl_utils.cc dòng 138-140](https://github.com/grpc/grpc/blob/v1.86.1/src/core/credentials/transport/tls/ssl_utils.cc#L138-L140)). Hai record 234 byte sau đó là hai NewSessionTicket của server. Chúng tới một socket đã đóng, nên nhận RST.
- **Server gRPC cũng đòi ALPN.** Ở ca cuối của lab có trace, `openssl s_client` nối tới server C++ mà không gửi ALPN. Với nó, handshake đã xong (`Verification: OK`). Một round trip sau, server đóng kết nối mà không nói lý do.
- **Một bên có TLS, một bên không.** Client không TLS gửi ngay `PRI * HTTP/2.0`. Server TLS đọc chuỗi đó như header của một record, thấy số phiên bản sai và đóng. Client chỉ biết `Socket closed`, câu không nhắc gì tới TLS. Ở chiều ngược lại, server chờ chữ `P` của lời mở đầu mà nhận byte 22, loại record Handshake của TLS ([parsing.cc dòng 250-262](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/parsing.cc#L250-L262)).
- **Client tự kiểm chứng chỉ, và không báo lý do cho server.** Với chứng chỉ hết hạn, client đóng kết nối giữa handshake mà không gửi alert nào. Tên thì client chỉ so sau khi handshake xong ([ssl_security_connector.cc dòng 63-71](https://github.com/grpc/grpc/blob/v1.86.1/src/core/credentials/transport/ssl/ssl_security_connector.cc#L63-L71)), nên trace của server báo handshake thành công.

`UNAVAILABLE` thường có nghĩa là lỗi tạm thời, thử lại sau một lúc thì được (mục 5.1). Các lỗi trong bảng thì không tự hết, nên thử lại bao nhiêu lần cũng vậy. Trước khi chạy client, lệnh `openssl s_client -alpn h2 -connect HOST:PORT -CAfile CA.pem` cho biết hai điều: chứng chỉ có hợp lệ không, và server có chọn `h2` không.

### 7.3. Số stream đồng thời

Một kết nối chỉ chở được số stream mà server cho phép, qua tham số `MAX_CONCURRENT_STREAMS` của SETTINGS. Lời gọi vượt giới hạn không bị lỗi. Client giữ nó trong hàng đợi cho tới khi một stream kết thúc ([performance.md dòng 31-33](https://github.com/grpc/grpc.io/blob/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en/docs/guides/performance.md?plain=1#L31-L33)). Server gRPC C++ mặc định không đặt giới hạn (mục 3.1), nhưng proxy đứng trước nó thì thường có. Với nginx, giá trị mặc định là 128 ([ngx_http_v2_module.c dòng 346-347](https://github.com/nginx/nginx/blob/release-1.30.9/src/http/v2/ngx_http_v2_module.c#L346-L347)).

Lab dưới đây đặt giới hạn 2, rồi bắt đầu ba lời gọi `Latest` cách nhau 5 ms. Handler mất 200 ms cho mỗi lời gọi. Các ca tiếp theo đổi deadline của lời gọi thứ ba, thay hai lời gọi đầu bằng `Watch`, thêm kết nối, rồi bỏ giới hạn:

<details>
<summary>Code (quota_server.cpp)</summary>

```cpp
// A metrics server whose Latest takes 200 ms and whose Watch sends one sample and
// then stays open until the client cancels it. The option limits the streams of a
// connection.
//   bash mkgrpc.sh quota_server.cpp
//   ./quota_server ADDRESS LIMIT      LIMIT 0: leave the option alone
#include <grpcpp/grpcpp.h>

#include <chrono>
#include <cstdlib>
#include <memory>
#include <thread>

#include "metric_service.grpc.pb.h"

using std::chrono::milliseconds;

class quota_service final : public metrics::MetricService::Service {
    grpc::Status Latest(grpc::ServerContext*, const metrics::LatestRequest* request,
                        metrics::Sample* response) override {
        std::this_thread::sleep_for(milliseconds(200));
        response->set_name(request->name());
        return grpc::Status::OK;
    }

    grpc::Status Watch(grpc::ServerContext* context, const metrics::WatchRequest* request,
                       grpc::ServerWriter<metrics::Sample>* writer) override {
        metrics::Sample sample;
        sample.set_name(request->name());
        writer->Write(sample);
        while (!context->IsCancelled()) std::this_thread::sleep_for(milliseconds(10));
        return grpc::Status::CANCELLED;
    }
};

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    int limit = atoi(argv[2]);
    quota_service service;
    grpc::ServerBuilder builder;
    if (limit > 0) builder.AddChannelArgument(GRPC_ARG_MAX_CONCURRENT_STREAMS, limit);
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (quota_client.cpp)</summary>

```cpp
// Several calls at the same time, each from its own thread, on one channel or on
// more. The channels are READY before the first call. The calls start 5 ms apart,
// so that their order is always the same. One line per call: number, method, time
// in ms, status.
//   bash mkgrpc.sh quota_client.cpp
//   ./quota_client ADDRESS CHANNELS LAST_DEADLINE_MS METHOD...
// METHOD is latest or watch, one call per word. The deadline is that of the last
// call. The watch calls are cancelled when the last call has ended. CHANNELS is a
// number (each channel has its own connection), or "scale": one channel that may
// open a second connection. Needs stream_log.h.
#include <cstdlib>
#include <deque>
#include <string>
#include <thread>
#include <vector>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

using metrics::MetricService;

struct call {
    std::string method;
    int deadline_ms = 5000;
    grpc::ClientContext context;
    std::string result;
};

void run_call(MetricService::Stub* stub, call* c) {
    auto start = std::chrono::steady_clock::now();
    c->context.set_deadline(std::chrono::system_clock::now() +
                            std::chrono::milliseconds(c->deadline_ms));
    metrics::Sample sample;
    grpc::Status status;
    if (c->method == "watch") {
        metrics::WatchRequest request;
        request.set_name("cpu_temp");
        auto reader = stub->Watch(&c->context, request);
        while (reader->Read(&sample)) {}
        status = reader->Finish();
    } else {
        metrics::LatestRequest request;
        request.set_name("cpu_temp");
        status = stub->Latest(&c->context, request, &sample);
    }
    std::chrono::duration<double, std::milli> ms = std::chrono::steady_clock::now() - start;
    char text[32];
    snprintf(text, sizeof text, "%.1f ", ms.count());
    c->result = c->method + " " + text + status_text(status);
}

int main(int argc, char** argv) {
    if (argc < 5) return 1;
    std::string count = argv[2];
    grpc::ChannelArguments args;
    args.SetInt(GRPC_ARG_USE_LOCAL_SUBCHANNEL_POOL, 1);
    if (count == "scale") {
        args.SetServiceConfigJSON(
            "{\"connectionScaling\": {\"maxConnectionsPerSubchannel\": 2}}");
        count = "1";
    }
    std::vector<std::unique_ptr<MetricService::Stub>> stubs;
    for (int i = 0; i < std::stoi(count); i++) {
        auto channel =
            grpc::CreateCustomChannel(argv[1], grpc::InsecureChannelCredentials(), args);
        channel->WaitForConnected(std::chrono::system_clock::now() + std::chrono::seconds(5));
        stubs.push_back(MetricService::NewStub(channel));
    }

    std::deque<call> calls;                   // a ClientContext cannot move
    std::vector<std::thread> threads;
    for (int i = 4; i < argc; i++) {
        call& c = calls.emplace_back();
        c.method = argv[i];
        if (i == argc - 1) c.deadline_ms = atoi(argv[3]);
        threads.emplace_back(run_call, stubs[(i - 4) % stubs.size()].get(), &c);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    threads.back().join();
    for (call& c : calls) {
        if (c.method == "watch") c.context.TryCancel();
    }
    for (size_t i = 0; i + 1 < threads.size(); i++) threads[i].join();
    for (size_t i = 0; i < calls.size(); i++) printf("%zu %s\n", i + 1, calls[i].result.c_str());
}
```

</details>

<details>
<summary>Code (quota_lines.py)</summary>

```python
# The frames that open and end the streams of quota_client, for several runs: one
# row per frame with its time in every run, in ms since the first request, then
# the median and the range; below it, how long each call took and its status.
#   python3 quota_lines.py RUN...      reads RUN.log and RUN.pcap of every run
# Needs h2grpc.py and state_lines.py.
import sys
import h2grpc
from state_lines import number_events, print_row, print_table

def frame_text(frame, up):                    # None: a frame that is not shown
    if frame.type == 4 and not up and not frame.flags & 1:
        limits = [value for key, value in frame.settings if key == 3]
        if limits:
            return 'SETTINGS MAX_CONCURRENT_STREAMS=%d' % limits[0]
        return 'SETTINGS, no MAX_CONCURRENT_STREAMS'
    if frame.type == 1 and up:
        return 'HEADERS[%d]' % frame.sid
    if frame.type == 1 and frame.flags & 1:
        return 'HEADERS[%d] END_STREAM' % frame.sid
    if frame.type == 3:
        return 'RST_STREAM[%d]' % frame.sid
    return None

def read_frames(name):
    events = []
    numbers = {}                              # connections whose SYN is in the capture: it can
                                              # start with the last segments of an older one
    for s in h2grpc.read_pcap(name):
        up = s.dst == '198.51.100.10'
        texts = []
        if up and s.flags & 2:
            texts.append('SYN')
            numbers.setdefault(s.conn, len(numbers) + 1)
        if s.conn not in numbers:
            continue
        texts += [frame_text(f, up) for f in s.frames]
        way = 'to web  ' if up else 'from web'
        events += [(s.ns / 1e6, 'conn %d %s %s' % (numbers[s.conn], way, t)) for t in texts if t]
    start = min(ms for ms, text in events if 'to web   HEADERS' in text)
    return number_events(events, start)

print_table([read_frames(name + '.pcap') for name in sys.argv[1:]])
print('duration of each call')
calls = [[line.split(' ', 3) for line in open(name + '.log')] for name in sys.argv[1:]]
for same in zip(*calls):                      # one call, in every run
    results = {(number, method, status.strip()) for number, method, _, status in same}
    print_row([float(ms) for _, _, ms, _ in same],
              ' or '.join('call %s %s: %s' % r for r in sorted(results)))
```

</details>

<details>
<summary>Code (quota.sh)</summary>

```bash
# Three calls at once against a server that allows two streams per connection: they
# wait, run out of time, or get more connections. Five runs of each case.
#   unshare --user --map-root-user --net --mount bash quota.sh
# Needs capture, office.sh, grpclab.sh, quota_server, quota_client, quota_lines.py,
# state_lines.py, h2grpc.py.
. ./office.sh; . ./grpclab.sh
address=198.51.100.10:50051

five_runs() {                                 # NAME TITLE, then the arguments of quota_client
    local name=quota_$1_ title=$2
    shift 2
    for run in 1 2 3 4 5; do
        record 2000 $name$run.pcap
        on_laptop ./quota_client $address "$@" > $name$run.log
        wait $capture
    done
    echo "== $title"
    python3 quota_lines.py ${name}1 ${name}2 ${name}3 ${name}4 ${name}5
}

serve quota_server.log 50051 ./quota_server $address 2
five_runs wait "limit 2, one channel" 1 5000 latest latest latest
five_runs deadline "limit 2, one channel, the third call has a deadline of 100 ms" \
    1 100 latest latest latest
five_runs watch "limit 2, two open watch calls, the third call has a deadline of 1000 ms" \
    1 1000 watch watch latest
five_runs channels "limit 2, two channels, each with its own subchannel pool" \
    2 5000 latest latest latest
five_runs scale "limit 2, one channel, maxConnectionsPerSubchannel 2" \
    scale 5000 latest latest latest
stop_server
serve quota_server.log 50051 ./quota_server $address 0
five_runs nolimit "no limit, one channel" 1 5000 latest latest latest
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh quota_server.cpp quota_client.cpp
unshare --user --map-root-user --net --mount bash quota.sh
# -> == limit 2, one channel
# ->  run 1 run 2 run 3 run 4 run 5 |median   min..max
# ->    -44   -44   -41   -44   -42 |   -44    -44..-41    conn 1 to web   SYN
# ->     -2    -4    -1    -4    -1 |    -2     -4..-1     conn 1 from web SETTINGS MAX_CONCURRENT_STREAMS=2
# ->      0     0     0     0     0 |     0      0..0      conn 1 to web   HEADERS[1]
# ->      4     5     5     4     5 |     5      4..5      conn 1 to web   HEADERS[3]
# ->    222   221   220   221   221 |   221    220..222    conn 1 from web HEADERS[1] END_STREAM
# ->    223   221   221   221   221 |   221    221..223    conn 1 to web   HEADERS[5]
# ->    225   226   226   224   226 |   226    224..226    conn 1 from web HEADERS[3] END_STREAM
# ->    443   442   442   442   442 |   442    442..443    conn 1 from web HEADERS[5] END_STREAM
# -> duration of each call
# ->    224   221   221   223   221 |   221    221..224    call 1 latest: OK
# ->    221   221   221   221   221 |   221    221..221    call 2 latest: OK
# ->    434   432   432   433   432 |   432    432..434    call 3 latest: OK
# -> == limit 2, one channel, the third call has a deadline of 100 ms
# ->  run 1 run 2 run 3 run 4 run 5 |median   min..max
# ->    -43   -41   -41   -42   -42 |   -42    -43..-41    conn 1 to web   SYN
# ->     -2    -1    -1    -1    -1 |    -1     -2..-1     conn 1 from web SETTINGS MAX_CONCURRENT_STREAMS=2
# ->      0     0     0     0     0 |     0      0..0      conn 1 to web   HEADERS[1]
# ->      5     5     5     5     5 |     5      5..5      conn 1 to web   HEADERS[3]
# ->    222   221   221   221   221 |   221    221..222    conn 1 from web HEADERS[1] END_STREAM
# ->    226   226   226   226   226 |   226    226..226    conn 1 from web HEADERS[3] END_STREAM
# -> duration of each call
# ->    223   222   221   222   221 |   222    221..223    call 1 latest: OK
# ->    222   222   222   221   221 |   222    221..222    call 2 latest: OK
# ->    102   103   102   102   101 |   102    101..103    call 3 latest: DEADLINE_EXCEEDED: Deadline Exceeded
# -> == limit 2, two open watch calls, the third call has a deadline of 1000 ms
# ->  run 1 run 2 run 3 run 4 run 5 |median   min..max
# ->    -42   -42   -42   -41   -44 |   -42    -44..-41    conn 1 to web   SYN
# ->     -1    -1    -1    -1    -2 |    -1     -2..-1     conn 1 from web SETTINGS MAX_CONCURRENT_STREAMS=2
# ->      0     0     0     0     0 |     0      0..0      conn 1 to web   HEADERS[1]
# ->      5     5     5     5     7 |     5      5..7      conn 1 to web   HEADERS[3]
# ->   1012  1013  1014  1013  1015 |  1013   1012..1015   conn 1 to web   RST_STREAM[1]
# ->   1013  1013  1015  1014  1015 |  1014   1013..1015   conn 1 to web   RST_STREAM[3]
# -> duration of each call
# ->   1014  1014  1015  1014  1016 |  1014   1014..1016   call 1 watch: CANCELLED: Stream removed (CANCELLED)
# ->   1008  1009  1010  1009  1009 |  1009   1008..1010   call 2 watch: CANCELLED: Stream removed (CANCELLED)
# ->   1002  1003  1002  1002  1003 |  1002   1002..1003   call 3 latest: DEADLINE_EXCEEDED: Deadline Exceeded
# -> == limit 2, two channels, each with its own subchannel pool
# ->  run 1 run 2 run 3 run 4 run 5 |median   min..max
# ->    -83   -88   -87   -89   -84 |   -87    -89..-83    conn 1 to web   SYN
# ->    -42   -46   -46   -48   -43 |   -46    -48..-42    conn 1 from web SETTINGS MAX_CONCURRENT_STREAMS=2
# ->    -41   -42   -42   -42   -42 |   -42    -42..-41    conn 2 to web   SYN
# ->     -1    -1    -1    -1    -1 |    -1     -1..-1     conn 2 from web SETTINGS MAX_CONCURRENT_STREAMS=2
# ->      0     0     0     0     0 |     0      0..0      conn 1 to web   HEADERS[1]
# ->      5     5     5     5     5 |     5      5..5      conn 2 to web   HEADERS[1]
# ->     10    11    10    10    10 |    10     10..11     conn 1 to web   HEADERS[3]
# ->    221   221   221   221   222 |   221    221..222    conn 1 from web HEADERS[1] END_STREAM
# ->    225   226   226   226   226 |   226    225..226    conn 2 from web HEADERS[1] END_STREAM
# ->    230   232   231   232   232 |   232    230..232    conn 1 from web HEADERS[3] END_STREAM
# -> duration of each call
# ->    221   222   221   222   224 |   222    221..224    call 1 latest: OK
# ->    221   222   221   222   222 |   222    221..222    call 2 latest: OK
# ->    221   224   221   222   223 |   222    221..224    call 3 latest: OK
# -> == limit 2, one channel, maxConnectionsPerSubchannel 2
# ->  run 1 run 2 run 3 run 4 run 5 |median   min..max
# ->    -42   -42   -44   -41   -41 |   -42    -44..-41    conn 1 to web   SYN
# ->     -1    -1    -3     0    -1 |    -1     -3..0      conn 1 from web SETTINGS MAX_CONCURRENT_STREAMS=2
# ->      0     0     0     0     0 |     0      0..0      conn 1 to web   HEADERS[1]
# ->      5     5     7     5     5 |     5      5..7      conn 1 to web   HEADERS[3]
# ->     10    10    13    10    10 |    10     10..13     conn 2 to web   SYN
# ->     51    51    53    51    51 |    51     51..53     conn 2 from web SETTINGS MAX_CONCURRENT_STREAMS=2
# ->     51    52    54    51    52 |    52     51..54     conn 2 to web   HEADERS[1]
# ->    221   220   221   220   221 |   221    220..221    conn 1 from web HEADERS[1] END_STREAM
# ->    226   225   228   225   226 |   226    225..228    conn 1 from web HEADERS[3] END_STREAM
# ->    272   272   274   272   272 |   272    272..274    conn 2 from web HEADERS[1] END_STREAM
# -> duration of each call
# ->    222   221   222   221   221 |   221    221..222    call 1 latest: OK
# ->    222   221   222   221   221 |   221    221..222    call 2 latest: OK
# ->    263   263   264   262   263 |   263    262..264    call 3 latest: OK
# -> == no limit, one channel
# ->  run 1 run 2 run 3 run 4 run 5 |median   min..max
# ->    -41   -41   -42   -41   -42 |   -41    -42..-41    conn 1 to web   SYN
# ->      0    -1    -1    -1    -1 |    -1     -1..0      conn 1 from web SETTINGS, no MAX_CONCURRENT_STREAMS
# ->      0     0     0     0     0 |     0      0..0      conn 1 to web   HEADERS[1]
# ->      5     5     5     5     5 |     5      5..5      conn 1 to web   HEADERS[3]
# ->     10    10    11    10    10 |    10     10..11     conn 1 to web   HEADERS[5]
# ->    221   220   221   221   221 |   221    220..221    conn 1 from web HEADERS[1] END_STREAM
# ->    226   225   226   226   225 |   226    225..226    conn 1 from web HEADERS[3] END_STREAM
# ->    231   231   231   231   230 |   231    230..231    conn 1 from web HEADERS[5] END_STREAM
# -> duration of each call
# ->    221   222   222   223   222 |   222    221..223    call 1 latest: OK
# ->    221   221   221   222   221 |   221    221..222    call 2 latest: OK
# ->    221   222   222   222   221 |   222    221..222    call 3 latest: OK
```

</details>

Mốc 0 là lúc request đầu tiên rời `laptop`. Một lời gọi không phải chờ mất 221 ms, gồm 200 ms trong handler và một RTT. Lời gọi thứ ba ở mỗi ca:

<div align="center">

| Ca | Lời gọi thứ ba | Trung vị |
|:---|:---|---:|
| Giới hạn 2 | Chờ một stream kết thúc, rồi mới gửi | 432 ms |
| Giới hạn 2, deadline 100 ms | `DEADLINE_EXCEEDED`, không có frame nào trên dây | 102 ms |
| Giới hạn 2, hai `Watch` đang mở, deadline 1 giây | `DEADLINE_EXCEEDED`, không có frame nào trên dây | 1002 ms |
| Giới hạn 2, hai channel có kết nối riêng | Chạy ngay trên kết nối kia | 222 ms |
| Giới hạn 2, `maxConnectionsPerSubchannel` là 2 | Channel mở thêm một kết nối | 263 ms |
| Không giới hạn | Chạy ngay | 222 ms |

</div>

- **Deadline chạy cả trong hàng đợi.** `HEADERS[5]` chỉ rời máy sau khi stream 1 kết thúc. Khi deadline tới trước lúc đó, server không hề biết có lời gọi này. Câu lỗi `Deadline Exceeded` không cho biết điều đó.
- **Lời gọi dài giữ chỗ lâu.** Hai lời gọi `Watch` chiếm cả hai stream, và mọi lời gọi sau đó trên channel phải chờ. Vì vậy các luồng dài nên có channel riêng.
- **Cách gỡ là thêm kết nối.** Channel riêng chỉ có kết nối riêng khi tham số của nó khác, hay khi nó có kho riêng (mục 7.1). Cách thứ hai là `maxConnectionsPerSubchannel` trong service config, cấu hình bằng JSON gắn vào channel. Channel khi đó tự mở thêm kết nối khi hết chỗ. Giá trị mặc định là 1 ([client_channel_filter.cc dòng 869-875](https://github.com/grpc/grpc/blob/v1.86.1/src/core/client_channel/client_channel_filter.cc#L869-L875)).

Hàng đợi này nằm ở subchannel, không nằm trong chttp2. Trace của ca đầu tiên cho thấy điều đó:

<details>
<summary>Code</summary>

```bash
# Where the third call waits: the library's trace of the first case of quota.sh.
#   unshare --user --map-root-user --net --mount bash quota_trace.sh
# Needs office.sh, grpclab.sh, quota_server, quota_client. Each line keeps the name of
# the source file; pointers, times and the arguments of the channel are cut out.
. ./office.sh; . ./grpclab.sh
address=198.51.100.10:50051
serve quota_server.log 50051 ./quota_server $address 2
GRPC_VERBOSITY=debug GRPC_TRACE=subchannel_call on_laptop \
    ./quota_client $address 1 5000 latest latest latest 2>&1 |
    grep -E 'quota|created (queued )?call|queued call.*resuming|queued RPC|queue size=1|^[0-9] ' |
    grep -v 'queue size=0' |
    sed -E 's/^I.* ([a-z_]+\.cc):[0-9]+\] /\1  /; s/ ?0x[0-9a-f]+//g; s/ \{.*\}\}//' |
    sed -E 's/^([0-9] latest) [0-9.]+/\1/'
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash quota_trace.sh
# -> subchannel.cc  subchannel connection: attempting to get quota for an RPC...
# -> subchannel.cc    quota acquired: true
# -> subchannel.cc  subchannel: creating call on connection
# -> subchannel.cc  subchannel connection: created call
# -> subchannel.cc  subchannel connection: attempting to get quota for an RPC...
# -> subchannel.cc    quota acquired: true
# -> subchannel.cc  subchannel: creating call on connection
# -> subchannel.cc  subchannel connection: created call
# -> subchannel.cc  subchannel connection: attempting to get quota for an RPC...
# -> subchannel.cc    quota acquired: false
# -> subchannel.cc  subchannel: created queued call, queue size=1
# -> subchannel.cc  subchannel connection: call complete, returning quota
# -> subchannel.cc  subchannel: retrying RPCs from queue, queue size=1
# -> subchannel.cc    retrying first queued RPC, queue size=1
# -> subchannel.cc  subchannel connection: attempting to get quota for an RPC...
# -> subchannel.cc    quota acquired: true
# -> subchannel.cc  subchannel queued call: resuming on connected_subchannel
# -> subchannel.cc  subchannel connection: created call
# -> subchannel.cc  subchannel connection: call complete, returning quota
# -> subchannel.cc  subchannel connection: call complete, returning quota
# -> 1 latest OK
# -> 2 latest OK
# -> 3 latest OK
```

</details>

Hai lời gọi đầu lấy được chỗ (`quota acquired: true`). Lời gọi thứ ba thì không, nên vào hàng đợi (`queue size=1`). Khi lời gọi đầu trả chỗ, hàng đợi được thử lại và lời gọi thứ ba đi tiếp (`resuming`). Bản đề xuất A105 còn mô tả hàng đợi nằm ở tầng transport, tức chttp2 ([A105-max_concurrent_streams-connection-scaling.md dòng 31-34](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/A105-max_concurrent_streams-connection-scaling.md?plain=1#L31-L34)). Từ khi một subchannel giữ được nhiều kết nối, hàng đợi phải nằm phía trên chúng ([subchannel.cc dòng 1526-1532](https://github.com/grpc/grpc/blob/v1.86.1/src/core/client_channel/subchannel.cc#L1526-L1532)).

### 7.4. Kết nối lại với backoff

Khi không nối được, client chờ một khoảng rồi thử lại, và khoảng chờ tăng dần (exponential backoff). Từ lúc bắt đầu lần thử thứ $n$ tới lúc bắt đầu lần sau là $t_n$ giây:

$$
t_n = r \cdot \min(1.6^{\,n-1},\ 120), \quad 0.8 \le r \le 1.2
$$

Trong đó $r$ là số ngẫu nhiên ([connection-backoff.md dòng 24-39](https://github.com/grpc/grpc/blob/v1.86.1/doc/connection-backoff.md?plain=1#L24-L39), [subchannel.cc dòng 79-83](https://github.com/grpc/grpc/blob/v1.86.1/src/core/client_channel/subchannel.cc#L79-L83)). Phần ngẫu nhiên (jitter) làm các client bắt đầu cùng lúc tản ra ([connection-backoff.md dòng 45-47](https://github.com/grpc/grpc/blob/v1.86.1/doc/connection-backoff.md?plain=1#L45-L47)). Nhờ vậy một server vừa chạy lại không nhận mọi client trong cùng một lúc.

Lab dưới đây cho năm client nối tới một địa chỉ không phục vụ được trong 70 giây. Mỗi client có hai lời gọi, một lời gọi thường và một lời gọi có `wait_for_ready`. Phía kia từ chối kết nối (`refused`), hay nhận kết nối TCP rồi đóng ngay (`closed`):

<details>
<summary>Code (backoff_client.cpp)</summary>

```cpp
// Two calls at the same time on one new channel, one of them with wait_for_ready:
// it keeps the channel trying until its deadline. Prints when each call ended.
//   bash mkgrpc.sh backoff_client.cpp
//   ./backoff_client ADDRESS DEADLINE_MS
// Needs stream_log.h.
#include <cstdlib>
#include <string>
#include <thread>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

using metrics::MetricService;

void run_call(MetricService::Stub* stub, int deadline_ms, bool wait) {
    auto start = std::chrono::steady_clock::now();
    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() +
                         std::chrono::milliseconds(deadline_ms));
    context.set_wait_for_ready(wait);
    metrics::LatestRequest request;
    request.set_name("cpu_temp");
    metrics::Sample sample;
    std::string status = status_text(stub->Latest(&context, request, &sample));
    std::chrono::duration<double> s = std::chrono::steady_clock::now() - start;
    printf("%s|%.2f|%s\n", wait ? "wait_for_ready" : "plain call", s.count(), status.c_str());
}

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    auto channel = grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials());
    auto stub = MetricService::NewStub(channel);
    std::thread plain(run_call, stub.get(), atoi(argv[2]), false);
    run_call(stub.get(), atoi(argv[2]), true);
    plain.join();
}
```

</details>

<details>
<summary>Code (backoff_peer.py)</summary>

```python
# Listens on the ports 50051 to 50055 and accepts TCP connections, but never sends a
# SETTINGS frame: it closes the connection at once, or says nothing.
#   python3 backoff_peer.py close|silent
import select
import socket
import sys

listeners = [socket.create_server(('', port)) for port in range(50051, 50056)]
silent = []                                   # keeps the connections open
while True:
    for listener in select.select(listeners, [], [])[0]:
        conn, _ = listener.accept()
        if sys.argv[1] == 'close':
            conn.close()
        else:
            silent.append(conn)
```

</details>

<details>
<summary>Code (backoff_syns.py)</summary>

```python
# The connection attempts of five clients in one capture: client 1 calls port 50051,
# client 5 port 50055. One row per attempt, with the time from its first SYN to the
# first SYN of the next attempt. The nominal pause is 1 s, 1.6 times more after each
# attempt, and 1 s again after a connection that carried a SETTINGS frame of the server.
#   python3 backoff_syns.py FILE.pcap
# Needs h2grpc.py.
import sys
import h2grpc

class attempt:
    def __init__(self):
        self.syns = []                        # s: the first SYN and the kernel's repeats
        self.answer = 'nothing'

def read_clients(name):                       # -> five lists of attempts
    clients = [{} for _ in range(5)]          # source port -> attempt
    for s in h2grpc.read_pcap(name):
        up = s.dst == '198.51.100.10'
        client, port = (s.dport, s.sport) if up else (s.sport, s.dport)
        a = clients[client - 50051].setdefault(port, attempt())
        if up and s.flags & 2:
            a.syns.append(s.ms / 1000)
        elif not up and a.answer != 'SETTINGS':
            if any(f.type == 4 for f in s.frames):
                a.answer = 'SETTINGS'
            elif s.flags & 2:
                a.answer = 'SYN+ACK'
            elif s.flags & 4 and a.answer == 'nothing':
                a.answer = 'RST'
    return [list(c.values()) for c in clients]

clients = read_clients(sys.argv[1])
print('attempt  answer    nominal  with jitter    client 1 to 5, s to the next attempt',
      '    in range')
pause = 1.0
for n, row in enumerate(zip(*[c[:-1] for c in clients]), 1):
    gaps = [c[n].syns[0] - c[n - 1].syns[0] for c in clients]
    seconds = ''.join('%7.2f' % gap for gap in gaps)
    answers = ' or '.join(sorted({a.answer for a in row}))
    if answers == 'SETTINGS':                 # the connection lived in this time
        print('%4d     %-8s %24s%s     no pause' % (n, answers, '', seconds))
        pause = 1.0
        continue
    low, high = round(pause * 0.8, 2), round(pause * 1.2, 2)
    inside = sum(low <= round(gap, 2) <= high for gap in gaps)
    print('%4d     %-8s %6.2f s  %5.2f..%-5.2f  %s     %d of 5' % (
        n, answers, pause, low, high, seconds, inside))
    pause = min(pause * 1.6, 120)
print('attempts of each client:', ' '.join(str(len(c)) for c in clients))

repeats = [a.syns for c in clients for a in c[:-1] if len(a.syns) > 1]
if repeats:
    print('SYNs of one attempt, s after its first SYN, in %d complete attempts:' % len(repeats))
    for k, times in enumerate(zip(*repeats)):
        after = [t - syns[0] for t, syns in zip(times, repeats)]
        print('  SYN %d: %5.2f..%.2f' % (k + 1, min(after), max(after)))
```

</details>

<details>
<summary>Code (backoff.sh)</summary>

```bash
# Five clients, each with its own port, try to reach a server for 70 s.
#   unshare --user --map-root-user --net --mount bash backoff.sh CASE
#     refused    nobody listens: the kernel of the web server answers with RST
#     closed     a peer accepts the connection and closes it at once
#     silent     a peer accepts the connection and sends nothing
#     dropped    the ISP drops the packets
#     doubling   the same, and the kernel doubles its pause after every SYN
# Needs capture, office.sh, grpclab.sh, backoff_client, backoff_peer.py, backoff_syns.py,
# h2grpc.py.
. ./office.sh; . ./grpclab.sh
case $1 in
    closed) serve backoff_peer.log 50055 python3 backoff_peer.py close ;;
    silent) serve backoff_peer.log 50055 python3 backoff_peer.py silent ;;
    dropped | doubling)
        ip netns exec isp nft add table ip lab
        ip netns exec isp nft add chain ip lab path '{ type filter hook forward priority 0; }'
        ip netns exec isp nft add rule ip lab path tcp dport 50051-50055 drop ;;&
    doubling) ip netns exec laptop sysctl -qw net.ipv4.tcp_syn_linear_timeouts=0 ;;
esac
record 72000 backoff_$1.pcap
clients=()
for i in 1 2 3 4 5; do
    on_laptop ./backoff_client 198.51.100.10:5005$i 70000 > backoff_$1$i.log &
    clients+=($!)
done
wait "${clients[@]}" $capture
echo "== $1"
python3 backoff_syns.py backoff_$1.pcap
echo "end of each call, s:"
for kind in "plain call" wait_for_ready; do
    grep -h "^$kind" backoff_$1[1-5].log | awk -F'|' '
        { times = times "  " $2; sub(/5005[1-5]/, "5005x", $3); seen[$3]++ }
        END { print "  " $1 times; for (text in seen) print "    " seen[text] " x " text }' |
        fold -s -w 100 | sed -E 's/ $//; s/^([^ ])/        \1/'
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh backoff_client.cpp
unshare --user --map-root-user --net --mount bash backoff.sh refused
# -> == refused
# -> attempt  answer    nominal  with jitter    client 1 to 5, s to the next attempt     in range
# ->    1     RST        1.00 s   0.80..1.20      1.18   0.94   0.91   0.83   1.04     5 of 5
# ->    2     RST        1.60 s   1.28..1.92      1.48   1.36   1.43   1.84   1.47     5 of 5
# ->    3     RST        2.56 s   2.05..3.07      2.59   2.18   2.80   2.58   2.24     5 of 5
# ->    4     RST        4.10 s   3.28..4.92      4.29   4.78   4.08   4.90   4.66     5 of 5
# ->    5     RST        6.55 s   5.24..7.86      6.08   7.41   6.28   6.95   7.14     5 of 5
# ->    6     RST       10.49 s   8.39..12.58    12.54  12.01  10.45   9.75   9.27     5 of 5
# ->    7     RST       16.78 s  13.42..20.13    14.25  15.58  15.80  14.63  13.99     5 of 5
# -> attempts of each client: 9 8 8 9 9
# -> end of each call, s:
# ->   plain call  0.02  0.02  0.02  0.02  0.02
# ->     5 x UNAVAILABLE: failed to connect to all addresses; last error: UNKNOWN:
# ->         ipv4:198.51.100.10:5005x: Failed to connect to remote host: Connection refused
# ->   wait_for_ready  70.00  70.00  70.00  70.00  70.00
# ->     5 x DEADLINE_EXCEEDED: Deadline Exceeded
unshare --user --map-root-user --net --mount bash backoff.sh closed
# -> == closed
# -> attempt  answer    nominal  with jitter    client 1 to 5, s to the next attempt     in range
# ->    1     SYN+ACK    1.00 s   0.80..1.20      0.86   1.07   0.99   0.82   1.00     5 of 5
# ->    2     SYN+ACK    1.60 s   1.28..1.92      1.29   1.70   1.83   1.38   1.59     5 of 5
# ->    3     SYN+ACK    2.56 s   2.05..3.07      2.35   2.66   2.55   2.97   2.33     5 of 5
# ->    4     SYN+ACK    4.10 s   3.28..4.92      4.08   3.79   4.09   4.45   4.78     5 of 5
# ->    5     SYN+ACK    6.55 s   5.24..7.86      7.83   7.81   5.93   5.34   6.81     5 of 5
# ->    6     SYN+ACK   10.49 s   8.39..12.58    11.93  12.03   8.44  11.17   9.50     5 of 5
# ->    7     SYN+ACK   16.78 s  13.42..20.13    15.09  14.49  15.92  14.40  16.50     5 of 5
# -> attempts of each client: 8 8 9 9 9
# -> end of each call, s:
# ->   plain call  0.04  0.04  0.04  0.04  0.04
# ->     5 x UNAVAILABLE: failed to connect to all addresses; last error: UNAVAILABLE:
# ->         ipv4:198.51.100.10:5005x: Socket closed
# ->   wait_for_ready  70.00  70.00  70.00  70.00  70.00
# ->     5 x DEADLINE_EXCEEDED: Deadline Exceeded
```

</details>

Mỗi dòng là một lần thử, với khoảng cách tới lần sau của năm client. Cả 70 khoảng cách đều nằm trong khoảng mà công thức cho phép. Sau bảy lần thất bại, khoảng chờ đã là 13 tới 20 giây. Mức 120 giây chỉ tới ở lần thử thứ 12.

Lời gọi thường thất bại cùng lần nối đầu tiên, sau 0.02 hay 0.04 giây. Lời gọi `wait_for_ready` chịu được mọi lần thất bại, và chỉ dừng ở deadline 70 giây. Khi đó câu lỗi chỉ còn là `Deadline Exceeded`, không nói gì về lỗi kết nối.

**Khi không có câu trả lời.** Khoảng chờ được tính từ lúc bắt đầu lần thử, không phải từ lúc nó thất bại. Mỗi lần thử lại được phép kéo dài ít nhất 20 giây ([subchannel.cc dòng 1335-1345](https://github.com/grpc/grpc/blob/v1.86.1/src/core/client_channel/subchannel.cc#L1335-L1345)). Ba ca dưới đây không trả lời gì: phía kia nhận kết nối mà không gửi SETTINGS (`silent`), và ISP bỏ mọi gói (`dropped`, `doubling`):

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash backoff.sh silent
# -> == silent
# -> attempt  answer    nominal  with jitter    client 1 to 5, s to the next attempt     in range
# ->    1     SYN+ACK    1.00 s   0.80..1.20     20.00  20.00  20.00  20.00  20.00     0 of 5
# ->    2     SYN+ACK    1.60 s   1.28..1.92     20.01  20.01  20.01  20.01  20.01     0 of 5
# ->    3     SYN+ACK    2.56 s   2.05..3.07     20.00  20.00  20.00  20.00  20.00     0 of 5
# -> attempts of each client: 4 4 4 4 4
# -> end of each call, s:
# ->   plain call  20.00  20.00  20.00  20.00  20.00
# ->     5 x UNAVAILABLE: failed to connect to all addresses; last error: UNKNOWN:
# ->         ipv4:198.51.100.10:5005x: connection attempt timed out before receiving SETTINGS frame
# ->   wait_for_ready  70.01  70.01  70.01  70.01  70.01
# ->     5 x DEADLINE_EXCEEDED: Deadline Exceeded
unshare --user --map-root-user --net --mount bash backoff.sh dropped
# -> == dropped
# -> attempt  answer    nominal  with jitter    client 1 to 5, s to the next attempt     in range
# ->    1     nothing    1.00 s   0.80..1.20     20.00  20.00  20.00  20.00  20.00     0 of 5
# ->    2     nothing    1.60 s   1.28..1.92     20.00  20.00  20.00  20.00  20.00     0 of 5
# ->    3     nothing    2.56 s   2.05..3.07     20.00  20.00  20.00  20.00  20.00     0 of 5
# -> attempts of each client: 4 4 4 4 4
# -> SYNs of one attempt, s after its first SYN, in 15 complete attempts:
# ->   SYN 1:  0.00..0.00
# ->   SYN 2:  1.00..1.04
# ->   SYN 3:  2.03..2.06
# ->   SYN 4:  3.05..3.09
# ->   SYN 5:  4.07..4.11
# ->   SYN 6:  5.10..5.14
# ->   SYN 7:  7.15..7.18
# ->   SYN 8: 11.18..11.21
# ->   SYN 9: 19.34..19.41
# -> end of each call, s:
# ->   plain call  20.01  20.00  20.00  20.00  20.00
# ->     2 x UNAVAILABLE: failed to connect to all addresses; last error: UNKNOWN:
# ->         ipv4:198.51.100.10:5005x: tcp handshaker shutdown
# ->     3 x UNAVAILABLE: failed to connect to all addresses; last error: UNKNOWN:
# ->         ipv4:198.51.100.10:5005x: Failed to connect to remote host: connect() timed out
# ->   wait_for_ready  70.00  70.00  70.00  70.00  70.00
# ->     5 x DEADLINE_EXCEEDED: Deadline Exceeded
unshare --user --map-root-user --net --mount bash backoff.sh doubling
# -> == doubling
# -> attempt  answer    nominal  with jitter    client 1 to 5, s to the next attempt     in range
# ->    1     nothing    1.00 s   0.80..1.20     20.00  20.00  20.00  20.00  20.00     0 of 5
# ->    2     nothing    1.60 s   1.28..1.92     20.00  20.00  20.00  20.00  20.00     0 of 5
# ->    3     nothing    2.56 s   2.05..3.07     20.00  20.00  20.00  20.00  20.00     0 of 5
# -> attempts of each client: 4 4 4 4 4
# -> SYNs of one attempt, s after its first SYN, in 15 complete attempts:
# ->   SYN 1:  0.00..0.00
# ->   SYN 2:  1.02..1.05
# ->   SYN 3:  3.06..3.10
# ->   SYN 4:  7.10..7.13
# ->   SYN 5: 15.16..15.23
# -> end of each call, s:
# ->   plain call  20.00  20.00  20.00  20.00  20.00
# ->     5 x UNAVAILABLE: failed to connect to all addresses; last error: UNKNOWN:
# ->         ipv4:198.51.100.10:5005x: tcp handshaker shutdown
# ->   wait_for_ready  70.00  70.00  70.00  70.00  70.00
# ->     5 x DEADLINE_EXCEEDED: Deadline Exceeded
```

</details>

Trong cả ba ca, các lần thử cách nhau đúng 20 giây. Lúc lần thử hết giờ, khoảng chờ 1 tới 3 giây đã qua từ lâu, nên lần sau bắt đầu ngay. Phần `SYNs of one attempt` là các SYN mà kernel tự gửi lại trong một lần thử. Linux 6.8 gửi lại năm lần đầu cách nhau 1 giây, rồi mới nhân đôi ([connection.md mục 2.2](../../../transport/tcp/connection/connection.md#22-mất-syn)). Ca `doubling` tắt cách mới này, nên SYN đi ở giây 1, 3, 7 và 15. Sau 20 giây, gRPC bỏ socket cũ và bắt đầu lại với socket mới.

<div align="center">

| Phía kia | Lần thử sau cách | Lời gọi thường thất bại sau | Câu lỗi |
|:---|:---|---:|:---|
| Từ chối kết nối (RST) | 1 s, 1.6 s, 2.56 s, ... | 0.02 s | `Connection refused` |
| Nhận kết nối rồi đóng | 1 s, 1.6 s, 2.56 s, ... | 0.04 s | `Socket closed` |
| Nhận kết nối, không gửi SETTINGS | 20 s | 20 s | `connection attempt timed out before receiving SETTINGS frame` |
| Bỏ mọi gói | 20 s | 20 s | `connect() timed out`, hay `tcp handshaker shutdown` |

</div>

Mọi ca đều cho mã `UNAVAILABLE` với phần đầu `failed to connect to all addresses; last error:`. Dòng cuối có hai câu cho cùng một sự kiện, vì hai timer 20 giây cùng chạy và cái nào hết trước thì đặt câu lỗi. Lời gọi có deadline ngắn hơn 20 giây thì không thấy các câu này, mà chỉ thấy `Deadline Exceeded`.

**Khi nào khoảng chờ về lại 1 giây.** Khoảng chờ chỉ bắt đầu lại khi client nhận được SETTINGS, vì lúc đó mới chắc rằng server đã nhận kết nối ([connection-backoff.md dòng 55-56](https://github.com/grpc/grpc/blob/v1.86.1/doc/connection-backoff.md?plain=1#L55-L56)). Bắt tay TCP xong chưa đủ: ở ca `closed`, khoảng chờ vẫn tăng. Trong lab dưới đây, server chạy từ giây 3.5 tới giây 7.5:

<details>
<summary>Code</summary>

```bash
# When the pause starts again at 1 s: five clients, each with its own port, find no
# server, then a server for a few seconds, then none again.
#   unshare --user --map-root-user --net --mount bash backoff_reset.sh
# Needs server, capture, office.sh, grpclab.sh, state_client, backoff_syns.py, h2grpc.py.
. ./office.sh; . ./grpclab.sh
record 40000 backoff_reset.pcap
clients=()
for i in 1 2 3 4 5; do
    on_laptop ./state_client 198.51.100.10:5005$i 1800000 0:wait 8500:wait 39000:end \
        > backoff_reset$i.log &
    clients+=($!)
done
sleep 3.5
servers=()
for i in 1 2 3 4 5; do
    serve backoff_server.log 5005$i ./server 198.51.100.10:5005$i
    servers+=($server)
done
sleep 4
kill "${servers[@]}"
wait "${clients[@]}" $capture
python3 backoff_syns.py backoff_reset.pcap
grep -h 'wait 1 ends' backoff_reset[1-5].log | cut -d' ' -f2- | sort | uniq -c
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash backoff_reset.sh
# -> attempt  answer    nominal  with jitter    client 1 to 5, s to the next attempt     in range
# ->    1     RST        1.00 s   0.80..1.20      1.17   1.12   0.92   1.09   1.08     5 of 5
# ->    2     RST        1.60 s   1.28..1.92      1.87   1.70   1.91   1.52   1.77     5 of 5
# ->    3     RST        2.56 s   2.05..3.07      2.48   2.29   2.54   2.50   2.98     5 of 5
# ->    4     SETTINGS                            2.99   3.38   3.12   3.39   2.67     no pause
# ->    5     RST        1.00 s   0.80..1.20      1.11   0.82   1.16   0.95   1.13     5 of 5
# ->    6     RST        1.60 s   1.28..1.92      1.88   1.41   1.88   1.40   1.69     5 of 5
# ->    7     RST        2.56 s   2.05..3.07      2.56   2.07   2.10   2.39   2.68     5 of 5
# ->    8     RST        4.10 s   3.28..4.92      4.65   4.71   4.91   4.10   4.89     5 of 5
# ->    9     RST        6.55 s   5.24..7.86      5.93   6.91   7.07   6.41   5.67     5 of 5
# ->   10     RST       10.49 s   8.39..12.58    12.06  12.13  10.88  12.28  11.26     5 of 5
# -> attempts of each client: 11 11 11 11 11
# ->       5 wait 1 ends: OK
```

</details>

Ba lần thử đầu gặp RST. Lần thứ tư nhận được SETTINGS, và lời gọi thành công. Sau khi server bị dừng, các khoảng chờ lại là 1, 1.6 và 2.56 giây. Nếu không bắt đầu lại, khoảng chờ đầu tiên sau đó đã là 6.55 giây.

Vì vậy sau một lần server ngừng lâu, client có thể cần hơn hai phút mới biết server đã chạy lại. Chương trình rút ngắn được thời gian này bằng `GRPC_ARG_MAX_RECONNECT_BACKOFF_MS` ([channel_arg_names.h dòng 196-200](https://github.com/grpc/grpc/blob/v1.86.1/include/grpc/impl/channel_arg_names.h#L196-L200)).

### 7.5. Keepalive

Một kết nối có thể chết mà không bên nào nhận được FIN hay RST, ví dụ khi thiết bị NAT trên đường quên nó ([note TCP keepalive mục 2](../../../transport/tcp/keepalive/keepalive.md#2-kết-nối-nhàn-rỗi-qua-nat)). Keepalive của gRPC phát hiện điều đó bằng PING của HTTP/2: gửi PING khi kết nối im lặng, rồi chờ PING ACK ([note HTTP/2 mục 9.4](../../http/version/2/2.md#94-ping)). Ở client nó tắt theo mặc định, và lời gọi trên một kết nối đã chết chỉ kết thúc ở deadline. Các tham số của nó ([keepalive.md dòng 32-39](https://github.com/grpc/grpc/blob/v1.86.1/doc/keepalive.md?plain=1#L32-L39), [ping_rate_policy.cc dòng 36-43](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/ping_rate_policy.cc#L36-L43)):

<div align="center">

| Tham số | Ý nghĩa | Client | Server |
|:---|:---|:---|:---|
| `grpc.keepalive_time_ms` | Im lặng bao lâu thì gửi PING | Tắt | 2 giờ |
| `grpc.keepalive_timeout_ms` | Theo tài liệu là thời gian chờ PING ACK. Ở bản 1.86.1 chỉ là thời gian chờ ACK của TCP | 20 giây | 20 giây |
| `grpc.http2.ping_timeout_ms` | Chờ PING ACK tối đa bao lâu, không có trong tài liệu | 1 phút khi keepalive bật | 1 phút |
| `grpc.keepalive_permit_without_calls` | 1 là gửi cả khi không có lời gọi nào | 0 | 0 |
| `grpc.http2.max_pings_without_data` | Số PING liên tiếp khi không gửi dữ liệu | 2 | Không giới hạn |
| `grpc.http2.min_ping_interval_without_data_ms` | Khoảng cách tối thiểu giữa hai PING nhận được | - | 5 phút |
| `grpc.http2.max_ping_strikes` | Số PING tới quá sớm được bỏ qua | - | 2 |

</div>

Dấu `-` là tham số không có tác dụng ở phía đó. Trong C++, mỗi tham số có một tên viết hoa, như `GRPC_ARG_KEEPALIVE_TIME_MS`. Chú thích của tên này trong header ghi mặc định 2 giờ mà không nói rằng ở client nó tắt ([channel_arg_names.h dòng 170-173](https://github.com/grpc/grpc/blob/v1.86.1/include/grpc/impl/channel_arg_names.h#L170-L173)).

**Đường truyền chết.** Trong lab dưới đây, sau 1 giây ISP bỏ mọi gói của kết nối đang mở, còn kết nối mới vẫn đi qua. Phần `call` có một lời gọi `Watch` đang chờ số đo thứ hai, phải tới ở giây 10. Phần `idle` gọi `Latest` ba lần, mỗi lần cách nhau 5 giây. Server và client nhận tham số từ dòng lệnh:

<details>
<summary>Code (alive_server.cpp)</summary>

```cpp
// The metrics server with channel arguments from the command line, under their real
// names. SIGTERM starts Server::Shutdown, which gives open calls GRACE_MS to finish.
// Prints a line when a Watch ends before its last sample.
// Needs the generated code of metric_service.proto.
//   bash mkgrpc.sh alive_server.cpp
//   ./alive_server ADDRESS GRACE_MS [NAME=VALUE...]
#include <grpcpp/grpcpp.h>
#include <signal.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>

#include "metric_service.grpc.pb.h"

using metrics::Sample;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

class metric_service final : public metrics::MetricService::Service {
    grpc::Status Latest(grpc::ServerContext*, const metrics::LatestRequest* request,
                        Sample* response) override {
        response->set_name(request->name());
        return grpc::Status::OK;
    }

    grpc::Status Watch(grpc::ServerContext* context, const metrics::WatchRequest* request,
                       grpc::ServerWriter<Sample>* writer) override {
        auto start = steady_clock::now();
        Sample sample;
        sample.set_name(request->name());
        int written = 0;
        while (written < request->count()) {
            auto next = steady_clock::now() + milliseconds(written ? request->interval_ms() : 0);
            while (steady_clock::now() < next && !context->IsCancelled()) {
                std::this_thread::sleep_for(milliseconds(5));
            }
            if (context->IsCancelled() || !writer->Write(sample)) {
                std::chrono::duration<double> lasted = steady_clock::now() - start;
                fprintf(stderr, "Watch: over after %.1f s, %d samples written\n", lasted.count(),
                        written);
                return grpc::Status::CANCELLED;
            }
            written++;
        }
        return grpc::Status::OK;
    }
};

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    sigset_t stop;
    sigemptyset(&stop);
    sigaddset(&stop, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &stop, nullptr);          // before gRPC starts its threads

    metric_service service;
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    for (int i = 3; i < argc; i++) {
        std::string arg = argv[i];
        size_t equal = arg.find('=');
        builder.AddChannelArgument(arg.substr(0, equal), atoi(argv[i] + equal + 1));
    }
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;

    int signal;
    sigwait(&stop, &signal);
    auto start = steady_clock::now();
    server->Shutdown(std::chrono::system_clock::now() + milliseconds(atoi(argv[2])));
    std::chrono::duration<double> took = steady_clock::now() - start;
    printf("Shutdown returned after %.1f s\n", took.count());
}
```

</details>

<details>
<summary>Code (alive_client.cpp)</summary>

```cpp
// Calls one after another on one channel, with channel arguments from the command line
// under their real names. Each line starts with the time since the program started.
// Needs stream_log.h and the generated code of metric_service.proto.
//   bash mkgrpc.sh alive_client.cpp
//   ./alive_client ADDRESS watch CALLS PAUSE_MS DEADLINE_MS [NAME=VALUE...]
//   ./alive_client ADDRESS latest CALLS PAUSE_MS DEADLINE_MS [NAME=VALUE...]
// watch: the server answers each call with two samples, PAUSE_MS apart.
// latest: unary calls, the client waits PAUSE_MS between them.
#include <absl/strings/str_format.h>

#include <cstdlib>
#include <thread>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

using metrics::MetricService;
using metrics::Sample;
using std::chrono::milliseconds;

void set_deadline(grpc::ClientContext* context, int deadline_ms) {
    context->set_deadline(std::chrono::system_clock::now() + milliseconds(deadline_ms));
}

void watch(MetricService::Stub* stub, int pause_ms, int deadline_ms) {
    grpc::ClientContext context;
    set_deadline(&context, deadline_ms);
    metrics::WatchRequest request;
    request.set_name("cpu_temp");
    request.set_count(2);
    request.set_interval_ms(pause_ms);
    auto reader = stub->Watch(&context, request);
    Sample sample;
    while (reader->Read(&sample)) print_line("sample");
    print_line(status_text(reader->Finish()));
}

void latest(MetricService::Stub* stub, int deadline_ms) {
    auto start = std::chrono::steady_clock::now();
    grpc::ClientContext context;
    set_deadline(&context, deadline_ms);
    metrics::LatestRequest request;
    request.set_name("cpu_temp");
    Sample sample;
    grpc::Status status = stub->Latest(&context, request, &sample);
    std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
    print_line(absl::StrFormat("after %4.0f ms: ", took.count()) + status_text(status));
}

int main(int argc, char** argv) {
    if (argc < 6) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string command = argv[2];
    int calls = atoi(argv[3]);
    int pause_ms = atoi(argv[4]);
    int deadline_ms = atoi(argv[5]);
    grpc::ChannelArguments args;
    for (int i = 6; i < argc; i++) {
        std::string arg = argv[i];
        size_t equal = arg.find('=');
        args.SetInt(arg.substr(0, equal), atoi(argv[i] + equal + 1));
    }
    call_start = std::chrono::steady_clock::now();
    auto channel = grpc::CreateCustomChannel(argv[1], grpc::InsecureChannelCredentials(), args);
    auto stub = MetricService::NewStub(channel);
    for (int i = 0; i < calls; i++) {
        if (command == "watch") {
            watch(stub.get(), pause_ms, deadline_ms);
        } else {
            if (i > 0) std::this_thread::sleep_for(milliseconds(pause_ms));
            latest(stub.get(), deadline_ms);
        }
    }
}
```

</details>

<details>
<summary>Code (alive_frames.py)</summary>

```python
# The PINGs of the client and the GOAWAYs of every connection in a capture, in ms since
# the first SYN.
#   python3 alive_frames.py FILE.pcap
# Needs h2grpc.py. "sent again" counts the retransmissions of the laptop's TCP.
import sys
import h2grpc

def read_conns(name):                         # -> the connections that start in the capture
    conns = {}
    for s in h2grpc.read_pcap(name):
        if s.flags & 2 and s.src != '198.51.100.10':
            conns[s.conn] = {'start': s.ms, 'pings': [], 'again': 0, 'goaways': []}
        if s.conn not in conns:
            continue                          # an older one, TCP still repeats its last bytes
        c = conns[s.conn]
        up = s.src != '198.51.100.10'
        c['again'] += up and s.again
        for f in s.frames:
            if f.name == 'PING' and up and not f.flags & 1:
                c['pings'].append(s.ms)
            if f.name == 'GOAWAY':
                c['goaways'].append((s.ms, h2grpc.NAMES[s.src], h2grpc.show(f)))
    return list(conns.values())

if __name__ == '__main__':
    for number, c in enumerate(read_conns(sys.argv[1]), 1):
        pings = ' '.join('%.0f' % ms for ms in c['pings']) or 'never'
        again = ', segments sent again: %d' % c['again'] if c['again'] else ''
        print('  connection %d opened at %.0f, client PING at %s%s' % (
            number, c['start'], pings, again))
        for ms, name, text in c['goaways']:
            print('    %.0f %s: %s' % (ms, name, text))
```

</details>

<details>
<summary>Code (alive_runs.py)</summary>

```python
# One number out of each run of alive_dead.sh or alive_frozen.sh, with median and range:
#   python3 alive_runs.py ping|second RUN...      reads RUN.log and RUN.pcap
# ping: from the client's last PING on the first connection to the last line of the log.
# second: how long the second call took. Needs alive_frames.py and h2grpc.py.
import re
import statistics
import sys
import alive_frames

values = []
for run in sys.argv[2:]:
    lines = open(run + '.log').read().splitlines()
    if sys.argv[1] == 'ping':
        ping = alive_frames.read_conns(run + '.pcap')[0]['pings'][-1]
        values.append(float(lines[-1].split()[0]) - ping)
    else:
        values.append(float(re.search(r'after +(\d+) ms', lines[1])[1]))
what = {'ping': 'last PING to the end of the call', 'second': 'second call'}[sys.argv[1]]
print('  5 runs, %s: %s ms, median %.0f, %.0f to %.0f' % (
    what, ' '.join('%.0f' % v for v in values), statistics.median(values),
    min(values), max(values)))
```

</details>

<details>
<summary>Code (alive_dead.sh)</summary>

```bash
#!/bin/bash
# The path between client and server dies without a word: after 1 s a firewall at the ISP
# drops every packet of the open connection. New connections still pass.
# Needs ./alive_server, ./alive_client, ./capture, h2grpc.py, alive_frames.py,
# alive_runs.py, office.sh and grpclab.sh.
#   unshare --user --map-root-user --net --mount bash alive_dead.sh call|idle
. ./office.sh
. ./grpclab.sh
ip netns exec isp nft -f - <<'END'
table ip cut {
    chain forward { type filter hook forward priority 0; }
}
END
cut_path() {
    local port
    port=$(ip netns exec laptop ss -tnH state established 'dport = :50051' |
        awk '{ sub(".*:", "", $3); print $3 }')
    ip netns exec isp nft add rule ip cut forward tcp sport "$port" tcp dport 50051 drop
    ip netns exec isp nft add rule ip cut forward tcp sport 50051 tcp dport "$port" drop
}
try() {                                       # try MS NAME ARGUMENTS... of alive_client
    serve alive_server.log 50051 ./alive_server 0.0.0.0:50051 0
    record "$1" "$2.pcap"
    on_laptop ./alive_client 198.51.100.10:50051 "${@:3}" > "$2.log" &
    local client=$!
    sleep 1
    cut_path
    wait $client
    wait $capture
    stop_server
}
once() {                                      # once MS ARGUMENTS...
    echo "-- alive_client ${*:2}" | fold -s -w 100
    try "$1" alive_dead_1 "${@:2}"
    cat alive_dead_1.log
    python3 alive_frames.py alive_dead_1.pcap
}
several() {                                   # several ping|second MS ARGUMENTS...: five runs
    once "${@:2}"
    for run in 2 3 4 5; do try "$2" "alive_dead_$run" "${@:3}"; done
    python3 alive_runs.py "$1" alive_dead_{1,2,3,4,5}
}
time=grpc.keepalive_time_ms=2000
timeout=grpc.keepalive_timeout_ms
case $1 in
call)
    once 26000 watch 1 10000 25000
    several ping 6000 watch 1 10000 25000 $time $timeout=1000
    several ping 9000 watch 1 10000 25000 $time $timeout=4000 ;;
idle)
    once 21500 latest 3 5000 5000
    several second 13000 latest 3 5000 5000 $time $timeout=1000
    several second 13000 latest 3 5000 5000 $time $timeout=1000 \
        grpc.keepalive_permit_without_calls=1 ;;
esac
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh alive_server.cpp
bash mkgrpc.sh alive_client.cpp
unshare --user --map-root-user --net --mount bash alive_dead.sh call
# -> -- alive_client watch 1 10000 25000
# ->    69.4 ms  sample
# -> 25010.1 ms  DEADLINE_EXCEEDED: Stream removed (Deadline Exceeded)
# ->   connection 1 opened at 0, client PING at 66, segments sent again: 1
# -> -- alive_client watch 1 10000 25000 grpc.keepalive_time_ms=2000 grpc.keepalive_timeout_ms=1000
# ->    64.3 ms  sample
# ->  3602.0 ms  UNAVAILABLE: Stream removed (recvmsg:Connection timed out (110))
# ->   connection 1 opened at 0, client PING at 63 2085, segments sent again: 3
# ->   5 runs, last PING to the end of the call: 1517 1466 1494 1472 1495 ms, median 1494, 1466 to 1517
# -> -- alive_client watch 1 10000 25000 grpc.keepalive_time_ms=2000 grpc.keepalive_timeout_ms=4000
# ->    71.6 ms  sample
# ->  6574.2 ms  UNAVAILABLE: Stream removed (recvmsg:Connection timed out (110))
# ->   connection 1 opened at 0, client PING at 70 2091, segments sent again: 5
# ->   5 runs, last PING to the end of the call: 4483 4529 4511 4517 4501 ms, median 4511, 4483 to 4529
unshare --user --map-root-user --net --mount bash alive_dead.sh idle
# -> -- alive_client latest 3 5000 5000
# ->    73.1 ms  after   71 ms: OK
# -> 10075.2 ms  after 5002 ms: DEADLINE_EXCEEDED: Deadline Exceeded
# -> 20077.2 ms  after 5002 ms: DEADLINE_EXCEEDED: Deadline Exceeded
# ->   connection 1 opened at 0, client PING at 68, segments sent again: 7
# -> -- alive_client latest 3 5000 5000 grpc.keepalive_time_ms=2000 grpc.keepalive_timeout_ms=1000
# ->    63.9 ms  after   63 ms: OK
# ->  6559.6 ms  after 1496 ms: UNAVAILABLE: Stream removed (recvmsg:Connection timed out (110))
# -> 11622.6 ms  after   63 ms: OK
# ->   connection 1 opened at 0, client PING at 62, segments sent again: 3
# ->   connection 2 opened at 11559, client PING at 11621
# ->   5 runs, second call: 1496 1513 1495 1508 1496 ms, median 1496, 1495 to 1513
# -> -- alive_client latest 3 5000 5000 grpc.keepalive_time_ms=2000 grpc.keepalive_timeout_ms=1000
# -> grpc.keepalive_permit_without_calls=1
# ->    64.2 ms  after   63 ms: OK
# ->  5128.4 ms  after   63 ms: OK
# -> 10150.2 ms  after   22 ms: OK
# ->   connection 1 opened at 0, client PING at 62 2083, segments sent again: 3
# ->   connection 2 opened at 5064, client PING at 5127 7149 10127 10148
# ->   5 runs, second call: 63 62 62 65 62 ms, median 62, 62 to 65
```

</details>

Ca nào có dòng `5 runs` thì chạy năm lần, các ca khác chạy một lần. PING đầu tiên của mỗi kết nối, lúc 62 tới 70 ms, là của phép đo BDP (mục 3.1), không phải của keepalive. Với `Watch`:

- **Không có keepalive**, client không biết gì cho tới deadline ở giây 25. Không có deadline thì nó chờ mãi.
- **Có keepalive 2 giây**, PING rời client lúc 2085 ms, tức 2 giây sau byte cuối cùng nhận được. Lời gọi kết thúc với `Connection timed out` 1.5 giây sau PING. Khi timeout là 4 giây thay vì 1 giây, khoảng này là 4.5 giây.
- **Kernel là bên phát hiện.** Khi keepalive bật, gRPC đặt socket option `TCP_USER_TIMEOUT` bằng `grpc.keepalive_timeout_ms` ([posix_interface_posix.cc dòng 325-362](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/event_engine/posix_engine/posix_interface_posix.cc#L325-L362)). Kernel bỏ kết nối khi dữ liệu đã gửi không được ACK quá lâu. Nó tính từ lần gửi lại đầu tiên do RTO, nên có thêm khoảng 0.5 giây ([note về gửi lại mục 6.3](../../../transport/tcp/retransmission/retransmission.md#63-giới-hạn-trước-khi-hủy-kết-nối)). `segments sent again` là số lần gửi lại của TCP.

Với ba lời gọi `Latest`, lời gọi đầu thành công, rồi kết nối chết trong lúc nghỉ:

<div align="center">

| Tham số ở client | Lời gọi 2 | Lời gọi 3 |
|:---|:---|:---|
| Mặc định | `DEADLINE_EXCEEDED` sau 5 giây | `DEADLINE_EXCEEDED` sau 5 giây |
| Keepalive 2 giây | `UNAVAILABLE` sau 1.5 giây | `OK`, trên kết nối mới |
| Keepalive 2 giây, `permit_without_calls` bằng 1 | `OK` sau 62 ms, trên kết nối mới | `OK` sau 22 ms |

</div>

- Hết deadline không đóng kết nối. Vì vậy ở dòng đầu, lời gọi 3 lại đi vào chính kết nối đã chết.
- Ở dòng thứ hai không có PING nào trong 5 giây nghỉ, vì lúc đó không có lời gọi nào ([chttp2_transport.cc dòng 3299-3300](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L3299-L3300)). Lời gọi 2 vẫn hỏng sớm hơn deadline, vì `TCP_USER_TIMEOUT` áp dụng cho cả các byte của request.
- Ở dòng cuối, PING đi trong lúc nghỉ, và kết nối đã bị đóng trước khi lời gọi 2 bắt đầu. Trong năm lần chạy, lời gọi này mất 62 tới 65 ms.

**Process bị treo.** Khi process của server treo mà máy của nó vẫn chạy, kernel vẫn ACK mọi segment, nên `TCP_USER_TIMEOUT` không có tác dụng. Chỉ việc thiếu PING ACK mới cho biết server không còn làm việc. Lab dưới đây dừng process của server bằng SIGSTOP:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The server process stops (SIGSTOP) 1 s after the call began, but its kernel still
# acknowledges every TCP segment. When does a client with keepalive notice it?
# Needs ./alive_server, ./alive_client, ./capture, h2grpc.py, alive_frames.py,
# alive_runs.py, office.sh and grpclab.sh.
#   unshare --user --map-root-user --net --mount bash alive_frozen.sh
. ./office.sh
. ./grpclab.sh
try() {                                       # try MS NAME ARGUMENTS... of alive_client
    serve alive_server.log 50051 ./alive_server 0.0.0.0:50051 0
    record "$1" "$2.pcap"
    on_laptop ./alive_client 198.51.100.10:50051 "${@:3}" > "$2.log" &
    local client=$!
    sleep 1
    kill -STOP "$server"
    wait $client
    kill -CONT "$server"
    wait $capture
    stop_server
}
args='watch 1 90000 100000 grpc.keepalive_time_ms=2000 grpc.keepalive_timeout_ms=1000'
echo "-- alive_client $args" | fold -s -w 100
try 63500 alive_frozen_1 $args
cat alive_frozen_1.log
python3 alive_frames.py alive_frozen_1.pcap
args="$args grpc.http2.ping_timeout_ms=1000"
echo "-- alive_client $args" | fold -s -w 100
for run in 1 2 3 4 5; do try 4500 "alive_frozen_$run" $args; done
cat alive_frozen_1.log
python3 alive_frames.py alive_frozen_1.pcap
python3 alive_runs.py ping alive_frozen_{1,2,3,4,5}
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash alive_frozen.sh
# -> -- alive_client watch 1 90000 100000 grpc.keepalive_time_ms=2000 grpc.keepalive_timeout_ms=1000
# ->    63.4 ms  sample
# -> 62086.8 ms  UNAVAILABLE: Stream removed (ping timeout)
# ->   connection 1 opened at 0, client PING at 62 2083
# ->     62085 laptop: GOAWAY[0] 20 last_stream_id=0 ENHANCE_YOUR_CALM debug=ping_timeout
# -> -- alive_client watch 1 90000 100000 grpc.keepalive_time_ms=2000 grpc.keepalive_timeout_ms=1000
# -> grpc.http2.ping_timeout_ms=1000
# ->    63.4 ms  sample
# ->  3085.6 ms  UNAVAILABLE: Stream removed (ping timeout)
# ->   connection 1 opened at 0, client PING at 62 2083
# ->     3084 laptop: GOAWAY[0] 20 last_stream_id=0 ENHANCE_YOUR_CALM debug=ping_timeout
# ->   5 runs, last PING to the end of the call: 1003 1004 1003 1003 1004 ms, median 1003, 1003 to 1004
```

</details>

Ở ca đầu, chạy một lần, timeout là 1 giây mà client chờ 60 giây. Trong bản 1.86.1, timer dùng `grpc.keepalive_timeout_ms` không bao giờ chạy. Code chỉ đặt timer này khi nó đã được đặt từ trước ([writing.cc dòng 797-812](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/writing.cc#L797-L812)), còn giá trị ban đầu của nó là chưa đặt ([internal.h dòng 570-572](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/internal.h#L570-L572)). Test của chính gRPC cũng ghi rằng chttp2 không thi hành tham số này ([keepalive_timeout.cc dòng 60-62](https://github.com/grpc/grpc/blob/v1.86.1/test/core/end2end/tests/keepalive_timeout.cc#L60-L62)). Thứ kết thúc lời gọi là một timer khác, `grpc.http2.ping_timeout_ms`. Mặc định của nó là 1 phút khi keepalive bật, và vô hạn khi keepalive tắt ([chttp2_transport.cc dòng 453-458](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L453-L458)). Tên này chỉ có trong một header nội bộ ([internal_channel_arg_names.h dòng 22](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/internal_channel_arg_names.h#L22)). Đặt nó bằng 1000 ms thì client phát hiện sau khoảng 1 giây, đúng như tài liệu mô tả cho `GRPC_ARG_KEEPALIVE_TIMEOUT_MS` ([keepalive.md dòng 11-12](https://github.com/grpc/grpc/blob/v1.86.1/doc/keepalive.md?plain=1#L11-L12)).

**Client biến mất.** Khi máy của client mất mạng giữa lời gọi, server cũng cần biết để dừng handler. Lab dưới đây có năm client gọi `Watch` không có deadline, rồi sau 1 giây ISP bỏ mọi gói. Handler gửi số đo mỗi 500 ms, hay im lặng sau số đo đầu:

<details>
<summary>Code (alive_watch.cpp)</summary>

```cpp
// One Watch without a deadline. Prints a line for every sample.
// Needs the generated code of metric_service.proto.
//   bash mkgrpc.sh alive_watch.cpp
//   ./alive_watch ADDRESS SAMPLES PAUSE_MS
#include <grpcpp/grpcpp.h>

#include <cstdio>
#include <cstdlib>

#include "metric_service.grpc.pb.h"

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    auto stub = metrics::MetricService::NewStub(
        grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials()));
    grpc::ClientContext context;
    metrics::WatchRequest request;
    request.set_name("cpu_temp");
    request.set_count(atoi(argv[2]));
    request.set_interval_ms(atoi(argv[3]));
    auto reader = stub->Watch(&context, request);
    metrics::Sample sample;
    while (reader->Read(&sample)) printf("sample\n");
    reader->Finish();
}
```

</details>

<details>
<summary>Code (alive_vanish.sh)</summary>

```bash
#!/bin/bash
# Client machines vanish while their Watch is open: after 1 s the ISP drops every packet
# between them and the server, in both directions. When does the handler learn it?
# Five clients at the same time stand for five runs; the silent default case has one.
# Needs ./alive_server, ./alive_watch, office.sh and grpclab.sh.
#   unshare --user --map-root-user --net --mount bash alive_vanish.sh
. ./office.sh
. ./grpclab.sh
try() {                                       # try SECONDS CLIENTS SAMPLES PAUSE_MS [NAME=VALUE...]
    local options=${*:5}
    echo "-- a sample every $4 ms, server: ${options:-default options}"
    serve alive_vanish.log 50051 ./alive_server 0.0.0.0:50051 0 "${@:5}"
    local clients=()
    for i in $(seq "$2"); do
        ip netns exec laptop ./alive_watch 198.51.100.10:50051 "$3" "$4" > "alive_vanish_$i.log" &
        clients+=($!)
    done
    sleep 1
    ip netns exec isp nft -f - <<'END'
table ip cut {
    chain forward {
        type filter hook forward priority 0;
        tcp dport 50051 drop
        tcp sport 50051 drop
    }
}
END
    sleep "$1"
    echo "samples received by client 1: $(wc -l < alive_vanish_1.log)"
    echo "log of the server $1 s after the cut:"
    sed 's/^/  /' alive_vanish.log
    grep -oP 'after \K[0-9.]+' alive_vanish.log | sort -n | awk '{ t[NR] = $1 }
        END { if (NR == 5) printf "  median %.1f s, %.1f to %.1f s\n", t[3], t[1], t[5] }'
    stop_server
    if [ "$2" = 1 ]; then echo 'and after SIGTERM:'; sed 's/^/  /' alive_vanish.log; fi
    kill "${clients[@]}"
    wait "${clients[@]}" || true
    ip netns exec isp nft delete table ip cut
}
try 30 5 200 500
try 40 1 2 100000
try 15 5 2 100000 grpc.keepalive_time_ms=2000 grpc.keepalive_timeout_ms=1000
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh alive_watch.cpp
unshare --user --map-root-user --net --mount bash alive_vanish.sh
# -> -- a sample every 500 ms, server: default options
# -> samples received by client 1: 2
# -> log of the server 30 s after the cut:
# ->   Watch: over after 21.6 s, 43 samples written
# ->   Watch: over after 21.6 s, 43 samples written
# ->   Watch: over after 21.6 s, 43 samples written
# ->   Watch: over after 21.6 s, 43 samples written
# ->   Watch: over after 21.6 s, 43 samples written
# ->   median 21.6 s, 21.6 to 21.6 s
# -> -- a sample every 100000 ms, server: default options
# -> samples received by client 1: 1
# -> log of the server 40 s after the cut:
# -> and after SIGTERM:
# ->   Watch: over after 41.0 s, 1 samples written
# ->   Shutdown returned after 0.0 s
# -> -- a sample every 100000 ms, server: grpc.keepalive_time_ms=2000 grpc.keepalive_timeout_ms=1000
# -> samples received by client 1: 1
# -> log of the server 15 s after the cut:
# ->   Watch: over after 3.5 s, 1 samples written
# ->   Watch: over after 3.5 s, 1 samples written
# ->   Watch: over after 3.5 s, 1 samples written
# ->   Watch: over after 3.5 s, 1 samples written
# ->   Watch: over after 3.5 s, 1 samples written
# ->   median 3.5 s, 3.5 to 3.5 s
```

</details>

`over after` là thời gian từ lúc handler bắt đầu, và mạng mất khoảng 1 giây sau lúc đó. Trừ đi 1 giây ấy thì được cột cuối:

<div align="center">

| Handler | Keepalive ở server | Biết client đã mất |
|:---|:---|:---|
| Gửi mỗi 500 ms | Mặc định | Khoảng 20.6 giây sau khi mất mạng |
| Im lặng | Mặc định | Không biết trong 40 giây của lab |
| Im lặng | PING sau 2 giây, chờ 1 giây | Khoảng 2.5 giây sau khi mất mạng |

</div>

- **Server đang gửi dữ liệu thì không cần cấu hình gì.** gRPC bật sẵn `TCP_USER_TIMEOUT` 20 giây cho server, còn ở client thì tắt ([posix_interface_posix.cc dòng 143-146](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/event_engine/posix_engine/posix_interface_posix.cc#L143-L146)). Trong lúc chờ, `Write` vẫn trả `true`: handler ghi hơn 40 số đo, còn client chỉ nhận 2.
- **Handler im lặng thì chỉ PING phát hiện được**, vì không có byte nào đang chờ ACK. PING đầu tiên của server chỉ đi sau 2 giờ. Vì vậy server có các lời gọi dài và ít dữ liệu nên đặt `GRPC_ARG_KEEPALIVE_TIME_MS` theo thời gian chậm nhất mà nó chấp nhận để biết client đã mất.

**PING quá dày.** Server đóng kết nối của client nào gửi PING dày hơn nó cho phép. Lab dưới đây có một lời gọi `Watch` im lặng, và mỗi ca đổi thêm một tham số:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# How often may a client send a keepalive PING? One long call without data; on top of the
# default options, one more argument of the client or the server per case.
# Needs ./alive_server, ./alive_client, ./capture, h2grpc.py, alive_frames.py, office.sh
# and grpclab.sh.
#   unshare --user --map-root-user --net --mount bash alive_pings.sh
. ./office.sh
. ./grpclab.sh
try() {                                       # try MS CALLS PAUSE_MS SERVER_ARGS CLIENT_ARGS
    echo "client: ${*:5}"
    echo "server: ${4:-default options}"
    serve alive_server.log 50051 ./alive_server 0.0.0.0:50051 0 $4
    record "$1" alive_pings.pcap
    on_laptop ./alive_client 198.51.100.10:50051 watch "$2" "$3" 100000 "${@:5}" 2> alive_pings.err
    grep -o 'Received a GOAWAY.*' alive_pings.err | fold -s -w 100 | sed 's/^/  log: /' || true
    wait $capture
    python3 alive_frames.py alive_pings.pcap
    stop_server
    echo
}
second=grpc.keepalive_time_ms=1000
no_limit=grpc.http2.max_pings_without_data=0
allow=grpc.http2.min_ping_interval_without_data_ms=500
try 11000 2 90000 "" $second $no_limit
try 65000 1 90000 "" $second
try 9000 1 8000 $allow $second $no_limit
try 6000 1 5000 $allow grpc.keepalive_time_ms=100 $no_limit
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash alive_pings.sh
# -> client: grpc.keepalive_time_ms=1000 grpc.http2.max_pings_without_data=0
# -> server: default options
# ->    63.6 ms  sample
# ->  3152.0 ms  UNAVAILABLE: Too many pings
# ->  3213.7 ms  sample
# ->  9298.5 ms  UNAVAILABLE: Too many pings
# ->   log: Received a GOAWAY with error code ENHANCE_YOUR_CALM and debug data equal to "too_many_pings".
# ->   log: Current keepalive time (before throttling): 1000ms
# ->   log: Received a GOAWAY with error code ENHANCE_YOUR_CALM and debug data equal to "too_many_pings".
# ->   log: Current keepalive time (before throttling): 2000ms
# ->   connection 1 opened at 0, client PING at 62 1083 2105 3127
# ->     3148 web: GOAWAY[0] 22 last_stream_id=1 ENHANCE_YOUR_CALM debug=too_many_pings
# ->   connection 2 opened at 3151, client PING at 3212 5233 7255 9276
# ->     9296 web: GOAWAY[0] 22 last_stream_id=1 ENHANCE_YOUR_CALM debug=too_many_pings
# ->
# -> client: grpc.keepalive_time_ms=1000
# -> server: default options
# ->    63.4 ms  sample
# -> 62129.9 ms  UNAVAILABLE: Too many pings
# ->   log: Received a GOAWAY with error code ENHANCE_YOUR_CALM and debug data equal to "too_many_pings".
# ->   log: Current keepalive time (before throttling): 1000ms
# ->   connection 1 opened at 0, client PING at 61 1084 2106 62107
# ->     62128 web: GOAWAY[0] 22 last_stream_id=1 ENHANCE_YOUR_CALM debug=too_many_pings
# ->
# -> client: grpc.keepalive_time_ms=1000 grpc.http2.max_pings_without_data=0
# -> server: grpc.http2.min_ping_interval_without_data_ms=500
# ->    63.4 ms  sample
# ->  8064.8 ms  sample
# ->  8064.9 ms  OK
# ->   connection 1 opened at 0, client PING at 62 1083 2106 3127 4150 5171 6193 7214 8063
# ->
# -> client: grpc.keepalive_time_ms=100 grpc.http2.max_pings_without_data=0
# -> server: grpc.http2.min_ping_interval_without_data_ms=500
# ->    63.2 ms  sample
# ->  5068.6 ms  sample
# ->  5068.7 ms  OK
# ->   connection 1 opened at 0, client PING at 61 1063 2064 3065 4065 5066
```

</details>

<div align="center">

| Client xin PING | `max_pings_without_data` | Server cho phép | Kết quả |
|:---|---:|:---|:---|
| Mỗi 1 giây | 0 | Mỗi 5 phút | Bị đóng ở giây 3.2, kết nối sau cũng bị đóng |
| Mỗi 1 giây | 2 | Mỗi 5 phút | Bị đóng ở giây 62 |
| Mỗi 1 giây | 0 | Mỗi 500 ms | `OK` |
| Mỗi 100 ms | 0 | Mỗi 500 ms | `OK`, PING chỉ đi mỗi 1 giây |

</div>

Giá trị 0 ở cột thứ hai bỏ giới hạn số PING liên tiếp. Số 2 và 5 phút là mặc định.

- **Cách server đếm.** PING tới sớm hơn 5 phút sau PING trước là một lần vi phạm (ping strike). Quá hai lần thì server gửi GOAWAY với mã `ENHANCE_YOUR_CALM` và chuỗi `too_many_pings`, rồi đóng kết nối ([ping_abuse_policy.cc dòng 53-62](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/ping_abuse_policy.cc#L53-L62)). Số đếm về 0 mỗi khi server gửi HEADERS, DATA hay WINDOW_UPDATE ([chttp2_transport.cc dòng 2248-2251](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L2248-L2251)). Vì vậy lỗi này chỉ gặp ở lời gọi im lặng lâu.
- **Client lùi lại quá ít.** Sau GOAWAY đó, client nhân đôi khoảng PING cho các kết nối tiếp theo ([chttp2_transport.cc dòng 1439-1460](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L1439-L1460)). Hai giây vẫn ngắn hơn 5 phút, nên kết nối thứ hai cũng bị đóng.
- **Với giá trị mặc định 2, lỗi lộ ra muộn.** Sau hai PING không kèm dữ liệu, client chỉ còn gửi mỗi phút một PING ([ping_rate_policy.cc dòng 72-79](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/ping_rate_policy.cc#L72-L79)). PING thứ tư vì vậy đi ở giây 62. Tài liệu thì nói client ngừng gửi hẳn ([keepalive.md dòng 14](https://github.com/grpc/grpc/blob/v1.86.1/doc/keepalive.md?plain=1#L14)).
- **Client không gửi hai PING cách nhau dưới 1 giây** ([writing.cc dòng 96-102](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/writing.cc#L96-L102)), dù ứng dụng xin 100 ms.

Vì vậy muốn client gửi PING dày hơn 5 phút thì phải giảm `grpc.http2.min_ping_interval_without_data_ms` ở server. Nếu client gửi PING cả khi không có lời gọi, server cũng cần `grpc.keepalive_permit_without_calls`. Thiếu nó, server chỉ chịu một PING mỗi 2 giờ trên kết nối không có lời gọi ([ping_abuse_policy.cc dòng 73-82](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/ping_abuse_policy.cc#L73-L82), [frame_ping.cc dòng 102-103](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/frame_ping.cc#L102-L103)).

### 7.6. GOAWAY và vòng đời kết nối

Server đóng được một kết nối đang dùng mà không làm hỏng lời gọi nào, bằng cách báo trước qua frame GOAWAY. Frame này chở Last-Stream-ID, số hiệu của stream cuối cùng mà server còn xử lý ([note HTTP/2 mục 9.1](../../http/version/2/2.md#91-goaway-khi-chạm-giới-hạn-của-kết-nối)). Client để các lời gọi đang mở chạy nốt trên kết nối cũ, và mở kết nối mới cho lời gọi tiếp theo.

Server gRPC làm vậy khi kết nối đạt tuổi `grpc.max_connection_age_ms`. Mặc định là không giới hạn ([channel_arg_names.h dòng 54-58](https://github.com/grpc/grpc/blob/v1.86.1/include/grpc/impl/channel_arg_names.h#L54-L58)). Lab dưới đây đặt tuổi 2 giây. Client gọi `Latest` mỗi 100 ms trong lúc một lời gọi `Watch` đang mở:

<details>
<summary>Code (drain_client.cpp)</summary>

```cpp
// Steady calls on one channel while the server closes connections: Latest every 100 ms
// for CALLS calls, and one Watch that runs from the start, SAMPLES samples 200 ms apart
// (0: no Watch). Counts the results of the calls.
// Needs stream_log.h and the generated code of metric_service.proto.
//   bash mkgrpc.sh drain_client.cpp
//   ./drain_client ADDRESS CALLS SAMPLES
#include <absl/strings/str_format.h>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <thread>

#include "metric_service.grpc.pb.h"
#include "stream_log.h"

using metrics::MetricService;
using metrics::Sample;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

void watch(MetricService::Stub* stub, int samples) {
    grpc::ClientContext context;
    metrics::WatchRequest request;
    request.set_name("cpu_temp");
    request.set_count(samples);
    request.set_interval_ms(200);
    auto reader = stub->Watch(&context, request);
    Sample sample;
    int seen = 0;
    while (reader->Read(&sample)) seen++;
    grpc::Status status = reader->Finish();
    print_line(absl::StrFormat("Watch: %d of %d samples, ", seen, samples) + status_text(status));
}

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    int calls = atoi(argv[2]);
    int samples = atoi(argv[3]);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    call_start = steady_clock::now();
    auto stub = MetricService::NewStub(
        grpc::CreateChannel(argv[1], grpc::InsecureChannelCredentials()));
    std::thread watcher;
    if (samples > 0) watcher = std::thread(watch, stub.get(), samples);
    std::map<std::string, int> results;       // status -> number of calls
    double slowest = 0;
    for (int i = 0; i < calls; i++) {
        std::this_thread::sleep_until(call_start + milliseconds(100 * i));
        auto start = steady_clock::now();
        grpc::ClientContext context;
        context.set_deadline(std::chrono::system_clock::now() + milliseconds(2000));
        metrics::LatestRequest request;
        request.set_name("cpu_temp");
        Sample sample;
        grpc::Status status = stub->Latest(&context, request, &sample);
        std::chrono::duration<double, std::milli> took = steady_clock::now() - start;
        if (i > 0) slowest = std::max(slowest, took.count());      // call 0 connects
        results[status_text(status)]++;
    }
    if (samples > 0) watcher.join();
    printf("Latest: the slowest took %.0f ms\n", slowest);
    for (const auto& [text, count] : results) printf("%5d x %s\n", count, text.c_str());
}
```

</details>

<details>
<summary>Code (drain_frames.py)</summary>

```python
# One change of connection, seen on both ends: every segment from the first GOAWAY of the
# server to the first answer on the next connection, and the end of the old connection.
#   python3 drain_frames.py LAPTOP.pcap WEB.pcap
# Needs h2grpc.py and two captures of the same time. A line has the time on the laptop and
# on the web server, in ms since the first GOAWAY left the web server, and the arrow of the
# direction. Pure ACKs and WINDOW_UPDATE are left out; a PING shows 2 of its 8 bytes.
import sys
import h2grpc

def key(s):                                   # NAT changes the address, not these fields
    return s.src == '198.51.100.10', s.seq, len(s.payload), s.flags

def text(s):
    words = [name for bit, name in ((2, 'SYN'), (1, 'FIN'), (4, 'RST')) if s.flags & bit]
    for f in s.frames:
        if f.name == 'PING':
            words.append('PING%s %s..' % (' ACK' * (f.flags & 1), f.text[:4]))
        elif f.name == 'SETTINGS':
            words.append('SETTINGS' + ' ACK' * (f.flags & 1))
        elif f.name == 'GOAWAY':
            words.append(h2grpc.show(f))
        elif f.name != 'WINDOW_UPDATE':
            words.append(' '.join(h2grpc.show(f).split()[:1]) + ' END_STREAM' *
                         (f.type in (0, 1) and f.flags & 1))
    return ', '.join(words)

laptop = [s for s in h2grpc.read_pcap(sys.argv[1]) if text(s)]
web = {key(s): s.ns for s in h2grpc.read_pcap(sys.argv[2])}
first = [s for s in laptop if any(f.name == 'GOAWAY' for f in s.frames)][0]
answer = [s for s in laptop if s.conn > first.conn and any(f.type == 1 and f.fields and
          f.fields[0][0] == ':status' for f in s.frames)][0]
start = web[key(first)]
print(' laptop       web  conn')
for s in laptop:
    late = s.ns > answer.ns
    if s.ns < first.ns - 3e6 or late and (s.conn != first.conn or not s.flags & 5):
        continue
    if s.conn > first.conn + 1:
        break
    there = '%7.1f' % ((web[key(s)] - start) / 1e6) if key(s) in web else '      -'
    arrow = '<-' if s.src == '198.51.100.10' else '->'
    print('%7.1f %s %s  %d  %s' % ((s.ns - start) / 1e6, arrow, there, s.conn, text(s)))
```

</details>

<details>
<summary>Code (drain_conns.py)</summary>

```python
# The connections of one or more captures: when each was opened, when the server sent the
# first GOAWAY, when the first FIN or RST came. Then the ages at the first GOAWAY.
#   python3 drain_conns.py FILE.pcap...
# Needs h2grpc.py. All times are taken on the laptop.
import statistics
import sys
import h2grpc

ages = []
for number, name in enumerate(sys.argv[1:], 1):
    conns = {}
    for s in h2grpc.read_pcap(name):
        c = conns.setdefault(s.conn, {'SYN': s.ms})
        for f in s.frames:
            if f.name == 'GOAWAY' and 'GOAWAY' not in c:
                c['GOAWAY'], c['debug'] = s.ms, f.debug.decode()
        if s.flags & 5:
            c.setdefault('end', s.ms)
    words = []
    for c in conns.values():
        if 'GOAWAY' in c:
            ages.append(c['GOAWAY'] - c['SYN'])
            words.append('%4.0f' % ages[-1])
    print('capture %d: %d connections, ms from SYN to GOAWAY %s: %s' % (
        number, len(conns), conns[1]['debug'], ' '.join(words)))
print('%d ages: median %.0f ms, %.0f to %.0f ms' % (
    len(ages), statistics.median(ages), min(ages), max(ages)))
```

</details>

<details>
<summary>Code (drain_idle.py)</summary>

```python
# How long was a connection without a call when the server closed it? From the end of the last
# answer to the GOAWAY, both as they leave web or both as they reach the laptop.
#   python3 drain_idle.py FILE.pcap...        needs h2grpc.py
import statistics
import sys
import h2grpc

waits = []
for name in sys.argv[1:]:
    ended = None
    for s in h2grpc.read_pcap(name):
        for f in s.frames:
            if f.name == 'HEADERS' and h2grpc.NAMES[s.src] == 'web':
                ended = s.ms                  # the last one is the trailer of the last call
            if f.name == 'GOAWAY':
                waits.append(s.ms - ended)
print('%d connections, ms without a call before GOAWAY: %s, median %.0f, %.0f to %.0f' % (
    len(waits), ' '.join('%.0f' % w for w in waits), statistics.median(waits), min(waits),
    max(waits)))
```

</details>

<details>
<summary>Code (drain_age.sh)</summary>

```bash
#!/bin/bash
# A server that closes every connection after about 2 s, and a client that never stops
# calling. Needs ./alive_server, ./drain_client, ./capture, h2grpc.py, drain_frames.py,
# drain_conns.py, office.sh and grpclab.sh; for idle also ./alive_client, alive_frames.py.
#   unshare --user --map-root-user --net --mount bash drain_age.sh frames|calls|stream|idle
. ./office.sh
. ./grpclab.sh
age=grpc.max_connection_age_ms=2000
case $1 in
frames)                                       # one change of connection, a Watch is open
    serve drain_server.log 50051 ./alive_server 0.0.0.0:50051 0 $age
    ./capture web:eth0 4500 drain_web.pcap &
    record 4500 drain_laptop.pcap
    on_laptop ./drain_client 198.51.100.10:50051 40 16
    wait $capture
    python3 drain_frames.py drain_laptop.pcap drain_web.pcap ;;
calls)                                        # 10 s of calls, five times
    serve drain_server.log 50051 ./alive_server 0.0.0.0:50051 0 $age
    for run in 1 2 3 4 5; do
        record 10500 "drain_$run.pcap"
        on_laptop ./drain_client 198.51.100.10:50051 100 0
        wait $capture
    done
    python3 drain_conns.py drain_[1-5].pcap ;;
stream)                                       # a Watch of 4 s, longer than the connection may live
    for grace in "" grpc.max_connection_age_grace_ms=500; do
        echo "${grace:-no limit for the grace time}:"
        serve drain_server.log 50051 ./alive_server 0.0.0.0:50051 0 $age $grace
        on_laptop ./drain_client 198.51.100.10:50051 45 21
        stop_server
    done ;;
idle)                                         # no call for 1 s: the server closes
    serve drain_server.log 50051 ./alive_server 0.0.0.0:50051 0 grpc.max_connection_idle_ms=1000
    record 4000 drain_idle.pcap
    on_laptop ./alive_client 198.51.100.10:50051 latest 2 3000 5000 2> drain_idle.err
    grep -o 'Got goaway.*' drain_idle.err | sed 's/^/  log: /'
    wait $capture
    python3 alive_frames.py drain_idle.pcap
    for run in 1 2 3 4 5; do
        record 2800 "drain_idle_$run.pcap"
        on_laptop ./alive_client 198.51.100.10:50051 latest 2 2300 5000 > /dev/null 2>&1
        wait $capture
    done
    python3 drain_idle.py drain_idle_[1-5].pcap ;;
esac
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh drain_client.cpp
unshare --user --map-root-user --net --mount bash drain_age.sh frames
# ->  3125.9 ms  Watch: 16 of 16 samples, OK
# -> Latest: the slowest took 62 ms
# ->    40 x OK
# ->  laptop       web  conn
# ->    10.1 <-     0.0  1  GOAWAY[0] 15 last_stream_id=2147483647 NO_ERROR debug=max_age, PING df9a..
# ->    10.4 ->    20.4  1  PING ACK df9a..
# ->    30.6 <-    20.6  1  GOAWAY[0] 15 last_stream_id=41 NO_ERROR debug=max_age
# ->    42.6 ->    52.7  2  SYN
# ->    50.6 ->    60.7  1  PING 5a2b..
# ->    62.7 <-    52.7  2  SYN
# ->    62.9 ->    72.9  2  preface, SETTINGS
# ->    70.9 <-    60.9  1  PING ACK 5a2b..
# ->    83.1 <-    73.1  2  SETTINGS
# ->    83.2 ->    93.2  2  SETTINGS ACK
# ->    83.2 <-    73.2  2  SETTINGS ACK
# ->    83.4 ->    93.5  2  HEADERS[1], DATA[1] END_STREAM
# ->   103.7 <-    93.6  2  PING 83fa..
# ->   103.7 <-    93.7  2  HEADERS[1], DATA[1], HEADERS[1] END_STREAM
# ->  1167.9 <-  1157.9  1  FIN
# ->  1168.0 ->  1178.1  1  FIN
unshare --user --map-root-user --net --mount bash drain_age.sh calls
# -> Latest: the slowest took 62 ms
# ->   100 x OK
# -> Latest: the slowest took 62 ms
# ->   100 x OK
# -> Latest: the slowest took 62 ms
# ->   100 x OK
# -> Latest: the slowest took 64 ms
# ->   100 x OK
# -> Latest: the slowest took 62 ms
# ->   100 x OK
# -> capture 1: 5 connections, ms from SYN to GOAWAY max_age: 2174 2151 2238 2074
# -> capture 2: 5 connections, ms from SYN to GOAWAY max_age: 2117 2116 1939 2086
# -> capture 3: 5 connections, ms from SYN to GOAWAY max_age: 1922 1982 2212 1914
# -> capture 4: 5 connections, ms from SYN to GOAWAY max_age: 2162 2014 2231 2195
# -> capture 5: 5 connections, ms from SYN to GOAWAY max_age: 2070 2041 1993 2094
# -> 20 ages: median 2090 ms, 1914 to 2238 ms
unshare --user --map-root-user --net --mount bash drain_age.sh stream
# -> no limit for the grace time:
# ->  4139.5 ms  Watch: 21 of 21 samples, OK
# -> Latest: the slowest took 62 ms
# ->    45 x OK
# -> grpc.max_connection_age_grace_ms=500:
# ->  2628.7 ms  Watch: 13 of 21 samples, UNAVAILABLE: max connection age
# -> Latest: the slowest took 62 ms
# ->    45 x OK
unshare --user --map-root-user --net --mount bash drain_age.sh idle
# ->    84.6 ms  after   71 ms: OK
# ->  3147.4 ms  after   62 ms: OK
# ->   log: Got goaway [2] err=UNAVAILABLE:GOAWAY received; Error code: 2; Debug Text: connection idle {http2_error:2}
# ->   connection 1 opened at 0, client PING at 66
# ->     1868 web: GOAWAY[0] 23 last_stream_id=1 INTERNAL_ERROR debug="connection idle"
# ->   connection 2 opened at 3068, client PING at 3129
# -> 5 connections, ms without a call before GOAWAY: 2011 1988 2176 2072 2109, median 2072, 1988 to 2176
```

</details>

Phần `frames` là một lần đổi kết nối. Mỗi dòng là một segment, với thời điểm ở `laptop` và ở `web`, tính từ lúc GOAWAY đầu tiên rời `web`. Chương trình bỏ qua ACK thuần của TCP và WINDOW_UPDATE. Hình dưới đây vẽ các dòng đó tới response đầu tiên trên kết nối mới, trừ các PING của phép đo BDP (mục 3.1):

<p align="center">
  <img src="images/goaway.svg" alt="Server gửi GOAWAY thứ nhất kèm PING, client trả PING ACK, server gửi GOAWAY thứ hai với số stream thật, client mở kết nối 2 cho lời gọi tiếp theo trong khi kết nối 1 vẫn chở Watch">
</p>

- **Hai GOAWAY.** GOAWAY thứ nhất có Last-Stream-ID là $2^{31}-1$, tức chưa từ chối stream nào, và đi cùng một PING ([chttp2_transport.cc dòng 2142-2152](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L2142-L2152)). Khi PING ACK về, mọi request gửi trước khi client đọc GOAWAY cũng đã tới, vì TCP giữ thứ tự. Lúc đó server mới gửi GOAWAY thứ hai với số thật, ở đây là 41 ([chttp2_transport.cc dòng 2119-2125](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L2119-L2125)).
- **Kết nối mới chỉ mở khi có lời gọi.** SYN của kết nối 2 đi lúc 42.6 ms, cùng lời gọi `Latest` tiếp theo. Lời gọi này mất 62 ms thay vì 21 ms.
- **Kết nối cũ sống tới khi `Watch` xong.** `Watch` nhận đủ 16 số đo, và server chỉ gửi FIN lúc 1158 ms.

Phần `calls` lặp lại việc đó: 500 lời gọi qua 20 lần đổi kết nối, và không lời gọi nào hỏng. Tuổi của mỗi kết nối nằm trong khoảng 1914 tới 2238 ms, vì server nhân tuổi với một số ngẫu nhiên từ 0.9 tới 1.1 ([legacy_channel_idle_filter.cc dòng 89-90](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/filters/channel_idle/legacy_channel_idle_filter.cc#L89-L90)). Nhờ vậy các client nối cùng lúc không nối lại cùng lúc. 40 ms trong số đó là thời gian trên đường.

**Lời gọi dài hơn tuổi của kết nối.** Phần `stream` có một `Watch` dài 4 giây. Mặc định server chờ nó xong, dù lâu bao nhiêu ([channel_arg_names.h dòng 59-61](https://github.com/grpc/grpc/blob/v1.86.1/include/grpc/impl/channel_arg_names.h#L59-L61)). Với `grpc.max_connection_age_grace_ms` bằng 500, server cắt nó 500 ms sau GOAWAY, và client nhận `UNAVAILABLE: max connection age` sau 13 trong 21 số đo ([legacy_channel_idle_filter.cc dòng 205-215](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/filters/channel_idle/legacy_channel_idle_filter.cc#L205-L215)).

**Kết nối rảnh.** Với `grpc.max_connection_idle_ms`, server đóng kết nối không có lời gọi nào, sau 0.9 tới 2.2 lần giá trị đã đặt. Server không đếm từ lời gọi cuối. Nó chạy các vòng chờ nối tiếp nhau từ lúc kết nối mở, và đóng kết nối ở cuối vòng đầu tiên không có lời gọi nào ([idle_filter_state.cc dòng 62-90](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/filters/channel_idle/idle_filter_state.cc#L62-L90)). Mỗi vòng dài bằng giá trị đã đặt, nhân với cùng số ngẫu nhiên 0.9 tới 1.1 như tuổi của kết nối ([legacy_channel_idle_filter.cc dòng 89-118](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/filters/channel_idle/legacy_channel_idle_filter.cc#L89-L118)). Phần `idle` đặt 1000 ms, và chỉ gọi một lần ở đầu vòng thứ nhất. Kết nối vì vậy bị đóng ở cuối vòng thứ hai, và năm lần chạy cho 1988 tới 2176 ms không có lời gọi nào.

Cách đóng này không có bước báo trước. Server gửi một GOAWAY với mã `INTERNAL_ERROR` và chuỗi `connection idle` rồi đóng ngay ([dòng 279-292](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/filters/channel_idle/legacy_channel_idle_filter.cc#L279-L292)), nên client ghi một dòng log cho một việc bình thường. Bản đề xuất A9 đòi mã `NO_ERROR` và hai bước như với tuổi của kết nối ([A9-server-side-conn-mgt.md dòng 55-57](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/A9-server-side-conn-mgt.md?plain=1#L55-L57)).

**Dừng server.** `Server::Shutdown(deadline)` gửi GOAWAY cho mọi kết nối, rồi chờ các lời gọi đang mở xong hay tới hết deadline. Lab dưới đây thay một server bằng server khác trong lúc client đang gọi. Server mới nghe cùng port với server cũ được, vì gRPC bật `SO_REUSEPORT` theo mặc định ([channel_arg_names.h dòng 242-243](https://github.com/grpc/grpc/blob/v1.86.1/include/grpc/impl/channel_arg_names.h#L242-L243)). Ca cuối gửi SIGTERM đúng lúc một lời gọi đang trên đường, năm lần:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Replacing a server while a client calls: 40 calls in 4 s, and a Watch of 4 s is open.
# After 1 s a new server starts on the same port, later the old one gets SIGTERM:
# ./server dies at once, ./alive_server calls Shutdown. 1.55 s after the start is between
# two calls; 1.50 s is the moment when the client sends call 16.
# Needs ./server, ./alive_server, ./drain_client, office.sh and grpclab.sh.
#   unshare --user --map-root-user --net --mount bash drain_stop.sh
. ./office.sh
. ./grpclab.sh
try() {                                       # try yes|no DELAY COMMAND... of the old server
    serve drain_old.log 50051 "${@:3}"
    local old=$server
    on_laptop ./drain_client 198.51.100.10:50051 40 20 | fold -s -w 100 &
    local client=$!
    sleep 1
    if [ "$1" = yes ]; then
        ip netns exec web ./server 0.0.0.0:50051 > drain_new.log &
        server=$!
    fi
    sleep "$2"
    kill "$old"
    wait "$old" || true
    wait $client
    grep Shutdown drain_old.log || true
    if [ "$1" = yes ]; then stop_server; fi
}
shut='./alive_server 0.0.0.0:50051'
echo '-- the old server dies, a new one is there'
try yes 0.55 ./server 0.0.0.0:50051
echo '-- Shutdown with 5 s, a new one is there'
try yes 0.55 $shut 5000
echo '-- Shutdown with 500 ms, a new one is there'
try yes 0.55 $shut 500
echo '-- Shutdown with 5 s, no new server'
try no 0.55 $shut 5000
echo '-- Shutdown with 5 s while a call is on its way, a new one is there, five times'
for run in 1 2 3 4 5; do try yes 0.50 $shut 5000; done
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash drain_stop.sh
# -> -- the old server dies, a new one is there
# ->  1559.9 ms  Watch: 8 of 20 samples, UNAVAILABLE: Stream removed (Socket closed)
# -> Latest: the slowest took 62 ms
# ->    40 x OK
# -> -- Shutdown with 5 s, a new one is there
# ->  3946.3 ms  Watch: 20 of 20 samples, OK
# -> Latest: the slowest took 62 ms
# ->    40 x OK
# -> Shutdown returned after 2.4 s
# -> -- Shutdown with 500 ms, a new one is there
# ->  2059.9 ms  Watch: 10 of 20 samples, UNAVAILABLE: Cancelling all calls
# -> Latest: the slowest took 62 ms
# ->    40 x OK
# -> Shutdown returned after 0.5 s
# -> -- Shutdown with 5 s, no new server
# ->  3934.9 ms  Watch: 20 of 20 samples, OK
# -> Latest: the slowest took 21 ms
# ->    16 x OK
# ->    24 x UNAVAILABLE: failed to connect to all addresses; last error: UNKNOWN:
# -> ipv4:198.51.100.10:50051: Failed to connect to remote host: Connection refused
# -> Shutdown returned after 2.4 s
# -> -- Shutdown with 5 s while a call is on its way, a new one is there, five times
# ->  3958.5 ms  Watch: 20 of 20 samples, OK
# -> Latest: the slowest took 62 ms
# ->     1 x CANCELLED: CANCELLED
# ->    39 x OK
# -> Shutdown returned after 2.5 s
# ->  3940.3 ms  Watch: 20 of 20 samples, OK
# -> Latest: the slowest took 62 ms
# ->     1 x CANCELLED: CANCELLED
# ->    39 x OK
# -> Shutdown returned after 2.4 s
# ->  3947.9 ms  Watch: 20 of 20 samples, OK
# -> Latest: the slowest took 62 ms
# ->     1 x CANCELLED: CANCELLED
# ->    39 x OK
# -> Shutdown returned after 2.4 s
# ->  3946.5 ms  Watch: 20 of 20 samples, OK
# -> Latest: the slowest took 62 ms
# ->     1 x CANCELLED: CANCELLED
# ->    39 x OK
# -> Shutdown returned after 2.4 s
# ->  3941.0 ms  Watch: 20 of 20 samples, OK
# -> Latest: the slowest took 62 ms
# ->     1 x CANCELLED: CANCELLED
# ->    39 x OK
# -> Shutdown returned after 2.4 s
```

</details>

<div align="center">

| Cách dừng server cũ | `Watch` đang mở | Các lời gọi `Latest` |
|:---|:---|:---|
| Process chết ngay | Hỏng sau 8 số đo, `Socket closed` | `OK` cả 40 |
| `Shutdown` với 5 giây | Đủ 20 số đo | `OK` cả 40 |
| `Shutdown` với 500 ms | Hỏng sau 10 số đo, `Cancelling all calls` | `OK` cả 40 |
| `Shutdown` với 5 giây, không có server mới | Đủ 20 số đo | `OK` 16, `Connection refused` 24 |
| `Shutdown` với 5 giây, có lời gọi trên đường | Đủ 20 số đo | `OK` 39, `CANCELLED` 1, ở cả năm lần |

</div>

Ở dòng đầu, không lời gọi `Latest` nào hỏng, chỉ vì lúc process chết không có `Latest` nào đang chạy. Dòng cuối thì khó ngờ hơn: `Shutdown` được cho 5 giây mà vẫn làm hỏng một lời gọi chỉ mất 21 ms. Lab dưới đây dùng một client viết tay gửi request ngay sau khi GOAWAY tới và trước khi trả PING ACK. Với server, request đó giống một request đã ở trên đường khi GOAWAY đi:

<details>
<summary>Code (drain_late.py)</summary>

```python
# A request that crosses the first GOAWAY on its way. Written by hand, because the C++
# client uses a connection no more once a GOAWAY has arrived.
#   python3 drain_late.py
# Opens a Watch, so that the connection has a reason to stay, and waits for the GOAWAY.
# Then it sends Latest on stream 3 and only after that the answer to the PING, as a client
# does whose request was already on its way. Prints the frames from the GOAWAY on.
# Needs h2grpc.py. WINDOW_UPDATE and the samples of the Watch are left out.
import h2grpc

FIELDS = [(':method', 'POST'), (':scheme', 'http'), (':authority', 'web'), ('te', 'trailers'),
          ('content-type', 'application/grpc')]

def request(sid, method, content):
    return (h2grpc.headers(sid, [(':path', '/metrics.MetricService/' + method)] + FIELDS) +
            h2grpc.data(sid, h2grpc.message(content), end=True))

def show(frames):
    for f in frames:
        if f.name in ('GOAWAY', 'RST_STREAM') or f.sid == 3 and f.type < 2:
            print('  <- ' + h2grpc.show(f))

c = h2grpc.connect('198.51.100.10', 50051)
c.send(h2grpc.PREFACE, h2grpc.settings(),     # Watch: name x, 40 samples, 100 ms apart
       request(1, 'Watch', b'\x0a\x01x\x10\x28\x18\x64'))
while True:                                   # answer everything until the GOAWAY
    f = c.read(until=lambda f: True, idle=5)[0]
    if f.name == 'SETTINGS' and not f.flags & 1:
        c.send(h2grpc.settings(ack=True))
    if f.name == 'PING':
        c.send(h2grpc.ping(f.payload, ack=True))
    if f.name == 'GOAWAY':
        show([f])
        break
ping = c.read(until='PING')[-1]
c.send(request(3, 'Latest', b'\x0a\x01x'))
print('  -> HEADERS[3], DATA[3] END_STREAM, then PING ACK')
c.send(h2grpc.ping(ping.payload, ack=True))
show(c.read(until=1, idle=5))
```

</details>

<details>
<summary>Code (drain_late.sh)</summary>

```bash
#!/bin/bash
# The same late request against the two reasons for a GOAWAY: the age of the connection
# and Server::Shutdown. Needs ./alive_server, drain_late.py, h2grpc.py, office.sh and
# grpclab.sh.
#   unshare --user --map-root-user --net --mount bash drain_late.sh
. ./office.sh
. ./grpclab.sh
echo 'max_connection_age_ms=1000:'
serve drain_server.log 50051 ./alive_server 0.0.0.0:50051 5000 grpc.max_connection_age_ms=1000
on_laptop python3 drain_late.py
stop_server
echo 'Shutdown after 1 s:'
serve drain_server.log 50051 ./alive_server 0.0.0.0:50051 5000
on_laptop python3 drain_late.py &
client=$!
sleep 1
kill "$server"
wait $client
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash drain_late.sh
# -> max_connection_age_ms=1000:
# ->   <- GOAWAY[0] 15 last_stream_id=2147483647 NO_ERROR debug=max_age
# ->   -> HEADERS[3], DATA[3] END_STREAM, then PING ACK
# ->   <- GOAWAY[0] 15 last_stream_id=3 NO_ERROR debug=max_age
# ->   <- HEADERS[3] 3 :status=200 grpc-accept-encoding="identity, deflate, gzip" +1 field
# ->   <- DATA[3] 8 message 3 bytes
# ->   <- HEADERS[3] 15 END_STREAM grpc-status=0
# -> Shutdown after 1 s:
# ->   <- GOAWAY[0] 23 last_stream_id=2147483647 NO_ERROR debug="Server shutdown"
# ->   -> HEADERS[3], DATA[3] END_STREAM, then PING ACK
# ->   <- GOAWAY[0] 23 last_stream_id=3 NO_ERROR debug="Server shutdown"
# ->   <- HEADERS[3] 83 END_STREAM :status=200 grpc-status=1 grpc-message=CANCELLED +1 field
# ->   <- RST_STREAM[3] 4 NO_ERROR
```

</details>

Trong cả hai trường hợp, GOAWAY thứ hai ghi `last_stream_id=3`, tức server nhận stream 3. Khi nguyên nhân là tuổi của kết nối, request được trả lời đúng. Khi nguyên nhân là `Shutdown`, server trả `CANCELLED` mà không gọi handler, vì nó từ chối mọi lời gọi mới từ lúc `Shutdown` bắt đầu ([server.cc dòng 2069-2074](https://github.com/grpc/grpc/blob/v1.86.1/src/core/server/server.cc#L2069-L2074)). Khoảng thời gian dễ mất lời gọi như vậy dài một round trip, tính từ lúc `Shutdown` gửi GOAWAY. Bảng mã status của gRPC ghi `UNAVAILABLE` cho ca server đang dừng ([statuscodes.md dòng 48](https://github.com/grpc/grpc/blob/v1.86.1/doc/statuscodes.md?plain=1#L48)), nên client chỉ gọi lại khi gặp `UNAVAILABLE` sẽ bỏ sót ca này. Client phải chịu được cả `CANCELLED` khi server được thay, dù server dừng đúng cách.

**Hai server trên một port.** `SO_REUSEPORT` giúp thay server như trên, nhưng cũng che một lỗi hay gặp: chạy nhầm hai server với cùng một port. Lab dưới đây khởi động hai server, rồi mở 20 kết nối mỗi vòng. Bốn ca bật hay tắt option đó ở từng server:

<details>
<summary>Code (twin_server.cpp)</summary>

```cpp
// Two servers on the same port. If both start: five rounds of 20 new connections, and
// how many of them reach each server.
//   bash mkgrpc.sh twin_server.cpp
//   ./twin_server on|off on|off      SO_REUSEPORT for the first and the second server
#include <grpcpp/grpcpp.h>

#include <cstdio>
#include <memory>
#include <string>

#include "metric_service.grpc.pb.h"

const char* const address = "127.0.0.1:50051";

struct twin final : metrics::MetricService::Service {
    int connections = 0;

    grpc::Status Latest(grpc::ServerContext*, const metrics::LatestRequest*,
                        metrics::Sample*) override {
        connections++;                        // one call per connection, one call at a time
        return grpc::Status::OK;
    }
};

std::unique_ptr<grpc::Server> start(twin* service, const std::string& reuseport) {
    grpc::ServerBuilder builder;
    builder.AddListeningPort(address, grpc::InsecureServerCredentials());
    if (reuseport == "off") builder.AddChannelArgument(GRPC_ARG_ALLOW_REUSEPORT, 0);
    builder.RegisterService(service);         // "on" is the default: nothing to set
    return builder.BuildAndStart();
}

void call_once() {                            // on a connection of its own
    grpc::ChannelArguments args;
    args.SetInt(GRPC_ARG_USE_LOCAL_SUBCHANNEL_POOL, 1);
    auto channel = grpc::CreateCustomChannel(address, grpc::InsecureChannelCredentials(), args);
    grpc::ClientContext context;
    metrics::Sample sample;
    metrics::MetricService::NewStub(channel)->Latest(&context, metrics::LatestRequest(), &sample);
}

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    printf("reuseport %s in the first server, %s in the second\n", argv[1], argv[2]);
    fflush(stdout);                           // before the log lines of the library
    twin first, second;
    auto server_1 = start(&first, argv[1]);
    auto server_2 = start(&second, argv[2]);
    printf("  the second BuildAndStart() returns %s\n", server_2 ? "a server" : "nullptr");
    for (int round = 1; server_2 && round <= 5; round++) {
        first.connections = second.connections = 0;
        for (int i = 0; i < 20; i++) call_once();
        printf("  round %d: %2d calls to the first server, %2d to the second\n", round,
               first.connections, second.connections);
    }
}
```

</details>

<details>
<summary>Code (twin.sh)</summary>

```bash
#!/bin/bash
# Two servers on one port, with SO_REUSEPORT on or off in each of them.
#   unshare --user --map-root-user --net bash twin.sh
ip link set lo up
for options in 'on on' 'off off' 'on off' 'off on'; do
    ./twin_server $options 2>&1 |             # the log without time and thread id, in short lines
        sed -E '/^WARNING/d; s/^E[0-9]+ [0-9:.]+ +[0-9]+ /  log: /; s/ (No add|\(Err)/\n       \1/g'
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh twin_server.cpp
unshare --user --map-root-user --net bash twin.sh
# -> reuseport on in the first server, on in the second
# ->   the second BuildAndStart() returns a server
# ->   round 1: 13 calls to the first server,  7 to the second
# ->   round 2: 14 calls to the first server,  6 to the second
# ->   round 3:  9 calls to the first server, 11 to the second
# ->   round 4:  9 calls to the first server, 11 to the second
# ->   round 5:  6 calls to the first server, 14 to the second
# -> reuseport off in the first server, off in the second
# ->   log: add_port.cc:83] Failed to add port to server:
# ->        No address added out of total 1 resolved for '127.0.0.1:50051'
# ->        (Error in bind for address '[::ffff:127.0.0.1]:50051': Address already in use)
# ->   the second BuildAndStart() returns nullptr
# -> reuseport on in the first server, off in the second
# ->   log: add_port.cc:83] Failed to add port to server:
# ->        No address added out of total 1 resolved for '127.0.0.1:50051'
# ->        (Error in bind for address '[::ffff:127.0.0.1]:50051': Address already in use)
# ->   the second BuildAndStart() returns nullptr
# -> reuseport off in the first server, on in the second
# ->   log: add_port.cc:83] Failed to add port to server:
# ->        No address added out of total 1 resolved for '127.0.0.1:50051'
# ->        (Error in bind for address '[::ffff:127.0.0.1]:50051': Address already in use)
# ->   the second BuildAndStart() returns nullptr
```

</details>

Với mặc định, server thứ hai khởi động mà không có lỗi nào, và kernel chia các kết nối mới cho cả hai. Client vì vậy có thể nhận câu trả lời từ một bản cũ quên tắt, tùy kết nối. Linux chỉ cho dùng chung port khi mọi socket đều bật option này. Vì vậy chỉ cần một trong hai server đặt `GRPC_ARG_ALLOW_REUSEPORT` bằng 0 thì server thứ hai không khởi động được. Khi đó `BuildAndStart()` trả `nullptr` chứ không ném exception, nên chương trình phải tự kiểm tra con trỏ này.

### 7.7. Retry trong suốt

Khi biết chắc handler chưa thấy một lời gọi, thư viện tự gửi lại nó mà không báo cho ứng dụng (transparent retry). Việc này không cần cấu hình gì ([A6-client-retries.md dòng 298](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/A6-client-retries.md?plain=1#L298)). Có hai trường hợp ([retry_filter_legacy_call_data.cc dòng 1111-1121](https://github.com/grpc/grpc/blob/v1.86.1/src/core/client_channel/retry_filter_legacy_call_data.cc#L1111-L1121)):

- **Request chưa rời client.** Thư viện thử lại tới khi được, hay tới hết deadline.
- **Request đã đi, nhưng server báo chưa xử lý nó.** Thư viện gửi lại đúng một lần.

Server viết tay dưới đây từ chối lời gọi theo năm cách, và in mỗi request nó nhận được. Mỗi ca chạy một lần. Hai ca mà thư viện tự gửi lại thành công chạy thêm năm lần, để đo thời gian:

<details>
<summary>Code (refuse_server.py)</summary>

```python
# A server that turns a call away in one of five ways, then waits for the next try.
#   python3 refuse_server.py CASE
#   goaway      connection 1: GOAWAY with last_stream_id 0 instead of an answer, then FIN;
#               every later connection: a correct answer
#   always      GOAWAY with last_stream_id 0 on every connection
#   refused     RST_STREAM REFUSED_STREAM on connection 1, then correct answers
#   seen        GOAWAY with the id of the stream, then FIN without an answer
#   queued      connections 1 to 5 allow no stream at all (MAX_CONCURRENT_STREAMS 0) and
#               end with GOAWAY after 100 ms; connection 6: a correct answer
# Prints what arrived on every connection. Needs h2grpc.py.
import sys
import h2grpc

SAMPLE = h2grpc.message(b'\x0a\x08cpu_temp')
FIELDS = ('grpc-timeout', 'grpc-previous-rpc-attempts')
case = sys.argv[1]
requests = 0

def answer(sid):
    return (h2grpc.headers(sid, [(':status', '200'), ('content-type', 'application/grpc')]) +
            h2grpc.data(sid, SAMPLE) + h2grpc.headers(sid, [('grpc-status', '0')], end=True))

def reply(number, sid):                       # -> the frames, what they are, is it the end
    if case == 'refused' and number == 1 and sid == 1:
        return h2grpc.rst_stream(sid, 7), 'RST_STREAM REFUSED_STREAM', False
    if case == 'seen' and number == 1:
        return h2grpc.goaway(sid, 0, b'bye'), 'GOAWAY last_stream_id=%d, FIN' % sid, True
    if case == 'always' or case == 'goaway' and number == 1:
        return h2grpc.goaway(0, 0, b'bye'), 'GOAWAY last_stream_id=0, FIN', True
    return answer(sid), 'the answer', False

def serve(c, number):                         # until the connection ends
    global requests
    closed = case == 'queued' and number <= 5
    c.send(h2grpc.settings([(3, 0)] if closed else []))
    print('connection %d%s' % (number, ', MAX_CONCURRENT_STREAMS=0' * closed), flush=True)
    while c.end == 'open':
        frames = c.read(until=lambda f: True, idle=0.1 if closed else 10)
        if not frames and closed:
            c.send(h2grpc.goaway(0, 0, b'bye'))
            print('  no request in 100 ms -> GOAWAY last_stream_id=0, FIN', flush=True)
            break
        for f in frames:
            if f.name == 'SETTINGS' and not f.flags & 1:
                c.send(h2grpc.settings(ack=True))
            if f.name == 'PING' and not f.flags & 1:
                c.send(h2grpc.ping(f.payload, ack=True))
            if f.name == 'HEADERS':
                shown = ['%s=%s' % x for x in f.fields if x[0] in FIELDS]
            if f.name == 'DATA':              # the whole request
                requests += 1
                raw, words, end = reply(number, f.sid)
                c.send(raw)
                print('  request %d on stream %d, %s -> %s' % (
                    requests, f.sid, ' '.join(shown), words), flush=True)
                if end:
                    c.end = 'closed'
    c.sock.close()

server = h2grpc.listen(50051)
number = 0
while True:
    number += 1
    serve(h2grpc.accept(server), number)
```

</details>

<details>
<summary>Code (refuse.sh)</summary>

```bash
#!/bin/bash
# Which refused calls does the library send again by itself? The client makes one call
# (two in the case refused); the server of each case logs what reached it.
# Needs ./client, refuse_server.py, h2grpc.py, office.sh and grpclab.sh.
#   unshare --user --map-root-user --net --mount bash refuse.sh
. ./office.sh
. ./grpclab.sh
for case in goaway always refused seen queued; do
    echo "$case:"
    serve "refuse_$case.log" 50051 python3 refuse_server.py "$case"
    names=cpu_temp
    if [ "$case" = refused ]; then names='cpu_temp cpu_temp'; fi
    on_laptop ./client 198.51.100.10:50051 latest $names 2> /dev/null
    stop_server
    sed 's/^/    server: /' "refuse_$case.log"
done
echo
echo 'the two cases with an answer, five runs each, ms (sorted):'
for case in goaway queued; do
    for run in 1 2 3 4 5; do
        serve refuse_again.log 50051 python3 refuse_server.py "$case"
        on_laptop ./client 198.51.100.10:50051 latest cpu_temp 2> /dev/null
        stop_server
    done | awk '{ print $1 }' | sort -n | paste -sd ' ' | sed "s/^/$case: /"
done
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash refuse.sh
# -> goaway:
# ->   125.8 ms  cpu_temp time_ms=0 gauge=0.0
# ->     server: connection 1
# ->     server:   request 1 on stream 1, grpc-timeout=4960m -> GOAWAY last_stream_id=0, FIN
# ->     server: connection 2
# ->     server:   request 2 on stream 1, grpc-timeout=4900m -> the answer
# -> always:
# ->   122.9 ms  UNAVAILABLE: Stream removed (GOAWAY received; Error code: 0; Debug Text: bye)
# ->     server: connection 1
# ->     server:   request 1 on stream 1, grpc-timeout=4960m -> GOAWAY last_stream_id=0, FIN
# ->     server: connection 2
# ->     server:   request 2 on stream 1, grpc-timeout=4900m -> GOAWAY last_stream_id=0, FIN
# -> refused:
# ->    61.5 ms  UNAVAILABLE: Stream removed (RST_STREAM (Received RST_STREAM with error code 7))
# ->    20.7 ms  cpu_temp time_ms=0 gauge=0.0
# ->     server: connection 1
# ->     server:   request 1 on stream 1, grpc-timeout=4960m -> RST_STREAM REFUSED_STREAM
# ->     server:   request 2 on stream 3, grpc-timeout=5010m -> the answer
# -> seen:
# ->    61.7 ms  UNAVAILABLE: Stream removed (Socket closed (GOAWAY received; Error code: 0; Debug Text: bye))
# ->     server: connection 1
# ->     server:   request 1 on stream 1, grpc-timeout=4960m -> GOAWAY last_stream_id=1, FIN
# -> queued:
# ->   869.7 ms  cpu_temp time_ms=0 gauge=0.0
# ->     server: connection 1, MAX_CONCURRENT_STREAMS=0
# ->     server:   no request in 100 ms -> GOAWAY last_stream_id=0, FIN
# ->     server: connection 2, MAX_CONCURRENT_STREAMS=0
# ->     server:   no request in 100 ms -> GOAWAY last_stream_id=0, FIN
# ->     server: connection 3, MAX_CONCURRENT_STREAMS=0
# ->     server:   no request in 100 ms -> GOAWAY last_stream_id=0, FIN
# ->     server: connection 4, MAX_CONCURRENT_STREAMS=0
# ->     server:   no request in 100 ms -> GOAWAY last_stream_id=0, FIN
# ->     server: connection 5, MAX_CONCURRENT_STREAMS=0
# ->     server:   no request in 100 ms -> GOAWAY last_stream_id=0, FIN
# ->     server: connection 6
# ->     server:   request 1 on stream 1, grpc-timeout=4160m -> the answer
# ->
# -> the two cases with an answer, five runs each, ms (sorted):
# -> goaway: 122.6 122.9 123.3 124.2 126.2
# -> queued: 868.8 869.2 869.9 870.4 872.4
```

</details>

<div align="center">

| Ca | Server làm gì | Số request tới server | Kết quả ở client | Handler có thể đã chạy |
|:---|:---|---:|:---|:---|
| `goaway` | GOAWAY với Last-Stream-ID 0, chỉ ở kết nối đầu | 2 | `OK` sau 123 ms (122.6 tới 126.2) | Chỉ với request thứ hai |
| `always` | GOAWAY đó ở mọi kết nối | 2 | `UNAVAILABLE` | Không |
| `refused` | RST_STREAM với mã `REFUSED_STREAM` | 1 | `UNAVAILABLE` | Không |
| `seen` | GOAWAY với Last-Stream-ID 1, rồi đóng | 1 | `UNAVAILABLE` | Có |
| `queued` | Không cho mở stream nào ở năm kết nối đầu | 1 | `OK` sau 870 ms (868.8 tới 872.4) | Chỉ với request đó |

</div>

- **Last-Stream-ID nhỏ hơn số hiệu của stream** nghĩa là server chưa xử lý stream đó. chttp2 đánh dấu lời gọi là chưa được server thấy ([chttp2_transport.cc dòng 1421-1433](https://github.com/grpc/grpc/blob/v1.86.1/src/core/ext/transport/chttp2/transport/chttp2_transport.cc#L1421-L1433)), và nó được gửi lại trên kết nối mới. Ở ca `always`, lần gửi lại cũng bị từ chối, nên lời gọi thất bại sau hai request.
- **`REFUSED_STREAM` không được gửi lại**, dù nó cũng có nghĩa là chưa xử lý ([note HTTP/2 mục 9.3](../../http/version/2/2.md#93-gửi-lại-request-sau-goaway-và-refused_stream)), và bản đề xuất A6 đòi gửi lại một lần ([A6-client-retries.md dòng 304](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/A6-client-retries.md?plain=1#L304)). chttp2 chỉ đổi mã này thành `UNAVAILABLE`. Ứng dụng phải tự gọi lại.
- **Ở ca `queued`, lời gọi chờ trong client** qua năm kết nối. Mỗi lần kết nối đóng, thư viện thử lại, và chỉ deadline giới hạn việc này.
- **Deadline tính cho cả lời gọi.** Request thứ hai của ca `goaway` có `grpc-timeout` là `4900m`, ngắn hơn `4960m` của request đầu. Server không biết đó là lần gửi lại, vì request không có dấu hiệu nào khác.

Các ca `UNAVAILABLE` ở mục 7.6 và 7.7 trông giống nhau với ứng dụng, nhưng chỉ ở vài ca là chắc chắn handler chưa chạy. Vì vậy chương trình tự gọi lại khi gặp `UNAVAILABLE` chỉ an toàn khi method chạy hai lần vẫn cho cùng một kết quả. Thư viện cũng gọi lại được theo một chính sách mà ứng dụng cấu hình (retry policy). Lời gọi ở mục 8 có một chính sách như vậy, và chi tiết của nó ở note sẽ viết `network/application/rpc/grpc/retry/`.

### 7.8. Kết nối dài sau load balancer L4

Load balancer ở tầng TCP (L4) chọn backend cho mỗi kết nối, không phải cho mỗi lời gọi ([A9-server-side-conn-mgt.md dòng 33](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/A9-server-side-conn-mgt.md?plain=1#L33)). Client gRPC giữ một kết nối cho tới khi nó rảnh 30 phút (mục 7.1), nên mọi lời gọi của client đi tới backend được chọn lúc kết nối mở. Backend thêm vào sau đó không nhận lời gọi nào, cho tới khi có client nối lại.

Trường hợp hay gặp nhất là Service của Kubernetes. Trên mỗi máy, kube-proxy ghi các rule chọn backend, theo một trong vài kiểu. Ở kiểu nftables, mỗi Service có một rule `dnat` chọn ngẫu nhiên một trong $n$ backend ([proxier.go dòng 1923-1925](https://github.com/kubernetes/kubernetes/blob/v1.38.0/pkg/proxy/nftables/proxier.go#L1923-L1925)). Kiểu iptables, mặc định trên Linux, cũng chọn như vậy, với xác suất đều nhau ([proxier.go dòng 1471-1476](https://github.com/kubernetes/kubernetes/blob/v1.38.0/pkg/proxy/iptables/proxier.go#L1471-L1476), [types.go dòng 253-254](https://github.com/kubernetes/kubernetes/blob/v1.38.0/pkg/proxy/apis/config/types.go#L253-L254)). Rule đó chỉ chạy cho gói đầu tiên của kết nối. Các gói sau đi theo mục đã ghi trong bảng conntrack ([note NAT mục 3.1](../../../foundation/nat/nat.md#31-bảng-conntrack)).

Lab dưới đây dùng đúng rule nftables đó. 12 client, mỗi client một kết nối, gọi `Latest` 10 lần mỗi giây trong 40 giây. Ban đầu có hai backend. Ở giây 10, `web3` chạy và rule chuyển sang ba backend. Lab so sánh bốn cách:

- **A.** Không làm gì thêm.
- **B.** Server giới hạn tuổi kết nối ở 5 giây (mục 7.6).
- **C.** Bỏ balancer. Client nhận cả ba địa chỉ và dùng chính sách `round_robin`.
- **D.** Client tạo channel mới cho từng lời gọi, vẫn qua balancer.

<details>
<summary>Code (spread_net.sh)</summary>

```bash
#!/bin/bash
# The network of the balancer lab, without delay:
#   front 10.0.0.2 -- node -- web1 10.0.1.10, web2 10.0.2.10, web3 10.0.3.10
# node is the balancer. It sends a new connection to 10.96.0.10:50051 to one of the
# backends, with the nftables rule that kube-proxy writes for a service.
# spread.sh starts with ". ./spread_net.sh" and gets these functions:
#   backends N           from now on the rule chooses among web1 to webN
#   accepted             the connections that each backend has accepted
#   start NAME [AGE]     start the server of a backend and wait until it listens
set -eu
export LC_ALL=C
unset http_proxy https_proxy grpc_proxy HTTP_PROXY HTTPS_PROXY
trap 'kill $(jobs -p) 2> /dev/null || true' EXIT
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
for n in node front web1 web2 web3; do
    ip netns add $n
    ip -n $n link set lo up
done
ip netns exec node sysctl -qw net.ipv4.ip_forward=1
for link in front:0:2 web1:1:10 web2:2:10 web3:3:10; do
    IFS=: read n net host <<< $link
    ip link add $n netns node type veth peer name eth0 netns $n
    ip -n node addr add 10.0.$net.1/24 dev $n
    ip -n node link set $n up
    ip -n $n addr add 10.0.$net.$host/24 dev eth0
    ip -n $n link set eth0 up
    ip -n $n route add default via 10.0.$net.1
done

ip netns exec node nft -f - <<'RULES'
table ip lb {
    counter web1 { }
    counter web2 { }
    counter web3 { }
    chain service { }
    chain prerouting {
        type nat hook prerouting priority dstnat
        ip daddr 10.96.0.10 tcp dport 50051 jump service
    }
    chain forward {
        type filter hook forward priority filter
        tcp flags & (syn | ack) == syn | ack counter name ip saddr map {
            10.0.1.10 : "web1", 10.0.2.10 : "web2", 10.0.3.10 : "web3" }
    }
}
RULES

backends() {                                  # both lines take effect at the same moment
    local map='0 : 10.0.1.10 . 50051' i
    for ((i = 1; i < $1; i++)); do map+=", $i : 10.0.$((i + 1)).10 . 50051"; done
    ip netns exec node nft -f - <<RULES
flush chain ip lb service
add rule ip lb service meta l4proto tcp dnat ip addr . port to numgen random mod $1 map { $map }
RULES
}

accepted() {
    ip netns exec node nft list counters | awk '/counter/ {name = $2} /packets/ {print name, $2}'
}

start() {
    ip netns exec $1 ./spread_server 0.0.0.0:50051 "$@" &
    until ip netns exec $1 ss -ltnH 'sport = :50051' | grep -q .; do sleep 0.05; done
}
```

</details>

<details>
<summary>Code (spread_server.cpp)</summary>

```cpp
// A backend that answers every Latest call with its own name.
//   bash mkgrpc.sh spread_server.cpp
//   ./spread_server ADDRESS NAME [AGE_MS]      AGE_MS: maximum age of a connection
#include <grpcpp/grpcpp.h>

#include <cstdlib>
#include <string>

#include "metric_service.grpc.pb.h"

class backend final : public metrics::MetricService::Service {
public:
    explicit backend(const std::string& name) : name_(name) {}

private:
    grpc::Status Latest(grpc::ServerContext*, const metrics::LatestRequest*,
                        metrics::Sample* response) override {
        response->set_name(name_);
        return grpc::Status::OK;
    }

    std::string name_;
};

int main(int argc, char** argv) {
    if (argc != 3 && argc != 4) return 1;
    backend service(argv[2]);
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    if (argc == 4) {
        builder.AddChannelArgument(GRPC_ARG_MAX_CONNECTION_AGE_MS, atoi(argv[3]));
        builder.AddChannelArgument(GRPC_ARG_MAX_CONNECTION_AGE_GRACE_MS, 5000);
    }
    builder.RegisterService(&service);
    auto server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (spread_client.cpp)</summary>

```cpp
// 12 clients, each with a channel of its own, make 10 calls per second each for 40 s.
// Prints one CSV line per call: when it started, who answered, status, duration.
//   bash mkgrpc.sh spread_client.cpp
//   ./spread_client TARGET pick_first|round_robin     one channel per client
//   ./spread_client TARGET per_call                   a new channel for every call
#include <absl/status/status.h>
#include <grpcpp/grpcpp.h>

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "metric_service.grpc.pb.h"

using std::chrono::duration;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

const int clients = 12;
const int calls = 400;

std::unique_ptr<metrics::MetricService::Stub> connect(const char* target, const char* policy) {
    grpc::ChannelArguments args;
    args.SetLoadBalancingPolicyName(policy);
    // Channels of one process share their connections to an address, if their
    // arguments are the same. With a pool of its own each channel makes its own.
    args.SetInt(GRPC_ARG_USE_LOCAL_SUBCHANNEL_POOL, 1);
    return metrics::MetricService::NewStub(
        grpc::CreateCustomChannel(target, grpc::InsecureChannelCredentials(), args));
}

void run_client(int number, const char* target, const std::string& mode,
                steady_clock::time_point start) {
    bool per_call = mode == "per_call";
    const char* policy = per_call ? "pick_first" : mode.c_str();
    auto stub = connect(target, policy);
    for (int i = 0; i < calls; i++) {
        // Every 100 ms; the clients are spread over the 100 ms.
        std::this_thread::sleep_until(start + milliseconds(100 * i + 100 * number / clients));
        auto begin = steady_clock::now();
        if (per_call) stub = connect(target, policy);
        grpc::ClientContext context;
        context.set_deadline(std::chrono::system_clock::now() + milliseconds(5000));
        metrics::Sample sample;
        grpc::Status status = stub->Latest(&context, metrics::LatestRequest(), &sample);
        auto code = static_cast<absl::StatusCode>(status.error_code());
        printf("%.3f,%d,%s,%s,%.3f\n", duration<double>(begin - start).count(), number,
               std::string(sample.name()).c_str(), absl::StatusCodeToString(code).c_str(),
               duration<double, std::milli>(steady_clock::now() - begin).count());
    }
}

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    printf("time_s,channel,backend,status,duration_ms\n");
    auto start = steady_clock::now();
    std::vector<std::thread> threads;
    for (int number = 0; number < clients; number++)
        threads.emplace_back(run_client, number, argv[1], argv[2], start);
    for (auto& thread : threads) thread.join();
}
```

</details>

<details>
<summary>Code (spread.sh)</summary>

```bash
#!/bin/bash
# One run of the balancer lab: 12 clients for 40 s; after 10 s web3 joins web1 and web2.
#   unshare --user --map-root-user --net --mount bash spread.sh SETUP RUN
# SETUP  A  the clients call the service address
#        B  the same, and the servers close a connection after about 5 s
#        C  no balancer: the clients know the three addresses, policy round_robin
#        D  as A, with a new channel for every call
# leaves spread_SETUP_RUN.csv (the calls) and .txt (the connections of each backend)
. ./spread_net.sh
target=10.96.0.10:50051 mode=pick_first age=
case $1 in
    B) age=5000 ;;
    C) target=ipv4:10.0.1.10:50051,10.0.2.10:50051,10.0.3.10:50051 mode=round_robin ;;
    D) mode=per_call ;;
esac
start web1 $age
start web2 $age
backends 2
ip netns exec front ./spread_client $target $mode > spread_$1_$2.csv &
client=$!
sleep 10
start web3 $age
backends 3
wait $client
accepted > spread_$1_$2.txt
```

</details>

<details>
<summary>Code (spread_all.sh)</summary>

```bash
#!/bin/bash
# All runs of the balancer lab, about 3 minutes: every setup five times, the five runs at the
# same time in networks of their own.
#   bash spread_all.sh
one_run() {
    unshare --user --map-root-user --net --mount bash spread.sh "$1" "$2"
}
for setup in A B C D; do
    for run in 1 2 3 4 5; do one_run $setup $run & done
    wait
done
```

</details>

<details>
<summary>Code (spread_count.py)</summary>

```python
# Counts the runs of spread.sh: where the calls went, and over how many connections.
#   python3 spread_count.py SETUP RUNS       reads spread_SETUP_1.csv ... and .txt
import csv
import statistics
import sys

STEP, STEPS = 5, 8                            # eight steps of 5 s
BACKENDS = 'web1', 'web2', 'web3'
setup, runs = sys.argv[1], int(sys.argv[2])

class one_run:
    def __init__(self, number):
        self.number = number
        name = 'spread_%s_%d' % (setup, number)
        rows = list(csv.DictReader(open(name + '.csv')))
        self.calls = len(rows)
        self.failed = sum(r['status'] != 'OK' for r in rows)
        self.ms = statistics.median(float(r['duration_ms']) for r in rows)
        self.steps = [dict.fromkeys(BACKENDS, 0) for _ in range(STEPS)]
        first = {}                            # channel -> time of its first call to web3
        for r in rows:
            if r['status'] == 'OK':
                time = float(r['time_s'])
                self.steps[min(int(time / STEP), STEPS - 1)][r['backend']] += 1
                if r['backend'] == 'web3':
                    first[r['channel']] = min(time, first.get(r['channel'], time))
        self.first = sorted(first.values())
        self.connections = [int(line.split()[1]) for line in open(name + '.txt')]
        self.share = self.web3(self.steps[2:])

    def web3(self, steps):                    # its share of the calls of these steps, in %
        return 100 * sum(s['web3'] for s in steps) / sum(sum(s.values()) for s in steps)

all_runs = [one_run(n) for n in range(1, runs + 1)]
print('setup %s: share of web3 in %% of the calls, per 5 s' % setup)
print('run' + ''.join('%7s' % ('%d-%d' % (i * STEP, i * STEP + STEP)) for i in range(STEPS)) +
      '   10-40 s')
for r in all_runs:
    print('%3d' % r.number + ''.join('%7.1f' % r.web3([s]) for s in r.steps) + '%10.1f' % r.share)
if runs > 1:
    shares = [r.share for r in all_runs]
    print('median of 10-40 s: %.1f %% (%.1f to %.1f)'
          % (statistics.median(shares), min(shares), max(shares)))

print('run  calls  failed  median ms  connections web1 web2 web3   sum  clients that reached web3')
for r in all_runs:
    reached = '%d' % len(r.first)
    if r.first:
        reached += ', at %.1f to %.1f s' % (r.first[0], r.first[-1])
    print('%3d %6d %7d %10.2f %16d %4d %4d %5d  %s' % (r.number, r.calls, r.failed, r.ms,
                                                      *r.connections, sum(r.connections), reached))

typical = sorted(all_runs, key=lambda r: (r.share, r.number))[runs // 2]
print('run %d, calls per second:' % typical.number)
for name in BACKENDS:
    print('%s' % name + ''.join('%7.1f' % (s[name] / STEP) for s in typical.steps))
```

</details>

<details>
<summary>Output</summary>

```bash
bash mkgrpc.sh spread_server.cpp spread_client.cpp
bash spread_all.sh
head -4 spread_A_1.csv
# -> time_s,channel,backend,status,duration_ms
# -> 0.004,0,web1,OK,1.361
# -> 0.008,1,web1,OK,1.564
# -> 0.016,2,web1,OK,1.255
python3 spread_count.py A 5
# -> setup A: share of web3 in % of the calls, per 5 s
# -> run    0-5   5-10  10-15  15-20  20-25  25-30  30-35  35-40   10-40 s
# ->   1    0.0    0.0    0.0    0.0    0.0    0.0    0.0    0.0       0.0
# ->   2    0.0    0.0    0.0    0.0    0.0    0.0    0.0    0.0       0.0
# ->   3    0.0    0.0    0.0    0.0    0.0    0.0    0.0    0.0       0.0
# ->   4    0.0    0.0    0.0    0.0    0.0    0.0    0.0    0.0       0.0
# ->   5    0.0    0.0    0.0    0.0    0.0    0.0    0.0    0.0       0.0
# -> median of 10-40 s: 0.0 % (0.0 to 0.0)
# -> run  calls  failed  median ms  connections web1 web2 web3   sum  clients that reached web3
# ->   1   4800       0       0.36                6    6    0    12  0
# ->   2   4800       0       0.40                3    9    0    12  0
# ->   3   4800       0       0.39                6    6    0    12  0
# ->   4   4800       0       0.37                7    5    0    12  0
# ->   5   4800       0       0.35                4    8    0    12  0
# -> run 3, calls per second:
# -> web1   60.0   60.0   60.0   60.0   60.0   60.0   60.0   60.0
# -> web2   60.0   60.0   60.0   60.0   60.0   60.0   60.0   60.0
# -> web3    0.0    0.0    0.0    0.0    0.0    0.0    0.0    0.0
python3 spread_count.py B 5
# -> setup B: share of web3 in % of the calls, per 5 s
# -> run    0-5   5-10  10-15  15-20  20-25  25-30  30-35  35-40   10-40 s
# ->   1    0.0    0.0   38.5   49.5   51.7   47.2   35.2   37.2      43.2
# ->   2    0.0    0.0   16.7   33.0   31.0   28.2   17.3   25.3      25.2
# ->   3    0.0    0.0   15.5   20.2   21.8   50.3   48.5   12.3      28.1
# ->   4    0.0    0.0    0.0   17.7   24.7   39.3   27.8   27.8      22.9
# ->   5    0.0    0.0   24.0   34.3   33.3   57.8   40.7   27.7      36.3
# -> median of 10-40 s: 28.1 % (22.9 to 43.2)
# -> run  calls  failed  median ms  connections web1 web2 web3   sum  clients that reached web3
# ->   1   4800       0       0.44               28   39   33   100  11, at 10.2 to 25.4 s
# ->   2   4800       0       0.45               36   43   19    98  11, at 10.7 to 30.9 s
# ->   3   4800       0       0.45               39   40   21   100  11, at 10.1 to 30.1 s
# ->   4   4800       0       0.51               40   39   20    99  11, at 15.2 to 37.0 s
# ->   5   4800       0       0.46               37   36   27   100  12, at 10.2 to 29.3 s
# -> run 3, calls per second:
# -> web1   69.2   40.8   47.6   59.8   39.8   22.6   29.4   65.8
# -> web2   50.8   79.2   53.8   36.0   54.0   37.0   32.4   39.4
# -> web3    0.0    0.0   18.6   24.2   26.2   60.4   58.2   14.8
python3 spread_count.py C 5
# -> setup C: share of web3 in % of the calls, per 5 s
# -> run    0-5   5-10  10-15  15-20  20-25  25-30  30-35  35-40   10-40 s
# ->   1    0.0    0.0    8.2   29.2   33.2   33.5   33.3   33.2      28.4
# ->   2    0.0    0.0    3.5   28.3   33.3   33.5   33.2   33.3      27.5
# ->   3    0.0    0.0    8.2   29.0   33.2   33.2   33.7   33.2      28.4
# ->   4    0.0    0.0    2.7   29.8   33.7   32.8   33.5   33.7      27.7
# ->   5    0.0    0.0    8.0   28.8   33.7   33.5   32.8   33.7      28.4
# -> median of 10-40 s: 28.4 % (27.5 to 28.4)
# -> run  calls  failed  median ms  connections web1 web2 web3   sum  clients that reached web3
# ->   1   4800       0       0.42               12   12   12    36  12, at 10.2 to 16.5 s
# ->   2   4800       0       0.42               12   12   12    36  12, at 10.4 to 17.0 s
# ->   3   4800       0       0.43               12   12   12    36  12, at 10.2 to 17.6 s
# ->   4   4800       0       0.42               12   12   12    36  12, at 10.7 to 16.9 s
# ->   5   4800       0       0.41               12   12   12    36  12, at 10.2 to 17.4 s
# -> run 3, calls per second:
# -> web1   61.0   59.6   55.0   42.4   39.8   40.4   39.8   39.8
# -> web2   59.0   60.4   55.2   42.8   40.4   39.8   39.8   40.4
# -> web3    0.0    0.0    9.8   34.8   39.8   39.8   40.4   39.8
python3 spread_count.py D 5
# -> setup D: share of web3 in % of the calls, per 5 s
# -> run    0-5   5-10  10-15  15-20  20-25  25-30  30-35  35-40   10-40 s
# ->   1    0.0    0.0   31.0   33.7   32.3   35.5   27.3   35.8      32.6
# ->   2    0.0    0.0   35.5   33.2   33.7   37.0   33.0   30.8      33.9
# ->   3    0.0    0.0   34.8   33.2   30.0   30.8   31.0   33.5      32.2
# ->   4    0.0    0.0   32.2   30.3   31.7   31.7   37.0   30.8      32.3
# ->   5    0.0    0.0   35.5   33.8   33.0   33.0   32.3   33.5      33.5
# -> median of 10-40 s: 32.6 % (32.2 to 33.9)
# -> run  calls  failed  median ms  connections web1 web2 web3   sum  clients that reached web3
# ->   1   4800       0       0.95             1835 1791 1174  4800  12, at 10.1 to 11.0 s
# ->   2   4800       0       0.96             1819 1762 1219  4800  12, at 10.1 to 10.3 s
# ->   3   4800       0       0.98             1792 1848 1160  4800  12, at 10.0 to 10.7 s
# ->   4   4800       0       0.96             1818 1820 1162  4800  12, at 10.0 to 11.3 s
# ->   5   4800       0       0.94             1823 1770 1207  4800  12, at 10.1 to 10.8 s
# -> run 1, calls per second:
# -> web1   58.2   62.0   40.0   41.2   47.0   40.4   42.4   35.8
# -> web2   61.8   58.0   42.8   38.4   34.2   37.0   44.8   41.2
# -> web3    0.0    0.0   37.2   40.4   38.8   42.6   32.8   43.0
```

</details>

Hình dưới đây vẽ lần chạy số 3 của ba cách đầu:

<p align="center">
  <img src="images/balancer.svg" alt="Ba biểu đồ cột chồng, lời gọi mỗi giây của web1, web2, web3 trong 40 giây. Cách A: web3 không nhận lời gọi nào. Cách B: phần của web3 lên xuống. Cách C: từ khoảng giây 18, mỗi backend nhận một phần ba">
</p>

Phần của `web3` tính trên các lời gọi từ giây 10 tới giây 40. Chia đều thì nó là 33.3 %:

<div align="center">

| Cách | Phần của `web3`, trung vị | Khoảng của năm lần | Số kết nối |
|:---|---:|---:|---:|
| A. Không làm gì thêm | 0 % | 0 % | 12 |
| B. Tuổi kết nối 5 giây | 28.1 % | 22.9 tới 43.2 % | 98 tới 100 |
| C. `round_robin` ở client | 28.4 % | 27.5 tới 28.4 % | 36 |
| D. Channel mới cho mỗi lời gọi | 32.6 % | 32.2 tới 33.9 % | 4800 |

</div>

Không lời gọi nào hỏng ở cả bốn cách.

- **A. `web3` không nhận lời gọi nào.** Cả 12 kết nối đã mở trước khi nó chạy, và không client nào có lý do để nối lại. Hai backend cũ cũng không đều nhau. Ở lần chạy số 2, một bên nhận 3 kết nối và bên kia 9.
- **B. Mỗi lần nối lại là một lần chọn lại.** Server đóng kết nối bằng GOAWAY, client nối lại qua balancer, và rule chọn ngẫu nhiên lần nữa ([A9-server-side-conn-mgt.md dòng 66-68](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/A9-server-side-conn-mgt.md?plain=1#L66-L68)). Tải tới được `web3`, nhưng không đều, và mỗi lần chạy một khác. Ở lần chạy số 3, phần của nó rơi từ 48.5 % xuống 12.3 % giữa hai khoảng 5 giây. Các kết nối mở cùng lúc nên cũng hết tuổi gần cùng lúc, và 12 lần chọn ngẫu nhiên là quá ít để ra kết quả đều.
- **C. Client gửi lần lượt tới từng kết nối** ([load-balancing.md dòng 111-113](https://github.com/grpc/grpc/blob/v1.86.1/doc/load-balancing.md?plain=1#L111-L113)). Từ giây 20, `web3` nhận đúng một phần ba. Trước đó, client không biết là `web3` đã chạy. Subchannel tới `web3` thử nối vào khoảng giây 5, 9 và 16 (mục 7.4), lệch nhau giữa các client vì số ngẫu nhiên. `web3` chạy ở giây 10, nên mỗi client chỉ gặp nó ở lần thử kế tiếp: sớm nhất ở giây 10.2, muộn nhất ở giây 17.6.
- **D. Chia đều ngay, nhưng đắt.** Mỗi lời gọi là một kết nối, nên balancer chọn cho từng lời gọi. Trung vị của một lời gọi là 0.94 tới 0.98 ms, so với 0.35 tới 0.40 ms ở cách A, dù mạng của lab không có độ trễ. Ở RTT 20 ms thì nó mất 62 ms thay vì 21 ms (mục 7.1).

Cách B cần ít thay đổi nhất, vì chỉ server phải cấu hình. Tuổi 5 giây là để lab ngắn. Tuổi thật nên bằng khoảng thời gian chấp nhận được để tải chuyển sang backend mới. Tuổi càng ngắn thì càng nhiều lời gọi phải chờ kết nối mới. Cách C chia đều nhất, nhưng client phải biết địa chỉ của mọi backend, ví dụ từ DNS. Còn một cách nữa, không có trong lab, là một proxy hiểu HTTP/2 (L7), chọn backend cho từng lời gọi. Các chính sách chọn backend và nguồn của danh sách địa chỉ thuộc về note sẽ viết `network/application/rpc/grpc/load-balancing/`.

## 8. Ứng dụng trong MDD

Ca dưới đây lấy từ code của MetaDefender Drive (MDD), chép nguyên file vào [`code/mdd/`](code/mdd/). MDD quét file trên một máy tính để tìm malware. Khi phần telemetry được bật, MDD gửi một báo cáo sau mỗi lần quét tới collector, dịch vụ gom số liệu của nhiều máy. [Mục 9 của note Protobuf](protobuf/protobuf.md#9-ứng-dụng-trong-mdd) nói về nội dung của báo cáo. Mục này nói về lời gọi gRPC chở nó.

**Bài toán.** Collector nằm ở phía kia của Internet. Nó có thể không tới được, đang khởi động lại, hay nhận request mà không trả lời. Lỗi của nó không được ảnh hưởng tới phần còn lại của MDD ([Telemetry.h L13-L19](code/mdd/mdd-drive-backend/telemetry/Telemetry.h#L13-L19)):

- Việc quét và việc tắt máy không phải chờ mạng.
- Báo cáo không gửi được thì bị bỏ. MDD không lưu nó để gửi lại sau.

Vì vậy mỗi báo cáo chỉ có một lời gọi để tới nơi. Còn hai câu hỏi: lời gọi đó kéo dài bao lâu, và nó vượt qua được lỗi nào của collector.

**Cách làm.** Một worker thread giữ hàng đợi báo cáo. Khi quét xong, `ScanFinished()` chỉ đưa báo cáo vào hàng đợi rồi trả về ([Telemetry.cpp L148-L167](code/mdd/mdd-drive-backend/telemetry/Telemetry.cpp#L148-L167)). Worker lấy từng báo cáo, và unlock mutex của hàng đợi trước khi gọi `Send()` ([L205-L226](code/mdd/mdd-drive-backend/telemetry/Telemetry.cpp#L205-L226)). Vì vậy `Send()` lâu bao nhiêu cũng chỉ giữ worker. Khi tắt máy, `Shutdown()` xóa hàng đợi và không chờ báo cáo đang gửi ([L228-L240](code/mdd/mdd-drive-backend/telemetry/Telemetry.cpp#L228-L240)).

`Send()` đọc địa chỉ và giao thức của collector từ biến môi trường ([L57](code/mdd/mdd-drive-backend/telemetry/Telemetry.cpp#L57)). Giao thức mặc định là gRPC ([CollectorEndpoint.h L3-L7](code/mdd/mdd-drive-backend/telemetry/CollectorEndpoint.h#L3-L7)). Sau đó `Send()` tạo exporter, đối tượng gửi số liệu của thư viện opentelemetry-cpp, và gửi bằng `SendOnce()` ([Telemetry.cpp L81-L83](code/mdd/mdd-drive-backend/telemetry/Telemetry.cpp#L81-L83)). `SendOnce()` gọi `Export` một lần, đóng exporter, và trả về `true` hay `false` ([GaugeReport.cpp L85-L89](code/mdd/mdd-drive-optel-cpp/src/Services/GaugeReport.cpp#L85-L89)). Code của MDD không đặt deadline, không cấu hình retry và không chọn TLS. Cả ba do thư viện quyết định:

<div align="center">

| Đại lượng | Mặc định của opentelemetry-cpp 1.30.0 | Biến môi trường để đổi |
|:---|:---|:---|
| Deadline của `Export` | 10 giây ([otlp_environment.cc dòng 1013](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/exporters/otlp/src/otlp_environment.cc#L1013)) | `OTEL_EXPORTER_OTLP_TIMEOUT` |
| Số lần gọi tối đa, kể cả lần đầu | 5 ([dòng 1184](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/exporters/otlp/src/otlp_environment.cc#L1184)) | `OTEL_CPP_EXPORTER_OTLP_RETRY_MAX_ATTEMPTS` |
| Khoảng nghỉ đầu tiên | 1 giây ([dòng 1226](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/exporters/otlp/src/otlp_environment.cc#L1226)) | `OTEL_CPP_EXPORTER_OTLP_RETRY_INITIAL_BACKOFF` |
| Hệ số nhân của khoảng nghỉ | 1.5 ([dòng 1310](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/exporters/otlp/src/otlp_environment.cc#L1310)) | `OTEL_CPP_EXPORTER_OTLP_RETRY_BACKOFF_MULTIPLIER` |
| Khoảng nghỉ dài nhất | 5 giây ([dòng 1268](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/exporters/otlp/src/otlp_environment.cc#L1268)) | `OTEL_CPP_EXPORTER_OTLP_RETRY_MAX_BACKOFF` |
| TLS | Theo địa chỉ: `https:` có, `http:` không ([dòng 380-390](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/exporters/otlp/src/otlp_environment.cc#L380-L390)) | `OTEL_EXPORTER_OTLP_ENDPOINT` |

</div>

Bốn dòng giữa là chính sách retry (retry policy) của gRPC. Exporter ghi nó vào service config của channel, kèm danh sách mã được gọi lại: `CANCELLED`, `DEADLINE_EXCEEDED`, `ABORTED`, `OUT_OF_RANGE`, `DATA_LOSS` và `UNAVAILABLE` ([otlp_grpc_client.cc dòng 418-450](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/exporters/otlp/src/otlp_grpc_client.cc#L418-L450)). Trong JSON của service config, chính sách này là `retryPolicy`, và số lần gọi tối đa là field `maxAttempts` của nó. Khi một lần gọi kết thúc bằng một mã trong danh sách, gRPC nghỉ rồi gọi lại. Một lời gọi của ứng dụng vì vậy gồm một hay nhiều lần gọi (attempt), và ứng dụng chỉ thấy kết quả của lần cuối cùng.

Chính sách này khác với retry trong suốt ở mục 7.7: nó phải được cấu hình, và gọi lại cả khi handler đã chạy. Các phần khác của nó, như giới hạn tỉ lệ gọi lại (retry throttling), thuộc note sẽ viết `network/application/rpc/grpc/retry/`.

Với các giá trị mặc định, một báo cáo giữ worker lâu nhất khoảng 10 giây. Báo cáo vẫn tới nơi nếu port của collector mở trước giây 4.1, hay nếu collector thôi trả `UNAVAILABLE` trước giây 6.6, tính từ lúc gửi. Mục 8.2 tới 8.5 cho thấy các con số này đến từ đâu.

### 8.1. Lời gọi Export

Mỗi báo cáo là một lời gọi unary trên một kết nối mới. Khi collector nhận nó, worker bị giữ khoảng 65 ms, tức ba round trip: TCP, SETTINGS, rồi request và response (mục 3.1).

Lab của mục này compile `GaugeReport.cpp` và `CollectorEndpoint.cpp` của MDD, không sửa dòng nào, với opentelemetry-cpp 1.30.0 và gRPC 1.86.1. MDD cũng dùng hai phiên bản đó, lấy từ một commit cố định của vcpkg, trình quản lý thư viện C++ ([baseline.json dòng 3659-3660](https://github.com/microsoft/vcpkg/blob/97085b00efdb109e522b6a19ee6261358b3a7b31/versions/baseline.json#L3659-L3660), [dòng 7767-7768](https://github.com/microsoft/vcpkg/blob/97085b00efdb109e522b6a19ee6261358b3a7b31/versions/baseline.json#L7767-L7768)). Script dưới đây build opentelemetry-cpp trên bản gRPC của mục 2.2:

<details>
<summary>Code</summary>

```bash
# Builds opentelemetry-cpp 1.30.0 (static) with its OTLP exporters into ./otel,
# on top of ./gr. Needs the package libcurl4-openssl-dev.
#   bash build_otel.sh
set -eu
ver=1.30.0
jobs=${JOBS:-4}
src=opentelemetry-cpp-$ver.tar.gz
[ -f "$src" ] || curl -fsSL -o "$src" \
  "https://github.com/open-telemetry/opentelemetry-cpp/archive/refs/tags/v$ver.tar.gz"
sha256sum "$src"
tar xzf "$src"
# gRPC's CMake package needs protobuf but does not look for it: without this
# file CMake rejects ./gr and downloads another gRPC.
echo 'find_package(Protobuf CONFIG REQUIRED)' > find_protobuf.cmake
# The library prints source paths in its error log: keep them relative.
cmake -S "opentelemetry-cpp-$ver" -B otel-build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_STANDARD=17 -DCMAKE_CXX_FLAGS="-ffile-prefix-map=$PWD/=" \
  -DBUILD_TESTING=OFF -DOTELCPP_WITH_EXAMPLES=OFF \
  -DOTELCPP_WITH_OTLP_HTTP=ON -DOTELCPP_WITH_OTLP_GRPC=ON \
  -DCMAKE_PROJECT_INCLUDE="$PWD/find_protobuf.cmake" \
  -DCMAKE_PREFIX_PATH="$PWD/gr" -DCMAKE_INSTALL_PREFIX="$PWD/otel" \
  > otel-cmake.log 2>&1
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
# -> 40
```

</details>

Chương trình gửi làm ba việc của `Send()`. Nó gửi báo cáo 2069 byte ở [mục 9.1 của note Protobuf](protobuf/protobuf.md#91-báo-cáo-của-một-lần-quét), với tên số đo của sản phẩm và các con số giả. Chương trình thứ hai đóng vai collector. Nó chạy trên `web`, ở port 4317. Đó là port mặc định khi OTLP, giao thức gửi số liệu của OpenTelemetry, chạy trên gRPC ([specification.md dòng 423](https://github.com/open-telemetry/opentelemetry-proto/blob/v1.11.0/docs/specification.md?plain=1#L423)). Lab gửi hai báo cáo liên tiếp từ một process, rồi in mọi segment của kết nối đầu tiên:

<details>
<summary>Code (otlp_scan.h)</summary>

```cpp
// The report of one finished scan of 18250 files, built with the product's own GaugeReport
// class: the same identity, catalog and values as in scan_report.cpp of the Protobuf note.
// Everything about the sender is made up.
#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "mdd_drive_optel/Services/GaugeReport.h"

inline opentelemetry::sdk::resource::ResourceAttributes identity() {
    const std::string version = "4.4.13.5678";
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
inline std::vector<mdd_drive_optel::GaugeDescriptor> catalog() {
    const std::string volume = "Scan workflow business volume";
    return {
        {"files.scanned.count", "files", volume, false},
        {"threat.detected.count", "files", volume, false},
        {"vulnerability.detected.count", "files", volume, false},
        {"files.blocked.count", "files", volume, false},
        {"files.skipped.count", "files", volume, false},
        {"p50_duration", "ms", "Median per-file scan time in the window", true},
        {"p95_duration", "ms", "95th-percentile per-file scan time in the window", true},
        {"feature_enabled", "1", "Whether a scan technology is enabled and licensed", false},
    };
}

// Metric, labels, value.
inline std::vector<mdd_drive_optel::GaugePoint> points() {
    const std::vector<std::pair<std::string, std::string>> workflow = {
        {"workflow.name", "scan"},
        {"workflow.outcome", "completed"},
        {"product.version", "4.4.13.5678"},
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

inline opentelemetry::common::SystemTimestamp at(int64_t unix_seconds) {
    return std::chrono::system_clock::time_point(std::chrono::seconds(unix_seconds));
}
```

</details>

<details>
<summary>Code (otlp_report.cpp)</summary>

```cpp
// Sends the report of a finished scan COUNT times, one after another, the way Send() of the
// product does (Telemetry.cpp lines 57 to 83): the address comes from the environment, every
// report gets a new exporter. Prints the result and how long the caller was blocked. The
// start and the end of each send() go to stderr as Unix time. Built by otlp_build.sh.
//   OTEL_EXPORTER_OTLP_ENDPOINT=http://ADDRESS ./otlp_report COUNT
#include <cstdio>
#include <cstdlib>

#include "CollectorEndpoint.h"
#include "otlp_scan.h"

std::string environment(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}

bool send(const mdd_drive_optel::GaugeReport& gauges) {
    const auto endpoint = mdd::telemetry::MetricsEndpointFrom(environment);
    if (!endpoint.Configured()) return false;
    auto exporter = mdd_drive_optel::CreateOtlpMetricExporter(
        endpoint.url, endpoint.http ? mdd_drive_optel::OtlpProtocol::Http
                                    : mdd_drive_optel::OtlpProtocol::Grpc);
    return exporter && mdd_drive_optel::SendOnce(*exporter, gauges);
}

void log_now(const char* event) {
    std::chrono::duration<double> unix_time = std::chrono::system_clock::now().time_since_epoch();
    fprintf(stderr, "%s at %.6f\n", event, unix_time.count());
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    // The scan began 2026-12-25 02:00:00 UTC and took 412 s.
    const mdd_drive_optel::GaugeReport gauges(identity(), "opswat.metadefender.telemetry", "1.0.0",
                                              catalog(), points(), at(1798164000), at(1798164412));
    for (int i = 1; i <= std::atoi(argv[1]); i++) {
        log_now("send starts");
        const auto start = std::chrono::steady_clock::now();
        const bool accepted = send(gauges);
        std::chrono::duration<double> blocked = std::chrono::steady_clock::now() - start;
        log_now("send returns");
        printf("report %d: accepted %s, blocked %.3f s\n", i, accepted ? "yes" : "no",
               blocked.count());
        fflush(stdout);
    }
}
```

</details>

<details>
<summary>Code (otlp_collector.cpp)</summary>

```cpp
// Stands in for the metrics collector. Logs every call of Export: time since the first one,
// size of the request, grpc-previous-rpc-attempts, x-lab-key, and the status it returns.
//   ./otlp_collector ADDRESS MODE       built by otlp_build.sh
//   accept     OK                       invalid   INVALID_ARGUMENT
//   partial    OK, 4 points rejected    restart   UNAVAILABLE twice, then OK
//   down       UNAVAILABLE              silent    no answer until the call is cancelled
//   until_N    UNAVAILABLE in the first N seconds after the first call, then OK
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "opentelemetry/proto/collector/metrics/v1/metrics_service.grpc.pb.h"
#include "stream_log.h"

namespace otlp = opentelemetry::proto::collector::metrics::v1;

class collector final : public otlp::MetricsService::Service {
public:
    explicit collector(const std::string& mode) : mode(mode) {}

private:
    static std::string header(const grpc::ServerContext& context, const std::string& name) {
        auto found = context.client_metadata().find(name);
        if (found == context.client_metadata().end()) return "-";
        return std::string(found->second.data(), found->second.size());
    }

    bool is_down(int number) const {
        if (mode.rfind("until_", 0) == 0) {
            std::chrono::duration<double> since = std::chrono::steady_clock::now() - call_start;
            return since.count() < std::stod(mode.substr(6));
        }
        return mode == "down" || (mode == "restart" && number <= 2);
    }

    grpc::Status answer(int number, grpc::ServerContext* context,
                        otlp::ExportMetricsServiceResponse* response) {
        if (mode == "invalid") return {grpc::StatusCode::INVALID_ARGUMENT, "bad report"};
        if (is_down(number)) return {grpc::StatusCode::UNAVAILABLE, "try later"};
        if (mode == "partial") {
            response->mutable_partial_success()->set_rejected_data_points(4);
            response->mutable_partial_success()->set_error_message(
                "feature_enabled is not accepted");
        }
        if (mode == "silent") {
            while (!context->IsCancelled()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return {grpc::StatusCode::CANCELLED, "nobody waits"};
        }
        return grpc::Status::OK;
    }

    grpc::Status Export(grpc::ServerContext* context,
                        const otlp::ExportMetricsServiceRequest* request,
                        otlp::ExportMetricsServiceResponse* response) override {
        const int number = ++calls;
        if (number == 1) call_start = std::chrono::steady_clock::now();
        print_line("Export: " + std::to_string(request->ByteSizeLong()) + " bytes, " +
                   "earlier attempts " + header(*context, "grpc-previous-rpc-attempts") +
                   ", x-lab-key " + header(*context, "x-lab-key"));
        grpc::Status status = answer(number, context, response);
        print_line("returns " + status_text(status));
        fflush(stdout);
        return status;
    }

    const std::string mode;
    std::atomic<int> calls{0};
};

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    collector service(argv[2]);
    grpc::ServerBuilder builder;
    builder.AddListeningPort(argv[1], grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (!server) return 1;
    server->Wait();
}
```

</details>

<details>
<summary>Code (otlp_build.sh)</summary>

```bash
#!/bin/bash
# Builds otlp_collector and otlp_report from the product's sources (code/, the folder next to
# the note), opentelemetry-cpp (./otel) and gRPC (./gr). stream_log.h: section 4.
#   bash otlp_build.sh
set -e
optel=code/mdd/mdd-drive-optel-cpp
telemetry=code/mdd/mdd-drive-backend/telemetry
export PKG_CONFIG_PATH=gr/lib/pkgconfig:otel/lib/pkgconfig
# The generated OTLP classes are in no .pc file that the exporters name, so they are added.
libs="$(pkg-config --libs opentelemetry_exporter_otlp_grpc_metrics \
            opentelemetry_exporter_otlp_http_metric opentelemetry_metrics) \
      -lopentelemetry_proto_grpc -lopentelemetry_proto \
      $(pkg-config --static --libs grpc++ protobuf)"
# Without the empty OPENTELEMETRY_PROTO_API the generated headers do not compile. The product
# is built with OPSWAT_OPTEL_GRPC_ENABLED; without it only OTLP over HTTP is left.
compile="g++ -std=c++17 -O2 -DNDEBUG -Wall -DOPENTELEMETRY_PROTO_API= -DOPSWAT_OPTEL_GRPC_ENABLED
         -I $optel/include -I $telemetry -isystem gr/include -isystem otel/include"
$compile otlp_collector.cpp $libs -o otlp_collector
$compile otlp_report.cpp $optel/src/Services/GaugeReport.cpp $telemetry/CollectorEndpoint.cpp \
    $libs -o otlp_report
```

</details>

<details>
<summary>Code (otlp_case.sh)</summary>

```bash
#!/bin/bash
# One run of one case on the office network: otlp_report on the laptop, the collector on web.
#   unshare --user --map-root-user --net --mount bash otlp_case.sh NAME MODE COUNT MS
# MODE is a mode of otlp_collector, or refused (nobody listens on the port), back_N (nobody
# listens, the accepting collector starts N seconds after otlp_report) or dropped (the ISP
# drops every packet to the port). COUNT reports are sent, the capture takes MS ms.
# Variables OTEL_* of the caller reach the exporter. Files in otlp_logs/: NAME.report (result
# and log of the exporter), NAME.trace (gRPC's trace), NAME.collector, NAME.pcap.
. ./office.sh
. ./grpclab.sh
name=otlp_logs/$1 mode=$2 count=$3 ms=$4
export OTEL_EXPORTER_OTLP_ENDPOINT=${OTEL_EXPORTER_OTLP_ENDPOINT:-http://198.51.100.10:4317}
case $mode in
    refused | back_*) ;;
    dropped)
        ip netns exec isp nft -f - <<'NFT'
table ip lab { chain c { type filter hook forward priority 0; tcp dport 4317 drop; }; }
NFT
        ;;
    *) serve $name.collector 4317 ./otlp_collector 0.0.0.0:4317 $mode ;;
esac
record $ms $name.pcap
GRPC_TRACE=retry,pick_first,subchannel GRPC_VERBOSITY=debug \
    on_laptop ./otlp_report $count > $name.report 2> $name.trace &
report=$!
if [[ $mode == back_* ]]; then
    sleep ${mode#back_}
    serve $name.collector 4317 ./otlp_collector 0.0.0.0:4317 accept
fi
wait $report $capture
if [ -n "${server:-}" ]; then stop_server; fi
```

</details>

<details>
<summary>Code (otlp_wire.py)</summary>

```python
# The first connection of a capture, from SYN to the last ACK: every segment with its TCP
# flags and HTTP/2 frames, all fields of the request, the first bytes of every message.
#   python3 otlp_wire.py FILE.pcap       needs h2grpc.py
import sys
import textwrap
import h2grpc

def details(f):                               # more lines for some frames
    if f.name == 'HEADERS':
        return ['%s: %s' % (name, h2grpc.quote(value)) for name, value in f.fields]
    if f.name == 'DATA':
        words = ['prefix ' + f.content[:5].hex(' ')]
        if f.content[5:]:
            words.append('message ' + f.content[5:17].hex(' ') + ' ...')
        return [', '.join(words)]
    if f.name == 'SETTINGS':
        return textwrap.wrap(f.text, 86)
    return []

segments = [s for s in h2grpc.read_pcap(sys.argv[1]) if s.conn == 1]
print('%6s  %-6s  %s' % ('ms', 'from', 'segment and frames'))
for s in segments:
    left = '%6.1f  %-6s  ' % (s.ms, h2grpc.NAMES[s.src])
    print(left + h2grpc.tcp_text(s))
    for f in s.frames:
        text = f.name
        if f.type is not None:
            text += '[%d] %d' % (f.sid, f.length)
            if f.type < 2 and f.flags & 1:
                text += ' END_STREAM'
            if f.type in (4, 6) and f.flags & 1:
                text += ' ACK'
            if f.type in (7, 8):
                text += ' ' + f.text
        print((' ' * len(left) + '  ' + text).rstrip())
        for line in details(f):
            print(' ' * len(left) + '      ' + line)
print('%d connections in this capture, segments of the first: %d' % (
    len({s.conn for s in h2grpc.read_pcap(sys.argv[1])}), len(segments)))
```

</details>

<details>
<summary>Code (otlp_wire.sh)</summary>

```bash
#!/bin/bash
# The accepted report on the wire. Five runs, each with two reports from one process.
#   bash otlp_wire.sh
mkdir -p otlp_logs
for run in 1 2 3 4 5; do
    OTEL_EXPORTER_OTLP_HEADERS=x-lab-key=abc%20123 \
        unshare --user --map-root-user --net --mount bash otlp_case.sh wire_$run accept 2 1500
done
head -2 otlp_logs/wire_1.collector
python3 otlp_wire.py otlp_logs/wire_1.pcap
echo
for report in 1 2; do
    grep -h "^report $report" otlp_logs/wire_?.report | awk '{ print $6 }' | sort -n |
        awk -v n=$report '{ t[NR] = $1; all = all " " $1 }
            END { print "report " n ", blocked in s:" all "   median " t[(NR + 1) / 2] }'
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash otlp_build.sh
bash otlp_wire.sh
# ->     0.0 ms  Export: 2069 bytes, earlier attempts -, x-lab-key abc 123
# ->     0.1 ms  returns OK
# ->     ms  from    segment and frames
# ->    0.0  laptop  SYN
# ->   20.1  web     SYN ACK
# ->   20.1  laptop  ACK
# ->   20.7  laptop  82 bytes
# ->                   preface
# ->                   SETTINGS[0] 36
# ->                       ENABLE_PUSH=0 MAX_CONCURRENT_STREAMS=0 INITIAL_WINDOW_SIZE=4194304
# ->                       MAX_FRAME_SIZE=4194304 MAX_HEADER_LIST_SIZE=16384 GRPC_ALLOW_TRUE_BINARY_METADATA=1
# ->                   WINDOW_UPDATE[0] 4 +4128769
# ->   40.8  web     ACK
# ->   42.1  web     46 bytes
# ->                   SETTINGS[0] 24
# ->                       INITIAL_WINDOW_SIZE=4194304 MAX_FRAME_SIZE=4194304 MAX_HEADER_LIST_SIZE=16384
# ->                       GRPC_ALLOW_TRUE_BINARY_METADATA=1
# ->                   WINDOW_UPDATE[0] 4 +4128769
# ->   42.1  laptop  ACK
# ->   42.2  laptop  9 bytes
# ->                   SETTINGS[0] 0 ACK
# ->   42.4  web     9 bytes
# ->                   SETTINGS[0] 0 ACK
# ->   43.1  laptop  1448 bytes
# ->                   HEADERS[1] 321
# ->                       :path: /opentelemetry.proto.collector.metrics.v1.MetricsService/Export
# ->                       :authority: 198.51.100.10:4317
# ->                       :method: POST
# ->                       :scheme: http
# ->                       content-type: application/grpc
# ->                       te: trailers
# ->                       grpc-accept-encoding: "identity, deflate, gzip"
# ->                       grpc-timeout: 9960m
# ->                       user-agent: "OTel-OTLP-Exporter-Cpp/1.30.0 grpc-c++/1.86.1 grpc-c/59.0.0 (linux; chttp2)"
# ->                       x-lab-key: "abc 123"
# ->                   WINDOW_UPDATE[1] 4 +5
# ->                   DATA[1] 2074 END_STREAM
# ->                       prefix 00 00 00 08 15, message 0a 92 10 0a be 03 0a 21 0a 15 74 65 ...
# ->   43.1  laptop  991 bytes
# ->                   WINDOW_UPDATE[0] 4 +5
# ->   63.2  web     ACK
# ->   63.9  web     17 bytes
# ->                   PING[0] 8
# ->   64.0  laptop  17 bytes
# ->                   PING[0] 8 ACK
# ->   64.3  web     138 bytes
# ->                   HEADERS[1] 78
# ->                       :status: 200
# ->                       content-type: application/grpc
# ->                       grpc-accept-encoding: "identity, deflate, gzip"
# ->                   DATA[1] 5
# ->                       prefix 00 00 00 00 00
# ->                   HEADERS[1] 15 END_STREAM
# ->                       grpc-status: 0
# ->                   WINDOW_UPDATE[0] 4 +2074
# ->   64.9  laptop  17 bytes
# ->                   PING[0] 8
# ->   65.4  laptop  FIN ACK
# ->   85.0  web     ACK
# ->   85.0  web     17 bytes
# ->                   PING[0] 8 ACK
# ->   85.1  laptop  RST
# ->   85.9  web     FIN ACK
# ->   85.9  laptop  RST
# -> 2 connections in this capture, segments of the first: 22
# ->
# -> report 1, blocked in s: 0.064 0.064 0.068 0.070 0.072   median 0.068
# -> report 2, blocked in s: 0.062 0.063 0.063 0.064 0.066   median 0.063
```

</details>

Bốn field của request nói về ứng dụng này:

<div align="center">

| Field | Giá trị | Nguồn của giá trị |
|:---|:---|:---|
| `:path` | `/opentelemetry.proto.collector.metrics.v1.MetricsService/Export` | Package, service và method trong file `.proto` của OTLP ([metrics_service.proto dòng 30-32](https://github.com/open-telemetry/opentelemetry-proto/blob/v1.11.0/opentelemetry/proto/collector/metrics/v1/metrics_service.proto#L30-L32)) |
| `grpc-timeout` | `9960m` | Deadline 10 giây trừ 43 ms đã dùng để nối, làm tròn lên bội của 10 ms (mục 6.1) |
| `user-agent` | `OTel-OTLP-Exporter-Cpp/1.30.0 grpc-c++/1.86.1 ...` | Exporter ghi tên của nó trước tên của gRPC |
| `x-lab-key` | `abc 123` | Biến `OTEL_EXPORTER_OTLP_HEADERS`, sau khi giải mã `%20` ([otlp_grpc_client.cc dòng 468-471](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/exporters/otlp/src/otlp_grpc_client.cc#L468-L471)) |

</div>

- **Request chiếm hai segment.** Tiền tố `00 00 00 08 15` nói message không nén và dài `0x815`, tức 2069 byte.
- **Response chỉ là năm byte 0**, tiền tố của một message dài 0 byte. Khi nhận mọi điểm đo (data point) của báo cáo, collector phải để trống field duy nhất của response ([specification.md dòng 220-221](https://github.com/open-telemetry/opentelemetry-proto/blob/v1.11.0/docs/specification.md?plain=1#L220-L221)), nên message rỗng nghĩa là collector đã nhận hết.
- **Các PING đo băng thông** (mục 4.2), không phải keepalive.
- **Báo cáo thứ hai mở kết nối mới.** `Send()` tạo một exporter mới mỗi lần, và channel cũ bị hủy cùng exporter cũ. Client gửi FIN ngay sau response. Các gói mà collector gửi sau đó gặp socket đã đóng, nên kernel trả RST.

Mở kết nối mới cho mỗi báo cáo tốn 40 ms, và thêm một round trip cho TLS handshake khi địa chỉ là `https://` (mục 7.2). Báo cáo chỉ đi sau mỗi lần quét, nên thời gian này không đáng kể.

### 8.2. Các cách kết thúc

MDD chỉ thấy `true` hay `false`. Thời gian chờ và log của thư viện mới cho biết điều gì đã xảy ra. Lab dưới đây đi qua tám ca, mỗi ca chạy 5 hay 12 lần:

<details>
<summary>Code (otlp_all.sh)</summary>

```bash
#!/bin/bash
# Many runs of otlp_case.sh, twelve at a time, each in its own network. Without an argument:
# the cases of the report. until: the collector answers UNAVAILABLE for the first 6 to 10
# seconds. back: the port is closed for the first 2 to 8 seconds. The two others change only
# variables of the environment.
#   bash otlp_all.sh [until|back|knobs|scheme]
mkdir -p otlp_logs
unset ${!OTEL_*}

start() {                                     # NAME MODE RUNS [VARIABLE=VALUE...]
    local name=$1 mode=$2 runs=$3 run
    shift 3
    for run in $(seq $runs); do
        while [ $(jobs -rp | wc -l) -ge 12 ]; do wait -n; done
        env "$@" unshare --user --map-root-user --net --mount \
            bash otlp_case.sh ${name}_$run $mode 1 11500 &
    done
}

case ${1:-cases} in
    cases)
        start accept accept 5
        start partial partial 5
        start invalid invalid 5
        start restart restart 12
        start down down 12
        start refused refused 12
        start silent silent 5
        start dropped dropped 5
        ;;
    until)
        for seconds in 6 8 10; do start until_$seconds until_$seconds 12; done
        ;;
    back)
        for seconds in 2 4 5 6 8; do start back_$seconds back_$seconds 12; done
        ;;
    knobs)
        start timeout_3 silent 5 OTEL_EXPORTER_OTLP_TIMEOUT=3
        start timeout_3s silent 5 OTEL_EXPORTER_OTLP_TIMEOUT=3s
        start timeout_3s_down down 5 OTEL_EXPORTER_OTLP_TIMEOUT=3s
        start reader_3000 silent 5 OTEL_METRIC_EXPORT_TIMEOUT=3000
        start attempts_0 down 5 OTEL_CPP_EXPORTER_OTLP_RETRY_MAX_ATTEMPTS=0
        start attempts_2 down 5 OTEL_CPP_EXPORTER_OTLP_RETRY_MAX_ATTEMPTS=2
        start attempts_9 down 5 OTEL_CPP_EXPORTER_OTLP_RETRY_MAX_ATTEMPTS=9
        start attempts_1 down 5 OTEL_CPP_EXPORTER_OTLP_RETRY_MAX_ATTEMPTS=1
        start attempts_1_accept accept 5 OTEL_CPP_EXPORTER_OTLP_RETRY_MAX_ATTEMPTS=1
        ;;
    scheme)
        address=198.51.100.10:4317
        start scheme_http accept 5 OTEL_EXPORTER_OTLP_ENDPOINT=http://$address
        start scheme_https accept 5 OTEL_EXPORTER_OTLP_ENDPOINT=https://$address
        start scheme_bare accept 5 OTEL_EXPORTER_OTLP_ENDPOINT=$address
        start scheme_insecure accept 5 OTEL_EXPORTER_OTLP_ENDPOINT=$address \
            OTEL_EXPORTER_OTLP_INSECURE=true
        ;;
esac
wait
```

</details>

<details>
<summary>Code (otlp_table.py)</summary>

```python
# Reads the files of otlp_all.sh and prints tables. Needs h2grpc.py.
#   python3 otlp_table.py cases NAME...      one row per case: result, blocked time (median and
#                                            min-max), calls seen by the collector, attempts of
#                                            the client, SYNs, the run with the median time;
#                                            then what the libraries logged
#                                            "5 of 12" are accepted when runs differ
#   python3 otlp_table.py attempts NAME...   one row per run: start of every attempt and SYN
#   python3 otlp_table.py pauses NAME...     one row per run: pauses, each divided by its
#                                            nominal value, and their sum
#   python3 otlp_table.py answered NAME...   one row per run: first SYN that gets a SYN ACK,
#                                            last attempt, result
#   python3 otlp_table.py packets NAME...    one row per case: IPv4 packets in the capture, first
#                                            bytes that each side sends
# All times are in s from the moment when the program starts to send the report.
import collections
import glob
import re
import statistics
import struct
import sys
import textwrap
import h2grpc

NOMINAL = [1.0, 1.5, 2.25, 3.375]             # 1 s x 1.5^n, below the maximum of 5 s

def trace_time(line):                         # "I0000 00:00:1798178101.082847 ..." -> s
    return float(re.match(r'\w+ [\d:]*:(\d+\.\d+)', line)[1])

class run:
    def __init__(self, name):
        report = open('otlp_logs/%s.report' % name).read()
        result = re.search(r'accepted (\w+), blocked ([\d.]+) s', report)
        self.name, self.accepted, self.blocked = name, result[1], float(result[2])
        trace = open('otlp_logs/%s.trace' % name, errors='replace').read().splitlines()
        self.start = float(next(l for l in trace if l.startswith('send starts')).split()[-1])
        self.attempts = [trace_time(l) - self.start for l in trace if ': created attempt' in l]
        self.log = [l for l in trace if l.startswith(('[Error]', '[Warning]', 'E0000'))]
        self.segments = h2grpc.read_pcap('otlp_logs/%s.pcap' % name)
        self.syns = [s.ns / 1e9 - self.start for s in self.segments
                     if s.flags & 2 and h2grpc.NAMES[s.src] == 'laptop']
        self.pauses = [int(m[1]) / 1000 for m in
                       (re.search(r'retrying failed call in (\d+) ms', l) for l in trace) if m]
        try:
            self.seen = open('otlp_logs/%s.collector' % name).read().count('Export:')
        except FileNotFoundError:             # no collector in this case
            self.seen = None

def runs(name):
    count = len(glob.glob('otlp_logs/%s_[0-9]*.report' % name))
    return [run('%s_%d' % (name, i)) for i in range(1, count + 1)]

def values(numbers):                          # "5" or "4-6", "-" without a collector
    numbers = sorted({-1 if n is None else n for n in numbers})
    return '-' if numbers == [-1] else '-'.join(str(n) for n in dict.fromkeys(
        (numbers[0], numbers[-1])))

def accepted(all_runs):                       # "yes", "no" or "5 of 12"
    count = [r.accepted for r in all_runs].count('yes')
    if 0 < count < len(all_runs):
        return '%d of %d' % (count, len(all_runs))
    return all_runs[0].accepted

def log_text(line):                           # -> source position, message
    m = re.match(r'E0000 \S+ +\d+ (\S+)\] (.*)', line)
    if m:
        return 'gRPC, ' + m[1], m[2]
    m = re.match(r'\[\w+\] File: (\S+) (?:\[OTLP METRIC GRPC Exporter\] )?(.*)', line)
    return m[1], m[2]

def cases(names):
    print('%-17s %4s  %-8s  %7s  %-13s  %9s  %8s  %4s  %s' % (
        'case', 'runs', 'accepted', 'blocked', 'min-max', 'collector', 'attempts', 'SYNs',
        'typical run'))
    logs = []
    for name in names:
        all_runs = runs(name)
        times = [r.blocked for r in all_runs]
        print('%-17s %4d  %-8s  %7.3f  %-13s  %9s  %8s  %4s  %s' % (
            name, len(times), accepted(all_runs),
            statistics.median(times), '%.3f-%.3f' % (min(times), max(times)),
            values(r.seen for r in all_runs), values(len(r.attempts) for r in all_runs),
            values(len(r.syns) for r in all_runs),
            statistics.median_low((r.blocked, r.name) for r in all_runs)[1]))
        lines = collections.Counter(log_text(l) for r in all_runs for l in dict.fromkeys(r.log))
        logs += [(name, count, text) for text, count in lines.items()]
    print()
    for name, count, (place, message) in logs:
        print('%-17s %2d x  %s' % (name, count, place))
        for line in textwrap.wrap(message, 84):
            print(' ' * 24 + line)

def attempts(names):
    for name in names:
        for r in runs(name):
            print('%-18s blocked %6.3f  attempts %s  SYNs %s' % (
                r.name, r.blocked, ' '.join('%.3f' % t for t in r.attempts),
                ' '.join('%.3f' % t for t in r.syns)))

def pauses(names):
    for name in names:
        print('%-12s %-31s  %-23s  %6s  %7s' % (
            'run', 'pauses in s', 'divided by the nominal', 'sum', 'blocked'))
        ratios = []
        all_runs = runs(name)
        for r in all_runs:
            row = [p / n for p, n in zip(r.pauses, NOMINAL)]
            ratios += row
            print('%-12s %-31s  %-23s  %6.3f  %7.3f' % (
                r.name, ' '.join('%7.3f' % p for p in r.pauses),
                ' '.join('%5.2f' % x for x in row), sum(r.pauses), r.blocked))
        sums = [sum(r.pauses) for r in all_runs]
        rest = [r.blocked - sum(r.pauses) for r in all_runs]
        print('%d pauses, divided by the nominal value: %.3f to %.3f' % (
            len(ratios), min(ratios), max(ratios)))
        print('sum: %.3f to %.3f s, median %.3f; possible: %.3f to %.3f' % (
            min(sums), max(sums), statistics.median(sums), 0.8 * sum(NOMINAL),
            1.2 * sum(NOMINAL)))
        print('blocked minus sum: %.3f to %.3f s' % (min(rest), max(rest)))

def answered(names):
    print('%-10s %13s  %12s  %s' % ('run', 'answered SYN', 'last attempt', 'accepted'))
    for name in names:
        for r in runs(name):
            ports = {s.dport for s in r.segments
                     if s.flags & 2 and h2grpc.NAMES[s.src] == 'web'}
            syn = [s.ns / 1e9 - r.start for s in r.segments
                   if s.flags & 2 and s.sport in ports]
            print('%-10s %13s  %12.3f  %s' % (
                r.name, '%.3f' % syn[0] if syn else '-', r.attempts[-1], r.accepted))

def ipv4_packets(name):                       # TCP or not
    raw = open('otlp_logs/%s.pcap' % name, 'rb').read()
    p = 24
    count = 0
    while p < len(raw):
        count += raw[p + 28:p + 30] == b'\x08\x00'
        p += 16 + struct.unpack_from('<I', raw, p + 8)[0]
    return count

def first_bytes(r, sender):
    sent = [s.payload for s in r.segments if s.payload and h2grpc.NAMES[s.src] == sender]
    return sent[0][:9].hex(' ') if sent else '-'

def packets(names):
    print('%-17s %4s  %5s  %-26s  %s' % (
        'case', 'runs', 'IPv4', 'laptop sends first', 'web sends first'))
    for name in names:
        all_runs = runs(name)
        print('%-17s %4d  %5s  %-26s  %s' % (
            name, len(all_runs), values(ipv4_packets(r.name) for r in all_runs),
            ' / '.join(sorted({first_bytes(r, 'laptop') for r in all_runs})),
            ' / '.join(sorted({first_bytes(r, 'web') for r in all_runs}))))

{'cases': cases, 'attempts': attempts, 'pauses': pauses,
 'answered': answered, 'packets': packets}[sys.argv[1]](sys.argv[2:])
```

</details>

<details>
<summary>Output</summary>

```bash
bash otlp_all.sh
python3 otlp_table.py cases accept partial invalid restart down refused silent dropped
# -> case              runs  accepted  blocked  min-max        collector  attempts  SYNs  typical run
# -> accept               5  yes         0.065  0.064-0.072            1         1     1  accept_4
# -> partial              5  yes         0.066  0.065-0.068            1         1     1  partial_1
# -> invalid              5  no          0.065  0.065-0.069            1         1     1  invalid_5
# -> restart             12  yes         2.690  2.495-2.913            3         3     1  restart_10
# -> down                12  no          8.022  7.544-9.033            5         5     1  down_1
# -> refused             12  no          7.997  7.240-9.097            -         5   4-5  refused_3
# -> silent               5  no         10.004  10.003-10.005          1         1     1  silent_2
# -> dropped              5  no         10.004  10.003-10.006          -         1     7  dropped_3
# ->
# -> partial            5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:204
# ->                         Export partial success: 4 data point(s) rejected: "feature_enabled is not accepted"
# -> invalid            5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: bad report
# -> down              12 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: try later
# -> refused           12 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: failed to connect to all addresses; last error: UNKNOWN:
# ->                         ipv4:198.51.100.10:4317: Failed to connect to remote host: Connection refused
# -> silent             5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: Deadline Exceeded
# -> dropped            5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: Deadline Exceeded
```

</details>

Hình dưới đây vẽ một lần chạy của mỗi ca, từ lúc `Send()` bắt đầu tới lúc `SendOnce()` trả về:

<p align="center">
  <img src="images/otlp_cases.svg" alt="Thời gian một báo cáo giữ worker trong tám ca: khoảng 0.07 giây khi collector trả lời dứt khoát, 2.7 giây khi lần gọi thứ ba thành công, 8 giây khi cả năm lần gọi đều hỏng, và 10 giây khi không có câu trả lời">
</p>

<div align="center">

| Collector | `SendOnce()` trả về | Worker bị giữ | Số lần gọi |
|:---|:---|:---|:---|
| Nhận báo cáo | `true` | 0.065 giây | 1 |
| Từ chối 4 điểm đo | `true` | 0.066 giây | 1 |
| Trả `INVALID_ARGUMENT` | `false` | 0.065 giây | 1 |
| Trả `UNAVAILABLE` hai lần, rồi nhận | `true` | 2.5 tới 2.9 giây | 3 |
| Trả `UNAVAILABLE` mọi lần | `false` | 7.5 tới 9.0 giây | 5 |
| Không có process nào nghe ở port | `false` | 7.2 tới 9.1 giây | 5, không lần nào tới nơi |
| Nhận request, không trả lời | `false` | 10.0 giây | 1 |
| Mọi gói bị bỏ trên đường | `false` | 10.0 giây | 1, không tới nơi |

</div>

- **Collector trả lời dứt khoát thì worker rảnh sau ba round trip.** `INVALID_ARGUMENT` không có trong danh sách được gọi lại, vì gửi lại đúng request đó thì vẫn hỏng.
- **Bị từ chối một phần cũng là `true`.** Status của lời gọi là `OK`, và số điểm đo bị từ chối nằm trong field `partial_success` của response. Đặc tả OTLP cấm gửi lại trong ca này ([specification.md dòng 250-251](https://github.com/open-telemetry/opentelemetry-proto/blob/v1.11.0/docs/specification.md?plain=1#L250-L251)). Thư viện chỉ ghi một dòng log ([otlp_grpc_metric_exporter.cc dòng 199-208](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc#L199-L208)).
- **`UNAVAILABLE` thì được gọi lại**, tối đa năm lần.
- **Không có câu trả lời thì lời gọi chờ hết deadline**, và không được gọi lại (mục 8.5).

Dòng log `Export() failed:` chỉ in câu mô tả của status, không in tên mã ([otlp_grpc_metric_exporter.cc dòng 211-215](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc#L211-L215)). `bad report` và `try later` là câu của collector. Hai câu còn lại là của gRPC ở phía client.

Báo cáo của lần quét sau chờ trong hàng đợi, lâu nhất khoảng 10 giây cho mỗi báo cáo đứng trước nó. Việc quét thì không chờ.

### 8.3. Retry trong deadline

Khi collector luôn trả `UNAVAILABLE`, phần lớn 8 giây là thời gian nghỉ giữa năm lần gọi. Khoảng nghỉ thứ $k$, tính bằng giây từ lúc lần gọi trước hỏng, là:

$$
b_k = r_k \cdot \min(1.5^{\,k-1},\ 5), \quad 0.8 \le r_k \le 1.2
$$

Trong đó $r_k$ là số ngẫu nhiên ([A6-client-retries.md dòng 113](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/A6-client-retries.md?plain=1#L113), [backoff.cc dòng 30-38](https://github.com/grpc/grpc/blob/v1.86.1/src/core/util/backoff.cc#L30-L38), [retry_filter.h dòng 59](https://github.com/grpc/grpc/blob/v1.86.1/src/core/client_channel/retry_filter.h#L59)). Khi mọi $r_k$ bằng 1, bốn khoảng nghỉ dài 1, 1.5, 2.25 và 3.375 giây, tổng cộng 8.125 giây. Vì vậy tổng thật nằm giữa 6.5 và 9.75 giây. Chương trình dưới đây in các lần gọi và khoảng nghỉ của 12 lần chạy, rồi mọi sự kiện của một lần chạy trong ba cột: lời gọi, channel và dây mạng:

<details>
<summary>Code</summary>

```python
# The run with the median blocked time of one case of otlp_all.sh, as one timeline with three
# columns: the call and its attempts, the state of the channel (both from gRPC's trace), the
# segments on the wire (from the capture).
#   python3 otlp_clocks.py CASE          needs h2grpc.py
# Times are in s from the moment when the program starts to send the report.
import glob
import re
import statistics
import sys
import h2grpc

CALL = [(r': created attempt', 'attempt starts'),
        (r'call finished, status=(\w+)', 'attempt ends, %s'),
        (r'retrying failed call in (\d+) ms', 'next attempt in %s ms'),
        (r'(exceeded \d+ retry attempts)', '%s')]
CHANNEL = [(r'reporting connectivity state (\w+)', '%s'),
           (r'(backing off for \d+ ms)', '%s')]
SHOWN = ('grpc-timeout', 'grpc-previous-rpc-attempts', 'grpc-status')

def match(rules, text):                       # the first rule that fits -> its words, or None
    for pattern, words in rules:
        m = re.search(pattern, text)
        if m:
            return words % m.groups()

def wire_text(s):                             # SYN, FIN, RST and the frames of the call
    words = [flag for bit, flag in ((2, 'SYN'), (1, 'FIN'), (4, 'RST')) if s.flags & bit]
    for f in s.frames:
        if f.name == 'HEADERS':
            words.append('HEADERS[%d]' % f.sid)
            words += ['%s=%s' % (n.replace('grpc-', ''), v) for n, v in f.fields if n in SHOWN]
    return ' '.join(words)

def blocked(report):
    return float(re.search(r'blocked ([\d.]+)', open(report).read())[1])

reports = glob.glob('otlp_logs/%s_[0-9]*.report' % sys.argv[1])
name = statistics.median_low((blocked(r), r) for r in reports)[1][:-len('.report')]
events = []                                   # (Unix time, column, text)
for line in open(name + '.trace', errors='replace'):
    m = re.match(r'I0000 [\d:]*:(\d+\.\d+) +\d+ (\w+)\.cc:\d+\] (.*)', line)
    if line.startswith('send starts'):
        start = float(line.split()[-1])
    elif line.startswith('send returns'):
        events.append((float(line.split()[-1]), 0, 'send() returns'))
    elif m and m[2].startswith('retry_filter') and match(CALL, m[3]):
        events.append((float(m[1]), 0, match(CALL, m[3])))
    elif m and m[2] == 'subchannel' and match(CHANNEL, m[3]):
        events.append((float(m[1]), 1, match(CHANNEL, m[3])))
for s in h2grpc.read_pcap(name + '.pcap'):
    if wire_text(s):
        events.append((s.ns / 1e9, 2, h2grpc.NAMES[s.src] + ' ' + wire_text(s)))

print('run ' + name.split('/')[1])
print('%6s  %-25s  %-18s  %s' % ('s', 'call', 'channel', 'wire'))
for when, column, text in sorted(events):
    cells = [''] * 3
    cells[column] = text
    print(('%6.3f  %-25s  %-18s  %s' % (when - start, *cells)).rstrip())
```

</details>

<details>
<summary>Output</summary>

```bash
python3 otlp_table.py attempts down
# -> down_1             blocked  8.022  attempts 0.002 1.072 2.322 5.038 7.996  SYNs 0.002
# -> down_2             blocked  7.819  attempts 0.003 1.149 2.911 4.969 7.796  SYNs 0.003
# -> down_3             blocked  7.758  attempts 0.002 1.230 2.529 4.477 7.733  SYNs 0.002
# -> down_4             blocked  7.825  attempts 0.002 0.912 2.633 4.990 7.803  SYNs 0.002
# -> down_5             blocked  7.544  attempts 0.002 0.935 2.505 4.628 7.522  SYNs 0.002
# -> down_6             blocked  8.786  attempts 0.003 0.915 2.611 4.843 8.765  SYNs 0.003
# -> down_7             blocked  8.089  attempts 0.002 1.137 2.901 4.925 8.068  SYNs 0.002
# -> down_8             blocked  8.164  attempts 0.002 1.219 2.512 4.729 8.143  SYNs 0.002
# -> down_9             blocked  8.560  attempts 0.002 0.965 2.230 4.875 8.538  SYNs 0.002
# -> down_10            blocked  7.642  attempts 0.002 0.998 2.777 4.832 7.621  SYNs 0.002
# -> down_11            blocked  8.022  attempts 0.002 1.095 2.748 4.602 8.001  SYNs 0.002
# -> down_12            blocked  9.033  attempts 0.003 1.236 3.005 5.206 9.012  SYNs 0.003
python3 otlp_table.py pauses down
# -> run          pauses in s                      divided by the nominal      sum  blocked
# -> down_1         1.007   1.228   2.694   2.936   1.01  0.82  1.20  0.87   7.865    8.022
# -> down_2         1.082   1.739   2.036   2.805   1.08  1.16  0.90  0.83   7.662    7.819
# -> down_3         1.164   1.277   1.926   3.233   1.16  0.85  0.86  0.96   7.600    7.758
# -> down_4         0.847   1.699   2.335   2.790   0.85  1.13  1.04  0.83   7.671    7.825
# -> down_5         0.870   1.547   2.101   2.871   0.87  1.03  0.93  0.85   7.389    7.544
# -> down_6         0.850   1.674   2.210   3.899   0.85  1.12  0.98  1.16   8.633    8.786
# -> down_7         1.071   1.742   2.002   3.121   1.07  1.16  0.89  0.92   7.936    8.089
# -> down_8         1.154   1.271   2.194   3.392   1.15  0.85  0.98  1.01   8.011    8.164
# -> down_9         0.900   1.243   2.623   3.641   0.90  0.83  1.17  1.08   8.407    8.560
# -> down_10        0.931   1.756   2.034   2.767   0.93  1.17  0.90  0.82   7.488    7.642
# -> down_11        1.030   1.631   1.832   3.377   1.03  1.09  0.81  1.00   7.870    8.022
# -> down_12        1.170   1.747   2.179   3.784   1.17  1.16  0.97  1.12   8.880    9.033
# -> 48 pauses, divided by the nominal value: 0.814 to 1.197
# -> sum: 7.389 to 8.880 s, median 7.867; possible: 6.500 to 9.750
# -> blocked minus sum: 0.152 to 0.158 s
python3 otlp_clocks.py down
# -> run down_1
# ->      s  call                       channel             wire
# ->  0.002                             CONNECTING
# ->  0.002  attempt starts
# ->  0.002                                                 laptop SYN
# ->  0.023                                                 web SYN
# ->  0.043                             READY
# ->  0.043                                                 laptop HEADERS[1] timeout=9960m
# ->  0.064                                                 web HEADERS[1] status=14
# ->  0.064  attempt ends, UNAVAILABLE
# ->  0.064  next attempt in 1007 ms
# ->  1.072  attempt starts
# ->  1.072                                                 laptop HEADERS[3] timeout=8940m previous-rpc-attempts=1
# ->  1.092                                                 web HEADERS[3] status=14
# ->  1.093  attempt ends, UNAVAILABLE
# ->  1.093  next attempt in 1228 ms
# ->  2.322  attempt starts
# ->  2.322                                                 laptop HEADERS[5] timeout=7690m previous-rpc-attempts=2
# ->  2.343                                                 web HEADERS[5] status=14
# ->  2.343  attempt ends, UNAVAILABLE
# ->  2.343  next attempt in 2694 ms
# ->  5.038  attempt starts
# ->  5.038                                                 laptop HEADERS[7] timeout=4970m previous-rpc-attempts=3
# ->  5.059                                                 web HEADERS[7] status=14
# ->  5.059  attempt ends, UNAVAILABLE
# ->  5.059  next attempt in 2936 ms
# ->  7.996  attempt starts
# ->  7.998                                                 laptop HEADERS[9] timeout=2010m previous-rpc-attempts=4
# ->  8.021                                                 web HEADERS[9] status=14
# ->  8.021  attempt ends, UNAVAILABLE
# ->  8.021  exceeded 5 retry attempts
# ->  8.022  send() returns
# ->  8.023                                                 laptop FIN
# ->  8.043                                                 web FIN
```

</details>

- **Cả 48 khoảng nghỉ đều nằm trong khoảng cho phép.** Chúng dài từ 0.81 tới 1.20 lần giá trị danh nghĩa. Tổng của bốn khoảng nằm giữa 7.4 và 8.9 giây.
- **Năm lần gọi vừa trong deadline.** Ngoài các khoảng nghỉ chỉ còn bảy round trip, khoảng 0.16 giây: hai để mở kết nối, và một cho mỗi lần gọi. Trường hợp dài nhất là 9.75 + 0.16 = 9.91 giây, vẫn dưới 10 giây. Khi RTT trên 35 ms, 9.75 giây nghỉ và bảy round trip có thể vượt 10 giây. Lời gọi lúc đó kết thúc bằng `Deadline Exceeded` thay cho câu của collector.
- **Mỗi lần gọi là một stream mới** trên cùng kết nối, nên số stream là 1, 3, 5, 7 và 9. `grpc-timeout` giảm từ `9960m` xuống `2010m`, vì deadline tính chung cho mọi lần gọi ([A6-client-retries.md dòng 101](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/A6-client-retries.md?plain=1#L101)).
- **Collector biết đây là lần gọi lại.** Từ lần thứ hai, field `grpc-previous-rpc-attempts` cho biết đã có mấy lần gọi trước đó ([A6-client-retries.md dòng 316](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/A6-client-retries.md?plain=1#L316)).

Lần gọi thứ năm bắt đầu sớm nhất ở giây 6.6: 6.5 giây nghỉ, hai round trip để mở kết nối, và bốn cho bốn lần gọi trước. Nó bắt đầu muộn nhất ở giây 9.9, vì tổng dài nhất của các khoảng nghỉ là 9.75 giây. Lab dưới đây cho collector trả `UNAVAILABLE` trong 6, 8 và 10 giây đầu rồi mới nhận, mỗi ca 12 lần chạy:

<details>
<summary>Output</summary>

```bash
bash otlp_all.sh until
python3 otlp_table.py cases until_6 until_8 until_10
# -> case              runs  accepted  blocked  min-max        collector  attempts  SYNs  typical run
# -> until_6             12  yes         7.962  7.638-9.659            5         5     1  until_6_7
# -> until_8             12  9 of 12     8.319  7.390-9.217            5         5     1  until_8_7
# -> until_10            12  no          8.127  7.043-8.879            5         5     1  until_10_11
# ->
# -> until_8            3 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: try later
# -> until_10          12 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: try later
python3 otlp_table.py answered until_8
# -> run         answered SYN  last attempt  accepted
# -> until_8_1          0.002         8.494  yes
# -> until_8_2          0.002         8.309  yes
# -> until_8_3          0.002         7.441  no
# -> until_8_4          0.004         7.368  no
# -> until_8_5          0.003         8.829  yes
# -> until_8_6          0.002         8.923  yes
# -> until_8_7          0.002         8.287  yes
# -> until_8_8          0.002         8.773  yes
# -> until_8_9          0.002         7.904  no
# -> until_8_10         0.002         8.098  yes
# -> until_8_11         0.002         9.195  yes
# -> until_8_12         0.002         8.209  yes
```

</details>

Ở ca 6 giây, báo cáo nào cũng tới nơi, vì lần gọi thứ năm luôn đến sau khi collector đã sẵn sàng. Ở ca 8 giây, ba báo cáo bị mất. Lần gọi thứ năm của chúng bắt đầu ở giây 7.4, 7.4 và 7.9, còn của chín báo cáo kia thì sau giây 8. Ở ca 10 giây, mọi báo cáo đều mất. Vì vậy một collector trả `UNAVAILABLE` trong lúc khởi động, và khởi động xong trước giây 6.6, thì không làm mất báo cáo nào.

### 8.4. Retry khi không nối được

Khi không process nào nghe ở port 4317, client nhận RST ngay sau 20 ms. Vậy mà `SendOnce()` chỉ trả về sau khoảng 8 giây:

<details>
<summary>Output</summary>

```bash
python3 otlp_table.py attempts refused
# -> refused_1          blocked  7.417  attempts 0.003 0.909 2.201 4.438 7.416  SYNs 0.003 1.031 2.569 4.870
# -> refused_2          blocked  8.671  attempts 0.002 1.069 2.399 4.894 8.670  SYNs 0.002 0.914 2.521 5.071 8.652
# -> refused_3          blocked  7.927  attempts 0.002 1.136 2.820 5.161 7.926  SYNs 0.002 1.063 2.844 5.576
# -> refused_4          blocked  7.626  attempts 0.002 0.905 2.108 4.703 7.625  SYNs 0.003 0.891 2.449 5.287
# -> refused_5          blocked  7.466  attempts 0.002 1.219 2.557 4.469 7.465  SYNs 0.002 1.195 2.891 5.530
# -> refused_6          blocked  9.097  attempts 0.003 1.087 2.823 5.209 9.096  SYNs 0.003 1.196 2.987 5.478
# -> refused_7          blocked  8.467  attempts 0.002 0.985 2.229 4.639 8.466  SYNs 0.002 0.978 2.813 5.730
# -> refused_8          blocked  7.240  attempts 0.006 1.037 2.380 4.345 7.239  SYNs 0.003 0.909 2.666 5.289
# -> refused_9          blocked  8.306  attempts 0.003 0.854 2.527 4.655 8.305  SYNs 0.003 1.083 2.675 5.114
# -> refused_10         blocked  8.066  attempts 0.004 1.081 2.558 5.119 8.065  SYNs 0.005 0.885 2.644 4.887
# -> refused_11         blocked  7.847  attempts 0.002 1.027 2.371 4.918 7.847  SYNs 0.003 1.042 2.620 4.800
# -> refused_12         blocked  8.686  attempts 0.002 0.850 2.193 4.851 8.686  SYNs 0.003 1.037 2.648 5.439
python3 otlp_clocks.py refused
# -> run refused_3
# ->      s  call                       channel             wire
# ->  0.002                             CONNECTING
# ->  0.002  attempt starts
# ->  0.002                                                 laptop SYN
# ->  0.022                                                 web RST
# ->  0.022                             backing off for 1039 ms
# ->  0.022                             TRANSIENT_FAILURE
# ->  0.022  attempt ends, UNAVAILABLE
# ->  0.023  next attempt in 1112 ms
# ->  1.062                             IDLE
# ->  1.063                             CONNECTING
# ->  1.063                                                 laptop SYN
# ->  1.083                                                 web RST
# ->  1.083                             backing off for 1759 ms
# ->  1.083                             TRANSIENT_FAILURE
# ->  1.136  attempt starts
# ->  1.136  attempt ends, UNAVAILABLE
# ->  1.136  next attempt in 1682 ms
# ->  2.820  attempt starts
# ->  2.820  attempt ends, UNAVAILABLE
# ->  2.820  next attempt in 2339 ms
# ->  2.844                             IDLE
# ->  2.844                             CONNECTING
# ->  2.844                                                 laptop SYN
# ->  2.865                                                 web RST
# ->  2.865                             backing off for 2709 ms
# ->  2.865                             TRANSIENT_FAILURE
# ->  5.161  attempt starts
# ->  5.161  attempt ends, UNAVAILABLE
# ->  5.161  next attempt in 2763 ms
# ->  5.575                             IDLE
# ->  5.575                             CONNECTING
# ->  5.576                                                 laptop SYN
# ->  5.596                                                 web RST
# ->  5.596                             backing off for 4108 ms
# ->  5.596                             TRANSIENT_FAILURE
# ->  7.926  attempt starts
# ->  7.926  attempt ends, UNAVAILABLE
# ->  7.926  exceeded 5 retry attempts
# ->  7.927  send() returns
```

</details>

Ở đây có hai timer cùng chạy, một của lời gọi và một của channel:

<div align="center">

| | Timer của lời gọi | Timer của channel (mục 7.4) |
|:---|:---|:---|
| Việc lặp lại | Một lần gọi | Một lần nối TCP, tức một SYN |
| Khoảng cách danh nghĩa | 1, 1.5, 2.25, 3.375 giây | 1, 1.6, 2.56, 4.1 giây |
| Số ngẫu nhiên nhân vào | 0.8 tới 1.2 | 0.8 tới 1.2 |
| Tính từ | Lúc lần gọi trước hỏng | Lúc lần nối trước bắt đầu |
| Dừng | Sau năm lần, hay khi hết deadline | Khi channel bị hủy |

</div>

- **Lần gọi đầu tiên** chờ lần nối đầu tiên, và hỏng cùng nó sau một round trip.
- **Các lần gọi sau chỉ xem trạng thái của channel.** Channel đang ở TRANSIENT_FAILURE, nên chúng hỏng trong chưa tới 1 ms với lỗi của lần nối gần nhất (mục 7.1). Chúng không gửi gói nào, và cũng không làm channel nối lại sớm hơn.
- **Cột `channel` in trạng thái của subchannel.** IDLE và CONNECTING trong cột đó không tới được lời gọi: từ lần hỏng đầu tiên, channel báo TRANSIENT_FAILURE cho tới khi nối được (mục 7.1).
- **Bốn hay năm SYN.** SYN thứ năm đi ở giây 9.26 theo giá trị danh nghĩa, và ở giây 7.4 tới 11.1 sau khi nhân số ngẫu nhiên. Nó chỉ có mặt khi lời gọi lúc đó chưa xong.

**Thời gian port đóng.** Một báo cáo chỉ tới nơi khi có một SYN gặp port đã mở, và kết nối sẵn sàng trước lần gọi cuối. Lab dưới đây cho collector mở port ở giây 2, 4, 5, 6 và 8 kể từ lúc gửi, mỗi ca 12 lần chạy. Bảng `answered` in SYN đầu tiên được trả lời và lúc lần gọi cuối bắt đầu:

<details>
<summary>Output</summary>

```bash
bash otlp_all.sh back
python3 otlp_table.py cases back_2 back_4 back_5 back_6 back_8
# -> case              runs  accepted  blocked  min-max        collector  attempts  SYNs  typical run
# -> back_2              12  yes         2.757  2.504-5.119            1       3-4     3  back_2_3
# -> back_4              12  yes         8.376  7.617-8.970            1         5     4  back_4_8
# -> back_5              12  7 of 12     8.330  7.768-8.979          0-1         5   4-5  back_5_3
# -> back_6              12  no          7.899  7.446-8.551            0         5     4  back_6_2
# -> back_8              12  1 of 12     8.362  7.596-8.986          0-1         5   4-5  back_8_12
# ->
# -> back_5             5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: failed to connect to all addresses; last error: UNKNOWN:
# ->                         ipv4:198.51.100.10:4317: Failed to connect to remote host: Connection refused
# -> back_6            12 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: failed to connect to all addresses; last error: UNKNOWN:
# ->                         ipv4:198.51.100.10:4317: Failed to connect to remote host: Connection refused
# -> back_8            11 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: failed to connect to all addresses; last error: UNKNOWN:
# ->                         ipv4:198.51.100.10:4317: Failed to connect to remote host: Connection refused
python3 otlp_table.py answered back_5 back_8
# -> run         answered SYN  last attempt  accepted
# -> back_5_1           5.174         8.638  yes
# -> back_5_2               -         8.345  no
# -> back_5_3               -         8.312  no
# -> back_5_4           5.303         8.922  yes
# -> back_5_5           8.410         8.505  yes
# -> back_5_6           5.714         8.198  yes
# -> back_5_7               -         8.055  no
# -> back_5_8               -         7.767  no
# -> back_5_9               -         8.165  no
# -> back_5_10          5.320         8.270  yes
# -> back_5_11          8.876         8.957  yes
# -> back_5_12          5.191         8.437  yes
# -> back_8_1               -         8.411  no
# -> back_8_2               -         8.662  no
# -> back_8_3               -         8.304  no
# -> back_8_4               -         8.511  no
# -> back_8_5           8.823         8.961  yes
# -> back_8_6               -         8.178  no
# -> back_8_7               -         8.477  no
# -> back_8_8               -         8.850  no
# -> back_8_9               -         7.595  no
# -> back_8_10              -         7.733  no
# -> back_8_11              -         8.159  no
# -> back_8_12              -         8.310  no
python3 otlp_table.py attempts back_2 back_4
# -> back_2_1           blocked  2.697  attempts 0.016 0.984 2.675  SYNs 0.016 0.974 2.343
# -> back_2_2           blocked  5.050  attempts 0.007 0.906 2.375 5.025  SYNs 0.007 1.041 2.759
# -> back_2_3           blocked  2.754  attempts 0.008 1.210 2.733  SYNs 0.008 1.188 2.673
# -> back_2_4           blocked  2.723  attempts 0.005 1.008 2.701  SYNs 0.005 1.027 2.633
# -> back_2_5           blocked  4.570  attempts 0.017 0.945 2.267 4.548  SYNs 0.016 0.884 2.784
# -> back_2_6           blocked  5.119  attempts 0.005 0.961 2.403 5.098  SYNs 0.004 1.166 2.672
# -> back_2_7           blocked  2.760  attempts 0.004 1.184 2.738  SYNs 0.005 0.901 2.271
# -> back_2_8           blocked  4.921  attempts 0.003 1.028 2.424 4.899  SYNs 0.003 1.067 2.462
# -> back_2_9           blocked  2.579  attempts 0.005 0.883 2.556  SYNs 0.006 1.074 2.362
# -> back_2_10          blocked  2.504  attempts 0.003 1.043 2.479  SYNs 0.004 0.840 2.431
# -> back_2_11          blocked  2.545  attempts 0.003 1.171 2.523  SYNs 0.003 0.841 2.270
# -> back_2_12          blocked  4.794  attempts 0.003 1.078 2.325 4.772  SYNs 0.003 1.091 2.743
# -> back_4_1           blocked  8.454  attempts 0.002 1.008 2.280 4.405 8.431  SYNs 0.002 1.115 2.806 4.928
# -> back_4_2           blocked  8.674  attempts 0.002 0.884 2.374 4.687 8.652  SYNs 0.002 1.118 2.429 5.018
# -> back_4_3           blocked  8.753  attempts 0.002 1.161 2.700 4.945 8.731  SYNs 0.003 1.154 2.448 5.326
# -> back_4_4           blocked  7.617  attempts 0.002 0.842 2.418 4.516 7.595  SYNs 0.002 0.987 2.516 4.959
# -> back_4_5           blocked  8.970  attempts 0.002 0.998 2.687 5.113 8.948  SYNs 0.002 0.820 2.636 5.547
# -> back_4_6           blocked  7.652  attempts 0.002 0.881 2.187 4.449 7.630  SYNs 0.002 1.036 2.578 4.972
# -> back_4_7           blocked  8.059  attempts 0.002 1.047 2.543 4.385 8.037  SYNs 0.002 0.953 2.736 5.434
# -> back_4_8           blocked  8.345  attempts 0.002 1.154 2.891 5.006 8.323  SYNs 0.003 0.888 2.414 5.257
# -> back_4_9           blocked  8.406  attempts 0.002 1.148 2.432 4.654 8.384  SYNs 0.002 1.189 2.759 5.319
# -> back_4_10          blocked  8.128  attempts 0.002 0.991 2.726 5.141 8.106  SYNs 0.003 1.156 2.490 5.454
# -> back_4_11          blocked  8.798  attempts 0.002 1.020 2.721 4.743 8.777  SYNs 0.002 0.923 2.369 4.831
# -> back_4_12          blocked  8.052  attempts 0.002 1.217 2.779 5.004 8.030  SYNs 0.002 1.072 2.800 5.609
```

</details>

<div align="center">

| Port mở ở giây | Báo cáo tới nơi | SYN gặp port đã mở |
|---:|:---|:---|
| 2 | 12 trên 12 | SYN thứ ba, ở giây 2.3 tới 2.8 |
| 4 | 12 trên 12 | SYN thứ tư, ở giây 4.8 tới 5.6 |
| 5 | 7 trên 12 | SYN thứ tư trong 5 lần chạy, SYN thứ năm trong 2 lần |
| 6 | 0 trên 12 | Không có |
| 8 | 1 trên 12 | SYN thứ năm, ở giây 8.8 |

</div>

Ở ca 2 giây, SYN thứ ba đi gần cùng lúc với lần gọi thứ ba. Bảy báo cáo đi trong lần gọi thứ ba, và năm báo cáo phải đợi lần thứ tư, nên worker bị giữ từ 2.5 tới 5.1 giây.

Hai công thức cho biết ranh giới. SYN thứ tư đi sớm nhất ở giây $0.8 \cdot (1 + 1.6 + 2.56) = 4.1$ và muộn nhất ở giây $1.2 \cdot 5.16 = 6.2$. Lần gọi cuối bắt đầu ở giây 6.5 tới 9.8.

- **Port mở trước giây 4.1** thì không báo cáo nào mất. SYN thứ tư gặp port đã mở, và kết nối xong trước mọi lần gọi cuối.
- **Port mở từ giây 4.1 tới 6.2** thì tùy số ngẫu nhiên, vì SYN thứ tư có thể đi quá sớm.
- **Port mở sau giây 6.2** thì chỉ còn SYN thứ năm, đi sớm nhất ở giây 7.4. Theo phép tính ở cuối mục, nó kịp trong khoảng 7 % trường hợp khi port mở ở giây 7 hay 8, và chỉ 0.3 % ở giây 9.
- **Port mở sau giây 9.8** thì mọi báo cáo đều mất.

Hình dưới đây đặt hai lần chạy cạnh nhau. Ở lần bị mất, SYN thứ tư đi trước khi port mở 0.14 giây, và SYN tiếp theo phải đợi tới giây 9.6. Collector đã chạy từ giây 5, nhưng lần gọi cuối ở giây 8.3 vẫn hỏng, với câu `Connection refused` của SYN thứ tư:

<p align="center">
  <img src="images/two_timers.svg" alt="Năm lần gọi và các SYN của hai lần gửi báo cáo. Port mở ở giây 4: SYN thứ tư ở giây 5.0 gặp port mở, lần gọi thứ năm thành công. Port mở ở giây 5: SYN thứ tư ở giây 4.9 bị từ chối, lần gọi thứ năm ở giây 8.3 hỏng">
</p>

Mười hai lần chạy chỉ cho tỉ lệ rất thô. Chương trình dưới đây rút số ngẫu nhiên cho hai công thức 100000 lần rồi đếm số báo cáo bị mất. Output của nó đứng sau lần chạy bị mất ở hình trên:

<details>
<summary>Code</summary>

```python
# How many reports are lost when nobody listens on the port for the first SECONDS of the call?
# Draws the pauses of the call and of the channel 100000 times with the formulas of gRPC.
#   python3 otlp_lost.py SECONDS...
import random
import sys

RTT = 0.020

def jitter():
    return random.uniform(0.8, 1.2)

def lost(closed):
    # the first attempt fails after 1 RTT, the others at once while the channel has failed
    last_attempt = RTT + sum(pause * jitter() for pause in (1, 1.5, 2.25, 3.375))
    syn, pause = 0, 1
    while syn < closed:                       # answered with RST
        syn += pause * jitter()
        pause *= 1.6
    return syn + 2 * RTT > last_attempt       # TCP and SETTINGS: ready after 2 RTT

random.seed(1)
for closed in map(float, sys.argv[1:]):
    count = sum(lost(closed) for _ in range(100000))
    print('closed for %.2f s: %5.1f %% lost' % (closed, count / 1000))
```

</details>

<details>
<summary>Output</summary>

```bash
python3 otlp_clocks.py back_5
# -> run back_5_3
# ->      s  call                       channel             wire
# ->  0.002                             CONNECTING
# ->  0.002  attempt starts
# ->  0.003                                                 laptop SYN
# ->  0.023                                                 web RST
# ->  0.023                             backing off for 871 ms
# ->  0.023                             TRANSIENT_FAILURE
# ->  0.023  attempt ends, UNAVAILABLE
# ->  0.023  next attempt in 1172 ms
# ->  0.895                             IDLE
# ->  0.895                             CONNECTING
# ->  0.895                                                 laptop SYN
# ->  0.916                                                 web RST
# ->  0.916                             backing off for 1488 ms
# ->  0.916                             TRANSIENT_FAILURE
# ->  1.196  attempt starts
# ->  1.197  attempt ends, UNAVAILABLE
# ->  1.197  next attempt in 1409 ms
# ->  2.405                             IDLE
# ->  2.405                             CONNECTING
# ->  2.405                                                 laptop SYN
# ->  2.425                                                 web RST
# ->  2.426                             backing off for 2429 ms
# ->  2.426                             TRANSIENT_FAILURE
# ->  2.607  attempt starts
# ->  2.607  attempt ends, UNAVAILABLE
# ->  2.607  next attempt in 2313 ms
# ->  4.856                             IDLE
# ->  4.856                             CONNECTING
# ->  4.856                                                 laptop SYN
# ->  4.876                                                 web RST
# ->  4.876                             backing off for 4762 ms
# ->  4.877                             TRANSIENT_FAILURE
# ->  4.922  attempt starts
# ->  4.922  attempt ends, UNAVAILABLE
# ->  4.922  next attempt in 3389 ms
# ->  8.312  attempt starts
# ->  8.313  attempt ends, UNAVAILABLE
# ->  8.313  exceeded 5 retry attempts
# ->  8.313  send() returns
python3 otlp_lost.py 2 4 4.25 4.5 4.75 5 5.25 5.5 5.75 6 7 8 9 10
# -> closed for 2.00 s:   0.0 % lost
# -> closed for 4.00 s:   0.0 % lost
# -> closed for 4.25 s:   0.1 % lost
# -> closed for 4.50 s:   2.3 % lost
# -> closed for 4.75 s:  11.6 % lost
# -> closed for 5.00 s:  29.5 % lost
# -> closed for 5.25 s:  51.7 % lost
# -> closed for 5.50 s:  73.4 % lost
# -> closed for 5.75 s:  87.0 % lost
# -> closed for 6.00 s:  92.1 % lost
# -> closed for 7.00 s:  92.7 % lost
# -> closed for 8.00 s:  93.5 % lost
# -> closed for 9.00 s:  99.7 % lost
# -> closed for 10.00 s: 100.0 % lost
```

</details>

Phép tính cho 0, 0, 29.5, 92.1 và 93.5 % báo cáo bị mất ở năm ca của lab. Lab mất 0, 0, 5, 12 và 11 trên 12 báo cáo, phù hợp với các tỉ lệ đó. Khi port mở ở khoảng giây 5.25 thì một nửa số báo cáo bị mất.

Vì vậy một collector mở port sớm rồi trả `UNAVAILABLE` trong lúc khởi động thì tốt cho client hơn là để port đóng. Kết nối đã có sẵn, nên lần gọi nào cũng tới nơi, và collector có 6.6 giây để khởi động thay vì 4.1 giây.

### 8.5. Ca không có câu trả lời

Khi không có câu trả lời nào, lần gọi đầu tiên chạy tới hết deadline, và không có lần thứ hai. `DEADLINE_EXCEEDED` có trong danh sách được gọi lại, nhưng deadline tính chung cho mọi lần gọi. Khi nó tới thì không còn thời gian cho lần nào nữa. Output dưới đây so hai ca như vậy với ca `restart`, trong đó collector trả `UNAVAILABLE` hai lần rồi nhận:

<details>
<summary>Output</summary>

```bash
python3 otlp_table.py attempts dropped silent restart
# -> dropped_1          blocked 10.006  attempts 0.004  SYNs 0.005 1.037 2.061 3.084 4.108 5.133 7.180
# -> dropped_2          blocked 10.004  attempts 0.002  SYNs 0.002 1.016 2.039 3.063 4.088 5.112 7.160
# -> dropped_3          blocked 10.004  attempts 0.002  SYNs 0.002 1.024 2.047 3.071 4.095 5.119 7.168
# -> dropped_4          blocked 10.003  attempts 0.003  SYNs 0.003 1.011 2.036 3.060 4.083 5.108 7.156
# -> dropped_5          blocked 10.004  attempts 0.002  SYNs 0.002 1.037 2.061 3.085 4.110 5.133 7.182
# -> silent_1           blocked 10.004  attempts 0.002  SYNs 0.002
# -> silent_2           blocked 10.004  attempts 0.002  SYNs 0.002
# -> silent_3           blocked 10.003  attempts 0.002  SYNs 0.002
# -> silent_4           blocked 10.005  attempts 0.003  SYNs 0.003
# -> silent_5           blocked 10.005  attempts 0.003  SYNs 0.003
# -> restart_1          blocked  2.504  attempts 0.003 0.894 2.482  SYNs 0.003
# -> restart_2          blocked  2.877  attempts 0.006 1.143 2.855  SYNs 0.006
# -> restart_3          blocked  2.913  attempts 0.002 1.213 2.892  SYNs 0.003
# -> restart_4          blocked  2.697  attempts 0.002 0.888 2.676  SYNs 0.003
# -> restart_5          blocked  2.495  attempts 0.003 1.203 2.473  SYNs 0.003
# -> restart_6          blocked  2.734  attempts 0.003 1.202 2.713  SYNs 0.003
# -> restart_7          blocked  2.540  attempts 0.003 1.224 2.519  SYNs 0.003
# -> restart_8          blocked  2.597  attempts 0.002 1.050 2.576  SYNs 0.003
# -> restart_9          blocked  2.806  attempts 0.006 1.098 2.785  SYNs 0.006
# -> restart_10         blocked  2.683  attempts 0.002 1.155 2.662  SYNs 0.003
# -> restart_11         blocked  2.669  attempts 0.002 1.115 2.648  SYNs 0.003
# -> restart_12         blocked  2.732  attempts 0.002 0.934 2.711  SYNs 0.002
python3 otlp_clocks.py dropped
# -> run dropped_3
# ->      s  call                       channel             wire
# ->  0.002                             CONNECTING
# ->  0.002  attempt starts
# ->  0.002                                                 laptop SYN
# ->  1.024                                                 laptop SYN
# ->  2.047                                                 laptop SYN
# ->  3.071                                                 laptop SYN
# ->  4.095                                                 laptop SYN
# ->  5.119                                                 laptop SYN
# ->  7.168                                                 laptop SYN
# -> 10.004  send() returns
python3 otlp_clocks.py silent
# -> run silent_2
# ->      s  call                       channel             wire
# ->  0.002                             CONNECTING
# ->  0.002  attempt starts
# ->  0.002                                                 laptop SYN
# ->  0.022                                                 web SYN
# ->  0.043                             READY
# ->  0.043                                                 laptop HEADERS[1] timeout=9960m
# -> 10.004  send() returns
# -> 10.004                                                 laptop FIN
# -> 10.024                                                 web HEADERS[1] status=4
# -> 10.024                                                 laptop RST
# -> 10.024                                                 laptop RST
# -> 10.025                                                 web FIN
# -> 10.025                                                 laptop RST
```

</details>

- **Mọi gói bị bỏ (`dropped`):** không có RST, nên channel ở CONNECTING, và gRPC cho lần nối đó tới 20 giây (mục 7.4). Lời gọi chờ cùng nó, và deadline tới trước. Cả bảy SYN thuộc một lần nối: kernel tự gửi lại sáu lần, năm lần cách nhau 1 giây rồi một lần sau 2 giây.
- **Collector im lặng (`silent`):** request đã tới nơi. Khi deadline tới, client trả `false` rồi đóng kết nối. Câu trả lời của server, `grpc-status` 4 từ timer của chính nó, tới sau đó 20 ms và gặp RST.
- **Khởi động lại (`restart`):** báo cáo tới nơi ở lần gọi thứ ba, trong cả 12 lần chạy.

Log của hai ca đầu giống hệt nhau: `Export() failed: Deadline Exceeded`. Chỉ capture mới phân biệt được một collector bị treo với một firewall bỏ gói.

### 8.6. Cấu hình bằng biến môi trường

Code của MDD không đặt giá trị nào, nên mọi giá trị trong bảng ở đầu mục 8 đổi được mà không cần build lại. Lab dưới đây mỗi lần đổi một biến, và chạy năm lần:

<details>
<summary>Output</summary>

```bash
bash otlp_all.sh knobs
python3 otlp_table.py cases timeout_3 timeout_3s timeout_3s_down reader_3000
# -> case              runs  accepted  blocked  min-max        collector  attempts  SYNs  typical run
# -> timeout_3            5  no          0.007  0.007-0.008            0         1     1  timeout_3_3
# -> timeout_3s           5  no          3.004  3.003-3.004            1         1     1  timeout_3s_2
# -> timeout_3s_down      5  no          3.004  3.003-3.005            3         3     1  timeout_3s_down_2
# -> reader_3000          5  no         10.006  10.004-10.006          1         1     1  reader_3000_1
# ->
# -> timeout_3          5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: Deadline Exceeded
# -> timeout_3s         5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: Deadline Exceeded
# -> timeout_3s_down    5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: Deadline Exceeded
# -> reader_3000        5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: Deadline Exceeded
python3 otlp_table.py cases attempts_0 attempts_2 attempts_9 attempts_1 attempts_1_accept
# -> case              runs  accepted  blocked  min-max        collector  attempts  SYNs  typical run
# -> attempts_0           5  no          0.064  0.063-0.071            1         1     1  attempts_0_3
# -> attempts_2           5  no          1.000  0.900-1.227            2         2     1  attempts_2_2
# -> attempts_9           5  no          7.735  7.522-8.402            5         5     1  attempts_9_2
# -> attempts_1           5  no          0.006  0.005-0.006            0         0     0  attempts_1_1
# -> attempts_1_accept    5  no          0.006  0.005-0.006            0         0     0  attempts_1_accept_1
# ->
# -> attempts_0         5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: try later
# -> attempts_2         5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: try later
# -> attempts_9         5 x  gRPC, retry_service_config.cc:142
# ->                         service config: clamped retryPolicy.maxAttempts at 5
# -> attempts_9         5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: try later
# -> attempts_1         5 x  gRPC, legacy_channel.cc:110
# ->                         channel stack builder failed: INVALID_ARGUMENT: errors validating service config:
# ->                         [field:methodConfig[0].retryPolicy.maxAttempts error:must be at least 2]
# -> attempts_1         5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: Failed to create channel to '198.51.100.10:4317':errors validating
# ->                         service config: [field:methodConfig[0].retryPolicy.maxAttempts error:must be at
# ->                         least 2]
# -> attempts_1_accept  5 x  gRPC, legacy_channel.cc:110
# ->                         channel stack builder failed: INVALID_ARGUMENT: errors validating service config:
# ->                         [field:methodConfig[0].retryPolicy.maxAttempts error:must be at least 2]
# -> attempts_1_accept  5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: Failed to create channel to '198.51.100.10:4317':errors validating
# ->                         service config: [field:methodConfig[0].retryPolicy.maxAttempts error:must be at
# ->                         least 2]
python3 otlp_table.py packets accept attempts_1 attempts_1_accept
# -> case              runs   IPv4  laptop sends first          web sends first
# -> accept               5  22-23  50 52 49 20 2a 20 48 54 54  00 00 18 04 00 00 00 00 00
# -> attempts_1           5      0  -                           -
# -> attempts_1_accept    5      0  -                           -
python3 otlp_clocks.py timeout_3s_down
# -> run timeout_3s_down_2
# ->      s  call                       channel             wire
# ->  0.002                             CONNECTING
# ->  0.002  attempt starts
# ->  0.002                                                 laptop SYN
# ->  0.022                                                 web SYN
# ->  0.043                             READY
# ->  0.043                                                 laptop HEADERS[1] timeout=2960m
# ->  0.064                                                 web HEADERS[1] status=14
# ->  0.064  attempt ends, UNAVAILABLE
# ->  0.064  next attempt in 974 ms
# ->  1.039  attempt starts
# ->  1.039                                                 laptop HEADERS[3] timeout=1970m previous-rpc-attempts=1
# ->  1.059                                                 web HEADERS[3] status=14
# ->  1.060  attempt ends, UNAVAILABLE
# ->  1.060  next attempt in 1250 ms
# ->  2.311  attempt starts
# ->  2.312                                                 laptop HEADERS[5] timeout=691m previous-rpc-attempts=2
# ->  2.332                                                 web HEADERS[5] status=14
# ->  2.332  attempt ends, UNAVAILABLE
# ->  2.332  next attempt in 2444 ms
# ->  3.004  send() returns
# ->  3.004                                                 laptop FIN
# ->  3.024                                                 web FIN
```

</details>

<div align="center">

| Biến | Giá trị | Collector | Kết quả |
|:---|:---|:---|:---|
| `OTEL_EXPORTER_OTLP_TIMEOUT` | `3s` | Im lặng | Hết giờ sau 3 giây |
| `OTEL_EXPORTER_OTLP_TIMEOUT` | `3s` | Luôn `UNAVAILABLE` | Ba lần gọi, rồi hết giờ sau 3 giây |
| `OTEL_EXPORTER_OTLP_TIMEOUT` | `3` | Im lặng | Hết giờ sau 3 ms, trước khi nối xong; trả về sau 7 ms |
| `OTEL_METRIC_EXPORT_TIMEOUT` | `3000` | Im lặng | Vẫn 10 giây |
| `OTEL_CPP_EXPORTER_OTLP_RETRY_MAX_ATTEMPTS` | `0` | Luôn `UNAVAILABLE` | Một lần gọi, 0.064 giây |
| `OTEL_CPP_EXPORTER_OTLP_RETRY_MAX_ATTEMPTS` | `2` | Luôn `UNAVAILABLE` | Hai lần gọi, 0.9 tới 1.2 giây |
| `OTEL_CPP_EXPORTER_OTLP_RETRY_MAX_ATTEMPTS` | `9` | Luôn `UNAVAILABLE` | Năm lần gọi, thêm một dòng log |
| `OTEL_CPP_EXPORTER_OTLP_RETRY_MAX_ATTEMPTS` | `1` | Nhận báo cáo | `false` sau 6 ms, không gói nào rời máy |

</div>

- **Deadline ngắn cắt bớt số lần gọi.** Phần cuối của output là một lần chạy với 3 giây. Lần gọi thứ ba hỏng ở giây 2.3, gRPC định nghỉ thêm 2.4 giây, và deadline tới trước.
- **Số không có đơn vị là mili giây.** Tới bản 1.26.0, opentelemetry-cpp lại hiểu nó là giây ([env_variables.cc dòng 160-168](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/sdk/src/common/env_variables.cc#L160-L168)). Giá trị `10` vì vậy đổi từ 10 giây thành 10 ms khi nâng thư viện. Ghi rõ đơn vị thì tránh được.
- **`OTEL_METRIC_EXPORT_TIMEOUT` không có tác dụng ở đây.** Chỉ bộ gửi định kỳ của opentelemetry-cpp đọc nó ([periodic_exporting_metric_reader_options.cc dòng 30](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/sdk/src/metrics/export/periodic_exporting_metric_reader_options.cc#L30)), mà MDD tự gửi từng báo cáo.
- **Tối đa là năm lần gọi.** Giá trị lớn hơn bị gRPC giảm xuống 5 ([retry_service_config.cc dòng 38-39](https://github.com/grpc/grpc/blob/v1.86.1/src/core/client_channel/retry_service_config.cc#L38-L39), [dòng 141-144](https://github.com/grpc/grpc/blob/v1.86.1/src/core/client_channel/retry_service_config.cc#L141-L144)).

**Giá trị 1 làm mất mọi báo cáo, dù collector vẫn chạy tốt.** Chính sách retry phải cho ít nhất hai lần gọi ([retry_service_config.cc dòng 139-140](https://github.com/grpc/grpc/blob/v1.86.1/src/core/client_channel/retry_service_config.cc#L139-L140)). Sai một field thì gRPC từ chối cả service config và không dựng được channel ([client_channel_filter.cc dòng 1014-1019](https://github.com/grpc/grpc/blob/v1.86.1/src/core/client_channel/client_channel_filter.cc#L1014-L1019)). Thay vào đó, nó trả về một channel mà mọi lời gọi đều hỏng ngay với câu lỗi đã ghi sẵn ([channel_create.cc dòng 260-267](https://github.com/grpc/grpc/blob/v1.86.1/src/core/lib/surface/channel_create.cc#L260-L267)). Cột `IPv4` của output xác nhận: không gói IPv4 nào rời máy trong cả 10 lần chạy. Muốn tắt retry thì đặt 0, vì khi đó exporter không ghi service config nào ([otlp_grpc_client.cc dòng 414](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/exporters/otlp/src/otlp_grpc_client.cc#L414)).

**Địa chỉ quyết định có TLS hay không.** Collector của lab không có TLS. Lab dưới đây ghi địa chỉ của nó theo bốn cách:

<details>
<summary>Output</summary>

```bash
bash otlp_all.sh scheme
python3 otlp_table.py cases scheme_http scheme_https scheme_bare scheme_insecure
# -> case              runs  accepted  blocked  min-max        collector  attempts  SYNs  typical run
# -> scheme_http          5  yes         0.064  0.064-0.065            1         1     1  scheme_http_5
# -> scheme_https         5  no          8.381  7.917-9.215            0         5     4  scheme_https_1
# -> scheme_bare          5  no          8.115  7.667-8.713            0         5     4  scheme_bare_1
# -> scheme_insecure      5  yes         0.070  0.069-0.076            1         1     1  scheme_insecure_4
# ->
# -> scheme_https       5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: failed to connect to all addresses; last error: UNKNOWN:
# ->                         ipv4:198.51.100.10:4317: Ssl handshake failed (TSI_PROTOCOL_FAILURE): SSL_ERROR_SSL:
# ->                         error:100000f7:SSL routines:OPENSSL_internal:WRONG_VERSION_NUMBER: OK
# -> scheme_bare        5 x  opentelemetry-cpp-1.30.0/exporters/otlp/src/otlp_grpc_metric_exporter.cc:213
# ->                         Export() failed: failed to connect to all addresses; last error: UNKNOWN:
# ->                         ipv4:198.51.100.10:4317: Ssl handshake failed (TSI_PROTOCOL_FAILURE): SSL_ERROR_SSL:
# ->                         error:100000f7:SSL routines:OPENSSL_internal:WRONG_VERSION_NUMBER: OK
python3 otlp_table.py packets scheme_http scheme_https scheme_bare scheme_insecure
# -> case              runs   IPv4  laptop sends first          web sends first
# -> scheme_http          5  22-23  50 52 49 20 2a 20 48 54 54  00 00 18 04 00 00 00 00 00
# -> scheme_https         5  48-49  16 03 01 05 a6 01 00 05 a2  00 00 18 04 00 00 00 00 00
# -> scheme_bare          5  48-49  16 03 01 05 a6 01 00 05 a2  00 00 18 04 00 00 00 00 00
# -> scheme_insecure      5  22-23  50 52 49 20 2a 20 48 54 54  00 00 18 04 00 00 00 00 00
```

</details>

<div align="center">

| Địa chỉ | Byte đầu tiên client gửi | Kết quả |
|:---|:---|:---|
| `http://198.51.100.10:4317` | `50 52 49`, chữ `PRI` của lời mở đầu | `true` |
| `https://198.51.100.10:4317` | `16 03 01`, đầu của ClientHello | `false` sau 7.9 tới 9.2 giây |
| `198.51.100.10:4317` | `16 03 01` | `false` sau 7.7 tới 8.7 giây |
| Như trên, thêm `OTEL_EXPORTER_OTLP_INSECURE=true` | `50 52 49` | `true` |

</div>

Địa chỉ thiếu `http://` được hiểu là có TLS ([otlp_environment.cc dòng 431](https://github.com/open-telemetry/opentelemetry-cpp/blob/v1.30.0/exporters/otlp/src/otlp_environment.cc#L431)), đúng như comment trong code của MDD ([CollectorEndpoint.h L30-L32](code/mdd/mdd-drive-backend/telemetry/CollectorEndpoint.h#L30-L32)). Collector gửi SETTINGS ở dạng plaintext, và client đọc nó như một TLS record có phiên bản sai. Handshake hỏng cho mã `UNAVAILABLE` (mục 7.2), và mã này được gọi lại. Vì vậy một địa chỉ ghi sai cũng giữ worker khoảng 8 giây như một collector đang ngừng. Câu `Ssl handshake failed` trong log là dấu hiệu để phân biệt.

## 9. Sai lầm thường gặp

1. **Coi mã HTTP 200 là thành công.** Server C++ trả `:status` 200 cho mọi lời gọi, kể cả khi handler báo lỗi. Kết quả thật nằm trong `grpc-status` ở trailer (mục 3.4). Log của proxy hay công cụ giám sát chỉ ghi mã HTTP thì không thấy lỗi nào của gRPC.
2. **Tạo channel cho từng lời gọi.** Mỗi lời gọi khi đó phải mở kết nối mới. Trong lab, nó mất 62 ms thay vì 21 ms (mục 7.1). Giữ một channel cho cả chương trình, và tạo stub từ nó.
3. **Gọi mà không đặt deadline.** gRPC không có deadline mặc định, nên lời gọi có thể chờ mãi (mục 6). Nhiều lỗi khác trong note này chỉ kết thúc nhờ deadline: `Finish()` khi chưa đọc hết (mục 4.1), hai bên cùng ghi (mục 4.2), kết nối chết khi keepalive tắt (mục 7.5).
4. **Handler không xem `IsCancelled()`.** Thư viện không dừng được handler khi client hủy hay hết deadline. Handler trong lab làm thêm 198 ms cho một lời gọi đã kết thúc (mục 6.2). Handler đọc luồng cũng phải xem nó khi `Read` trả `false`, vì `false` có thể là lời gọi đã hỏng chứ không phải client gửi xong (mục 5.3).
5. **Gọi `Finish()` khi còn message chưa đọc.** Trailer chỉ được giao sau message cuối, nên `Finish()` chờ tới hết deadline dù status đã tới máy (mục 4.1). Đọc tới khi `Read` trả `false`, hay gọi `TryCancel()` trước.
6. **Coi `Write` trả `true` là server đã nhận.** `true` chỉ nghĩa là thư viện đã nhận message để gửi. Khi server chết giữa chừng, `Write` trả `true` 20 hay 21 lần mà handler chỉ đọc 10 message (mục 4.2). Chỉ câu trả lời của ứng dụng mới xác nhận được.
7. **Cả hai bên ghi hết rồi mới đọc.** Khi lượng dữ liệu vượt cửa sổ, hai bên chờ nhau tới hết deadline (mục 4.2). Lỗi này ẩn khi dữ liệu ít, nên thường chỉ xuất hiện khi chạy thật. Đọc và ghi trên hai thread.
8. **Tăng giới hạn ở bên gửi khi message quá dài.** Giới hạn 4 MiB nằm ở bên nhận. Response quá dài thì phải đổi `SetMaxReceiveMessageSize` ở client, không phải ở server (mục 5.3).
9. **Đưa chuỗi của người dùng vào metadata.** Một ký tự ngoài ASCII làm hỏng cả lời gọi với mã 13, và lý do chỉ có trong log của bên gửi (mục 3.5). Metadata dài giữa 8 và 16 KiB bị từ chối ngẫu nhiên, và từ 16 KiB trở lên thì luôn bị từ chối. Chi tiết lỗi cũng là metadata, nên chịu cùng giới hạn (mục 5.4).
10. **Đọc `UNIMPLEMENTED` là server thiếu method.** Mã này còn đến từ mã 404 của một proxy, và từ response unary không có message (mục 5.2). Câu mô tả cho biết trường hợp nào.
11. **Quyết định theo câu mô tả lỗi.** Câu mô tả là để người đọc. Cùng một kết nối đứt cho `Socket closed` hay `Connection reset by peer`, cùng một lần hết giờ cho hai câu khác nhau (mục 5.2, 7.4). Chương trình chỉ nên xét mã, và chi tiết lỗi khi cần nhiều hơn (mục 5.4).
12. **Chọn lời gọi để thử lại chỉ theo mã lỗi.** `DEADLINE_EXCEEDED`, `CANCELLED` và `UNAVAILABLE` đều có thể đến sau khi handler đã làm xong việc (mục 6.2, 6.3, 7.7). Với thao tác đổi dữ liệu, request cần một mã định danh để server nhận ra lần gửi lại. Ngược lại, chỉ thử lại `UNAVAILABLE` thì bỏ sót lời gọi mà server hủy bằng `CANCELLED` khi đang dừng, dù deadline của nó còn dài (mục 7.6).
13. **Tạo `ClientContext` mới trong service đứng giữa.** Deadline và lệnh hủy dừng lại ở đó, và service phía sau tiếp tục làm việc dù không còn client nào chờ kết quả. Dùng `ClientContext::FromServerContext` (mục 6.4).
14. **Bật keepalive ở client dày hơn server cho phép.** Server C++ chỉ chịu một PING mỗi 5 phút khi nó không gửi dữ liệu. Client gửi mỗi giây thì server đóng kết nối, và lời gọi đang mở nhận `UNAVAILABLE: Too many pings`. Với các tham số còn lại giữ mặc định, lỗi chỉ lộ ra sau 62 giây (mục 7.5). Phải đổi cả hai bên cùng lúc.
15. **Thêm server sau một load balancer L4 rồi chờ tải tự chia.** Balancer chỉ chọn backend lúc kết nối mở. Trong lab, backend thêm vào không nhận lời gọi nào trong 30 giây (mục 7.8). Giới hạn tuổi kết nối ở server, hay cho client danh sách địa chỉ.
16. **Chạy hai server trên cùng một port.** Server thứ hai khởi động mà không báo lỗi, và mỗi kết nối mới tới một trong hai (mục 7.6). Đặt `GRPC_ARG_ALLOW_REUSEPORT` bằng 0 nếu không cần thay server theo cách đó, và kiểm tra `BuildAndStart()` có trả `nullptr` không.
17. **Đặt `maxAttempts` bằng 1 để tắt retry.** gRPC coi service config đó là sai và không tạo được channel. Mọi lời gọi vì vậy hỏng ngay, và không gói nào rời máy (mục 8.6). Muốn tắt retry thì bỏ hẳn `retryPolicy`.

## 10. Tóm tắt nhanh (cheat sheet)

Bảng dưới đây là các frame của một lời gọi unary thành công, theo thứ tự trên dây.

<div align="center">

| Bên gửi | Frame | Nội dung | Mục |
|:---|:---|:---|:---|
| Client | HEADERS | `:method: POST`, `:path: /package.Service/Method`, `te: trailers`, `content-type`, `grpc-timeout`, metadata của client | 3.2, 3.5 |
| Client | DATA, có END_STREAM | Cờ nén 1 byte, độ dài 4 byte big-endian, rồi message | 3.3 |
| Server | HEADERS | `:status: 200`, `content-type`, metadata đầu | 3.4, 3.5 |
| Server | DATA | Tiền tố 5 byte và message | 3.4 |
| Server | HEADERS, có END_STREAM | Trailer: `grpc-status`, `grpc-message`, metadata cuối | 3.4, 3.5 |

</div>

Lời gọi streaming lặp lại dòng DATA ở chiều có `stream`. Lời gọi thất bại khi chưa có message nào thì gộp hai frame HEADERS của server thành một, gọi là Trailers-Only. Các field riêng của gRPC:

<div align="center">

| Field | Nằm ở | Giá trị | Mục |
|:---|:---|:---|:---|
| `grpc-timeout` | Request | Tối đa 8 chữ số và một đơn vị: `H`, `M`, `S`, `m`, `u`, `n` | 6.1 |
| `grpc-encoding` | Header của chiều được nén | Tên thuật toán nén | 3.6 |
| `grpc-accept-encoding` | Header của hai chiều | Các thuật toán mà bên ghi field này giải nén được | 3.6 |
| `grpc-status` | Trailer | Mã từ 0 tới 16 | 3.4, 5.1 |
| `grpc-message` | Trailer | Câu mô tả, ghi theo percent-encoding | 3.4 |
| `grpc-status-details-bin` | Trailer | Message `google.rpc.Status` | 5.4 |
| Tên có đuôi `-bin` | Metadata | Byte bất kỳ, ghi bằng base64 hay byte thô | 3.5 |

</div>

Bảng dưới đây gom các giá trị mặc định của gRPC C++ 1.86.1. Tên viết hoa là tham số của channel hay của server, đặt qua `SetInt` hay `AddChannelArgument`.

<div align="center">

| Đại lượng | Mặc định | Đổi bằng | Mục |
|:---|:---|:---|:---|
| Deadline | Không có | `ClientContext::set_deadline` | 6 |
| Message dài nhất được nhận | 4 MiB | `SetMaxReceiveMessageSize` ở bên nhận | 5.3 |
| Message dài nhất được gửi | Không giới hạn | `SetMaxSendMessageSize` ở bên gửi | 5.3 |
| Metadata được nhận | Luôn nhận tới 8 KiB, luôn từ chối từ 16 KiB | `GRPC_ARG_MAX_METADATA_SIZE`, `GRPC_ARG_ABSOLUTE_MAX_METADATA_SIZE` | 3.5 |
| Nén | Không nén | `set_compression_algorithm` | 3.6 |
| Cửa sổ của stream | 4 MiB, tăng theo BDP | `GRPC_ARG_HTTP2_STREAM_LOOKAHEAD_BYTES`, cùng `GRPC_ARG_HTTP2_BDP_PROBE` bằng 0 | 4.2 |
| Số stream đồng thời server cho phép | Không giới hạn | `GRPC_ARG_MAX_CONCURRENT_STREAMS` | 7.3 |
| Thời gian rảnh trước khi client đóng kết nối | 30 phút | `GRPC_ARG_CLIENT_IDLE_TIMEOUT_MS` | 7.1 |
| Gọi lại theo mã lỗi | Không có | `retryPolicy` trong service config, tối đa 5 lần gọi | 8.3, 8.6 |
| Khoảng chờ nối lại | 1 giây, nhân 1.6 mỗi lần, tối đa 120 giây, cộng trừ 20 % | `GRPC_ARG_INITIAL_RECONNECT_BACKOFF_MS`, `GRPC_ARG_MAX_RECONNECT_BACKOFF_MS` | 7.4 |
| Thời gian cho một lần nối | Ít nhất 20 giây | `GRPC_ARG_MIN_RECONNECT_BACKOFF_MS` | 7.4 |
| Keepalive của client | Tắt | `GRPC_ARG_KEEPALIVE_TIME_MS` | 7.5 |
| Keepalive của server | PING mỗi 2 giờ | `GRPC_ARG_KEEPALIVE_TIME_MS` | 7.5 |
| Thời gian chờ TCP ACK khi keepalive bật | 20 giây | `GRPC_ARG_KEEPALIVE_TIMEOUT_MS` | 7.5 |
| Thời gian chờ PING ACK khi keepalive bật | 1 phút | `grpc.http2.ping_timeout_ms` | 7.5 |
| Khoảng cách PING mà server chịu | 5 phút, hay 2 giờ khi không có lời gọi | `GRPC_ARG_HTTP2_MIN_RECV_PING_INTERVAL_WITHOUT_DATA_MS` | 7.5 |
| Tuổi tối đa của kết nối | Không giới hạn | `GRPC_ARG_MAX_CONNECTION_AGE_MS` | 7.6 |

</div>

Bảng dưới đây đi từ câu mô tả ở client tới nguyên nhân. Dấu ba chấm là phần thay đổi theo từng lần.

<div align="center">

| Câu mô tả | Mã | Nguyên nhân | Mục |
|:---|---:|:---|:---|
| `... Connection refused` | 14 | Không có process nào nghe ở port đó. Câu này có thể là lỗi của lần nối trước | 7.1, 7.4 |
| `... connect() timed out`, `... tcp handshaker shutdown` | 14 | Gói bị bỏ trên đường, không ai trả lời SYN | 7.4 |
| `... connection attempt timed out before receiving SETTINGS frame` | 14 | Nối được TCP, nhưng phía kia không nói HTTP/2 | 7.4 |
| `... got frame type 79`, `... got frame type 80` | 14 | Port nói HTTP/1.1 | 5.2 |
| `... Socket closed`, `... Connection reset by peer` | 14 | Kết nối đứt giữa lời gọi, hay port đòi TLS mà client không dùng | 5.2, 7.2 |
| `... WRONG_VERSION_NUMBER` | 14 | Client dùng TLS, còn port thì không | 7.2 |
| `... NO_APPLICATION_PROTOCOL`, `... missing selected ALPN property` | 14 | Server không chọn `h2` qua ALPN | 7.2 |
| `... CERTIFICATE_VERIFY_FAILED ...` | 14 | CA lạ, hay chứng chỉ đã hết hạn | 7.2 |
| `... Peer name ... is not in peer certificate` | 14 | Chứng chỉ cấp cho tên khác | 7.2 |
| `Too many pings` | 14 | Client gửi PING dày hơn server cho phép | 7.5 |
| `max connection age` | 14 | Lời gọi dài bị cắt sau khi kết nối hết tuổi | 7.6 |
| `Cancelling all calls` | 14 | `Shutdown` của server hết thời gian chờ | 7.6 |
| `Received http2 header with status: ...` | Tùy số | Một proxy trả lời thay server | 5.2 |
| `Stream removed (Data frame with END_STREAM flag received)` | 2 | Response không có trailer, như một trang HTML | 5.2 |
| `Unexpected error in RPC handling` | 2 | Handler ném exception | 4.1 |
| `No message returned for unary request` | 12 | Status `OK`, nhưng không có message đọc được | 5.2 |
| Câu rỗng | 12 | Server không có method này | 3.7, 5.2 |
| `Couldn't initialize byte buffer reader` | 13 | Request unary không có message | 3.3 |
| `Invalid metadata` | 13 | Tên hay giá trị metadata sai, do chính bên gửi phát hiện | 3.5 |
| `received metadata size exceeds ...` | 8 | Metadata lớn hơn 8 KiB | 3.5 |
| `SERVER: Received message larger than max ...` | 8 | Request vượt giới hạn của server | 5.3 |
| `... CLIENT: Received message larger than max ...` | 8 | Response vượt giới hạn của client | 5.3 |
| `Deadline Exceeded` | 4 | Hết deadline. Lời gọi có thể còn nằm ở client, đang chờ handler, hay đã làm xong | 6.2, 7.3 |

</div>

Bảng dưới đây gom các cách để thấy lời gọi đang làm gì.

<div align="center">

| Việc | Cách làm | Mục |
|:---|:---|:---|
| Đọc frame trong Wireshark | Decode As, TCP port là HTTP2, và thêm thư mục chứa file `.proto` | 3.1 |
| Gọi một method mà không cần client | `curl --http2-prior-knowledge`, với body là tiền tố và message | 3.7 |
| Thấy lý do server từ chối header | `GRPC_VERBOSITY=debug` ở server | 3.7 |
| In từng frame mà thư viện gửi và nhận | `GRPC_VERBOSITY=debug GRPC_TRACE=http` | 4.1 |
| Kiểm tra TLS và ALPN của một server | `openssl s_client -alpn h2 -connect HOST:PORT -CAfile CA.pem` | 7.2 |
| Thấy vì sao handshake hỏng ở server | `GRPC_VERBOSITY=info GRPC_TRACE=handshaker,http` | 7.2 |
| In các lần nối và nối lại | `GRPC_TRACE=connectivity_state,subchannel` | 7.1 |
| Hỏi trạng thái của channel | `channel->GetState(false)` | 7.1 |

</div>

- Kết quả của lời gọi là `grpc-status` trong trailer. Mã HTTP 200 không nói gì về nó.
- Đặt deadline cho mọi lời gọi, và chuyển deadline tới service phía sau bằng `FromServerContext`.
- Handler phải xem `IsCancelled()`, vì thư viện không ngắt được nó.
- Dùng một channel cho cả chương trình. Channel tự mở kết nối khi có lời gọi, và tự nối lại khi kết nối đứt.
- `Write` trả `true` chỉ nghĩa là thư viện đã nhận message để gửi. Chỉ câu trả lời của ứng dụng mới xác nhận được.
- Lỗi không cho biết việc đã làm hay chưa. Thao tác đổi dữ liệu cần một mã định danh để server nhận ra lần gửi lại.

## 11. Nguồn tham khảo

- gRPC Authors, *gRPC*, bản 1.86.1, 2026, mã nguồn tại tag [v1.86.1](https://github.com/grpc/grpc/tree/v1.86.1). Các tài liệu trong thư mục `doc/`:
  - [*gRPC over HTTP2*](https://github.com/grpc/grpc/blob/v1.86.1/doc/PROTOCOL-HTTP2.md): request, response, tiền tố 5 byte, metadata, `grpc-timeout`, chi tiết lỗi. Đây là đặc tả mà note đối chiếu ở mục 3, 5 và 6.
  - [*Status codes and their use in gRPC*](https://github.com/grpc/grpc/blob/v1.86.1/doc/statuscodes.md) và [*HTTP to gRPC Status Code Mapping*](https://github.com/grpc/grpc/blob/v1.86.1/doc/http-grpc-status-mapping.md): 17 mã status, và cách suy ra chúng từ mã HTTP.
  - [*gRPC Compression*](https://github.com/grpc/grpc/blob/v1.86.1/doc/compression.md): nén theo lời gọi và theo message.
  - [*gRPC Connectivity Semantics and API*](https://github.com/grpc/grpc/blob/v1.86.1/doc/connectivity-semantics-and-api.md), [*GRPC Connection Backoff Protocol*](https://github.com/grpc/grpc/blob/v1.86.1/doc/connection-backoff.md), [*Load Balancing in gRPC*](https://github.com/grpc/grpc/blob/v1.86.1/doc/load-balancing.md) và [*Keepalive User Guide for gRPC Core (and dependents)*](https://github.com/grpc/grpc/blob/v1.86.1/doc/keepalive.md): trạng thái của channel, khoảng chờ khi nối lại, cách chọn địa chỉ, và PING.
- gRPC Authors, *gRPC*, cùng bản 1.86.1, phần code. Các phần được dùng:
  - `src/core/ext/transport/chttp2/`: frame, HPACK, cửa sổ, PING và GOAWAY. Test `keepalive_timeout.cc` trong `test/core/end2end/tests/`: thời gian chờ của keepalive.
  - `src/core/client_channel/` và `src/core/load_balancing/pick_first/`: subchannel, backoff và retry.
  - `src/core/ext/filters/channel_idle/`: kết nối rảnh và tuổi của kết nối. [Issue 35825](https://github.com/grpc/grpc/issues/35825), 2024, báo rằng timer của kết nối rảnh chỉ chạy một lần.
  - `src/core/credentials/transport/`: ALPN và chứng chỉ.
  - `src/core/lib/transport/timeout_encoding.cc`: cách làm tròn deadline.
  - Các header trong `include/grpcpp/`: hợp đồng của từng hàm C++.
- gRPC Authors, *gRPC Documentation*, 2026, mã nguồn của trang [grpc.io](https://grpc.io/docs/) tại commit [a71aa72f](https://github.com/grpc/grpc.io/tree/a71aa72f1aa76600e1f5169a54a6c6c2171a336f/content/en). Các trang được dùng:
  - [Core concepts, architecture and lifecycle](https://grpc.io/docs/what-is-grpc/core-concepts/): bốn kiểu lời gọi, và hai bên có thể kết luận khác nhau.
  - [Basics tutorial](https://grpc.io/docs/languages/cpp/basics/) cho C++: code sinh ra.
  - [Deadlines](https://grpc.io/docs/guides/deadlines/), [Cancellation](https://grpc.io/docs/guides/cancellation/), [Flow Control](https://grpc.io/docs/guides/flow-control/) và [Performance Best Practices](https://grpc.io/docs/guides/performance/).
  - [About gRPC](https://grpc.io/about/), [FAQ](https://grpc.io/docs/what-is-grpc/faq/), [gRPC Motivation and Design Principles](https://grpc.io/blog/principles/) và [The state of gRPC in the browser](https://grpc.io/blog/state-of-grpc-web/): nguồn gốc của gRPC, và vì sao trình duyệt cần gRPC-Web.
- gRPC Authors, *gRPC Proposals* (gRFC), tại commit [c4878b17](https://github.com/grpc/proposal/tree/c4878b17998926131ab7693007e6739708f99575). Các bản đề xuất được dùng:
  - ctiller, [*True Binary Metadata*](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/G1-true-binary-metadata.md) (G1), 2017, metadata nhị phân không qua base64.
  - J. Newton-King, [*gRPC over HTTP/3*](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/G2-http3-protocol.md) (G2), 2021.
  - N. Eisen, E. Gribkoff, [*gRPC Retry Design*](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/A6-client-retries.md) (A6), 2017 tới 2024, retry trong suốt, và retry theo cấu hình ở mục 8.
  - E. Anderson, [*Client-side Keepalive*](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/A8-client-side-keepalive.md) (A8) và [*Server-side Connection Management*](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/A9-server-side-conn-mgt.md) (A9), 2017, PING và tuổi của kết nối.
  - M. Roth, D. Fawley, [*MAX_CONCURRENT_STREAMS Connection Scaling*](https://github.com/grpc/proposal/blob/c4878b17998926131ab7693007e6739708f99575/A105-max_concurrent_streams-connection-scaling.md) (A105), 2026, hàng đợi khi hết stream.
- M. Thomson, C. Benfield, RFC 9113, *HTTP/2*, 2022. Phần dùng: mục 3.4 của RFC về request gửi trước SETTINGS, mục 8.1 về response kết thúc sớm, và mục 8.2.1 về byte bị cấm trong field. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9113)
- P. Deutsch, RFC 1952, *GZIP file format specification version 4.3*, 1996, và P. Deutsch, J-L. Gailly, RFC 1950, *ZLIB Compressed Data Format Specification version 3.3*, 1996, về độ dài vỏ của hai định dạng nén. [RFC 1952](https://www.rfc-editor.org/rfc/rfc1952), [RFC 1950](https://www.rfc-editor.org/rfc/rfc1950)
- Abseil Authors, *Abseil*, bản 20260526.0, 2026, header `log_uniform_int_distribution.h`, cách rút số ngẫu nhiên khi server xét metadata dài. [github.com](https://github.com/abseil/abseil-cpp/tree/20260526.0/absl/random)
- OpenTelemetry, *opentelemetry-proto*, bản 1.11.0, 2026. Phần dùng: `docs/specification.md` về port mặc định, response rỗng và partial success, `metrics_service.proto` về service. [github.com](https://github.com/open-telemetry/opentelemetry-proto/tree/v1.11.0)
- OpenTelemetry, *opentelemetry-cpp*, bản 1.30.0, 2026, exporter mà MDD dùng ở mục 8. Phần dùng: `exporters/otlp/src/otlp_grpc_client.cc`, `otlp_grpc_metric_exporter.cc` và `otlp_environment.cc`, cùng `sdk/src/common/env_variables.cc` về đơn vị của các biến thời gian và `periodic_exporting_metric_reader_options.cc` về biến của bộ gửi định kỳ. [github.com](https://github.com/open-telemetry/opentelemetry-cpp/tree/v1.30.0)
- Microsoft, *vcpkg*, commit `97085b00`, 2026, `versions/baseline.json`, phiên bản của các thư viện mà MDD dùng. [github.com](https://github.com/microsoft/vcpkg/tree/97085b00efdb109e522b6a19ee6261358b3a7b31/versions)
- Kubernetes Authors, *Kubernetes*, bản 1.38.0, 2026, `pkg/proxy/nftables/proxier.go` và `pkg/proxy/iptables/proxier.go`, cách kube-proxy chọn backend cho một kết nối. [github.com](https://github.com/kubernetes/kubernetes/tree/v1.38.0/pkg/proxy)
- nginx, *nginx*, bản 1.30.9, 2026, mã nguồn, về giới hạn body, số stream mặc định và ALPN. [github.com](https://github.com/nginx/nginx/tree/release-1.30.9)
- OPSWAT, *MetaDefender Drive*, mã nguồn, 2026, chép nguyên file vào [`code/mdd/`](code/mdd/): `mdd-drive-optel-cpp` ở commit `2a7872ce` (`GaugeReport.h`, `GaugeReport.cpp`), `mdd-drive-backend` ở commit `f88377c3` (`Telemetry.h`, `Telemetry.cpp`, `CollectorEndpoint.h`, `CollectorEndpoint.cpp`).
