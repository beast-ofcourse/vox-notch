#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <vector>

using json = nlohmann::json;

struct NeedleCall {
    std::string name;
    json arguments;
};

struct NeedleDecision {
    std::vector<NeedleCall> calls;
    std::string refusal_reason;
    std::string refusal_reply;
    double confidence = 0.0;
    bool triggered = false;
    bool engine_error = false;
};

struct ClickModifiers {
    std::string button = "left";
    int clicks = 1;
};

const char* needle_tools_json();

std::string normalize_needle_transcript(const std::string& transcript);
bool needle_triggers_match(const std::string& text);
NeedleDecision decide_needle_plan(const std::string& normalized_transcript, const json& response,
                                  double confidence_threshold);
std::string describe_needle_call(const NeedleCall& call);
ClickModifiers parse_click_modifiers(const std::string& transcript);
bool parse_needle_coords(const std::string& text, int screen_w, int screen_h, double& x, double& y);
std::string needle_unresolved_reply(const std::string& target);
