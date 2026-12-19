#pragma once

#include <cstdint>
#include <gtk/gtk.h>
#include <string>
#include <vector>

#include "annotation.hpp"
#include "ui.hpp"

class Overlay {
public:
    explicit Overlay(UiModel& model) : model_(model) {}
    bool init();
    int run();

private:
    static gboolean on_tick(gpointer self);
    static void on_draw(GtkDrawingArea* area, cairo_t* cr, int width, int height, gpointer self);
    void paint(cairo_t* cr);
    UiModel& model_;
    GtkWidget* win_ = nullptr;
    GtkWidget* dot_ = nullptr;
    GtkWidget* status_ = nullptr;
    GtkWidget* reply_ = nullptr;
    GMainLoop* loop_ = nullptr;
    uint64_t last_seq_ = 0;
    Phase last_phase_ = Phase::Listening;
    Rect last_rect_;
    bool quit_seen_ = false;

    GtkWidget* anno_win_ = nullptr;
    GtkWidget* anno_area_ = nullptr;
    bool anno_input_ready_ = false;
    bool anno_shown_ = false;
    uint64_t last_anno_seq_ = 0;
    std::vector<Annotation> anno_;
    double last_anno_draw_ms_ = 0;
};
