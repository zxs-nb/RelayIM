#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace relayim::net {

class Session;

class ByteBudget {
public:
    explicit ByteBudget(std::size_t limit) : limit_(limit) {}
    bool reserve(std::size_t n) {
        auto used = used_.load();
        while (n <= limit_ - used) {
            if (used_.compare_exchange_weak(used, used + n)) return true;
        }
        return false;
    }
    void release(std::size_t n) { used_ -= n; }
    std::size_t bytes() const { return used_.load(); }

private:
    const std::size_t limit_;
    std::atomic<std::size_t> used_{0};
};

// 匿名阶段只有单调递增的连接编号，不接受客户端提供的身份。
class SessionDirectory {
public:
    using Publish = std::function<void(std::int64_t)>;
    explicit SessionDirectory(std::size_t bytes, std::string node = "A", Publish publish = {})
        : budget_(std::make_shared<ByteBudget>(bytes)), node_(std::move(node)),
          publish_(std::move(publish)) {}

    const std::string& node() const { return node_; }
    void committed(std::int64_t uid);
    void notify_local(std::int64_t uid);

    void add(std::uint64_t id, const std::shared_ptr<Session>& session);
    bool bind_user(std::uint64_t id, std::int64_t uid);
    void remove(std::uint64_t id);
    // 监听器停止接入后登记一次，最后一个会话注销时在锁外执行。
    void when_empty(std::function<void()> done);
    std::vector<std::weak_ptr<Session>> snapshot(std::int64_t uid = 0);
    std::size_t size() const;
    std::size_t bytes() const { return budget_->bytes(); }

    const std::shared_ptr<ByteBudget>& budget() const { return budget_; }

    void record_pending(std::string cid);
    std::vector<std::string> pending_keys() const;
    void record_timeout() { ++timeouts_; }
    void record_rejection() { ++rejected_; }
    void record_overload() { ++overloads_; }
    std::size_t logins() const { return logins_.load(); }
    std::size_t closed() const { return closed_.load(); }
    std::size_t timeouts() const { return timeouts_.load(); }
    std::size_t rejected() const { return rejected_.load(); }
    std::size_t overloads() const { return overloads_.load(); }

private:
    const std::shared_ptr<ByteBudget> budget_;
    const std::string node_;
    const Publish publish_;
    std::atomic<std::size_t> logins_{0}, closed_{0}, timeouts_{0}, rejected_{0}, overloads_{0};
    mutable std::mutex mutex_;
    std::function<void()> drained_;
    std::vector<std::string> pending_; // 摘除监听后，每个会话至多一条
    struct Entry {
        std::weak_ptr<Session> session;
        std::int64_t uid = 0;
    };
    std::unordered_map<std::uint64_t, Entry> sessions_;
};

} // namespace relayim::net
