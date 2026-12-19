#pragma once

#include <string>
#include <vector>

#include "config.hpp"
#include "input.hpp"
#include "kilo.hpp"
#include "screen.hpp"
#include "ui.hpp"

class Agent {
public:
    Agent(const Config& cfg, KiloClient& kilo, Input& input, Screen& screen, UiModel& ui)
        : cfg_(cfg), kilo_(kilo), input_(input), screen_(screen), ui_(ui) {}

    void run_audio(const std::vector<int16_t>& pcm);
    void run_text(const std::string& task);

private:
    void run_loop(const json& user_content, const char* mode);
    std::string system_prompt();
    std::string execute_tool(const std::string& name, const json& args, bool& done, std::string& reply);
    std::string launch_target(const std::string& target);

    const Config& cfg_;
    KiloClient& kilo_;
    Input& input_;
    Screen& screen_;
    UiModel& ui_;
};
