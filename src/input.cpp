#include "input.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>

namespace {

using namespace std::chrono_literals;

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

std::string ltrim(std::string s) {
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    return s.substr(i);
}

std::string rtrim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

const std::unordered_map<std::string, int>& key_names() {
    static const std::unordered_map<std::string, int> m = [] {
        std::unordered_map<std::string, int> k;
        k["enter"] = KEY_ENTER; k["return"] = KEY_ENTER;
        k["esc"] = KEY_ESC; k["escape"] = KEY_ESC;
        k["tab"] = KEY_TAB; k["space"] = KEY_SPACE; k["spacebar"] = KEY_SPACE;
        k["backspace"] = KEY_BACKSPACE; k["back"] = KEY_BACKSPACE;
        k["delete"] = KEY_DELETE; k["del"] = KEY_DELETE;
        k["insert"] = KEY_INSERT; k["ins"] = KEY_INSERT;
        k["home"] = KEY_HOME; k["end"] = KEY_END;
        k["pageup"] = KEY_PAGEUP; k["page_up"] = KEY_PAGEUP; k["prior"] = KEY_PAGEUP; k["pgup"] = KEY_PAGEUP;
        k["pagedown"] = KEY_PAGEDOWN; k["page_down"] = KEY_PAGEDOWN; k["next"] = KEY_PAGEDOWN; k["pgdn"] = KEY_PAGEDOWN;
        k["up"] = KEY_UP; k["arrowup"] = KEY_UP; k["up_arrow"] = KEY_UP;
        k["down"] = KEY_DOWN; k["arrowdown"] = KEY_DOWN; k["down_arrow"] = KEY_DOWN;
        k["left"] = KEY_LEFT; k["arrowleft"] = KEY_LEFT; k["left_arrow"] = KEY_LEFT;
        k["right"] = KEY_RIGHT; k["arrowright"] = KEY_RIGHT; k["right_arrow"] = KEY_RIGHT;
        k["print"] = KEY_PRINT; k["printscreen"] = KEY_PRINT; k["prtsc"] = KEY_PRINT;
        k["capslock"] = KEY_CAPSLOCK;
        k["menu"] = KEY_COMPOSE; k["compose"] = KEY_COMPOSE;
        k["minus"] = KEY_MINUS; k["hyphen"] = KEY_MINUS; k["-"] = KEY_MINUS;
        k["equal"] = KEY_EQUAL; k["equals"] = KEY_EQUAL; k["="] = KEY_EQUAL;
        k["comma"] = KEY_COMMA; k[","] = KEY_COMMA;
        k["period"] = KEY_DOT; k["dot"] = KEY_DOT; k["."] = KEY_DOT; k["fullstop"] = KEY_DOT;
        k["slash"] = KEY_SLASH; k["/"] = KEY_SLASH;
        k["backslash"] = KEY_BACKSLASH; k["\\"] = KEY_BACKSLASH;
        k["semicolon"] = KEY_SEMICOLON; k[";"] = KEY_SEMICOLON;
        k["apostrophe"] = KEY_APOSTROPHE; k["quote"] = KEY_APOSTROPHE; k["'"] = KEY_APOSTROPHE;
        k["grave"] = KEY_GRAVE; k["backtick"] = KEY_GRAVE; k["`"] = KEY_GRAVE;
        k["leftbrace"] = KEY_LEFTBRACE; k["bracketleft"] = KEY_LEFTBRACE; k["["] = KEY_LEFTBRACE;
        k["rightbrace"] = KEY_RIGHTBRACE; k["bracketright"] = KEY_RIGHTBRACE; k["]"] = KEY_RIGHTBRACE;
        static const int fkeys[12] = {KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6,
                                      KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12};
        for (int i = 0; i < 12; ++i) k["f" + std::to_string(i + 1)] = fkeys[i];
        return k;
    }();
    return m;
}

// Linux evdev keycodes follow keyboard scan order, not alphabetical order.
const int kLetterKeys[26] = {
    KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J, KEY_K, KEY_L, KEY_M,
    KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z,
};

bool ascii_key(unsigned char c, int& code, bool& shift) {
    shift = false;
    if (c >= 'a' && c <= 'z') { code = kLetterKeys[c - 'a']; return true; }
    if (c >= 'A' && c <= 'Z') { code = kLetterKeys[c - 'A']; shift = true; return true; }
    if (c >= '1' && c <= '9') { code = KEY_1 + (c - '1'); return true; }
    if (c == '0') { code = KEY_0; return true; }
    switch (c) {
        case ' ': code = KEY_SPACE; return true;
        case '\n': code = KEY_ENTER; return true;
        case '\t': code = KEY_TAB; return true;
        case '-': code = KEY_MINUS; return true;
        case '_': code = KEY_MINUS; shift = true; return true;
        case '=': code = KEY_EQUAL; return true;
        case '+': code = KEY_EQUAL; shift = true; return true;
        case ',': code = KEY_COMMA; return true;
        case '<': code = KEY_COMMA; shift = true; return true;
        case '.': code = KEY_DOT; return true;
        case '>': code = KEY_DOT; shift = true; return true;
        case '/': code = KEY_SLASH; return true;
        case '?': code = KEY_SLASH; shift = true; return true;
        case ';': code = KEY_SEMICOLON; return true;
        case ':': code = KEY_SEMICOLON; shift = true; return true;
        case '\'': code = KEY_APOSTROPHE; return true;
        case '"': code = KEY_APOSTROPHE; shift = true; return true;
        case '`': code = KEY_GRAVE; return true;
        case '~': code = KEY_GRAVE; shift = true; return true;
        case '\\': code = KEY_BACKSLASH; return true;
        case '|': code = KEY_BACKSLASH; shift = true; return true;
        case '[': code = KEY_LEFTBRACE; return true;
        case '{': code = KEY_LEFTBRACE; shift = true; return true;
        case ']': code = KEY_RIGHTBRACE; return true;
        case '}': code = KEY_RIGHTBRACE; shift = true; return true;
        case '!': code = KEY_1; shift = true; return true;
        case '@': code = KEY_2; shift = true; return true;
        case '#': code = KEY_3; shift = true; return true;
        case '$': code = KEY_4; shift = true; return true;
        case '%': code = KEY_5; shift = true; return true;
        case '^': code = KEY_6; shift = true; return true;
        case '&': code = KEY_7; shift = true; return true;
        case '*': code = KEY_8; shift = true; return true;
        case '(': code = KEY_9; shift = true; return true;
        case ')': code = KEY_0; shift = true; return true;
        default: return false;
    }
}

int modifier_code(const std::string& name) {
    if (name == "ctrl" || name == "control" || name == "leftctrl") return KEY_LEFTCTRL;
    if (name == "shift" || name == "leftshift") return KEY_LEFTSHIFT;
    if (name == "alt" || name == "option" || name == "leftalt") return KEY_LEFTALT;
    if (name == "super" || name == "meta" || name == "win" || name == "windows" || name == "logo" || name == "cmd")
        return KEY_LEFTMETA;
    return 0;
}

int create_uinput(const char* name, bool pointer, int sw, int sh) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    ioctl(fd, UI_SET_EVBIT, EV_SYN);
    if (pointer) {
        ioctl(fd, UI_SET_EVBIT, EV_KEY);
        ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
        ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT);
        ioctl(fd, UI_SET_KEYBIT, BTN_MIDDLE);
        ioctl(fd, UI_SET_EVBIT, EV_ABS);
        ioctl(fd, UI_SET_ABSBIT, ABS_X);
        ioctl(fd, UI_SET_ABSBIT, ABS_Y);
        ioctl(fd, UI_SET_EVBIT, EV_REL);
        ioctl(fd, UI_SET_RELBIT, REL_WHEEL);
        ioctl(fd, UI_SET_RELBIT, REL_HWHEEL);
    } else {
        ioctl(fd, UI_SET_EVBIT, EV_KEY);
        for (int k = 1; k < 256; ++k) ioctl(fd, UI_SET_KEYBIT, k);
    }
    uinput_setup us{};
    us.id.bustype = BUS_VIRTUAL;
    us.id.vendor = 0x4b49;
    us.id.product = pointer ? 0x4e4f : 0x4e50;
    us.id.version = 1;
    std::strncpy(us.name, name, UINPUT_MAX_NAME_SIZE - 1);
    if (ioctl(fd, UI_DEV_SETUP, &us) < 0) {
        close(fd);
        return -1;
    }
    if (pointer) {
        uinput_abs_setup ax{};
        ax.code = ABS_X;
        ax.absinfo.minimum = 0;
        ax.absinfo.maximum = sw - 1;
        ax.absinfo.resolution = 1;
        ioctl(fd, UI_ABS_SETUP, &ax);
        ax.code = ABS_Y;
        ax.absinfo.minimum = 0;
        ax.absinfo.maximum = sh - 1;
        ax.absinfo.resolution = 1;
        ioctl(fd, UI_ABS_SETUP, &ax);
    }
    if (ioctl(fd, UI_DEV_CREATE) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

}  // namespace

bool Input::init(int screen_w, int screen_h, std::string& err) {
    sw_ = screen_w;
    sh_ = screen_h;
    cx_ = sw_ / 2;
    cy_ = sh_ / 2;
    ptr_fd_ = create_uinput("vox-notch pointer", true, sw_, sh_);
    if (ptr_fd_ < 0) {
        err = std::string("cannot create virtual pointer via /dev/uinput: ") + std::strerror(errno);
        return false;
    }
    kbd_fd_ = create_uinput("vox-notch keyboard", false, 0, 0);
    if (kbd_fd_ < 0) {
        err = std::string("cannot create virtual keyboard via /dev/uinput: ") + std::strerror(errno);
        shutdown();
        return false;
    }
    std::this_thread::sleep_for(180ms);
    emit(ptr_fd_, EV_ABS, ABS_X, cx_);
    emit(ptr_fd_, EV_ABS, ABS_Y, cy_);
    syn(ptr_fd_);
    return true;
}

void Input::shutdown() {
    if (ptr_fd_ >= 0) {
        ioctl(ptr_fd_, UI_DEV_DESTROY);
        close(ptr_fd_);
        ptr_fd_ = -1;
    }
    if (kbd_fd_ >= 0) {
        ioctl(kbd_fd_, UI_DEV_DESTROY);
        close(kbd_fd_);
        kbd_fd_ = -1;
    }
}

void Input::emit(int fd, int type, int code, int val) {
    input_event e{};
    e.type = static_cast<uint16_t>(type);
    e.code = static_cast<uint16_t>(code);
    e.value = val;
    ssize_t ignored = write(fd, &e, sizeof e);
    (void)ignored;
}

void Input::syn(int fd) { emit(fd, EV_SYN, SYN_REPORT, 0); }

void Input::move_to(int x, int y) {
    x = std::clamp(x, 0, sw_ - 1);
    y = std::clamp(y, 0, sh_ - 1);
    if (x == cx_ && y == cy_) return;
    int dx = x - cx_, dy = y - cy_;
    int dist = static_cast<int>(std::sqrt(static_cast<double>(dx) * dx + static_cast<double>(dy) * dy));
    int duration_ms = std::clamp(42 + dist / 8, 45, 150);
    int steps = std::clamp(duration_ms / 8, 4, 18);
    int sx = cx_, sy = cy_;
    for (int i = 1; i <= steps; ++i) {
        double t = static_cast<double>(i) / steps;
        double e = t * t * (3 - 2 * t);
        int ix = sx + static_cast<int>((x - sx) * e + 0.5);
        int iy = sy + static_cast<int>((y - sy) * e + 0.5);
        emit(ptr_fd_, EV_ABS, ABS_X, ix);
        emit(ptr_fd_, EV_ABS, ABS_Y, iy);
        syn(ptr_fd_);
        std::this_thread::sleep_for(std::chrono::microseconds(duration_ms * 1000 / steps));
    }
    emit(ptr_fd_, EV_ABS, ABS_X, x);
    emit(ptr_fd_, EV_ABS, ABS_Y, y);
    syn(ptr_fd_);
    cx_ = x;
    cy_ = y;
}

void Input::click(int x, int y, const std::string& button, int clicks) {
    move_to(x, y);
    int code = BTN_LEFT;
    if (button == "right") code = BTN_RIGHT;
    else if (button == "middle") code = BTN_MIDDLE;
    clicks = std::clamp(clicks, 1, 2);
    for (int i = 0; i < clicks; ++i) {
        emit(ptr_fd_, EV_KEY, code, 1);
        syn(ptr_fd_);
        std::this_thread::sleep_for(16ms);
        emit(ptr_fd_, EV_KEY, code, 0);
        syn(ptr_fd_);
        if (i + 1 < clicks) std::this_thread::sleep_for(45ms);
    }
}

void Input::scroll(int dy) {
    dy = std::clamp(dy, -25, 25);
    if (dy == 0) return;
    int dir = dy > 0 ? -1 : 1;  // REL_WHEEL positive is "up"
    for (int i = 0; i < std::abs(dy); ++i) {
        emit(ptr_fd_, EV_REL, REL_WHEEL, dir);
        syn(ptr_fd_);
        std::this_thread::sleep_for(7ms);
    }
}

bool Input::resolve_key(const std::string& raw, int& code, bool& shift) {
    shift = false;
    if (raw.empty()) return false;
    const auto& km = key_names();
    auto it = km.find(lower(raw));
    if (it != km.end()) {
        code = it->second;
        return true;
    }
    if (raw.size() == 1) return ascii_key(static_cast<unsigned char>(raw[0]), code, shift);
    return false;
}

bool Input::parse_combo(const std::string& combo, std::vector<int>& mods, int& keycode, bool& shift,
                        bool& single_modifier, std::string& error) {
    mods.clear();
    shift = false;
    single_modifier = false;
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= combo.size()) {
        size_t plus = combo.find('+', start);
        if (plus == std::string::npos) plus = combo.size();
        std::string tok = rtrim(ltrim(combo.substr(start, plus - start)));
        if (!tok.empty()) parts.push_back(tok);
        if (plus == combo.size()) break;
        start = plus + 1;
    }
    if (parts.empty()) {
        error = "empty key combo";
        return false;
    }

    if (parts.size() == 1) {
        int m = modifier_code(lower(parts[0]));
        if (m) {
            keycode = m;
            single_modifier = true;
        } else if (!resolve_key(parts[0], keycode, shift)) {
            error = "unknown key: " + parts[0];
            return false;
        }
    } else {
        for (size_t i = 0; i + 1 < parts.size(); ++i) {
            int m = modifier_code(lower(parts[i]));
            if (!m) {
                error = "unknown modifier: " + parts[i];
                return false;
            }
            mods.push_back(m);
        }
        if (!resolve_key(parts.back(), keycode, shift)) {
            error = "unknown key: " + parts.back();
            return false;
        }
    }
    error.clear();
    return true;
}

bool Input::validate_key_combo(const std::string& combo, std::string& error) {
    std::vector<int> mods;
    int keycode = 0;
    bool shift = false;
    bool single_modifier = false;
    return parse_combo(combo, mods, keycode, shift, single_modifier, error);
}

std::string Input::key(const std::string& combo) {
    std::vector<int> mods;
    int keycode = 0;
    bool shift = false;
    bool single_modifier = false;
    std::string error;
    if (!parse_combo(combo, mods, keycode, shift, single_modifier, error)) return error;
    if (shift) mods.push_back(KEY_LEFTSHIFT);

    for (int m : mods) {
        emit(kbd_fd_, EV_KEY, m, 1);
        syn(kbd_fd_);
    }
    emit(kbd_fd_, EV_KEY, keycode, 1);
    syn(kbd_fd_);
    int hold = single_modifier ? 45 : 22;
    std::this_thread::sleep_for(std::chrono::milliseconds(hold));
    emit(kbd_fd_, EV_KEY, keycode, 0);
    syn(kbd_fd_);
    for (auto it = mods.rbegin(); it != mods.rend(); ++it) {
        emit(kbd_fd_, EV_KEY, *it, 0);
        syn(kbd_fd_);
    }
    std::this_thread::sleep_for(10ms);
    return "";
}

void Input::type_text(const std::string& text) {
    bool ascii = true;
    for (unsigned char c : text) {
        if (c >= 0x80) { ascii = false; break; }
    }
    if (!ascii) {
        int p[2];
        if (pipe(p) == 0) {
            pid_t pid = fork();
            if (pid == 0) {
                dup2(p[0], STDIN_FILENO);
                close(p[0]);
                close(p[1]);
                execlp("wl-copy", "wl-copy", static_cast<char*>(nullptr));
                _exit(127);
            }
            if (pid > 0) {
                close(p[0]);
                size_t off = 0;
                while (off < text.size()) {
                    ssize_t n = write(p[1], text.data() + off, text.size() - off);
                    if (n > 0) off += static_cast<size_t>(n);
                    else if (errno != EINTR) break;
                }
                close(p[1]);
                for (int i = 0; i < 20; ++i) {
                    int st = 0;
                    if (waitpid(pid, &st, WNOHANG) == pid) { pid = -1; break; }
                    std::this_thread::sleep_for(10ms);
                }
                if (pid > 0) kill(pid, SIGTERM);
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
                key("ctrl+v");
                return;
            }
        }
    }
    for (unsigned char c : text) {
        int code = 0;
        bool shift = false;
        if (!ascii_key(c, code, shift)) continue;
        if (shift) {
            emit(kbd_fd_, EV_KEY, KEY_LEFTSHIFT, 1);
            syn(kbd_fd_);
        }
        emit(kbd_fd_, EV_KEY, code, 1);
        syn(kbd_fd_);
        std::this_thread::sleep_for(std::chrono::microseconds(1800));
        emit(kbd_fd_, EV_KEY, code, 0);
        syn(kbd_fd_);
        if (shift) {
            emit(kbd_fd_, EV_KEY, KEY_LEFTSHIFT, 0);
            syn(kbd_fd_);
        }
        std::this_thread::sleep_for(std::chrono::microseconds(3200));
    }
    std::this_thread::sleep_for(12ms);
}
