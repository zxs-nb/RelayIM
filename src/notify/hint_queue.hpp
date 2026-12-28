#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <unordered_set>

namespace relayim::notify {

// 在提交回调线程入队。只有从空闲变为活跃的调用方需要 post。
class HintQueue {
public:
    enum class Result { wake, queued, merged, full, closed };

    explicit HintQueue(std::size_t limit) : limit_(limit) {}

    Result push(std::int64_t uid)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_) return Result::closed;
        if (pending_.count(uid)) return Result::merged;
        if (pending_.size() >= limit_) return Result::full;
        pending_.insert(uid);
        order_.push_back(uid);
        if (active_) return Result::queued;
        active_ = true;
        return Result::wake;
    }

    // 唯一消费者在发起 PUBLISH 前摘掉 uid，后续提交可重新排队。
    std::optional<std::int64_t> pop()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (order_.empty()) {
            active_ = false;
            return std::nullopt;
        }
        auto uid = order_.front();
        order_.pop_front();
        pending_.erase(uid);
        return uid;
    }

    void stop()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
        order_.clear();
        pending_.clear();
    }

private:
    const std::size_t limit_;
    std::mutex mutex_;
    std::deque<std::int64_t> order_;
    std::unordered_set<std::int64_t> pending_;
    bool active_ = false, closed_ = false;
};

} // namespace relayim::notify
