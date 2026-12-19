#pragma once

#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "config.hpp"
#include "http.hpp"

using json = nlohmann::json;

struct ToolCall {
    std::string id;
    std::string name;
    std::string args;
};

struct ChatResult {
    std::string content;
    std::vector<ToolCall> tool_calls;
    std::string error;
    std::string model;
    long ms = 0;
};

class KiloClient {
public:
    using ToolCallback = std::function<void(const ToolCall&)>;

    explicit KiloClient(const Config& cfg) : cfg_(cfg) {}

    // Streams the reply and invokes on_tool_call as soon as each call's arguments are complete.
    ChatResult chat(const json& messages, const json* tools = nullptr,
                    const std::string& tool_choice = "auto", int max_tokens = 400,
                    const ToolCallback& on_tool_call = {});

    // Returns {transcript, latency_ms}; transcript is empty and an error is logged on failure.
    std::pair<std::string, long> transcribe_wav(const std::string& wav_bytes, std::string& err);

private:
    struct PerformResult {
        long status = 0;
        std::string raw;
        std::string error;
        long ms = 0;
    };

    PerformResult perform(const json& body, bool stream,
                          const std::function<bool(const char*, size_t)>& on_chunk);

    Config cfg_;
    HttpClient http_;
};
