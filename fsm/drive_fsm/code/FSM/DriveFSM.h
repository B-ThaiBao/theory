#ifndef _DRIVE_FSM_H_
#define _DRIVE_FSM_H_

#include "../../xplat/3rdparty/json11/json11.hpp"
#include "../NotificationCenter.h"
#include "FSM.h"

const std::string ePrepareTransfer              =                       "PrepareTransfer";
const std::string eTransfer                     =                       "Transfer";
const std::string eCancel                       =                       "Cancel";
const std::string ePause                        =                       "Pause";
const std::string eUnpause                      =                       "Unpause";
const std::string eTrigger                      =                       "Trigger";
const std::string eDone                         =                       "Done";
const std::string eProcess                      =                       "Process";
const std::string ePrepareDeputy                =                       "PrepareDeputy";
const std::string eDeputy                       =                       "Deputy";
const std::string eTriggerRestore               =                       "TriggerRestore";
const std::string eRestore                      =                       "Restore";
const std::string eRWCheck                      =                       "RWCheck";
const std::string eResetHashDb                  =                       "ResetHashDb";
const std::string eDoneResetHashDb              =                       "DoneResetHashDb";

#define ChangeStateErrorMsg(state, event)  (std::string{"FSM change state failed, state: "} + state + ", event: " + event)    
class DriveFSM : private FSM
{
protected:
    DriveFSM() = default;
public:
    virtual ~DriveFSM() = default;
    DriveFSM(const DriveFSM&) = delete;
    const DriveFSM& operator=(DriveFSM) = delete;

    static DriveFSM &Instance(){
        static DriveFSM instance;
        return instance;
    }

    void Init() override {
        FSM::Init();
        this->CreateEvents();
        //this->Request("Start");
        this->Request<void>("Start");
    }

    std::string CurrentState() const
    {
        return this->Current()->GetName();
    }

    template <typename T,
              std::enable_if_t<!std::is_same<T, bool>::value, bool> = true,
              std::enable_if_t<!std::is_void<T>::value, bool> = true>
    bool Request(std::string request_name, std::function<T()> handler, std::function<std::string(T)> output)
    {
        static std::string state = "";
        auto retVal = FSM::Request<T>(request_name, handler, output);
        if (!retVal)
        {
            alwaysLogAsError(ChangeStateErrorMsg(CurrentState(), request_name), 0, {});
        }
        else
        {
            auto cur = CurrentState();
            if (cur != state)
            {
                alwaysLogAsInfo("Current state: " + cur, 0, {});
                state = cur;
            }
        }
        return retVal;
    }

    template <typename T,
        std::enable_if_t<std::is_void<T>::value, bool> = true>
    bool Request(std::string request_name, std::function<T()> handler = []()->T{})
    {
        static std::string state = "";
        std::function<int()> wrapper = [handler]() -> int {
            handler();
            return 1;
        };

        std::function<std::string(int)> output = [](int) -> std::string {return "";};
        auto retVal = FSM::Request<int>(request_name, wrapper, output);
        if (!retVal)
        {
            alwaysLogAsError(ChangeStateErrorMsg(CurrentState(), request_name), 0, {});
        }
        else
        {
            auto cur = CurrentState();
            if (cur != state)
            {
                alwaysLogAsInfo("Current state: " + cur, 0, {});
                state = cur;
            }
        }
        return retVal;
    }

    template <typename T,
        std::enable_if_t<std::is_same<T, bool>::value, bool> = true>
    bool Request(std::string request_name, std::function<T()> handler)
    {
        static std::string state = "";
        std::function<std::string(T)> output = [](bool ret) -> std::string
                                            { return ret ? "1" : "0"; };
        auto retVal = FSM::Request<T>(request_name, handler, output);
        if (!retVal)
        {
            alwaysLogAsError(ChangeStateErrorMsg(CurrentState(), request_name), 0, {});
        }
        else
        {
            auto cur = CurrentState();
            if (cur != state)
            {
                alwaysLogAsInfo("Current state: " + cur, 0, {});
                state = cur;
            }
        }
        return retVal;
    }

protected:
    virtual json11::Json::object CreateBaseStates();

    void CreateEvents() {
        const json11::Json::object driveEventsMap = CreateBaseStates();
        auto statesMap = GetStatesMap();
        for (const auto& [stateName, eventsMap] : driveEventsMap){
            if (statesMap[stateName] != nullptr){
                auto stateObj = statesMap[stateName];
                for (const auto& [eventName, nextState] : eventsMap.object_items()){
                    auto nextStateName = nextState.string_value();
                    if (statesMap[nextStateName] != nullptr){
                        stateObj->AddEvent(eventName, new Event(statesMap[nextStateName]));
                    }
                }
            }
        }
    }

private:
    template <class T>
    void BuildObserver(States states);
};

#endif