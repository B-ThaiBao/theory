#pragma once
#define USE_STANDALONE_ASIO
#define ASIO_STANDALONE
#define ASIO_HAS_STD_ADDRESSOF
#define ASIO_HAS_STD_ARRAY
#define ASIO_HAS_CSTDINT
#define ASIO_HAS_STD_SHARED_PTR
#define ASIO_HAS_STD_TYPE_TRAITS

#include "../xplat/3rdparty/Simple-WebSocket-Server/client_ws.hpp"
#include "../xplat/3rdparty/json11/json11.hpp"
#include "../xplat/utils/StringUtils.h"
#include "../xplat/utils/Logging.h"
#include "Utils.h"
#include "engine.h"
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <iostream>
#include <functional>

using namespace std;

class MsgClient
{
public:
    using WsClient = SimpleWeb::SocketClient<SimpleWeb::WS>;
    using pConnection = std::shared_ptr<WsClient::Connection>;
private:
    // FD-7756: written by on_open / on_close on the socket thread, read by every worker that
    // asks the backend something (WaitingResponse). Always go through the mutex.
    mutable std::mutex _connectionMutex;
    pConnection _connection;
    // FD-7756: bound on concurrently running message handlers (the backend sends a few dozen
    // message types; a real session never has more than a handful in flight).
    static constexpr int kMaxInFlightHandlers = 64;
    std::atomic<int> _in_flight_handlers{ 0 };
    // FD-7756.1: run on the worker thread after a handler threw and was caught, so the application
    // can undo what the handler left half-done (the LCD state lock, see MVPUI).
    std::function<void()> _onHandlerAborted;
    std::atomic<long long> _last_drop_log_ms{ 0 };
    std::atomic<int> _dropped_since_log{ 0 };

    bool ShouldLogDropped() {
        const long long now = std::chrono::steady_clock::now().time_since_epoch() / std::chrono::milliseconds(1);
        long long last = _last_drop_log_ms.load();
        return (now - last >= 1000) && _last_drop_log_ms.compare_exchange_strong(last, now);
    }

public:
    MsgClient(const MsgClient&) = delete;
    const MsgClient& operator=(MsgClient) = delete;

    void SetHandlerAbortedHook(std::function<void()> hook) {
        _onHandlerAborted = std::move(hook);
    }

    void SendMessage(pConnection connection, const std::string &msg_type, const json11::Json::object &payload) const
    {

        json11::Json::object msg{{"msg_type", msg_type}, {"payload", payload}};
        auto out = json11::Json(msg).dump() + "\n\n";
        connection->send(out, [connection](const SimpleWeb::error_code &ec)
                         {
            if (ec) {
                std::cerr << simple_format("Server: Error sending message. Error: %, error message: %", ec.value(), ec.message());
                logError(simple_format("Server: Error sending message. Error: %, error message: %", ec.value(), ec.message()), ec.value());
            } });
    }

    void SendToAllConnection(const std::string &msg_type, const json11::Json::object &payload){
        if(auto connection = GetLiveConnection()){
            SendMessage(connection, msg_type, payload);
        }
    }

    static MsgClient &Instance()
    {
        static MsgClient self;
        return self;
    }
    struct Message
    {
        using MsgType = std::string;

        pConnection connection;
        MsgType type;
        json11::Json::object inPayload;
        json11::Json::object outPayload;

        void Send() const { Instance().SendMessage(connection, type, inPayload); }
    };

    using HandlerFuncType = std::function<void(Message)>;
    using HandlersMap = std::unordered_map<Message::MsgType, HandlerFuncType>;
    HandlersMap _handlers;

    void AddHandlers(HandlersMap handlers)
    {
        _handlers.insert(handlers.begin(), handlers.end());
    }

    // The connection currently open to the backend, or null between a close and the next open.
    pConnection GetLiveConnection() const {
        std::lock_guard<std::mutex> lock(_connectionMutex);
        return _connection;
    }

    void Init() {
        while (!Connect()) {
            std::this_thread::sleep_for(std::chrono::seconds(5));
        }
    }

    bool Connect() {
        WsClient client("localhost:8081/ws");

        client.on_message = [this](shared_ptr<WsClient::Connection> connection, shared_ptr<WsClient::InMessage> in_message) {
            auto payload_str = in_message->string();
            std::string err;
            auto json = json11::Json::parse(payload_str, err).object_items();
            //cout << "Client: Message received: \"" << json["msg_type"].string_value() << "\"" << endl;
            //[real work]
            auto msg_type = json["msg_type"].string_value();
            if (_handlers.count(msg_type) <= 0) {
                return;
            }

            std::vector<std::string> message_types{
                "NotifyLcdOnUiDashboard",
                // "NotifyLcdOnUiEnginesPage", // By default user will be landed on engine page
                "NotifyLcdOnUiDisksPage",
                "ReportList",
                "GetAllWorkFlow",
                "NotifyLcdOnUiSettings",
            };

            if (bool is_navigation_message = std::any_of(
                        message_types.begin(),
                        message_types.end(),
                        [&msg_type](const auto &ele) { return (ele == msg_type); });
                    is_navigation_message) {
                Engine::get_singleton()->set_navigation(true);
            }

            auto payload = json["payload"].object_items();
            alwaysLogAsInfo("wsclient msg_type", 0, msg_type);
            // FD-7756: "Response" only fulfils a pending WaitingResponse promise. Run it right
            // here on the socket thread so it never competes for handler slots -- otherwise a
            // peer that fills the budget with blocking handlers could also starve the very
            // answers those handlers are waiting for.
            if (msg_type == "Response") {
                try {
                    _handlers.at(msg_type)({ connection, msg_type, json11::Json::object{}, payload });
                } catch (const std::exception &e) {
                    alwaysLogAsError(simple_format("[wsclient] Response handler threw: %", e.what()), 0, {});
                } catch (...) {
                    alwaysLogAsError("[wsclient] Response handler threw an unknown exception", 0, {});
                }
                return;
            }

            // One detached thread per message, but never more than kMaxInFlightHandlers at once.
            const auto running = _in_flight_handlers.fetch_add(1, std::memory_order_relaxed) + 1;
            if (running > kMaxInFlightHandlers) {
                _in_flight_handlers.fetch_sub(1, std::memory_order_relaxed);
                // A flood takes this branch for every frame: report once a second with a count.
                if (ShouldLogDropped()) {
                    alwaysLogAsError(simple_format("[wsclient] dropping %, % handlers already running (% dropped since last report)", msg_type, running - 1, _dropped_since_log.exchange(0)), 0, {});
                } else {
                    _dropped_since_log.fetch_add(1);
                }
                return;
            }
            // std::thread's constructor and detach() can both throw std::system_error. Keep the
            // thread named so a failure after construction can be joined instead of destroying a
            // joinable std::thread, which would be std::terminate for the daemon.
            std::thread worker;
            try {
                worker = std::thread([this, connection, msg_type, payload]() {
                    struct ReleaseSlot {
                        std::atomic<int> *slots;
                        ~ReleaseSlot() { slots->fetch_sub(1, std::memory_order_relaxed); }
                    } release_slot{ &_in_flight_handlers };
                    // FD-7756 (Unit 515 F-001): an exception escaping a detached thread is
                    // std::terminate for the whole daemon. One bad message from the peer must
                    // never take the LCD down, so every handler runs inside a catch-all.
                    try {
                        auto handler = _handlers.at(msg_type);
                        handler({ connection, msg_type, json11::Json::object{}, payload });
                    } catch (const std::exception &e) {
                        alwaysLogAsError(simple_format("[wsclient] handler for % threw: %", msg_type, e.what()), 0, {});
                        if (_onHandlerAborted) _onHandlerAborted();
                    } catch (...) {
                        alwaysLogAsError(simple_format("[wsclient] handler for % threw an unknown exception", msg_type), 0, {});
                        if (_onHandlerAborted) _onHandlerAborted();
                    }
                });
                worker.detach();
            } catch (const std::exception &e) {
                alwaysLogAsError(simple_format("[wsclient] cannot start a handler thread for %: %", msg_type, e.what()), 0, {});
                if (worker.joinable()) {
                    worker.join(); // the thread exists and will release the slot itself
                } else {
                    _in_flight_handlers.fetch_sub(1, std::memory_order_relaxed);
                }
            }
        };

        client.on_open = [&](shared_ptr<WsClient::Connection> connection) {
            cout << "wsclient is now connected to the backend" << endl;
            std::lock_guard<std::mutex> lock(_connectionMutex);
            _connection = connection;
        };

        client.on_close = [this](shared_ptr<WsClient::Connection> connection, int status, const string & /*reason*/) {
            cout << "Client: Closed connection with status code " << status << endl;
            // FD-7756: forget the closed connection so nobody keeps sending into it and waiting
            // for answers that can never come.
            std::lock_guard<std::mutex> lock(_connectionMutex);
            if (_connection == connection) {
                _connection.reset();
            }
        };

        // See http://www.boost.org/doc/libs/1_55_0/doc/html/boost_asio/reference.html, Error Codes for error code meanings
        client.on_error = [&](shared_ptr<WsClient::Connection> /*connection*/, const SimpleWeb::error_code &ec) {
            if (ec == asio::error::connection_refused) {
                cout << "Client: Error: Connection refused (" << ec << "), retrying..." << endl;
                client.io_service->stop();
            } else {
                cout << "Client: Error: " << ec << ", error message: " << ec.message() << endl;
            }
        };

        client.start();
        return false;
    }

private:
    MsgClient() = default;
};
