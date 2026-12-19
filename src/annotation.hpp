#pragma once

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
};

enum class AnnoKind { Point, Circle, Rect, Arrow, Line, Text };

struct Annotation {
    AnnoKind kind = AnnoKind::Point;
    double x = 0, y = 0, x2 = 0, y2 = 0;
    // Size of the text box a point is highlighting; 0,0 means point at x,y.
    double target_w = 0, target_h = 0;
    std::string label;
    Rect label_rect;
    double created_ms = 0;
};

inline Rect anno_bounds(const Annotation& a) {
    if (a.kind == AnnoKind::Point) {
        if (a.target_w > 0 && a.target_h > 0) {
            return {static_cast<int>(std::lround(a.x - a.target_w / 2)),
                    static_cast<int>(std::lround(a.y - a.target_h / 2)),
                    static_cast<int>(std::lround(a.target_w)),
                    static_cast<int>(std::lround(a.target_h))};
        }
        return {static_cast<int>(std::lround(a.x)) - 24, static_cast<int>(std::lround(a.y)) - 24, 48, 48};
    }
    if (a.kind == AnnoKind::Text) return a.label_rect;
    double x0 = std::min(a.x, a.x2), y0 = std::min(a.y, a.y2);
    double x1 = std::max(a.x, a.x2), y1 = std::max(a.y, a.y2);
    return {static_cast<int>(std::lround(x0)), static_cast<int>(std::lround(y0)),
            std::max(1, static_cast<int>(std::lround(x1 - x0))),
            std::max(1, static_cast<int>(std::lround(y1 - y0)))};
}

inline void layout_annotation(Annotation& a, int screen_w, int screen_h) {
    if (a.label.empty()) {
        a.label_rect = {};
        return;
    }
    const int margin = 12;
    const int h = 32;
    int max_w = std::max(48, screen_w - 2 * margin);
    int w = std::clamp(static_cast<int>(std::ceil(a.label.size() * 9.2)) + 28, 48, max_w);
    int max_x = std::max(margin, screen_w - w - margin);
    int max_y = std::max(margin, screen_h - h - margin);

    int x, y;
    if (a.kind == AnnoKind::Text) {
        x = std::clamp(static_cast<int>(std::lround(a.x)) - w / 2, margin, max_x);
        y = std::clamp(static_cast<int>(std::lround(a.y)) - h / 2, margin, max_y);
    } else {
        Rect b = anno_bounds(a);
        int pad = a.kind == AnnoKind::Point ? 20 : (a.kind == AnnoKind::Circle || a.kind == AnnoKind::Rect ? 10 : 0);
        b.y -= pad;
        b.h += 2 * pad;
        int cx = b.x + b.w / 2;
        x = std::clamp(cx - w / 2, margin, max_x);
        y = b.y - margin - h;
        if (y < margin) y = b.y + b.h + margin;
        y = std::clamp(y, margin, max_y);
    }
    a.label_rect = {x, y, w, h};
}
