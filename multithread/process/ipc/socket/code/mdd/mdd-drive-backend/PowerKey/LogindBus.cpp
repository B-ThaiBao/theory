#include "LogindBus.h"

#include <fcntl.h>
#include <poll.h>

#include <cerrno>
#include <cstring>

namespace mdd::powerkey {

namespace {
constexpr const char *kLogind = "org.freedesktop.login1";
constexpr const char *kLogindPath = "/org/freedesktop/login1";
constexpr const char *kManager = "org.freedesktop.login1.Manager";
} // namespace

LogindBus::~LogindBus() {
    Disconnect();
}

void LogindBus::Disconnect() {
    if (_bus) {
        _api->bus_flush_close_unref(_bus);
        _bus = nullptr;
    }
}

bool LogindBus::Connect(std::string &error) {
    Disconnect();
    _pending = {};
    _api = sd::Api::Load(error);
    if (!_api)
        return false;
    sd::Bus *bus = nullptr;
    int r = _api->bus_open_system(&bus);
    if (r < 0) {
        error = std::string("open the system bus: ") + std::strerror(-r);
        return false;
    }
    r = _api->bus_add_match(bus, nullptr,
            "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',"
            "interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.freedesktop.login1'",
            &LogindBus::OnNameOwnerChanged, this);
    if (r >= 0) {
        r = _api->bus_match_signal(bus, nullptr, kLogind, kLogindPath, kManager, "PrepareForShutdown",
                &LogindBus::OnPrepareForShutdown, this);
    }
    if (r < 0) {
        error = std::string("subscribe to logind signals: ") + std::strerror(-r);
        _api->bus_flush_close_unref(bus);
        return false;
    }
    _bus = bus;
    return true;
}

UniqueFd LogindBus::Acquire(std::string &error) {
    if (!_bus) {
        error = "not connected to the system bus";
        return {};
    }
    sd::Error busError{ nullptr, nullptr, 0 };
    sd::Message *reply = nullptr;
    const int r = _api->bus_call_method(_bus, kLogind, kLogindPath, kManager, "Inhibit", &busError, &reply, "ssss",
            "handle-power-key", "MetaDefender Drive",
            "The power button asks MetaDefender Drive before the Drive powers off", "block");
    if (r < 0) {
        error = busError.message ? busError.message : std::strerror(-r);
        _api->error_free(&busError);
        return {};
    }
    int received = -1;
    UniqueFd lease;
    if (_api->message_read_basic(reply, 'h', &received) >= 0 && received >= 0) {
        lease.Reset(::fcntl(received, F_DUPFD_CLOEXEC, 3)); // the message owns `received` until it is released
    }
    _api->message_unref(reply);
    _api->error_free(&busError);
    if (!lease.Valid())
        error = "logind returned no usable descriptor";
    return lease;
}

short LogindBus::PollEvents() const {
    if (!_bus)
        return 0;
    const int events = _api->bus_get_events(_bus);
    return events < 0 ? POLLIN : static_cast<short>(events);
}

int LogindBus::PollTimeoutMs() const {
    if (!_bus)
        return -1;
    std::uint64_t usec = 0;
    if (_api->bus_get_timeout(_bus, &usec) < 0 || usec == UINT64_MAX)
        return -1;
    return static_cast<int>((usec + 999) / 1000);
}

BusEvents LogindBus::Process() {
    if (_bus) {
        for (;;) {
            const int r = _api->bus_process(_bus, nullptr);
            if (r < 0) {
                _pending.disconnected = true; // ENOTCONN / ECONNRESET: the bus is gone
                break;
            }
            if (r == 0)
                break;
        }
    }
    if (_pending.disconnected)
        Disconnect();
    BusEvents out = _pending;
    _pending = {};
    return out;
}

int LogindBus::OnNameOwnerChanged(sd::Message *message, void *userdata, sd::Error *) {
    auto *self = static_cast<LogindBus *>(userdata);
    const char *name = nullptr, *oldOwner = nullptr, *newOwner = nullptr;
    if (self->_api->message_read(message, "sss", &name, &oldOwner, &newOwner) < 0)
        return 0;
    if (newOwner && *newOwner)
        self->_pending.logindAppeared = true;
    else
        self->_pending.logindGone = true;
    return 0;
}

int LogindBus::OnPrepareForShutdown(sd::Message *message, void *userdata, sd::Error *) {
    auto *self = static_cast<LogindBus *>(userdata);
    int starting = 0;
    if (self->_api->message_read(message, "b", &starting) < 0)
        return 0;
    (starting ? self->_pending.shutdownStarted : self->_pending.shutdownCancelled) = true;
    return 0;
}

} // namespace mdd::powerkey
