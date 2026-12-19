#pragma once

#include <cstdlib>
#include <string>

struct Config {
    std::string base_url = "https://ai-gateway.kilo.ai/api/v1";
    std::string api_key;
    std::string model = "nvidia/nemotron-3-nano-omni-30b-a3b-reasoning:free";
    std::string stt_model;
    int max_steps = 6;
    int timeout_s = 0;

    static Config from_env() {
        Config c;
        if (const char* v = std::getenv("KILO_BASE_URL"); v && *v) c.base_url = v;
        if (const char* v = std::getenv("KILO_API_KEY"); v) c.api_key = v;
        if (const char* v = std::getenv("KILO_MODEL"); v && *v) c.model = v;
        if (const char* v = std::getenv("KILO_STT_MODEL"); v && *v) c.stt_model = v;
        else c.stt_model = c.model;
        if (const char* v = std::getenv("KILO_MAX_STEPS"); v && atoi(v) > 0) c.max_steps = atoi(v);
        if (const char* v = std::getenv("KILO_TIMEOUT_S"); v && atoi(v) > 0) c.timeout_s = atoi(v);
        while (!c.base_url.empty() && c.base_url.back() == '/') c.base_url.pop_back();
        return c;
    }
};
