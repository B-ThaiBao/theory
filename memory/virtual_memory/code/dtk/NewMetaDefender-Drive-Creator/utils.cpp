#include "precomp.h"
#include "utils.h"
#include <chrono>
#include <mutex>
#include <thread>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <functional>
#include <system_error>
#include <cstdlib>
#include <iostream>
#include <openssl/rand.h>
#include <openssl/hmac.h>
#include <openssl/evp.h>
#include "crypto.hpp"
#include <cmath>
#include <random>
#include <vector>
#include <memory>
#include <type_traits>
#include <cwchar>
#include <TlHelp32.h>
#include <boost/asio/buffer.hpp>
#include <boost/process/v2/environment.hpp>
#include <boost/process/v2/popen.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/readable_pipe.hpp>

#include "RegistryData.h"
#include "StringUtils.h"
#include "FilesystemUtils.h"
#include "sqlitedb.h"
#include "UsbDeviceSerial.h"
#include "VersionCompare.h"

namespace bp = boost::process;
namespace fs = std::filesystem;

namespace Utils {
    std::optional<std::string> SimpleSpawn(const std::string& cmd)
    {
        /* FD-7695: reading the child's output must not overwrite the caller's last-error.
           Draining a _popen pipe ends with fgets() returning NULL at EOF and _pclose()
           closing the read end, and both leave ERROR_BROKEN_PIPE in GetLastError(). Callers
           that report their own failure with ThrowError(GetLastError(), ...) then rendered it
           as "...: The pipe has been ended.", blaming a pipe that had worked correctly. This
           function reports failure through the returned optional, never through last-error. */
        const DWORD preservedError = ::GetLastError();
        std::string output = "";
        /* FD-8431: _popen runs cmd.exe /c, which drops the first and the last double quote of a command line that starts
           with one -- as one does now that programs are named by full path, between quotes. A pair around the whole line
           is what it drops instead. */
        FILE* pipe = _popen(("\"" + cmd + "\"").c_str(), "rt");
        if (pipe != NULL) {
            char line[256];
            output = "";
            while (fgets(line, sizeof(line), pipe) != NULL)
                output += line;
        }
        else {
            ::SetLastError(preservedError);
            return std::nullopt;
        }
        _pclose(pipe);
        ::SetLastError(preservedError);
        return output;
    }

	std::optional<std::string> PowerShell(const std::string &command) {
		namespace bp2 = boost::process::v2;
		namespace asio = boost::asio;

		try {
			asio::io_context ioc;

			asio::readable_pipe out_pipe{ ioc };
			asio::readable_pipe err_pipe{ ioc };

			// FD-8431: System32's, not the first powershell.exe on the PATH.
			const std::wstring powershell = SystemProgram(L"powershell.exe").wstring();

			bp2::process proc(
					ioc,
					powershell,
					{ "-NoProfile", "-NonInteractive", "-Command", command },
					bp2::process_stdio{
							{}, // in
							out_pipe, // out
							err_pipe // err
					});

			std::string out_data, err_data;
			boost::system::error_code ec_out, ec_err;

			asio::async_read(out_pipe, asio::dynamic_buffer(out_data),
					[&](boost::system::error_code ec, std::size_t) { ec_out = ec; });
			asio::async_read(err_pipe, asio::dynamic_buffer(err_data),
					[&](boost::system::error_code ec, std::size_t) { ec_err = ec; });

			ioc.run();

			int exit_code = proc.wait();

			if (exit_code != 0) {
				logWrite(LogLevel::error, 0, "PowerShell error", json11::Json::object({ { "error", err_data } }));
				return std::nullopt;
			}

			return out_data;

		} catch (const std::exception &e) {
			logWrite(LogLevel::error, 0, "PowerShell exception", json11::Json::object({ { "error", e.what() } }));
			return std::nullopt;
		}
	}

	fs::path SystemProgram(const std::wstring &name) {
		wchar_t buffer[MAX_PATH];
		if (_wcsicmp(name.c_str(), L"explorer.exe") == 0) {
			const UINT length = GetSystemWindowsDirectoryW(buffer, MAX_PATH);
			const fs::path windows = (length > 0 && length < MAX_PATH) ? fs::path(std::wstring(buffer, length)) : fs::path(L"C:\\Windows");
			return windows / name;
		}
		const UINT length = GetSystemDirectoryW(buffer, MAX_PATH);
		const fs::path system32 = (length > 0 && length < MAX_PATH) ? fs::path(std::wstring(buffer, length)) : fs::path(L"C:\\Windows\\System32");
		if (_wcsicmp(name.c_str(), L"powershell.exe") == 0)
			return system32 / L"WindowsPowerShell" / L"v1.0" / name;
		return system32 / name;
	}

	fs::path ToolkitProgram(const fs::path &relative) {
		std::error_code ec;
		return fs::current_path(ec) / relative;
	}

	std::string QuotedUtf8(const fs::path &path) {
		return "\"" + ToString(path.wstring()) + "\"";
	}

	std::string QuotedAnsi(const fs::path &path) {
		return "\"" + path.string() + "\"";
	}

	int64_t ExecuteCommand(const std::string &cmd, std::error_code &ec) {
		uint64_t process_id = 0;
		int64_t return_code = 0;
		Utils::ExecuteCommand(cmd, [&](const std::string &line) { return false; }, process_id, return_code, ec);

		return return_code;
	}

	void ExecuteCommand(const std::string& cmd, std::function<bool(const std::string& line)> output_handler, uint64_t& process_id, int64_t& program_result, std::error_code& ec)
	{
		STARTUPINFO start_up_info;
		ZeroMemory(&start_up_info, sizeof(start_up_info));
		start_up_info.cb = sizeof(start_up_info);
		start_up_info.dwFlags |= STARTF_USESTDHANDLES;

		PROCESS_INFORMATION process_info;
		ZeroMemory(&process_info, sizeof(process_info));

		SECURITY_ATTRIBUTES security_attributes;
		ZeroMemory(&security_attributes, sizeof(security_attributes));
		security_attributes.nLength = sizeof(security_attributes);
		security_attributes.bInheritHandle = TRUE;

		// Create pipes for the child's STDOUT and STDIN.
		HANDLE hStdOutRead, hStdOutWrite;
		if (!CreatePipe(&hStdOutRead, &hStdOutWrite, &security_attributes, 0))
		{
			DWORD err = GetLastError();
			ec = std::error_code(err, std::system_category());
			std::string systemMessage = GetErrorMessage(err);
			json11::Json::object tmp{
				{ "error", static_cast<double>(err) },
				{ "ec_message", ec.message() },
				{ "system_message", systemMessage }
			};
			logWrite(LogLevel::error, 0, "[ExecuteCommand] CreatePipe failed", tmp);
			return;
		}

		// Ensure the read handle to the pipe for STDOUT is not inherited.
		if (!SetHandleInformation(hStdOutRead, HANDLE_FLAG_INHERIT, 0))
		{
			DWORD err = GetLastError();
			ec = std::error_code(err, std::system_category());
			CloseHandle(hStdOutRead);
			CloseHandle(hStdOutWrite);
			std::string systemMessage = GetErrorMessage(err);
			json11::Json::object tmp{
				{ "error", static_cast<double>(err) },
				{ "ec_message", ec.message() },
				{ "system_message", systemMessage }
			};
			logWrite(LogLevel::error, 0, "[ExecuteCommand] SetHandleInformation failed", tmp);
			return;
		}

		start_up_info.hStdOutput = hStdOutWrite;
		start_up_info.hStdError = hStdOutWrite;

		// Start the child process.
		if (!CreateProcess(NULL, Utils::ToWString(cmd).data(), NULL, NULL, TRUE, 0, NULL, NULL, &start_up_info, &process_info))
		{
			DWORD err = GetLastError();
			ec = std::error_code(err, std::system_category());
			std::string systemMessage = GetErrorMessage(err);
			json11::Json::object tmp{
				{ "error", static_cast<double>(err) },
				{ "ec_message", ec.message() },
				{ "system_message", systemMessage },
				{ "cmd_preview", cmd.size() > 200 ? cmd.substr(0, 200) + "..." : cmd }
			};
			logWrite(LogLevel::error, 0, "[ExecuteCommand] CreateProcess failed", tmp);
			CloseHandle(hStdOutWrite);
			CloseHandle(hStdOutRead);
			return;
		}

		process_id = process_info.dwProcessId;

		// Close handles to the child's STDOUT and stdin.
		CloseHandle(hStdOutWrite);

		// Read from pipe and invoke callback.
		char buffer[256];
		DWORD readBytes;
		std::string output;
		while (ReadFile(hStdOutRead, buffer, sizeof(buffer) - 1, &readBytes, NULL) && readBytes > 0)
		{
			buffer[readBytes] = '\0';
			output += buffer;
			size_t pos;
			while ((pos = output.find('\r')) != std::string::npos)
			{
				std::string line = output.substr(0, pos);
				output.erase(0, pos + 1);
				if (output_handler(line))
				{
					// Callback requested stop; terminate the child process.
					TerminateProcess(process_info.hProcess, 1);
					WaitForSingleObject(process_info.hProcess, 5000); // 5 second timeout
					CloseHandle(hStdOutRead);
					CloseHandle(process_info.hThread);
					CloseHandle(process_info.hProcess);
					ec = std::make_error_code(std::errc::operation_canceled);
					json11::Json::object tmp{
						{ "process_id", static_cast<double>(process_id) }
					};
					logWrite(LogLevel::info, 0, "[ExecuteCommand] Callback requested stop, process terminated", tmp);
					return;
				}
			}
		}

		// Close remaining handles.
		CloseHandle(hStdOutRead);
		DWORD exit_code;
		if (!GetExitCodeProcess(process_info.hProcess, &exit_code))
		{
			DWORD err = GetLastError();
			ec = std::error_code(err, std::system_category());
			std::string systemMessage = GetErrorMessage(err);
			json11::Json::object tmp{
				{ "error", static_cast<double>(err) },
				{ "ec_message", ec.message() },
				{ "system_message", systemMessage },
				{ "process_id", static_cast<double>(process_id) }
			};
			logWrite(LogLevel::error, 0, "[ExecuteCommand] GetExitCodeProcess failed", tmp);
			CloseHandle(process_info.hThread);
			CloseHandle(process_info.hProcess);
			return;
		}

		CloseHandle(process_info.hThread);
		CloseHandle(process_info.hProcess);

		program_result = static_cast<int64_t>(exit_code);
		ec.clear();
	}

	bool IsFileInUse(const std::string& filename)
	{
		std::wstring processed_file_path(filename.begin(), filename.end());

		HANDLE hFile = CreateFile(processed_file_path.c_str(), GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);

		if (hFile == INVALID_HANDLE_VALUE)
		{
			DWORD lastError = GetLastError();
			if (lastError == ERROR_SHARING_VIOLATION)
			{
				return true;
			}
			else
			{
				return false;
			}
		}

		CloseHandle(hFile);
		return false;
	}

	std::optional<json11::Json> ParseJson(const std::string& json_string)
    {
        std::string err;
        auto res = json11::Json::parse(json_string, err);
        if (!err.empty()) {
            return std::nullopt;
        }
        return res;
    }

    std::optional<json11::Json> CsvToJson(std::stringstream& ifs)
    {
        // work only with UTF-8 characters
        json11::Json::array jsonOutput;
        std::vector<std::string> fieldNames;
        std::string line;
        std::getline(ifs, line);
        std::getline(ifs, line);
        line.erase(std::remove_if(line.begin(), line.end(), [](auto c) {
            return (c == '\r' || c == '\n'); }), line.end());
        fieldNames = split(line, ',');

        while (std::getline(ifs, line)) {
            //line = line.substr(0, line.size() - 1); //trim \r
            line.erase(std::remove_if(line.begin(), line.end(), [](auto c) {
                return (c == '\r' || c == '\n'); }), line.end());

            // a,b,c,   -> a,b,c,,   --> always have 4 elements
            // a,b,c,d  -> a,b,c,d,  --> always have 4 elements
            line += ",";

            json11::Json::object obj;
            auto fieldValues = split(line, ',');
            if (fieldValues.size() != fieldNames.size())
                continue;

            for (auto i = 0; i < fieldNames.size(); ++i) {
                obj.insert({ fieldNames[i], fieldValues[i] });
            }
            jsonOutput.push_back(obj);
        }
        return jsonOutput;
    }

    // FD-8737: the CSV doubles each backslash of a device ID; each pair becomes one again.
    static std::string UndoubleBackslashes(const std::string& text)
    {
        std::string out;
        bool isAfterKeptBackslash = false;
        for (const char ch : text) {
            if (ch == '\\' && isAfterKeptBackslash) {
                isAfterKeptBackslash = false;
                continue;
            }
            out.push_back(ch);
            isAfterKeptBackslash = ch == '\\';
        }
        return out;
    }

    std::optional<json11::Json> CsvToJson_1(std::stringstream& ifs)
    {
        // work only with UTF-8 characters
        json11::Json::array jsonOutput;
        std::vector<std::string> fieldNames;
        std::string line;
        std::getline(ifs, line);
        std::getline(ifs, line);
        line.erase(std::remove_if(line.begin(), line.end(), [](auto c) {
            return (c == '\r' || c == '\n'); }), line.end());
        fieldNames = split(line, ',');
        //fieldNames.push_back("a"); //FD-2674
        //fieldNames.push_back("b"); //FD-2674
        while (std::getline(ifs, line)) {
            //line = line.substr(0, line.size() - 1); //trim \r
            line.erase(std::remove_if(line.begin(), line.end(), [](auto c) {
                return (c == '\r' || c == '\n'); }), line.end());

            // a,b,c,   -> a,b,c,,   --> always have 4 elements
            // a,b,c,d  -> a,b,c,d,  --> always have 4 elements
            line += ",";

            json11::Json::object obj;
            auto fieldValues = split(line, ',');
            if (fieldValues.size() == 3) {
                auto serial_vector = split(fieldValues[1], '=');
                auto deviceid_vector = split(fieldValues[2], '=');
                if ((serial_vector.size() == 2) && (deviceid_vector.size() == 2)) {
                    auto pos = serial_vector[1].find("MSFT");
                    if ((pos != std::string::npos) && ((pos + 6) < serial_vector[1].size())) {
                        auto serial = serial_vector[1].substr(pos + 6);
                        json11::Json::object tmp{ {"serial", serial}, {"device_id", deviceid_vector[1]} };
                        jsonOutput.push_back(tmp);
                    }
                    else if (UsbDeviceSerial::IsUsbDeviceNamedAfterPort(serial_vector[1])) {
                        // FD-8737: named after its USB port, so no serial here; the caller reads it from the device.
                        jsonOutput.push_back(json11::Json::object{ {"serial", ""}, {"device_id", deviceid_vector[1]},
                            {"usb_device_id", UndoubleBackslashes(serial_vector[1])} });
                    }
                }
            }
        }
        return jsonOutput;
    }

    bool FindFilesUseSearchPattern(std::string inputPath, std::vector<std::string>& foundFiles, const std::atomic_bool& stop)
    {
        WIN32_FIND_DATA wfdData;
        //std::string file_search = ApplyFsPrefix(inputPath, false, false);

        HANDLE hFileHandle = FindFirstFile(string_cast<std::wstring>(inputPath).c_str(), &wfdData);
        if (hFileHandle == INVALID_HANDLE_VALUE) {
            auto error = GetLastError();
            if ((error == ERROR_ACCESS_DENIED) || error == ERROR_UNRECOGNIZED_VOLUME)
                return false;
            return true;
        }

        do {
            if (stop)
                break;
            std::string file_name = string_cast<std::string>(wfdData.cFileName);
            bool is_directory = (wfdData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

            if (file_name == "." || file_name == "..")
                continue;

            if (is_directory)
                continue;

            foundFiles.push_back(file_name);
        } while (FindNextFile(hFileHandle, &wfdData));

        ::FindClose(hFileHandle);
        return true;
    }

    //Returns the last Win32 error, in string format. Returns an empty string if there is no error.
    std::string GetLastErrorAsString()
    {
        //refer https ://stackoverflow.com/questions/1387064/how-to-get-the-error-message-from-the-error-code-returned-by-getlasterror
        //Get the error message ID, if any.
        DWORD errorMessageID = ::GetLastError();
        if (errorMessageID == 0) {
            return std::string(); //No error message has been recorded
        }

        LPSTR messageBuffer = nullptr;

        //Ask Win32 to give us the string version of that message ID.
        //The parameters we pass in, tell Win32 to create the buffer that holds the message for us (because we don't yet know how long the message string will be).
        size_t size = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
            NULL, errorMessageID, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), (LPSTR)&messageBuffer, 0, NULL);

        //Copy the error message into a std::string.
        std::string message(messageBuffer, size);

        //Free the Win32's string's buffer.
        LocalFree(messageBuffer);

        return message;
    }

	std::string GetFileNameWithoutExtension(const std::string &file_path, const std::vector<std::string> &compound_exts) {
		std::filesystem::path path(file_path);
		std::string name = path.filename().string();

		for (const auto &ext : compound_exts) {
			if (name.size() > ext.size() &&
					name.compare(name.size() - ext.size(), ext.size(), ext) == 0) {
				return name.substr(0, name.size() - ext.size());
			}
		}

		// fallback: remove only the last extension
		return path.stem().string();
	}

	std::string GetFileExtension(const std::string &file_path, const std::vector<std::string> &compound_exts) {
		std::filesystem::path path(file_path);
		std::string name = path.filename().string();

		for (const auto &ext : compound_exts) {
			if (name.size() > ext.size() &&
					name.compare(name.size() - ext.size(), ext.size(), ext) == 0) {
				return ext;
			}
		}

		return path.extension().string(); // normal single extension (e.g. ".txt")
	}

    bool IsNewer(std::string select_for_compare, std::string compare_with_selected, bool check_equal)
    {
        // FD-8262: header-only so UnitTest can check it; a hotfix letter ("3.8.10a") now counts.
        return VersionCompare::IsNewer(select_for_compare, compare_with_selected, check_equal);
    }

    namespace {
        /* FD-8785: as the Kiosk port's platform::FlushFileToDisk (kiosk_integration src/support/DurableFile.cpp). Windows
           keeps a file's written data in its cache, so a drive pulled (or a PC that lost power) right after a publish could
           keep the new name over data that never reached the device -- a hashes.db3 or settings slot cut short, with the
           good file it replaced already gone. A fresh handle flushes what a std::ofstream, which exposes none, left behind.
           Returns the Windows error when the device refused the flush. A file that cannot be opened for it (a scanner
           holding it without write sharing) is logged and passes, as every publish did before. */
        DWORD FlushFileToDevice(const fs::path &path)
        {
            constexpr int kOpenAttempts = 5;
            HANDLE handle = INVALID_HANDLE_VALUE;
            DWORD openError = ERROR_SUCCESS;
            for (int attempt = 1; attempt <= kOpenAttempts; ++attempt) {
                // GENERIC_WRITE because FlushFileBuffers needs it; every share mode, so a reader does not stop it.
                handle = CreateFileW(path.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (handle != INVALID_HANDLE_VALUE)
                    break;
                openError = GetLastError();
                if ((openError != ERROR_SHARING_VIOLATION && openError != ERROR_LOCK_VIOLATION) || attempt == kOpenAttempts)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (handle == INVALID_HANDLE_VALUE) {
                logWrite(LogLevel::warn, 0, simple_format("[PublishFile] % written but not flushed, it could not be opened: %",
                                                          path.string(), std::system_category().message(static_cast<int>(openError))), nullptr);
                return ERROR_SUCCESS;
            }
            const DWORD flushError = FlushFileBuffers(handle) ? ERROR_SUCCESS : GetLastError();
            CloseHandle(handle);
            return flushError;
        }
    } // namespace

    bool PublishFile(const std::string &staging, const std::string &destination, std::string *reason, std::error_code *error)
    {
        /* rename and only rename: it is atomic, so no reader ever sees half a file, and it replaces
           an existing destination (MOVEFILE_REPLACE_EXISTING). A copy_file fallback was here and is gone -- it writes
           straight into the live destination, truncating it first, so a copy that failed partway
           destroyed exactly the last good file this function exists to protect. Every caller
           stages beside its destination, so there is no cross-volume case for it to serve; if one
           ever appears, copy to a second temporary in the destination's own directory and rename
           that, rather than copying onto the destination.
           FD-8785: as the Kiosk port (platform::ReplaceFileDurably): the staged data is flushed to the device before it
           takes the real name, and the rename is written through and the renamed file flushed after it, so a pull right
           after a publish leaves the old file or the new one, never a new name over data still in the cache. */
        const fs::path from(staging);
        const fs::path to(destination);
        const auto fail = [&](const std::error_code &ec, const std::string &what) {
            logError(simple_format("[PublishFile] % -> % failed: %", staging, destination, what), 0);
            if (reason)
                *reason = what;
            if (error)
                *error = ec;
            return false;
        };

        if (const DWORD refused = FlushFileToDevice(from); refused != ERROR_SUCCESS) {
            const std::error_code ec(static_cast<int>(refused), std::system_category());
            return fail(ec, "the staged file could not be flushed to the drive: " + ec.message()); // staged file kept, last good file untouched
        }

        constexpr int kAttempts = 5;
        std::error_code ec;
        for (int attempt = 0; attempt < kAttempts; ++attempt) {
            if (attempt > 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            ec.clear();
            if (MoveFileExW(from.wstring().c_str(), to.wstring().c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                break;
            ec.assign(static_cast<int>(GetLastError()), std::system_category());
        }
        if (ec)
            return fail(ec, ec.message());

        /* MOVEFILE_WRITE_THROUGH is documented only for a move done as copy + delete, not for a rename on one volume; a
           flush of the renamed file commits its directory entry (FAT/exFAT) or the journal record of the rename (NTFS).
           The device refusing it is a failure: the rename may not be on the drive. It is not undone (the staged file is
           gone); the caller's next run publishes again. */
        if (const DWORD refused = FlushFileToDevice(to); refused != ERROR_SUCCESS) {
            const std::error_code flushEc(static_cast<int>(refused), std::system_category());
            return fail(flushEc, "the published file could not be flushed to the drive: " + flushEc.message());
        }
        return true;
    }

    bool IsParsableVersion(const std::string &version)
    {
        if (version.empty())
            return false;
        auto segments = split(version, '.');
        if (segments.empty())
            return false;
        for (const auto &segment : segments) {
            if (segment.empty())
                return false;
            if (segment.find_first_not_of("0123456789") != std::string::npos)
                return false;
        }
        return true;
    }

    bool RemoveFile(const std::string& path) {
        std::error_code ec;
        return fs::remove(fs::path(path), ec);
    }

	bool RemoveFile(const fs::path &path, std::error_code& ec) {
		return fs::remove(path, ec);
	}

	bool RemoveAll(const fs::path &path) {
		std::error_code ec;
		fs::remove_all(path, ec);
		return !ec;
	}

    bool Rename(const std::string &old_name, const std::string new_name) {
		if (!fs::exists(old_name)) {
			logError(simple_format("Failed to rename, path not exist: %", old_name), 0);
			return false;
		}
		std::error_code ec;
		fs::rename(old_name, new_name, ec);
		if (ec)
			logError("Failed to rename from '"s + old_name + "' to '" + new_name +
							"', error: " + ec.message() +
							" (code: " + std::to_string(ec.value()) + ")",
					0);
		if (IsFileInUse(old_name)) {
			logError("The file is currently in use: "s + old_name, 0);
		}
		return (ec ? false : true);
	}

    // FD-7555: single place that answers "how much room is left on this volume". Before this,
    // every caller rolled its own fs::space() lambda with a different unit (whole GB in one,
    // bytes in another) and treated a failed query as zero free space, which turns an unreadable
    // volume into a spurious "disk full" error. nullopt means "could not tell" -- callers decide.
    namespace {
        std::mutex g_freeSpaceProbeMutex;
        std::function<std::optional<uint64_t>(const fs::path &)> g_freeSpaceProbe; // FD-6681: empty in the app
    }

#ifdef CREATORTEST // FD-6681: test build only; the Toolkit has no way to call this
    void SetFreeSpaceProbe(std::function<std::optional<uint64_t>(const fs::path &)> probe) {
        std::lock_guard<std::mutex> lock(g_freeSpaceProbeMutex);
        g_freeSpaceProbe = std::move(probe);
    }
#endif

    std::optional<uint64_t> GetFreeSpaceBytes(const fs::path &path) {
        {
            std::function<std::optional<uint64_t>(const fs::path &)> probe;
            {
                std::lock_guard<std::mutex> lock(g_freeSpaceProbeMutex);
                probe = g_freeSpaceProbe;
            }
            if (probe)
                return probe(path); // FD-6681: a test's answer
        }
        std::error_code ec;
        const auto space_info = fs::space(path, ec);
        if (ec) {
            logError(simple_format("[GetFreeSpaceBytes] space() failed for %: %", path.string(), ec.message()), 0);
            return std::nullopt;
        }
        return static_cast<uint64_t>(space_info.available);
    }

    std::string FormatBytes(uint64_t bytes) {
        constexpr uint64_t kKb = 1024ULL;
        constexpr uint64_t kMb = kKb * 1024ULL;
        constexpr uint64_t kGb = kMb * 1024ULL;
        std::ostringstream out;
        out << std::fixed << std::setprecision(1);
        if (bytes >= kGb) {
            out << (static_cast<double>(bytes) / static_cast<double>(kGb)) << " GB";
        } else if (bytes >= kMb) {
            out << (static_cast<double>(bytes) / static_cast<double>(kMb)) << " MB";
        } else if (bytes >= kKb) {
            out << (static_cast<double>(bytes) / static_cast<double>(kKb)) << " KB";
        } else {
            out << bytes << " bytes";
        }
        return out.str();
    }

    uint64_t GetDirectoryTotalSize(std::string_view path, bool recursive) {
        if (!fs::exists(path)) {
            return 0;
        }
if (fs::is_regular_file(path)) {
	return fs::file_size(path);
}
uint64_t totalSize = 0;
if (recursive) {
	for (const auto& entry : fs::recursive_directory_iterator(path)) {
		if (!entry.is_regular_file())
			continue;
		totalSize += entry.file_size();
	}
}
else {
	for (const auto& entry : fs::directory_iterator(path)) {
		if (!entry.is_regular_file())
			continue;
		totalSize += entry.file_size();
	}
}
return totalSize;
	}

	HashStream::HashStream(Algorithm algorithm) : ctx(EVP_MD_CTX_new()), ok(false) {
		ok = ctx != nullptr && EVP_DigestInit_ex(ctx, algorithm == Algorithm::Sha1 ? EVP_sha1() : EVP_sha256(), nullptr) == 1;
	}

	HashStream::~HashStream() {
		EVP_MD_CTX_free(ctx);
	}

	bool HashStream::Update(const void *data, size_t size) {
		ok = ok && EVP_DigestUpdate(ctx, data, size) == 1;
		return ok;
	}

	std::string HashStream::Final() {
		unsigned char digest[EVP_MAX_MD_SIZE];
		unsigned int length = 0;
		const bool done = ok && EVP_DigestFinal_ex(ctx, digest, &length) == 1;
		ok = false; // a context is finalised once
		if (!done)
			return {};
		static const char hex[] = "0123456789abcdef";
		std::string text;
		text.reserve(2 * length);
		for (unsigned int i = 0; i < length; ++i) {
			text += hex[digest[i] >> 4];
			text += hex[digest[i] & 0x0f];
		}
		return text;
	}

	// The hash of the whole stream, read from its start; empty if hashing failed.
	static std::string HashOfStream(std::istream &data, HashStream::Algorithm algorithm) {
		HashStream hash(algorithm);
		std::vector<char> buffer(hash_util::BUFFER_SIZE);
		hash_util::RestartFileStream(data);
		while (data.good()) {
			data.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
			const std::streamsize readLength = data.gcount();
			if (readLength > 0 && !hash.Update(buffer.data(), static_cast<size_t>(readLength)))
				return {};
		}
		return hash.Final();
	}

	std::string GetSHA1(std::istream &data) {
		return HashOfStream(data, HashStream::Algorithm::Sha1);
	}

	// FD-7785: the MD Drive package manifest carries a sha256 for mdd-dd.tgz, so a download can
	// be checked before anything is extracted from it.
	std::string GetSHA256(std::istream &data) {
		return HashOfStream(data, HashStream::Algorithm::Sha256);
	}

	std::string SanitizeHtmlForDisplay(std::string html) {
		// Drop paired blocks first so the closing tag doesn't survive.
		static const std::regex kBlocks(
			R"(<\s*(script|style|iframe|object|embed|form|link|meta|base|svg|math)\b[^>]*>[\s\S]*?<\s*/\s*\1\s*>)",
			std::regex::icase);
		html = std::regex_replace(html, kBlocks, "");
		// Then any leftover self-closing or malformed tag from the same set.
		static const std::regex kSelfClosing(
			R"(<\s*/?\s*(script|style|iframe|object|embed|form|link|meta|base|svg|math)\b[^>]*/?>)",
			std::regex::icase);
		html = std::regex_replace(html, kSelfClosing, "");
		// Strip on* event-handler attributes (onerror=, onclick=, ...).
		static const std::regex kOnAttrs(
			R"(\s+on[a-zA-Z]+\s*=\s*(?:"[^"]*"|'[^']*'|[^\s>]+))",
			std::regex::icase);
		html = std::regex_replace(html, kOnAttrs, "");
		// Neutralize javascript:/vbscript:/data: URLs on href/src/action.
		static const std::regex kBadUrl(
			R"((\s(?:href|src|xlink:href|action|formaction|poster|background)\s*=\s*["']?)\s*(?:javascript|vbscript|data)\s*:)",
			std::regex::icase);
		html = std::regex_replace(html, kBadUrl, "$1blocked:");
		return html;
	}

	std::string LoadReleaseNotes(const std::string& path) {
		try {
			std::error_code ec;
			if (fs::exists(path, ec)) {
				std::ifstream in_stream(path);
				std::stringstream buffer;
				buffer << in_stream.rdbuf();
				in_stream.close();
				// FD-7796: sanitize before returning so every consumer of
				// LoadReleaseNotes -- FlashManager, ToolkitUpgrade -- is
				// covered without individual call sites having to remember.
				return SanitizeHtmlForDisplay(buffer.str());
			}
			else {
				logWrite(LogLevel::info, 0, "file not exists", path);
				return "";
			}
		}
		catch (const std::exception& ec) {
			auto ec_string = ec.what();
			logWrite(LogLevel::error, 0, "cannot load release node", ec_string);
			return "";
		}
	}

	std::string GetCurrentEpochTime() {
		auto now = std::chrono::system_clock::now();
		auto epoch = now.time_since_epoch();
		auto seconds = std::chrono::duration_cast<std::chrono::seconds>(epoch).count();
		return std::to_string(seconds);
	};

	std::string FormatDatetime(std::time_t time) {
		std::tm tm;
		localtime_s(&tm, &time);
		char buffer[32];
		std::strftime(buffer, sizeof(buffer), "%a %m/%d/%Y %I:%M %p", &tm);
		return std::string(buffer);
	}

	std::string getFormattedDateTime() {
		std::time_t t = std::time(nullptr);
		std::tm *tm = std::localtime(&t);

		char buffer[32];
		std::strftime(buffer, sizeof(buffer), "%a %m/%d/%Y %I:%M %p", tm);

		return std::string(buffer);
	}

	std::string GenerateName(std::string filename) {
		auto getCurrentDate = []() {
			auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
			struct tm* timeinfo;
			char buffer[80];

			timeinfo = std::localtime(&now);
			std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", timeinfo);
			std::string date(buffer);
			return date;
		};

		std::ostringstream oss;
		oss << filename << "-" << getCurrentDate() << "-" << GetCurrentEpochTime();

		return oss.str();
	}

	void GetFiles(const std::string& path, std::function<bool(std::string)> include_callback, std::function<bool(std::string)> exclude_callback, bool recursive) {
		std::error_code ec;
		std::ostringstream oss;
		if (!fs::exists(path, ec)) {
			std::ostringstream oss;
			oss << "Error processing: " << path << " - " << ec.message() << std::endl;
			logError(oss.str(), 0);
			// Clear error code for next iteration
			oss.clear();
			ec.clear();
			return;
		}

		if (std::filesystem::is_regular_file(path, ec) && !exclude_callback(path))
		{
			include_callback(path);
			return;
		}

		if (ec) {
			oss << "Error processing: " << path << " - " << ec.message() << std::endl;
			logError(oss.str(), 0);
			// Clear error code for next iteration
			oss.clear();
			ec.clear();
		}

		if (recursive) {
			for (std::filesystem::directory_entry entry : std::filesystem::recursive_directory_iterator(path, ec))
			{
				std::string filePath = entry.path().string();
				if (std::filesystem::is_regular_file(entry.path()) && !exclude_callback(filePath))
				{
					include_callback(filePath);
				}

				if (ec) {
					oss << "Error processing: " << filePath << " - " << ec.message() << std::endl;
					logError(oss.str(), 0);
					// Clear error code for next iteration
					oss.clear();
					ec.clear();
				}
			}
		}
		else {
			for (const auto & entry : std::filesystem::directory_iterator(path, ec))
			{
				std::string filePath = entry.path().string();
				if (std::filesystem::is_regular_file(entry.path()) && !exclude_callback(filePath))
				{
					include_callback(filePath);
				}

				if (ec) {
					oss << "Error processing: " << filePath << " - " << ec.message() << std::endl;
					logError(oss.str(), 0);
					// Clear error code for next iteration
					oss.clear();
					ec.clear();
				}
			}
		}
	}

	std::vector<char> GetAvailableDriveLetters()
	{
		std::string powershell_cmd = R"(Get-PSDrive -PSProvider FileSystem | Select-Object -ExpandProperty Name | Format-List)";
		std::string output = PowerShell(powershell_cmd).value_or("");

		std::vector<char> availableDriveLetters;
		if (!output.empty())
		{
			for (char letter = 'A'; letter <= 'Z'; ++letter)
			{
				if (output.find(letter) == std::string::npos)
					availableDriveLetters.push_back(letter);
			}
		}

		return availableDriveLetters;
	}

	std::time_t GetLastBootUpTime() {
		/*std::string command = "wmic os get lastbootuptime /format:list";
		std::string output = PowerShell(command).value_or("");
		std::string wmic_time;

		std::string marker = "LastBootUpTime=";
		size_t pos = output.find(marker);
		if (pos != std::string::npos) {
			wmic_time = output.substr(pos + marker.length());
			// Trim leading and trailing whitespace
			wmic_time.erase(0, wmic_time.find_first_not_of(" \t\n\r\f\v"));
			wmic_time.erase(wmic_time.find_last_not_of(" \t\n\r\f\v") + 1);
		}*/

		std::string command = "(Get-WmiObject -Class Win32_OperatingSystem).LastBootUpTime";
		std::string wmic_time = PowerShell(command).value_or("");
		if (wmic_time.length() < 15) {
			throw std::runtime_error("Invalid WMIC LastBootUpTime format");
		}

		// Extract date and time components
		// 'yyyymmddHHMMSS'
		std::string date_time = wmic_time.substr(0, 14);
		// 'This represents fractional seconds (milliseconds)'
		std::string fractional_seconds = wmic_time.substr(14, 6);
		// 'This is the timezone offset in minutes from UTC (Coordinated Universal Time)'
		std::string timezone_offset = wmic_time.substr(21);

		// Parse the datetime components
		std::tm timeinfo = { 0 };
		timeinfo.tm_year = std::stoi(date_time.substr(0, 4)) - 1900;
		timeinfo.tm_mon = std::stoi(date_time.substr(4, 2)) - 1;
		timeinfo.tm_mday = std::stoi(date_time.substr(6, 2));
		timeinfo.tm_hour = std::stoi(date_time.substr(8, 2));
		timeinfo.tm_min = std::stoi(date_time.substr(10, 2));
		timeinfo.tm_sec = std::stoi(date_time.substr(12, 2));

		// Convert std::tm to time_t (epoch time)
		std::time_t epoch_time = std::mktime(&timeinfo);
		if (epoch_time == -1) {
			throw std::runtime_error("mktime failed");
		}

		return epoch_time;

	}

	bool IsMetadefenderKioskInstalled() {
		return GetMetadefenderKioskInfo()["installed"].bool_value();
	}

	json11::Json::object GetMetadefenderKioskInfo() {
		json11::Json::object info{
			{ "installed", false },
			{ "display_name", "" },
			{ "display_version", "" },
			{ "publisher", "" },
			{ "install_date", "" }
		};

		std::string ps_script = R"(
									$paths = @(
									  'HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*',
									  'HKLM:\Software\Wow6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*',
									  'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*'
									)

									Get-ItemProperty $paths -ErrorAction SilentlyContinue |
									Where-Object { $_.DisplayName -like '*MetaDefender Kiosk*' } |
									Select-Object -First 1 DisplayName, DisplayVersion, Publisher, InstallDate |
									ConvertTo-Json
								)";

		std::optional<std::string> output = Utils::PowerShell(ps_script);
		if (!output.has_value() || output->empty()) {
			logWrite(LogLevel::info, 0, "[GetMetadefenderKioskInfo] MetaDefender Kiosk not found in Uninstall registry", {});
			return info;
		}

		auto parsed = Utils::ParseJson(output.value());
		if (!parsed.has_value() || !parsed->is_object()) {
			logWrite(LogLevel::error, 0, "[GetMetadefenderKioskInfo] Failed to parse PowerShell output", output.value());
			return info;
		}

		const auto &obj = parsed->object_items();
		auto get_str = [&obj](const std::string &key) -> std::string {
			auto it = obj.find(key);
			return (it != obj.end() && it->second.is_string()) ? it->second.string_value() : "";
		};

		info["installed"] = true;
		info["display_name"] = get_str("DisplayName");
		info["display_version"] = get_str("DisplayVersion");
		info["publisher"] = get_str("Publisher");
		info["install_date"] = get_str("InstallDate");
		return info;
	}

    long long getLastModifiedTimeEpoch(const std::string& filePath) {
        HANDLE hFile = CreateFile(
			Utils::ToWString(filePath).c_str(),
            GENERIC_READ,
            FILE_SHARE_READ,
            NULL,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            NULL
        );

        if (hFile == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError(); // FD-8760: why, not only that it failed
            logWrite(LogLevel::error, 0, "Failed to open file", json11::Json::object({ { "path", filePath },
                    { "windows_error", static_cast<int>(error) }, { "reason", GetErrorMessage(error) } }));
            return -1;
        }

        FILETIME ftWrite;
        if (!GetFileTime(hFile, NULL, NULL, &ftWrite)) {
            logWrite(LogLevel::error, 0, "Failed to get file times", {});
            CloseHandle(hFile);
            return -1;
        }

        CloseHandle(hFile);

        // Convert FILETIME to ULARGE_INTEGER for arithmetic
        ULARGE_INTEGER uli;
        uli.LowPart = ftWrite.dwLowDateTime;
        uli.HighPart = ftWrite.dwHighDateTime;

        // FILETIME is in 100-nanosecond intervals since January 1, 1601 (UTC)
        // Convert to seconds since the Unix epoch (January 1, 1970)
        constexpr long long WINDOWS_TO_UNIX_EPOCH_DIFF = 11644473600LL; // Seconds difference
        constexpr long long HUNDRED_NANOSECONDS_TO_SECONDS = 10000000LL;

        return (uli.QuadPart / HUNDRED_NANOSECONDS_TO_SECONDS) - WINDOWS_TO_UNIX_EPOCH_DIFF;
	}

	std::string Base64_encode(const std::string& input)
    {
        BIO *p_bio_b64 = nullptr;
        BIO *p_bio_mem = nullptr;

        try
        {
            // make chain: p_bio_b64 <--> p_bio_mem
            p_bio_b64 = BIO_new(BIO_f_base64());
            if (!p_bio_b64) {
                return "";
            }
            BIO_set_flags(p_bio_b64, BIO_FLAGS_BASE64_NO_NL); //No newlines every 64 characters or less

            p_bio_mem = BIO_new(BIO_s_mem());
            if (!p_bio_mem) {
                return "";
            }
            BIO_push(p_bio_b64, p_bio_mem);

            // write input to chain
            // write sequence: input -->> p_bio_b64 -->> p_bio_mem
            if (BIO_write(p_bio_b64, input.c_str(), input.size()) <= 0) {
                return "";
            }

            if (BIO_flush(p_bio_b64) <= 0) {
                return "";
            }

            // get result
            char *p_encoded_data = nullptr;
            auto  encoded_len    = BIO_get_mem_data(p_bio_mem, &p_encoded_data);
            if (!p_encoded_data) {
                return "";
            }

            std::string result(p_encoded_data, encoded_len);

            // clean
            BIO_free_all(p_bio_b64);

            return result;
        }
        catch (...)
        {
            if (p_bio_b64) { BIO_free_all(p_bio_b64); }
            return "";
        }
    }

    std::string Base64_decode(const std::string& input)
    {
        BIO *p_bio_mem = nullptr;
        BIO *p_bio_b64 = nullptr;

        try
        {
            // make chain: p_bio_b64 <--> p_bio_mem
            p_bio_b64 = BIO_new(BIO_f_base64());
            if (!p_bio_b64) {
                return "";
            }
            BIO_set_flags(p_bio_b64, BIO_FLAGS_BASE64_NO_NL); //Don't require trailing newlines

            p_bio_mem = BIO_new_mem_buf((void*)input.c_str(), input.length());
            if (!p_bio_mem) {
                return "";
            }
            BIO_push(p_bio_b64, p_bio_mem);

            // read result from chain
            // read sequence (reverse to write): buf <<-- p_bio_b64 <<-- p_bio_mem
            std::vector<char> buf((input.size()*3/4)+1);
            std::string result;
            for (;;)
            {
                auto nread = BIO_read(p_bio_b64, buf.data(), buf.size());
                if (nread  < 0) {
                    return "";
                }
                if (nread == 0) { break; } // eof

                result.append(buf.data(), nread);
            }

            // clean
            BIO_free_all(p_bio_b64);

            return result;
        }
        catch (...)
        {
            if (p_bio_b64) { BIO_free_all(p_bio_b64); }
            return "";
        }
    }

	std::string base32_encode(const unsigned char* data, size_t length) {
		static const char base32Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
		std::string encoded;
		encoded.reserve((length + 4) / 5 * 8);

		unsigned int buffer = 0;
		int bitsLeft = 0;
		for (size_t i = 0; i < length; ++i) {
			buffer <<= 8;
			buffer |= data[i] & 0xFF;
			bitsLeft += 8;
			while (bitsLeft >= 5) {
				encoded += base32Alphabet[(buffer >> (bitsLeft - 5)) & 0x1F];
				bitsLeft -= 5;
			}
		}

		if (bitsLeft > 0) {
			buffer <<= (5 - bitsLeft);
			encoded += base32Alphabet[buffer & 0x1F];
		}

		while (encoded.size() % 8 != 0) {
			encoded += '=';
		}

		return encoded;
	}

	std::string GenerateSecretKey() {
		unsigned char buffer[10];
		if (!RAND_bytes(buffer, sizeof(buffer))) {
			return {};
		}
        std::string secretKey = base32_encode(buffer, sizeof(buffer));
		//auto secretKey =Utils::Base64_encode(std::string(reinterpret_cast<char*>(buffer, sizeof(buffer))));
		return secretKey;
	}

	std::string GetErrorMessage(DWORD errorCode) {
		char *msgBuffer = nullptr;
		size_t size = FormatMessageA(
				FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM,
				nullptr,
				errorCode,
				0,
				reinterpret_cast<LPSTR>(&msgBuffer),
				0,
				nullptr);

		std::string message(msgBuffer, size);
		LocalFree(msgBuffer); // Free the buffer allocated by FormatMessageA
		TrimNewline(message);
		return message;
	}

	void TrimNewline(std::string &str) {
		size_t pos = str.find_last_not_of(".\r\n");
		if (pos != std::string::npos) {
			str = str.substr(0, pos + 1);
		}
	}

	/* FD-7254 | a torn write (unclean eject / process abort) can leave a drive.db3 that
	   exists but is not a SQLite database; opening it throws SQLITE_NOTADB (error 26),
	   which aborted flashing after the wipe and crashed the service at startup. */
	bool IsValidSQLiteDatabase(const std::filesystem::path &path) {
		std::error_code ec;
		if (!std::filesystem::exists(path, ec))
			return false;
		const auto size = std::filesystem::file_size(path, ec);
		if (ec)
			return false;
		if (size == 0)
			return true; // SQLite treats an empty file as a new database
		char header[16] = {};
		std::ifstream file(path, std::ios::binary);
		if (!file.read(header, sizeof(header)))
			return false;
		static constexpr char kSQLiteMagic[16] = "SQLite format 3"; // trailing '\0' is part of the magic
		return std::equal(std::begin(header), std::end(header), std::begin(kSQLiteMagic));
	}

	unsigned long ReadOpenError(const std::filesystem::path &path) {
		const HANDLE file = CreateFileW(path.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE)
			return GetLastError();
		CloseHandle(file);
		return 0;
	}

	OtpDbState CheckOtpDatabase(const std::filesystem::path &path, unsigned long *openError) {
		const auto unreadable = [openError](unsigned long error) {
			if (openError)
				*openError = error;
			return OtpDbState::Unreadable;
		};
		std::error_code ec;
		const bool exists = std::filesystem::exists(path, ec);
		/* FD-8760: Windows would not even say whether it is there (its folder may not be read). That is not "missing":
		   a drive whose lock cannot be seen must not be taken for one that has none. */
		if (ec && ec.value() != ERROR_FILE_NOT_FOUND && ec.value() != ERROR_PATH_NOT_FOUND)
			return unreadable(static_cast<unsigned long>(ec.value()));
		if (!exists)
			return OtpDbState::Missing;
		const auto size = std::filesystem::file_size(path, ec);
		if (ec)
			return unreadable(static_cast<unsigned long>(ec.value()));
		if (size == 0)
			return OtpDbState::Corrupt;
		/* FD-8760: before the header check, which reads the file: a file Windows will not open reads as no header, and
		   the drive was reported corrupted ("Please unenroll") on a PC whose policy denied reading removable drives. */
		if (const auto error = ReadOpenError(path); error != 0)
			return unreadable(error);
		if (!IsValidSQLiteDatabase(path))
			return OtpDbState::Corrupt;
		return IsOtpDatabaseIntegrityOk(path) ? OtpDbState::Ok : OtpDbState::Corrupt;
	}

	bool QuarantineCorruptDatabase(const std::filesystem::path &path) {
		std::error_code ec;
		auto quarantine_path = path;
		quarantine_path += ".corrupt";
		std::filesystem::remove(quarantine_path, ec);
		std::filesystem::rename(path, quarantine_path, ec);
		if (ec) // keep the drive usable even when the rename itself fails
			std::filesystem::remove(path, ec);
		logWrite(LogLevel::error, 0, simple_format("[OTP] Quarantined corrupt database: % (moved to %)", path, quarantine_path), {});
		return !std::filesystem::exists(path, ec);
	}

bool CopyOTPDatabase(const std::filesystem::path &source, const std::filesystem::path &destination, int maxAttempts, std::error_code *error) {
		constexpr int32_t retry_delay_ms = 200;
		int attempts = 0;
		const auto fail = [error](std::error_code reason) {
			if (error)
				*error = reason;
			return false;
		};
		const auto windows = [](unsigned long code) { return std::error_code(static_cast<int>(code), std::system_category()); };

		/* Guard the sink: an unmounted drive used to yield "settings\drive.db3" (process CWD) or
		   "F:settings\drive.db3" (F:'s own working directory), so this wrote the OTP database
		   somewhere other than the drive and still reported success. */
		if (destination.empty() || destination.is_relative()) {
			logError(simple_format("[OTP] Refusing to copy OTP database to non-absolute destination: %", destination.string()), 0);
			return fail(windows(ERROR_PATH_NOT_FOUND));
		}
		if (source.empty() || source.is_relative()) {
			logError(simple_format("[OTP] Refusing to copy OTP database from non-absolute source: %", source.string()), 0);
			return fail(windows(ERROR_PATH_NOT_FOUND));
		}
		if (!std::filesystem::exists(source)) {
			logError(simple_format("[TEMP] Source OTP database does not exist: %", source), 0);
			return fail(windows(ERROR_FILE_NOT_FOUND));
		}
		/* FD-8760: a database Windows will not let the Toolkit read read as "not a valid SQLite database" (291 times in the
		   customer's log, on a PC that denied reading removable drives): say why, and hand the caller the real error. */
		if (const auto open_error = ReadOpenError(source); open_error != 0) {
			logError(simple_format("[TEMP] Source OTP database cannot be read: % (Windows error %: %)", source, open_error,
					GetErrorMessage(open_error)), 0);
			return fail(windows(open_error));
		}
		if (!IsValidSQLiteDatabase(source)) {
			/* FD-7254 | never propagate a corrupt drive database into the toolkit workspace */
			logError(simple_format("[TEMP] Source OTP database is not a valid SQLite database, skip copy: %", source), 0);
			return fail(windows(ERROR_INVALID_DATA));
		}

		while (true) {
			std::error_code ec;
			std::filesystem::copy_file(source, destination, fs::copy_options::overwrite_existing, ec);
			if (!ec) {
				logWrite(LogLevel::info, 0, simple_format("[TEMP] Success to copy OTP database: from % to %", source, destination), {});
				return true;
			}
			logError(simple_format("[TEMP] Failed to copy OTP database: from % to % (error %), retrying...", source, destination, ec.message()), 0);
			if (maxAttempts > 0 && ++attempts >= maxAttempts) {
				logError(simple_format("[TEMP] Giving up copying OTP database from % after % attempts", source, attempts), 0);
				return fail(ec);
			}

			if (!std::filesystem::exists(source, ec)) {
				logError(simple_format("Source % OTP database no longer exists: %", source, ec), 0);
				return fail(windows(ERROR_FILE_NOT_FOUND));
			}
			if (!std::filesystem::exists(destination.parent_path(), ec)) {
				logError(simple_format("Destination % OTP database no longer exists: %", source, ec), 0);
				return fail(windows(ERROR_PATH_NOT_FOUND));
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(retry_delay_ms));
		}
		return true;
	}
bool containsColon(const std::string &filename) {
	return filename.find(':') != std::string::npos;
}

void ProcessRunner::CloseHandles() {
	if (_hProcess != nullptr) {
		CloseHandle(_hProcess);
		_hProcess = nullptr;
	}
	if (_hThread != nullptr) {
		CloseHandle(_hThread);
		_hThread = nullptr;
	}
	ZeroMemory(&_pi, sizeof(PROCESS_INFORMATION));
}

ProcessRunner::ProcessRunner() :
		_hProcess(nullptr), _hThread(nullptr) {
	ZeroMemory(&_pi, sizeof(PROCESS_INFORMATION));
}
ProcessRunner::~ProcessRunner() {
	CloseHandles();
}
bool ProcessRunner::LaunchWithShell(const std::wstring &command) {
	if (_hProcess != nullptr) {
		CloseHandles();
	}

	STARTUPINFOW si = { sizeof(STARTUPINFOW) };
	std::wstring cmdLine = L"\"" + SystemProgram(L"powershell.exe").wstring() + L"\" -Command \"" + command + L"\"";
	std::vector<wchar_t> cmd(cmdLine.begin(), cmdLine.end());
	cmd.push_back(L'\0');

	// Create process with restricted token for security
	BOOL success = ::CreateProcessW(
			nullptr, // No module name (use command line)
			static_cast<LPWSTR>(cmd.data()), // Command line
			nullptr, // Process handle not inheritable
			nullptr, // Thread handle not inheritable
			FALSE, // Set handle inheritance to FALSE
			CREATE_NO_WINDOW, // No console window
			nullptr, // Use parent's environment block
			nullptr, // Use parent's starting directory
			&si, // Pointer to STARTUPINFO structure
			&_pi // Pointer to PROCESS_INFORMATION structure
	);

	if (!success) {
		DWORD error = GetLastError();
		logError(simple_format("[ProcessRunner] Launch a process failed, error %", error), 0);
		return false;
	}

	_hProcess = _pi.hProcess;
	_hThread = _pi.hThread;
	return true;
}
bool ProcessRunner::Launch(const std::wstring &command) {
	if (_hProcess != nullptr) {
		CloseHandles();
	}

	STARTUPINFOW si = { sizeof(STARTUPINFOW) };
	std::vector<wchar_t> cmd(command.begin(), command.end());
	cmd.push_back(L'\0');

	BOOL success = ::CreateProcessW(
			nullptr,
			static_cast<LPWSTR>(cmd.data()),
			nullptr,
			nullptr,
			FALSE,
			CREATE_NO_WINDOW,
			nullptr,
			nullptr,
			&si,
			&_pi
	);

	if (!success) {
		DWORD error = GetLastError();
		logError(simple_format("[ProcessRunner] Launch failed, error %", error), 0);
		return false;
	}

	_hProcess = _pi.hProcess;
	_hThread = _pi.hThread;
	return true;
}
static void TerminateProcessTree(DWORD parentPid) {
	HANDLE hSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (hSnapshot == INVALID_HANDLE_VALUE) {
		return;
	}

	PROCESSENTRY32 pe = {};
	pe.dwSize = sizeof(PROCESSENTRY32);

	if (Process32First(hSnapshot, &pe)) {
		do {
			if (pe.th32ParentProcessID == parentPid) {
				// Recursively terminate children first
				TerminateProcessTree(pe.th32ProcessID);

				HANDLE hChild = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
				if (hChild != nullptr) {
					::TerminateProcess(hChild, 1);
					WaitForSingleObject(hChild, 1000);
					CloseHandle(hChild);
				}
			}
		} while (Process32Next(hSnapshot, &pe));
	}

	CloseHandle(hSnapshot);
}

bool ProcessRunner::Terminate() {
	if (_hProcess == nullptr) {
		return false;
	}

	// Terminate child processes first
	DWORD pid = GetProcessId(_hProcess);
	if (pid != 0) {
		TerminateProcessTree(pid);
	}

	// Terminate the main process with exit code 1
	BOOL success = ::TerminateProcess(_hProcess, 1);
	const DWORD error = success ? ERROR_SUCCESS : GetLastError();

	/* Wait briefly to ensure process termination. FD-8780: ending the children above can end the process itself --
	   a console program's conhost.exe is one of them, and the program exits once its console is gone. TerminateProcess
	   on a process already exiting (or gone) fails with access denied, yet it is stopped: so it counts as one, and
	   only a process still running after the wait is a failure. Seen as about 1 stop in 15 answered Error. */
	const bool ended = WaitForSingleObject(_hProcess, 1000) == WAIT_OBJECT_0;
	if (!success && !ended) {
		logError(simple_format("[ProcessRunner] Terminate a process failed, error %", error), 0);
		return false;
	}

	CloseHandles();
	return true;
}

ProcessRunner::WaitResult ProcessRunner::WaitWithCondition(std::function<bool()> stopChecker, DWORD checkPeriodMS, DWORD *exitCode) {
	if (_hProcess == nullptr) {
		return WaitResult::NoProcess;
	}

	while (true) {
		// Wait for the process with a timeout to allow stop checker evaluation
		DWORD result = WaitForSingleObject(_hProcess, checkPeriodMS);

		if (result == WAIT_OBJECT_0) {
			// Process has exited normally
			if (exitCode != nullptr) {
				GetExitCodeProcess(_hProcess, exitCode);
			}
			CloseHandles();
			return WaitResult::Completed;
		} else if (result == WAIT_TIMEOUT) {
			// Timeout occurred, check stop condition
			if (stopChecker && stopChecker()) {
				if (Terminate()) {
					return WaitResult::Stopped;
				}
				return WaitResult::Error;
			}
			// Continue waiting
		} else {
			DWORD error = GetLastError();
			logError(simple_format("[ProcessRunner] Wait for a process failed, error %", error), 0);
			CloseHandles();
			return WaitResult::Error;
		}
	}
	return WaitResult::Error; // Unreachable, but included for completeness
}
std::vector<uint8_t> readFileToVector(const std::string& filepath) {
    std::ifstream file(filepath, std::ios::binary | std::ios::ate); // open at end to get size
    if (!file) {
        throw std::runtime_error("Failed to open file: " + filepath);
    }
	//std::ifstream file(filepath);

    std::streamsize size = file.tellg();
    if (size < 0) {
        throw std::runtime_error("Failed to get file size: " + filepath);
    }
    file.seekg(0, std::ios::beg); // rewind to beginning
    std::vector<uint8_t> buffer(static_cast<size_t>(size));
    if (!file.read(reinterpret_cast<char*>(buffer.data()), size)) {
        throw std::runtime_error("Failed to read file: " + filepath);
    }
	// Trim trailing '\n' and '\r'
	while (!buffer.empty() && (buffer.back() == '\n' || buffer.back() == '\r')) {
		buffer.pop_back();
	}
    return buffer;
}

namespace {

constexpr DWORD kLocalBufChars = 32768;

/** Single machine-wide root: %PROGRAMDATA%\MetaDefender\MetaDefenderDriveToolkit (same for SYSTEM and all users). */
fs::path GetToolkitSharedDataRoot()
{
	wchar_t programData[kLocalBufChars];
	DWORD n = GetEnvironmentVariableW(L"PROGRAMDATA", programData, kLocalBufChars);
	fs::path root;
	if (n > 0 && n < kLocalBufChars) {
		root = fs::path(programData) / L"MetaDefender" / L"MetaDefenderDriveToolkit";
	} else {
		root = fs::path(L"C:\\ProgramData") / L"MetaDefender" / L"MetaDefenderDriveToolkit";
	}
	std::error_code ec;
	fs::create_directories(root, ec);
	return root;
}

void MigrateDtkDrivesDatabaseIfNeeded(const fs::path& newPath)
{
	std::error_code ec;
	if (fs::exists(newPath, ec))
		return;

	const auto moveOrCopy = [](const fs::path& from, const fs::path& to) -> bool {
		std::error_code e;
		fs::rename(from, to, e);
		if (!e)
			return true;
		fs::copy_file(from, to, fs::copy_options::overwrite_existing, e);
		if (e)
			return false;
		fs::remove(from, e);
		return true;
	};

	const auto migrateFromDir = [&](const fs::path& oldDir) -> bool {
		const fs::path oldDb = oldDir / L"dtkdrives.db3";
		if (!fs::exists(oldDb, ec))
			return false;
		fs::create_directories(newPath.parent_path(), ec);
		const fs::path oldJournal = oldDir / L"dtkdrives.db3-journal";
		const fs::path newJournal(newPath.wstring() + L"-journal");
		if (!moveOrCopy(oldDb, newPath))
			return false;
		if (fs::exists(oldJournal, ec))
			moveOrCopy(oldJournal, newJournal);
		return true;
	};

	wchar_t exePath[MAX_PATH];
	if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) != 0) {
		const fs::path exeDir = fs::path(exePath).parent_path();
		if (migrateFromDir(exeDir))
			return;
	}
	migrateFromDir(fs::current_path());
}

} // namespace

fs::path GetToolkitLogFilePath()
{
	// FD-7976: the name carries this session's start time (FD-6810), so it is fixed once per
	// process. Rebuilding it on every call gave callers after startup -- the support package,
	// CopyToolkitLogToDrive -- a later timestamp naming a file that does not exist.
	static const fs::path kPath = [] {
		constexpr wchar_t kLogFileName[] = L"MetaDefenderDriveToolkit_";
		fs::path logDir = GetToolkitSharedDataRoot() / L"Log";
		std::error_code ec;
		fs::create_directories(logDir, ec);
		return logDir / std::wstring(kLogFileName).append(ToWString(FormatGmtLogTime())).append(L".log");
	}();
	return kPath;
}

fs::path GetToolkitDtkDrivesDatabasePath()
{
	static const fs::path kPath = [] {
		fs::path dataDir = GetToolkitSharedDataRoot() / L"Data";
		std::error_code ec;
		fs::create_directories(dataDir, ec);
		fs::path p = dataDir / L"dtkdrives.db3";
		MigrateDtkDrivesDatabaseIfNeeded(p);
		return p;
	}();
	return kPath;
}

fs::path GetToolkitUsbWorkspaceRoot()
{
	fs::path root = GetToolkitSharedDataRoot() / L"UsbData";
	std::error_code ec;
	fs::create_directories(root, ec);
	return root;
}

json11::Json GetDefaultSettings() {
	constexpr const char *const default_settings = R"({"archive_engine": {"config": {"cli_extraction": false, "cli_extraction.cli_file_path": "", "gpg_asymmetric_enable": false, "gpg_asymmetric_enable.gpg_homedir": "", "gpg_path": "", "log_level": "info"}}, "archive_handling": {"enable": true, "extract_office": true, "extract_task_failed": false, "extract_task_failed.extracted_partially": false, "limit_max_file_size": 455173, "max_number_files": 200, "max_recursion_level": 5, "max_size_files": 200, "scan_archive": true, "skipped_extraction.file_type": ["fat", "hfs", "ole", "zstd"], "timeout": 3}, "autoUpdateSystemTime": true, "central_mgmt": {"auto_sync_report_after_scan": false, "auto_sync_settings": false, "min_cm_version": "", "registration_code": "", "update_from_cm": {"drive_update": false, "engine_update": false}, "url": ""}, "coo": {"active": false, "enable": false, "forbidden_list": []}, "dlp": {"active": false, "certainty_threshold": "High", "detect": {"ccn": true, "certainty_threshold": 3, "cidr": true, "context": 5, "enable": true, "ipv4": true, "ssn": true}, "enable": false, "hitlimit": 10, "interrupt": true, "nameformat": "${original.basename|long}_proactive-dlp-processed_by_OPSWAT_MetaDefender_${dataid}.${original.extension}", "regex": {"enable": false, "regexlist": []}, "timeout": 4}, "engine_policy": {"engine_outdated_days": 14, "engine_outdated_number": {"ADV": {"input": 0, "max": 8, "min": 0}, "ENT": {"input": 0, "max": 6, "min": 0}, "PRO": {"input": 0, "max": 3, "min": 0}}}, "general": {"eula_accepted": false, "keyboard": "en", "language": "en", "sample_sharing": false, "sample_sharing_apikey": "", "version": "4.5.5.999"}, "license": {"activation_key": "", "deployment_id": "", "expiration": 0, "first_activation": true, "license_type": "", "product_name": ""}, "reports": {"cm_server": "", "formats": {"clean_file_report": false, "csv": true, "json": true, "pdf": true, "text": true}, "remove_report_after_sync": false, "report_path": "/data/reports/"}, "scan": {"external_scanner_timeout": 15,  "global_scan_timeout": 120, "limit_max_file_size": 701330, "max_file_size": 200, "diff_scan": false, "days": 30, "per_engine_scan_timeout": 15}, "scan_results_settings": {"bios_vulnerabilities": true, "cancelled_scans": true, "skipped_files": true}, "storage": {"percent": 0, "space_used": 0, "total_space": 0}, "system_policy": {"enforce_engines_ready": false, "version_outdated": {"days": 90, "enable": false}}, "vulnerability": {"active": false, "enable": false, "severity": "IMPORTANT", "timeout_scanning": 1}})";
	return json11::JsonParse(default_settings);
}

std::string ToString(const std::wstring &wstr) {
	if (wstr.empty())
		return {};

	int utf8_length = WideCharToMultiByte(
			CP_UTF8,
			0,
			wstr.data(),
			static_cast<int>(wstr.size()),
			nullptr,
			0,
			nullptr,
			nullptr);

	if (utf8_length == 0)
		return {};

	std::string result(utf8_length, 0);

	WideCharToMultiByte(
			CP_UTF8,
			0,
			wstr.data(),
			static_cast<int>(wstr.size()),
			result.data(),
			utf8_length,
			nullptr,
			nullptr);

	return result;
}

std::string Sha256Hex(const std::string &input) {
	return SimpleWeb::Crypto::to_hex_string(SimpleWeb::Crypto::sha256(input));
}

std::string Md5Hex(const std::string &input) {
	return SimpleWeb::Crypto::to_hex_string(SimpleWeb::Crypto::md5(input));
}

json11::Json::object MakeEnrollmentFlags(const std::string &deployment_id, const std::string &serial_number, bool enrolled) {
	static constexpr const char *OTP_SECRET_KEY = "<redacted>";

	json11::Json::object flags;
	if (serial_number.empty()) {
		logWrite(LogLevel::info, 0, "[MakeEnrollmentFlags] skipped: empty serial_number", {});
		return flags;
	}

	if (!deployment_id.empty()) {
		flags[deployment_id] = enrolled
			? Sha256Hex(deployment_id + Sha256Hex(serial_number))
			: Sha256Hex(deployment_id + Sha256Hex(deployment_id));
	}

	std::string otpKey = Md5Hex(std::string(OTP_SECRET_KEY) + Md5Hex(serial_number));
	std::transform(otpKey.begin(), otpKey.end(), otpKey.begin(), [](unsigned char c) {
		return static_cast<char>(std::toupper(c));
	});
	flags[otpKey] = enrolled
		? Sha256Hex(serial_number + Sha256Hex(serial_number))
		: Sha256Hex(serial_number + Sha256Hex(OTP_SECRET_KEY));

	return flags;
}

std::filesystem::path DriveRelativePath(const std::string &dos_drive, const std::filesystem::path &relative) {
	if (dos_drive.empty())
		return {};

	/* Normalise the three shapes GetNtfsDriveLetter/dos_drive can carry ("F", "F:", "F:\") to a
	   rooted "F:\" so the join below produces an absolute path. Anything longer is already a real
	   path (mount folder, UNC) and is used as-is. */
	std::string root = dos_drive;
	const auto is_letter = [](char c) {
		return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
	};
	if (root.size() == 1 && is_letter(root[0]))
		root += ":\\";
	else if (root.size() == 2 && is_letter(root[0]) && root[1] == ':')
		root += '\\';

	auto path = fs::path(root) / relative;
	if (path.is_relative()) {
		// A drive-relative or CWD-relative result would silently read/write the wrong location.
		logWrite(LogLevel::error, 0,
				simple_format("[DriveRelativePath] refusing non-absolute path % (dos_drive=%)", path.string(), dos_drive), {});
		return {};
	}
	return path;
}

std::filesystem::path ExtendedLengthPath(const std::filesystem::path &path) {
	if (path.empty())
		return path;
	std::error_code ec;
	const auto full = fs::absolute(path, ec);
	if (ec)
		return path;
	const std::wstring &text = full.native();
	if (text.rfind(LR"(\\?\)", 0) == 0 || text.rfind(LR"(\\.\)", 0) == 0)
		return full;
	if (text.rfind(LR"(\\)", 0) == 0)
		return LR"(\\?\UNC\)" + text.substr(2);
	return LR"(\\?\)" + text;
}

bool FlushDriveVolume(const std::string &dos_drive, const char *operation) {
	const char *op = (operation != nullptr) ? operation : "?";
	if (dos_drive.empty()) {
		// Drive not mounted. The caller already skipped its writes for the same reason.
		logWrite(LogLevel::info, 0,
				simple_format("[FlushDriveVolume] skipped: no drive letter (operation=%)", op), {});
		return false;
	}

	/* \\.\X: addresses the VOLUME, not a file and not the physical disk. Reuse DriveRelativePath's
	   normalisation so we accept the same three shapes dos_drive can carry, then take the letter. */
	const auto root = DriveRelativePath(dos_drive, {});
	const auto root_str = root.string();
	/* Exactly "X:\" -- the normalised drive-letter form. A mount folder ("C:\mnt\drive") also has
	   ':' at index 1, so testing that alone would open and flush C: instead, and report success
	   for a drive that was never flushed. */
	const auto is_letter = [](char c) {
		return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
	};
	if (root_str.size() != 3 || root_str[1] != ':' || root_str[2] != '\\' || !is_letter(root_str[0])) {
		/* A mount folder or UNC path: there is no \\.\X: form to open, so FD-7665's guarantee does
		   NOT hold for it -- none of the callers set FILE_FLAG_WRITE_THROUGH, so their writes stay
		   subject to the write-back cache. Unreachable today, because GetNtfsDriveLetter only ever
		   yields "X:", but it is a gap and not a fallback. */
		logWrite(LogLevel::info, 0,
				simple_format("[FlushDriveVolume] skipped: % is not a drive-letter volume (operation=%)", dos_drive, op), {});
		return false;
	}

	const std::wstring volume_path = std::wstring(L"\\\\.\\") + static_cast<wchar_t>(root_str[0]) + L':';

	HANDLE volume = CreateFileW(volume_path.c_str(), GENERIC_WRITE,
	                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
	                            OPEN_EXISTING, 0, nullptr);
	if (volume == INVALID_HANDLE_VALUE) {
		// Non-fatal: the bytes are written, they are just not guaranteed on media yet. The usual
		// cause is running without the privilege a volume handle needs.
		logWrite(LogLevel::error, 0,
				simple_format("[FlushDriveVolume] could not open % (operation=%): %",
						dos_drive, op, GetLastErrorAsString()), {});
		return false;
	}

	const bool flushed = (FlushFileBuffers(volume) != 0);
	if (!flushed) {
		logWrite(LogLevel::error, 0,
				simple_format("[FlushDriveVolume] flush failed on % (operation=%): %",
						dos_drive, op, GetLastErrorAsString()), {});
	} else {
		logWrite(LogLevel::info, 0,
				simple_format("[FlushDriveVolume] committed cached writes on % (operation=%)", dos_drive, op), {});
	}
	CloseHandle(volume);
	return flushed;
}

bool WriteJsonToFile(const std::filesystem::path &path, const json11::Json &json_data, std::error_code *error) {
	const auto fail = [error](unsigned long windows_error) {
		if (error)
			*error = std::error_code(static_cast<int>(windows_error), std::system_category());
		return false;
	};
	const auto crt_error = [](unsigned long fallback) {
		unsigned long value = 0;
		_get_doserrno(&value);
		return value != 0 ? value : fallback;
	};
	if (path.empty() || path.is_relative()) {
		// Caller lost the drive letter (drive not mounted). Writing here would land in the
		// process CWD instead of on the drive; refuse once instead of logging a cascade.
		logWrite(LogLevel::error, 0,
				simple_format("[WriteJsonToFile] skipped: not an absolute path %", path.string()), {});
		return fail(ERROR_PATH_NOT_FOUND);
	}
	try {
		std::ofstream stream;
		_set_doserrno(0);
		stream.open(path, std::ofstream::trunc | std::ofstream::out);

		if (!stream.is_open()) {
			const unsigned long open_error = crt_error(ERROR_OPEN_FAILED);
			logWrite(LogLevel::error, 0, simple_format("[WriteJsonToFile] Failed to open file for writing (Windows error %)", open_error), path.string());
			// Check if parent directory exists
			auto parent = path.parent_path();
			std::error_code ec;
			if (!fs::exists(parent, ec)) {
				logWrite(LogLevel::error, 0, simple_format("[WriteJsonToFile] Parent directory does not exist: %", parent.string()), {});
				return fail(open_error);
			}

			// Check write permission to parent directory (Windows)
			if (_waccess(parent.wstring().c_str(), 02) != 0) {
				logWrite(LogLevel::error, 0, simple_format("[WriteJsonToFile] No write permission to directory: % (errno: %)", parent.string(), strerror(errno)), {});
				return fail(open_error);
			}

			// If file exists, check if it's writable
			if (fs::exists(path, ec)) {
				if (_waccess(path.wstring().c_str(), 02) != 0) {
					logWrite(LogLevel::error, 0, simple_format("[WriteJsonToFile] No write permission to file: % (errno: %)", path.string(), strerror(errno)), {});
				}

				// Check file attributes (read-only, etc.)
				DWORD attrs = GetFileAttributesW(path.wstring().c_str());
				if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
					logWrite(LogLevel::error, 0, simple_format("[WriteJsonToFile] File is read-only: %", path.string()), {});
					return fail(open_error);
				}
			}
			return fail(open_error);
		}

		//logWrite(LogLevel::info, 0, simple_format("[WriteJsonToFile] JsonData written to file: %, %", path.string(), json_data.dump()), nullptr);

		stream << json_data.dump();

		if (stream.fail()) {
			const unsigned long write_error = crt_error(ERROR_WRITE_FAULT);
			logWrite(LogLevel::error, 0, simple_format("[WriteJsonToFile] Failed to write to settings.json (Windows error %)", write_error), path.string());
			stream.close();
			return fail(write_error);
		}

		/* FD-8691 (Copilot review): a document smaller than the stream's buffer is still in the buffer here, and only the
		 * close writes it to the file. A volume that is full or gone fails there, so the close is what says whether the
		 * file was written; checked before, a failed write reported success (an enrollment then skipped its rollback). */
		_set_doserrno(0);
		stream.close();
		if (stream.fail()) {
			const unsigned long close_error = crt_error(ERROR_WRITE_FAULT);
			logWrite(LogLevel::error, 0, simple_format("[WriteJsonToFile] Failed to finish writing the file (Windows error %)", close_error), path.string());
			return fail(close_error);
		}
		return true;
	} catch (const std::exception &e) {
		logWrite(LogLevel::error, 0, simple_format("[WriteJsonToFile] Write to file %, Exception occurred: %", path.string(), e.what()), {});
		return fail(ERROR_GEN_FAILURE);
	} catch (...) {
		logWrite(LogLevel::error, 0, simple_format("[WriteJsonToFile] Unknown exception occurred while handling file: %", path.string()), {});
		return fail(ERROR_GEN_FAILURE);
	}
}
std::optional<json11::Json> ReadJsonFromFile(const std::filesystem::path &file_path) {
	if (file_path.empty() || file_path.is_relative()) {
		/* Caller lost the drive letter (drive not mounted yet). Reading here would resolve against
		   the process CWD, not the drive; report it once instead of emitting the whole
		   open-failed / parent-missing / permission cascade below. */
		logWrite(LogLevel::debug, 0,
				simple_format("[ReadJsonFromFile] skipped: not an absolute path %", file_path.string()), {});
		return std::nullopt;
	}
	// Check existence
	std::error_code ec;

	// Read file content
	std::ifstream ifile(file_path, std::ios::in | std::ios::binary);
	if (!ifile.is_open()) {
		// FD-8760: the Windows error too: "Failed to open file" alone hid a PC that denied reading removable drives.
		const auto open_error = ReadOpenError(file_path);
		logError(simple_format("Failed to open file: % (Windows error %: %)", file_path.string(), open_error, GetErrorMessage(open_error)), 0);
		// Check if parent directory exists
		auto parent = file_path.parent_path();
		std::error_code ec;
		if (!fs::exists(parent, ec)) {
			logWrite(LogLevel::error, 0, simple_format("[ReadJsonFromFile] Parent directory does not exist: %", parent.string()), {});
			return std::nullopt;
		}

		// Check read permission to parent directory
		if (_waccess(parent.wstring().c_str(), 04) != 0) {
			logWrite(LogLevel::error, 0, simple_format("[ReadJsonFromFile] No read permission to directory: % (errno: %)", parent.string(), strerror(errno)), {});
			return std::nullopt;
		}

		// If file exists, check if it's readable
		if (fs::exists(file_path, ec) && _waccess(file_path.wstring().c_str(), 04) != 0) {
			logWrite(LogLevel::error, 0, simple_format("[ReadJsonFromFile] No read permission to file: % (errno: %)", file_path.string(), strerror(errno)), {});
		}
		return std::nullopt;
	}
	const std::string file_content((std::istreambuf_iterator<char>(ifile)), std::istreambuf_iterator<char>());
	ifile.close();
	if (file_content.empty()) {
		logError(simple_format("File is empty: %", file_path.string()), 0);
		return std::nullopt;
	}

	// Parse content to json
	std::string parse_err;
	auto root = json11::Json::parse(file_content, parse_err);
	if (!parse_err.empty()) {
		logError(simple_format("Parse file's content to json failed:\nfile: %; error: %", file_path.string(), parse_err), 0);
		return std::nullopt;
	}
	return root;
}

json11::Json::object MergeJson(json11::Json::object from, json11::Json::object to, uint64_t max_depth) {
	if (max_depth == 0) {
		return to;
	}
	--max_depth;
	for (auto &element : from) {
		if (to.end() == to.find(element.first)) {
			to.insert(element);
		} else {
			if (element.second.is_object()) {
				to[element.first] = MergeJson(element.second.object_items(), to[element.first].object_items(), max_depth);
			} else {
				to[element.first] = element.second;
			}
		}
	}
	return to;
}

std::wstring ToWString(const std::string &str) {
	if (str.empty())
		return std::wstring();

	int size_needed = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, nullptr, 0);

	std::wstring result(size_needed - 1, 0);

	MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, &result[0], size_needed);

	return result;
}

bool CalculateMd5(const std::uint8_t* input, std::size_t input_size,
                  std::array<std::uint8_t, comm::kMd5Size>& digest) {
	EVP_MD_CTX* ctx = EVP_MD_CTX_new();
	if (!ctx) return false;
	unsigned int len = 0;
	const bool ok =
		EVP_DigestInit_ex(ctx, EVP_md5(), nullptr) == 1 &&
		EVP_DigestUpdate(ctx, input, input_size) == 1 &&
		EVP_DigestFinal_ex(ctx, digest.data(), &len) == 1;
	EVP_MD_CTX_free(ctx);
	return ok && len == comm::kMd5Size;
}

bool ReadCommCluster(const fs::path &file_path,
                     comm::CommunicationCluster &out,
                     comm::Md5Function md5_fn) {
	std::error_code ec;
	if (!fs::exists(file_path, ec)) return false;
	HANDLE h = CreateFileW(file_path.wstring().c_str(), GENERIC_READ,
	                       FILE_SHARE_READ, nullptr, OPEN_EXISTING,
	                       FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) return false;
	auto *buf = reinterpret_cast<std::uint8_t*>(&out);
	DWORD remaining = comm::kClusterSize;
	while (remaining > 0) {
		DWORD n = 0;
		if (!ReadFile(h, buf, remaining, &n, nullptr) || n == 0) {
			CloseHandle(h);
			return false;
		}
		buf += n;
		remaining -= n;
	}
	CloseHandle(h);
	return comm::ValidateCluster(out, md5_fn)
	       == comm::ValidationResult::Valid;
}

bool WriteCommCluster(const fs::path &file_path,
                      const comm::CommunicationCluster &cluster) {
	// Publish via "write-fresh-temp, then MoveFileEx with WRITE_THROUGH":
	//
	//   1. Write the 4096-byte cluster into a sibling `.tmp` file using
	//      FILE_FLAG_WRITE_THROUGH | FILE_FLAG_NO_BUFFERING (data hits
	//      media synchronously; the file's cluster is on disk before we
	//      close).
	//   2. MoveFileEx(tmp, final, MOVEFILE_REPLACE_EXISTING |
	//      MOVEFILE_WRITE_THROUGH). The intra-volume rename is atomic
	//      on NTFS, and WRITE_THROUGH commits the parent directory's
	//      INDEX update to media before the call returns.
	//
	// Together this closes the ~9 s Windows-vs-SMC visibility lag that a
	// plain in-place overwrite has on a fresh drive: SMC's raw-NTFS
	// reader sees the new entry on its next poll instead of waiting the
	// NTFS lazy-writer interval. The whole procedure is non-privileged,
	// so DTK (admin) and LiveScan (invoker) use the same code path.
	//
	// NO_BUFFERING requires sector-aligned buffer, offset, and I/O size;
	// we memcpy the cluster into a VirtualAlloc'd buffer, which is
	// page-aligned to 4096 (satisfies any sector size we'll see).
	const fs::path tmp_path = fs::path(file_path).concat(L".tmp");
	std::error_code ec;
	if (fs::exists(tmp_path, ec)) {
		// Leftover .tmp from a crashed previous publish -- CREATE_ALWAYS
		// below overwrites it, but drop attributes first so the create
		// isn't refused because of a stale FILE_ATTRIBUTE_HIDDEN etc.
		SetFileAttributesW(tmp_path.wstring().c_str(), FILE_ATTRIBUTE_NORMAL);
	}

	HANDLE h = CreateFileW(tmp_path.wstring().c_str(), GENERIC_WRITE, 0, nullptr,
	                       CREATE_ALWAYS,
	                       FILE_ATTRIBUTE_NORMAL
	                           | FILE_FLAG_WRITE_THROUGH
	                           | FILE_FLAG_NO_BUFFERING,
	                       nullptr);
	if (h == INVALID_HANDLE_VALUE) return false;

	void *aligned_buf = VirtualAlloc(nullptr, comm::kClusterSize,
	                                 MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	if (aligned_buf == nullptr) {
		CloseHandle(h);
		DeleteFileW(tmp_path.wstring().c_str());
		return false;
	}
	std::memcpy(aligned_buf, &cluster, comm::kClusterSize);

	DWORD written = 0;
	bool ok = (WriteFile(h, aligned_buf, comm::kClusterSize, &written, nullptr) != 0)
	       && (written == comm::kClusterSize);
	if (ok) ok = (FlushFileBuffers(h) != 0);
	CloseHandle(h);
	VirtualFree(aligned_buf, 0, MEM_RELEASE);
	if (!ok) {
		DeleteFileW(tmp_path.wstring().c_str());
		return false;
	}

	// MoveFileEx with MOVEFILE_REPLACE_EXISTING refuses to replace a hidden
	// destination, so strip hidden first and re-apply after the rename.
	if (fs::exists(file_path, ec)) {
		SetFileAttributesW(file_path.wstring().c_str(), FILE_ATTRIBUTE_NORMAL);
	}
	if (!MoveFileExW(tmp_path.wstring().c_str(),
	                 file_path.wstring().c_str(),
	                 MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DeleteFileW(tmp_path.wstring().c_str());
		return false;
	}
	const DWORD attrs = GetFileAttributesW(file_path.wstring().c_str());
	if (attrs != INVALID_FILE_ATTRIBUTES) {
		SetFileAttributesW(file_path.wstring().c_str(), attrs | FILE_ATTRIBUTE_HIDDEN);
	}
	return true;
}

namespace {
// FD-7252 v2: publish a 4096-byte comm::CommunicationCluster (see comm_record.h)
// into `boot/md-drive.ctl` on the drive's 2nd partition. SMC / initrd read
// the same file (or the underlying raw cluster while unmounted) to learn
// what state the drive is in. The caller supplies the FAT32 (2nd)
// partition root via `drive_info["boot_drive"]` -- the NTFS `dos_drive`
// field is a different partition and is NOT what to open.
//
// BootMode is a single sequential value; each publish stores exactly one
// state -- last writer wins, no bit composition. DTK writes DTK while it
// runs and None when shutting down; Kiosk was the headless (no-ui) mode,
// which the DTK no longer has.
constexpr wchar_t kDtkStatusRelativePath[] = L"boot\\md-drive.ctl";

// Shared with LiveScan so both writers of md-drive.ctl on the same drive
// serialize the 4096-byte cluster write against each other.
constexpr wchar_t kDtkStatusMutexName[] = L"OpswatDtkStatusFile";
constexpr DWORD  kDtkStatusMutexTimeoutMs = 3000;

comm::BootMode ComputeDtkMode(bool running) {
	if (!running) return comm::BootMode::None;
	return comm::BootMode::DTK;
}

class NamedMutexLock {
public:
	explicit NamedMutexLock(const wchar_t *name, DWORD timeout_ms) {
		_handle = CreateMutexW(nullptr, FALSE, name);
		if (!_handle) return;
		const DWORD r = WaitForSingleObject(_handle, timeout_ms);
		_locked = (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED);
	}
	~NamedMutexLock() {
		if (_locked) ReleaseMutex(_handle);
		if (_handle) CloseHandle(_handle);
	}
	bool acquired() const { return _locked; }
	NamedMutexLock(const NamedMutexLock &) = delete;
	NamedMutexLock &operator=(const NamedMutexLock &) = delete;
private:
	HANDLE _handle = nullptr;
	bool _locked = false;
};
} // namespace

void WriteDtkStatusOnDrive(const json11::Json &drive_info, bool running) {
	const std::string model = drive_info["model"].string_value();
	if (model.rfind("MD Drive", 0) != 0) return;
	const std::string boot_drive = drive_info["boot_drive"].string_value();
	if (boot_drive.empty()) return;

	// boot_drive is a `\\?\Volume{GUID}\` path (already ending with `\`)
	// referring to the drive's FAT partition. EnsurePathEnding is a no-op
	// on such a path and would still guard against a caller that passes
	// a bare letter form like "F:".
	const fs::path file_path = fs::path(Filesystem::EnsurePathEnding(boot_drive)) / kDtkStatusRelativePath;

	// Refresh-only: DTK never creates the marker here. If md-drive.ctl is
	// missing, initrd hasn't published its Boot cluster yet and there is no
	// prior state to preserve -- skip so we don't misrepresent the drive.
	std::error_code ec;
	if (!fs::exists(file_path, ec)) return;

	NamedMutexLock lock(kDtkStatusMutexName, kDtkStatusMutexTimeoutMs);
	if (!lock.acquired()) {
		logWrite(LogLevel::warn, 0, "[DtkStatus] mutex acquisition timed out; skipping write", boot_drive);
		return;
	}
	try {
		comm::CommunicationCluster current{};
		const bool current_valid = ReadCommCluster(file_path, current, CalculateMd5);
		const comm::BootMode new_mode = ComputeDtkMode(running);

		// No state change AND the current cluster is already intact: skip the
		// write, per the header's "increment on publish" rule -- no publish
		// means no sequence bump.
		if (current_valid && current.active_entity == new_mode) return;

		const std::uint64_t new_sequence = current_valid ? current.sequence + 1 : 1;
		comm::CommunicationCluster next{};
		if (!comm::InitializeCluster(next, comm::HostType::Windows, new_mode,
		                             new_sequence, CalculateMd5)) {
			logWrite(LogLevel::warn, 0, "[DtkStatus] InitializeCluster failed", file_path.string());
			return;
		}
		if (!WriteCommCluster(file_path, next)) {
			logWrite(LogLevel::warn, 0, "[DtkStatus] write cluster failed", file_path.string());
			return;
		}

		// Read back and verify the record we just landed. A failed read-back
		// only warns -- the write itself already succeeded per WriteFile /
		// FlushFileBuffers; a mismatch here would indicate a torn/interrupted
		// write that the next publish will overwrite anyway.
		comm::CommunicationCluster readback{};
		if (!ReadCommCluster(file_path, readback, CalculateMd5) ||
		    readback.sequence != new_sequence) {
			logWrite(LogLevel::warn, 0, "[DtkStatus] read-back verify failed", file_path.string());
		}
	} catch (const std::exception &e) {
		logWrite(LogLevel::warn, 0, "[DtkStatus] exception writing marker", e.what());
	}
}

namespace {
constexpr wchar_t kParagonService[] = L"ParagonLinuxFSMounter";
constexpr DWORD kServiceWaitMs = 30000;
constexpr DWORD kServicePollMs = 250;

struct ScHandleCloser { void operator()(SC_HANDLE handle) const { CloseServiceHandle(handle); } };
using ScHandle = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, ScHandleCloser>;

ScHandle OpenParagonService(DWORD access) {
	const ScHandle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
	if (!manager)
		return ScHandle{};
	return ScHandle(OpenServiceW(manager.get(), kParagonService, access));
}

DWORD ServiceState(SC_HANDLE service) {
	SERVICE_STATUS_PROCESS status{};
	DWORD needed = 0;
	if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status), sizeof(status), &needed))
		return 0;
	return status.dwCurrentState;
}

bool WaitForServiceState(SC_HANDLE service, DWORD wanted) {
	for (DWORD waited = 0; waited < kServiceWaitMs; waited += kServicePollMs) {
		if (ServiceState(service) == wanted)
			return true;
		Sleep(kServicePollMs);
	}
	return ServiceState(service) == wanted;
}

ServiceControl RealParagonControl() {
	return ServiceControl{
		[] {
			const ScHandle service = OpenParagonService(SERVICE_QUERY_STATUS);
			const DWORD state = service ? ServiceState(service.get()) : 0;
			return state == SERVICE_RUNNING || state == SERVICE_START_PENDING;
		},
		[] {
			const ScHandle service = OpenParagonService(SERVICE_QUERY_STATUS | SERVICE_STOP);
			if (!service)
				return false;
			SERVICE_STATUS status{};
			ControlService(service.get(), SERVICE_CONTROL_STOP, &status);
			return WaitForServiceState(service.get(), SERVICE_STOPPED);
		},
		[] {
			const ScHandle service = OpenParagonService(SERVICE_QUERY_STATUS | SERVICE_START);
			if (!service)
				return false;
			StartServiceW(service.get(), 0, nullptr);
			return WaitForServiceState(service.get(), SERVICE_RUNNING);
		},
	};
}

// One pause for every write that overlaps: stopped by the first, started again by the last.
std::mutex g_paragon_pause_mutex;
int g_paragon_pause_users = 0;
bool g_paragon_paused = false;
// Left while the service is paused: a Toolkit that dies mid-write starts it again at its next start.
fs::path ParagonPausedMarker() {
#ifdef CREATORTEST
	return fs::temp_directory_path() / "mdd_creator_test_paragon-paused";
#else
	return GetToolkitSharedDataRoot() / L"paragon-paused";
#endif
}

#ifdef CREATORTEST
// A test that reaches a flash must never stop the machine's service: until a test sets one, there is none running.
ServiceControl g_paragon_control{ [] { return false; }, [] { return true; }, [] { return true; } };
#else
ServiceControl g_paragon_control = RealParagonControl();
#endif
} // namespace

#ifdef CREATORTEST
ServiceControl SetParagonServiceControl(ServiceControl control) {
	std::lock_guard lock(g_paragon_pause_mutex);
	std::swap(g_paragon_control, control);
	return control;
}
#endif

ParagonPause::ParagonPause() {
	std::lock_guard lock(g_paragon_pause_mutex);
	if (g_paragon_pause_users++ > 0)
		return;
	try {
		if (!g_paragon_control.isRunning()) {
			// Stopped by a run that died mid-write: StartParagonLeftPaused leaves it to this pause, which starts it again.
			std::error_code ec;
			g_paragon_paused = fs::exists(ParagonPausedMarker(), ec);
			return;
		}
		g_paragon_paused = true;
		if (!(std::ofstream(ParagonPausedMarker()) << "paused for an image write\n"))
			logWrite(LogLevel::warn, 0, "[ParagonPause] no paused marker written; a crash now leaves the service stopped", {});
		if (g_paragon_control.stop())
			logWrite(LogLevel::info, 0, "[ParagonPause] ParagonLinuxFSMounter stopped for the image write; it is started again afterwards", {});
		else
			logWrite(LogLevel::error, 0, "[ParagonPause] ParagonLinuxFSMounter did not stop; the image write may not open the disk", {});
	} catch (const std::exception &e) {
		logError(simple_format("[ParagonPause] %", e.what()), 0);
	}
}

ParagonPause::~ParagonPause() {
	try {
		std::lock_guard lock(g_paragon_pause_mutex);
		if (--g_paragon_pause_users > 0 || !g_paragon_paused)
			return;
		g_paragon_paused = false;
		// The marker goes only once the service runs again, so a failed start is tried again at the next start-up.
		if (!g_paragon_control.start()) {
			logWrite(LogLevel::error, 0, "[ParagonPause] ParagonLinuxFSMounter could not be started again", {});
			return;
		}
		std::error_code ec;
		fs::remove(ParagonPausedMarker(), ec);
		logWrite(LogLevel::info, 0, "[ParagonPause] ParagonLinuxFSMounter started again", {});
	} catch (const std::exception &e) {
		logError(simple_format("[ParagonPause] %", e.what()), 0);
	}
}
void StartParagonLeftPaused() {
	try {
		std::lock_guard lock(g_paragon_pause_mutex);
		std::error_code ec;
		if (g_paragon_pause_users > 0 || !fs::exists(ParagonPausedMarker(), ec))
			return;
		if (!g_paragon_control.isRunning() && !g_paragon_control.start()) {
			logWrite(LogLevel::error, 0, "[ParagonPause] ParagonLinuxFSMounter, left stopped by an earlier run, could not be started", {});
			return;
		}
		fs::remove(ParagonPausedMarker(), ec);
		logWrite(LogLevel::info, 0, "[ParagonPause] ParagonLinuxFSMounter, left stopped by an earlier run, runs again", {});
	} catch (const std::exception &e) {
		logError(simple_format("[ParagonPause] %", e.what()), 0);
	}
}
} //namespace Utils
