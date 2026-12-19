#include "screen.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <sys/mman.h>
#include <tuple>
#include <unistd.h>
#include <unordered_set>

#include "proc.hpp"
#include "util.hpp"

namespace {

std::vector<std::string> tokenize(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (unsigned char c : s) {
        if (std::isalnum(c)) {
            cur.push_back(static_cast<char>(std::tolower(c)));
        } else if (!cur.empty()) {
            out.push_back(cur);
            cur.clear();
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::vector<std::string> strip_filler(std::vector<std::string> q) {
    static const std::unordered_set<std::string> filler = {
        "the", "a", "an", "button", "buttons", "link", "links", "label", "labels", "text",
        "that", "says", "saying", "called", "named", "on", "in", "at", "of", "to", "please",
        "click", "it", "this", "with", "word", "words", "option", "tab", "field", "box"};
    std::vector<std::string> out;
    for (auto& t : q) {
        if (!filler.count(t)) out.push_back(std::move(t));
    }
    return out;
}

// 0 = exact token, 1 = substring match on a token of at least 3 chars, -1 = no match.
int token_score(const std::string& q, const std::string& t) {
    if (q == t) return 0;
    if (q.size() >= 3 && t.find(q) != std::string::npos) return 1;
    if (t.size() >= 3 && q.find(t) != std::string::npos) return 1;
    return -1;
}

std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> fields;
    size_t start = 0;
    while (true) {
        size_t t = line.find('\t', start);
        if (t == std::string::npos) {
            fields.push_back(line.substr(start));
            break;
        }
        fields.push_back(line.substr(start, t - start));
        start = t + 1;
    }
    return fields;
}

}  // namespace

Screen::~Screen() {
    if (conn_) g_object_unref(conn_);
}

bool Screen::init(std::string& err) {
    GError* e = nullptr;
    conn_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &e);
    if (!conn_) {
        err = std::string("cannot connect to session bus: ") + (e ? e->message : "unknown");
        if (e) g_error_free(e);
        return false;
    }
    Shot probe;
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (capture(probe)) {
            width_ = probe.w;
            height_ = probe.h;
            return true;
        }
        usleep(100000);
    }
    err = "screen capture via org.kde.KWin.ScreenShot2 failed";
    return false;
}

bool Screen::capture(Shot& out, bool include_cursor) {
    if (!conn_) return false;
    int fd = memfd_create("vox-shot", MFD_CLOEXEC);
    if (fd < 0) return false;
    GUnixFDList* fds = g_unix_fd_list_new();
    g_unix_fd_list_append(fds, fd, nullptr);

    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "include-cursor", g_variant_new_boolean(include_cursor));
    GVariant* opts = g_variant_builder_end(&b);
    GVariant* params = g_variant_ref_sink(g_variant_new("(@a{sv}h)", opts, static_cast<gint32>(0)));

    GError* err = nullptr;
    GVariant* res = g_dbus_connection_call_with_unix_fd_list_sync(
        conn_, "org.kde.KWin", "/org/kde/KWin/ScreenShot2", "org.kde.KWin.ScreenShot2",
        "CaptureActiveScreen", params, G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, 2500,
        fds, nullptr, nullptr, &err);
    g_variant_unref(params);

    bool ok = false;
    if (!res) {
        klog("ERROR screen capture: %s", err ? err->message : "unknown");
        if (err) g_error_free(err);
    } else {
        GVariant* dict = g_variant_get_child_value(res, 0);
        guint32 w = 0, h = 0, stride = 0;
        g_variant_lookup(dict, "width", "u", &w);
        g_variant_lookup(dict, "height", "u", &h);
        g_variant_lookup(dict, "stride", "u", &stride);
        off_t size = lseek(fd, 0, SEEK_END);
        lseek(fd, 0, SEEK_SET);
        if (w > 0 && h > 0 && stride >= w * 4u && size >= static_cast<off_t>(stride) * h) {
            std::vector<uint8_t> raw(static_cast<size_t>(stride) * h);
            size_t got = 0;
            while (got < raw.size()) {
                ssize_t n = read(fd, raw.data() + got, raw.size() - got);
                if (n <= 0) break;
                got += static_cast<size_t>(n);
            }
            if (got == raw.size()) {
                out.w = static_cast<int>(w);
                out.h = static_cast<int>(h);
                out.rgba.resize(static_cast<size_t>(w) * h * 4);
                for (guint32 y = 0; y < h; ++y) {
                    std::memcpy(out.rgba.data() + static_cast<size_t>(y) * w * 4,
                                raw.data() + static_cast<size_t>(y) * stride,
                                static_cast<size_t>(w) * 4);
                }
                ok = true;
            }
        }
        g_variant_unref(dict);
        g_variant_unref(res);
    }
    g_object_unref(fds);
    close(fd);
    return ok;
}

bool Screen::save_png(const Shot& shot, const Rect& mask, const std::vector<Rect>& extra_masks,
                      const std::string& path) {
    std::vector<uint8_t> pixels = shot.rgba;
    auto clamp_rect = [&](const Rect& m, int& x0, int& y0, int& x1, int& y1) {
        x0 = std::clamp(m.x, 0, shot.w);
        y0 = std::clamp(m.y, 0, shot.h);
        x1 = std::clamp(m.x + m.w, 0, shot.w);
        y1 = std::clamp(m.y + m.h, 0, shot.h);
    };
    auto black_out = [&](const Rect& m) {
        int mx0, my0, mx1, my1;
        clamp_rect(m, mx0, my0, mx1, my1);
        for (int y = my0; y < my1; ++y) {
            uint8_t* row = pixels.data() + static_cast<size_t>(y) * shot.w * 4;
            for (int x = mx0; x < mx1; ++x) {
                uint8_t* p = row + x * 4;
                p[0] = 0; p[1] = 0; p[2] = 0; p[3] = 255;
            }
        }
    };
    // Annotation callouts are filled with the colour around them instead of
    // black, so a hard band does not cut the text line next to the callout and
    // confuse OCR line detection.
    auto cover_with_surroundings = [&](const Rect& m) {
        int mx0, my0, mx1, my1;
        clamp_rect(m, mx0, my0, mx1, my1);
        if (mx1 <= mx0 || my1 <= my0) return;
        const int ring = 3;
        long r = 0, g = 0, b = 0, n = 0;
        for (int y = std::max(0, my0 - ring); y < std::min(shot.h, my1 + ring); ++y) {
            const uint8_t* row = pixels.data() + static_cast<size_t>(y) * shot.w * 4;
            for (int x = std::max(0, mx0 - ring); x < std::min(shot.w, mx1 + ring); ++x) {
                if (x >= mx0 && x < mx1 && y >= my0 && y < my1) continue;
                const uint8_t* p = row + x * 4;
                r += p[0]; g += p[1]; b += p[2]; ++n;
            }
        }
        uint8_t cr = 235, cg = 235, cb = 235;
        if (n > 0) {
            cr = static_cast<uint8_t>(r / n);
            cg = static_cast<uint8_t>(g / n);
            cb = static_cast<uint8_t>(b / n);
        }
        for (int y = my0; y < my1; ++y) {
            uint8_t* row = pixels.data() + static_cast<size_t>(y) * shot.w * 4;
            for (int x = mx0; x < mx1; ++x) {
                uint8_t* p = row + x * 4;
                p[0] = cr; p[1] = cg; p[2] = cb; p[3] = 255;
            }
        }
    };
    black_out(mask);
    for (const auto& m : extra_masks) cover_with_surroundings(m);
    std::string size = std::to_string(shot.w) + "x" + std::to_string(shot.h);
    std::string input(reinterpret_cast<const char*>(pixels.data()), pixels.size());
    ProcResult pr = run_capture({"ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgba",
                                 "-s", size, "-i", "pipe:0", "-frames:v", "1", path},
                                input, 15000);
    if (pr.exit_code != 0) {
        klog("ERROR ffmpeg png: %s", trim(pr.err).c_str());
        return false;
    }
    return true;
}

const ScreenIndex& Screen::index(const Rect& mask, bool fresh, const std::vector<Rect>& extra_masks) {
    if (cache_valid_ && !fresh) return cache_;
    double t0 = now_ms();
    cache_valid_ = false;
    cache_ = ScreenIndex{};
    Shot shot;
    bool captured = false;
    for (int attempt = 0; attempt < 3 && !captured; ++attempt) {
        captured = capture(shot);
        if (!captured) usleep(80000);
    }
    if (!captured) {
        cache_.ms = static_cast<long>(now_ms() - t0);
        return cache_;
    }
    cache_.w = shot.w;
    cache_.h = shot.h;
    std::string path = "/tmp/vox-notch-ocr-" + std::to_string(getpid()) + ".png";
    if (!save_png(shot, mask, extra_masks, path)) {
        cache_.ms = static_cast<long>(now_ms() - t0);
        return cache_;
    }
    ProcResult pr = run_capture({"tesseract", path, "stdout", "--psm", "6", "tsv"}, "", 15000);
    unlink(path.c_str());
    if (pr.exit_code == 0) {
        struct LineAcc {
            std::vector<OcrWord> words;
        };
        std::map<std::tuple<int, int, int>, LineAcc> acc;
        size_t pos = 0;
        bool first = true;
        while (pos < pr.out.size()) {
            size_t nl = pr.out.find('\n', pos);
            if (nl == std::string::npos) nl = pr.out.size();
            std::string line = pr.out.substr(pos, nl - pos);
            pos = nl + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (first) { first = false; if (line.rfind("level", 0) == 0) continue; }
            if (line.empty()) continue;
            auto f = split_tabs(line);
            if (f.size() < 12 || f[0] != "5") continue;
            float conf = 0;
            try {
                conf = std::stof(f[10]);
            } catch (...) {
                continue;
            }
            std::string text = trim(f[11]);
            if (text.empty() || conf < 35.0f) continue;
            OcrWord w;
            w.text = text;
            w.x = std::atoi(f[6].c_str());
            w.y = std::atoi(f[7].c_str());
            w.w = std::atoi(f[8].c_str());
            w.h = std::atoi(f[9].c_str());
            if (w.w <= 0 || w.h <= 0) continue;
            int key_block = std::atoi(f[2].c_str());
            int key_par = std::atoi(f[3].c_str());
            int key_line = std::atoi(f[4].c_str());
            acc[{key_block, key_par, key_line}].words.push_back(std::move(w));
        }
        for (auto& [key, la] : acc) {
            OcrLine l;
            int x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1;
            for (const auto& w : la.words) {
                if (!l.text.empty()) l.text += ' ';
                l.text += w.text;
                x0 = std::min(x0, w.x);
                y0 = std::min(y0, w.y);
                x1 = std::max(x1, w.x + w.w);
                y1 = std::max(y1, w.y + w.h);
            }
            l.x = x0; l.y = y0; l.w = x1 - x0; l.h = y1 - y0;
            l.parts = std::move(la.words);
            cache_.lines.push_back(std::move(l));
        }
        std::sort(cache_.lines.begin(), cache_.lines.end(), [](const OcrLine& a, const OcrLine& b) {
            if (a.y != b.y) return a.y < b.y;
            return a.x < b.x;
        });
    } else {
        klog("ERROR tesseract: %s", trim(pr.err).c_str());
    }
    cache_.ms = static_cast<long>(now_ms() - t0);
    cache_valid_ = true;
    indexed_at_ms_ = now_ms();
    return cache_;
}

long Screen::cache_age_ms() const {
    return cache_valid_ ? static_cast<long>(now_ms() - indexed_at_ms_) : 0;
}

TextMatch Screen::find_text(const ScreenIndex& idx, const std::string& query) {
    TextMatch best;
    std::vector<std::string> raw = tokenize(query);
    std::vector<std::string> q = strip_filler(raw);
    if (q.empty()) q = raw;
    if (q.empty()) return best;

    int best_score = 1 << 30;
    for (const auto& line : idx.lines) {
        std::vector<std::string> toks;
        toks.reserve(line.parts.size());
        for (const auto& p : line.parts) toks.push_back(tokenize(p.text).empty() ? "" : tokenize(p.text).front());
        int qn = static_cast<int>(q.size());
        int ln = static_cast<int>(toks.size());
        for (int qi = 0; qi < qn; ++qi) {
            for (int li = 0; li < ln; ++li) {
                int matched = 0;
                int partials = 0;
                while (qi + matched < qn && li + matched < ln) {
                    int ts = token_score(q[qi + matched], toks[li + matched]);
                    if (ts < 0) break;
                    partials += ts;
                    ++matched;
                }
                if (matched == 0) continue;
                if (qn > 1 && matched < 2) continue;
                int missing = qn - matched;
                int score = missing * 10 + partials;
                if (score >= best_score) continue;
                best_score = score;
                int x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1;
                std::string text;
                for (int j = 0; j < matched; ++j) {
                    const auto& p = line.parts[li + j];
                    x0 = std::min(x0, p.x);
                    y0 = std::min(y0, p.y);
                    x1 = std::max(x1, p.x + p.w);
                    y1 = std::max(y1, p.y + p.h);
                    if (!text.empty()) text += ' ';
                    text += p.text;
                }
                best.found = true;
                best.x = (x0 + x1) / 2;
                best.y = (y0 + y1) / 2;
                best.w = x1 - x0;
                best.h = y1 - y0;
                best.text = text;
            }
        }
    }
    return best;
}

std::string Screen::format_lines(const ScreenIndex& idx, size_t max_chars) {
    std::string out;
    for (const auto& l : idx.lines) {
        std::string row = std::to_string(l.x + l.w / 2) + "," + std::to_string(l.y + l.h / 2) + ": " + l.text + "\n";
        if (out.size() + row.size() > max_chars) break;
        out += row;
    }
    return out;
}
