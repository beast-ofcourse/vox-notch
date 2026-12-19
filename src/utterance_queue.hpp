#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

// Bounded FIFO of detected utterances handed from the always-on capture thread
// to the task worker. push returns false when the queue is closed or the oldest
// item had to be dropped to make room.
class UtteranceQueue {
public:
    explicit UtteranceQueue(size_t capacity) : capacity_(capacity) {}

    bool push(std::vector<int16_t> pcm) {
        bool kept_all = true;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (closed_) return false;
            if (capacity_ > 0 && items_.size() >= capacity_) {
                items_.pop_front();
                kept_all = false;
            }
            items_.push_back(std::move(pcm));
        }
        cv_.notify_one();
        return kept_all;
    }

    bool pop(std::vector<int16_t>& out) {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait(lk, [this] { return closed_ || !items_.empty(); });
        if (closed_ || items_.empty()) return false;
        out = std::move(items_.front());
        items_.pop_front();
        return true;
    }

    void close() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            closed_ = true;
        }
        cv_.notify_all();
    }

private:
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::vector<int16_t>> items_;
    size_t capacity_;
    bool closed_ = false;
};
