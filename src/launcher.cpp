#include "launcher.hpp"

#include <cerrno>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace std::chrono_literals;

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

int run_launcher(const std::vector<std::string>& argv, int timeout_ms) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        setsid();
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        std::vector<char*> args;
        for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(127);
    }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    int status = 0;
    for (;;) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            if (WIFEXITED(status)) return WEXITSTATUS(status);
            return 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
        }
        if (r < 0 && errno != EINTR) return -1;
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            return -1;
        }
        std::this_thread::sleep_for(5ms);
    }
}

bool spawn_detached(const std::vector<std::string>& argv, std::string* err = nullptr) {
    int ep[2];
    if (pipe2(ep, O_CLOEXEC) != 0) {
        if (err) *err = std::strerror(errno);
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (err) *err = std::strerror(errno);
        close(ep[0]);
        close(ep[1]);
        return false;
    }
    if (pid == 0) {
        close(ep[0]);
        setsid();
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        std::vector<char*> args;
        for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        int e = errno;
        ssize_t ig = write(ep[1], &e, sizeof e);
        (void)ig;
        _exit(127);
    }
    close(ep[1]);
    int child_errno = 0;
    ssize_t n;
    do {
        n = read(ep[0], &child_errno, sizeof child_errno);
    } while (n < 0 && errno == EINTR);
    close(ep[0]);
    if (n > 0) {
        int st;
        waitpid(pid, &st, 0);
        if (err) *err = std::strerror(child_errno);
        return false;
    }
    return true;
}

}  // namespace

std::string launch_app_target(const std::string& raw) {
    std::string target = raw;
    size_t a = 0;
    while (a < target.size() && std::isspace(static_cast<unsigned char>(target[a]))) ++a;
    size_t b = target.size();
    while (b > a && std::isspace(static_cast<unsigned char>(target[b - 1]))) --b;
    target = target.substr(a, b - a);
    if (target.empty()) return "error: target is required";
    std::string low = lower(target);
    bool ok = false;
    std::string how;
    std::string last_err;

    if (low.rfind("http://", 0) == 0 || low.rfind("https://", 0) == 0 || low.rfind("www.", 0) == 0) {
        std::string url = low.rfind("www.", 0) == 0 ? "https://" + target : target;
        ok = spawn_detached({"xdg-open", url}, &last_err);
        how = "xdg-open";
    } else {
        static const std::map<std::string, std::string> aliases = {
            {"calculator", "org.kde.kcalc"}, {"calc", "org.kde.kcalc"}, {"kcalc", "org.kde.kcalc"},
            {"terminal", "org.kde.konsole"}, {"konsole", "org.kde.konsole"}, {"console", "org.kde.konsole"},
            {"shell", "org.kde.konsole"},
            {"files", "org.kde.dolphin"}, {"file manager", "org.kde.dolphin"},
            {"filemanager", "org.kde.dolphin"}, {"dolphin", "org.kde.dolphin"}, {"explorer", "org.kde.dolphin"},
            {"settings", "systemsettings"}, {"system settings", "systemsettings"},
            {"browser", "brave-browser"}, {"web browser", "brave-browser"}, {"brave", "brave-browser"},
            {"internet", "brave-browser"},
        };
        auto it = aliases.find(low);
        if (it != aliases.end()) target = it->second;
        int rc = run_launcher({"gtk-launch", target}, 1500);
        if (rc == 0) {
            ok = true;
            how = "gtk-launch";
        } else {
            last_err = "gtk-launch exit " + std::to_string(rc);
            std::string werr;
            if (spawn_detached({target}, &werr)) {
                ok = true;
                how = "exec";
            } else {
                last_err += "; exec: " + werr;
            }
        }
    }
    if (!ok) return "error: could not launch '" + raw + "'" + (last_err.empty() ? "" : ": " + last_err);

    std::this_thread::sleep_for(280ms);
    return "ok: launched " + raw + " via " + how;
}
