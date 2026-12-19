#pragma once

#include <sys/types.h>
#include <string>

#include "config.hpp"

// Supervises an optional local llama.cpp server for the lifetime of the app.
class LocalLlm {
public:
    explicit LocalLlm(const LocalLlmConfig& cfg) : cfg_(cfg) {}
    ~LocalLlm();
    LocalLlm(const LocalLlm&) = delete;
    LocalLlm& operator=(const LocalLlm&) = delete;

    bool launch(std::string& err);
    bool wait_ready(std::string& err);
    bool start(std::string& err);
    void stop();

private:
    LocalLlmConfig cfg_;
    pid_t pid_ = -1;
    double launched_at_ms_ = 0;
    bool ready_ = false;
};
