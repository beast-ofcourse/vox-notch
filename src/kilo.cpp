#include "kilo.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <thread>

#include "proc.hpp"
#include "util.hpp"

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

bool transient_error(const std::string& e) {
    std::string l = lower(e);
    return l.find("temporarily") != std::string::npos ||
           l.find("provider returned error") != std::string::npos ||
           l.find("timeout") != std::string::npos ||
           l.find("timed out") != std::string::npos ||
           l.find("429") != std::string::npos || l.find("500") != std::string::npos ||
           l.find("502") != std::string::npos || l.find("503") != std::string::npos ||
           l.find("rate limit") != std::string::npos;
}

}  // namespace

KiloClient::Raw KiloClient::post(const json& body) {
    Raw r;
    std::vector<std::string> args = {"curl", "-sS", "-X", "POST", "-H", "Content-Type: application/json"};
    if (cfg_.timeout_s > 0) {
        args.insert(args.end(), {"--max-time", std::to_string(cfg_.timeout_s),
                                 "--connect-timeout", std::to_string(cfg_.timeout_s)});
    }
    if (!cfg_.api_key.empty()) {
        args.push_back("-H");
        args.push_back("Authorization: Bearer " + cfg_.api_key);
    }
    args.push_back("--data-binary");
    args.push_back("@-");
    args.push_back(cfg_.base_url + "/chat/completions");

    double t0 = now_ms();
    int timeout_ms = cfg_.timeout_s > 0 ? cfg_.timeout_s * 1000 + 2000 : 0;
    ProcResult pr = run_capture(args, body.dump(), timeout_ms);
    r.ms = static_cast<long>(now_ms() - t0);
    if (!pr.spawn_ok) {
        r.error = "failed to spawn curl: " + pr.err;
        return r;
    }
    json j = json::parse(pr.out, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        std::string detail = trim(pr.err.empty() ? pr.out : pr.err);
        if (detail.size() > 240) detail.resize(240);
        r.error = "curl exit " + std::to_string(pr.exit_code) + ": " +
                  (detail.empty() ? "empty response" : detail);
        return r;
    }
    if (j.contains("error") && !j["error"].is_null()) {
        const auto& e = j["error"];
        if (e.is_object() && e.contains("message") && e["message"].is_string())
            r.error = e["message"].get<std::string>();
        else if (e.is_string())
            r.error = e.get<std::string>();
        else
            r.error = e.dump();
        return r;
    }
    r.body = std::move(j);
    return r;
}

json KiloClient::request(json body, std::string& err, long& ms) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        Raw raw = post(body);
        ms = raw.ms;
        if (raw.error.empty()) {
            err.clear();
            return raw.body;
        }
        err = raw.error;
        if (body.contains("reasoning") && lower(err).find("reasoning") != std::string::npos) {
            body.erase("reasoning");
            continue;
        }
        if (attempt == 0 && transient_error(err)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(180));
            continue;
        }
        break;
    }
    return {};
}

ChatResult KiloClient::chat(const json& messages, const json* tools,
                            const std::string& tool_choice, int max_tokens) {
    ChatResult out;
    json body = {
        {"model", cfg_.model},
        {"messages", messages},
        {"max_tokens", max_tokens},
        {"temperature", 0},
        {"reasoning", {{"enabled", false}}},
    };
    if (tools && !tools->empty()) {
        body["tools"] = *tools;
        body["tool_choice"] = tool_choice;
    }
    std::string err;
    json j = request(std::move(body), err, out.ms);
    if (!err.empty()) {
        out.error = err;
        return out;
    }
    if (!j.contains("choices") || !j["choices"].is_array() || j["choices"].empty()) {
        out.error = "gateway response has no choices";
        return out;
    }
    const auto& choice = j["choices"][0];
    const auto& msg = choice.contains("message") ? choice["message"] : json::object();
    if (msg.contains("content") && msg["content"].is_string()) out.content = msg["content"].get<std::string>();
    if (msg.contains("tool_calls") && msg["tool_calls"].is_array()) {
        for (const auto& tc : msg["tool_calls"]) {
            if (!tc.is_object() || !tc.contains("function")) continue;
            ToolCall c;
            c.id = tc.value("id", "");
            const auto& fn = tc["function"];
            c.name = fn.value("name", "");
            if (fn.contains("arguments")) {
                c.args = fn["arguments"].is_string() ? fn["arguments"].get<std::string>() : fn["arguments"].dump();
            }
            if (c.id.empty()) c.id = "call_" + std::to_string(out.tool_calls.size());
            out.tool_calls.push_back(std::move(c));
        }
    }
    if (j.contains("model") && j["model"].is_string()) out.model = j["model"].get<std::string>();
    return out;
}

std::pair<std::string, long> KiloClient::transcribe_wav(const std::string& wav_bytes, std::string& err) {
    json messages = json::array({
        {{"role", "system"},
         {"content",
          "You are a speech-to-text engine. Transcribe the user's speech exactly as spoken. "
          "Output only the transcript text, with no quotes, notes or extra words."}},
        {{"role", "user"},
         {"content",
          json::array({{{"type", "input_audio"},
                        {"input_audio", {{"data", base64_encode(wav_bytes.data(), wav_bytes.size())},
                                         {"format", "wav"}}}}})}},
    });
    json body = {
        {"model", cfg_.stt_model},
        {"messages", messages},
        {"max_tokens", 128},
        {"temperature", 0},
        {"reasoning", {{"enabled", false}}},
    };
    long ms = 0;
    json j = request(std::move(body), err, ms);
    if (!err.empty()) return {"", ms};
    if (!j.contains("choices") || j["choices"].empty()) {
        err = "gateway response has no choices";
        return {"", ms};
    }
    std::string text;
    const auto& msg = j["choices"][0]["message"];
    if (msg.contains("content") && msg["content"].is_string()) text = msg["content"].get<std::string>();
    text = trim(text);
    while (text.size() >= 2 && text.front() == '"' && text.back() == '"')
        text = trim(text.substr(1, text.size() - 2));
    if (text.empty()) err = "empty transcript";
    return {text, ms};
}
