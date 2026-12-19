#include "kilo.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <thread>

#include "util.hpp"

namespace {

using namespace std::chrono_literals;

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

std::string error_text(const json& e) {
    if (e.is_object() && e.contains("message") && e["message"].is_string())
        return e["message"].get<std::string>();
    if (e.is_string()) return e.get<std::string>();
    return e.dump();
}

std::string http_error(const std::string& raw, long status) {
    std::string detail;
    json j = json::parse(raw, nullptr, false);
    if (!j.is_discarded() && j.is_object() && j.contains("error") && !j["error"].is_null())
        detail = error_text(j["error"]);
    else
        detail = trim(raw);
    if (detail.size() > 240) detail.resize(240);
    return "HTTP " + std::to_string(status) + ": " + (detail.empty() ? "empty response" : detail);
}

// Parses a regular (non-streaming) chat completion. Returns an error message or "".
std::string parse_completion(const json& j, ChatResult& out) {
    if (j.contains("error") && !j["error"].is_null()) return error_text(j["error"]);
    if (!j.contains("choices") || !j["choices"].is_array() || j["choices"].empty())
        return "gateway response has no choices";
    const auto& choice = j["choices"][0];
    if (!choice.is_object()) return "gateway response has invalid choices";
    const json msg = choice.contains("message") && choice["message"].is_object() ? choice["message"]
                                                                                 : json::object();
    if (msg.contains("content") && msg["content"].is_string()) out.content = msg["content"].get<std::string>();
    if (msg.contains("tool_calls") && msg["tool_calls"].is_array()) {
        for (const auto& tc : msg["tool_calls"]) {
            if (!tc.is_object() || !tc.contains("function") || !tc["function"].is_object()) continue;
            ToolCall c;
            c.id = tc.value("id", "");
            const auto& fn = tc["function"];
            if (fn.contains("name") && fn["name"].is_string()) c.name = fn["name"].get<std::string>();
            if (fn.contains("arguments")) {
                c.args = fn["arguments"].is_string() ? fn["arguments"].get<std::string>() : fn["arguments"].dump();
            }
            if (!c.name.empty() && c.id.empty()) c.id = "call_" + std::to_string(out.tool_calls.size());
            out.tool_calls.push_back(std::move(c));
        }
    }
    if (j.contains("model") && j["model"].is_string()) out.model = j["model"].get<std::string>();
    return "";
}

// Accumulates OpenAI-compatible SSE chunks and dispatches each tool call as soon
// as its arguments form a complete JSON object while the model keeps streaming.
struct StreamState {
    StreamState(ChatResult& o, const KiloClient::ToolCallback& cb, bool& d)
        : out(o), on_tool_call(cb), dispatched(d) {}

    ChatResult& out;
    const KiloClient::ToolCallback& on_tool_call;
    bool& dispatched;

    std::string buf;
    std::string error;
    bool saw_data = false;
    int max_index = -1;

    struct Pending {
        std::string id;
        std::string name;
        std::string args;
        bool emitted = false;
    };
    std::vector<Pending> calls;

    void emit(size_t i) {
        Pending& p = calls[i];
        if (p.emitted) return;
        p.emitted = true;
        if (p.name.empty()) return;
        ToolCall tc;
        tc.id = p.id.empty() ? "call_" + std::to_string(out.tool_calls.size()) : p.id;
        tc.name = p.name;
        tc.args = p.args;
        out.tool_calls.push_back(tc);
        if (on_tool_call) {
            dispatched = true;
            on_tool_call(tc);
        }
    }

    void emit_complete() {
        for (size_t i = 0; i < calls.size(); ++i) {
            if (calls[i].emitted) continue;
            if (calls[i].name.empty() || calls[i].args.empty()) break;
            json a = json::parse(calls[i].args, nullptr, false);
            if (a.is_discarded() || !a.is_object()) break;
            emit(i);
        }
    }

    void flush_before(size_t idx) {
        for (size_t i = 0; i < idx && i < calls.size(); ++i) {
            if (!calls[i].emitted) emit(i);
        }
    }

    void flush_pending() {
        for (size_t i = 0; i < calls.size(); ++i) {
            if (!calls[i].emitted) emit(i);
        }
    }

    void handle_data(const std::string& payload) {
        if (payload == "[DONE]") {
            flush_pending();
            return;
        }
        json j = json::parse(payload, nullptr, false);
        if (j.is_discarded() || !j.is_object()) {
            if (error.empty()) error = "malformed stream event";
            return;
        }
        if (j.contains("error") && !j["error"].is_null()) {
            if (error.empty()) error = error_text(j["error"]);
            return;
        }
        if (out.model.empty() && j.contains("model") && j["model"].is_string())
            out.model = j["model"].get<std::string>();
        if (!j.contains("choices") || !j["choices"].is_array()) return;
        for (const auto& choice : j["choices"]) {
            if (!choice.is_object()) continue;
            if (choice.contains("delta") && choice["delta"].is_object()) {
                const auto& delta = choice["delta"];
                if (delta.contains("content") && delta["content"].is_string())
                    out.content += delta["content"].get<std::string>();
                if (delta.contains("tool_calls") && delta["tool_calls"].is_array()) {
                    for (const auto& tcd : delta["tool_calls"]) {
                        if (!tcd.is_object()) continue;
                        int raw_index = tcd.value("index", static_cast<int>(calls.size()));
                        if (raw_index < 0 || raw_index > 4096) continue;
                        size_t idx = static_cast<size_t>(raw_index);
                        if (raw_index > max_index) {
                            flush_before(idx);
                            max_index = raw_index;
                        }
                        if (calls.size() <= idx) calls.resize(idx + 1);
                        Pending& p = calls[idx];
                        if (tcd.contains("id") && tcd["id"].is_string() && p.id.empty())
                            p.id = tcd["id"].get<std::string>();
                        if (tcd.contains("function") && tcd["function"].is_object()) {
                            const auto& fn = tcd["function"];
                            if (fn.contains("name") && fn["name"].is_string())
                                p.name += fn["name"].get<std::string>();
                            if (fn.contains("arguments")) {
                                if (fn["arguments"].is_string())
                                    p.args += fn["arguments"].get<std::string>();
                                else if (!fn["arguments"].is_null())
                                    p.args += fn["arguments"].dump();
                            }
                        }
                        emit_complete();
                    }
                }
            }
            if (choice.contains("finish_reason") && choice["finish_reason"].is_string()) flush_pending();
        }
    }

    void handle_line(const std::string& line) {
        if (line.rfind("data:", 0) != 0) return;
        saw_data = true;
        std::string payload = line.substr(5);
        if (!payload.empty() && payload.front() == ' ') payload.erase(0, 1);
        if (payload.empty()) return;
        handle_data(payload);
    }

    void feed(const char* data, size_t n) {
        buf.append(data, n);
        size_t pos;
        while ((pos = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, pos);
            buf.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            handle_line(line);
        }
    }

    void finish() {
        if (!buf.empty()) {
            std::string line = std::move(buf);
            buf.clear();
            if (!line.empty() && line.back() == '\r') line.pop_back();
            handle_line(line);
        }
        flush_pending();
    }
};

}  // namespace

KiloClient::PerformResult KiloClient::perform(const json& body, bool stream,
                                              const std::function<bool(const char*, size_t)>& on_chunk) {
    PerformResult r;
    std::vector<HttpHeader> headers;
    if (stream) headers.push_back({"Accept", "text/event-stream"});
    if (!cfg_.api_key.empty()) headers.push_back({"Authorization", "Bearer " + cfg_.api_key});
    std::string payload = body.dump();
    double t0 = now_ms();
    bool ok = http_.post(cfg_.base_url + "/chat/completions", headers, payload,
                         cfg_.timeout_s > 0 ? cfg_.timeout_s * 1000 + 2000 : 0, on_chunk, r.raw,
                         r.status, r.error);
    r.ms = static_cast<long>(now_ms() - t0);
    if (!ok && r.error.empty()) r.error = "HTTP request failed";
    return r;
}

ChatResult KiloClient::chat(const json& messages, const json* tools,
                            const std::string& tool_choice, int max_tokens,
                            const ToolCallback& on_tool_call) {
    json body = {
        {"model", cfg_.model},
        {"messages", messages},
        {"max_tokens", max_tokens},
        {"temperature", 0},
        {"reasoning", {{"enabled", false}}},
        {"stream", true},
    };
    if (tools && !tools->empty()) {
        body["tools"] = *tools;
        body["tool_choice"] = tool_choice;
    }

    ChatResult last;
    for (int attempt = 0; attempt < 3; ++attempt) {
        ChatResult out;
        bool dispatched = false;
        StreamState st(out, on_tool_call, dispatched);
        PerformResult res = perform(body, true, [&](const char* d, size_t n) {
            st.feed(d, n);
            return true;
        });
        out.ms = res.ms;
        std::string err;
        if (!res.error.empty()) {
            err = res.error;
        } else if (res.status < 200 || res.status >= 300) {
            err = http_error(res.raw, res.status);
        } else {
            st.finish();
            if (st.saw_data) {
                if (!st.error.empty()) err = st.error;
                if (err.empty()) return out;
            } else {
                json j = json::parse(res.raw, nullptr, false);
                if (j.is_discarded() || !j.is_object()) {
                    err = "invalid JSON response";
                } else {
                    err = parse_completion(j, out);
                    if (err.empty()) {
                        if (on_tool_call) {
                            for (const auto& tc : out.tool_calls) {
                                dispatched = true;
                                on_tool_call(tc);
                            }
                        }
                        return out;
                    }
                }
            }
        }

        last.ms = out.ms;
        last.error = err;
        if (!dispatched && body.contains("reasoning") && lower(err).find("reasoning") != std::string::npos) {
            body.erase("reasoning");
            continue;
        }
        if (!dispatched && attempt == 0 && transient_error(err)) {
            std::this_thread::sleep_for(180ms);
            continue;
        }
        return last;
    }
    return last;
}

std::pair<std::string, long> KiloClient::transcribe_wav(const std::string& wav_bytes, std::string& err) {
    json messages = json::array({
        {{"role", "system"},
         {"content",
          "You are a speech-to-text engine. Transcribe the user's speech exactly as spoken. "
          "Examples: 'open the calculator' -> open the calculator. 'what is two plus two' -> "
          "what is two plus two. Output only the transcript text, with no quotes, notes or "
          "extra words."}},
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
    for (int attempt = 0; attempt < 3; ++attempt) {
        PerformResult res = perform(body, false, {});
        ms = res.ms;
        err.clear();
        if (!res.error.empty()) {
            err = res.error;
        } else if (res.status < 200 || res.status >= 300) {
            err = http_error(res.raw, res.status);
        } else {
            json j = json::parse(res.raw, nullptr, false);
            if (j.is_discarded() || !j.is_object()) {
                err = "invalid JSON response";
            } else if (j.contains("error") && !j["error"].is_null()) {
                err = error_text(j["error"]);
            } else if (!j.contains("choices") || !j["choices"].is_array() || j["choices"].empty()) {
                err = "gateway response has no choices";
            } else {
                const auto& choice = j["choices"][0];
                const json msg = choice.is_object() && choice.contains("message") && choice["message"].is_object()
                                     ? choice["message"]
                                     : json::object();
                std::string text;
                if (msg.contains("content") && msg["content"].is_string())
                    text = msg["content"].get<std::string>();
                text = trim(text);
                while (text.size() >= 2 && text.front() == '"' && text.back() == '"')
                    text = trim(text.substr(1, text.size() - 2));
                if (!text.empty()) return {text, ms};
                err = "empty transcript";
            }
        }
        if (body.contains("reasoning") && lower(err).find("reasoning") != std::string::npos) {
            body.erase("reasoning");
            continue;
        }
        if (attempt == 0 && transient_error(err)) {
            std::this_thread::sleep_for(180ms);
            continue;
        }
        break;
    }
    return {"", ms};
}
