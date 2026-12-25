#include "FSM.h"

FSM::FSM() :
    _states{},
    _current{nullptr},
    _lock(),
    _requestObserver(std::make_unique<FSMRequestObserver>()),
    _counter{0} {
    }

FSM::~FSM() {
    for(auto s : _states) {
        delete s;
    }

    _states.clear();
}

void FSM::Init() {
    State* start = new State("START");
    _states.push_back(start);
    _current = start;
}

void FSM::AddState(State* s) {
    _states.push_back(s);
}

void FSM::WaitForStateChange(std::chrono::milliseconds timeout) const {
    std::unique_lock waitGuard(_waitMutex);
    const State *from = _current;
    _waitCv.wait_for(waitGuard, timeout, [this, from]() { return _current != from; });
}

bool FSM::WaitWhileIn(const std::string &name, std::chrono::steady_clock::time_point deadline) const {
    std::unique_lock waitGuard(_waitMutex);
    return _waitCv.wait_until(waitGuard, deadline, [this, &name]() { return _current.load()->GetName() != name; });
}

void FSM::AddActivity(const std::string &name, std::set<std::string> states, std::set<std::string> excluded_by) {
    auto &activity = _activities[name];
    activity.states = std::move(states);
    activity.excluded_by = std::move(excluded_by);
}

bool FSM::BeginActivity(const std::string &name) {
    std::lock_guard guard(_lock);
    auto iter = _activities.find(name);
    if (iter == _activities.end() || iter->second.running || 0 == iter->second.states.count(_current.load()->GetName())) {
        return false;
    }
    for (const auto &other : iter->second.excluded_by) {
        const auto found = _activities.find(other);
        if (found != _activities.end() && found->second.running) {
            return false;
        }
    }
    std::lock_guard waitGuard(_waitMutex);
    iter->second.running = true;
    return true;
}

void FSM::EndActivity(const std::string &name) {
    std::lock_guard guard(_lock);
    auto iter = _activities.find(name);
    if (iter == _activities.end()) {
        return;
    }
    {
        std::lock_guard waitGuard(_waitMutex);
        iter->second.running = false;
    }
    _waitCv.notify_all();
}

bool FSM::ActivityRunning(const std::string &name) const {
    std::lock_guard waitGuard(_waitMutex);
    auto iter = _activities.find(name);
    return iter != _activities.end() && iter->second.running;
}

std::optional<std::string> FSM::BlockingActivity(const std::string &request_name) const {
    std::lock_guard guard(_lock);
    return BlockingActivityLocked(request_name);
}

std::optional<std::string> FSM::BlockingActivityLocked(const std::string &request_name) const {
    const auto targets = _current.load()->Targets(request_name);
    for (const auto &[name, activity] : _activities) {
        if (!activity.running) {
            continue;
        }
        for (const auto &target : targets) {
            if (0 == activity.states.count(target)) {
                return name;
            }
        }
    }
    return std::nullopt;
}

bool FSM::WaitWhileActivityRunning(const std::string &name, std::chrono::steady_clock::time_point deadline) const {
    std::unique_lock waitGuard(_waitMutex);
    return _waitCv.wait_until(waitGuard, deadline, [this, &name]() {
        auto iter = _activities.find(name);
        return iter == _activities.end() || !iter->second.running;
    });
}

std::map<std::string, State*> FSM::GetStatesMap () {
    std::map<std::string, State*> stateMap;
    for (auto& state : _states){
        stateMap.insert(std::make_pair(state->GetName(), state));
    }
    return stateMap;
}

Event::Event(State* s) : _state(s) {}

const State* Event::GetState() const {return _state;}

State::State(std::string name) :
    _events{},
    _name(name) {}

State::~State() {
    for(auto const & iter : _events) {
        delete iter.second;
    }

    _events.clear();
}

void State::AddEvent(std::string name, Event* event) {
    _events[name] = event;
}

const Event* const State::Request(std::string name) const {
    auto iter = _events.find(name);
    return iter == _events.end() ? nullptr : iter->second;
}

bool State::ValidRequest(std::string name) const {
    auto iter = std::find_if(_events.begin(), _events.end(), [&name](auto &ele){
                                 std::string key = ele.first;
                                 return (key.substr(0, name.size()) == name);
                             });

    return _events.end() != iter;
}

std::vector<std::string> State::Targets(const std::string &name) const {
    std::vector<std::string> targets;
    // Not every event that begins with `name`: a transfer ("Trigger") never starts a scan ("TriggerScan_1").
    const std::string with_output = name + "_";
    for (const auto &[key, event] : _events) {
        if (key == name || key.compare(0, with_output.size(), with_output) == 0) {
            targets.push_back(event->GetState()->GetName());
        }
    }
    return targets;
}

bool State::IsSelfRequest(std::string name) const {
    auto event = Request(name);
    if(!event)
        return false;

    return event->GetState() == this;
}

bool FSMSubscriber::IsSubscribed(State const* s) {
    auto iter = std::find_if(_states.begin(), _states.end(), [&](State const* ele) {
        return ele->GetName() == s->GetName();
    });

    return (_states.end() != iter);
}
