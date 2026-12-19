#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "annotation.hpp"

enum class Phase { Listening, Loading, Hearing, Thinking, Acting };

class UiModel {
public:
    struct Snapshot {
        Phase phase = Phase::Listening;
        std::string detail;
        std::string reply = "Say a task…";
        uint64_t seq = 0;
        uint64_t anno_seq = 0;
        std::vector<Annotation> annotations;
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

    void add_annotation(Annotation a) {
        std::lock_guard<std::mutex> lk(mu_);
        annotations_.push_back(std::move(a));
        ++anno_seq_;
    }

    void clear_annotations() {
        std::lock_guard<std::mutex> lk(mu_);
        if (annotations_.empty()) return;
        annotations_.clear();
        ++anno_seq_;
    }

    // Regions of the screen covered by overlay text, excluded from OCR.
    std::vector<Rect> annotation_masks() {
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<Rect> out;
        out.reserve(annotations_.size());
        for (const auto& a : annotations_) {
            if (a.label.empty() || a.label_rect.w <= 0 || a.label_rect.h <= 0) continue;
            const int pad = 3;
            out.push_back({a.label_rect.x - pad, a.label_rect.y - pad, a.label_rect.w + 2 * pad,
                           a.label_rect.h + 2 * pad});
        }
        return out;
    }

    Snapshot snapshot() {
        std::lock_guard<std::mutex> lk(mu_);
        return {phase_, detail_, reply_, seq_, anno_seq_, annotations_};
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
    uint64_t anno_seq_ = 0;
    int screen_w_ = 0, screen_h_ = 0;
    Rect rect_;
    std::vector<Annotation> annotations_;
    bool quit_ = false;
};
