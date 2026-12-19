#pragma once

#include <cstdio>
#include <mutex>
#include <string>

#include <nlohmann/json.hpp>

// Append-only JSONL record of one VoxNotch session. Events are flushed as they
// are written so a crash still leaves a usable transcript.
class SessionLog {
public:
    SessionLog() = default;
    ~SessionLog();
    SessionLog(const SessionLog&) = delete;
    SessionLog& operator=(const SessionLog&) = delete;

    bool open(const std::string& backend, const std::string& model, std::string* err = nullptr);
    void event(const std::string& kind, nlohmann::json fields = nlohmann::json::object());
    void close();
    bool enabled() const;
    std::string path() const;

private:
    void write_locked(const std::string& kind, nlohmann::json& fields);

    mutable std::mutex mu_;
    FILE* file_ = nullptr;
    std::string path_;
    std::string backend_;
    std::string model_;
    double started_ms_ = 0;
    unsigned long long seq_ = 0;
};
