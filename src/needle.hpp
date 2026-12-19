#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config.hpp"
#include "input.hpp"
#include "needle_plan.hpp"
#include "screen.hpp"
#include "session_log.hpp"
#include "ui.hpp"

class NeedleEngine {
public:
    struct Reply {
        bool ok = false;
        json data;
        std::string raw;
        double ms = 0;
        std::string error;
    };

    NeedleEngine() = default;
    ~NeedleEngine();
    NeedleEngine(const NeedleEngine&) = delete;
    NeedleEngine& operator=(const NeedleEngine&) = delete;

    bool load(const NeedleConfig& cfg, std::string& err);
    int models() const;
    Reply transcribe(const std::vector<int16_t>& pcm);
    Reply complete(const std::string& text);

private:
    std::mutex mu_;
    bool loaded_ = false;
    int threads_ = 4;
    int max_tokens_ = 256;
    std::string lang_ = "en";
};

class NeedleAgent {
public:
    NeedleAgent(const NeedleConfig& cfg, Input& input, Screen& screen, UiModel& ui,
                SessionLog& session)
        : cfg_(cfg), input_(input), screen_(screen), ui_(ui), session_(session) {}
    ~NeedleAgent();
    NeedleAgent(const NeedleAgent&) = delete;
    NeedleAgent& operator=(const NeedleAgent&) = delete;

    bool init(std::string& err);
    void prefetch_on_speech();
    void run_audio(const std::vector<int16_t>& pcm);
    void run_text(const std::string& task);

private:
    struct ResolvedCall;
    struct ResolveResult;

    const ScreenIndex& acquire_screen();
    void run_plan(const std::string& transcript, const ScreenIndex& idx, const char* mode, double t0);
    ResolveResult resolve_calls(const std::vector<NeedleCall>& calls, const std::string& transcript,
                                const ScreenIndex& idx);
    bool execute_calls(const std::vector<ResolvedCall>& calls, std::string& reply);
    void refuse(const std::string& reason, const std::string& reply, const char* mode, double t0);
    void finish(const std::string& reply, const char* mode, double t0);

    NeedleConfig cfg_;
    NeedleEngine engine_;
    Input& input_;
    Screen& screen_;
    UiModel& ui_;
    SessionLog& session_;
    std::mutex pf_mu_;
    std::thread pf_thread_;
    bool pf_done_ = true;
    bool task_active_ = false;
};

int run_needle_plan_cli(const NeedleConfig& cfg, const std::string& text);
int run_needle_stt_cli(const NeedleConfig& cfg, const std::string& wav_path);
int run_needle_bench_cli(const NeedleConfig& cfg, const std::string& wav_path);
