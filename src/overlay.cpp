#include "overlay.hpp"

#include <algorithm>
#include <cmath>
#include <pango/pangocairo.h>

#include "util.hpp"

// Minimal declarations for gtk4-layer-shell's public C API. The runtime library
// is present on this system but the development headers are not installed.
extern "C" {
gboolean gtk_layer_is_supported(void);
void gtk_layer_init_for_window(GtkWindow* window);
void gtk_layer_set_namespace(GtkWindow* window, const char* name_space);
void gtk_layer_set_layer(GtkWindow* window, int layer);
void gtk_layer_set_anchor(GtkWindow* window, int edge, gboolean anchor_to_edge);
void gtk_layer_set_margin(GtkWindow* window, int edge, int margin_size);
void gtk_layer_set_exclusive_zone(GtkWindow* window, int exclusive_zone);
void gtk_layer_set_keyboard_mode(GtkWindow* window, int mode);
}
enum {
    LS_EDGE_LEFT = 0, LS_EDGE_RIGHT = 1, LS_EDGE_TOP = 2, LS_EDGE_BOTTOM = 3,
    LS_LAYER_OVERLAY = 3, LS_KEYBOARD_NONE = 0
};

namespace {

const char* kCss = R"CSS(
window.notchwin, window.annovin { background: transparent; }
.notch { background: rgba(13, 15, 21, 0.96); border: 1px solid rgba(255, 255, 255, 0.09);
         border-top: none; border-radius: 0 0 22px 22px; padding: 8px 26px 12px 26px; }
.dot { font-size: 11px; }
.dot.listening { color: #34d399; }
.dot.loading { color: #38bdf8; }
.dot.hearing { color: #60a5fa; }
.dot.thinking { color: #fbbf24; }
.dot.acting { color: #c084fc; }
.status { color: #9aa4b2; font-size: 11px; font-weight: 700; letter-spacing: 1.6px; }
.reply { color: #f5f7fa; font-size: 15px; font-weight: 600; margin-top: 1px; }
)CSS";

constexpr double kAccentR = 0.22, kAccentG = 0.74, kAccentB = 0.97;
constexpr double kAnnoAnimMs = 180.0;
constexpr double kPointPulseMs = 1600.0;

const char* phase_name(Phase p) {
    switch (p) {
        case Phase::Listening: return "listening";
        case Phase::Loading: return "loading";
        case Phase::Hearing: return "hearing";
        case Phase::Thinking: return "thinking";
        case Phase::Acting: return "acting";
    }
    return "listening";
}

const char* phase_label(Phase p) {
    switch (p) {
        case Phase::Listening: return "LISTENING";
        case Phase::Loading: return "LOADING MODEL…";
        case Phase::Hearing: return "HEARING…";
        case Phase::Thinking: return "THINKING…";
        case Phase::Acting: return "ACTING";
    }
    return "LISTENING";
}

double ease_out(double t) {
    t = std::clamp(t, 0.0, 1.0);
    double inv = 1.0 - t;
    return 1.0 - inv * inv * inv;
}

void rounded_rect(cairo_t* cr, double x, double y, double w, double h, double r) {
    r = std::min(r, std::min(w, h) / 2.0);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

// Strokes a dark halo first, then the accent line, so annotations stay readable
// on both light and dark content.
void stroke_annotation(cairo_t* cr, double width, double alpha) {
    cairo_path_t* path = cairo_copy_path(cr);
    cairo_new_path(cr);
    cairo_append_path(cr, path);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.45 * alpha);
    cairo_set_line_width(cr, width + 5.0);
    cairo_stroke(cr);
    cairo_append_path(cr, path);
    cairo_set_source_rgba(cr, kAccentR, kAccentG, kAccentB, alpha);
    cairo_set_line_width(cr, width);
    cairo_stroke(cr);
    cairo_path_destroy(path);
}

void draw_bubble(cairo_t* cr, const Rect& r, const std::string& text, double alpha) {
    rounded_rect(cr, r.x, r.y, r.w, r.h, 10);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.35 * alpha);
    cairo_set_line_width(cr, 4.0);
    cairo_stroke_preserve(cr);
    cairo_set_source_rgba(cr, 0.05, 0.06, 0.08, 0.93 * alpha);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, kAccentR, kAccentG, kAccentB, 0.9 * alpha);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);

    PangoLayout* layout = pango_cairo_create_layout(cr);
    PangoFontDescription* fd = pango_font_description_from_string("Sans Bold");
    pango_font_description_set_absolute_size(fd, 15.0 * PANGO_SCALE);
    pango_layout_set_font_description(layout, fd);
    pango_layout_set_width(layout, (r.w - 24) * PANGO_SCALE);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    pango_layout_set_text(layout, text.c_str(), -1);
    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    cairo_set_source_rgba(cr, 0.96, 0.97, 0.98, alpha);
    cairo_move_to(cr, r.x + 12, r.y + (r.h - th) / 2.0);
    pango_cairo_show_layout(cr, layout);
    cairo_new_path(cr);
    pango_font_description_free(fd);
    g_object_unref(layout);
}

void draw_arrow_path(cairo_t* cr, double x1, double y1, double x2, double y2, double width, double alpha) {
    double dx = x2 - x1, dy = y2 - y1;
    double len = std::hypot(dx, dy);
    if (len < 1.0) return;
    double angle = std::atan2(dy, dx);
    double head = std::max(15.0, width * 4.5);
    double back = std::min(head, len * 0.6);

    cairo_new_path(cr);
    cairo_move_to(cr, x1, y1);
    cairo_line_to(cr, x2 - std::cos(angle) * back * 0.35, y2 - std::sin(angle) * back * 0.35);
    for (double side : {-0.45, 0.45}) {
        cairo_move_to(cr, x2 - std::cos(angle + side) * head, y2 - std::sin(angle + side) * head);
        cairo_line_to(cr, x2, y2);
    }
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    stroke_annotation(cr, width, alpha);
}

void draw_point(cairo_t* cr, const Annotation& a, double now, double alpha) {
    Rect tb = anno_bounds(a);
    double cx = tb.x + tb.w / 2.0, cy = tb.y + tb.h / 2.0;
    double rx = std::max(24.0, tb.w / 2.0 + 14.0);
    double ry = std::max(20.0, tb.h / 2.0 + 14.0);
    double age = now - a.created_ms;
    double reveal = ease_out(age / kAnnoAnimMs);
    double k = 0.78 + 0.22 * reveal;
    double la = alpha * reveal;

    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_scale(cr, k, k);
    cairo_save(cr);
    cairo_scale(cr, rx, ry);
    cairo_new_sub_path(cr);
    cairo_arc(cr, 0, 0, 1, 0, 2 * M_PI);
    cairo_restore(cr);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    stroke_annotation(cr, 3.2, la);

    if (age >= 0 && age < kPointPulseMs) {
        double ph = std::fmod(age / 800.0, 1.0);
        double pr = 1.0 + 0.28 * ph;
        cairo_save(cr);
        cairo_scale(cr, rx * pr, ry * pr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, 0, 0, 1, 0, 2 * M_PI);
        cairo_restore(cr);
        cairo_set_source_rgba(cr, kAccentR, kAccentG, kAccentB, 0.65 * (1.0 - ph) * la);
        cairo_set_line_width(cr, 2.2);
        cairo_stroke(cr);
    }
    cairo_new_sub_path(cr);
    cairo_arc(cr, 0, 0, 7.0, 0, 2 * M_PI);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.55 * la);
    cairo_fill(cr);
    cairo_new_sub_path(cr);
    cairo_arc(cr, 0, 0, 4.5, 0, 2 * M_PI);
    cairo_set_source_rgba(cr, kAccentR, kAccentG, kAccentB, la);
    cairo_fill(cr);
    cairo_restore(cr);

    if (!a.label.empty()) {
        const Rect& lr = a.label_rect;
        double bx = lr.x + lr.w / 2.0, by = lr.y + lr.h / 2.0;
        double vx = cx - bx, vy = cy - by;
        double vlen = std::hypot(vx, vy);
        if (vlen > 1.0) {
            double t = std::min(vx != 0 ? (lr.w / 2.0) / std::abs(vx) : 1e9,
                                vy != 0 ? (lr.h / 2.0) / std::abs(vy) : 1e9);
            double sx = bx + vx * t, sy = by + vy * t;
            double angle = std::atan2(cy - sy, cx - sx);
            double ex = cx - std::cos(angle) * (rx + 7.0);
            double ey = cy - std::sin(angle) * (ry + 7.0);
            draw_arrow_path(cr, sx, sy, ex, ey, 2.8, la);
        }
    }
}

void draw_circle(cairo_t* cr, const Annotation& a, double now, double alpha) {
    Rect b = anno_bounds(a);
    double cx = b.x + b.w / 2.0, cy = b.y + b.h / 2.0;
    double rx = b.w / 2.0 + 9.0, ry = b.h / 2.0 + 9.0;
    double reveal = ease_out((now - a.created_ms) / kAnnoAnimMs);
    double k = 0.82 + 0.18 * reveal;
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_scale(cr, k, k);
    const int n = 56;
    for (int i = 0; i <= n; ++i) {
        double t = -0.12 + (2 * M_PI + 0.24) * i / n;
        double wob = 1.0 + 0.018 * std::sin(3 * t + 1.3) + 0.012 * std::sin(5 * t + 0.4);
        double x = rx * wob * std::cos(t), y = ry * wob * std::sin(t);
        if (i == 0) cairo_move_to(cr, x, y);
        else cairo_line_to(cr, x, y);
    }
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    stroke_annotation(cr, 3.2, alpha * reveal);
    cairo_restore(cr);
}

void draw_rect(cairo_t* cr, const Annotation& a, double now, double alpha) {
    Rect b = anno_bounds(a);
    double reveal = ease_out((now - a.created_ms) / kAnnoAnimMs);
    double k = 0.86 + 0.14 * reveal;
    double cx = b.x + b.w / 2.0, cy = b.y + b.h / 2.0;
    double w = b.w + 18.0, h = b.h + 18.0;
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_scale(cr, k, k);
    rounded_rect(cr, -w / 2.0, -h / 2.0, w, h, 12.0);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    stroke_annotation(cr, 3.2, alpha * reveal);
    cairo_restore(cr);
}

void draw_annotation(cairo_t* cr, const Annotation& a, double now) {
    double alpha = 1.0;
    switch (a.kind) {
        case AnnoKind::Point:
            draw_point(cr, a, now, alpha);
            break;
        case AnnoKind::Circle:
            draw_circle(cr, a, now, alpha);
            break;
        case AnnoKind::Rect:
            draw_rect(cr, a, now, alpha);
            break;
        case AnnoKind::Arrow:
            draw_arrow_path(cr, a.x, a.y, a.x2, a.y2, 3.4, alpha);
            break;
        case AnnoKind::Line:
            cairo_new_path(cr);
            cairo_move_to(cr, a.x, a.y);
            cairo_line_to(cr, a.x2, a.y2);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            stroke_annotation(cr, 3.2, alpha);
            break;
        case AnnoKind::Text:
            break;
    }
    if (!a.label.empty() && a.label_rect.w > 0 && a.label_rect.h > 0) {
        double reveal = ease_out((now - a.created_ms) / kAnnoAnimMs);
        draw_bubble(cr, a.label_rect, a.label, alpha * reveal);
    }
}

}  // namespace

bool Overlay::init() {
    gtk_init();

    win_ = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win_), "VoxNotch");
    gtk_window_set_decorated(GTK_WINDOW(win_), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(win_), FALSE);
    gtk_widget_add_css_class(win_, "notchwin");
    gtk_widget_set_size_request(win_, 680, -1);

    if (gtk_layer_is_supported()) {
        gtk_layer_init_for_window(GTK_WINDOW(win_));
        gtk_layer_set_namespace(GTK_WINDOW(win_), "vox-notch");
        gtk_layer_set_layer(GTK_WINDOW(win_), LS_LAYER_OVERLAY);
        gtk_layer_set_anchor(GTK_WINDOW(win_), LS_EDGE_TOP, TRUE);
        gtk_layer_set_anchor(GTK_WINDOW(win_), LS_EDGE_LEFT, FALSE);
        gtk_layer_set_anchor(GTK_WINDOW(win_), LS_EDGE_RIGHT, FALSE);
        gtk_layer_set_anchor(GTK_WINDOW(win_), LS_EDGE_BOTTOM, FALSE);
        gtk_layer_set_keyboard_mode(GTK_WINDOW(win_), LS_KEYBOARD_NONE);
        gtk_layer_set_exclusive_zone(GTK_WINDOW(win_), 0);
    } else {
        klog("WARN gtk4-layer-shell unsupported; overlay will be a normal window");
    }

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_add_css_class(box, "notch");
    gtk_widget_set_halign(box, GTK_ALIGN_FILL);

    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
    gtk_widget_set_halign(row, GTK_ALIGN_CENTER);
    dot_ = gtk_label_new("●");
    gtk_widget_add_css_class(dot_, "dot");
    gtk_widget_add_css_class(dot_, "listening");
    status_ = gtk_label_new("LISTENING");
    gtk_widget_add_css_class(status_, "status");
    gtk_box_append(GTK_BOX(row), dot_);
    gtk_box_append(GTK_BOX(row), status_);

    reply_ = gtk_label_new("Say a task…");
    gtk_widget_add_css_class(reply_, "reply");
    gtk_label_set_wrap(GTK_LABEL(reply_), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(reply_), 62);
    gtk_label_set_justify(GTK_LABEL(reply_), GTK_JUSTIFY_CENTER);
    gtk_label_set_xalign(GTK_LABEL(reply_), 0.5f);

    gtk_box_append(GTK_BOX(box), row);
    gtk_box_append(GTK_BOX(box), reply_);
    gtk_window_set_child(GTK_WINDOW(win_), box);

    anno_win_ = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(anno_win_), "VoxNotch Annotations");
    gtk_window_set_decorated(GTK_WINDOW(anno_win_), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(anno_win_), FALSE);
    gtk_widget_add_css_class(anno_win_, "annovin");
    GdkRectangle monitor_geo{0, 0, 1920, 1080};
    GListModel* monitors = gdk_display_get_monitors(gdk_display_get_default());
    if (monitors && g_list_model_get_n_items(monitors) > 0) {
        GdkMonitor* mon = GDK_MONITOR(g_list_model_get_item(monitors, 0));
        gdk_monitor_get_geometry(mon, &monitor_geo);
        g_object_unref(mon);
    }
    gtk_window_set_default_size(GTK_WINDOW(anno_win_), monitor_geo.width, monitor_geo.height);
    if (gtk_layer_is_supported()) {
        gtk_layer_init_for_window(GTK_WINDOW(anno_win_));
        gtk_layer_set_namespace(GTK_WINDOW(anno_win_), "vox-notch-annotations");
        gtk_layer_set_layer(GTK_WINDOW(anno_win_), LS_LAYER_OVERLAY);
        gtk_layer_set_anchor(GTK_WINDOW(anno_win_), LS_EDGE_LEFT, TRUE);
        gtk_layer_set_anchor(GTK_WINDOW(anno_win_), LS_EDGE_RIGHT, TRUE);
        gtk_layer_set_anchor(GTK_WINDOW(anno_win_), LS_EDGE_TOP, TRUE);
        gtk_layer_set_anchor(GTK_WINDOW(anno_win_), LS_EDGE_BOTTOM, TRUE);
        gtk_layer_set_keyboard_mode(GTK_WINDOW(anno_win_), LS_KEYBOARD_NONE);
        gtk_layer_set_exclusive_zone(GTK_WINDOW(anno_win_), 0);
    }
    anno_area_ = gtk_drawing_area_new();
    gtk_widget_set_hexpand(anno_area_, TRUE);
    gtk_widget_set_vexpand(anno_area_, TRUE);
    gtk_widget_set_can_target(anno_area_, FALSE);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(anno_area_), on_draw, this, nullptr);
    gtk_window_set_child(GTK_WINDOW(anno_win_), anno_area_);
    gtk_widget_realize(anno_win_);
    if (GdkSurface* surf = gtk_native_get_surface(GTK_NATIVE(anno_win_))) {
        cairo_region_t* empty = cairo_region_create();
        gdk_surface_set_input_region(surf, empty);
        cairo_region_destroy(empty);
        anno_input_ready_ = true;
    }
    gtk_widget_set_visible(anno_win_, FALSE);

    GtkCssProvider* css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css, kCss);
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    gtk_window_present(GTK_WINDOW(win_));
    g_timeout_add(16, on_tick, this);
    return true;
}

int Overlay::run() {
    loop_ = g_main_loop_new(nullptr, FALSE);
    g_main_loop_run(loop_);
    return 0;
}

void Overlay::on_draw(GtkDrawingArea* area, cairo_t* cr, int width, int height, gpointer self) {
    auto* o = static_cast<Overlay*>(self);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    o->paint(cr);
}

void Overlay::paint(cairo_t* cr) {
    double now = now_ms();
    for (const auto& a : anno_) draw_annotation(cr, a, now);
}

gboolean Overlay::on_tick(gpointer self) {
    auto* o = static_cast<Overlay*>(self);
    auto snap = o->model_.snapshot();

    if (snap.seq != o->last_seq_) {
        o->last_seq_ = snap.seq;
        if (snap.phase != o->last_phase_) {
            gtk_widget_remove_css_class(o->dot_, phase_name(o->last_phase_));
            gtk_widget_add_css_class(o->dot_, phase_name(snap.phase));
            o->last_phase_ = snap.phase;
        }
        gtk_label_set_text(GTK_LABEL(o->status_), phase_label(snap.phase));
        std::string body = snap.reply;
        if (snap.phase != Phase::Listening && !snap.detail.empty()) body = snap.detail;
        if (body != gtk_label_get_text(GTK_LABEL(o->reply_))) {
            gtk_label_set_text(GTK_LABEL(o->reply_), body.c_str());
        }
    }

    bool anno_changed = snap.anno_seq != o->last_anno_seq_;
    if (anno_changed) {
        o->last_anno_seq_ = snap.anno_seq;
        o->anno_ = snap.annotations;
    }
    if (!o->anno_.empty()) {
        if (!o->anno_shown_) {
            o->anno_shown_ = true;
            gtk_window_present(GTK_WINDOW(o->anno_win_));
        }
        if (!o->anno_input_ready_) {
            if (GdkSurface* surf = gtk_native_get_surface(GTK_NATIVE(o->anno_win_))) {
                cairo_region_t* empty = cairo_region_create();
                gdk_surface_set_input_region(surf, empty);
                cairo_region_destroy(empty);
                o->anno_input_ready_ = true;
            }
        }
        double now = now_ms();
        bool animating = false;
        for (const auto& a : o->anno_) {
            double age = now - a.created_ms;
            if (age < kAnnoAnimMs + 30) animating = true;
            if (a.kind == AnnoKind::Point && age < kPointPulseMs) animating = true;
        }
        if (anno_changed || (animating && now - o->last_anno_draw_ms_ >= 16.0)) {
            o->last_anno_draw_ms_ = now;
            gtk_widget_queue_draw(o->anno_area_);
        }
    } else if (o->anno_shown_) {
        o->anno_shown_ = false;
        gtk_widget_set_visible(o->anno_win_, FALSE);
    }

    int w = gtk_widget_get_width(o->win_);
    int h = gtk_widget_get_height(o->win_);
    if (w > 0 && h > 0) {
        GListModel* monitors = gdk_display_get_monitors(gtk_widget_get_display(o->win_));
        Rect r;
        if (monitors && g_list_model_get_n_items(monitors) > 0) {
            GdkMonitor* mon = GDK_MONITOR(g_list_model_get_item(monitors, 0));
            GdkRectangle geo;
            gdk_monitor_get_geometry(mon, &geo);
            r = {geo.x + std::max(0, (geo.width - w) / 2), geo.y, w, h};
            g_object_unref(mon);
        } else {
            r = {0, 0, w, h};
        }
        if (r.x != o->last_rect_.x || r.y != o->last_rect_.y || r.w != o->last_rect_.w ||
            r.h != o->last_rect_.h) {
            o->last_rect_ = r;
            o->model_.set_overlay_rect(r);
        }
    }

    if (o->model_.quit_requested() && !o->quit_seen_) {
        o->quit_seen_ = true;
        gtk_widget_set_visible(o->anno_win_, FALSE);
        g_main_loop_quit(o->loop_);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}
