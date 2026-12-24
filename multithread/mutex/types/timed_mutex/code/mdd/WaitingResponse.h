#pragma once

#include "../xplat/3rdparty/json11/json11.hpp"
#include "../xplat/3rdparty/yaml-cpp/include/yaml-cpp/yaml.h"
#include "../xplat/utils/HashUtils.h"
#include "MdCoreFuncs.h"
#include "MsgServer.h"
#include "SignYml.h"
#include "database/database.h"

#include <chrono>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>

using namespace std;

class WaitingResponse {
    using EntryPromise = std::promise<json11::Json::object>;
    class ResourceEx : public std::mutex, public std::unordered_map<std::string, EntryPromise> {};

private:
    ResourceEx _resources;
    MsgServer::pConnection _connection;
    WaitingResponse() = default;

public:
    WaitingResponse(const WaitingResponse &) = delete;
    const WaitingResponse &operator=(WaitingResponse) = delete;

    static WaitingResponse &Instance() {
        static WaitingResponse instance;
        return instance;
    }

    void SetConnection(MsgServer::pConnection connection) {
        _connection = connection; //not thread-safe
    }
    MsgServer::pConnection GetConnection() const {
        return _connection;
    }

    json11::Json::object Waiting(std::string message_type, json11::Json::object data = {}) {
        // This call will block thread if promise isn't fulfilled
        std::string msg_id = Utils::MakeUuid();
        EntryPromise pro{};
        std::future<json11::Json::object> response_fr_ui = pro.get_future();
        WaitingResponse::Add(msg_id, std::move(pro));

        //send to UI
        data["msg_id"] = msg_id;
        MsgServer::Message{ _connection, message_type, json11::Json::object{}, data }.Send();

        auto ret = response_fr_ui.get();
        WaitingResponse::Remove(msg_id);
        return ret;
    }

    /* FD-2454: Waiting() for a question nobody may be in front of the screen to
     * answer yet. Waiting() blocks forever and sends the question once, so a UI
     * that reconnects (it retries every 3 s) never sees it again and a cancelled
     * scan would leave the thread parked. This re-sends the question, under the
     * same msg_id, every `resend`, and gives up -- returning nullopt -- as soon as
     * `abort` says the answer is no longer wanted. */
    std::optional<json11::Json::object> WaitingUntil(const std::string &message_type, json11::Json::object data,
            const std::function<bool()> &abort, std::chrono::seconds resend = std::chrono::seconds(15)) {
        const std::string msg_id = Utils::MakeUuid();
        EntryPromise pro{};
        std::future<json11::Json::object> response_fr_ui = pro.get_future();
        WaitingResponse::Add(msg_id, std::move(pro));
        data["msg_id"] = msg_id;

        auto next_send = std::chrono::steady_clock::now();
        for (;;) {
            if (abort && abort()) {
                WaitingResponse::Remove(msg_id);
                return std::nullopt;
            }
            if (std::chrono::steady_clock::now() >= next_send) {
                MsgServer::Message{ _connection, message_type, json11::Json::object{}, data }.Send();
                next_send = std::chrono::steady_clock::now() + resend;
            }
            if (response_fr_ui.wait_for(std::chrono::seconds(1)) == std::future_status::ready) {
                auto ret = response_fr_ui.get();
                WaitingResponse::Remove(msg_id);
                return ret;
            }
        }
    }

    /* A promise can be resolved once. Every duplicate Response for the same
     * msg_id used to throw out of here -- and because each MsgServer handler runs
     * on its own thread, that exception hit the catch-all and reached the user as
     * "Internal error. Please generate support package!" with nothing naming the
     * real cause.
     *
     * The old code looked the entry up with find() OUTSIDE the lock and then
     * indexed it with at() inside, so there were two ways to fail:
     *   - Remove() erases the entry between the find() and the at() -> at()
     *     throws std::out_of_range;
     *   - the second Response wins the lock before the waiter's Remove() runs ->
     *     set_value() throws std::future_error("promise already satisfied").
     * The unsynchronised find() racing Add()/erase() on an unordered_map was also
     * a data race in its own right.
     *
     * Lock first, look up once, and treat a duplicate as a no-op: the first
     * answer already unblocked the waiter, so there is nothing left to do. */
    void UpdateElement(std::string msg_id, json11::Json::object response) {
        std::lock_guard<std::mutex> lck(_resources);
        auto iter = _resources.find(msg_id);
        if (iter == _resources.end()) {
            alwaysLogAsInfo("WaitingResponse: no pending request for msg_id, ignoring", 0, msg_id);
            return;
        }
        try {
            iter->second.set_value(response);
        } catch (const std::future_error &e) {
            /* Already answered -- a repeated click, or a second client (since
             * FD-5636 the UI and the SMC phone both reach MsgServer). */
            alwaysLogAsInfo(simple_format("WaitingResponse: duplicate response for msg_id %, ignoring: %", msg_id, e.what()), 0, {});
        }
    }

private:
    void Add(std::string msg_id, EntryPromise prom) {
        std::lock_guard<std::mutex> lck(_resources);
        _resources[msg_id] = std::move(prom);
    }

    void Remove(std::string msg_id) {
        std::lock_guard<std::mutex> lck(_resources);
        _resources.erase(msg_id);
    }
};
