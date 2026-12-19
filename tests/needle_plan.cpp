#include <cstdio>
#include <string>

#include "needle_plan.hpp"

static int failures = 0;
#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            ++failures;                                                       \
        } else {                                                              \
            printf("ok   %s\n", #cond);                                       \
        }                                                                     \
    } while (0)

static json ok_response(json calls, double conf = 0.9, json extra = json::object()) {
    json r = {{"type", "call"},
              {"success", true},
              {"error", nullptr},
              {"error_code", nullptr},
              {"function_calls", std::move(calls)},
              {"suppressed_calls", json::array()},
              {"confidence", conf}};
    r.update(extra);
    return r;
}

int main() {
    {
        json tools = json::parse(needle_tools_json());
        CHECK(tools.is_array());
        CHECK(tools.size() == 5);
        CHECK(tools[0]["name"] == "open_app");
        CHECK(tools[1]["name"] == "press_key");
        CHECK(tools[2]["name"] == "type_text");
        CHECK(tools[3]["name"] == "click");
        CHECK(tools[4]["name"] == "annotate");
        for (const auto& tool : tools) CHECK(tool.contains("triggers") && tool["triggers"].is_array());
    }

    {
        CHECK(normalize_needle_transcript("Open Calculator.") == "Open Calculator");
        CHECK(normalize_needle_transcript("type hello world") == "type \"hello world\"");
        CHECK(normalize_needle_transcript("Type the low world into the focused window.") ==
              "Type \"the low world\" into the focused window");
        CHECK(normalize_needle_transcript("Type 12*8 and press Return.") ==
              "Type \"12*8\" and press Return");
        CHECK(normalize_needle_transcript("Type open source and press Return") ==
              "Type \"open source\" and press Return");
        CHECK(normalize_needle_transcript("Type hello and click SUBMIT") ==
              "Type \"hello\" and click SUBMIT");
        CHECK(normalize_needle_transcript("type the answer") == "type the answer");
        CHECK(normalize_needle_transcript("type it") == "type it");
        CHECK(normalize_needle_transcript("type \"quoted\"") == "type \"quoted\"");
        CHECK(normalize_needle_transcript("Please type 2+2 into the text field") ==
              "Please type \"2+2\" into the text field");
        CHECK(normalize_needle_transcript("open calculator and type 2+2") ==
              "open calculator and type 2+2");
    }

    {
        CHECK(needle_triggers_match("click ALPHA"));
        CHECK(needle_triggers_match("double click GAMMA"));
        CHECK(needle_triggers_match("type \"hello\""));
        CHECK(needle_triggers_match("Type \"open source\" and press Return"));
        CHECK(needle_triggers_match("click Submit and press Return"));
        CHECK(needle_triggers_match("open the calculator"));
        CHECK(needle_triggers_match("open calculator and type 2+2"));
        CHECK(needle_triggers_match("point at ALPHA"));
        CHECK(needle_triggers_match("write HELLO on screen"));
        CHECK(needle_triggers_match("show a note saying done"));
        CHECK(!needle_triggers_match("what is the capital of France?"));
        CHECK(!needle_triggers_match("find the cheapest flight"));
        CHECK(!needle_triggers_match("type the answer"));
        CHECK(!needle_triggers_match("click the second one"));
        CHECK(!needle_triggers_match("scroll down"));
        CHECK(!needle_triggers_match("close this window"));
    }

    {
        json calls = json::array({{{"name", "click"}, {"arguments", {{"target", "ALPHA"}}}}});
        NeedleDecision d = decide_needle_plan("click ALPHA", ok_response(calls, 0.15), 0.5);
        CHECK(d.refusal_reason.empty());
        CHECK(d.triggered);
        CHECK(d.calls.size() == 1);
        CHECK(d.calls[0].name == "click");
        CHECK(d.calls[0].arguments["target"] == "ALPHA");
    }

    {
        json calls = json::array({{{"name", "open_app"}, {"arguments", {{"target", "calculator"}}}}});
        NeedleDecision d = decide_needle_plan("find the cheapest flight", ok_response(calls, 0.2), 0.5);
        CHECK(d.refusal_reason == "low_conf");
        CHECK(d.calls.empty());
        CHECK(d.refusal_reply == "Not sure: open calculator.");
    }

    {
        json calls = json::array({{{"name", "open_app"}, {"arguments", {{"target", "calculator"}}}}});
        NeedleDecision d = decide_needle_plan("find the cheapest flight", ok_response(calls, 0.5), 0.5);
        CHECK(d.refusal_reason.empty());
        CHECK(d.calls.size() == 1);
    }

    {
        json calls = json::array({{{"name", "click"}, {"arguments", {{"target", "Submit"}}}}});
        json r = ok_response(calls, 0.9, {{"validation", {{"ungrounded", {"click.target"}}, {"negation", false}, {"rules", json::array()}}}});
        NeedleDecision d = decide_needle_plan("click Submit", r, 0.5);
        CHECK(d.refusal_reason == "suppressed");
        CHECK(d.calls.empty());
    }

    {
        json calls = json::array({{{"name", "click"}, {"arguments", {{"target", "Submit"}}}}});
        json r = ok_response(calls, 0.9, {{"validation", {{"ungrounded", json::array()}, {"negation", true}, {"rules", json::array()}}}});
        NeedleDecision d = decide_needle_plan("don't click Submit", r, 0.5);
        CHECK(d.refusal_reason == "suppressed");
        CHECK(d.calls.empty());
    }

    {
        json calls = json::array({{{"name", "annotate"}, {"arguments", {{"shape", "write"}, {"text", "HELLO"}}}}});
        json r = ok_response(calls, 0.43, {{"validation", {{"ungrounded", json::array()}, {"negation", false}, {"rules", {"mentioned option"}}}}});
        NeedleDecision d = decide_needle_plan("write HELLO on screen", r, 0.5);
        CHECK(d.refusal_reason.empty());
        CHECK(d.calls.size() == 1);
    }

    {
        json r = {{"success", true},
                  {"error", nullptr},
                  {"error_code", nullptr},
                  {"function_calls", json::array()},
                  {"suppressed_calls", json::array()},
                  {"confidence", 0.1}};
        NeedleDecision d = decide_needle_plan("what time is it", r, 0.5);
        CHECK(d.refusal_reason == "empty");
        CHECK(d.refusal_reply == "Needle can't do that.");
    }

    {
        json suppressed = json::array({{{"name", "click"}, {"arguments", {{"target", "screen"}}}}});
        json r = {{"success", true},
                  {"error", nullptr},
                  {"error_code", nullptr},
                  {"function_calls", json::array()},
                  {"suppressed_calls", suppressed},
                  {"confidence", 0.05}};
        NeedleDecision d = decide_needle_plan("scroll down", r, 0.5);
        CHECK(d.refusal_reason == "suppressed");
        CHECK(d.refusal_reply == "Not sure: click screen.");
    }

    {
        json r = {{"success", true},
                  {"error", nullptr},
                  {"error_code", nullptr},
                  {"function_calls", json::array()},
                  {"suppressed_calls", json::array()},
                  {"confidence", 0.05}};
        CHECK(decide_needle_plan("what time is it", r, 0.5).refusal_reason == "empty");
    }

    {
        json calls = json::array({{{"name", "click"}, {"arguments", "{\"target\":\"Submit\"}"}}});
        NeedleDecision d = decide_needle_plan("click Submit", ok_response(calls), 0.5);
        CHECK(d.refusal_reason.empty());
        CHECK(d.calls.size() == 1);
        CHECK(d.calls[0].arguments["target"] == "Submit");
    }

    {
        json calls = json::array({{{"name", "click"}, {"arguments", "not json"}}});
        NeedleDecision d = decide_needle_plan("click Submit", ok_response(calls), 0.5);
        CHECK(d.engine_error);
        CHECK(d.refusal_reason == "error");
        CHECK(d.calls.empty());
    }

    {
        json r = ok_response(json::array(), 0.1);
        r["success"] = false;
        r["error_code"] = "E_FAIL";
        NeedleDecision d = decide_needle_plan("click Submit", r, 0.5);
        CHECK(d.engine_error);
        CHECK(d.refusal_reason == "error");
        CHECK(d.refusal_reply == "Needle error.");
    }

    {
        json r = ok_response(json::array(), 0.1);
        r["error"] = "boom";
        CHECK(decide_needle_plan("click Submit", r, 0.5).refusal_reason == "error");
        CHECK(decide_needle_plan("click Submit", json::object(), 0.5).refusal_reason == "error");
        CHECK(decide_needle_plan("click Submit", json("junk"), 0.5).refusal_reason == "error");
    }

    {
        ClickModifiers m = parse_click_modifiers("right click ALPHA");
        CHECK(m.button == "right" && m.clicks == 1);
        m = parse_click_modifiers("double click GAMMA");
        CHECK(m.button == "left" && m.clicks == 2);
        m = parse_click_modifiers("middle click BETA");
        CHECK(m.button == "middle" && m.clicks == 1);
        m = parse_click_modifiers("click ALPHA");
        CHECK(m.button == "left" && m.clicks == 1);
        m = parse_click_modifiers("Type \"right click\" and click ALPHA");
        CHECK(m.button == "left" && m.clicks == 1);
        m = parse_click_modifiers("Type \"double click\" then click ALPHA");
        CHECK(m.button == "left" && m.clicks == 1);
    }

    {
        double x = 0, y = 0;
        CHECK(parse_needle_coords("500, 300", 1920, 1080, x, y));
        CHECK(x == 500 && y == 300);
        CHECK(parse_needle_coords("0.5,0.25", 1920, 1080, x, y));
        CHECK(x == 960 && y == 270);
        CHECK(parse_needle_coords("1,1", 1920, 1080, x, y));
        CHECK(x == 1 && y == 1);
        CHECK(!parse_needle_coords("1920,300", 1920, 1080, x, y));
        CHECK(!parse_needle_coords("-5,300", 1920, 1080, x, y));
        CHECK(!parse_needle_coords("Submit", 1920, 1080, x, y));
        CHECK(parse_needle_coords("0.5,0.5", 0, 0, x, y));
        CHECK(x == 960 && y == 540);
    }

    {
        NeedleCall c{"open_app", {{"target", "calculator"}}};
        CHECK(describe_needle_call(c) == "open calculator");
        c = {"type_text", {{"text", "hello world"}}};
        CHECK(describe_needle_call(c) == "type \"hello world\"");
        c = {"annotate", {{"shape", "write"}, {"text", "HELLO"}}};
        CHECK(describe_needle_call(c) == "write \"HELLO\"");
        c = {"annotate", {{"shape", "circle"}, {"text", "Submit"}}};
        CHECK(describe_needle_call(c) == "circle Submit");
        CHECK(needle_unresolved_reply("Submit") == "Couldn't find 'Submit' on screen.");
    }

    if (failures) {
        fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    printf("NEEDLE LOGIC TESTS PASSED\n");
    return 0;
}
