#include "storage/mysql_runtime.hpp"
#ifdef RELAYIM_BENCH_METRICS
#include "pool_metrics.hpp"
#endif

#include <boost/asio/cancel_at.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/mysql/client_errc.hpp>
#include <atomic>
#include <stdexcept>

namespace relayim::storage {
namespace asio = boost::asio;
namespace mysql = boost::mysql;

struct MySqlRuntime::State {
    State(asio::any_io_executor executor, mysql::pool_params params, std::size_t limit)
        : strand(asio::make_strand(executor)), pool(strand, configure(std::move(params))),
          max_pending(limit)
    {
        if (!limit) throw std::invalid_argument("max_pending must be positive");
    }

    static mysql::pool_params configure(mysql::pool_params params)
    {
        params.thread_safe = true;
        params.connection_executor = {};
        params.multi_queries = false;
        return params;
    }

    asio::strand<asio::any_io_executor> strand;
    mysql::connection_pool pool;
    std::atomic<std::size_t> pending{0};
    std::atomic<bool> stopping{false};
    const std::size_t max_pending;
#ifdef RELAYIM_BENCH_METRICS
    bench::PoolMetrics metrics;
#endif
};

MySqlRuntime::MySqlRuntime(asio::any_io_executor executor, mysql::pool_params params,
                           std::size_t max_pending)
    : state_(std::make_shared<State>(executor, std::move(params), max_pending))
{
    state_->pool.async_run(asio::detached);
}

MySqlRuntime::~MySqlRuntime()
{
    stop();
}

void MySqlRuntime::stop()
{
    if (!state_->stopping.exchange(true)) state_->pool.cancel();
}

bool MySqlRuntime::async_acquire(Clock::time_point deadline, AcquireHandler handler)
{
    auto state = state_;
    auto pending = state->pending.load();
    do {
        if (pending == state->max_pending) return false;
    } while (!state->pending.compare_exchange_weak(pending, pending + 1));

    try {
#ifdef RELAYIM_BENCH_METRICS
        handler = state->metrics.timed(std::move(handler), pending + 1);
#endif
        asio::post(state->strand, [state, deadline, handler = std::move(handler)]() mutable {
            if (state->stopping || Clock::now() >= deadline) {
                --state->pending;
                if (state->stopping) {
                    handler({DbStatus::unavailable, mysql::client_errc::pool_cancelled}, {});
                } else {
                    handler({DbStatus::busy, asio::error::timed_out}, {});
                }
                return;
            }
            state->pool.async_get_connection(asio::cancel_at(deadline,
                [state, deadline, handler = std::move(handler)](
                    mysql::error_code ec, mysql::pooled_connection lease) {
                    --state->pending;
                    if (state->stopping) {
                        lease = {};
                        handler({DbStatus::unavailable, mysql::client_errc::pool_cancelled}, {});
                    } else if (ec == mysql::client_errc::no_connection_available ||
                        (!ec && Clock::now() >= deadline)) {
                        lease = {};
                        handler({DbStatus::busy, asio::error::timed_out}, {});
                    } else {
                        handler({ec ? DbStatus::unavailable : DbStatus::ok, ec}, std::move(lease));
                    }
                }));
        });
    } catch (...) {
        --state->pending;
        throw;
    }
    return true;
}

} // namespace relayim::storage
