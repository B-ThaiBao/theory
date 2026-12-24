#pragma once

#include "../WaitingResponse.h"

#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace TransferFiles {

/* FD-8900: the questions a transfer asks the operator while it copies ("OverWriteExistedFiles",
 * "FailedToCopyFile"). The UI shows them in one modal that keeps one msg_id, so a second question
 * sent while the first was open replaced it there: the first was never answered, and its copy
 * thread -- inside an FSM "process" request -- held off every Pause and Cancel for good. So only
 * one question is open at a time, and a question gives up, waiting or queued, once `cancelled`
 * says the transfer is going away. */
class TransferPrompt {
public:
    using Cancelled = std::function<bool()>;
    using Asker = std::function<std::optional<json11::Json::object>(const std::string &type, json11::Json::object data,
            const Cancelled &cancelled)>;

    /* Asks through the UI: re-sent under the same msg_id until answered, as for a UI that reconnects. */
    static TransferPrompt &Instance() {
        static TransferPrompt instance{ [](const std::string &type, json11::Json::object data, const Cancelled &cancelled) {
            return WaitingResponse::Instance().WaitingUntil(type, std::move(data), cancelled);
        } };
        return instance;
    }

    explicit TransferPrompt(Asker asker) :
            _asker(std::move(asker)) {}

    /* The operator's answer, or nullopt when `cancelled` turned true before one came. */
    std::optional<json11::Json::object> Ask(const std::string &type, json11::Json::object data, const Cancelled &cancelled) {
        std::unique_lock open(_open, std::defer_lock);
        while (!open.try_lock_for(kCancelPoll)) {
            if (cancelled())
                return std::nullopt;
        }
        if (cancelled())
            return std::nullopt;
        return _asker(type, std::move(data), cancelled);
    }

private:
    static constexpr std::chrono::milliseconds kCancelPoll{ 200 };
    Asker _asker;
    std::timed_mutex _open; // held while a question is open
};

} // namespace TransferFiles
