#pragma once

#include <string>
#include <vector>

// Virtual pointer + keyboard backed by /dev/uinput. Pointer coordinates are in
// the compositor's logical pixel space and the cursor is animated by stepping
// ABS_X/ABS_Y so the user sees it travel across the screen.
class Input {
public:
    ~Input() { shutdown(); }

    bool init(int screen_w, int screen_h, std::string& err);
    void shutdown();

    std::string key(const std::string& combo);
    static bool validate_key_combo(const std::string& combo, std::string& error);
    void type_text(const std::string& text);
    void click(int x, int y, const std::string& button, int clicks);
    void scroll(int dy);

    int cursor_x() const { return cx_; }
    int cursor_y() const { return cy_; }
    int screen_w() const { return sw_; }
    int screen_h() const { return sh_; }

private:
    void emit(int fd, int type, int code, int val);
    void syn(int fd);
    void move_to(int x, int y);
    static bool resolve_key(const std::string& raw, int& code, bool& shift);
    static bool parse_combo(const std::string& combo, std::vector<int>& mods, int& keycode,
                            bool& shift, bool& single_modifier, std::string& error);

    int ptr_fd_ = -1;
    int kbd_fd_ = -1;
    int sw_ = 0;
    int sh_ = 0;
    int cx_ = 0;
    int cy_ = 0;
};
