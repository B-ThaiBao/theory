#include <precomp.h>

#ifdef _WIN32
#pragma warning(push, 0)
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>

#include "../utils/os_spec/WinUtils.h"
#endif

#include <assert.h>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <string>

#include "../utils/Closer.h"
#include "../utils/EzCurl.h"
#include "../utils/IsDebuggerPresent.h"
#include "../utils/OsUtils.h"
#include "../utils/StringUtils.h"
#include "../utils/Timer.h"
#include "../utils/json11help.h"
#include "Mdproxy.h"
#include "MdproxyShared.h"
#include "infection/FileResultQuery.h"
#include "infection/JobController.h"

#ifdef _WIN32
#pragma warning(pop)
#pragma warning(3 : 4244) // 'argument': conversion from 'int' to 'uint16_t', possible loss of data
#pragma warning(3 : 4390) // empty controlled statement found; is this the intent ?
#pragma warning(3 : 4706) // assignment within conditional expression
#pragma warning(3 : 4457) // hides function parameteree declaration
#pragma warning(3 : 4456) // hides previous local declaration
#endif

using namespace std;
using namespace json11;

#ifdef _WIN32
HRESULT IsDriveBlocked(wstring volumeId);
#endif

Mdproxy *__localMdproxy = nullptr;

bool PutOutput(FILE *fd, const Json response) {
    bool success = !(std::fputs(response.dump().c_str(), fd) < 0);
    std::fputs(MdproxyConst::__serverDelimiter, fd);
    std::fflush(fd);
    return success;
}

class Async : public Mdproxy::Event {
    static mutex _asyncMutex;
    static set<wstring> _volumes;

public:
    static int _handlerId;

    virtual void eventMsg(const Json::object &response) override {
        const_cast<Json::object &>(response)["handler_id"] = Async::_handlerId;
        traceJson("eventMsg", response);

        std::lock_guard<std::mutex> lock(_asyncMutex);
        PutOutput(stderr, response);

        delete this;
    }

#ifdef _WIN32
    class AutoHandle : public Closer<HANDLE, decltype(CloseHandle), CloseHandle, INVALID_HANDLE_VALUE> {
        using Closer::Closer;
    };
#endif

    class EventFour : public Mdproxy::Event {
    public:
        virtual void eventMsg(const Json::object &response) override {
            const_cast<Json::object &>(response)["handler_id"] = Async::_handlerId;
            traceJson("eventMsg", response);

            std::lock_guard<std::mutex> lock(Async::_asyncMutex);
            PutOutput(stderr, response);
        }
    };

    class EventSix : public Mdproxy::Event {
    public:
        virtual void eventMsg(const Json::object &response) override {
            const_cast<Json::object &>(response)["handler_id"] = Async::_handlerId;
            traceJson("eventMsg", response);

            std::lock_guard<std::mutex> lock(Async::_asyncMutex);
            PutOutput(stderr, response);
        }
    };

    class EventEighty : public Mdproxy::Event {
    public:
        virtual void eventMsg(const json11::Json::object &response) override {
            const_cast<Json::object &>(response)["handler_id"] = Async::_handlerId;
            traceJson("eventMsg", response);

            std::lock_guard<std::mutex> lock(Async::_asyncMutex);

            /* dump to file */
            // time_t now = time(0);
            // char *dt = ctime(&now);
            // std::string now_str = dt;
            // logWrite(LogLevel::info, 0, simple_format("[BEFORE] flush to std::err, time-point: %, time: %", now, now_str), {});
            PutOutput(stderr, response);
            // logWrite(LogLevel::info, 0, simple_format("[AFTER] flush to std::err, time-point: %, time: %", now, now_str), {});
        }

        static bool isInfection(const Json::object &json_in) {
            auto request = json_in;
            return request["input"]["method"].int_value() >= 180000 && request["input"]["method"].int_value() < 180199;
        }

        using JobControllerMethod = Json (JobController::*)(Json);

        static void EventHandlerThread(string job, JobController *infection, JobControllerMethod func, Json json_in) {
            auto response = (infection->*func)(json_in).object_items();
            auto result = response["result"].object_items();
            result["async_job_id"] = job;
            response["result"] = result;
            response["event_type"] = 0; // eventually should use seperate event type: static_cast<int>(EventType::infection)
            response["handler_id"] = -2; // arbitrary proxy handler
            _eventEighty.eventMsg(response);
        }

#ifdef _WIN32
        static void IsBlockedThread(string job, Json json_in) {
            auto request = json_in.object_items();
            auto volumeId = request["input"]["volume_id"].string_value();

            Json::object response;

            string err;
            HRESULT hr = IsDriveBlocked(string_cast<wstring>(volumeId).c_str());
            if (SUCCEEDED(hr)) {
                response["result"] = Json::object{ { "async_job_id", job }, { "method", 180191 }, { "blocked",
                                                      hr != S_FALSE } };
            } else {
                auto err = simple_format("volumeId % driver error %", volumeId, static_cast<int>(hr));
                response["errors"] = Json::object{ { "async_job_id", job }, { "method", 180191 }, { "error",
                                                      err } };
            }

            response["event_type"] = 0; // eventually should use seperate event type: static_cast<int>(EventType::infection)
            response["handler_id"] = Async::_handlerId;
            _eventEighty.eventMsg(response);
        }
#endif

        static Json::object InvokeInfection(const Json::object &json_in) {
            traceJson("invoke json_in", json_in);

            static int async_job_id{ 0 };
            string job = simple_format("infection_job_%", ++async_job_id);

            assert(isInfection(json_in));
            auto request = json_in;

            switch (request["input"]["method"].int_value()) {
                case 180003:
                    std::thread(EventHandlerThread, job, &_infection, &JobController::TriggerInfectionSpecificPath, Json(json_in)).detach();
                    break;
                case 180005:
                    std::thread(EventHandlerThread, job, &_infection, &JobController::QueryInfectionScanStatusById, Json(json_in)).detach();
                    break;
                case 180006:
                    std::thread(EventHandlerThread, job, &_infection, &JobController::AbortInfectionScanById, Json(json_in)).detach();
                    break;
                case 180007:
                    std::thread(EventHandlerThread, job, &_infection, &JobController::SkipInfectionScanFile, Json(json_in)).detach();
                    break;
                case 180100:
                    std::thread(EventHandlerThread, job, &_infection, &JobController::GetActiveServerForJob, Json(json_in)).detach();
                    break;
                case 180101:
                    std::thread(EventHandlerThread, job, &_infection, &JobController::GetServerConnectionStatus, Json(json_in)).detach();
                    break;
                case 180102:
                    std::thread(EventHandlerThread, job, &_infection, &JobController::GetJobDesc, Json(json_in)).detach();
                    break;
                case 180103:
                    std::thread(EventHandlerThread, job, &_infection, &JobController::TriggerGetRunningProcesses, Json(json_in)).detach();
                    break;
#ifdef _WIN32
                case 180190:
                    std::thread(EventHandlerThread, job, &_infection, &JobController::TriggerCopyToVault, Json(json_in)).detach();
                    break;
                case 180191:
                    std::thread(IsBlockedThread, job, Json(json_in)).detach();
                    break;
#endif
                default:
                    assert(!isInfection(json_in));
            }

            int code = 0;
            Json::object json_out{ { "result", Json::object{ { "async_job_id", job }, { "code", code }, { "method", request["input"]["method"].int_value() } } } };
            logWrite(LogLevel::trace, code, "invoke json_out", json_out);
            return json_out;
        }

        static JobController _infection;
    };

    static Async::EventFour _eventFour;
    static Async::EventEighty _eventEighty;
    static Async::EventSix _eventSix;

#ifdef _WIN32
    static bool isVmodEx(const Json::object &in) {
        return Mdproxy::isMethod(in, WAAPI_MID_GET_SUPPORTED_CVE_LIST) || Mdproxy::isMethod(in, WAAPI_MID_IS_SYSTEM_VULNERABLE_TO_CVE);
    }

    static const Json::object InvokeHack(const Json::object &json_in) {
        static HMODULE hVmodEx = nullptr;
        if (hVmodEx == NULL)
            hVmodEx = LoadLibrary(WAVMODAPIEX_MODULE_NAME);

        auto wa_invoke_ex = reinterpret_cast<WAAPI_INVOKE>(GetProcAddress(hVmodEx, WAAPI_INVOKE_NAME));
        auto wa_free_ex = reinterpret_cast<WAAPI_FREE>(GetProcAddress(hVmodEx, WAAPI_FREE_NAME));

        if (hVmodEx == NULL && wa_invoke_ex == NULL && wa_free_ex == NULL) {
            std::string json_out;
            Mdproxy::ErrorLibNotLoaded(json_out);
            return JsonParse(json_out).object_items();
        }

        wchar_t *output_json = NULL;
        wa_invoke_ex(string_cast<wstring>(Json(json_in).dump()).c_str(), &output_json);

        if (output_json) {
            auto out = JsonParse(string_cast<string>(output_json)).object_items();
            wa_free_ex(output_json);
            return out;
        }

        return {};
    }
#endif
};

#include <iostream>

int main(int argc, const char *argv[]) {
//#define USE_DEBUGGER_PRESENT
#ifdef USE_DEBUGGER_PRESENT
    OsUtils::WaitForDebugger();
#endif

    vector<string> args(argv + 1, argv + argc);

    bool waitForDebugger = false;
    string loggingFile;
    for (auto arg = args.begin(); arg != args.end(); ++arg) {
        if ((*arg)[0] != '-' && (*arg)[0] != '/')
            continue;

        if (stricmp(arg->substr(1), "handlerId") == 0 && arg + 1 != args.end())
            Async::_handlerId = string_cast<int>(*(arg + 1));

        if (stricmp(arg->substr(1), "logfile") == 0 && arg + 1 != args.end())
            loggingFile = *(arg + 1);

        if (stricmp(arg->substr(1), "waitForDebugger") == 0)
            waitForDebugger = true;
    }

    if (waitForDebugger)
        OsUtils::WaitForDebugger();

    if (loggingFile.empty())
        loggingFile = OsUtils::EnsureMdGlobalSettingsDir() + "proxy.json";
    else
        loggingFile = OsUtils::ExpandEnvironmentStrings(loggingFile);
    loggingFile = loggingFile + "_" + FormatGmtLogTime();

    WebHooksServer webhooks;
    webhooks.Startup();

#ifdef WIN32
    ofstream log(string_cast<wstring>(loggingFile));
#else
    ofstream log(loggingFile, std::ofstream::out);
#endif

    SetLogStream(log);

    auto loglevel = std::getenv("MDD_LOG_LEVEL");
    if (loglevel != nullptr)
        SetLogLevel(std::string(loglevel));
    else
        SetLogLevel(LogLevel::info);

#ifdef _WIN32
    Curl::CurlLib::SetCertLocation(string_cast<string>(GetModulePath() + L"\\curl-ca-bundle.crt"));
#endif

    Mdproxy *oesis = nullptr;
    bool keepRunning = true;
    while (keepRunning) {
        bool validJson;
        std::string jsonRaw;

        do { // read json until __delimiter
            char buff[256];
            *buff = '\0';
            keepRunning = !(std::fgets(buff, sizeof(buff), stdin) == nullptr || std::feof(stdin));
            jsonRaw += buff;
            validJson = (jsonRaw.length() >= sizeof(MdproxyConst::__serverDelimiter) && jsonRaw.substr(jsonRaw.length() - sizeof(MdproxyConst::__serverDelimiter) + 1) == MdproxyConst::__serverDelimiter);
        } while (keepRunning && !validJson);

        if (keepRunning) {
            auto in = JsonParse(jsonRaw);
            validJson = in.is_object(); // Parse return string if err; requests are always objects

            Json out;
            if (!validJson) {
                out = Json("input json root must be object");
            } else if (Async::EventEighty::isInfection(in.object_items()))
                out = Async::EventEighty::InvokeInfection(in.object_items());
#ifdef _WIN32
            else if (Async::isVmodEx(in.object_items()))
                out = Async::InvokeHack(in.object_items());
#endif
            else {
                if (Oesis::GetLocalMdproxy() == nullptr) {
                    if (in.is_object() && in.object_items().count("config") > 0 && in.object_items().at("config").is_object()) {
                        oesis = Oesis::GetLocalMdproxy(Mdproxy::getInstance(in, ""));
                        out = oesis->getInitInfo();
                        oesis->invoke(Mdproxy::Event::EventType::insert, static_cast<Mdproxy::Event *>(&Async::_eventFour));
                        oesis->invoke(Mdproxy::Event::EventType::removal, static_cast<Mdproxy::Event *>(&Async::_eventSix));
                    } else
                        out = Json("setup oject must include config");
                } else if (Mdproxy::isAsync(in.object_items()))
                    out = Json(oesis->invoke(in.object_items(), static_cast<Mdproxy::Event *>(new Async())));
                else
                    out = Json(oesis->invokeSync(in.object_items()));
            }

            keepRunning = PutOutput(stdout, out);
        }
    }

    if (Oesis::GetLocalMdproxy() != nullptr)
        Oesis::GetLocalMdproxy()->deinit();
}

/*static*/ mutex Async::_asyncMutex;
/*static*/ set<wstring> Async::_volumes;
/*static*/ int Async::_handlerId = 1000;
/*static*/ Async::EventFour Async::_eventFour;
/*static*/ Async::EventEighty Async::_eventEighty;
/*static*/ Async::EventSix Async::_eventSix;
/*static*/ JobController Async::EventEighty::_infection;

#if !defined(NO_USE_DRIVER_DIRECT) && defined(_WIN32)

// for now we are using the minifilter driver directly
// once we use oesis mem buffer etc this can be removed

#include <Windows.h>

#include "../fv-win-driver/src/LibWamfApi/WamfImpl.h"

extern "C" HRESULT __stdcall wamfCreate(IWamf **wamf);

HRESULT IsDriveBlocked(wstring volumeId) {
    static std::mutex m; // multithreaded protected singleton
    static IWamf *wamf = nullptr;

    std::lock_guard<std::mutex> l(m);

    if (wamf == nullptr) {
        HRESULT result = wamfCreate(&wamf);

        if (FAILED(result)) // can fail when ran unelevated
            return false;
    }

    *wamf; // should never happen if made this far so intentionally generate dump if nullptr

    wamf->allowThisThread(true);
    return wamf->isDriveBlocked(volumeId.c_str());
}

#endif
