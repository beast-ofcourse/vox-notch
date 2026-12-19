#include "session_log.hpp"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <system_error>
#include <unistd.h>

#include "util.hpp"

#ifndef VOX_SESSION_DIR_DEFAULT
#define VOX_SESSION_DIR_DEFAULT ""
#endif

namespace {

std::string state_dir() {
    const char* state = std::getenv("XDG_STATE_HOME");
    if (state && *state) return std::string(state) + "/vox-notch/sessions";
    const char* home = std::getenv("HOME");
    if (home && *home) return std::string(home) + "/.local/state/vox-notch/sessions";
    return "/tmp/vox-notch-sessions";
}

std::string pick_dir(bool& fallback) {
    fallback = false;
    const char* override = std::getenv("VOX_SESSION_DIR");
    if (override && *override) return override;
    std::string repo = VOX_SESSION_DIR_DEFAULT;
    if (!repo.empty()) return repo;
    fallback = true;
    return state_dir();
}

std::string file_stamp() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y%m%d-%H%M%S", &tm);
    return buf;
}

}  // namespace

SessionLog::~SessionLog() { close(); }

bool SessionLog::open(const std::string& backend, const std::string& model, std::string* err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (file_) return true;
    backend_ = backend;
    model_ = model;
    started_ms_ = now_ms();
    seq_ = 0;

    bool fallback = false;
    std::string dir = pick_dir(fallback);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec && !fallback) {
        dir = state_dir();
        fallback = true;
        ec.clear();
        std::filesystem::create_directories(dir, ec);
    }
    if (ec) {
        if (err) *err = "cannot create " + dir + ": " + ec.message();
        return false;
    }

    path_ = dir + "/session-" + file_stamp() + "-" + std::to_string(getpid()) + ".jsonl";
    file_ = std::fopen(path_.c_str(), "a");
    if (!file_) {
        if (err) *err = "cannot open " + path_;
        path_.clear();
        return false;
    }

    nlohmann::json start = {{"backend", backend},
                            {"model", model},
                            {"pid", getpid()},
                            {"fallback_dir", fallback},
                            {"started_epoch_ms",
                             std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count()}};
    write_locked("session_start", start);
    return true;
}

void SessionLog::write_locked(const std::string& kind, nlohmann::json& fields) {
    if (!file_) return;
    nlohmann::json entry = fields.is_object() ? fields : nlohmann::json{{"value", fields}};
    entry["kind"] = kind;
    entry["seq"] = seq_++;
    entry["t_ms"] = static_cast<long long>(now_ms() - started_ms_);
    if (!backend_.empty()) entry["backend"] = backend_;
    std::string line = entry.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    line.push_back('\n');
    std::fwrite(line.data(), 1, line.size(), file_);
    std::fflush(file_);
}

void SessionLog::event(const std::string& kind, nlohmann::json fields) {
    std::lock_guard<std::mutex> lk(mu_);
    write_locked(kind, fields);
}

void SessionLog::close() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!file_) return;
    nlohmann::json end = {{"backend", backend_}, {"model", model_}};
    write_locked("session_end", end);
    std::fclose(file_);
    file_ = nullptr;
}

bool SessionLog::enabled() const {
    std::lock_guard<std::mutex> lk(mu_);
    return file_ != nullptr;
}

std::string SessionLog::path() const {
    std::lock_guard<std::mutex> lk(mu_);
    return path_;
}
