#include "needle.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>

#include "audio.hpp"
#include "cactus.h"
#include "launcher.hpp"
#include "needle_plan.hpp"
#include "util.hpp"

namespace {

using json = nlohmann::json;

std::string engine_error() {
    const char* e = cactus_last_error();
    return e && *e ? std::string(e) : std::string("unknown engine error");
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

std::string shorten(const std::string& s, size_t max_len) {
    if (s.size() <= max_len) return s;
    return s.substr(0, max_len - 1) + "…";
}

std::vector<unsigned char> read_file(const std::string& path, std::string& err) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        err = "cannot open " + path;
        return {};
    }
    std::streamoff size = f.tellg();
    if (size <= 0) {
        err = "empty file " + path;
        return {};
    }
    f.seekg(0);
    std::vector<unsigned char> data(static_cast<size_t>(size));
    if (!f.read(reinterpret_cast<char*>(data.data()), size)) {
        err = "cannot read " + path;
        return {};
    }
    return data;
}

std::vector<float> pcm_to_float(const std::vector<int16_t>& pcm) {
    std::vector<float> out(pcm.size());
    for (size_t i = 0; i < pcm.size(); ++i) out[i] = pcm[i] / 32768.0f;
    return out;
}

std::string compose_confirmations(const std::vector<std::string>& parts) {
    if (parts.empty()) return "Done.";
    std::string s;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) s += ", ";
        s += parts[i];
    }
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    if (s.back() != '.') s += '.';
    if (s.size() > 220) s = s.substr(0, 219) + "…";
    return s;
}

std::string arg_string(const json& args, const char* key) {
    if (!args.is_object() || !args.contains(key) || !args[key].is_string()) return {};
    return trim(args[key].get<std::string>());
}

double percentile(std::vector<double> values, double pct) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    size_t idx = static_cast<size_t>(std::ceil(pct / 100.0 * values.size()));
    if (idx == 0) idx = 1;
    if (idx > values.size()) idx = values.size();
    return values[idx - 1];
}

void print_bench_row(const char* stage, const std::vector<double>& values) {
    if (values.empty()) return;
    printf("%-12s %8.1f %8.1f %6zu\n", stage, percentile(values, 50.0), percentile(values, 95.0),
           values.size());
}

}  // namespace

NeedleEngine::~NeedleEngine() = default;

bool NeedleEngine::load(const NeedleConfig& cfg, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (loaded_) return true;
    lang_ = cfg.lang.empty() ? "en" : cfg.lang;
    threads_ = cfg.threads > 0 ? cfg.threads : 4;
    max_tokens_ = cfg.max_tokens > 0 ? cfg.max_tokens : 256;

    std::vector<unsigned char> needle = read_file(cfg.dir + "/needle3.cact", err);
    if (needle.empty()) return false;
    std::vector<unsigned char> whistle = read_file(cfg.dir + "/whistle.cact", err);
    if (whistle.empty()) return false;

    cactus_set_threads(threads_);
    if (cactus_load(needle.data(), needle.size()) < 0) {
        err = "load needle3.cact: " + engine_error();
        return false;
    }
    if (cactus_load(whistle.data(), whistle.size()) < 0) {
        err = "load whistle.cact: " + engine_error();
        return false;
    }
    if (cactus_init("", needle_tools_json(), nullptr) < 0) {
        err = "cactus_init: " + engine_error();
        return false;
    }
    cactus_set_audio(lang_.c_str(), nullptr, 0);
    loaded_ = true;
    klog("NEEDLE weights needle_mb=%.1f whistle_mb=%.1f models=%d", needle.size() / 1048576.0,
         whistle.size() / 1048576.0, cactus_models());
    return true;
}

int NeedleEngine::models() const { return cactus_models(); }

NeedleEngine::Reply NeedleEngine::transcribe(const std::vector<int16_t>& pcm) {
    std::lock_guard<std::mutex> lk(mu_);
    Reply r;
    if (!loaded_) {
        r.error = "engine not loaded";
        return r;
    }
    if (pcm.empty()) {
        r.ok = true;
        r.raw = R"({"text":""})";
        r.data = json::parse(r.raw);
        return r;
    }
    std::vector<float> f32 = pcm_to_float(pcm);
    std::vector<char> out(1 << 19, 0);
    cactus_reset();
    cactus_set_audio(lang_.c_str(), nullptr, 0);
    double t0 = now_ms();
    int rc = cactus_transcribe(f32.data(), static_cast<int>(f32.size()), lang_.c_str(), nullptr, 0,
                               out.data(), static_cast<int>(out.size()));
    r.ms = now_ms() - t0;
    if (rc < 0) {
        r.error = engine_error();
        return r;
    }
    out.back() = '\0';
    r.raw = out.data();
    r.data = json::parse(r.raw, nullptr, false);
    if (r.data.is_discarded()) {
        r.error = "unparseable transcript JSON";
        return r;
    }
    r.ok = true;
    return r;
}

NeedleEngine::Reply NeedleEngine::complete(const std::string& text) {
    std::lock_guard<std::mutex> lk(mu_);
    Reply r;
    if (!loaded_) {
        r.error = "engine not loaded";
        return r;
    }
    std::vector<char> out(1 << 19, 0);
    cactus_reset();
    double t0 = now_ms();
    int rc = cactus_complete(text.c_str(), nullptr, 0, max_tokens_, out.data(),
                             static_cast<int>(out.size()));
    r.ms = now_ms() - t0;
    if (rc < 0) {
        r.error = engine_error();
        return r;
    }
    out.back() = '\0';
    r.raw = out.data();
    r.data = json::parse(r.raw, nullptr, false);
    if (r.data.is_discarded()) {
        r.error = "unparseable planner JSON";
        return r;
    }
    r.ok = true;
    return r;
}

NeedleAgent::~NeedleAgent() {
    if (pf_thread_.joinable()) pf_thread_.join();
}

bool NeedleAgent::init(std::string& err) {
    double t0 = now_ms();
    if (!engine_.load(cfg_, err)) return false;
    klog("NEEDLE load ms=%.0f models=%d", now_ms() - t0, engine_.models());
    return true;
}

void NeedleAgent::prefetch_on_speech() {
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
        bool fresh = !screen_.cache_valid() || screen_.cache_age_ms() > 4000;
        screen_.index(ui_.overlay_rect(), fresh, masks);
        std::lock_guard<std::mutex> lk(pf_mu_);
        pf_done_ = true;
    });
}

const ScreenIndex& NeedleAgent::acquire_screen() {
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
    return idx;
}

void NeedleAgent::finish(const std::string& reply, const char* mode, double t0) {
    ui_.set_reply(reply);
    ui_.set_phase(Phase::Listening, "");
    klog("REPLY %s", reply.c_str());
    double total_ms = now_ms() - t0;
    klog("AGENT done mode=%s total_ms=%.0f", mode, total_ms);
    session_.event("reply", {{"mode", mode}, {"text", reply}, {"total_ms", total_ms}});
    {
        std::lock_guard<std::mutex> lk(pf_mu_);
        task_active_ = false;
    }
}

void NeedleAgent::refuse(const std::string& reason, const std::string& reply, const char* mode, double t0) {
    klog("NEEDLE refuse reason=%s", reason.c_str());
    session_.event("refusal", {{"reason", reason}, {"reply", reply}});
    finish(reply, mode, t0);
}

void NeedleAgent::run_audio(const std::vector<int16_t>& pcm) {
    double t0 = now_ms();
    double audio_ms = pcm.size() * 1000.0 / kSampleRate;
    klog("AGENT start mode=audio audio_ms=%.0f", audio_ms);
    session_.event("utterance", {{"mode", "audio"}, {"audio_ms", audio_ms}});
    ui_.set_phase(Phase::Thinking, "understanding…");

    NeedleEngine::Reply stt = engine_.transcribe(pcm);
    std::string transcript;
    if (stt.ok && stt.data.is_object()) transcript = trim(stt.data.value("text", ""));
    if (cfg_.debug && stt.ok) klog("NEEDLE raw stt %s", stt.raw.c_str());
    klog("NEEDLE stt ms=%.0f chars=%zu%s%s", stt.ms, transcript.size(), stt.ok ? "" : " error=",
         stt.ok ? "" : stt.error.c_str());
    session_.event("stt", {{"ms", stt.ms}, {"text", transcript}, {"ok", stt.ok}, {"error", stt.error}});

    const ScreenIndex& idx = acquire_screen();
    if (!stt.ok) {
        refuse("error", "Needle error.", "audio", t0);
        return;
    }
    klog("STT ms=%.0f text=%s", stt.ms, transcript.c_str());
    if (transcript.empty()) {
        refuse("empty_text", "Didn't catch that.", "audio", t0);
        return;
    }
    run_plan(transcript, idx, "audio", t0);
}

void NeedleAgent::run_text(const std::string& task) {
    double t0 = now_ms();
    klog("AGENT start mode=text");
    session_.event("task", {{"mode", "text"}, {"text", task}});
    const ScreenIndex& idx = acquire_screen();
    run_plan(task, idx, "text", t0);
}

struct NeedleAgent::ResolvedCall {
    std::string name;
    json args;
    std::string kind;
    std::string value;
    double x = 0;
    double y = 0;
    std::string button = "left";
    int clicks = 1;
    Annotation anno;
    std::string shape;
    std::string detail;
    std::string confirm;
    std::string tool_result;
};

struct NeedleAgent::ResolveResult {
    bool ok = false;
    std::vector<ResolvedCall> calls;
    std::string reply;
    std::string log;
};

NeedleAgent::ResolveResult NeedleAgent::resolve_calls(const std::vector<NeedleCall>& calls,
                                                      const std::string& transcript,
                                                      const ScreenIndex& idx) {
    ResolveResult result;
    int sw = screen_.width() > 0 ? screen_.width() : (idx.w > 0 ? idx.w : 1920);
    int sh = screen_.height() > 0 ? screen_.height() : (idx.h > 0 ? idx.h : 1080);
    auto fail = [&](const std::string& reply, const std::string& log) {
        result.ok = false;
        result.reply = reply;
        result.log = log;
        return result;
    };
    auto clamp_xy = [&](double& x, double& y) {
        x = std::clamp(x, 0.0, sw - 1.0);
        y = std::clamp(y, 0.0, sh - 1.0);
    };
    ClickModifiers modifiers = parse_click_modifiers(transcript);

    for (const auto& call : calls) {
        ResolvedCall rc;
        rc.name = call.name;
        rc.args = call.arguments;

        if (call.name == "open_app") {
            std::string target = arg_string(call.arguments, "target");
            if (target.empty()) return fail("Not sure: open app.", "empty_target");
            rc.kind = "open_app";
            rc.value = target;
            rc.detail = "open " + shorten(target, 28);
            rc.confirm = "opened " + shorten(target, 40);
        } else if (call.name == "press_key") {
            std::string combo = arg_string(call.arguments, "combo");
            if (combo.empty()) return fail("Not sure: press key.", "empty_combo");
            std::string err;
            if (!Input::validate_key_combo(combo, err))
                return fail("Not sure: press " + shorten(combo, 30) + ".", "invalid_key:" + err);
            rc.kind = "press_key";
            rc.value = combo;
            rc.detail = "press " + shorten(combo, 28);
            rc.confirm = "pressed " + combo;
            rc.tool_result = "ok: pressed " + combo;
        } else if (call.name == "type_text") {
            if (!call.arguments.is_object() || !call.arguments.contains("text") ||
                !call.arguments["text"].is_string())
                return fail("Not sure: type text.", "empty_text");
            std::string text = call.arguments["text"].get<std::string>();
            if (text.empty()) return fail("Not sure: type text.", "empty_text");
            rc.kind = "type_text";
            rc.value = text;
            rc.detail = "type \"" + shorten(text, 24) + "\"";
            rc.confirm = "typed \"" + shorten(text, 40) + "\"";
            rc.tool_result = "ok: typed " + std::to_string(text.size()) + " chars";
        } else if (call.name == "click") {
            std::string target = arg_string(call.arguments, "target");
            if (target.empty()) return fail("Not sure: click.", "empty_target");
            double x = 0, y = 0;
            std::string label;
            if (parse_needle_coords(target, sw, sh, x, y)) {
                label = target;
                rc.tool_result = "ok: clicked " + std::to_string(static_cast<int>(std::lround(x))) + "," +
                                 std::to_string(static_cast<int>(std::lround(y)));
                rc.detail = "click " + shorten(target, 28);
            } else {
                TextMatch m = Screen::find_text(idx, target);
                if (!m.found) return fail(needle_unresolved_reply(target), "not_found:" + target);
                x = m.x;
                y = m.y;
                label = "\"" + shorten(m.text, 40) + "\"";
                rc.tool_result = "ok: clicked \"" + m.text + "\" at " + std::to_string(m.x) + "," +
                                 std::to_string(m.y);
                rc.detail = "click \"" + shorten(m.text, 26) + "\"";
            }
            rc.kind = "click";
            rc.x = x;
            rc.y = y;
            rc.button = modifiers.button;
            rc.clicks = modifiers.clicks;
            std::string verb = "clicked ";
            if (modifiers.clicks == 2 && modifiers.button == "left") verb = "double-clicked ";
            else if (modifiers.button == "right") verb = "right-clicked ";
            else if (modifiers.button == "middle") verb = "middle-clicked ";
            rc.confirm = verb + label;
        } else if (call.name == "annotate") {
            std::string shape = lower(arg_string(call.arguments, "shape"));
            std::string target = arg_string(call.arguments, "text");
            if (shape.empty() || target.empty())
                return fail("Not sure: annotate.", "empty_annotation");
            Annotation a;
            a.created_ms = now_ms();
            if (shape == "note" || shape == "write") {
                std::string text = target;
                if (text.size() > 120) text = text.substr(0, 119) + "…";
                a.kind = AnnoKind::Text;
                a.x = sw / 2.0;
                a.y = 104;
                a.label = text;
                layout_annotation(a, sw, sh);
                rc.kind = "annotate";
                rc.shape = shape;
                rc.anno = std::move(a);
                rc.detail = "write \"" + shorten(text, 26) + "\"";
                rc.confirm = "wrote \"" + shorten(text, 40) + "\" on screen";
                rc.tool_result = "ok: wrote \"" + text + "\" on screen at " + std::to_string(sw / 2) +
                                 ",104";
            } else if (shape == "point") {
                double x = 0, y = 0;
                std::string label;
                if (parse_needle_coords(target, sw, sh, x, y)) {
                    label = target;
                    rc.tool_result = "ok: pointed at " + target;
                } else {
                    TextMatch m = Screen::find_text(idx, target);
                    if (!m.found) return fail(needle_unresolved_reply(target), "not_found:" + target);
                    x = m.x;
                    y = m.y;
                    a.target_w = m.w;
                    a.target_h = m.h;
                    label = "\"" + shorten(m.text, 40) + "\"";
                    rc.tool_result = "ok: pointed at \"" + m.text + "\" at " + std::to_string(m.x) + "," +
                                     std::to_string(m.y);
                }
                clamp_xy(x, y);
                a.kind = AnnoKind::Point;
                a.x = x;
                a.y = y;
                layout_annotation(a, sw, sh);
                rc.kind = "annotate";
                rc.shape = shape;
                rc.anno = std::move(a);
                rc.detail = "point " + shorten(label, 26);
                rc.confirm = "pointed at " + label;
            } else if (shape == "circle" || shape == "box" || shape == "rect" || shape == "arrow" ||
                       shape == "line") {
                TextMatch m = Screen::find_text(idx, target);
                if (!m.found) return fail(needle_unresolved_reply(target), "not_found:" + target);
                std::string label = "\"" + shorten(m.text, 40) + "\"";
                if (shape == "circle" || shape == "box" || shape == "rect") {
                    a.kind = shape == "circle" ? AnnoKind::Circle : AnnoKind::Rect;
                    const double pad = 8.0;
                    a.x = m.x - m.w / 2.0 - pad;
                    a.y = m.y - m.h / 2.0 - pad;
                    a.x2 = m.x + m.w / 2.0 + pad;
                    a.y2 = m.y + m.h / 2.0 + pad;
                    if (std::abs(a.x2 - a.x) < 4 || std::abs(a.y2 - a.y) < 4)
                        return fail("Not sure: " + shape + " " + shorten(target, 30) + ".", "box_too_small");
                    rc.confirm = "drew " + (shape == "circle" ? std::string("a circle") : std::string("a box")) +
                                 " around " + label;
                } else {
                    a.kind = shape == "arrow" ? AnnoKind::Arrow : AnnoKind::Line;
                    a.x = m.x - 120.0;
                    a.y = m.y;
                    a.x2 = m.x;
                    a.y2 = m.y;
                    rc.confirm = "drew " + shape + " to " + label;
                }
                clamp_xy(a.x, a.y);
                clamp_xy(a.x2, a.y2);
                layout_annotation(a, sw, sh);
                rc.kind = "annotate";
                rc.shape = shape;
                rc.anno = std::move(a);
                rc.detail = shape + " " + shorten(label, 24);
                rc.tool_result = "ok: drew " + shape + " on \"" + m.text + "\"";
            } else {
                return fail("Not sure: annotate " + shorten(target, 30) + ".", "unknown_shape:" + shape);
            }
        } else {
            return fail("Needle error.", "unknown_tool:" + call.name);
        }
        result.calls.push_back(std::move(rc));
    }
    result.ok = true;
    return result;
}

bool NeedleAgent::execute_calls(const std::vector<ResolvedCall>& calls, std::string& reply) {
    std::vector<std::string> confirmations;
    auto fail_after = [&](const std::string& failure) {
        if (confirmations.empty()) reply = failure;
        else reply = compose_confirmations(confirmations) + " " + failure;
        return false;
    };
    for (const auto& c : calls) {
        std::string brief = c.args.dump();
        if (brief.size() > 160) brief.resize(160);
        klog("TOOL %s %s", c.name.c_str(), brief.c_str());
        ui_.set_phase(Phase::Acting, c.detail);
        double t0 = now_ms();
        std::string result;
        if (c.kind == "open_app") {
            result = launch_app_target(c.value);
            screen_.invalidate();
            if (result.rfind("error:", 0) == 0) {
                klog("TOOL_RESULT %s ms=%.0f %s", c.name.c_str(), now_ms() - t0,
                     result.substr(0, 180).c_str());
                return fail_after("Couldn't open '" + shorten(c.value, 40) + "'.");
            }
            confirmations.push_back(c.confirm);
        } else if (c.kind == "press_key") {
            std::string err = input_.key(c.value);
            screen_.invalidate();
            if (!err.empty()) {
                result = "error: " + err;
                klog("TOOL_RESULT %s ms=%.0f %s", c.name.c_str(), now_ms() - t0, result.c_str());
                return fail_after("Couldn't press " + shorten(c.value, 40) + ".");
            }
            result = c.tool_result;
            confirmations.push_back(c.confirm);
        } else if (c.kind == "type_text") {
            input_.type_text(c.value);
            screen_.invalidate();
            result = c.tool_result;
            confirmations.push_back(c.confirm);
        } else if (c.kind == "click") {
            input_.click(static_cast<int>(std::lround(c.x)), static_cast<int>(std::lround(c.y)), c.button,
                         c.clicks);
            screen_.invalidate();
            result = c.tool_result;
            confirmations.push_back(c.confirm);
        } else if (c.kind == "annotate") {
            ui_.add_annotation(c.anno);
            result = c.tool_result;
            confirmations.push_back(c.confirm);
        }
        double tool_ms = now_ms() - t0;
        std::string shown = result.size() > 180 ? result.substr(0, 180) + "…" : result;
        klog("TOOL_RESULT %s ms=%.0f %s", c.name.c_str(), tool_ms, shown.c_str());
        session_.event("tool", {{"name", c.name},
                                {"args", c.args},
                                {"ms", tool_ms},
                                {"result", result}});
    }
    reply = compose_confirmations(confirmations);
    return true;
}

void NeedleAgent::run_plan(const std::string& transcript, const ScreenIndex& idx, const char* mode, double t0) {
    std::string normalized = normalize_needle_transcript(transcript);
    klog("NEEDLE transcript text=%s", normalized.c_str());
    session_.event("normalized", {{"text", normalized}});
    if (normalized.empty()) {
        refuse("empty_text", "Didn't catch that.", mode, t0);
        return;
    }
    ui_.set_phase(Phase::Thinking, "understanding…");
    NeedleEngine::Reply plan = engine_.complete(normalized);
    if (!plan.ok) {
        klog("NEEDLE plan ms=%.0f error=%s", plan.ms, plan.error.c_str());
        session_.event("plan_error", {{"ms", plan.ms}, {"error", plan.error}});
        refuse("error", "Needle error.", mode, t0);
        return;
    }
    if (cfg_.debug) klog("NEEDLE raw plan %s", plan.raw.c_str());
    NeedleDecision decision = decide_needle_plan(normalized, plan.data, cfg_.conf);
    klog("NEEDLE plan ms=%.0f conf=%.4f calls=%zu%s", plan.ms, decision.confidence, decision.calls.size(),
         decision.triggered ? " triggered" : "");
    json logged_calls = json::array();
    for (const auto& call : decision.calls)
        logged_calls.push_back({{"name", call.name}, {"arguments", call.arguments}});
    session_.event("plan", {{"ms", plan.ms},
                            {"confidence", decision.confidence},
                            {"triggered", decision.triggered},
                            {"transcript", normalized},
                            {"calls", std::move(logged_calls)},
                            {"refusal_reason", decision.refusal_reason},
                            {"raw", plan.data}});
    if (!decision.refusal_reason.empty()) {
        refuse(decision.refusal_reason, decision.refusal_reply, mode, t0);
        return;
    }

    double resolve_t0 = now_ms();
    ResolveResult resolved = resolve_calls(decision.calls, normalized, idx);
    double resolve_ms = now_ms() - resolve_t0;
    klog("NEEDLE resolve ms=%.0f ok=%d", resolve_ms, resolved.ok ? 1 : 0);
    session_.event("resolve", {{"ms", resolve_ms},
                               {"ok", resolved.ok},
                               {"reply", resolved.reply},
                               {"detail", resolved.log}});
    if (!resolved.ok) {
        klog("NEEDLE resolve error=%s", resolved.log.c_str());
        refuse("unresolved", resolved.reply, mode, t0);
        return;
    }

    double exec_t0 = now_ms();
    std::string reply;
    bool ok = execute_calls(resolved.calls, reply);
    double exec_ms = now_ms() - exec_t0;
    klog("NEEDLE exec ms=%.0f calls=%zu", exec_ms, resolved.calls.size());
    session_.event("exec", {{"ms", exec_ms}, {"calls", resolved.calls.size()}, {"ok", ok}});
    finish(reply, mode, t0);
}

int run_needle_plan_cli(const NeedleConfig& cfg, const std::string& text) {
    NeedleEngine engine;
    std::string err;
    if (!engine.load(cfg, err)) {
        fprintf(stderr, "needle: %s\n", err.c_str());
        return 1;
    }
    std::string normalized = normalize_needle_transcript(text);
    NeedleEngine::Reply r = engine.complete(normalized);
    if (!r.ok) {
        fprintf(stderr, "needle plan: %s\n", r.error.c_str());
        return 1;
    }
    fprintf(stderr, "NEEDLE plan ms=%.0f text=%s\n", r.ms, normalized.c_str());
    printf("%s\n", r.raw.c_str());
    return 0;
}

int run_needle_stt_cli(const NeedleConfig& cfg, const std::string& wav_path) {
    std::vector<int16_t> pcm;
    std::string err;
    if (!decode_wav_16k(wav_path, pcm, err)) {
        fprintf(stderr, "needle stt: %s\n", err.c_str());
        return 1;
    }
    NeedleEngine engine;
    if (!engine.load(cfg, err)) {
        fprintf(stderr, "needle: %s\n", err.c_str());
        return 1;
    }
    NeedleEngine::Reply r = engine.transcribe(pcm);
    if (!r.ok) {
        fprintf(stderr, "needle stt: %s\n", r.error.c_str());
        return 1;
    }
    fprintf(stderr, "NEEDLE stt ms=%.0f\n", r.ms);
    printf("%s\n", r.raw.c_str());
    return 0;
}

int run_needle_bench_cli(const NeedleConfig& cfg, const std::string& wav_path) {
    double load_t0 = now_ms();
    NeedleEngine engine;
    std::string err;
    if (!engine.load(cfg, err)) {
        fprintf(stderr, "needle: %s\n", err.c_str());
        return 1;
    }
    double load_ms = now_ms() - load_t0;

    std::vector<int16_t> pcm;
    if (!wav_path.empty() && !decode_wav_16k(wav_path, pcm, err)) {
        fprintf(stderr, "needle bench: %s\n", err.c_str());
        return 1;
    }
    int n = 20;
    if (const char* v = std::getenv("VOX_NEEDLE_BENCH_N"); v && atoi(v) > 0) n = atoi(v);
    std::vector<double> stt_ms, plan_ms, audio_ms;
    for (int i = 0; i < n; ++i) {
        if (pcm.empty()) {
            NeedleEngine::Reply r = engine.complete("click ALPHA");
            if (!r.ok) {
                fprintf(stderr, "needle bench plan: %s\n", r.error.c_str());
                return 1;
            }
            plan_ms.push_back(r.ms);
            continue;
        }
        NeedleEngine::Reply stt = engine.transcribe(pcm);
        if (!stt.ok) {
            fprintf(stderr, "needle bench stt: %s\n", stt.error.c_str());
            return 1;
        }
        std::string transcript = normalize_needle_transcript(stt.data.value("text", ""));
        NeedleEngine::Reply plan = engine.complete(transcript.empty() ? "click ALPHA" : transcript);
        if (!plan.ok) {
            fprintf(stderr, "needle bench plan: %s\n", plan.error.c_str());
            return 1;
        }
        stt_ms.push_back(stt.ms);
        plan_ms.push_back(plan.ms);
        audio_ms.push_back(stt.ms + plan.ms);
    }
    std::vector<double> load_vec{load_ms};
    printf("stage        p50      p95      n\n");
    print_bench_row("load", load_vec);
    print_bench_row("stt", stt_ms);
    print_bench_row("plan", plan_ms);
    print_bench_row("audio->call", audio_ms);
    return 0;
}
