#pragma once

#include <cctype>
#include <cstdlib>
#include <string>

struct LocalLlmConfig {
    std::string server;
    std::string model;
    std::string mmproj;
    std::string device = "Vulkan0";
    std::string ngl = "99";
    std::string port = "8080";
    std::string log_path;
};

struct NeedleConfig {
    std::string dir;
    double conf = 0.5;
    int threads = 4;
    std::string lang = "en";
    int max_tokens = 256;
    bool debug = false;
};

struct Config {
    std::string base_url = "https://ai-gateway.kilo.ai/api/v1";
    std::string api_key;
    std::string model = "nvidia/nemotron-3-nano-omni-30b-a3b-reasoning:free";
    std::string stt_model;
    int max_steps = 6;
    int timeout_s = 0;
    bool local_model = false;
    bool warmup = true;
    std::string backend;
    LocalLlmConfig llm;
    NeedleConfig needle;

    static std::string expand_home(std::string path) {
        const char* home = std::getenv("HOME");
        if (home && path.rfind("~/", 0) == 0) return std::string(home) + path.substr(1);
        return path;
    }

    static Config from_env() {
        Config c;
        if (const char* v = std::getenv("KILO_BASE_URL"); v && *v) c.base_url = v;
        if (const char* v = std::getenv("KILO_API_KEY"); v) c.api_key = v;
        if (const char* v = std::getenv("KILO_MODEL"); v && *v) c.model = v;
        if (const char* v = std::getenv("KILO_STT_MODEL"); v && *v) c.stt_model = v;
        else c.stt_model = c.model;
        if (const char* v = std::getenv("KILO_MAX_STEPS"); v && atoi(v) > 0) c.max_steps = atoi(v);
        if (const char* v = std::getenv("KILO_TIMEOUT_S"); v && atoi(v) > 0) c.timeout_s = atoi(v);
        if (const char* v = std::getenv("VOX_LLAMA_SERVER"); v) c.llm.server = v;
        if (const char* v = std::getenv("VOX_LLAMA_MODEL"); v) c.llm.model = v;
        if (const char* v = std::getenv("VOX_LLAMA_MMPROJ"); v) c.llm.mmproj = v;
        if (const char* v = std::getenv("VOX_LLAMA_DEVICE"); v && *v) c.llm.device = v;
        if (const char* v = std::getenv("VOX_LLAMA_NGL"); v && *v) c.llm.ngl = v;
        if (const char* v = std::getenv("VOX_LLAMA_PORT"); v && *v) c.llm.port = v;
        if (const char* v = std::getenv("VOX_LLAMA_LOG"); v) c.llm.log_path = v;
        if (const char* v = std::getenv("VOX_WARMUP"); v) c.warmup = atoi(v) != 0;
        if (const char* v = std::getenv("VOX_BACKEND"); v && *v) {
            c.backend = v;
            for (char& ch : c.backend) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        {
            const char* data = std::getenv("XDG_DATA_HOME");
            const char* home = std::getenv("HOME");
            std::string data_dir = (data && *data)
                                       ? std::string(data)
                                       : (home && *home ? std::string(home) + "/.local/share"
                                                        : std::string("/tmp"));
            c.needle.dir = data_dir + "/vox-notch/models";
            if (const char* v = std::getenv("VOX_NEEDLE_DIR"); v && *v)
                c.needle.dir = expand_home(v);
            if (const char* v = std::getenv("VOX_NEEDLE_CONF"); v && *v) {
                char* end = nullptr;
                double d = strtod(v, &end);
                if (end && *end == '\0' && d >= 0.0 && d <= 1.0) c.needle.conf = d;
            }
            if (const char* v = std::getenv("VOX_NEEDLE_THREADS"); v && atoi(v) > 0)
                c.needle.threads = atoi(v);
            if (const char* v = std::getenv("VOX_NEEDLE_LANG"); v && *v) c.needle.lang = v;
            if (const char* v = std::getenv("VOX_NEEDLE_MAX_TOKENS"); v && atoi(v) > 0)
                c.needle.max_tokens = atoi(v);
            if (const char* v = std::getenv("VOX_NEEDLE_DEBUG"); v) c.needle.debug = atoi(v) != 0;
        }
        while (!c.base_url.empty() && c.base_url.back() == '/') c.base_url.pop_back();
        c.local_model = c.base_url.find("127.0.0.1") != std::string::npos ||
                        c.base_url.find("localhost") != std::string::npos ||
                        c.base_url.find("[::1]") != std::string::npos;
        if (c.llm.log_path.empty()) {
            const char* state = std::getenv("XDG_STATE_HOME");
            const char* home = std::getenv("HOME");
            if (state && *state) c.llm.log_path = std::string(state) + "/vox-notch/llama-server.log";
            else if (home && *home) c.llm.log_path = std::string(home) + "/.local/state/vox-notch/llama-server.log";
            else c.llm.log_path = "/tmp/vox-notch-llama.log";
        }
        return c;
    }
};
