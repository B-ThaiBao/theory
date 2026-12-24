#pragma once

#include "../3rdparty/json11/json11.hpp"
#include <atomic>
#include <cstdio>
#include <experimental/filesystem>
#include <fstream>

#include "string_cast.h"

namespace Filesystem {

enum class FileType {
    invalid = -1,
    directory,
    regular,
    empty
};

struct FileStat {
    std::string name;
    FileType type;
};

using FoundFileCallback = std::function<void(const FileStat &)>;

void FindFiles(std::string rootPath, FoundFileCallback foundCallback, const std::atomic<bool> &stop);
bool FindFilesForSearchPattern(std::string inputPath, std::vector<std::string> &foundFiles, const std::atomic<bool> &stop);

enum class SortType {
    no_order = 1,
    alpha_asc,
    alpha_dsc
};
std::vector<std::string> ListDir(std::string path, SortType sortType = SortType::no_order);

FileType GetFileType(std::string filePath);

bool MakePath(std::string path);
bool CopyFile(std::string fileToCopy, std::string newFilePath, bool failIfExists);
bool RemoveRecursively(std::string path);
bool IsSymlink(std::string path);

inline bool ReadFile(std::string filename, std::string &contents, uint64_t fileSizeLimit = 16 * 1024 * 1024) {
#ifdef WIN32
    std::ifstream ifs(string_cast<std::wstring>(filename), std::ios::binary | std::ios::ate);
#else
    std::ifstream ifs(filename, std::ios::binary | std::ios::ate);
#endif

    if (!ifs.is_open())
        return false;

    std::ifstream::pos_type pos = ifs.tellg(); // pos at end because of open with ios::ate
    ifs.seekg(0, std::ios::beg);

    if (pos > static_cast<int64_t>(fileSizeLimit))
        return false;

    contents.resize(static_cast<size_t>(pos));

    if (pos != ifs.tellg())
        ifs.read(&contents.front(), pos);

    return true;
}

inline std::string ReadFile(std::string filename, uint64_t fileSizeLimit = 16 * 1024 * 1024) {
    std::string contents;
    if (!ReadFile(filename, contents, fileSizeLimit))
        return {};
    return contents;
}

inline bool DoesFileExist(std::string name) {
    if (name.empty())
        return false;

#ifdef WIN32
    std::ifstream infile(string_cast<std::wstring>(name));
#else
    std::ifstream infile(name);
#endif

    return infile.good();
}

constexpr char Separator() {
#ifdef _WIN32
    return '\\';
#else
    return '/';
#endif
}

constexpr wchar_t SeparatorW() {
#ifdef _WIN32
    return L'\\';
#else
    return L'/';
#endif
}

constexpr char32_t SeparatorU() {
#ifdef _WIN32
    return U'\\';
#else
    return U'/';
#endif
}

inline bool IsDirectoryString(std::string path) {
    return (path.size() > 0) ? path[path.size() - 1] == Separator() : false;
}

inline std::string EnsurePathEnding(std::string path) {
    return (!path.empty() && *path.rbegin() != Separator()) ? path + Separator() : path;
}

inline std::wstring EnsurePathEnding(std::wstring path) {
    return string_cast<std::wstring>(EnsurePathEnding(string_cast<std::string>(path)));
}

inline std::string Basename(std::string filePath) {
    return filePath.substr(0, filePath.find_last_of("/\\"));
}

inline bool IsDirectoryEmpty(std::wstring path) {
    return std::experimental::filesystem::is_empty(path);
}

} //namespace Filesystem
