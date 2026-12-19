#include "local_llm.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <thread>
#include <unistd.h>
#include <vector>

#include <sys/prctl.h>
#include <sys/wait.h>

#include "proc.hpp"
#include "util.hpp"

namespace {

using namespace std::chrono_literals;

constexpr int kStartupTimeoutMs = 120000;

bool health_ok(const std::string& port) {
    std::string url = "http://127.0.0.1:" + port + "/health";
    ProcResult pr = run_capture({"curl", "-sS", "-m", "1", url}, "", 1500);
    return pr.exit_code == 0 && pr.out.find("\"ok\"") != std::string::npos;
}

std::vector<std::string> server_args(const LocalLlmConfig& cfg) {
    std::vector<std::string> args = {
        cfg.server, "-m", cfg.model,
        "--host", "127.0.0.1", "--port", cfg.port,
        "-c", "4096", "-np", "1", "--jinja", "--temp", "0", "--reasoning", "off",
        "-t", "4", "-tb", "4",
    };
    if (!cfg.mmproj.empty()) {
        args.insert(args.end(), {"-mm", cfg.mmproj});
    }
    if (cfg.device == "none") {
        args.insert(args.end(), {"-dev", "none", "-ngl", "0"});
    } else {
        args.insert(args.end(), {"-dev", cfg.device, "-ngl", cfg.ngl});
    }
    return args;
}

}  // namespace

LocalLlm::~LocalLlm() { stop(); }

bool LocalLlm::launch(std::string& err) {
    if (cfg_.server.empty()) return true;
    if (cfg_.model.empty()) {
        err = "VOX_LLAMA_MODEL is required when VOX_LLAMA_SERVER is set";
        return false;
    }
    if (health_ok(cfg_.port)) {
        klog("LLM external url=http://127.0.0.1:%s/v1 already ready", cfg_.port.c_str());
        ready_ = true;
        return true;
    }

    std::error_code ec;
    std::filesystem::path log_path(cfg_.log_path);
    if (log_path.has_parent_path()) std::filesystem::create_directories(log_path.parent_path(), ec);

    std::vector<std::string> args = server_args(cfg_);
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);

    pid_t pid = fork();
    if (pid < 0) {
        err = std::string("fork: ") + std::strerror(errno);
        return false;
    }
    if (pid == 0) {
        // Kill the server immediately if the app dies, even from SIGKILL or a crash.
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() == 1) _exit(1);
        int in = open("/dev/null", O_RDONLY);
        if (in >= 0) {
            dup2(in, STDIN_FILENO);
            close(in);
        }
        int out = open(cfg_.log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (out >= 0) {
            dup2(out, STDOUT_FILENO);
            dup2(out, STDERR_FILENO);
            close(out);
        }
        execvp(argv[0], argv.data());
        _exit(127);
    }
    pid_ = pid;
    launched_at_ms_ = now_ms();
    return true;
}

bool LocalLlm::wait_ready(std::string& err) {
    if (cfg_.server.empty() || ready_) return true;
    if (pid_ <= 0) {
        err = "local model was not launched";
        return false;
    }

    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kStartupTimeoutMs);
    for (;;) {
        int status = 0;
        if (waitpid(pid_, &status, WNOHANG) == pid_) {
            pid_ = -1;
            int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
            err = "llama-server exited with status " + std::to_string(code) + " (see " + cfg_.log_path + ")";
            return false;
        }
        if (health_ok(cfg_.port)) break;
        if (std::chrono::steady_clock::now() >= deadline) {
            err = "llama-server did not become ready within " + std::to_string(kStartupTimeoutMs / 1000) +
                  "s (see " + cfg_.log_path + ")";
            stop();
            return false;
        }
        std::this_thread::sleep_for(150ms);
    }
    ready_ = true;
    klog("LLM ready url=http://127.0.0.1:%s/v1 ms=%.0f pid=%d model=%s", cfg_.port.c_str(),
         now_ms() - launched_at_ms_, static_cast<int>(pid_), cfg_.model.c_str());
    return true;
}

bool LocalLlm::start(std::string& err) { return launch(err) && wait_ready(err); }

void LocalLlm::stop() {
    if (pid_ <= 0) return;
    int status = 0;
    kill(pid_, SIGTERM);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (std::chrono::steady_clock::now() < deadline) {
        if (waitpid(pid_, &status, WNOHANG) == pid_) {
            pid_ = -1;
            ready_ = false;
            klog("LLM stopped");
            return;
        }
        std::this_thread::sleep_for(20ms);
    }
    kill(pid_, SIGKILL);
    waitpid(pid_, &status, 0);
    pid_ = -1;
    ready_ = false;
    klog("LLM killed");
}
