#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <gio/gio.h>

#include "ui.hpp"

struct Shot {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
};

struct OcrWord {
    std::string text;
    int x = 0, y = 0, w = 0, h = 0;
};

struct OcrLine {
    std::string text;
    int x = 0, y = 0, w = 0, h = 0;
    std::vector<OcrWord> parts;
};

struct ScreenIndex {
    int w = 0, h = 0;
    std::vector<OcrLine> lines;
    long ms = 0;
};

struct TextMatch {
    bool found = false;
    int x = 0, y = 0, w = 0, h = 0;
    std::string text;
};

// Screen capture through KWin's org.kde.KWin.ScreenShot2 D-Bus API (raw RGBA,
// logical pixels ~15-25 ms) plus on-demand OCR through tesseract.
class Screen {
public:
    ~Screen();
    bool init(std::string& err);
    bool capture(Shot& out, bool include_cursor = false);
    const ScreenIndex& index(const Rect& mask, bool fresh = false,
                             const std::vector<Rect>& extra_masks = {});
    void invalidate() { cache_valid_ = false; }
    bool cache_valid() const { return cache_valid_; }
    long cache_age_ms() const;
    static TextMatch find_text(const ScreenIndex& idx, const std::string& query);
    static std::string format_lines(const ScreenIndex& idx, size_t max_chars = 3600);
    int width() const { return width_; }
    int height() const { return height_; }

private:
    bool save_png(const Shot& shot, const Rect& mask, const std::vector<Rect>& extra_masks,
                  const std::string& path);
    GDBusConnection* conn_ = nullptr;
    int width_ = 0, height_ = 0;
    ScreenIndex cache_;
    bool cache_valid_ = false;
    double indexed_at_ms_ = 0;
};
