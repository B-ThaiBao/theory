#include <precomp.h>

#ifdef _WIN32
#include "../utils/os_spec/WinUtils.h"
#include <fcntl.h>
#include <io.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include "../utils/OsUtils.h"
#include "../utils/atomic_container.h"
#include "MdproxyImpl.h"
#include "MdproxyShared.h"
#include <curl/curl.h>
#include <iconv.h>

#ifdef _WIN32
using PID = HANDLE;
static const auto INVALID_PID = INVALID_HANDLE_VALUE;
#else
using PID = pid_t;
static const auto INVALID_PID = -1;
#endif

class MdproxyProxy : public MdproxyImpl {
public:
    MdproxyProxy() = default;
    ~MdproxyProxy() = default;

    static atomic_container<map<thread::id, thread>, mutex> _threads;
    std::mutex _invokeMutex;
    PID _process = INVALID_PID;
    FILE *_childStdin{ nullptr };
    FILE *_childStdout{ nullptr };
    FILE *_childStderr{ nullptr };

#ifdef _WIN32
    bool CreateAndWaitForNamedPipe(wstring stdinName, wstring stdoutName, wstring stderrName, HANDLE &pipeStdIn, HANDLE &pipeStdOut, HANDLE &pipeStdErr) {
        pipeStdIn = pipeStdOut = pipeStdErr = INVALID_HANDLE_VALUE;

        SECURITY_DESCRIPTOR sd = { 0 };
        InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
        SetSecurityDescriptorDacl(&sd, TRUE, 0, FALSE);

        SECURITY_ATTRIBUTES sa = { 0 };
        sa.nLength = sizeof(SECURITY_ATTRIBUTES);
        sa.lpSecurityDescriptor = &sd;

        const uint32_t buffSize = 1024 * 16;
        pipeStdIn = CreateNamedPipe(stdinName.c_str(), PIPE_ACCESS_OUTBOUND, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, buffSize, buffSize, NMPWAIT_WAIT_FOREVER, &sa);
        if (pipeStdIn != INVALID_HANDLE_VALUE)
            pipeStdOut = CreateNamedPipe(stdoutName.c_str(), PIPE_ACCESS_INBOUND, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, buffSize, buffSize, NMPWAIT_WAIT_FOREVER, &sa);
        if (pipeStdOut != INVALID_HANDLE_VALUE)
            pipeStdErr = CreateNamedPipe(stderrName.c_str(), PIPE_ACCESS_INBOUND, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, buffSize, buffSize, NMPWAIT_WAIT_FOREVER, &sa);

        bool success = (pipeStdIn != INVALID_HANDLE_VALUE && pipeStdOut != INVALID_HANDLE_VALUE && pipeStdErr != INVALID_HANDLE_VALUE);
        assert(success);

        if (success)
            success = ConnectNamedPipe(pipeStdIn, NULL);
        assert(success);
        if (success)
            success = ConnectNamedPipe(pipeStdOut, NULL);
        assert(success);
        if (success)
            success = ConnectNamedPipe(pipeStdErr, NULL);
        assert(success);

        if (!success) {
            if (pipeStdIn != INVALID_HANDLE_VALUE)
                CloseHandle(pipeStdIn);
            if (pipeStdOut != INVALID_HANDLE_VALUE)
                CloseHandle(pipeStdOut);
            if (pipeStdErr != INVALID_HANDLE_VALUE)
                CloseHandle(pipeStdErr);

            pipeStdIn = pipeStdOut = pipeStdErr = INVALID_HANDLE_VALUE;
        }

        return success;
    }
#endif

    virtual bool init(json11::Json settings) override {
        auto proxySettings = _proxySettings.object_items();

#ifdef _WIN32
        string arguments;
        if (proxySettings.count("logfile") > 0)
            arguments += " -logfile " + proxySettings["logfile"].string_value();

        if (proxySettings.count("handlerId") > 0)
            arguments += " -handlerId " + string_cast<string>(proxySettings["handlerId"].int_value());

        if (proxySettings.count("UseNamedPipe") > 0 && proxySettings["UseNamedPipe"].bool_value()) {
            HANDLE pipeStdIn;
            HANDLE pipeStdOut;
            HANDLE pipeStdErr;
            _jsonInit = CreateAndWaitForNamedPipe(string_cast<wstring>(_proxySettings["stdin"].string_value()),
                    string_cast<wstring>(_proxySettings["stdout"].string_value()),
                    string_cast<wstring>(_proxySettings["stderr"].string_value()),
                    pipeStdIn, pipeStdOut, pipeStdErr);

            if (_jsonInit.bool_value())
                _jsonInit = SpawnHandleToFp(pipeStdIn, pipeStdOut, pipeStdErr, _childStdin, _childStdout, _childStderr);

            if (!_jsonInit.bool_value()) {
                _jsonInit = makeError(GetLastError(), "Proxy Create Error with namedpipe");
                return false;
            }
        } else if (proxySettings.count("handle") > 0) {
            _jsonInit = SpawnHandleToFp(StringToHandle(_proxySettings["stdin"].string_value()), StringToHandle(_proxySettings["stdout"].string_value()),
                    StringToHandle(_proxySettings["stderr"].string_value()), _childStdin, _childStdout, _childStderr);

            if (!_jsonInit.bool_value()) {
                _jsonInit = makeError(GetLastError(), "Proxy Create Error with fp");
                return false;
            }
        } else {
            string exe = GetMdProxyExePath(_proxySettings);
            _process = Spawn(Json::object{ { "dir", RemoveFileSpec(exe) }, { "exe",
                                              exe + arguments } },
                    _childStdin, _childStdout, _childStderr);

            if (_process == INVALID_HANDLE_VALUE) {
                _jsonInit = makeError(GetLastError(), "Proxy Create Error");
                return false;
            }
        }
#else
        string exe = OsUtils::GetMdProxyExePath(_proxySettings);

        int argc = 0;
        const char *argv[6];
        argv[argc++] = exe.c_str();

        string logfile;
        if (proxySettings.count("logfile") > 0) {
            logfile = proxySettings["logfile"].string_value();
            argv[argc++] = "-logfile";
            argv[argc++] = logfile.c_str();
        }

        string handlerId;
        if (proxySettings.count("handlerId") > 0) {
            handlerId = string_cast<int>(proxySettings["handlerId"].int_value());
            argv[argc++] = "-handlerId";
            argv[argc++] = handlerId.c_str();
        }

        argv[argc] = nullptr;

        _process = OsUtils::Spawn("", exe, argv, _childStdin, _childStdout, _childStderr);
        if (_process == INVALID_PID) {
            _jsonInit = makeError(errno, "Proxy Create Error");
            return false;
        }
#endif

        return initializeLocal(settings);
    }

    virtual bool deinit() override {
        MdproxyImpl::deinit();
        return WAAPI_SUCCESS(teardown());
    }

    virtual bool IsAlive() override {
        if (!MdproxyImpl::IsAlive())
            return false;

#ifdef _WIN32
        return (WaitForSingleObject(_process, 0) != WAIT_OBJECT_0);
#else
        int status = -1;
        PID childPid = waitpid(_process, &status, WNOHANG);
        if (childPid < 0) {
            return false;
        }

        return true;
#endif
    }

    virtual wa_int setup(const char *json_in, std::string &json_out) override {
        auto send = json11::JsonParse(json_in);
        return invoke(send.dump().c_str(), json_out);
    }

    static bool is_valid_utf8(const std::string &str) {
        try {
            std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> conv;
            conv.from_bytes(str); // Attempt conversion
            return true;
        } catch (const std::range_error &) {
            return false; // Invalid UTF-8 sequence
        }
    }

    static std::string UrlEncode(std::string url) {
        CURL *curl = curl_easy_init();
        if (curl) {
            curl_easy_setopt(curl, CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
            char *output = curl_easy_escape(curl, url.c_str(), (int)strlen(url.c_str()));
            if (output) {
                url = std::string(output);
                curl_free(output);
            }

            curl_easy_cleanup(curl);
        }

        return url;
    }

    static std::string UrlDecode(std::string url) {
        CURL *curl = curl_easy_init();
        if (curl) {
            int outLen{};
            curl_easy_setopt(curl, CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
            char *output = curl_easy_unescape(curl, url.c_str(), (int)strlen(url.c_str()), &outLen);
            if (output) {
                url = std::string(output, output + outLen);
                curl_free(output);
            }

            curl_easy_cleanup(curl);
        }

        return url;
    }

    static void EventHandlerThread(std::string json_out) {
        try {
            wa_event_handler(const_cast<wchar_t *>(string_cast<wstring>(json_out).c_str()));

            auto id = this_thread::get_id();
            decltype(_threads)::container_type &threads = _threads;
            if (threads.count(id) > 0) {
                auto t = move(threads.at(id));
                threads.erase(id);
                if (t.joinable())
                    t.detach();
            }
            _threads.unlock();
        } catch (const std::exception &ec) {
            logWrite(LogLevel::error, 0, simple_format("[EXCEPTION] EventHandlerThread: %", ec.what()), {});
            std::string error;
            auto json_out_obj = json11::Json::parse(json_out, error).object_items();
            if (error.empty()) {
                //logWrite(LogLevel::error, 0, simple_format("[EXCEPTION] EventHandlerThread: %", ec.what()), json_out_obj);
            } else {
                logWrite(LogLevel::error, 0, simple_format("[EXCEPTION] EventHandlerThread: %", ec.what()), json_out);
            }

            json11::Json::object details_new{};
            {
                auto details_obj = json_out_obj["result"]["details"].object_items();
                for (const auto &ele : details_obj) {
                    if (is_valid_utf8(ele.first)) {
                        details_new[ele.first] = ele.second;
                    } else {
                        auto second_obj = ele.second.object_items();
                        second_obj["undefined_utf_8"] = true;
                        details_new[UrlEncode(ele.first)] = second_obj;
                        logWrite(LogLevel::error, 0, "[EXCEPTION] EventHandlerThread - details_obj", ele.first);
                    }
                }
            }
            json11::Json::object inprogress_tasks_new{};
            {
                auto inprogress_tasks_obj = json_out_obj["result"]["inprogress_tasks"].object_items();
                for (const auto &ele : inprogress_tasks_obj) {
                    if (is_valid_utf8(ele.first)) {
                        inprogress_tasks_new[ele.first] = ele.second;
                    } else {
                        inprogress_tasks_new[UrlEncode(ele.first)] = ele.second;
                        logWrite(LogLevel::error, 0, "[EXCEPTION] EventHandlerThread - inprogress_tasks_obj", ele.first);
                    }
                }
            }
            auto result_obj = json_out_obj["result"].object_items();
            result_obj["details"] = details_new;
            result_obj["inprogress_tasks"] = inprogress_tasks_new;
            json_out_obj["result"] = result_obj;

            /* send to mdd in invalid UTF-8 */
            wa_event_handler(const_cast<wchar_t *>(string_cast<wstring>(json11::Json(json_out_obj).dump()).c_str()));

            auto id = this_thread::get_id();
            decltype(_threads)::container_type &threads = _threads;
            if (threads.count(id) > 0) {
                auto t = move(threads.at(id));
                threads.erase(id);
                if (t.joinable())
                    t.detach();
            }
            _threads.unlock();
        }
    }

    static bool AsyncThread(FILE *childStderr) {
        if (!childStderr)
            return false;

        std::string json_out;
        ProxyRead(childStderr, json_out);

        // assert(!json_out.empty());		// this actually can happen when pipe is closed. Should be able to check ProxyRead instead.
        if (json_out.empty())
            return false;

        auto t = thread(EventHandlerThread, json_out);
        decltype(_threads)::container_type &threads = _threads;
        threads.insert(make_pair(t.get_id(), move(t)));
        _threads.unlock();
        return true;
    }

    virtual wa_int registerCallback() override {
        Timer thead(0, true, AsyncThread, _childStderr);
        auto proxySettings = _proxySettings.object_items();
        auto handlerId = proxySettings["handlerId"].int_value();
        if (handlerId == 0)
            _handlerId = 1000;
        else
            _handlerId = string_cast<int>(handlerId);
        return 0;
    }

    virtual wa_int unregisterCallback() override {
        // stop thread
        return 0;
    }

    virtual wa_int invoke(const char *json_in, std::string &json_out) override {
        lock_guard<mutex> lock(_invokeMutex);

        if (_childStdin == nullptr || std::fputs(json_in, _childStdin) == EOF) {
            json_out = Json(makeError(_childStdin == nullptr ? -1 : ferror(_childStdin), "error proxy on read")).dump();
            return -1;
        }

        std::fflush(_childStdin);
        std::fputs(MdproxyConst::__clientDelimiter, _childStdin);
        std::fflush(_childStdin);

        return ProxyRead(_childStdout, json_out);
    }

    static wa_int ProxyRead(FILE *child, std::string &json_out) {
        json_out = "";

        if (child == nullptr)
            return WAAPI_ERROR_NATIVE_API;

        bool keepRunning;
        bool validJson;
        do {
            char buff[1024];
            *buff = '\0';
            keepRunning = !(std::fgets(buff, sizeof(buff), child) == nullptr || std::feof(child));
            json_out += buff;
            validJson = (json_out.length() >= sizeof(MdproxyConst::__clientDelimiter) - 1 && json_out.substr(json_out.length() - sizeof(MdproxyConst::__clientDelimiter) + 1) == MdproxyConst::__clientDelimiter);
        } while (keepRunning && !validJson);

        return 0;
    }

    virtual wa_int teardown() override {
        do {
            auto it = _threads.begin();
            if (it != _threads.end()) {
                auto t = move(it->second);
                _threads.unlock();
                if (t.joinable())
                    t.join();
                else
                    _threads.erase(it);
            } else
                _threads.unlock();

        } while (_threads.size() > 0);

        if (_childStdin != nullptr)
            std::fclose(_childStdin);
        _childStdin = nullptr;

#ifdef CLOSE_STD_OUT_HANDLES // this blocks under Win32 because child's stdin does not unblock fget on termination
        if (_childStdout != nullptr)
            std::fclose(_childStdout);
        _childStdout = nullptr;

        if (_childStderr != nullptr)
            std::fclose(_childStderr);
        _childStderr = nullptr;
#endif

        if (_process != INVALID_PID) {
            PID process = _process;
            _process = INVALID_PID;
            auto processCleanup = _proxySettings["processCleanup"].bool_value();

            new thread([process, processCleanup]() {
#ifdef _WIN32
                auto reason = WaitForSingleObject(process, 5 * 1000);
                TerminateProcess(process, static_cast<UINT>(-1));
                CloseHandle(process);
                if (processCleanup) {
                    if (reason != WAIT_TIMEOUT) // if proxy ended correctly wait to terminate parent
                        Sleep(5 * 1000);
                    OsUtils::ExitProcess(0);
                }
#else
                int status = -1;
                pid_t waitProc = INVALID_PID;
                if ((waitProc = waitpid(process, &status, WNOHANG)) == 0) {
                    kill(process, SIGTERM);
                }

                if (processCleanup) {
                    if (waitProc != 0) // if proxy ended correctly wait to terminate parent
                        sleep(5);
                    exit(0);
                }
#endif
            });
        }

        return 0;
    }
};

static std::mutex mutexInitializingSingletonInstance;

/*static*/ Mdproxy *Mdproxy::makeInstance(json11::Json oesisSettings, json11::Json proxySettings) {
    Mdproxy *instance = new MdproxyProxy();

    if (instance != NULL) {
        static_cast<MdproxyProxy *>(instance)->_proxySettings = proxySettings;
        static_cast<MdproxyProxy *>(instance)->init(oesisSettings);
    }

    return instance;
}

/*static*/ Mdproxy *Mdproxy::getInstance(json11::Json settings, json11::Json proxySettings) {
    std::lock_guard<std::mutex> guard(mutexInitializingSingletonInstance);
    if (_Instance == NULL)
        _Instance = makeInstance(settings, proxySettings);

    return _Instance;
}

void Mdproxy::release() {
    dynamic_cast<MdproxyProxy *>(this)->deinit();
}

/*static*/ atomic_container<map<thread::id, thread>, mutex> MdproxyProxy::_threads;
/*static*/ Mdproxy *Mdproxy::_Instance = NULL;
/*static*/ atomic_container<map<wa_int, MdproxyImpl *>, mutex> MdproxyImpl::_handlers;
