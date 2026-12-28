#include "notify/redis_notifier.hpp"
#include "notify/hint_queue.hpp"
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/redis/connection.hpp>
#include <boost/redis/response.hpp>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <ostream>
#include <string_view>
#include <utility>
#include <vector>

namespace relayim::notify {
namespace asio = boost::asio;
namespace redis = boost::redis;
using boost::system::error_code;
using namespace std::chrono_literals;

namespace {
constexpr std::string_view channel = "relay.v1.changed";

// async_receive2 唤醒时，解析器可能已开始下一条。只有 on_done 能提交整条响应。
struct PushBuffer {
    struct Push {
        std::array<redis::resp3::node, 4> nodes;
        std::size_t size = 0;
        bool error = false;
    };

    Push current;
    std::vector<Push> ready;
};

struct PushAdapter {
    PushBuffer& buffer;

    void on_init() { buffer.current = {}; }

    void on_node(const redis::resp3::node_view& node, error_code&)
    {
        using redis::resp3::type;
        auto& push = buffer.current;
        if (node.data_type == type::simple_error || node.data_type == type::blob_error)
            push.error = true;

        // 固定频道、消息类型和十进制 uid 均不超过 19 字节。越界仍读到整条结束。
        auto index = push.size++;
        if (index < push.nodes.size() && node.value.size() <= 19 && !push.error)
            push.nodes[index] = {node.data_type, node.aggregate_size, node.depth, std::string(node.value)};
    }

    void on_done() { buffer.ready.push_back(std::move(buffer.current)); }
};

PushAdapter boost_redis_adapt(PushBuffer& buffer) noexcept { return {buffer}; }

redis::logger count_errors(std::size_t& errors)
{
    // 仅统计库错误事件，避免输出 Redis 原始诊断及连接信息。
    return {redis::logger::level::err, [&errors](auto, auto) { ++errors; }};
}
} // namespace

struct RedisNotifier::Impl {
    Impl(asio::io_context& io, std::string socket, Deliver callback)
        : deliver(std::move(callback)),
          publisher(asio::make_strand(io), count_errors(pub_errors)),
          subscriber(asio::make_strand(io), count_errors(sub_errors))
    {
        config.unix_socket = std::move(socket);
        config.reconnect_wait_interval = 250ms;
        config.health_check_interval = 1s;
        config.max_read_size = 65536;
        config.use_setup = true; // 默认 setup 已有 HELLO 3。
    }

    void start()
    {
        asio::post(publisher.get_executor(), [this] {
            publisher.async_run(config, [this](error_code) {
                if (!pub_stopped) ++pub_errors;
            });
        });
        asio::post(subscriber.get_executor(), [this] {
            auto setup = config;
            // 每次建连都执行订阅，包括首次启动时 Redis 不可用的情况。
            setup.setup.subscribe({channel});
            subscriber.set_receive_response(pushes);
            subscriber.async_run(setup, [this](error_code) {
                if (!sub_stopped) {
                    ++sub_errors;
                    sub_stopped = true;
                    subscriber.cancel();
                }
            });
            receive();
        });
    }

    void publish(std::int64_t uid)
    {
        switch (queue.push(uid)) {
        case HintQueue::Result::wake:
            asio::post(publisher.get_executor(), [this] { next(); });
            break;
        case HintQueue::Result::merged: ++merged; break;
        case HintQueue::Result::full: ++dropped; break;
        default: break;
        }
    }

    void next()
    {
        auto uid = queue.pop();
        if (!uid) return;
        request.clear();
        request.push("PUBLISH", channel, *uid);
        reply = {};
        publisher.async_exec(request, reply, asio::cancel_after(500ms,
            [this](error_code ec, std::size_t) {
                if (pub_stopped) return;
                auto& count = std::get<0>(reply);
                if (ec || !count || count.value() <= 0) ++publish_failures;
                else ++published;
                next();
            }));
    }

    void receive()
    {
        subscriber.async_receive2([this](error_code ec) {
            if (sub_stopped) return;
            if (ec) ++sub_errors;
            for (const auto& push : pushes.ready) {
                if (push.error) ++sub_errors;
                else if (!consume(push.nodes.data(), push.size)) ++invalid;
            }
            pushes.ready.clear();
            receive();
        });
    }

    bool consume(const redis::resp3::node* n, std::size_t size)
    {
        using redis::resp3::type;
        if (size != 4 || n[0].data_type != type::push || n[0].aggregate_size != 3 ||
            n[1].data_type != type::blob_string || n[2].data_type != type::blob_string ||
            n[2].value != channel) return false;
        if (n[1].value == "subscribe" && n[3].data_type == type::number) {
            ++subscriptions;
            return true;
        }
        if (n[1].value != "message" || n[3].data_type != type::blob_string) return false;
        const auto& data = n[3].value;
        if (data.empty() || data.front() == '0' || data.size() > 19) return false;
        std::int64_t uid = 0;
        auto end = data.data() + data.size();
        auto parsed = std::from_chars(data.data(), end, uid);
        if (parsed.ec != std::errc{} || parsed.ptr != end || uid <= 0) return false;
        ++received;
        deliver(uid);
        return true;
    }

    void stop()
    {
        queue.stop();
        asio::post(publisher.get_executor(), [this] {
            pub_stopped = true;
            publisher.cancel();
        });
        asio::post(subscriber.get_executor(), [this] {
            sub_stopped = true;
            subscriber.cancel(); // all 同时取消 async_receive2、重连和 run。
        });
    }

    Deliver deliver;
    HintQueue queue{256};
    std::atomic<std::size_t> merged{0}, dropped{0};
    redis::config config;
    // 除入口队列与原子计数外，各连接状态仅由自己的 strand 操作。
    bool pub_stopped = false, sub_stopped = false;
    std::size_t published = 0, publish_failures = 0, pub_errors = 0;
    std::size_t subscriptions = 0, received = 0, invalid = 0, sub_errors = 0;
    redis::request request;
    redis::response<std::int64_t> reply;
    PushBuffer pushes;
    redis::connection publisher, subscriber;
};

RedisNotifier::RedisNotifier(asio::io_context& io, std::string socket, Deliver deliver)
    : impl_(std::make_unique<Impl>(io, std::move(socket), std::move(deliver))) {}
RedisNotifier::~RedisNotifier() = default;
void RedisNotifier::start() { impl_->start(); }
void RedisNotifier::publish(std::int64_t uid) { impl_->publish(uid); }
void RedisNotifier::stop() { impl_->stop(); }

void RedisNotifier::report(std::ostream& out) const
{
    const auto& state = *impl_;
    out << "published=" << state.published << " publish_failures=" << state.publish_failures
        << " pub_errors=" << state.pub_errors << " merged=" << state.merged
        << " dropped=" << state.dropped << " subscriptions=" << state.subscriptions
        << " received=" << state.received << " invalid=" << state.invalid
        << " sub_errors=" << state.sub_errors << '\n';
}
} // namespace relayim::notify
