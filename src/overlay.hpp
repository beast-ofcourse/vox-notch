#pragma once

#include <cstdint>
#include <gtk/gtk.h>
#include <string>

#include "ui.hpp"

class Overlay {
public:
    explicit Overlay(UiModel& model) : model_(model) {}
    bool init();
    int run();

private:
    static gboolean on_tick(gpointer self);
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
};
