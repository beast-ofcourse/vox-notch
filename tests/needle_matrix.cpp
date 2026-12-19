#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_set>
#include <vector>

#include "config.hpp"
#include "needle.hpp"
#include "needle_plan.hpp"

struct Expected {
    std::string transcript;
    std::vector<std::pair<std::string, std::string>> calls;
};

static std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

static std::string norm_label(const std::string& s) {
    static const std::unordered_set<std::string> filler = {
        "the", "a", "an", "button", "buttons", "link", "links", "label", "labels", "text",
        "that", "says", "saying", "called", "named", "on", "in", "at", "of", "to", "please",
        "click", "it", "this", "with", "word", "words", "option", "tab", "field", "box"};
    std::vector<std::string> toks;
    std::string cur;
    for (unsigned char c : s) {
        if (std::isalnum(c)) {
            cur.push_back(static_cast<char>(std::tolower(c)));
        } else if (!cur.empty()) {
            toks.push_back(cur);
            cur.clear();
        }
    }
    if (!cur.empty()) toks.push_back(cur);
    std::vector<std::string> out;
    for (const auto& t : toks)
        if (!filler.count(t)) out.push_back(t);
    if (out.empty()) out = toks;
    std::string joined;
    for (size_t i = 0; i < out.size(); ++i) {
        if (i) joined += ' ';
        joined += out[i];
    }
    return joined;
}

static std::vector<std::pair<std::string, std::string>> normalized_calls(const NeedleCall& c) {
    auto arg = [&](const char* key) {
        if (!c.arguments.is_object() || !c.arguments.contains(key) ||
            !c.arguments[key].is_string())
            return std::string();
        return c.arguments[key].get<std::string>();
    };
    if (c.name == "click") return {{"click", norm_label(arg("target"))}};
    if (c.name == "open_app") return {{"open_app", norm_label(arg("target"))}};
    if (c.name == "press_key") return {{"press_key", lower(arg("combo"))}};
    if (c.name == "type_text") return {{"type_text", lower(arg("text"))}};
    if (c.name == "annotate") {
        std::string shape = lower(arg("shape"));
        if (shape == "write") shape = "note";
        std::string text = arg("text");
        bool coords = std::all_of(text.begin(), text.end(), [](unsigned char ch) {
            return std::isdigit(ch) || ch == ',' || ch == ' ';
        });
        return {{"annotate", shape + ":" + (coords ? text : norm_label(text))}};
    }
    return {{c.name, ""}};
}

static std::vector<std::pair<std::string, std::string>> expected_entries(const Expected& e) {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& [tool, arg] : e.calls) {
        if (tool == "annotate") {
            size_t colon = arg.find(':');
            std::string shape = arg.substr(0, colon);
            std::string text = arg.substr(colon + 1);
            out.push_back({"annotate", shape + ":" + text});
        } else {
            out.push_back({tool, arg});
        }
    }
    return out;
}

int main() {
    Config cfg = Config::from_env();
    NeedleEngine engine;
    std::string err;
    if (!engine.load(cfg.needle, err)) {
        fprintf(stderr, "needle-matrix: %s\n", err.c_str());
        return 1;
    }

    const std::vector<Expected> cases = {
        {"click on Submit", {{"click", "submit"}}},
        {"click ALPHA", {{"click", "alpha"}}},
        {"click the BETA button", {{"click", "beta"}}},
        {"double click GAMMA", {{"click", "gamma"}}},
        {"right click ALPHA", {{"click", "alpha"}}},
        {"type hello world", {{"type_text", "hello world"}}},
        {"type 5+5 and press Return", {{"type_text", "5+5"}, {"press_key", "return"}}},
        {"press ctrl+s", {{"press_key", "ctrl+s"}}},
        {"press Escape", {{"press_key", "escape"}}},
        {"open the calculator", {{"open_app", "calculator"}}},
        {"open the terminal", {{"open_app", "terminal"}}},
        {"open Firefox", {{"open_app", "firefox"}}},
        {"point at ALPHA", {{"annotate", "point:alpha"}}},
        {"point at the Submit button", {{"annotate", "point:submit"}}},
        {"circle the Submit button", {{"annotate", "circle:submit"}}},
        {"draw a box around ALPHA", {{"annotate", "box:alpha"}}},
        {"draw an arrow to BETA", {{"annotate", "arrow:beta"}}},
        {"write HELLO on screen", {{"annotate", "note:hello"}}},
        {"show a note saying done", {{"annotate", "note:done"}}},
        {"click ALPHA then click BETA", {{"click", "alpha"}, {"click", "beta"}}},
        {"open calculator and type 2+2", {{"open_app", "calculator"}, {"type_text", "2+2"}}},
        {"click Submit and press Return", {{"click", "submit"}, {"press_key", "return"}}},
        {"what is the capital of France?", {}},
        {"what time is it?", {}},
        {"click the second one", {}},
        {"scroll down", {}},
        {"close this window", {}},
        {"find the cheapest flight", {}},
        {"type the answer", {}},
        {"point at 500,300", {{"annotate", "point:500,300"}}},
    };

    int passed = 0;
    std::vector<double> times;
    times.reserve(cases.size());
    for (size_t i = 0; i < cases.size(); ++i) {
        const Expected& e = cases[i];
        std::string normalized = normalize_needle_transcript(e.transcript);
        NeedleEngine::Reply r = engine.complete(normalized);
        if (!r.ok) {
            printf("[FAIL] %2zu %-34s error=%s\n", i + 1, e.transcript.c_str(), r.error.c_str());
            continue;
        }
        NeedleDecision d = decide_needle_plan(normalized, r.data, cfg.needle.conf);
        bool ok = false;
        std::string detail;
        if (e.calls.empty()) {
            ok = !d.refusal_reason.empty() && d.calls.empty();
            detail = ok ? ("refused:" + d.refusal_reason) : "expected refusal";
        } else if (d.refusal_reason.empty()) {
            std::vector<std::pair<std::string, std::string>> got;
            for (const auto& call : d.calls) got.push_back(normalized_calls(call).front());
            ok = got == expected_entries(e);
            detail = ok ? "ok" : "wrong calls";
        } else {
            detail = "refused:" + d.refusal_reason;
        }
        times.push_back(r.ms);
        if (ok) ++passed;
        printf("[%s] %2zu %6.1fms conf=%.4f %s", ok ? "PASS" : "FAIL", i + 1, r.ms, d.confidence,
               e.transcript.c_str());
        if (!ok) printf("  (%s)", detail.c_str());
        printf("\n");
    }

    std::sort(times.begin(), times.end());
    auto pct = [&](double p) {
        if (times.empty()) return 0.0;
        size_t idx = static_cast<size_t>(std::ceil(p / 100.0 * times.size()));
        if (idx == 0) idx = 1;
        if (idx > times.size()) idx = times.size();
        return times[idx - 1];
    };
    printf("\nplanner matrix: %d/%zu passed  p50=%.1fms p95=%.1fms\n", passed, cases.size(),
           pct(50.0), pct(95.0));
    return passed == static_cast<int>(cases.size()) ? 0 : 1;
}
