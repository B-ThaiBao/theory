#pragma once

#include <iostream>
#include <string>
#include <list>
#include <map>
#include <set>
#include <optional>
#include <functional>
#include <mutex>
#include <atomic>
#include <vector>
#include <memory>
#include <thread>

#include <chrono>
#include <condition_variable>

class State;
typedef std::list<State*> States;
typedef std::list<State const*> CStates;

class FSMSubscriber;
typedef std::list<FSMSubscriber*> Subscribers;

class FSMSubscriber {
    CStates _states;
public:
    FSMSubscriber() : _states{} {}
    void AddState(State const* s) {
        _states.push_back(s);
    }

    virtual void Notify(State const*) = 0;
protected:
    bool IsSubscribed(State const* s);
};
class FSMRequestObserver {
    Subscribers _subscribers;
public:
    FSMRequestObserver() = default;
    ~FSMRequestObserver() = default;

    void RegisterObserver(FSMSubscriber * subscriber) {
        _subscribers.push_back(subscriber);
    }

    void DeregisterObserver(FSMSubscriber * subscriber) {
        _subscribers.remove(subscriber);
    }

    virtual void ChangeState(State const* state) {
        for (auto subscriber : _subscribers) {
            subscriber->Notify(state);
        }
    };
};

/// always have a state that name "START"
/// FSM will do point to this state first
class FSM {
    States _states;
    mutable std::atomic<const State *> _current; // read without _lock by CurrentState(); written under it
    mutable std::mutex _lock;
    std::unique_ptr<FSMRequestObserver> _requestObserver;
    mutable std::atomic_int _counter;
    /* Signalled when the last in-flight self request ends and when the state changes. */
    mutable std::mutex _waitMutex;
    mutable std::condition_variable _waitCv;

    /* FD-8590: an activity runs beside the state machine. It may begin only while the machine is in
     * one of its states, and while it runs no request may take the machine out of them: such a request
     * is refused before its handler runs. The machine still moves freely between the activity's states. */
    struct Activity {
        std::set<std::string> states;
        std::set<std::string> excluded_by; /* it may not begin while one of these activities runs */
        bool running = false; /* written under _lock and _waitMutex, read under either */
    };
    std::map<std::string, Activity> _activities;

public:
    FSM();
    FSM(const FSM&) = delete;
    virtual ~FSM();
    const FSM* operator=(FSM) = delete;

    virtual void Init();
    virtual void AddState(State* s);
    const State* Current() const {return _current;}
    std::map<std::string, State*> GetStatesMap ();

    /* Blocks until the state changes, `timeout` at the latest: a refused request can retry at once. */
    void WaitForStateChange(std::chrono::milliseconds timeout) const;

    /* Blocks while the FSM is in state `name`, until `deadline` at the latest; false when it timed out. */
    bool WaitWhileIn(const std::string &name, std::chrono::steady_clock::time_point deadline) const;

    void AddActivity(const std::string &name, std::set<std::string> states, std::set<std::string> excluded_by = {});
    /* True when the activity started: it was not running, the machine is in one of its states and no activity
     * that excludes it runs. */
    bool BeginActivity(const std::string &name);
    void EndActivity(const std::string &name);
    bool ActivityRunning(const std::string &name) const;
    /* The running activity that refuses `request_name` from the current state, if any. */
    std::optional<std::string> BlockingActivity(const std::string &request_name) const;
    /* Blocks while the activity runs, until `deadline` at the latest; false when it timed out. */
    bool WaitWhileActivityRunning(const std::string &name, std::chrono::steady_clock::time_point deadline) const;

protected:
    State* StartState() {return _states.front();}

    void RegisterObserver(FSMSubscriber *subscriber) {
        _requestObserver->RegisterObserver(subscriber);
    }

    void DeregisterObserver(FSMSubscriber* subscriber) {
        _requestObserver->DeregisterObserver(subscriber);
    }

    template<typename T>
    bool Request(std::string request_name, std::function<T()> handler, std::function<std::string(T)> output) {
        std::unique_lock<std::mutex> guard(_lock);
        if (BlockingActivityLocked(request_name))
        {
            return false;
        }
        if (!_current.load()->ValidRequest(request_name))
        {
            return false;
        }

        // FD-2126: check if next state is current state or not
        if(_current.load()->IsSelfRequest(request_name))
        {
            // Counted before _lock is released, so no state change can start ahead of this request.
            _counter++;
            guard.unlock();
            // Released even if handler() throws: a leaked count would block every later state change.
            struct SelfRequestRelease {
                const FSM &fsm;
                ~SelfRequestRelease() { fsm.ReleaseSelfRequest(); }
            } release{ *this };
            handler();
            return true;
        }

        {
            std::unique_lock waitGuard(_waitMutex);
            _waitCv.wait(waitGuard, [this]() { return 0 == _counter; });
        }

        std::string o = output(handler());
        if (!o.empty())
        {
            request_name += "_" + o;
        }
        auto event = _current.load()->Request(request_name);
        if (!event)
        {
            return false;
        }
        {
            std::lock_guard waitGuard(_waitMutex);
            _current = event->GetState();
        }
        _requestObserver->ChangeState(_current);
        _waitCv.notify_all();
        return true;
    }

private:
    std::optional<std::string> BlockingActivityLocked(const std::string &request_name) const;

    void ReleaseSelfRequest() const {
        // Notified under the lock, so a state change about to wait on the count cannot miss it.
        if (0 == --_counter) {
            std::lock_guard waitGuard(_waitMutex);
            _waitCv.notify_all();
        }
    }
};

class Event {
    State* _state;
public:
    Event(State* s);
    Event(const Event&) = delete;
    const Event* operator=(Event) = delete;

    const State* GetState() const;
};

class State {
    std::map<std::string, Event*> _events; // event = eventname + output (eventname_output)
    std::string _name;
public:
    State(std::string name);
    State(const State&) = delete;
    const State* operator=(State) = delete;
    virtual ~State();

    std::string GetName() const {return _name;}

    void AddEvent(std::string name, Event* event);

    const Event* const Request(std::string name) const;

    virtual bool ValidRequest(std::string name) const;

    /* The states this request can lead to from here: one per registered `name` / `name_output` event. */
    std::vector<std::string> Targets(const std::string &name) const;

    bool IsSelfRequest(std::string name) const;
};

class EventHandlerState : public State {
    std::map<std::string, std::function<void()>> _handlers;
public:
    EventHandlerState(std::string name) :
        State(name),
        _handlers{} {}

    void AddHandler(std::string name, std::function<void()> handler) {
        _handlers[name] = handler;
    }

    bool ValidRequest(std::string name) const {
        // if(_handlers.end() != _handlers.find(name)) {
        //     _handlers.at(name)();
        // }

        auto iter = std::find_if(_handlers.begin(), _handlers.end(), [&name](auto &ele){
                                     std::string key = ele.first;
                                     return (key.substr(0, name.size()) == name);
                                 });

        if (_handlers.end() != iter)
        {
            iter->second();
        }

        return State::ValidRequest(name);
    }
};
