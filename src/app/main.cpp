#include "net/listener.hpp"
#include "notify/redis_notifier.hpp"
#include "app/lab.hpp"
#include "auth/mysql_users.hpp"
#include "message/mysql_message_store.hpp"
#include "message/sync_inbox.hpp"
#include "friends/friend_service.hpp"
#include "groups/group_service.hpp"
#include "storage/mysql_runtime.hpp"
#include <boost/asio/signal_set.hpp>
#include <charconv>
#include <csignal>
#include <exception>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace relayim::net;

struct Options {
    unsigned short port = 9101;
    unsigned threads = 4;
    Limits limits;
    bool auth = false;
    std::string node = "A";
    std::string redis_socket;
};

Options parse(int argc, char** argv)
{
    Options options;
    auto& limits = options.limits;
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 == argc) throw std::invalid_argument("missing value");
        const std::string_view key(argv[i]), arg(argv[i + 1]);
        if (key == "--node" && (arg == "A" || arg == "B")) {
            options.node = arg;
            continue;
        }
        if (key == "--redis-socket") {
            if (arg.empty() || arg.front() != '/' || arg.size() > 107)
                throw std::invalid_argument("invalid Redis socket path");
            options.redis_socket = arg;
            continue;
        }
        unsigned value = 0;
        const auto end = arg.data() + arg.size();
        auto result = std::from_chars(arg.data(), end, value);
        if (result.ec != std::errc{} || result.ptr != end || (!value && key != "--port")) {
            throw std::invalid_argument("invalid value");
        }
        if (key == "--port" && value <= 65535) options.port = static_cast<unsigned short>(value);
        else if (key == "--threads" && value <= 64) options.threads = value;
        else if (key == "--auth" && value == 1) options.auth = true;
        else if (key == "--idle-ms") limits.idle = std::chrono::milliseconds(value);
        else if (key == "--frame-ms") limits.frame = std::chrono::milliseconds(value);
        else if (key == "--drain-ms") limits.drain = std::chrono::milliseconds(value);
        else if (key == "--session-bytes") limits.session_bytes = value;
        else if (key == "--node-bytes") limits.node_bytes = value;
        else if (key == "--max-connections") limits.max_connections = value;
        else if (key == "--accept-per-sec") limits.accept_per_sec = value;
        else throw std::invalid_argument("unknown option or out of range");
    }
    if (!options.redis_socket.empty() && !options.auth)
        throw std::invalid_argument("Redis requires --auth 1");
    return options;
}

struct LabAuth {
    static boost::mysql::pool_params params()
    {
        auto config = relayim::lab::pool_params();
        config.max_size = 4;
        return config;
    }

    explicit LabAuth(boost::asio::io_context& io) : runtime(io.get_executor(), params(), 32) {}

    relayim::storage::MySqlRuntime runtime;
    relayim::auth::MySqlUsers users{runtime};
    relayim::auth::CpuPool cpu{2, 8};
    relayim::auth::AuthService service{cpu, users};
    relayim::message::MySqlMessageStore store{runtime};
    relayim::message::SendMessage messages{store};
    relayim::message::SyncInbox inbox{runtime};
    relayim::friends::FriendService friends{runtime};
    relayim::groups::GroupService groups{runtime};
};

class ServerApp {
public:
    explicit ServerApp(const Options& options)
        : auth_(options.auth ? std::make_unique<LabAuth>(io_) : nullptr),
          directory_(std::make_shared<SessionDirectory>(options.limits.node_bytes, options.node,
              [this](std::int64_t uid) { if (redis_) redis_->publish(uid); })),
          redis_(options.redis_socket.empty() ? nullptr :
              std::make_unique<relayim::notify::RedisNotifier>(io_, options.redis_socket,
                  [directory = directory_](std::int64_t uid) { directory->notify_local(uid); })),
          listener_(std::make_shared<Listener>(io_, options.port, directory_, options.limits,
                                               auth_ ? &auth_->service : nullptr,
                                               auth_ ? &auth_->messages : nullptr,
                                               auth_ ? &auth_->inbox : nullptr,
                                               auth_ ? &auth_->friends : nullptr,
                                               auth_ ? &auth_->groups : nullptr)),
          threads_(options.threads)
    {
    }

    int run() {
        signals_.async_wait([this](boost::system::error_code ec, int) {
            if (ec) return;
            listener_->stop([this] {
                if (redis_) redis_->stop();
                if (auth_) auth_->runtime.stop();
            });
        });
        if (redis_) redis_->start();
        listener_->start();
        std::vector<std::thread> workers;
        workers.reserve(threads_ - 1);
        try {
            for (unsigned i = 1; i < threads_; ++i) {
                workers.emplace_back([this] { run_io(); });
            }
            std::cout << "listening=127.0.0.1:" << listener_->port()
                      << " threads=" << threads_ << std::endl;
            run_io();
        } catch (...) {
            io_.stop(); // 启动或运行异常，先回收已创建的线程
            for (auto& thread : workers) thread.join();
            throw;
        }
        for (auto& thread : workers) thread.join();
        if (failure_) std::rethrow_exception(failure_);
        for (const auto& cid : directory_->pending_keys())
            std::cout << "drain_timeout pending_cid=" << cid << '\n';
        if (redis_) redis_->report(std::cout);
        std::cout << "closed=" << directory_->closed() << " timeouts=" << directory_->timeouts()
                  << " rejected=" << directory_->rejected() << " overloads=" << directory_->overloads()
                  << " logins=" << directory_->logins()
                  << " active=" << directory_->size() << " bytes=" << directory_->bytes() << '\n';
        return directory_->size() == 0 && directory_->bytes() == 0 ? 0 : 1;
    }

private:
    void run_io() {
        try {
            io_.run();
        } catch (...) {
            // 不让异常越过 std::thread 入口。主线程 join 后统一报告首次失败。
            std::call_once(failed_, [this] { failure_ = std::current_exception(); });
            io_.stop();
        }
    }

    std::once_flag failed_;
    std::exception_ptr failure_;
    boost::asio::io_context io_;
    boost::asio::signal_set signals_{io_, SIGINT, SIGTERM};
    std::unique_ptr<LabAuth> auth_;
    std::shared_ptr<SessionDirectory> directory_;
    std::unique_ptr<relayim::notify::RedisNotifier> redis_;
    std::shared_ptr<Listener> listener_;
    const unsigned threads_;
};
} // namespace

int main(int argc, char** argv)
{
    try {
        return ServerApp(parse(argc, argv)).run();
    } catch (const std::exception& error) {
        std::cerr << "relay-server: " << error.what() << '\n';
        return 1;
    }
}
