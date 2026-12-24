#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../../xplat/3rdparty/json11/json11.hpp"
#include "../Trie.h"
#include "../Utils.h"
#include "database.h"

namespace fs = std::filesystem;
extern std::unordered_map<std::string, std::string> GetAllUuidMountPoint();
using UuidMntPntsMap = std::unordered_map<std::string, std::string>;

inline std::vector<std::string> Break(std::string path) {
    //add trailing
    if (path[path.size() - 1] != '/') {
        path.append("/");
    }

    //remove first slash
    if (path[0] == '/') {
        path = path.substr(1);
    }

    std::vector<std::string> tmp;
    while (!path.empty()) {
        auto index = path.find('/');
        tmp.push_back(path.substr(0, index));
        path = path.substr(index + 1);
    }

    return tmp;
}

struct FileData {
    std::map<std::string, std::shared_ptr<FileData>> _subFiles;
    std::weak_ptr<FileData> _parentNode;
    std::string _data;
    bool _isDir;
};

class FileDbWriter {
    std::shared_ptr<FileData> _files;
    std::string _filePath;
    std::uint64_t _size;

public:
    FileDbWriter(std::string fp) :
            _files(new FileData()),
            _filePath(fp),
            _size(0) {}

    ~FileDbWriter() = default;

    void AddFile(std::string file, std::string data, const UuidMntPntsMap &uuidMntPnts) {
        _size += file.size() + data.size();
        auto stackPath = Break(file);

        auto ptr = _files;
        for (const auto &s : stackPath) {
            if (ptr->_subFiles.end() == ptr->_subFiles.find(s)) {
                ptr->_subFiles[s] = std::make_shared<FileData>();
                ptr->_isDir = true;
            }
            ptr = ptr->_subFiles[s];
        }

        ptr->_data = data;
        ptr->_isDir = Utils::IsDirectory(Utils::ReplaceUUIDWithMountPoint(file, uuidMntPnts.cbegin(), uuidMntPnts.cend()));
    }

    void Save() const {
        std::ofstream fp(_filePath);
        Save(fp, "", _files);
        fp.close();
        Database::Instance()->AddIntegrityDataFile(fs::path{ _filePath }.filename(), Utils::GetSHA256FromFile(_filePath));
    }

    std::uint64_t CurrentSize() const { return _size; }

private:
    void Save(std::ofstream &output, std::string name, std::shared_ptr<FileData> files) const {
        if (!files->_isDir) {
            std::string save = "FILE " + name + " " + files->_data;
            output << save << std::endl;
            return;
        }
        output << "PUSH " << name << std::endl;
        for (auto iter = files->_subFiles.begin(); iter != files->_subFiles.end(); iter++) {
            Save(output, iter->first, iter->second);
        }

        output << "POP" << std::endl;
    }
};

class IntegrityDataFilesWriter {
    const std::string _db;
    const std::uint64_t _maxFileSize; //in byte
    unsigned int _currentFileIndex;
    FileDbWriter *_writer;
    std::mutex _lockWriter;
    UuidMntPntsMap _uuidMntPnts;

public:
    IntegrityDataFilesWriter(std::string db) :
            _db(AddTrailing(db)),
            _maxFileSize(10485760), //10MB
            _currentFileIndex(1),
            _writer(new FileDbWriter(FileDbName(_db, _currentFileIndex))),
            _lockWriter(),
            _uuidMntPnts(GetAllUuidMountPoint()) {
        std::error_code ret;
        if (!fs::create_directory(_db, ret)) {
            alwaysLogAsError("Cannot create clean files folder " + _db, 0, {});
        }
    }

    void AddFile(std::string filename, std::string data) {
        FileDbWriter *toFlush = nullptr;
        {
            std::lock_guard<std::mutex> guard(_lockWriter);
            if (!_writer) {
                return;
            }
            _writer->AddFile(filename, data, _uuidMntPnts);
            if (_writer->CurrentSize() > _maxFileSize) {
                toFlush = _writer;
                _writer = new FileDbWriter(FileDbName(_db, ++_currentFileIndex));
            }
        }
        if (toFlush) {
            toFlush->Save();
            delete toFlush;
        }
    }

    ~IntegrityDataFilesWriter() = default;
    void Close() {
        std::lock_guard<std::mutex> guard(_lockWriter);
        _writer->Save();
        delete _writer;
        _writer = nullptr;
    }

private:
    std::string AddTrailing(std::string folder) {
        if (folder[folder.size() - 1] != '/') {
            return folder + "/";
        }

        return folder;
    }
    static std::string FileDbName(std::string folder, unsigned int index) {
        return folder + "clean_file_" + std::to_string(index);
    }
};
