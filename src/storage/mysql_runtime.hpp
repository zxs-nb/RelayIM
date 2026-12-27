#pragma once

#include <boost/asio/any_io_executor.hpp>
#include <boost/mysql/connection_pool.hpp>
#include <chrono>
#include <functional>
#include <memory>

namespace relayim::storage {

using Clock = std::chrono::steady_clock;

enum class DbStatus { ok, busy, unavailable, failed, unknown };

struct DbError {
    DbStatus status = DbStatus::ok;
    boost::system::error_code cause;
};

// 运行时和连接由同一个 strand 串行驱动。租约只能在其执行器上使用和释放。
class MySqlRuntime {
public:
    using AcquireHandler = std::function<void(DbError, boost::mysql::pooled_connection)>;

    MySqlRuntime(boost::asio::any_io_executor executor, boost::mysql::pool_params params,
                 std::size_t max_pending);
    ~MySqlRuntime();
    MySqlRuntime(const MySqlRuntime&) = delete;
    MySqlRuntime& operator=(const MySqlRuntime&) = delete;

    // 队列已满则立即返回 false，等价于 BUSY，此时不调用 handler。
    // 接受后恰好回调一次。deadline 包含 post 里的等待。
    bool async_acquire(Clock::time_point deadline, AcquireHandler handler);

    // 停止池及待租借请求。在途租约持有者仍须完成操作后归还连接。
    void stop();

private:
    struct State;
    const std::shared_ptr<State> state_;
};

} // namespace relayim::storage
