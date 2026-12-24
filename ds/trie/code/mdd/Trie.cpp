#include "Trie.h"
#include "Utils.h"
#include "MediaManager.h"
namespace fs = std::filesystem;

extern std::unordered_map<std::string, std::string> GetAllUuidMountPoint();

std::atomic<Id> FileComparison::_sessionCount{0};

std::vector<std::string> Construe(std::string path) {
    //remove first slash
    if(path.size() > 0){
        if (path[0] == '/'){
            path = path.substr(1);
        }
    }

    return split(path, '/');
}

std::string PathFromVector(std::vector<std::string> stackPath) {
    std::string retVal("");
    for(auto& ele : stackPath){
        retVal += "/" + ele;
    }

    return retVal;
}

std::string CreateFilePath(std::vector<std::string> file_path){
    std::string retVal("");
    for(auto& ele : file_path){
        retVal += ele;
    }

    if (retVal.size() > 0){
        if (retVal[0] == '/'){
            retVal = retVal.substr(1);
        }
    }

    return retVal;
}

std::shared_ptr<TrieNode_2> FileComparison::Search(std::string path) const {
    std::vector<std::string> stackPath = ::Construe(path);
    if(stackPath.size() <= 0){
        return _root;
    }
    else{
        return InternalSearch(_root, path);
    }
}

std::shared_ptr<TrieNode_2> FileComparison::InternalSearch(std::shared_ptr<TrieNode_2> curr, std::string file_path) const {
    if (curr == nullptr)
    {
        return nullptr;
    }

    std::vector<std::string> stackPath = ::Construe(file_path);

    if (curr->HaveChildren() && !file_path.empty())
    {
        std::string level = *stackPath.begin();
        if (curr->_subNodes.find(level) != curr->_subNodes.end())
        {
            stackPath.erase(stackPath.begin());
            return InternalSearch(curr->Query(level), PathFromVector(stackPath));
        }
    }
    else if(file_path.empty()){
        return curr;
    }

    return nullptr;
}

json11::Json::object FileComparison::QueryAllFilesBelongFolder(std::string folder, WriteResultCb writeCallback)
{
    std::shared_ptr<TrieNode_2> curr = Search(folder);

    if(curr == nullptr){
        return json11::Json::object{};
    }

    std::vector<std::string> file_path;
    {
        std::vector<std::string> stackPath = Construe(folder);
        for (auto &ele : stackPath)
        {
            file_path.push_back(std::string("/" + ele));
        }
    }

    json11::Json::object retVal;
    Traverse(retVal, file_path, curr, writeCallback);
    return retVal;
}

json11::Json::object FileComparison::QueryAllFilesBelongFolderRoot(){
    std::lock_guard<std::mutex> lck(_mquery);
    if (!_query)
    {
        auto folder = "/";
        std::shared_ptr<TrieNode_2> curr = Search(folder);

        if (curr == nullptr)
        {
            return json11::Json::object{};
        }

        std::vector<std::string> file_path;
        {
            std::vector<std::string> stackPath = Construe(folder);
            for (auto &ele : stackPath)
            {
                file_path.push_back(std::string("/" + ele));
            }
        }

        json11::Json::object retVal;
        Traverse(retVal, file_path, curr, nullptr);
        _compromise_data = retVal;
        _query = true;
    }
    return _compromise_data;
}

json11::Json::object FileComparison::GetAllFilesBelongFolderRoot(){
    auto uuid_mpoints = MediaManager::I().NonStandardUuidMntPnts();
    auto files = QueryAllFilesBelongFolderRoot();
    std::lock_guard<std::mutex> lck(_mreplace);
    std::error_code ec;
    if (!_replace){
        for(const auto& [uuid_path, data] : files){
            auto file_path = Utils::ReplaceUUIDWithMountPoint(uuid_path, uuid_mpoints.cbegin(), uuid_mpoints.cend());
            auto data_obj = data.object_items();
            auto file_size = fs::file_size(fs::path(file_path), ec);
            data_obj["file_size"] = static_cast<double>(file_size);
            _display_compromise_data[file_path] = data_obj;
            _compromise_data_size += file_size;
        }
        _replace = true;
    }
    return _display_compromise_data;
}

double FileComparison::GetTotalSize(double& number_total, std::string prefix_path){
    double retval = 0;
    GetAllFilesBelongFolderRoot();
    for(const auto& [filepath, file] : _display_compromise_data){
        if(filepath.find(prefix_path) == 0){
            retval += file["file_size"].number_value();
            number_total++;
        }
    }

    return retval;
}

void FileComparison::Traverse(json11::Json::object& retVal, std::vector<std::string>& file_path, std::shared_ptr<TrieNode_2> curr, WriteResultCb writeCallback){
    if (curr == nullptr){
        return;
    }

    if (curr->_isFile)
    {
        json11::Json::object fileResult{{"old_hash", curr->_oldHash},
                                        {"new_hash", curr->_newHash},
                                        {"integrity_state", INTEGRITYSTATE.at(curr->_integrity)}};

        auto fileFullPath = CreateFilePath(file_path);
        retVal[fileFullPath] = fileResult;
        if (writeCallback){
            writeCallback(fileFullPath, json11::Json(fileResult));
        }
        _compromiseFiles++;
        curr->_summary.UpdateSummary(curr->_integrity);
        return;
    }

    for(const auto& children : curr->_subNodes){
        if(children.second){
            file_path.push_back("/" + children.first);
            Traverse(retVal, file_path, children.second, writeCallback);
            file_path.pop_back();
            curr->_summary += children.second->_summary;
        }
    }
}

json11::Json::array FileComparison::GetDirectoryList (std::string path)
{
    auto uuidMntPnts = GetAllUuidMountPoint();
    alwaysLogAsInfo(simple_format("GetDirectoryList path: %", path), 0, {});
    alwaysLogAsInfo("GetDirectoryList uuid-mpoint: ", 0, uuidMntPnts);
    json11::Json::array dirsList;
    auto stackPath = Construe(path);
    std::shared_ptr<TrieNode_2> searchNode = nullptr;
    searchNode = (stackPath.size() <= 0) ? _root : InternalSearch(_root, path);
    if (searchNode){
        for (const auto& [name, node] : searchNode->_subNodes){
            std::string fullPath = (path.empty()) ? name : (path + "/" + name);
            std::string displayPath = (path.empty()) ? Utils::ReplaceUUIDWithMountPoint(name, uuidMntPnts.cbegin(), uuidMntPnts.cend()) : name;
            if (node->_summary.GetSummary() > 0){ //send to UI only the difference
                dirsList.push_back(json11::Json{json11::Json::object{
                    { "uuid_path", fullPath},
                    { "display_path", displayPath},
                    { "isDir", !node->_isFile},
                    { "old_hash", node->_oldHash },
                    { "new_hash", node->_newHash},
                    { "status", node->_integrity},
                    { "added", node->_summary._new},
                    { "deleted", node->_summary._deleted},
                    { "modified", node->_summary._modified}}
                });
            }
        }
    }
    alwaysLogAsInfo("GetDirectoryList dirsList: ", 0, dirsList);
    return dirsList;
}