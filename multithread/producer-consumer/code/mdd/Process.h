#pragma once

#include <iostream>
#include <thread>
#include <atomic>

class ProcessTemplate {
    std::thread pulling;
    std::thread processing;
public:
    ProcessTemplate() = default;
    virtual ~ProcessTemplate() {
        if (pulling.joinable()){
            pulling.join();
        }

        if (processing.joinable()){
            processing.join();
        }
    }

    virtual bool Pause() = 0;
    virtual bool Pulling() = 0;
    virtual bool Processing() = 0;
    virtual void PullData() = 0;
    virtual void Sleep() = 0;
    virtual void Process() = 0;
    virtual bool ShouldStartWorker() = 0;

    void Start() {
        pulling = std::thread([this]() {
            while(Pulling()) {
                if(Pause()) {
                    Sleep();
                    continue;
                }

                PullData();
                Sleep();
            }
        });

        processing = std::thread([this]() {
            while(Processing()) {
                if(Pause()) {
                    Sleep();
                    continue;
                }

                if(!ShouldStartWorker()) {
                    Sleep();
                    continue;
                }

                Process();
            }
        });

        pulling.join();
        processing.join();
    }
};