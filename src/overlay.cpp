#include "overlay.hpp"

#include <algorithm>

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
window.notchwin { background: transparent; }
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

    GtkCssProvider* css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css, kCss);
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    gtk_window_present(GTK_WINDOW(win_));
    g_timeout_add(25, on_tick, this);
    return true;
}

int Overlay::run() {
    loop_ = g_main_loop_new(nullptr, FALSE);
    g_main_loop_run(loop_);
    return 0;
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
        g_main_loop_quit(o->loop_);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}
