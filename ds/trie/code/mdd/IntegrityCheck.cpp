#include "IntegrityCheck.h"
#include "MddCoreApi/reports.h"
#include "database/ReportInstance.h"
#include "session.h"

#include <algorithm>
#include <filesystem>
#include <future>
#include <thread>
namespace fs = std::filesystem;

// More chunk parsers than cores only contend on the trie's node locks.
static const int MAX_WORKERS = static_cast<int>(std::max(2u, std::thread::hardware_concurrency()));

IntegrityCheck::IntegrityCheck(ScanSession *session, std::string_view base, std::string_view current) :
        ProcessTemplate(),
        _session(session),
        _base(base),
        _current(current) {}

bool IntegrityCheck::Pause() {
    return _session->IsPaused();
}

bool IntegrityCheck::Pulling() {
    return !_session->IsCanceled() && !_files.empty();
}

bool IntegrityCheck::Processing() {
    // On cancel no new worker starts, but running ones must finish before Start() saves the trie.
    if (_session->IsCanceled()) {
        return _numWorkers.load() > 0;
    }
    // A pulled chunk waits in _buffer until Process() hands it to a worker; stop only after that.
    std::lock_guard lock(_mtx);
    return !_files.empty() || _buffer || _numWorkers.load() > 0;
}

void IntegrityCheck::PullData() {
    std::lock_guard<std::mutex> lock(this->_mtx);
    if ((!this->_files.empty()) && !this->_buffer) {
        auto source = std::move(this->_files.back());
        this->_files.pop_back();
        this->_buffer = std::make_unique<SourceData>(source.file, source.base);
    }
    return;
}

void IntegrityCheck::Sleep() {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

void IntegrityCheck::Process() {
    std::unique_ptr<IntegrityCheck::SourceData> chunk = nullptr;
    {
        std::lock_guard lock(this->_mtx);
        if (!this->_buffer) {
            return;
        }
        chunk = std::move(this->_buffer);
        // Counted before the thread starts, so Processing() always sees the chunk in _buffer or here.
        this->_numWorkers++;
    }

    auto func = [this](const IntegrityCheck::SourceData &data) {
        std::string line;
        auto sessionID = this->_comparedTree->StartSession();
        std::ifstream file;
        file.open(data.file);
        if (!file.is_open()) {
            this->_comparedTree->EndSession(sessionID);
            return;
        }
        std::getline(file, line); //read first line
        auto startPos = file.tellg();
        file.seekg(0, std::ios::end);
        char ch;
        while (ch != '\n') {
            file.seekg(-2, std::ios::cur);
            if (static_cast<int>(file.tellg()) <= 0) { //If passed the start of the file,
                file.seekg(0); //this is the start of the line
                break;
            }
            file.get(ch);
        }
        auto endPos = file.tellg();
        file.seekg(startPos);
        while ((file.tellg() != endPos) && std::getline(file, line)) {
            if ('U' == line[1]) {
                // push dir
                auto dirName = line.substr(5, line.find('\n', 5) - 5);
                this->_comparedTree->Push(sessionID, dirName);
            } else if ('O' == line[1]) {
                // pop dir
                this->_comparedTree->Pop(sessionID);
            } else if ('I' == line[1]) {
                // file name and hash
                auto endlPos = line.find('\n', 5);
                auto lastSpacePos = line.rfind(' ', endlPos);
                auto fileName = line.substr(5, lastSpacePos - 5);
                auto hashData = line.substr(lastSpacePos + 1);
                this->_comparedTree->InsertFile(sessionID, fileName, hashData, data.base);
            }
        }
        file.close();
        this->_comparedTree->EndSession(sessionID);
    };

    std::thread([this, func, chunk = std::move(chunk)]() {
        func(*chunk);
        this->_numWorkers--;
    }).detach();
}

bool IntegrityCheck::ShouldStartWorker() {
    if (_session->IsCanceled()) {
        return false;
    }
    std::lock_guard lock(this->_mtx);
    return this->_buffer && this->_numWorkers.load() < MAX_WORKERS;
}

void IntegrityCheck::Start() {
    auto get_all_files = [](std::string folder, IDatabase *database) -> std::vector<std::string> {
        std::vector<std::string> files;
        auto storedHashes = database->GetAllIntegrityDataFilesHash();
        for (const auto &entry : fs::directory_iterator(folder)) {
            if (!fs::is_regular_file(entry)) {
                continue;
            }
            auto iter = storedHashes.find(entry.path().filename().string());
            const std::string storedHash = iter != storedHashes.end() ? iter->second : std::string();
            if (Utils::GetSHA256FromFile(entry.path()) == storedHash) {
                files.emplace_back(entry.path());
            }
        }
        return files;
    };
    auto task_id = Utils::now_string();
    auto rpt_instance_ptr = ReportManager::Instance().RptInstance(CurrentScan()->GetBaseReport(), task_id);
    Report base_report(simple_format("%/database.db3", ReportModel::MountPoint(CurrentScan()->GetBaseReport())));
    auto base_future = std::async(std::launch::async, [&get_all_files, this, &base_report] {
        return get_all_files(_base, &base_report);
    });
    auto current_files = get_all_files(_current, Database::Instance());
    auto base_files = base_future.get();
    rpt_instance_ptr->RemoveTask(task_id);
    bool tmp = false;
    while (!base_files.empty() && !current_files.empty()) {
        tmp = !tmp;
        if (tmp) {
            _files.emplace_back(SourceData(base_files.back(), true));
            base_files.pop_back();
        } else {
            _files.emplace_back(SourceData(current_files.back(), false));
            current_files.pop_back();
        }
    }

    for (const auto &b : base_files) {
        _files.emplace_back(SourceData(b, true));
    }

    for (const auto &c : current_files) {
        _files.emplace_back(SourceData(c, false));
    }

    ProcessTemplate::Start();
    Utils::RemoveFile("./compared_report");
    _comparedTree->Save("./compared_report");
    _finished = true;
}

void IntegrityCheck::GetResultAndSaveToReport(std::string reportName) {
    ComparedReportWriter reportWriter(reportName);
    auto saveFileCb = [&reportWriter](std::string fileName, json11::Json result) {
        reportWriter.WriteData(fileName, result);
    };
    _comparedTree->QueryAllFilesBelongFolder("/", saveFileCb);
    reportWriter.DoneWrite();
}

void IntegrityCheck::Waiting() const {
    while (!_finished) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

uint64_t IntegrityCheck::GetCompromiseCount() const {
    return _comparedTree->GetCompromisedCount();
}
