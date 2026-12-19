#pragma once

#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config.hpp"
#include "input.hpp"
#include "kilo.hpp"
#include "screen.hpp"
#include "session_log.hpp"
#include "ui.hpp"

class Agent {
public:
    Agent(const Config& cfg, KiloClient& kilo, Input& input, Screen& screen, UiModel& ui,
          SessionLog& session)
        : cfg_(cfg), kilo_(kilo), input_(input), screen_(screen), ui_(ui), session_(session) {}
    ~Agent();
    Agent(const Agent&) = delete;
    Agent& operator=(const Agent&) = delete;

    // Primes the local model's KV cache with the static prompt prefix.
    void warmup();
    // Starts a background OCR snapshot while the user is still speaking.
    void prefetch_on_speech();
    void run_audio(const std::vector<int16_t>& pcm);
    void run_text(const std::string& task);

private:
    std::string screen_snapshot();
    std::string screen_text(const ScreenIndex& idx);
    void run_loop(const json& user_content, const char* mode);
    std::string system_prompt();
    std::string execute_tool(const std::string& name, const json& args, bool& done, std::string& reply);
    std::string launch_target(const std::string& target);

    const Config& cfg_;
    KiloClient& kilo_;
    Input& input_;
    Screen& screen_;
    UiModel& ui_;
    SessionLog& session_;
    std::mutex pf_mu_;
    std::thread pf_thread_;
    bool pf_done_ = true;
    bool task_active_ = false;
};
