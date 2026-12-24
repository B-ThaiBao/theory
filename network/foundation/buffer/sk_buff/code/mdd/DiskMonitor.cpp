#include <chrono>

#include <linux/netlink.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "DiskMonitor.h"
#include "MediaManager.h"
#include "Utils.h"

using namespace json11;
using namespace std;
using namespace std::chrono;
using namespace Utils;

DiskMonitor &DiskMonitor::I() {
    static DiskMonitor instance;
    return instance;
}

DiskMonitor::DiskMonitor() :
        _socket(-1), _stop(true) {
}

DiskMonitor::~DiskMonitor() {
    StopListen();
}

void DiskMonitor::StopListen() {
    _stop = true;
    if (_listener.joinable())
        _listener.join();
    close(_socket);
    _socket = -1;
}

void DiskMonitor::AddHandlers(HandlersMap handlers) {
    _handlers.insert(handlers.begin(), handlers.end());
}

void DiskMonitor::ClearHandlers() {
    using namespace std::chrono_literals;
    while (IsListening()) { // valid thread
        std::this_thread::sleep_for(100ms);
    }
    _handlers.clear();
}

bool DiskMonitor::IsListening() const {
    return ((_socket > 0) && (_listener.get_id() != std::thread::id()));
}

bool DiskMonitor::StartListen() {
    if (_socket > 0)
        StopListen();
    return Listen();
}

bool DiskMonitor::Listen() {
    // consider to set a suitable buffer size due to kernel can send ENOBUFS (errno 105) in some cases
    // refer https://man7.org/linux/man-pages/man7/netlink.7.html
    const int uevent_buffer_size = 1024 * 16;

    _socket = ::socket(AF_NETLINK, (SOCK_DGRAM | SOCK_CLOEXEC), NETLINK_KOBJECT_UEVENT); // since linux 2.6.10
    logTraceOrError("open AF_NETLINK socket", (_socket == -1 ? errno : 0), {});
    if (_socket == -1)
        return false;

    // nl_pid 0: let the kernel assign a unique port ID. Binding an explicit
    // getpid() fails with EADDRINUSE when another netlink socket in this
    // process (ListenForever) already owns that address (FD-7538).
    sockaddr_nl client{ AF_NETLINK, 0, 0, 1 }; // receive broadcast message
    auto result = setsockopt(_socket, SOL_SOCKET, SO_RCVBUF, &uevent_buffer_size, sizeof(uevent_buffer_size));
    logTraceOrError("set buff size AF_NETLINK socket", (result == -1 ? errno : 0), {});
    if (result == -1)
        return false;

    result = bind(_socket, reinterpret_cast<sockaddr *>(&client), sizeof(client));
    logTraceOrError("bind AF_NETLINK socket", (result == -1 ? errno : 0), {});
    if (result == -1)
        return false;

    _stop = false;
    _listener = std::thread([this]() {
        timeval tv{ 0 };
        tv.tv_sec = 2;

        alwaysLogAsInfo("Start listening netlink socket", 0, {});
        while (!_stop) {
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(_socket, &fds);
            int ret = select(_socket + 1, &fds, nullptr, nullptr, &tv);
            if (ret == 0)
                continue;

            if (ret < 0) {
                alwaysLogAsError("failed to select AF_NETLINK event", errno, {});
                std::this_thread::sleep_for(1s);
                continue;
            }

            if (!FD_ISSET(_socket, &fds)) {
                alwaysLogAsError("failed to select set AF_NETLINK event", errno, {});
                std::this_thread::sleep_for(1s);
                continue;
            }

            std::string buffer;

            { // recv event into buffer
                buffer.resize(uevent_buffer_size);
                int rcvlen = recv(_socket, static_cast<void *>(buffer.data()), uevent_buffer_size, 0);
                logTraceOrError("recv AF_NETLINK result", (rcvlen <= 0 ? errno : 0), rcvlen);
                if (rcvlen <= 0)
                    continue;
                buffer.resize(rcvlen); // result is a null terminated list
            }

            auto event = ParseNullTermiantedBuffer(buffer);
            if (event["DEVTYPE"] == "disk" || event["DEVTYPE"] == "partition") {
                alwaysLogAsTrace("AF_NETLINK event", 0, event);
                auto dev = event["DEVNAME"];
                bool cdRom = (dev[1] == 'r');
                // only monitor CD change and disk/partition add, remove events
                if (((event["ACTION"] == "add" || event["ACTION"] == "remove") && !cdRom) || (event["ACTION"] == "change" && cdRom)) {
                    alwaysLogAsInfo(simple_format("DiskMonitor, event: % happen, devname: %", event["ACTION"], event["DEVNAME"]), 0, {});
                    _handlers[DiskEventType::OnChange](event);
                }
            }
        }
        alwaysLogAsInfo("Stop listening netlink socket", 0, {});
    });

    return true;
}

std::map<std::string, std::string> DiskMonitor::ParseNullTermiantedBuffer(std::string buffer) {
    std::map<std::string, std::string> parsed;

    auto pairs = split(buffer, '\0');
    for (auto pair : pairs) {
        if (pair.length() < 0)
            continue;

        size_t pos = pair.find_first_of('=');

        std::string name = pair.substr(0, pos);
        std::string value;
        if (pos != std::string::npos && pos + 1 < pair.length())
            value = pair.substr(pos + 1);

        parsed[name] = value;
    }

    return parsed;
}

void DiskMonitor::ListenForever(DiskEventHandler callback) {
    std::thread([callback]() {
        const int bufSize = 1024 * 16;
        int sock = ::socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
        if (sock < 0) {
            alwaysLogAsError("DiskMonitor::ListenForever: failed to open netlink socket", errno, {});
            return;
        }
        ::setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &bufSize, sizeof(bufSize));
        // nl_pid 0: kernel-assigned port ID so this socket cannot collide
        // with the transfer flow's Listen() socket (FD-7538).
        sockaddr_nl addr{ AF_NETLINK, 0, 0, 1 };
        if (::bind(sock, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0) {
            alwaysLogAsError("DiskMonitor::ListenForever: failed to bind netlink socket", errno, {});
            ::close(sock);
            return;
        }
        alwaysLogAsInfo("DiskMonitor::ListenForever: listening for block device events", 0, {});
        std::string buf(bufSize, '\0');
        while (true) {
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(sock, &fds);
            timeval tv{ 30, 0 };
            if (::select(sock + 1, &fds, nullptr, nullptr, &tv) <= 0 ||
                    !FD_ISSET(sock, &fds))
                continue;
            int len = ::recv(sock, buf.data(), bufSize, 0);
            if (len <= 0)
                continue;
            auto event = DiskMonitor::I().ParseNullTermiantedBuffer(buf.substr(0, len));
            if (event["SUBSYSTEM"] == "block" &&
                    (event["DEVTYPE"] == "partition" || event["DEVTYPE"] == "disk") &&
                    (event["ACTION"] == "add" || event["ACTION"] == "remove")) {
                callback(event);
            }
        }
    }).detach();
}
