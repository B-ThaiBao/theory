#include <precomp.h>

#include "FileScanTask.h"
#include "FileScanWorker.h"
#include "Task.h"

FileScanTask::FileScanTask() {
    _taskType = TASK_TYPE::FILE_SCAN;
    _taskStatus = TASK_STATUS::NOT_STARTED;
    SetTaskDescription(make_shared<json11::Json>());
    SetTaskResults(make_shared<json11::Json>());
}

FileScanTask::FileScanTask(TASK_TYPE type, TASK_STATUS status, shared_ptr<json11::Json> newTaskDesc) {
    _taskType = type;
    _taskStatus = status;
    SetTaskDescription(newTaskDesc);
    SetTaskResults(make_shared<json11::Json>());
}

FileScanTask::~FileScanTask() {
    _taskWorker = nullptr;
}

int FileScanTask::ProcessTask(shared_ptr<Task> task) {
    shared_ptr<Worker> scanWorker;
    scanWorker = std::make_unique<FileScanWorker>();
    scanWorker->SetTask(task);
    scanWorker->Start();

    return 0;
};
