#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

/* FD-8221: runs posted tasks one at a time, in the order they were posted. The worker starts on the
 * first Post and lives as long as the process, like the detached handler threads MsgServer uses. */
class SerialExecutor {
public:
    using Task = std::function<void()>;

    SerialExecutor() = default;
    SerialExecutor(const SerialExecutor &) = delete;
    SerialExecutor &operator=(const SerialExecutor &) = delete;

    /* Throws if the worker cannot be started or the task cannot be queued; the task is then not
     * queued and never runs. A task that throws ends the process, as on a detached thread. */
    void Post(Task task) {
        std::lock_guard lock(state_->mutex);
        if (!state_->isWorkerStarted) {
            std::thread([state = state_] { Drain(*state); }).detach();
            state_->isWorkerStarted = true;
        }
        state_->tasks.push_back(std::move(task));
        state_->hasTask.notify_one();
    }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable hasTask;
        std::deque<Task> tasks;
        bool isWorkerStarted = false;
    };

    [[noreturn]] static void Drain(State &state) {
        for (;;) {
            Task task;
            {
                std::unique_lock lock(state.mutex);
                state.hasTask.wait(lock, [&state] { return !state.tasks.empty(); });
                task = std::move(state.tasks.front());
                state.tasks.pop_front();
            }
            task();
        }
    }

    // Shared with the worker, which outlives this object at process exit.
    std::shared_ptr<State> state_ = std::make_shared<State>();
};
