#pragma once

#include <mutex>

#include "MsgServer.h"

// FD-6893: the Reset MetaDefender Drive Image screen drives the same flash as System Updates, so
// the two must not run at once — but their progress has to reach different UI slices.
class ResetMddImage
{
public:
    // FD-6893: the type both entry points are told apart by. A reset always flashes a clean image,
    // so it skips the backup that a System Update install still needs.
    static constexpr const char *MESSAGE_TYPE = "ResetMddImage";

    static ResetMddImage &getInstance();

    // Runs an MDD update action for whichever screen asked. MsgServer::Message::Send replies on the
    // incoming type, so UpdateMdd's frames land in the caller's own slice with no extra plumbing.
    void handleMddAction(MsgServer::Message message);

private:
    ResetMddImage() = default;
    ResetMddImage(const ResetMddImage &) = delete;
    ResetMddImage(ResetMddImage &&) = delete;
    ResetMddImage &operator=(const ResetMddImage &) = delete;
    ResetMddImage &operator=(ResetMddImage &&) = delete;

    // FD-7772: a check only reads, so it waits for the gate instead of being refused.
    void handleCheck(MsgServer::Message message);

    // One gate for both entry points. A second mutating request is refused, not queued: the flash
    // holds the image's exclusive lock for minutes and the operator needs an answer now.
    std::timed_mutex busyMutex_;
};
