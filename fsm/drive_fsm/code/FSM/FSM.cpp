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