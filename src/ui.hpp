#pragma once

#include <cstdint>
#include <mutex>
#include <string>

enum class Phase { Listening, Loading, Hearing, Thinking, Acting };

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
};

class UiModel {
public:
    struct Snapshot {
        Phase phase = Phase::Listening;
        std::string detail;
        std::string reply = "Say a task…";
        uint64_t seq = 0;
    };

    void set_phase(Phase p, std::string detail = {}) {
        std::lock_guard<std::mutex> lk(mu_);
        phase_ = p;
        detail_ = std::move(detail);
        ++seq_;
    }

    void set_reply(std::string reply) {
        std::lock_guard<std::mutex> lk(mu_);
        reply_ = std::move(reply);
        ++seq_;
    }

    void set_screen(int w, int h) {
        std::lock_guard<std::mutex> lk(mu_);
        screen_w_ = w;
        screen_h_ = h;
    }

    void set_overlay_rect(Rect r) {
        std::lock_guard<std::mutex> lk(mu_);
        rect_ = r;
    }

    Rect overlay_rect() {
        std::lock_guard<std::mutex> lk(mu_);
        return rect_;
    }

    Snapshot snapshot() {
        std::lock_guard<std::mutex> lk(mu_);
        return {phase_, detail_, reply_, seq_};
    }

    void request_quit() {
        std::lock_guard<std::mutex> lk(mu_);
        quit_ = true;
    }

    bool quit_requested() {
        std::lock_guard<std::mutex> lk(mu_);
        return quit_;
    }

private:
    std::mutex mu_;
    Phase phase_ = Phase::Listening;
    std::string detail_;
    std::string reply_ = "Say a task…";
    uint64_t seq_ = 0;
    int screen_w_ = 0, screen_h_ = 0;
    Rect rect_;
    bool quit_ = false;
};
