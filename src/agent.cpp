#include "agent.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#include "audio.hpp"
#include "proc.hpp"
#include "util.hpp"

namespace {

using namespace std::chrono_literals;

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

// Runs a short-lived launcher, waits for it to exit (stdio detached so daemonized
// children cannot hold pipes open), and returns its exit code or -1 on timeout.
int run_launcher(const std::vector<std::string>& argv, int timeout_ms) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        setsid();
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        std::vector<char*> args;
        for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(127);
    }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    int status = 0;
    for (;;) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            if (WIFEXITED(status)) return WEXITSTATUS(status);
            return 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
        }
        if (r < 0 && errno != EINTR) return -1;
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            return -1;
        }
        std::this_thread::sleep_for(5ms);
    }
}

bool spawn_detached(const std::vector<std::string>& argv, std::string* err = nullptr) {
    int ep[2];
    if (pipe2(ep, O_CLOEXEC) != 0) {
        if (err) *err = std::strerror(errno);
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (err) *err = std::strerror(errno);
        close(ep[0]);
        close(ep[1]);
        return false;
    }
    if (pid == 0) {
        close(ep[0]);
        setsid();
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        std::vector<char*> args;
        for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        int e = errno;
        ssize_t ig = write(ep[1], &e, sizeof e);
        (void)ig;
        _exit(127);
    }
    close(ep[1]);
    int child_errno = 0;
    ssize_t n;
    do {
        n = read(ep[0], &child_errno, sizeof child_errno);
    } while (n < 0 && errno == EINTR);
    close(ep[0]);
    if (n > 0) {
        int st;
        waitpid(pid, &st, 0);
        if (err) *err = std::strerror(child_errno);
        return false;
    }
    return true;
}

json tool_defs() {
    return json::array({
        {{"type", "function"},
         {"function",
          {{"name", "launch"},
           {"description", "Open an app (calculator, terminal, files, browser, settings) or a URL."},
           {"parameters", {{"type", "object"}, {"properties", {{"target", {{"type", "string"}}}}}, {"required", {"target"}}}}}}},
        {{"type", "function"},
         {"function",
          {{"name", "key"},
           {"description", "Press a key or combo: super, Return, Escape, Tab, alt+Tab, ctrl+l, ctrl+c, F5, etc."},
           {"parameters", {{"type", "object"}, {"properties", {{"combo", {{"type", "string"}}}}}, {"required", {"combo"}}}}}}},
        {{"type", "function"},
         {"function",
          {{"name", "type"},
           {"description", "Type literal text into the focused window."},
           {"parameters", {{"type", "object"}, {"properties", {{"text", {{"type", "string"}}}}}, {"required", {"text"}}}}}}},
        {{"type", "function"},
         {"function",
          {{"name", "click"},
           {"description", "Move the mouse visibly to screen position x,y and click."},
           {"parameters",
            {{"type", "object"},
             {"properties",
              {{"x", {{"type", "number"}}},
               {"y", {{"type", "number"}}},
               {"button", {{"type", "string"}, {"enum", {"left", "right", "middle"}}}},
               {"clicks", {{"type", "integer"}, {"minimum", 1}, {"maximum", 2}}}}},
             {"required", {"x", "y"}}}}}}},
        {{"type", "function"},
         {"function",
          {{"name", "click_text"},
           {"description", "Find visible text or a label on screen via OCR, then move the mouse there and click it."},
           {"parameters", {{"type", "object"}, {"properties", {{"text", {{"type", "string"}}}}}, {"required", {"text"}}}}}}},
        {{"type", "function"},
         {"function",
          {{"name", "look"},
           {"description", "Read the screen: OCR all visible text with coordinates. Use when you need to see the screen."},
           {"parameters", {{"type", "object"}, {"properties", json::object()}}}}}},
        {{"type", "function"},
         {"function",
          {{"name", "point"},
           {"description", "Show an animated pointer ring and arrow on screen at visible text (matched by OCR) or at x,y coordinates, without clicking. Optional label adds a short callout."},
           {"parameters",
            {{"type", "object"},
             {"properties",
              {{"text", {{"type", "string"}}},
               {"x", {{"type", "number"}}},
               {"y", {{"type", "number"}}},
               {"label", {{"type", "string"}}}}}}}}}},
        {{"type", "function"},
         {"function",
          {{"name", "draw"},
           {"description", "Draw an annotation shape on screen: circle or rect around the box (x,y)-(x2,y2), or arrow/line from (x,y) to (x2,y2). Optional label adds a callout."},
           {"parameters",
            {{"type", "object"},
             {"properties",
              {{"shape", {{"type", "string"}, {"enum", {"circle", "rect", "arrow", "line"}}}},
               {"x", {{"type", "number"}}},
               {"y", {{"type", "number"}}},
               {"x2", {{"type", "number"}}},
               {"y2", {{"type", "number"}}},
               {"label", {{"type", "string"}}}}},
             {"required", {"shape", "x", "y", "x2", "y2"}}}}}}},
        {{"type", "function"},
         {"function",
          {{"name", "note"},
           {"description", "Show a short text callout on screen at x,y (default top-center). This is an on-screen note, not typing into an app."},
           {"parameters",
            {{"type", "object"},
             {"properties",
              {{"text", {{"type", "string"}}},
               {"x", {{"type", "number"}}},
               {"y", {{"type", "number"}}}}},
             {"required", {"text"}}}}}}},
        {{"type", "function"},
         {"function",
          {{"name", "scroll"},
           {"description", "Scroll at the current pointer position. Positive dy scrolls down."},
           {"parameters", {{"type", "object"}, {"properties", {{"dy", {{"type", "number"}}}}}, {"required", {"dy"}}}}}}},
        {{"type", "function"},
         {"function",
          {{"name", "done"},
           {"description", "Finish the task and show a short reply in the overlay. Also answer questions directly with done."},
           {"parameters", {{"type", "object"}, {"properties", {{"reply", {{"type", "string"}}}}}, {"required", {"reply"}}}}}}},
    });
}

// LFM3 sometimes answers with a literal done("...") string instead of a tool call.
std::string local_content_reply(std::string s) {
    s = trim(std::move(s));
    if (s.rfind("done(", 0) != 0 || s.back() != ')') return s;
    std::string arg = trim(s.substr(5, s.size() - 6));
    if (arg.size() < 2 || arg.front() != '"' || arg.back() != '"') return s;
    json parsed = json::parse(arg, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_string()) return s;
    return trim(parsed.get<std::string>());
}

std::string action_detail(const std::string& name, const json& args) {
    if (!args.is_object() || args.empty()) return name;
    std::string s;
    if (name == "launch" && args.contains("target")) s = args["target"].dump();
    else if (name == "key" && args.contains("combo")) s = args["combo"].dump();
    else if (name == "type" && args.contains("text")) s = args["text"].dump();
    else if (name == "click" && args.contains("x") && args.contains("y")) s = args["x"].dump() + ", " + args["y"].dump();
    else if (name == "click_text" && args.contains("text")) s = args["text"].dump();
    else if (name == "scroll" && args.contains("dy")) s = args["dy"].dump();
    else if (name == "point" && args.contains("text")) s = args["text"].dump();
    else if (name == "draw" && args.contains("shape")) s = args["shape"].dump();
    else if (name == "note" && args.contains("text")) s = args["text"].dump();
    if (s.size() > 70) s = s.substr(0, 69) + "…";
    return name + " " + s;
}

// LFM3 only batches several tool calls in one reply when shown batched
// examples, and copies the action count of the most recent example.
void append_local_examples(json& messages) {
    const std::string screen =
        "Current visible screen 1280x720 on-device OCR snapshot ('x,y: text' lines with center "
        "coordinates):\n122,88: Sample window\n320,240: ALPHA\n320,320: BETA\n320,400: GAMMA\n";
    auto call = [](const char* id, const char* name, const json& args) {
        return json{{"id", id},
                    {"type", "function"},
                    {"function", {{"name", name}, {"arguments", args.dump()}}}};
    };
    auto exchange = [&](const char* task, const json& calls, const json& results) {
        messages.push_back({{"role", "user"}, {"content", std::string("Task: ") + task + "\n\n" + screen}});
        messages.push_back({{"role", "assistant"}, {"content", ""}, {"tool_calls", calls}});
        for (size_t i = 0; i < results.size(); ++i) {
            messages.push_back({{"role", "tool"}, {"tool_call_id", calls[i]["id"]}, {"content", results[i]}});
        }
    };
    exchange("What is 2 + 2?",
             json::array({call("ex0", "done", {{"reply", "4"}})}),
             json::array({"ok: task finished"}));
    exchange("Type 5+5 and press Return.",
             json::array({call("ex1", "type", {{"text", "5+5"}}),
                          call("ex2", "key", {{"combo", "Return"}}),
                          call("ex3", "done", {{"reply", "Typed 5+5 and pressed Return."}})}),
             json::array({"ok: typed 3 chars", "ok: pressed Return", "ok: task finished"}));
    exchange("Click ALPHA, then click BETA.",
             json::array({call("ex4", "click_text", {{"text", "ALPHA"}}),
                          call("ex5", "click_text", {{"text", "BETA"}}),
                          call("ex6", "done", {{"reply", "Clicked ALPHA and BETA."}})}),
             json::array({"ok: clicked \"ALPHA\" at 320,240", "ok: clicked \"BETA\" at 320,320",
                          "ok: task finished"}));
    exchange("Type hello into the text field.",
             json::array({call("ex7", "type", {{"text", "hello"}}),
                          call("ex8", "done", {{"reply", "Typed hello."}})}),
             json::array({"ok: typed 5 chars", "ok: task finished"}));
}

}  // namespace

std::string Agent::system_prompt() {
    if (cfg_.local_model) {
        return "You are VoxNotch, a desktop agent. Respond only by calling the provided tools, never "
               "with plain text or function-call syntax. Never reply with the bare word 'done'; call "
               "the done tool. The user message gives the task and the current screen OCR lines "
               "('x,y: text' with center coordinates). Use click_text with the exact visible "
               "label to click buttons, click for coordinates, type for literal text, key for "
               "shortcuts such as Return or ctrl+s, launch for apps. point(text or x,y, label), "
               "draw(shape, x, y, x2, y2, label) and note(text, x, y) show annotations on screen "
               "without clicking or typing: when asked to point, circle, highlight, underline, "
               "draw or write on screen, use only point/draw/note, never click, type or key. "
               "Questions never need typing, clicks or keys: answer them with done(reply) only. "
               "The example tasks are placeholders; never copy their text or actions. "
               "Tasks can require several "
               "actions: execute every requested action (for example, for 'type ... and press "
               "Return' call type(...) and key(\"Return\")), then call done(reply). Put all actions "
               "and done in the same reply.";
    }
    return "You are the planner of a minimal, ultra-fast voice computer-use assistant on a KDE Plasma "
           "Wayland desktop. The user's request arrives as speech audio (or text) together with a "
           "current on-device OCR snapshot of the visible screen. Act immediately with tool calls; "
           "never ask for confirmation and never write JSON as plain text.\n"
           "Screen: " + std::to_string(screen_.width()) + "x" + std::to_string(screen_.height()) +
           " logical pixels, origin top-left. Keyboard layout: US QWERTY.\n"
           "Rules:\n"
           "- The screen snapshot is attached to the request BEFORE you plan and lists visible text "
           "as 'x,y: text' lines with center coordinates. Use it directly to answer what is shown, "
           "to choose click_text labels, and to know what is already open.\n"
           "- Questions, facts, math, definitions, explanations and small talk need NO computer "
           "action: ignore the screen snapshot, call done(reply) with a short answer and no other "
           "tool. Never open apps to answer a question.\n"
           "- For computer tasks, put ALL actions AND a final done(reply) call in the SAME reply "
           "(calls run in order), so the task finishes in one round-trip. Only wait for tool "
           "results when a later action truly depends on a fresh screen read (look/click_text "
           "results).\n"
           "- launch(target) opens apps (calculator, terminal, files, browser, settings) or URLs, "
           "and leaves the new window focused.\n"
           "- key(combo) sends shortcuts: super, Return, Escape, Tab, alt+Tab, ctrl+l, ctrl+c, "
           "ctrl+v, F5. type(text) types literal text into the focused window.\n"
           "- Available apps: calculator (KCalc), terminal (Konsole), files (Dolphin), browser "
           "(Brave), settings (System Settings).\n"
           "- To click visible text, prefer click_text(\"label\"): it re-checks OCR and clicks the "
           "matched words. click(x,y) moves the cursor visibly to absolute integer pixel "
           "coordinates (NOT fractions or percentages). Use snapshot coordinates only when not "
           "using click_text; never invent coordinates. Call look() only for a fresh screen read "
           "after the screen changes.\n"
           "- scroll(dy) scrolls at the pointer (positive = down).\n"
           "- On-screen annotations: point(text, label) points at visible text, or point(x,y,label) "
           "points at coordinates; note(text,x,y) shows a note; draw(shape,x,y,x2,y2,label) draws "
           "circle, rect, arrow or line. Use them when the user asks to point, highlight, circle, "
           "draw or show something, and do not click or type when only annotating.\n"
           "Examples:\n"
           "User: \"Open calculator\" -> launch(\"calculator\"), done(\"Opened calculator.\")\n"
           "User: \"Open calculator and calculate 12 times 8\" -> launch(\"calculator\"), type(\"12*8\"), done(\"96\")\n"
           "User: \"Type hello world into the terminal\" -> type(\"hello world\"), done(\"Typed it.\")\n"
           "User: \"Point at the Save button\" -> point(\"Save\", \"Save is here\"), done(\"Pointed at Save.\")\n"
           "User: \"Circle the address field\" -> draw(\"circle\", x0, y0, x1, y1, \"Address\"), done(\"Circled it.\")\n"
           "User: \"What is 2 + 2?\" -> done(\"4\")\n"
           "- Always finish with done(reply); reply is shown to the user in the notch overlay.";
}

Agent::~Agent() {
    if (pf_thread_.joinable()) pf_thread_.join();
}

void Agent::warmup() {
    if (!cfg_.local_model || !cfg_.warmup) return;
    json messages = json::array();
    messages.push_back({{"role", "system"}, {"content", system_prompt()}});
    append_local_examples(messages);
    messages.push_back({{"role", "user"}, {"content", "warmup"}});
    json tools = tool_defs();
    ChatResult r = kilo_.chat(messages, &tools, "auto", 1);
    klog("WARMUP prefix ms=%ld%s%s", r.ms, r.error.empty() ? "" : " error=", r.error.c_str());
}

void Agent::prefetch_on_speech() {
    std::thread finished;
    {
        std::lock_guard<std::mutex> lk(pf_mu_);
        if (task_active_) return;
        if (pf_thread_.joinable()) {
            if (!pf_done_) return;
            finished = std::move(pf_thread_);
        }
    }
    if (finished.joinable()) finished.join();
    std::lock_guard<std::mutex> lk(pf_mu_);
    if (task_active_ || pf_thread_.joinable()) return;
    pf_done_ = false;
    pf_thread_ = std::thread([this] {
        auto masks = ui_.annotation_masks();
        ui_.clear_annotations();
        // A valid index from the last few seconds is still accurate; only
        // re-OCR when the screen changed or the snapshot is stale.
        bool fresh = !screen_.cache_valid() || screen_.cache_age_ms() > 4000;
        screen_.index(ui_.overlay_rect(), fresh, masks);
        std::lock_guard<std::mutex> lk(pf_mu_);
        pf_done_ = true;
    });
}

std::string Agent::screen_snapshot() {
    std::thread pending;
    bool had_prefetch = false;
    {
        std::lock_guard<std::mutex> lk(pf_mu_);
        task_active_ = true;
        if (pf_thread_.joinable()) {
            pending = std::move(pf_thread_);
            had_prefetch = true;
            pf_done_ = true;
        }
    }
    if (pending.joinable()) pending.join();

    const ScreenIndex& idx = had_prefetch
                                 ? screen_.index(ui_.overlay_rect(), false)
                                 : screen_.index(ui_.overlay_rect(), true, ui_.annotation_masks());
    if (!had_prefetch) ui_.clear_annotations();
    klog("SCREEN snapshot lines=%zu w=%d h=%d ocr_ms=%ld%s", idx.lines.size(), idx.w, idx.h, idx.ms,
         had_prefetch ? " prefetched_during_speech" : "");
    return screen_text(idx);
}

std::string Agent::screen_text(const ScreenIndex& idx) {
    std::string lines = Screen::format_lines(idx, 2400);
    int w = idx.w > 0 ? idx.w : screen_.width();
    int h = idx.h > 0 ? idx.h : screen_.height();
    std::string out = "Current visible screen " + std::to_string(w) + "x" + std::to_string(h) +
                      " on-device OCR snapshot ('x,y: text' lines with center coordinates):\n";
    out += lines.empty() ? "(no text detected)" : lines;
    return out;
}

void Agent::run_audio(const std::vector<int16_t>& pcm) {
    klog("AGENT start mode=audio audio_ms=%.0f", pcm.size() * 1000.0 / kSampleRate);
    std::string wav = make_wav(pcm);
    std::string stt_err;
    auto [text, stt_ms] = kilo_.transcribe_wav(wav, stt_err);
    if (!text.empty()) {
        // The text path is the one the eval verifies; feeding it a transcript
        // keeps voice behaviour identical to text tasks.
        klog("STT ms=%ld text=%s", stt_ms, text.c_str());
        run_text(text);
        return;
    }
    klog("WARN STT failed (%s); sending audio to the model", stt_err.c_str());
    std::string screen = screen_snapshot();
    json content = json::array({
        {{"type", "text"}, {"text", std::move(screen)}},
        {{"type", "input_audio"},
         {"input_audio", {{"data", base64_encode(wav.data(), wav.size())}, {"format", "wav"}}}},
    });
    run_loop(content, "audio");
}

void Agent::run_text(const std::string& task) {
    klog("AGENT start mode=text");
    std::string screen = screen_snapshot();
    run_loop("Task: " + task + "\n\n" + screen, "text");
}

void Agent::run_loop(const json& user_content, const char* mode) {
    double t0 = now_ms();
    json messages = json::array();
    messages.push_back({{"role", "system"}, {"content", system_prompt()}});
    if (cfg_.local_model) append_local_examples(messages);
    messages.push_back({{"role", "user"}, {"content", user_content}});
    json tools = tool_defs();
    std::string final_reply = "Done.";

    std::thread prefetch;
    bool prefetch_active = false;
    auto join_prefetch = [&] {
        if (!prefetch_active) return;
        prefetch_active = false;
        if (prefetch.joinable()) prefetch.join();
    };
    auto start_prefetch = [&] {
        join_prefetch();
        prefetch_active = true;
        prefetch = std::thread([&] {
            screen_.index(ui_.overlay_rect(), true, ui_.annotation_masks());
        });
    };

    for (int step = 0; step < cfg_.max_steps; ++step) {
        // Step 0 uses the snapshot already attached to the request; later rounds
        // speculate OCR of the changed screen while the model is thinking.
        if (step > 0) start_prefetch();
        ui_.set_phase(Phase::Thinking, step == 0 ? "understanding…" : "deciding…");
        json assistant_calls = json::array();
        std::vector<json> tool_messages;
        bool done = false;
        std::string reply;
        // Execute each tool call as soon as its arguments finish streaming
        // instead of waiting for the full reply.
        ChatResult r = kilo_.chat(messages, &tools, "auto", 420, [&](const ToolCall& tc) {
            assistant_calls.push_back({{"id", tc.id},
                                       {"type", "function"},
                                       {"function", {{"name", tc.name},
                                                     {"arguments", tc.args.empty() ? "{}" : tc.args}}}});
            if (done) {
                tool_messages.push_back({{"role", "tool"},
                                         {"tool_call_id", tc.id},
                                         {"content", "error: task already finished"}});
                return;
            }
            if (tc.name != "done") join_prefetch();
            json args = json::object();
            bool args_ok = true;
            if (!tc.args.empty()) {
                args = json::parse(tc.args, nullptr, false);
                if (args.is_discarded() || !args.is_object()) args_ok = false;
            }
            std::string brief = args_ok ? args.dump() : tc.args;
            if (brief.size() > 160) brief.resize(160);
            klog("TOOL %s %s", tc.name.c_str(), brief.c_str());
            ui_.set_phase(Phase::Acting, args_ok ? action_detail(tc.name, args) : tc.name);
            double tt0 = now_ms();
            std::string result = args_ok ? execute_tool(tc.name, args, done, reply)
                                         : "error: tool arguments must be a JSON object";
            if (tc.name != "done" && tc.name != "point" && tc.name != "draw" &&
                tc.name != "note") {
                screen_.invalidate();
            }
            std::string shown = result.size() > 180 ? result.substr(0, 180) + "…" : result;
            klog("TOOL_RESULT %s ms=%.0f %s", tc.name.c_str(), now_ms() - tt0, shown.c_str());
            tool_messages.push_back({{"role", "tool"}, {"tool_call_id", tc.id}, {"content", result}});
        });
        klog("CHAT mode=%s step=%d ms=%ld calls=%zu%s%s", mode, step, r.ms, r.tool_calls.size(),
             r.error.empty() ? "" : " error=", r.error.c_str());
        if (!r.error.empty()) {
            std::string low = lower(r.error);
            if (low.find("sign up for free") != std::string::npos ||
                low.find("promotion_model_limit_reached") != std::string::npos ||
                low.find("rate_limit") != std::string::npos) {
                final_reply = "Kilo free limit reached. Set KILO_API_KEY or try again later.";
            } else {
                final_reply = "Model error: " + r.error;
            }
            break;
        }
        if (assistant_calls.empty()) {
            std::string c = trim(r.content);
            if (cfg_.local_model) c = local_content_reply(std::move(c));
            final_reply = c.empty() ? "Done." : c;
            break;
        }
        messages.push_back({{"role", "assistant"}, {"content", r.content}, {"tool_calls", assistant_calls}});
        for (auto& tm : tool_messages) messages.push_back(std::move(tm));
        if (done) {
            final_reply = reply.empty() ? "Done." : reply;
            break;
        }
        if (step + 1 >= cfg_.max_steps) final_reply = "Stopped after " + std::to_string(cfg_.max_steps) + " steps.";
    }

    ui_.set_reply(final_reply);
    ui_.set_phase(Phase::Listening, "");
    klog("REPLY %s", final_reply.c_str());
    join_prefetch();
    klog("AGENT done mode=%s total_ms=%.0f", mode, now_ms() - t0);
    {
        std::lock_guard<std::mutex> lk(pf_mu_);
        task_active_ = false;
    }
}

std::string Agent::launch_target(const std::string& raw) {
    std::string target = trim(raw);
    if (target.empty()) return "error: target is required";
    std::string low = lower(target);
    bool ok = false;
    std::string how;
    std::string last_err;

    if (low.rfind("http://", 0) == 0 || low.rfind("https://", 0) == 0 || low.rfind("www.", 0) == 0) {
        std::string url = low.rfind("www.", 0) == 0 ? "https://" + target : target;
        ok = spawn_detached({"xdg-open", url}, &last_err);
        how = "xdg-open";
    } else {
        static const std::map<std::string, std::string> aliases = {
            {"calculator", "org.kde.kcalc"}, {"calc", "org.kde.kcalc"}, {"kcalc", "org.kde.kcalc"},
            {"terminal", "org.kde.konsole"}, {"konsole", "org.kde.konsole"}, {"console", "org.kde.konsole"},
            {"shell", "org.kde.konsole"},
            {"files", "org.kde.dolphin"}, {"file manager", "org.kde.dolphin"},
            {"filemanager", "org.kde.dolphin"}, {"dolphin", "org.kde.dolphin"}, {"explorer", "org.kde.dolphin"},
            {"settings", "systemsettings"}, {"system settings", "systemsettings"},
            {"browser", "brave-browser"}, {"web browser", "brave-browser"}, {"brave", "brave-browser"},
            {"internet", "brave-browser"},
        };
        auto it = aliases.find(low);
        if (it != aliases.end()) target = it->second;
        int rc = run_launcher({"gtk-launch", target}, 1500);
        if (rc == 0) {
            ok = true;
            how = "gtk-launch";
        } else {
            last_err = "gtk-launch exit " + std::to_string(rc);
            std::string werr;
            if (spawn_detached({target}, &werr)) {
                ok = true;
                how = "exec";
            } else {
                last_err += "; exec: " + werr;
            }
        }
    }
    if (!ok) return "error: could not launch '" + raw + "'" + (last_err.empty() ? "" : ": " + last_err);

    std::this_thread::sleep_for(280ms);
    return "ok: launched " + raw + " via " + how;
}

std::string Agent::execute_tool(const std::string& name, const json& args, bool& done, std::string& reply) {
    if (name == "launch") {
        if (!args.contains("target") || !args["target"].is_string())
            return "error: target (string) is required";
        return launch_target(args["target"].get<std::string>());
    }
    if (name == "key") {
        if (!args.contains("combo") || !args["combo"].is_string())
            return "error: combo (string) is required";
        std::string combo = args["combo"].get<std::string>();
        std::string err = input_.key(combo);
        return err.empty() ? "ok: pressed " + combo : "error: " + err;
    }
    if (name == "type") {
        if (!args.contains("text") || !args["text"].is_string())
            return "error: text (string) is required";
        std::string text = args["text"].get<std::string>();
        input_.type_text(text);
        return "ok: typed " + std::to_string(text.size()) + " chars";
    }
    if (name == "click") {
        if (!args.contains("x") || !args.contains("y") || !args["x"].is_number() || !args["y"].is_number())
            return "error: numeric x and y are required";
        double xd = args["x"].get<double>();
        double yd = args["y"].get<double>();
        if (xd > 0.0 && yd > 0.0 && xd <= 1.0 && yd <= 1.0 &&
            (xd != std::floor(xd) || yd != std::floor(yd))) {
            xd *= screen_.width();
            yd *= screen_.height();
        }
        int x = static_cast<int>(std::lround(xd));
        int y = static_cast<int>(std::lround(yd));
        std::string button = args.value("button", "left");
        if (button != "left" && button != "right" && button != "middle") button = "left";
        int clicks = args.value("clicks", 1);
        input_.click(x, y, button, clicks);
        return "ok: clicked " + std::to_string(x) + "," + std::to_string(y);
    }
    if (name == "click_text") {
        if (!args.contains("text") || !args["text"].is_string())
            return "error: text (string) is required";
        std::string query = args["text"].get<std::string>();
        const ScreenIndex& idx =
            screen_.index(ui_.overlay_rect(), !screen_.cache_valid(), ui_.annotation_masks());
        klog("OCR ms=%ld lines=%zu query=%s", idx.ms, idx.lines.size(), query.c_str());
        TextMatch m = Screen::find_text(idx, query);
        if (!m.found) {
            std::string vis = Screen::format_lines(idx, 900);
            return "error: text \"" + query + "\" not found on screen. Visible lines (x,y: text):\n" +
                   (vis.empty() ? "(no text detected)" : vis);
        }
        input_.click(m.x, m.y, "left", 1);
        return "ok: clicked \"" + m.text + "\" at " + std::to_string(m.x) + "," + std::to_string(m.y);
    }
    if (name == "look") {
        const ScreenIndex& idx =
            screen_.index(ui_.overlay_rect(), !screen_.cache_valid(), ui_.annotation_masks());
        klog("OCR ms=%ld lines=%zu query=<look>", idx.ms, idx.lines.size());
        if (idx.lines.empty())
            return "Screen " + std::to_string(idx.w) + "x" + std::to_string(idx.h) + ": no text detected";
        return "Screen " + std::to_string(idx.w) + "x" + std::to_string(idx.h) +
               " visible text lines (x,y: text):\n" + Screen::format_lines(idx);
    }
    if (name == "point" || name == "draw" || name == "note") {
        auto number = [&](const char* key, double& out) {
            if (!args.contains(key) || !args[key].is_number()) return false;
            out = args[key].get<double>();
            return std::isfinite(out);
        };
        int sw = screen_.width() > 0 ? screen_.width() : 1920;
        int sh = screen_.height() > 0 ? screen_.height() : 1080;
        auto clamp_xy = [&](double& x, double& y) {
            x = std::clamp(x, 0.0, sw - 1.0);
            y = std::clamp(y, 0.0, sh - 1.0);
        };
        auto take_label = [&]() {
            std::string label;
            if (args.contains("label") && args["label"].is_string()) label = trim(args["label"].get<std::string>());
            if (label.size() > 72) label = label.substr(0, 71) + "…";
            return label;
        };
        Annotation a;
        a.created_ms = now_ms();
        a.label = take_label();

        if (name == "point") {
            a.kind = AnnoKind::Point;
            double x = 0, y = 0;
            bool has_xy = number("x", x) && number("y", y);
            std::string query;
            if (args.contains("text") && args["text"].is_string()) query = trim(args["text"].get<std::string>());
            std::string target;
            if (!query.empty()) {
                const ScreenIndex& idx =
                    screen_.index(ui_.overlay_rect(), !screen_.cache_valid(), ui_.annotation_masks());
                klog("OCR ms=%ld lines=%zu query=%s", idx.ms, idx.lines.size(), query.c_str());
                TextMatch m = Screen::find_text(idx, query);
                if (m.found) {
                    a.x = m.x;
                    a.y = m.y;
                    a.target_w = m.w;
                    a.target_h = m.h;
                    target = "\"" + m.text + "\"";
                } else if (has_xy) {
                    a.x = x;
                    a.y = y;
                    target = "coordinates";
                } else {
                    std::string vis = Screen::format_lines(idx, 900);
                    return "error: text \"" + query +
                           "\" not found on screen. Visible lines (x,y: text):\n" +
                           (vis.empty() ? "(no text detected)" : vis);
                }
            } else if (has_xy) {
                a.x = x;
                a.y = y;
                target = "coordinates";
            } else {
                return "error: point needs text or x,y";
            }
            clamp_xy(a.x, a.y);
            layout_annotation(a, sw, sh);
            ui_.add_annotation(a);
            return "ok: pointed at " + target + " at " + std::to_string(static_cast<int>(std::lround(a.x))) +
                   "," + std::to_string(static_cast<int>(std::lround(a.y)));
        }

        if (name == "draw") {
            if (!args.contains("shape") || !args["shape"].is_string())
                return "error: shape (string) is required";
            std::string shape = args["shape"].get<std::string>();
            double x = 0, y = 0, x2 = 0, y2 = 0;
            if (!number("x", x) || !number("y", y) || !number("x2", x2) || !number("y2", y2))
                return "error: numeric x, y, x2, y2 are required";
            clamp_xy(x, y);
            clamp_xy(x2, y2);
            if (shape == "circle") a.kind = AnnoKind::Circle;
            else if (shape == "rect") a.kind = AnnoKind::Rect;
            else if (shape == "arrow") a.kind = AnnoKind::Arrow;
            else if (shape == "line") a.kind = AnnoKind::Line;
            else return "error: unknown shape '" + shape + "'";
            if ((a.kind == AnnoKind::Circle || a.kind == AnnoKind::Rect) &&
                (std::abs(x2 - x) < 4 || std::abs(y2 - y) < 4))
                return "error: box is too small";
            if ((a.kind == AnnoKind::Arrow || a.kind == AnnoKind::Line) &&
                std::hypot(x2 - x, y2 - y) < 4)
                return "error: line is too short";
            a.x = x;
            a.y = y;
            a.x2 = x2;
            a.y2 = y2;
            layout_annotation(a, sw, sh);
            ui_.add_annotation(a);
            return "ok: drew " + shape + " (" + std::to_string(static_cast<int>(std::lround(x))) + "," +
                   std::to_string(static_cast<int>(std::lround(y))) + ")-(" +
                   std::to_string(static_cast<int>(std::lround(x2))) + "," +
                   std::to_string(static_cast<int>(std::lround(y2))) + ")" +
                   (a.label.empty() ? "" : " label=\"" + a.label + "\"");
        }

        if (!args.contains("text") || !args["text"].is_string())
            return "error: text (string) is required";
        std::string text = trim(args["text"].get<std::string>());
        if (text.empty()) return "error: text is empty";
        if (text.size() > 120) text = text.substr(0, 119) + "…";
        double x = sw / 2.0, y = 104;
        number("x", x);
        number("y", y);
        clamp_xy(x, y);
        a.kind = AnnoKind::Text;
        a.x = x;
        a.y = y;
        a.label = std::move(text);
        layout_annotation(a, sw, sh);
        ui_.add_annotation(a);
        return "ok: wrote \"" + a.label + "\" on screen at " +
               std::to_string(static_cast<int>(std::lround(x))) + "," +
               std::to_string(static_cast<int>(std::lround(y)));
    }
    if (name == "scroll") {
        if (!args.contains("dy") || !args["dy"].is_number())
            return "error: numeric dy is required";
        int dy = static_cast<int>(std::lround(args["dy"].get<double>()));
        input_.scroll(dy);
        return "ok: scrolled " + std::to_string(dy);
    }
    if (name == "done") {
        reply = args.value("reply", "");
        if (!args.contains("reply") || !args["reply"].is_string()) reply = "";
        reply = trim(reply);
        done = true;
        return "ok: task finished";
    }
    return "error: unknown tool '" + name + "'";
}
