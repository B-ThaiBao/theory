#pragma once

#include "../utils/Logging.h"
#include "../utils/StringUtils.h"
#include "../utils/Timer.h"
#include "../utils/atomic_container.h"
#include "../utils/json11help.h"
#include "Mdproxy.h"
#include "MdproxyShared.h"

#ifdef __APPLE__
#include "../oesis/mac/inc/wa_api.h"
#include "../oesis/mac/inc/wa_api_error_codes.h"
#include "../oesis/mac/inc/wa_api_invoke_method.h"
#elif __linux__
#include "../oesis/linux/inc/wa_api.h"
#include "../oesis/linux/inc/wa_api_error_codes.h"
#include "../oesis/linux/inc/wa_api_invoke_method.h"
#elif _MSC_VER
#include "../oesis/win/V4/inc/wa_api.h"
#include "../oesis/win/V4/inc/wa_api_error_codes.h"
#include "../oesis/win/V4/inc/wa_api_invoke_method.h"
#endif

#include <cassert>
#include <fstream>
#include <future>
#include <set>
#include <streambuf>
#include <thread>
#include <unordered_set>

using namespace std;
using namespace json11;

class MdproxyImpl : public Mdproxy {
protected:
    atomic<bool> _stopInvokes{ false };

    class SyncEvent : public Mdproxy::Event {
        SyncEvent() = default;
        SyncEvent(const SyncEvent &) = delete;
        SyncEvent &operator=(const SyncEvent &) = delete;

        MdproxyImpl &_parent;

    public:
        promise<bool> _done;
        json11::Json::object &_result;

        SyncEvent(MdproxyImpl &parent, json11::Json::object &result) :
                _parent{ parent }, _result{ result } {}

        virtual void eventMsg(const json11::Json::object &response) {
            _result = response;
            _done.set_value(true);
        }
    };

    Json::object makeError(int num, std::string msg) { return Json::object{ { "errors", Json::array{ Json::object{ { "error", num }, { "msg", msg } } } } }; }

    const Json::object invokeRaw(const Json::object &json_in, LogLevel level) {
        if (_stopInvokes)
            return makeError(WAAPI_ERROR_NOT_INITIALIZED, "Shutting down");

        if (level != LogLevel::none)
            traceJson("invoke json_in", json_in);
        string raw_json_out;
        wa_int ret = invoke(Json(json_in).dump().c_str(), raw_json_out);
        auto json_out = raw_json_out.size() > 0 ? json11::JsonParse(raw_json_out) : makeError(ret, "invoke failed");

        if (!WAAPI_SUCCESS(ret) || ret == WAAPI_ERROR_COMPONENT_METHOD_NOT_IMPLEMENTED)
            logWrite(LogLevel::error, ret, "Wa Invoke Error", Json::object({ { "json_in", json_in }, { "json_out", json_out } }));
        else if (level != LogLevel::none)
            logWrite(level, ret, "invoke json_out", json_out);

        return json_out.object_items();
    }

    virtual void invoke(Mdproxy::Event::EventType eventType, Event *eventObj, LogLevel level = LogLevel::trace) override {
        if (_stopInvokes)
            return;

        _numberedEvents[eventType].push_back(eventObj);
    }

    virtual json11::Json::object invoke(const json11::Json::object &json_in, std::function<void(const json11::Json::object &)> f, LogLevel level = LogLevel::trace) override {
        class LambdaEvent : public Mdproxy::Event {
        public:
            LambdaEvent() = delete;
            LambdaEvent(std::function<void(json11::Json::object)> f) :
                    _f(f) {}
            std::function<void(json11::Json::object)> _f;
            virtual void eventMsg(const json11::Json::object &json) override {
                _f(json);
                delete this;
            };
        };

        return invoke(json_in, new LambdaEvent(f), level);
    }

    virtual json11::Json::object invoke(const Json::object &json_in, Event *eventObj, LogLevel level = LogLevel::trace) override {
        Json::object request = json_in;
        if (!makeAsync(request, _handlerId)) {
            auto error = makeError(WAAPI_ERROR_INVALID_JSON, "MakeAsync response json bad");
            error["input"] = request;
            error["result"] = eventObj->_jobMsg;
            eventObj->eventMsg(error);
            return error;
        }

        // commented out until oesis locking issue resolved // _eventsMutex.lock();

        eventObj->_jobMsg = invokeRaw(request, level);

        if (eventObj->_jobMsg.count("result") <= 0 || eventObj->_jobMsg["result"].object_items().count("async_job_id") <= 0) {
            auto error = makeError(WAAPI_ERROR_INVALID_JSON, "MakeAsync response json bad");
            error["input"] = request;
            error["result"] = eventObj->_jobMsg;
            eventObj->eventMsg(error);
            return error;
        }

        std::lock_guard<std::mutex> lock(_eventsMutex);
        auto async_job_id = eventObj->_jobMsg["result"].object_items().at("async_job_id").string_value();
        _events.insert(make_pair(async_job_id, eventObj));

        return eventObj->_jobMsg;
    }

    virtual Json::object invokeBlocking(const Json::object &json_in, LogLevel level = LogLevel::trace) override {
        return invokeRaw(json_in, level);
    }

    virtual json11::Json::object invokeSync(const json11::Json::object &json_in, LogLevel level = LogLevel::trace) override {
        std::promise<json11::Json::object> result;

        auto callback = [&result](const json11::Json::object &jsonResult) {
            result.set_value(jsonResult);
        };

        invoke(json_in, callback, level);

        return result.get_future().get();
    }

    json11::Json _jsonInit;

public:
    MdproxyImpl() = default;
    ~MdproxyImpl() = default;

    virtual bool init(json11::Json settings) = 0;

    virtual wa_int setup(const char *, string &) = 0;
    virtual wa_int invoke(const char *, string &) = 0;
    virtual wa_int teardown() = 0;
    virtual wa_int registerCallback() = 0;
    virtual wa_int unregisterCallback() = 0;

    wa_int _handlerId{ -1 };
    wa_int _handlerFourId{ -1 };
    wa_int _handlerSixId{ -1 };
    map<string, Mdproxy::Event *> _events;
    map<Mdproxy::Event::EventType, vector<Mdproxy::Event *>> _numberedEvents;
    mutex _eventsMutex;
    static atomic_container<map<wa_int, MdproxyImpl *>, mutex> _handlers;

    static void wa_event_handler(wa_wchar *json_event_cstr) { /*	{
                                                                      "event_type" : 0,
                                                                          "handler_id" : number,
                                                                          "result" : { ... }
                                                                  }	*/

        auto json_event = json11::JsonParse(string_cast<string>(json_event_cstr));
        traceJson("wa_event_handler", json_event);

        assert(json_event.is_object());
        if (!json_event.is_object())
            return;

        auto event_type = json_event["event_type"];
        assert(event_type.is_number());
        if (!event_type.is_number())
            return;

        auto event = static_cast<Mdproxy::Event::EventType>(event_type.int_value());
        auto handler_id = json_event["handler_id"].int_value();

        MdproxyImpl *This = (_handlers.size() == 1 ? _handlers.begin() : _handlers.find(handler_id))->second;
        _handlers.unlock();

        if (This == nullptr) {
            traceInfo("wa_event_handler no handler", 0);
            return; // no handler register for this instance
        }

        This->EventHandler(event, json_event);
    }

    void EventHandler(Mdproxy::Event::EventType event_type, Json &json_event) {
        if (_stopInvokes)
            return;

        auto result = json_event["result"].object_items();

        if (result.empty() && json_event.object_items().count("error") > 0)
            result = json_event["error"].object_items();

        auto async_job_id = result["async_job_id"].string_value();

        if (async_job_id.empty() && event_type != Mdproxy::Event::EventType::general) {
            if (_numberedEvents.count(event_type) > 0) {
                for (auto f : _numberedEvents[event_type])
                    f->eventMsg(json_event.object_items());
            }

            return;
        }

        decltype(_events)::value_type::second_type callback;

        while (true) {
            {
                std::lock_guard<std::mutex> lock(_eventsMutex);

                auto callbackIt = _events.find(async_job_id);

                if (callbackIt != _events.end()) {
                    callback = callbackIt->second;
                    _events.erase(callbackIt);
                    break;
                }
            }

            this_thread::yield(); // needed until oesis locking issue resolved
        }

        callback->eventMsg(json_event.object_items());
    }

    bool initializeLocal(json11::Json settings) {
        Json::object trace(settings["config"].object_items());
        trace[string_cast<string>(WAAPI_CONFIG_PASSKEY_KEY)] = ""; // remove key from trace
        trace[string_cast<string>(WAAPI_CONFIG_CUSTOM_METASCAN_ONLINE_KEY)] = ""; // remove key from trace
        traceJson("Oesis config", trace);

        string json_out;

        wa_int return_code = setup(Json(settings).dump().c_str(), json_out);
        _jsonInit = json11::JsonParse(json_out);

        if (!WAAPI_SUCCESS(return_code))
            logWrite(LogLevel::fatal, return_code, "Error on setup.", _jsonInit);
        else
            traceJson("WaSetup result", _jsonInit);

        registerCallback(); // populates _handlerId
        _handlers.insert(make_pair(_handlerId, this));

        return WAAPI_SUCCESS(return_code);
    }

    virtual json11::Json getInitInfo() override { return _jsonInit; }

    virtual bool deinit() override {
        _stopInvokes = true;

        auto error_json = makeError(WAAPI_ERROR_NOT_INITIALIZED, "Shutting down");

        std::lock_guard<std::mutex> lock(_eventsMutex);

        for (auto event : _events)
            event.second->eventMsg(Json(error_json).object_items());

        for (auto events : _numberedEvents) {
            for (auto event : events.second)
                event->eventMsg(error_json);
        }

        return true;
    }

    virtual bool IsAlive() override {
        if (_stopInvokes)
            return false;

        if (getInitInfo().is_null())
            return false;

        return true;
    }
};
