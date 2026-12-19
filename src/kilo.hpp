#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "config.hpp"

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
    explicit KiloClient(const Config& cfg) : cfg_(cfg) {}

    ChatResult chat(const json& messages, const json* tools = nullptr,
                    const std::string& tool_choice = "auto", int max_tokens = 400);

    // Returns {transcript, latency_ms}; transcript is empty and an error is logged on failure.
    std::pair<std::string, long> transcribe_wav(const std::string& wav_bytes, std::string& err);

private:
    struct Raw {
        json body;
        std::string error;
        long ms = 0;
    };
    Raw post(const json& body);
    json request(json body, std::string& err, long& ms);

    Config cfg_;
};
