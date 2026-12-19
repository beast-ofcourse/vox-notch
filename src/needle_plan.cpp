#include "needle_plan.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <regex>

#include "util.hpp"

namespace {

const char kToolsJson[] = R"JSON([
  {
    "name": "open_app",
    "description": "Open an application, file or website such as calculator, terminal, files, browser, settings, or a named app or URL.",
    "triggers": [
      "(?:^|[\\s\\S]*\\b(?:please|and|then|can you|could you)\\s+)(?:open|launch|start)\\b"
    ],
    "parameters": {
      "type": "object",
      "properties": {
        "target": {
          "type": "string",
          "description": "the application name or URL after 'open'"
        }
      },
      "required": ["target"]
    }
  },
  {
    "name": "press_key",
    "description": "Press a keyboard key or shortcut in the focused window, such as Return, Escape, Tab, Page_Down, ctrl+s, alt+Tab or alt+F4.",
    "triggers": [
      "\\b(press|hit)\\s+(?:ctrl|alt|shift|super|meta|esc|escape|tab|enter|return|space|backspace|delete|home|end|page|up|down|left|right|f(?:[1-9]|1[0-2])|[a-z])\\b"
    ],
    "parameters": {
      "type": "object",
      "properties": {
        "combo": {
          "type": "string",
          "description": "the key or chord after 'press', for example Return, ctrl+s or alt+F4"
        }
      },
      "required": ["combo"]
    }
  },
  {
    "name": "type_text",
    "description": "Type literal text into the focused text field, such as hello world or 2+2.",
    "triggers": [
      "\\btype\\b(?!\\s+(?:the\\s+)?answer\\b)"
    ],
    "parameters": {
      "type": "object",
      "properties": {
        "text": {
          "type": "string",
          "description": "the exact text after 'type'"
        }
      },
      "required": ["text"]
    }
  },
  {
    "name": "click",
    "description": "Click visible on-screen text such as a button, link or menu item, or click screen coordinates written as x,y in pixels.",
    "triggers": [
      "\\b(click|tap)\\b(?!\\s+(?:the\\s+)?(?:first|second|third|fourth|fifth|last|next|previous|one|it|that|this)\\b)"
    ],
    "parameters": {
      "type": "object",
      "properties": {
        "target": {
          "type": "string",
          "description": "the visible label to click, or screen coordinates written as x,y in pixels"
        }
      },
      "required": ["target"]
    }
  },
  {
    "name": "annotate",
    "description": "Show an on-screen annotation: point at visible text, draw a circle, box, arrow or line on it, or write a text note on screen. Point and note do not click or type.",
    "triggers": [
      "\\b(point|circle|box|arrow|line|note|write|draw|highlight|underline)\\b",
      "\\bon(?: the)? screen\\b"
    ],
    "parameters": {
      "type": "object",
      "properties": {
        "shape": {
          "type": "string",
          "enum": ["point", "circle", "box", "arrow", "line", "note", "write"]
        },
        "text": {
          "type": "string",
          "description": "the visible label to annotate, the note text after 'write ... on screen', or coordinates written as x,y in pixels"
        }
      },
      "required": ["shape", "text"]
    }
  }
])JSON";

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

const std::vector<std::regex>& trigger_regexes() {
    static const std::vector<std::regex> regs = [] {
        std::vector<std::regex> out;
        json tools = json::parse(kToolsJson);
        for (const auto& tool : tools) {
            if (!tool.contains("triggers") || !tool["triggers"].is_array()) continue;
            for (const auto& pattern : tool["triggers"]) {
                if (pattern.is_string())
                    out.emplace_back(pattern.get<std::string>(), std::regex::icase);
            }
        }
        return out;
    }();
    return regs;
}

std::string shorten(std::string s, size_t max_len) {
    if (s.size() <= max_len) return s;
    return s.substr(0, max_len - 1) + "…";
}

json parse_calls(const json& raw) {
    json calls = json::array();
    if (raw.is_null()) return calls;
    if (!raw.is_array()) return nullptr;
    for (const auto& entry : raw) {
        if (!entry.is_object() || !entry.contains("name") || !entry["name"].is_string()) return nullptr;
        json args = entry.value("arguments", json::object());
        if (args.is_string()) {
            json parsed = json::parse(args.get<std::string>(), nullptr, false);
            if (parsed.is_discarded() || !parsed.is_object()) return nullptr;
            args = std::move(parsed);
        }
        if (!args.is_object()) return nullptr;
        calls.push_back({{"name", entry["name"].get<std::string>()}, {"arguments", std::move(args)}});
    }
    return calls;
}

std::vector<NeedleCall> to_calls(const json& calls) {
    std::vector<NeedleCall> out;
    out.reserve(calls.size());
    for (const auto& c : calls)
        out.push_back({c["name"].get<std::string>(), c.value("arguments", json::object())});
    return out;
}

}  // namespace

const char* needle_tools_json() { return kToolsJson; }

std::string normalize_needle_transcript(const std::string& transcript) {
    std::string s = trim(transcript);
    if (s.size() > 1 && s.back() == '.') s = trim(s.substr(0, s.size() - 1));

    static const std::regex type_re(R"(^(\s*(?:please\s+)?type\s+)(.+)$)", std::regex::icase);
    std::smatch m;
    if (!std::regex_match(s, m, type_re)) return s;
    std::string prefix = m[1].str();
    std::string rest = m[2].str();
    if (!rest.empty() && rest.front() == '"') return s;

    static const std::regex into_re(
        R"(\s+into\s+(?:the\s+)?(?:focused\s+)?(?:text\s+field|window|app|field)\b)", std::regex::icase);
    static const std::regex next_re(
        R"((?:\s*,\s*|\s+)(?:and|then)\s+(?:press|click|hit)\b)", std::regex::icase);
    size_t cut = rest.size();
    for (const std::regex* re : {&into_re, &next_re}) {
        std::smatch dm;
        if (std::regex_search(rest, dm, *re))
            cut = std::min(cut, static_cast<size_t>(dm.position()));
    }
    std::string span = trim(rest.substr(0, cut));
    std::string tail = rest.substr(cut);
    if (span.empty()) return s;
    static const std::regex nonliteral(R"((?:the\s+)?answer|it|this|that|one)", std::regex::icase);
    if (std::regex_match(span, nonliteral)) return s;
    return prefix + "\"" + span + "\"" + tail;
}

bool needle_triggers_match(const std::string& text) {
    for (const auto& re : trigger_regexes())
        if (std::regex_search(text, re)) return true;
    return false;
}

std::string describe_needle_call(const NeedleCall& call) {
    const json& a = call.arguments;
    auto str = [&](const char* key) {
        return a.is_object() && a.contains(key) && a[key].is_string() ? a[key].get<std::string>() : "";
    };
    std::string text;
    if (call.name == "open_app") text = "open " + shorten(str("target"), 40);
    else if (call.name == "press_key") text = "press " + shorten(str("combo"), 40);
    else if (call.name == "type_text") text = "type \"" + shorten(str("text"), 40) + "\"";
    else if (call.name == "click") text = "click " + shorten(str("target"), 40);
    else if (call.name == "annotate") {
        std::string shape = lower(str("shape"));
        if (shape == "note" || shape == "write")
            text = "write \"" + shorten(str("text"), 40) + "\"";
        else
            text = (shape.empty() ? std::string("annotate") : shape) + " " + shorten(str("text"), 40);
    } else {
        text = call.name;
    }
    return trim(text);
}

NeedleDecision decide_needle_plan(const std::string& normalized_transcript, const json& response,
                                  double confidence_threshold) {
    NeedleDecision d;
    d.triggered = needle_triggers_match(normalized_transcript);
    if (!response.is_object()) {
        d.engine_error = true;
        d.refusal_reason = "error";
        d.refusal_reply = "Needle error.";
        return d;
    }
    const bool success = response.contains("success") && response["success"].is_boolean()
                             ? response["success"].get<bool>()
                             : false;
    const bool has_error = (response.contains("error_code") && !response["error_code"].is_null()) ||
                           (response.contains("error") && !response["error"].is_null());
    if (!success || has_error) {
        d.engine_error = true;
        d.refusal_reason = "error";
        d.refusal_reply = "Needle error.";
        return d;
    }
    d.confidence = response.contains("confidence") && response["confidence"].is_number()
                       ? response["confidence"].get<double>()
                       : 0.0;

    json calls = parse_calls(response.value("function_calls", json::array()));
    json suppressed = parse_calls(response.value("suppressed_calls", json::array()));
    if (calls.is_null() || suppressed.is_null()) {
        d.engine_error = true;
        d.refusal_reason = "error";
        d.refusal_reply = "Needle error.";
        return d;
    }

    const json& validation = response.contains("validation") && response["validation"].is_object()
                                 ? response["validation"]
                                 : json::object();
    const bool negated = validation.value("negation", false);
    bool ungrounded = validation.contains("ungrounded") && validation["ungrounded"].is_array() &&
                      !validation["ungrounded"].empty();

    if (!calls.empty() && (negated || ungrounded)) {
        d.refusal_reason = "suppressed";
        d.refusal_reply = "Needle can't do that.";
        return d;
    }
    if (!calls.empty()) {
        std::vector<NeedleCall> parsed = to_calls(calls);
        if (!suppressed.empty()) {
            d.refusal_reason = "suppressed";
            d.refusal_reply = "Not sure: " + describe_needle_call(to_calls(suppressed).front()) + ".";
            return d;
        }
        if (!d.triggered && d.confidence < confidence_threshold) {
            d.refusal_reason = "low_conf";
            d.refusal_reply = "Not sure: " + describe_needle_call(parsed.front()) + ".";
            return d;
        }
        d.calls = std::move(parsed);
        return d;
    }

    if (!suppressed.empty()) {
        d.refusal_reason = "suppressed";
        d.refusal_reply = "Not sure: " + describe_needle_call(to_calls(suppressed).front()) + ".";
        return d;
    }
    d.refusal_reason = "empty";
    d.refusal_reply = "Needle can't do that.";
    return d;
}

ClickModifiers parse_click_modifiers(const std::string& transcript) {
    // Typed literals are quoted by normalization; modifiers inside them are text
    // to type, not instructions for a following click.
    std::string spoken;
    bool quoted = false;
    for (char c : transcript) {
        if (c == '"') quoted = !quoted;
        else if (!quoted) spoken.push_back(c);
    }
    static const std::regex double_click(R"(\bdouble[-\s]?click\b)", std::regex::icase);
    static const std::regex right_click(R"(\bright[-\s]?click\b)", std::regex::icase);
    static const std::regex middle_click(R"(\bmiddle[-\s]?click\b)", std::regex::icase);
    ClickModifiers out;
    if (std::regex_search(spoken, double_click)) out.clicks = 2;
    if (std::regex_search(spoken, right_click)) out.button = "right";
    else if (std::regex_search(spoken, middle_click)) out.button = "middle";
    return out;
}

bool parse_needle_coords(const std::string& text, int screen_w, int screen_h, double& x, double& y) {
    static const std::regex coords_re(R"(^\s*(-?\d+(?:\.\d+)?)\s*,\s*(-?\d+(?:\.\d+)?)\s*$)");
    std::smatch m;
    std::string s = trim(text);
    if (!std::regex_match(s, m, coords_re)) return false;
    double xd = std::stod(m[1].str());
    double yd = std::stod(m[2].str());
    if (!std::isfinite(xd) || !std::isfinite(yd)) return false;
    if (xd > 0.0 && yd > 0.0 && xd <= 1.0 && yd <= 1.0 &&
        (xd != std::floor(xd) || yd != std::floor(yd))) {
        xd *= screen_w > 0 ? screen_w : 1920;
        yd *= screen_h > 0 ? screen_h : 1080;
    }
    if (xd < 0.0 || yd < 0.0) return false;
    if (screen_w > 0 && xd >= screen_w) return false;
    if (screen_h > 0 && yd >= screen_h) return false;
    x = xd;
    y = yd;
    return true;
}

std::string needle_unresolved_reply(const std::string& target) {
    return "Couldn't find '" + shorten(target, 60) + "' on screen.";
}
