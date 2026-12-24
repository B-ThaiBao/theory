#pragma once

#include <iostream>
#include <string>
#include <map>
#include <thread>
#include <memory>
#include <unordered_map>
#include <mutex>
#include <atomic>
#include <vector>
#include <stack>
#include "../xplat/utils/StringUtils.h"
#include "Utils.h"

const std::map<std::string, std::string> INTEGRITYSTATE{
    { "ADDED", "ADDED" },
    { "DELETED", "DELETED" },
    { "MODIFIED", "MODIFIED" },
    { "SAME", "SAME" },
};

class FileComparison;

class TrieNode_2 {
    struct SummaryIntegrity {
        int _deleted;
        int _new;
        int _modified;

        SummaryIntegrity() :
            _deleted(0),
            _new(0),
            _modified(0) {}

        SummaryIntegrity& operator+=(const SummaryIntegrity& rhs) {
            this->_deleted += rhs._deleted;
            this->_new += rhs._new;
            this->_modified += rhs._modified;

            return *this;
        }
        void UpdateSummary (const std::string& integrityState){
            if (integrityState.empty()){
                return;
            }
            if (integrityState.compare("ADDED") == 0){
                _new++;
            }
            else if(integrityState.compare("DELETED") == 0){
                _deleted++;
            }
            else if(integrityState.compare("MODIFIED") == 0){
                _modified++;
            }
        }

        int GetSummary() const {
            return (_deleted + _new + _modified);
        }
    };
    std::unordered_map<std::string, std::shared_ptr<TrieNode_2>> _subNodes;
    std::mutex _lock;
    std::string _oldHash; // hash on baseline
    std::string _newHash; // hash on current report
    std::string _integrity;
    bool _isFile;
    #ifdef MDD_DEBUG
    std::string _name = "root";
    #endif

    SummaryIntegrity _summary;
public:
    TrieNode_2() :
        _subNodes(),
        _lock(),
        _oldHash(),
        _newHash(),
        _isFile(false) {}

    ~TrieNode_2() = default;

    TrieNode_2(const TrieNode_2&) = delete;
    const TrieNode_2& operator=(const TrieNode_2&) = delete;

    void Lock() {
        _lock.lock();
    }

    void Unlock() {
        _lock.unlock();
    }

    void addChild(std::string nodeName, bool isFile, std::string hashData="", bool isBase=true){
        if (isFile && hashData.empty()) {
            alwaysLogAsError(simple_format("file % must have hash", nodeName), 0, {});
            return;
        }
        std::lock_guard<std::mutex> guard(_lock);
        if (_subNodes.find(nodeName) == _subNodes.end()){
            _subNodes[nodeName] = std::make_shared<TrieNode_2>();
            // now we are working on new node, not current node, so every member should be accessed via new node _subNodes[nodeName]->
            _subNodes[nodeName]->_isFile = isFile;
            #ifdef MDD_DEBUG
            _subNodes[nodeName]->_name = nodeName;
            #endif
            if (isFile){
                if(isBase){
                    _subNodes[nodeName]->_oldHash = hashData;
                    // There are 2 threads working on same node to update the node
                    // Assume the node of base is added to the tree prior to that of report, then
                    // The tree might later add same nodeName on this node for the scanning report (i.e update the node), the integrity
                    // is changed to modified (*) or make the node removed if same hash (**)
                    // If the tree never adds nodeName (of the report) on this node, i.e no nodeName on the report. This says the file has
                    // been removed from the report, the integrity is kept deleted
                    _subNodes[nodeName]->_integrity = INTEGRITYSTATE.at("DELETED");
                }
                else{
                    // Assume the node of report is added to the tree prior to that of base, then
                    // The tree might later add same nodeName on this node for the baseline report (i.e update the node), the integrity
                    // is changed to modified (***) or make the node removed if same hash (**)
                    // If the tree never adds nodeName (of the baseline) on this node, i.e no nodeName on the baseline. This says new file has
                    // been added to the report, the integrity is kept added.
                    _subNodes[nodeName]->_newHash = hashData;
                    _subNodes[nodeName]->_integrity = INTEGRITYSTATE.at("ADDED");
                }
            }
        }
        else{
            if (isFile){
                if(isBase){
                    _subNodes[nodeName]->_oldHash = hashData;
                }
                else{
                    _subNodes[nodeName]->_newHash = hashData;
                }
            }
        }
        if (isFile) {
            // see (*) or (***) above
            if (_subNodes[nodeName]->_oldHash.compare(_subNodes[nodeName]->_newHash) != 0) {
                if (!_subNodes[nodeName]->_oldHash.empty() && !_subNodes[nodeName]->_newHash.empty()) {
                    // ok baseline and current report have finished updating the node, now tune its state
                    _subNodes[nodeName]->_integrity = INTEGRITYSTATE.at("MODIFIED");
                }
            } else {
                // see (**) above
                _subNodes.erase(nodeName);
            }
        }
        return;
    };

    void addChildAfterCompare(std::string nodeName, bool isFile, std::string old_hash, std::string new_hash, std::string state){
        if (_subNodes.find(nodeName) == _subNodes.end()){
            _subNodes[nodeName] = std::make_shared<TrieNode_2>();
            _subNodes[nodeName]->_isFile = isFile;
            _subNodes[nodeName]->_oldHash = old_hash;
            _subNodes[nodeName]->_newHash = new_hash;
            _subNodes[nodeName]->_integrity = state;
            #ifdef MDD_DEBUG
            _subNodes[nodeName]->_name = nodeName;
            #endif
        }
        return;
    };

    std::shared_ptr<TrieNode_2> Query(std::string name) {
        std::lock_guard<std::mutex> guard(_lock);
        if(_subNodes.find(name) !=  _subNodes.end()){
            return _subNodes.at(name);
        }
        return nullptr;
    }
    bool HaveChildren(){
        for (auto& it : _subNodes){
            if (it.second != nullptr) {
                return true;
            }
        }
        return false;
    }

    void Summary() {
        for(auto& iter : _subNodes) {
            iter.second->Summary();
            _summary += iter.second->_summary;
        }
    }

private:
    friend class FileComparison;
};

using Id = uint64_t;
class FileComparison {
public:
    using ProcessingNodes = std::stack<std::shared_ptr<TrieNode_2>>;
    using SharedProcessingNodes = std::shared_ptr<ProcessingNodes>;
    using WriteResultCb = std::function<void(std::string, json11::Json)>;
private:
    std::shared_ptr<TrieNode_2> _root;
    std::map<Id, SharedProcessingNodes> _processingNodes;
    static std::atomic<Id> _sessionCount;
    std::mutex _mSession;
    std::atomic<uint64_t> _compromiseFiles;

    std::mutex _mquery;
    bool _query;
    json11::Json::object _compromise_data;

    /* replace uuid by mount point */
    std::mutex _mreplace;
    bool _replace;
    json11::Json::object _display_compromise_data;
    double _compromise_data_size;

public:
    FileComparison() :
        _root(std::make_shared<TrieNode_2>()),
        _processingNodes(),
        _mSession(),
        _compromiseFiles(0),
        _query{false},
        _replace{false},
        _compromise_data_size(0) {}

    ~FileComparison() = default;

    void CleanUp() {
        while(true) {
            std::lock_guard<std::mutex> guard(_mSession);
            if(_processingNodes.size() > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }

            _root = nullptr;
        }
    }

    FileComparison(const FileComparison&) = delete;
    const FileComparison& operator=(FileComparison) = delete;

    Id StartSession(){
        std::lock_guard<std::mutex> guard(_mSession);
        Id sessionId = ++FileComparison::_sessionCount;
        _processingNodes[sessionId] = std::make_shared<ProcessingNodes>();
        _processingNodes[sessionId]->push(_root);
        return sessionId;
    }

    void EndSession(Id sessionId){
        std::lock_guard<std::mutex> guard(_mSession);
        if (_processingNodes.find(sessionId) != _processingNodes.end()){
            while (_processingNodes[sessionId]->size() > 0){
                _processingNodes[sessionId]->pop();
            }
            _processingNodes.erase(sessionId);
        }
    }

    void Pop(Id sessionId){
        auto session = Get(sessionId);
        if (!session){
            return;
        }

        if (session->size() > 0) {
            session->pop();
        }
        else {
            throw std::runtime_error("Session is empty");
        }
    }

    void Push(Id sessionId, std::string key){
        auto session = Get(sessionId);
        if (!session){
            return;
        }

        session->top()->addChild(key, false);
        session->push(session->top()->Query(key));
    };

    void InsertFile(Id sessionId, std::string key, std::string hash, bool isBase){
        auto session = Get(sessionId);
        if (!session){
            return;
        }

        session->top()->addChild(key, true, hash, isBase);
    }

    void InsertFileAfterCompare(Id sessionId, std::string key, std::string old_hash, std::string new_hash, std::string state){
        auto session = Get(sessionId);
        if (!session){
            return;
        }

        session->top()->addChildAfterCompare(key, true, old_hash, new_hash, state);
    }

    void Save(std::string filePath){
        std::ofstream fp(filePath);
        Save(fp, "", _root);
        fp.close();
    }

    json11::Json::object QueryAllFilesBelongFolder(std::string folder, WriteResultCb writeCallback = nullptr);
    json11::Json::object QueryAllFilesBelongFolderRoot();
    json11::Json::object GetAllFilesBelongFolderRoot();
    double GetTotalSize(double& number_total, std::string prefix_path = "");

    void EndAllSessions(){
        std::lock_guard<std::mutex> guard(_mSession);
        _processingNodes.clear();
    }

    uint64_t GetCompromisedCount() const {
        return _compromiseFiles.load();
    }

    std::shared_ptr<TrieNode_2> Search(std::string path) const;
    json11::Json::array GetDirectoryList (std::string path);

private:
    SharedProcessingNodes Get(Id sessionId) {
        std::lock_guard<std::mutex> guard(_mSession);
        return (_processingNodes.end() != _processingNodes.find(sessionId)) ? _processingNodes[sessionId] : nullptr;
    }

    std::shared_ptr<TrieNode_2> InternalSearch(std::shared_ptr<TrieNode_2> curr, std::string file_path) const;
    void Traverse(json11::Json::object& retVal, std::vector<std::string> &file_path, std::shared_ptr<TrieNode_2> curr, WriteResultCb writeCallback);

    void Delete(Id sessionId, std::string key);

    void Save(std::ofstream& output, std::string name, std::shared_ptr<TrieNode_2> node){
        if(node->_isFile) {
            json11::Json::object data{};
            data["name"] = name;
            data["old_hash"] = node->_oldHash;
            data["new_hash"] = node->_newHash;
            data["state"] = node->_integrity;
            output << simple_format("FILE %", json11::Json(data).dump()) << std::endl;
            return;
        }

        output << "PUSH " << name << std::endl;

        for (auto it = node->_subNodes.begin(); it != node->_subNodes.end(); it++){
            Save(output, it->first, it->second);
        }
        output << "POP" << std::endl;
    }
};