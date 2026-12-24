#pragma once

#include "MsgClient.h"
#include "Utils.h"
// #include "../xplat/3rdparty/json11/json11.hpp"
// #include "../xplat/3rdparty/yaml-cpp/include/yaml-cpp/yaml.h"
// #include "../xplat/utils/HashUtils.h"

#include <string>
#include <iostream>
#include <sstream>
#include <thread>
#include <memory>
#include <fstream>
#include <mutex>
#include <atomic>
#include <chrono>
#include <future>
#include <unordered_map>

using namespace std;

class WaitingResponse
{
    using EntryPromise = std::promise<json11::Json::object>;
    class ResourceEx : public std::mutex, public std::unordered_map<std::string, EntryPromise> {};
private:
    ResourceEx _resources;
    std::atomic<bool> _no_connection_logged{ false };
    std::atomic<long long> _last_unknown_id_log_ms{ 0 };
    std::atomic<int> _unknown_ids_since_log{ 0 };
    std::atomic<long long> _last_duplicate_id_log_ms{ 0 };
    std::atomic<int> _duplicates_since_log{ 0 };

    // At most one log line per second per peer-driven event class.
    static bool ShouldLogPeerEvent(std::atomic<long long> &last_log_ms)
    {
        const long long now = std::chrono::steady_clock::now().time_since_epoch() / std::chrono::milliseconds(1);
        long long last = last_log_ms.load();
        return (now - last >= 1000) && last_log_ms.compare_exchange_strong(last, now);
    }

    // A msg_id we issue is a 36-char UUID; anything else is shown truncated and printable.
    static std::string LogSafeId(const std::string &id)
    {
        constexpr std::size_t kMaxShown = 36;
        std::string out;
        for (unsigned char c : id.substr(0, kMaxShown)) {
            out += (c >= 0x20 && c < 0x7f) ? static_cast<char>(c) : '?';
        }
        if (id.size() > kMaxShown) {
            out += "...";
        }
        return out;
    }
    WaitingResponse() = default;
public:
    WaitingResponse(const WaitingResponse&) = delete;
    const WaitingResponse& operator=(WaitingResponse) = delete;

    static WaitingResponse &Instance()
    {
        static WaitingResponse instance;
        return instance;
    }

    // FD-7756 (Unit 515 F-002): a peer that never answers must not park the caller
    // -- and whatever lock it holds -- forever. An unanswered query yields an empty
    // object after this long; callers already treat missing fields as "false".
    static constexpr std::chrono::seconds kResponseTimeout{ 30 };
    // For waits issued while MVPUI::stateAcquire is held (SetData / SetImage run inside
    // ChangeState): the backend answers in milliseconds, so a peer that withholds the
    // answer can stall every other state transition for at most this long.
    static constexpr std::chrono::seconds kStateLockedTimeout{ 3 };

    json11::Json::object Waiting(const std::string &message_type, json11::Json::object data = {},
            std::chrono::milliseconds timeout = kResponseTimeout)
    {
        std::string msg_id = Utils::MakeUuid();
        EntryPromise pro{};
        std::future<json11::Json::object> response_fr_ui = pro.get_future();
        WaitingResponse::Add(msg_id, std::move(pro));

        json11::Json::object ret{};
        // Ask over the connection MsgClient currently holds (null between a close and the
        // next open); a copy cached here would go stale on reconnect.
        auto connection = MsgClient::Instance().GetLiveConnection();
        if (!connection) {
            // Some callers poll in a loop; say this once per outage, not once per call.
            if (!_no_connection_logged.exchange(true)) {
                alwaysLogAsError(simple_format("[WaitingResponse] no backend connection, cannot ask %", message_type), 0, {});
            }
            WaitingResponse::Remove(msg_id);
            return ret;
        }
        _no_connection_logged.store(false);

        //send to UI
        data["msg_id"] = msg_id;
        MsgClient::Message{connection, message_type, data, json11::Json::object{}}.Send();

        if (response_fr_ui.wait_for(timeout) == std::future_status::ready) {
            ret = response_fr_ui.get();
        } else {
            alwaysLogAsError(simple_format("[WaitingResponse] no % response within % ms (msg_id %)", message_type, timeout.count(), msg_id), 0, {});
        }
        WaitingResponse::Remove(msg_id);
        return ret;
    }

    // FD-7756 (Unit 515 F-001): msg_id comes from the peer. An id nobody is waiting
    // for, or one that was already answered, used to throw out of a detached thread
    // and abort the whole daemon. Both are now logged and ignored.
    void UpdateElement(const std::string &msg_id, const json11::Json::object &response)
    {
        std::scoped_lock lck {_resources};
        auto pending = _resources.find(msg_id);
        if (pending == _resources.end()) {
            // msg_id is peer-controlled: log a bounded, printable form, at most once a second.
            if (ShouldLogPeerEvent(_last_unknown_id_log_ms)) {
                alwaysLogAsError(simple_format("[WaitingResponse] ignoring Response for unknown msg_id % (% unknown ids since last report)", LogSafeId(msg_id), _unknown_ids_since_log.exchange(0)), 0, {});
            } else {
                _unknown_ids_since_log.fetch_add(1);
            }
            return;
        }
        try {
            pending->second.set_value(response);
        } catch (const std::future_error &e) {
            if (ShouldLogPeerEvent(_last_duplicate_id_log_ms)) {
                alwaysLogAsError(simple_format("[WaitingResponse] ignoring duplicate Response for msg_id %: % (% duplicates since last report)", LogSafeId(msg_id), e.what(), _duplicates_since_log.exchange(0)), 0, {});
            } else {
                _duplicates_since_log.fetch_add(1);
            }
        }
    }

private:
    void Add(const std::string &msg_id, EntryPromise prom)
    {
        std::scoped_lock lck {_resources};
        _resources[msg_id] = std::move(prom);
    }

    void Remove(const std::string &msg_id)
    {
        std::scoped_lock lck {_resources};
        _resources.erase(msg_id);
    }
};
