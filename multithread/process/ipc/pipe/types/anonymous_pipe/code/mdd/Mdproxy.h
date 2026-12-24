#pragma once

namespace MdproxyConst {
static const char __serverDelimiter[] = "\t\n\t\n";
#ifdef _WIN32
static const char __clientDelimiter[] = "\t\r\n\t\r\n";
#else
static const char __clientDelimiter[] = "\t\n\t\n";
#endif
} //namespace MdproxyConst

#include "../utils/Logging.h"
#include "../utils/Timer.h"
#include "../utils/json11help.h"

//
#ifdef __APPLE__
#include "../oesis/mac/inc/wa_api.h"
#include "../oesis/mac/inc/wa_api_error_codes.h"
#include "../oesis/mac/inc/wa_api_invoke_method.h"
#elif __linux__
#include "../oesis/linux/inc/wa_api.h"
#include "../oesis/linux/inc/wa_api_error_codes.h"
#include "../oesis/linux/inc/wa_api_invoke_method.h"
#elif _MSC_VER
#include "../oesis/win/V4/inc/libwavmodapiex.h"
#include "../oesis/win/V4/inc/wa_api.h"
#include "../oesis/win/V4/inc/wa_api_error_codes.h"
#include "../oesis/win/V4/inc/wa_api_invoke_method.h"
#endif

#include <fstream>
#include <future>
#include <set>
#include <streambuf>
#include <thread>
#include <unordered_set>

using namespace std;
using namespace json11;

class Mdproxy {
public:
    class Event {
    public:
        enum class EventType { general = 0,
            insert = 4,
            infection = 80,
            removal = 6 };
        json11::Json::object _jobMsg;
        virtual void eventMsg(const json11::Json::object &) = 0;
        virtual ~Event() {}
    };

    static Mdproxy *makeInstance(json11::Json settings, json11::Json proxySettings);
    virtual bool deinit() = 0;

    static Mdproxy *getInstance(json11::Json settings, json11::Json proxySettings);
    void release();
    virtual json11::Json getInitInfo() = 0;

    static bool isAsync(const json11::Json::object &json_in) {
        return (json_in.count("input") > 0) && (json_in.at("input").object_items().count("async_job") > 0) && json_in.at("input").object_items().at("async_job").bool_value();
    }

    static bool isMethod(const json11::Json::object &json_in, int method) {
        if (json_in.count("input") <= 0)
            return false;
        auto &input = json_in.at("input").object_items();
        return input.count("method") > 0 && input.at("method").int_value() == method;
    }

    static bool makeAsync(json11::Json::object &json_in, wa_int handlerId) {
        if (json_in.count("input") <= 0)
            return false;

        json11::Json::object input(json_in.at("input").object_items());
        input["async_job"] = true;

        json_in = { { "input", input }, { "handler_id", handlerId } };
        return true;
    }

    json11::Json _proxySettings;

    virtual bool IsAlive() = 0;
    virtual void invoke(Mdproxy::Event::EventType eventType, Event *eventObj, LogLevel level = LogLevel::trace) = 0;
    virtual json11::Json::object invoke(const json11::Json::object &json_in, std::function<void(const json11::Json::object &)> f, LogLevel level = LogLevel::trace) = 0;
    virtual json11::Json::object invoke(const json11::Json::object &json_in, Event *eventObj, LogLevel level = LogLevel::trace) = 0;
    virtual json11::Json::object invokeBlocking(const json11::Json::object &json_in, LogLevel level = LogLevel::trace) = 0; // will block async requests
    virtual json11::Json::object invokeSync(const json11::Json::object &json_in, LogLevel level = LogLevel::trace) = 0;

    static wa_int ErrorLibNotLoaded(std::string &json_out) {
        json11::Json::object v4;
        v4["err"] = "Libaray not found";
        json_out = json11::Json(v4).dump();
        return -1;
    }

protected:
    Mdproxy(){};
    virtual ~Mdproxy(){};
    static Mdproxy *_Instance;
};
