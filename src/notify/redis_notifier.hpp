#pragma once

#include <boost/asio/io_context.hpp>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <memory>
#include <string>

namespace relayim::notify {

// ServerApp 在 run 前启动，所有 I/O 线程退出后再读取统计和析构。
class RedisNotifier {
public:
    using Deliver = std::function<void(std::int64_t)>;
    RedisNotifier(boost::asio::io_context& io, std::string socket, Deliver deliver);
    ~RedisNotifier();
    void start();
    void publish(std::int64_t uid);
    void stop();
    void report(std::ostream& out) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace relayim::notify
