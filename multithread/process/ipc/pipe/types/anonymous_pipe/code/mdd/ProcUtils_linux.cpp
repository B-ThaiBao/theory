#include "../ProcUtils.h"

#include "../FilesystemUtils.h"

#include <string>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>

using namespace std;

namespace
{

std::string findExeInLine(std::string line)
{
	// looking for last delimiter
	size_t pos = line.find_last_of('/');
	if (pos == std::string::npos)
	{
		return line;
	}

	bool found = false;
	while (!found)
	{
		pos = line.find_first_of(' ', static_cast<int>(pos));
		if (pos == std::string::npos)
		{
			break;
		}

		if (Filesystem::DoesFileExist(line.substr(0, static_cast<int>(pos))))
		{
			found = true;
		}
        else
        {
            ++pos;
        }
	}

	if (!found)
	{
		return line;
	}

	return line.substr(0, static_cast<int>(pos));
}

std::string getExeOutput(std::string commandPath, std::string path)
{
	// Workaround to redirect errors from command line
	int nullFd = open("/dev/null", O_WRONLY | O_APPEND);
	int errFd = dup(STDERR_FILENO);
    dup2(nullFd, STDERR_FILENO);

    std::string commandToExec = commandPath + path; // not portable, change it in future
	FILE *fp = popen(commandToExec.c_str(), "r");
	if (fp == NULL) {
		printf("Failed to run command\n" );
		exit(1);
	}

	char tmpPath[PATH_MAX] = {};
	std::string data;
	while (fgets(tmpPath, sizeof(tmpPath) - 1, fp) != nullptr)
	{
		data.append(tmpPath);
	}

	pclose(fp);

	dup2(errFd, STDERR_FILENO);
    close(errFd);
    close(nullFd);
		
	return data;
}

void getFirstArgFromCmdline(std::string cmdline, std::string &firstArg)
{
	for (size_t index = 0; index < cmdline.size(); ++index)
	{
		if (std::isprint(cmdline[index]) == 0)
		{
			firstArg = cmdline.substr(0, index);
			return;
		}
	}

	firstArg = cmdline;
}

std::string exeForPid(pid_t pid)
{
	std::string exePath = "/proc/" + std::to_string(pid) + "/exe";
	char pidPath[PATH_MAX] = {};
	if (readlink(exePath.c_str(), pidPath, PATH_MAX) == -1)
	{
		return "";
	}

	return pidPath;
}

std::string cmdlineForPid(pid_t pid)
{
	std::string cmdPath = "/proc/" + std::to_string(pid) + "/cmdline";
	int fd = open(cmdPath.c_str(), O_RDONLY);
	if(fd == -1)
	{
		return "";
	}

	char pidPath[PATH_MAX] = {};
	size_t receivedSize = 0;
	bool result = false;
	while (true)
	{
		ssize_t bytesRead = read(fd, pidPath + receivedSize, PATH_MAX - receivedSize);
		if(bytesRead == -1)
		{
			if(errno == EINTR)
			{
				continue;
			}

			break;
		}

		receivedSize += bytesRead;
		if (receivedSize == PATH_MAX)
		{
			break;
		}

		if (bytesRead == 0)
		{
			result = true;
			break;
		}
	}

	close(fd);
	if (!result)
	{
		return "";
	}

    std::string processPath(pidPath, static_cast<int>(receivedSize));
    if (processPath.empty())
    {
        return "";
    }

	std::string resultPath;
    getFirstArgFromCmdline(processPath, resultPath);
	if (Filesystem::DoesFileExist(resultPath))
	{
		return resultPath;
	}

	// try to cut off args
	resultPath = findExeInLine(resultPath);
	if (Filesystem::DoesFileExist(resultPath))
	{
		return resultPath;
	}

	// try to resolve partial path
	std::string resolvedPath = getExeOutput("/usr/bin/which ", resultPath);
	if (!resolvedPath.empty())
	{
        //clear which \n char from output
        if (*(resolvedPath.end() - 1) == '\n')
        {
            resolvedPath.pop_back();
        }

		return resolvedPath;
	}

	return "";
}

bool getRunningPids(std::vector<pid_t> &pids)
{
	std::string procDir = "/proc/";
	struct stat rootStat;
	if (lstat(procDir.c_str(), &rootStat) < 0)
	{
		return false;
	}

	if (S_ISDIR(rootStat.st_mode))
	{
		DIR *dirp = opendir(procDir.c_str());
		if (!dirp)
		{
			return false;
		}

		struct dirent *dirEnt;
		while ((dirEnt = readdir(dirp)))
		{
			if (strcmp(dirEnt->d_name, ".") == 0 || strcmp(dirEnt->d_name, "..") == 0)
			{
				continue;
			}

			std::string fileName = dirEnt->d_name;
			std::string filePath = procDir + fileName;
			struct stat fileStat;
			if (lstat(filePath.c_str(), &fileStat) < 0)
			{
				continue;
			}

			bool isOnlyDigits = std::all_of(fileName.begin(), fileName.end(), [] (char c) { return std::isdigit(c); });
			if (S_ISDIR(fileStat.st_mode) && isOnlyDigits)
			{
				pids.push_back(static_cast<pid_t>(std::stol(fileName)));
			}
		}

		closedir(dirp);
	}

	return true;
}

}

json11::Json Proc::ExploreProcesses()
{
	json11::Json::object processesObj;

	std::vector<pid_t> pids;
	if (getRunningPids(pids))
	{
		for (auto pid : pids)
		{
			std::string processPath = exeForPid(pid);
			if (processPath.empty()) // no access to exe dir
			{
				processPath = cmdlineForPid(pid); // try to obtain info from cmdline like 'ps'
				if (processPath.empty())
				{
					continue;
				}
			}

			json11::Json::array processPids;
			processPids.push_back(static_cast<int>(pid));

			processesObj.insert(std::pair<string, json11::Json::object>(
																		{ processPath, json11::Json::object{ {"pids", processPids}} }
																		));
		}
	}

	return processesObj;
}

json11::Json Proc::ExploreSubmodules(json11::Json processes)
{
	json11::Json::object newProcessesObj;
	for (auto &process : processes.object_items())
	{
		std::string lddOutput = getExeOutput("/usr/bin/ldd ", process.first);
        if (lddOutput.empty())
		{
			continue;
		}

		json11::Json::array submodules;
		std::istringstream stream(lddOutput);
		std::string line;
		while (std::getline(stream, line))
		{
			static const char symbolicForwardSign[] = "=>";
			size_t pos = line.find(symbolicForwardSign);
			if (pos != std::string::npos)
			{
				line = line.substr(pos + sizeof(symbolicForwardSign));
			}

			pos = line.find_first_not_of(" ");
			if (pos == std::string::npos)
			{
				pos = 0;
			}

            std::string result = findExeInLine(line.substr(pos));
			if (!Filesystem::DoesFileExist(result))
			{
				continue;
			}

			submodules.push_back(
								 json11::Json::object({
								 { "path", result},
								}));
		}

		newProcessesObj.insert(std::pair<string, json11::Json>( { process.first, submodules } ));
	}

	return newProcessesObj;
}
