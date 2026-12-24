/* mdd-power-key: the Drive's hardware power button.
 *
 * logind powers the machine off the moment the button is pressed. This service holds a logind
 * handle-power-key inhibitor, so it does not, and reads the button from the kernel's input devices
 * itself. Each press is passed on, as one message, to MetaDefender Drive, whose shutdown workflow
 * (confirmation dialog, then the same shutdown as the Exit button) decides what it means.
 *
 * It runs as its own systemd unit so that the protection does not depend on the backend or the UI
 * being up: either can restart without the button powering the Drive off in the meantime.
 *
 * Lifecycle (see docs/power-button.md):
 *  - READY=1 is sent only once the inhibitor is held. A service that cannot take it exits non-zero
 *    and systemd restarts it, so `active` means protected.
 *  - The state of the protection is reported through the journal and the unit's STATUS line, and is
 *    "protected" only while that is true (ProtectionSupervisor).
 *  - Input devices are followed as they appear and vanish (InputNodeWatcher).
 *  - A lost system bus is reconnected once a second - there is no event to wait for on a bus that is
 *    not there - and the inhibitor is then taken afresh. */
#include <poll.h>
#include <signal.h>
#include <sys/signalfd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

#include "EvdevOpener.h"
#include "LogindBus.h"
#include "PowerKeyService.h"
#include "SdNotify.h"
#include "WsPowerButtonNotifier.h"

using namespace mdd::powerkey;

namespace {

constexpr const char *kInputDirectory = "/dev/input";
constexpr int kBusReconnectMs = 1000;

class JournalLog : public RelayLog, public ProtectionObserver {
public:
    void Info(const std::string &message) override { Write(LOG_INFO, message); }
    void Error(const std::string &message) override { Write(LOG_ERR, message); }
    void ProtectionChanged(Protection protection, const std::string &detail) override {
        const std::string line = std::string("power key protection ") + ToString(protection) + ": " + detail;
        if (protection == Protection::Protected)
            Info(line);
        else
            Error(line);
        SdNotify("STATUS=" + line);
    }

private:
    // Lines go to stdout/stderr, which the unit sends to the journal; <N> is the journal's priority prefix.
    static void Write(int priority, const std::string &message) {
        std::fprintf(stderr, "<%d>%s\n", priority, message.c_str());
        std::fflush(stderr);
    }
    enum { LOG_ERR = 3,
        LOG_INFO = 6 };
};

} // namespace

int main() {
    JournalLog log;

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigprocmask(SIG_BLOCK, &mask, nullptr);
    UniqueFd signals(::signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC));

    LogindBus bus;
    EvdevOpener opener;
    InputDeviceSet devices(opener);
    InputNodeWatcher watcher;
    WsPowerButtonNotifier notifier;
    ProtectionSupervisor protection(bus, log);
    PowerButtonRelay relay(notifier, log);
    PowerKeyService service(devices, protection, relay, log);

    std::string error;
    if (!bus.Connect(error)) {
        log.Error("cannot start: " + error);
        return 1;
    }
    if (protection.Establish() != Protection::Protected)
        return 1; // the reason is already in the journal; systemd restarts the unit
    if (!watcher.Start(kInputDirectory, error)) {
        log.Error("cannot start: " + error);
        return 1;
    }
    for (const auto &node : watcher.Existing())
        service.OnNodeChange({ true, node });
    if (devices.Size() == 0)
        log.Info("no power key device present yet; waiting for one");

    SdNotify("READY=1");

    using Clock = std::chrono::steady_clock;
    auto nextReconnect = Clock::now();
    for (;;) {
        std::vector<pollfd> fds;
        fds.push_back({ signals.Get(), POLLIN, 0 });
        fds.push_back({ watcher.Fd(), POLLIN, 0 });
        if (bus.Connected())
            fds.push_back({ bus.Fd(), bus.PollEvents(), 0 });
        const std::size_t deviceIndex = fds.size();
        for (int fd : devices.Descriptors())
            fds.push_back({ fd, POLLIN, 0 });

        int timeout = bus.PollTimeoutMs();
        if (!bus.Connected()) {
            const auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(nextReconnect - Clock::now()).count();
            timeout = wait < 0 ? 0 : static_cast<int>(wait);
        }
        if (::poll(fds.data(), fds.size(), timeout) < 0 && errno != EINTR) {
            log.Error(std::string("poll: ") + std::strerror(errno));
            return 1;
        }

        if (fds[0].revents & POLLIN) {
            log.Info("terminating");
            return 0;
        }
        if (fds[1].revents & POLLIN) {
            for (const auto &change : watcher.Drain())
                service.OnNodeChange(change);
        }
        // Devices first: a press that arrives together with a bus event is still a press.
        for (std::size_t i = deviceIndex; i < fds.size(); ++i) {
            if (fds[i].revents & (POLLIN | POLLERR | POLLHUP))
                service.OnDeviceReadable(fds[i].fd);
        }
        if (bus.Connected()) {
            service.OnBusEvents(bus.Process()); // also runs the bus's own timers
            if (!bus.Connected())
                nextReconnect = Clock::now() + std::chrono::milliseconds(kBusReconnectMs);
        } else if (Clock::now() >= nextReconnect) {
            nextReconnect = Clock::now() + std::chrono::milliseconds(kBusReconnectMs);
            if (bus.Connect(error))
                service.OnBusReconnected();
        }
    }
}
