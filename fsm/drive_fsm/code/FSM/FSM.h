#pragma once 

#include <iostream>
#include <string>
#include <list>
#include <map>
#include <functional>
#include <mutex>
#include <atomic>
#include <vector>
#include <memory>
#include <thread>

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
    mutable State const* _current;
    mutable std::mutex _lock;
    std::unique_ptr<FSMRequestObserver> _requestObserver;
    mutable std::atomic_int _counter;
public:
    FSM();
    FSM(const FSM&) = delete;
    virtual ~FSM();
    const FSM* operator=(FSM) = delete;

    virtual void Init();
    virtual void AddState(State* s);
    const State* Current() const {return _current;}
    std::map<std::string, State*> GetStatesMap ();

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
        if (!_current->ValidRequest(request_name))
        {
            return false;
        }

        // FD-2126: check if next state is current state or not
        if(_current->IsSelfRequest(request_name))
        {
            guard.unlock();
            _counter++;
            handler();
            _counter--;
            return true;
        }

        while(0 != _counter)
        {
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }

        std::string o = output(handler());
        if (!o.empty())
        {
            request_name += "_" + o;
        }
        auto event = _current->Request(request_name);
        if (!event)
        {
            return false;
        }
        _current = event->GetState();
        _requestObserver->ChangeState(_current);
        return true;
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