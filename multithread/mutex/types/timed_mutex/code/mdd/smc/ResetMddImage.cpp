#include "ResetMddImage.h"

#include <chrono>
#include <mutex>

#include "Logging.h"
#include "UpdateMdd.h"
#include "UpdateState.h"
#include "json11.hpp"

namespace {

// FD-6893: the caller claims its own progress state before sending, so a silent refusal leaves the
// screen spinning. Sent as a one-off frame: setState would overwrite the running flash's UpdateInfo.
void replyBusy(MsgServer::Message message) {
    message.outPayload =
        json11::Json::object{{"updateState", static_cast<int>(UpdateState::InstallError)},
                             {"errorMessage", "MetaDefender Drive is busy. Please try again later."}};
    message.Send();
}

// FD-7772: long enough to outlast a peer check (seconds), far short of a flash (minutes).
constexpr auto CHECK_GATE_WAIT = std::chrono::seconds(20);

} // namespace

ResetMddImage &ResetMddImage::getInstance() {
    static ResetMddImage instance;
    return instance;
}

void ResetMddImage::handleMddAction(MsgServer::Message message) {
    if (static_cast<UpdateAction>(message.inPayload["action"].int_value()) == UpdateAction::CHECK) {
        handleCheck(message);
        return;
    }
    // try_to_lock, never a wait: a refused request has to answer now, and the lock also releases if
    // the flash throws. MsgServer dispatches every message on its own thread, so it is never re-entered.
    std::unique_lock lock(busyMutex_, std::try_to_lock);
    if (!lock.owns_lock()) {
        alwaysLogAsDebug(simple_format("MDD action already in progress, refusing %", message.type), 0, {});
        // FD-8172: a refused tap used to force InstallError + "MetaDefender Drive is busy"
        // whatever was actually running — during a ~20 s Central-Management resolve that
        // message is wrong, and the state stomp flickers the panel between two errors. A
        // flash really is "drive busy" (FD-6893's case, preserved); any other running
        // action answers with its own live state instead, so a second tap just re-renders
        // what is truly happening (a download shows its progress bar).
        if (UpdateMdd::getInstance().getState() == UpdateState::Installing) {
            replyBusy(message);
        } else {
            UpdateMdd::getInstance().sendUpdateInfoToUI(message);
        }
        return;
    }
    UpdateMdd::getInstance().handleUpdate(message);
}

void ResetMddImage::handleCheck(MsgServer::Message message) {
    // FD-7772: refusing a check reported an install error on a screen that had only just opened,
    // and left the UI holding a state no check ever produced. Wait the peer check out instead.
    std::unique_lock lock(busyMutex_, CHECK_GATE_WAIT);
    if (!lock.owns_lock()) {
        alwaysLogAsDebug("MDD check gave up on the gate; replying with the running state", 0, {});
        UpdateMdd::getInstance().sendUpdateInfoToUI(message); // a flash is running: report it as such
        return;
    }
    UpdateMdd::getInstance().handleUpdate(message);
}
