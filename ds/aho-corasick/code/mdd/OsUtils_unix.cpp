#include "../OsUtils.h"
#include "../FilesystemUtils.h"
#include "../Closer.h"
#include <string>
#include <wordexp.h>
#include <dlfcn.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>

using namespace std;

using PID = pid_t;
static const auto INVALID_PID = -1;

static std::string getSettingsDir()
{
#ifdef __APPLE__
	return "/Library/Application Support/OPSWAT/MetaDefender Client/";
#else
	return "/opt/Metadefender/";
#endif
}

std::string OsUtils::GetTempDir()
{
	return "/tmp/";
}

std::string OsUtils::ExpandEnvironmentStrings(std::string path)
{
	wordexp_t result;
	if (wordexp(path.c_str(), &result, WRDE_NOCMD) != 0)
	{
		return path;
	}

	std::string resultStr = result.we_wordv[0];
	wordfree(&result);

	return resultStr;
}

std::string OsUtils::GetModulePath()
{
	Dl_info info;
	if (dladdr(reinterpret_cast<const void *>(GetModulePath), &info) == 0)
	{
		return {};
	}

	return Filesystem::Basename(info.dli_fname);
}

std::string OsUtils::GetMdProxyExePath(json11::Json )
{
	return GetModulePath() + "/mdproxy";
}

std::string OsUtils::EnsureMdLocalSettingsDir()
{
	auto dir = getSettingsDir();
	Filesystem::MakePath(dir);
	return dir;
}

std::string OsUtils::EnsureMdGlobalSettingsDir()
{
	auto dir = getSettingsDir();
	Filesystem::MakePath(dir);
	return dir;
}

std::string OsUtils::GetStartingLoggingLevel()
{
	return "";
}

pid_t OsUtils::Spawn(std::string cwd, std::string appPath, FILE*& fpStdin, FILE*& fpStdout, FILE*& fpStderr)
{
	static const unsigned int filePathMaxSize = 4096;		// not sure about this max
	char filePath[filePathMaxSize] = {};
	strncpy(filePath, appPath.c_str(), appPath.size());
	const char* argv[] = { filePath, nullptr };

	return Spawn(cwd, appPath, argv, fpStdin, fpStdout, fpStderr);
}

inline pid_t Spawn(std::string dir, std::string exe, std::vector<std::string> args, FILE*& fpStdin, FILE*& fpStdout, FILE*& fpStderr)
{
	using namespace std;
	vector<const char*> argv;
	argv.push_back(exe.c_str());
	for (auto& arg : args) {
		argv.push_back(arg.c_str());
	}
	argv.push_back(nullptr);
	auto pid =  OsUtils::Spawn(dir, exe, &argv.front(), fpStdin,  fpStdout, fpStderr);
	if (pid == -1)
		fpStdin = fpStdout = fpStderr = nullptr;
	return pid;
}

inline pid_t Spawn(std::string dir, std::string exe, std::vector<std::string> args, file_ptr& childIn, file_ptr& childOut, file_ptr& childErr)
{
	FILE* fpStdin;
	FILE* fpStdout;
	FILE* fpStderr;
	auto pid = Spawn(dir, exe, args, fpStdin, fpStdout, fpStderr);
	childIn = fpStdin;
	childOut = fpStdout;
	childErr = fpStderr;
	return pid;
}

pid_t OsUtils::Spawn(std::string dir, std::string exe, const char* argv[], FILE*& fpStdin, FILE*& fpStdout, FILE*& fpStderr)
{
	static const unsigned int PIPE_READ = 0;
	static const unsigned int PIPE_WRITE = 1;

	int stdinPipe[2] = {};
	int stdoutPipe[2] = {};
	int stderrPipe[2] = {};
	int childPid = -1;

	if (pipe2(stdinPipe, O_CLOEXEC) < 0)
	{
		goto error_cleanup;
	}

	if (pipe2(stdoutPipe, O_CLOEXEC) < 0)
	{
		goto error_cleanup;
	}

	if (pipe2(stderrPipe, O_CLOEXEC) < 0)
	{
		goto error_cleanup;
	}

	childPid = fork();
	if (childPid == 0)
	{
		if (dup2(stdinPipe[PIPE_READ], STDIN_FILENO) == -1)
		{
			goto error_cleanup;
		}

		if (dup2(stdoutPipe[PIPE_WRITE], STDOUT_FILENO) == -1)
		{
			goto error_cleanup;
		}

		if (dup2(stderrPipe[PIPE_WRITE], STDERR_FILENO) == -1)
		{
			goto error_cleanup;
		}

		close(stdinPipe[PIPE_READ]);
		close(stdinPipe[PIPE_WRITE]);
		close(stdoutPipe[PIPE_READ]);
		close(stdoutPipe[PIPE_WRITE]);
		close(stderrPipe[PIPE_READ]);
		close(stderrPipe[PIPE_WRITE]);

		int execResult = execvp(exe.c_str(), const_cast<char**>(argv));
		_exit(execResult);
	}
	else if (childPid > 0)
	{
		close(stdinPipe[PIPE_READ]);
		close(stdoutPipe[PIPE_WRITE]);
		close(stderrPipe[PIPE_WRITE]);

		fpStdin = fdopen(stdinPipe[PIPE_WRITE], "w");
		fpStdout = fdopen(stdoutPipe[PIPE_READ], "r");
		fpStderr = fdopen(stderrPipe[PIPE_READ], "r");
	}
	else
	{
		goto error_cleanup;
	}

	return childPid;

error_cleanup:
	close(stdinPipe[PIPE_READ]);
	close(stdinPipe[PIPE_WRITE]);
	close(stdoutPipe[PIPE_READ]);
	close(stdoutPipe[PIPE_WRITE]);
	close(stderrPipe[PIPE_READ]);
	close(stderrPipe[PIPE_WRITE]);

	return -1;
}

string OsUtils::GetCommandLine(int argc, const char* argv[])
{
	vector<string> argvArr(argv, argv + argc);
	std::string args;
	for (std::string arg : argvArr)
		args += " " + arg;

	return args;
}

void OsUtils::ExitProcess(uint32_t dw)
{
	_exit(dw);
}

void OsUtils::Sleep(uint32_t t)
{
	sleep(t);
}

struct SpawnInfo {
    pid_t pid;
    file_ptr fpStdin;
    file_ptr fpStdout;
    file_ptr fpStderr;
};

static SpawnInfo Spawn_safe(std::string dir, std::string exe, std::vector<std::string> args) {
    FILE* fpStdin = nullptr;
    FILE* fpStdout = nullptr;
    FILE* fpStderr = nullptr;
    auto pid = Spawn(dir, exe, args, fpStdin, fpStdout, fpStderr);
    SpawnInfo info;
    info.pid = pid;
    info.fpStdin = fpStdin;
    info.fpStdout = fpStdout;
    info.fpStderr = fpStderr;

    return info;
}

json11::Json::object OsUtils::GetPeInfo(std::string path) 
{
	stringstream ss;

	auto cmd = "/os/prod-scripts/coo_exiftool.sh";
	vector<string> args = { path };

	auto process = Spawn_safe("", cmd, args);
	if (process.pid == INVALID_PID)
	{
		return json11::Json::object({{"err", "Invalid PID"}});
	}

	// wait for the child process
	auto pid = PidObject(process.pid);
	
	if (process.fpStdout != NULL) {
		char line[256];
		while (fgets(line, sizeof(line), process.fpStdout.get()) != NULL)
			ss << line;
	}

	auto stdOut = ss.str();
	std::string err;

	if (stdOut.size() <= 0)
		return json11::Json::object({{"err", "No JSON Result to parse"}});

	auto parsedResponse = json11::Json::parse(stdOut, err);

	if (!err.empty() || !parsedResponse.is_array() || !(parsedResponse.array_items().size() > 0))
		return json11::Json::object({{"err", "Could not parse stdOut as JSON"}});

	// exiftool seems to return a json array with a single object for contents
	auto parsedObj = parsedResponse[0].object_items();
	return parsedObj;
}

json11::Json::object OsUtils::GetCertInfo(std::string path)
{
	stringstream ss;

	auto cmd = "/os/prod-scripts/coo_osslsigncode.sh";
	vector<string> args = { path };

	auto process = Spawn_safe("", cmd, args);
	if (process.pid == INVALID_PID)
	{
		return json11::Json::object({{"err", "Invalid PID"}});
	}

	// wait for the child process
	auto pid = PidObject(process.pid);
	
	if (process.fpStdout != NULL) {
		char line[256];
		while (fgets(line, sizeof(line), process.fpStdout.get()) != NULL)
			ss << line;
	}

	auto stdOut = ss.str();
	
	// Perform regex capture on string, take first capture group
	// \/O=([\w\d\s]*)\/

    regex keyRgx(R"(\/O=([\w\d\s\.\,]*)\/)"); // Rgx recovery key
    smatch matches; // Regex groups

	vector<string> originList;

	if(!std::regex_search(stdOut, matches, keyRgx)) {
        return json11::Json::object({
			{"err", "No organization regex match found!"}
		});
	}

	for (auto match : matches) {
		auto result = match.str();
		if (match.str().find("=") == string::npos) // Inside capture group, it has discard outside pattern /O=<group>/
			originList.push_back(match.str());
	}

	auto company = (originList.size() > 0) ? originList[0] : "";
	return json11::Json::object({
		{"company", company}
	});
}

OsUtils::ProcessExitCode OsUtils::WaitForExitCode(pid_t pid) {
		int status = -1;
		auto childPid = waitpid(pid, &status, 0);
		if(WIFEXITED(status)) {
			return OsUtils::ProcessExitCode::SUCCEED;
		}
		else {
			return OsUtils::ProcessExitCode::FAILED;
		}
}

json11::Json OsUtils::EvaluateCOO(json11::Json input) {
	auto data = input.object_items();
	auto fileType = data["file_info"]["file_type"].string_value();
	auto filePath = data["file_path"].string_value();

	std::vector<std::string> CooFileTypes = {
								"application/x-dosexec", 
								"application/octet-stream", 
								"application/vnd.microsoft.portable-executable",
								"application/zip"
								};

	auto a = s2upper(fileType.c_str());
	json11::Json::object resultObj;

	for (auto mime : CooFileTypes) {
		if (fileType.find(mime) != string::npos) {
			auto peJson = OsUtils::GetPeInfo(filePath); 
			auto certJson = OsUtils::GetCertInfo(filePath); 

			resultObj["pe"] = peJson;
			resultObj["cert_info"] = certJson;
			return json11::Json(resultObj);
		}
	}

	return json11::Json();
}