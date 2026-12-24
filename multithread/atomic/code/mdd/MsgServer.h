#pragma once
#define USE_STANDALONE_ASIO
#define ASIO_HAS_STD_ADDRESSOF
#define ASIO_HAS_STD_ARRAY
#define ASIO_HAS_CSTDINT
#define ASIO_HAS_STD_SHARED_PTR
#define ASIO_HAS_STD_TYPE_TRAITS

#include "../xplat/3rdparty/Simple-WebSocket-Server/server_ws.hpp"
#include "../xplat/utils/Logging.h"
#include "../xplat/utils/json11help.h"
#include "SerialExecutor.h"
#include "Utils.h"
#include "settings/configuration.h"
#include <algorithm>
#include <atomic>
#include <list>
class MsgServer {
public:
    // FD-7754 (Unit 515 F-017): the WebSocket boundary used to accept frames of any
    // size and start one unbounded detached thread per recognised message.
    static constexpr std::size_t kMaxInboundMessageBytes = 64u << 20; // 64 MiB
    static constexpr int kMaxInFlightHandlers = 256;
    // Aggregate payload bytes held by running handlers: the per-frame and per-handler caps
    // alone would still let 256 slow handlers pin 256 x 64 MiB.
    static constexpr std::size_t kMaxInFlightBytes = 512u << 20; // 512 MiB

    using WsServer = SimpleWeb::SocketServer<SimpleWeb::WS>;
    using pConnection = std::shared_ptr<WsServer::Connection>;
    using pInMessage = std::shared_ptr<WsServer::InMessage>;
    using ErrHandleFunc = void (*)(json11::Json);

    static MsgServer &Instance() {
        static MsgServer self;
        return self;
    }

    void InitExceptionHandler(ErrHandleFunc handler) {
        ErrorHandler = handler;
    }

    struct Message {
        typedef std::string MsgType;

        pConnection connection;
        MsgType type;
        json11::Json::object inPayload;
        json11::Json::object outPayload;

        //void Send() { Instance().SendMessage(connection, type, outPayload); }
        void Send() {
            for (auto &connection : Instance().get_connections()) {
                Instance().SendMessage(connection, type, outPayload);
            }
        }
    };

    using HandlerFuncType = void (*)(Message);
    typedef std::unordered_map<Message::MsgType, HandlerFuncType> HandlersMap;

    void AddHandlers(HandlersMap handlers) {
        _handlers.insert(handlers.begin(), handlers.end());
    }

    uint16_t GetPort() { return _port; }

    static std::pair<json11::Json, std::string>
    ParseJson(std::shared_ptr<std::istream> inMessage) {
        using namespace std;
        using namespace json11;

        // FD-7754: the transport already refuses frames above kMaxInboundMessageBytes
        // (Config::max_message_size in Init()), so this is only a belt-and-braces check
        // done before the payload is copied out of the socket buffer.
        const auto buffered = (inMessage && inMessage->rdbuf()) ? inMessage->rdbuf()->in_avail() : std::streamsize{ 0 };
        if (buffered > static_cast<std::streamsize>(kMaxInboundMessageBytes)) {
            logError(simple_format("MsgServer:ParseJson: message of % bytes exceeds the % byte limit", buffered, kMaxInboundMessageBytes), 0);
            return { {}, { "Message too large" } };
        }
        stringstream ss;
        ss << inMessage->rdbuf();

        const auto &in = ss.str();
        string err;
        auto json = Json::parse(in, err);
        if (!err.empty() || !(json.is_object() || json.is_array())) {
            // Never log the frame itself: it is untrusted and may carry a credential.
            logError(simple_format("MsgServer:ParseJson: Error parsing json message: % (% bytes)", err, in.size()), 0);
            return { {}, { "Message format error. Expected JSON. Error: " + err + " input: " + in.substr(0, 40) } };
        }
        return { json, {} };
    }

    // FD-7754 (Unit 515 F-017, follow-up): a request the admission budget could not run is
    // answered with this dedicated message type, never under the request's own msg_type. Every
    // UI handler is keyed by msg_type and reads the fields of its normal success payload, so a
    // {success:false} answer under the request's type is misread as an outcome that never
    // happened or dereferences a field the reply does not carry (RefreshMediaList). A client
    // that does not know the type ignores it. Same contract as AuthorizationGate::SendRefusal.
    // Payload: {success:false, request:<refused msg_type>, error}.
    static constexpr const char *kServerBusyMessageType = "ServerBusy";

    void SendServerBusy(pConnection connection, const std::string &request, const char *error) {
        SendMessage(connection, kServerBusyMessageType,
                    json11::Json::object{ { "success", false }, { "request", request }, { "error", error } });
    }

    void SendMessage(pConnection connection, std::string msg_type, json11::Json::object payload) {
        if (msg_type == "ScanFinished") {
            _just_done_scan = true;
        }

        if (connection == nullptr) {
            SendToAllConnection(msg_type, payload);
            return;
        }
        json11::Json::object msg{ { "msg_type", msg_type }, { "payload", payload } };

        auto out = json11::Json(msg).dump() + "\n\n";
        if (msg_type == "HostMediaStatus" /*|| msg_type == "TriggerCustomScan" || msg_type == "UpdateEngineStatusWhileScanning"*/) {
            // #ifdef MDD_DEBUG
            // std::cout << simple_format("[debug] %: ", msg_type) << json11::Json(payload).dump() << endl;
            // #endif
            alwaysLogAsInfo("BE----->UI", 0, msg);
        }
        connection->send(out, [connection, this](const SimpleWeb::error_code &ec) {
            if (ec) {
                std::cerr << simple_format("Server: Error sending message. Error: %, error message: %", ec.value(), ec.message());
                logError(simple_format("Server: Error sending message. Error: %, error message: %", ec.value(), ec.message()), ec.value());
            }
        });
    }

    void WaitOnServerQuit() { _serverThread.join(); }

    static void SendToAllConnection(std::string msgType, const json11::Json::object &outPayload) {
        // for(auto& connection : Instance().get_connections()){
        //     Message{connection, msgType, json11::Json::object(), outPayload}.Send();
        // }
        Message{ nullptr, msgType, json11::Json::object(), outPayload }.Send();
    }

    std::unordered_set<pConnection> get_connections() {
        auto &endpoint = _server.endpoint["^/ws/?$"];
        return endpoint.get_connections();
    }

private:
    std::thread _serverThread;
    WsServer _server;
    uint16_t _port;
    HandlersMap _handlers;
    ErrHandleFunc ErrorHandler;
    bool _just_done_scan = false;
    std::atomic<int> _in_flight_handlers{ 0 }; // FD-7754
    std::atomic<std::size_t> _in_flight_bytes{ 0 }; // FD-7754
    SerialExecutor _settings_writes; // FD-8221

    MsgServer() { Init(); }

    /* FD-8221: settings writes run one at a time, in arrival order. On a thread each, an older
     * SetSettings could finish last and overwrite the newer one the operator saved after it. */
    static bool IsSettingsWrite(const std::string &msg_type) {
        return msg_type == "SetSettings" || msg_type == "RevertSettings";
    }

    void OnJsonMessage(pConnection connection, json11::Json jsonIn, std::size_t frame_bytes = 0) {
        auto json = jsonIn.object_items();
        auto msg_type = json["msg_type"].string_value();
        // Messages impacting to Navigation mechanism  should be considerred to add into exclude_msg
        std::vector<std::string> exclude_msg{ "Session",
            "ListEngines",
            "GetRaidData",
            "SetEulaSampleSharing",
            "CheckForUpdate",
            "EngineStatus",
            "ExitApp",
            "MDDEngineStatus",
            "NotifyLcdShowSetupModal",
            "NotifyLcdOnUiEnginesPage",
            "Enterprise",
            "CheckEnginesOutdated",
            "GetListLocalTimezone",
            "UpdateSystemTime",
            "SetEpochTime",
            "SetTimeZone",
            "ReportNameList",
            "CanUpdateEngine" };
        auto excluded = std::any_of(
                exclude_msg.begin(), exclude_msg.end(),
                [&msg_type](const auto &ele) { return (ele == msg_type); });
        if (Configuration::Instance()->IsAutomationEnable() && !excluded) {
            logError(simple_format("[SetNavigation] %", msg_type), 0);
            Configuration::Instance()->SetNavigation(true);
        }
        bool is_notify = msg_type.find("Notify", 0) == 0; // starts with "Notify"
        bool is_results = (msg_type == "Results");
        bool is_workflow = (msg_type == "GetAllWorkFlow");

        bool should_remove_files = _just_done_scan && (is_notify || is_results || is_workflow);

        if (should_remove_files) {
            Utils::RemoveFile("/efi/scans.json");
            Utils::RemoveFile("/data/scans.json");
            _just_done_scan = false;
        }
        auto payload = json["payload"].object_items();
        traceInfo(simple_format("Recieved message % ", msg_type), 0);

        if (_handlers.count(msg_type) <= 0) {
            logError(simple_format("closing connection no handler for message %", msg_type), {});
            //connection->send_close(1006, json11::Json(json11::Json::object{ { "error", "no handler for request" } }).dump());
            return;
        }

        auto handler = _handlers[msg_type];

        // FD-7754: "Response" answers a handler blocked in WaitingResponse. Run it right here
        // on the socket thread: it only fulfils a promise and forwards the payload, so it needs
        // no thread of its own, cannot be starved by any admission budget, and cannot pile up.
        if (msg_type == "Response") {
            try {
                handler({ connection, msg_type, payload });
            } catch (const std::exception &e) {
                alwaysLogAsError(simple_format("MsgServer: Response handler threw: %", e.what()), 0, {});
            } catch (...) {
                alwaysLogAsError("MsgServer: Response handler threw an unknown exception", 0, {});
            }
            return;
        }

        // Admit at most kMaxInFlightHandlers concurrently running handlers holding at most
        // kMaxInFlightBytes of payload between them.
        const auto running = _in_flight_handlers.fetch_add(1, std::memory_order_relaxed) + 1;
        const auto bytes_held = _in_flight_bytes.fetch_add(frame_bytes, std::memory_order_relaxed) + frame_bytes;
        if (running > kMaxInFlightHandlers || bytes_held > kMaxInFlightBytes) {
            _in_flight_handlers.fetch_sub(1, std::memory_order_relaxed);
            _in_flight_bytes.fetch_sub(frame_bytes, std::memory_order_relaxed);
            alwaysLogAsError(simple_format("MsgServer: refusing %, % handlers running holding % bytes", msg_type, running - 1, bytes_held - frame_bytes), 0, {});
            SendServerBusy(connection, msg_type, "Server busy, too many concurrent requests");
            return;
        }

        try {
            auto run = [this, handler, connection, msg_type, payload, frame_bytes, ErrorFunc = ErrorHandler] {
                struct ReleaseSlot {
                    MsgServer *server;
                    std::size_t bytes;
                    ~ReleaseSlot() {
                        server->_in_flight_handlers.fetch_sub(1, std::memory_order_relaxed);
                        server->_in_flight_bytes.fetch_sub(bytes, std::memory_order_relaxed);
                    }
                } release_slot{ this, frame_bytes };
#ifdef MDD_DEBUG
            handler({ connection, msg_type, payload });
#else
            try {
                handler({ connection, msg_type, payload });
            } catch (std::exception &e) {
                if (nullptr != ErrorFunc) {
                    json11::Json::object errorMsg;
                    errorMsg["msg_type"] = msg_type;
                    errorMsg["payload"] = payload;
                    errorMsg["error"] = e.what();
                    alwaysLogAsError("Handle exception", 0, json11::Json(errorMsg));
                    ErrorFunc(json11::Json(errorMsg));
                }
            } catch (...) {
                if (nullptr != ErrorFunc) {
                    json11::Json::object errorMsg;
                    errorMsg["msg_type"] = msg_type;
                    errorMsg["payload"] = payload;
                    errorMsg["error"] = "Exception is undefined";
                    alwaysLogAsError("Handle exception", 0, json11::Json(errorMsg));
                    ErrorFunc(json11::Json(errorMsg));
                }
            }
#endif
            };
            if (IsSettingsWrite(msg_type)) {
                _settings_writes.Post(std::move(run));
            } else {
                std::thread(std::move(run)).detach();
            }
        } catch (const std::exception &e) {
            // Starting or queueing the handler failed (resource exhaustion): give the reservation back
            // and tell the client, so it is not left waiting on a handler that never ran.
            _in_flight_handlers.fetch_sub(1, std::memory_order_relaxed);
            _in_flight_bytes.fetch_sub(frame_bytes, std::memory_order_relaxed);
            alwaysLogAsError(simple_format("MsgServer: cannot start a handler thread for %: %", msg_type, e.what()), 0, {});
            SendServerBusy(connection, msg_type, "Server busy, cannot start a worker for this request");
        }
    }

    static void OnMessageDisp(pConnection connection, pInMessage inMessage) {
        Instance().OnMessage(connection, inMessage);
    }

    void OnMessage(pConnection connection, pInMessage inMessage) {
        auto jsonIn = ParseJson(inMessage);
        if (!jsonIn.second.empty()) {
            logError(simple_format("closing connection OnMessage %", inMessage), {});
            //connection->send_close(1003, jsonIn.second);
            json11::Json::object payload{ { "msg_type", "[server ----> client: connection establish failed]" } };
            connection->send(json11::Json(payload).dump(), [connection, this](const SimpleWeb::error_code &ec) {
            if (ec) {
                std::cerr << simple_format("Server: Error sending message. Error: %, error message: %", ec.value(), ec.message());
                logError(simple_format("Server: Error sending message. Error: %, error message: %", ec.value(), ec.message()), ec.value());
            } });
            return;
        }
        OnJsonMessage(connection, jsonIn.first, inMessage ? inMessage->size() : 0);
    }

    static SimpleWeb::StatusCode OnHandshake(pConnection connection, SimpleWeb::CaseInsensitiveMultimap &) {
        auto remote = connection->remote_endpoint_address();
        auto remote_port = connection->remote_endpoint_port();
        if (!(remote == "127.0.0.1" || remote == "::ffff:127.0.0.1" || remote == "::1" || remote == "169.254.100.1"))
            return SimpleWeb::StatusCode::client_error_not_acceptable;

        //return SimpleWeb::StatusCode::success_ok;
        return SimpleWeb::StatusCode::information_switching_protocols; // Upgrade to websocket
    }

    void Init() {
        try {
            _server.config.address = "0.0.0.0";
            _server.config.port = 8081;
            // FD-7754: oversized frames are rejected by the transport (connection closed)
            // before they are buffered, instead of after a full copy into memory.
            _server.config.max_message_size = kMaxInboundMessageBytes;
            auto &ws = _server.endpoint["^/ws/?$"];
            ws.on_handshake = OnHandshake;
            ws.on_message = OnMessageDisp;
            _serverThread = std::move(thread([this]() {
                _server.start(nullptr);
            }));
        } catch (std::exception &e) {
            std::cerr << "MsgServer: Caught Exception : " << e.what() << std::endl;
            logError(simple_format("MsgServer: Caught Exception : %", e.what()), 0);
            throw;
        } catch (...) {
            std::exception_ptr p = std::current_exception();
            std::cerr << "MsgServer: Caught Exception : " << (p ? p.__cxa_exception_type()->name() : "nullptr") << std::endl;
            logError(simple_format("MsgServer: Caught Exception"), 0);
            throw;
        }
    }
};
