#pragma once

#include "storage/mysql_runtime.hpp"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <utility>

namespace relayim::bench {

// 随池状态释放，所有回调结束后汇总。仅由 bench_server 编译。
class PoolMetrics {
public:
    storage::MySqlRuntime::AcquireHandler timed(storage::MySqlRuntime::AcquireHandler handler,
                                               std::size_t pending)
    {
        record_max(peak_, pending);
        return [this, start = storage::Clock::now(), handler = std::move(handler)](
                   storage::DbError error, boost::mysql::pooled_connection lease) {
            auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                storage::Clock::now() - start).count();
            ++count_;
            total_ += elapsed;
            record_max(longest_, elapsed);
            handler(error, std::move(lease));
        };
    }

    ~PoolMetrics()
    {
        std::cout << "pool_count=" << count_ << " pool_total_ns=" << total_
                  << " pool_max_ns=" << longest_ << " pool_peak=" << peak_ << '\n';
    }

private:
    static void record_max(std::atomic<std::uint64_t>& value, std::uint64_t candidate)
    {
        auto old = value.load();
        while (old < candidate && !value.compare_exchange_weak(old, candidate)) {}
    }

    std::atomic<std::uint64_t> count_{0}, total_{0}, longest_{0}, peak_{0};
};

} // namespace relayim::bench
