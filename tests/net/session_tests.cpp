#define BOOST_TEST_MODULE relayim_network
#include <boost/test/unit_test.hpp>

#include "net/session.hpp"
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <algorithm>
#include <iostream>
#include <thread>
#include <vector>

using namespace relayim::net;
namespace asio = boost::asio;
using tcp = asio::ip::tcp;

namespace {

// 只保存裸视图和完成回调。帧必须由真实的 Session 写链保活。
struct HeldWrite {
    asio::const_buffer view;
    std::deque<Session::Done> pending;
    std::size_t peak = 0;
    int writes = 0;

    Session::Writer writer() {
        return [this](asio::const_buffer data, Session::Done done) {
            view = data;
            pending.push_back(std::move(done));
            peak = std::max(peak, pending.size());
            ++writes;
        };
    }

    std::string bytes() const {
        return {static_cast<const char*>(view.data()), view.size()};
    }

    void complete(boost::system::error_code ec = {}) {
        BOOST_REQUIRE_EQUAL(pending.size(), 1u);
        auto done = std::move(pending.front());
        pending.pop_front();
        done(ec);
    }
};

struct Fixture {
    asio::io_context io;
    tcp::acceptor acceptor{io, {asio::ip::address_v4::loopback(), 0}};
    std::vector<tcp::socket> clients;
    HeldWrite held;
    const std::string first = *relayim::protocol::FrameCodec::encode("one");
    const std::string second = *relayim::protocol::FrameCodec::encode("two");
    std::shared_ptr<SessionDirectory> directory = std::make_shared<SessionDirectory>(21);

    std::shared_ptr<Session> connect(std::size_t limit = 14) {
        clients.emplace_back(io);
        clients.back().connect(acceptor.local_endpoint());
        Limits limits;
        limits.session_bytes = limit;
        limits.drain = std::chrono::milliseconds(100);
        auto s = std::make_shared<Session>(acceptor.accept(), clients.size(), directory,
                                           limits, held.writer());
        directory->add(clients.size(), s);
        s->start();
        poll();
        return s;
    }

    void poll() {
        if (io.stopped()) io.restart();
        io.poll();
    }
};

} // namespace

BOOST_FIXTURE_TEST_CASE(stop_keeps_inflight_until_late_callback, Fixture)
{
    auto s = connect();
    BOOST_REQUIRE(s->send(first));
    BOOST_REQUIRE(s->send(second));
    BOOST_TEST(directory->bytes() == 14u); // 尚未执行任何 post
    poll();
    BOOST_TEST(held.peak == 1u);
    s->stop();
    s->stop();
    poll();
    BOOST_TEST(directory->size() == 0u);
    BOOST_TEST(directory->closed() == 1u);
    BOOST_TEST(!s->send(first));
    s.reset();
    BOOST_REQUIRE_EQUAL(directory->bytes(), first.size());
    BOOST_TEST(held.bytes() == first);
    held.complete(); // 成功回调也不能重新拉起队列
    poll();
    BOOST_TEST(held.writes == 1);
    BOOST_TEST(directory->bytes() == 0u);
}

BOOST_FIXTURE_TEST_CASE(fifo_then_write_error, Fixture)
{
    auto s = connect();
    BOOST_REQUIRE(s->send(first));
    BOOST_REQUIRE(s->send(second));
    poll();
    BOOST_TEST(held.bytes() == first);
    held.complete();
    poll();
    BOOST_TEST(held.bytes() == second);
    BOOST_TEST(directory->bytes() == second.size());
    BOOST_REQUIRE(s->send(first));
    poll();
    held.complete(asio::error::broken_pipe);
    poll();
    BOOST_TEST(held.peak == 1u);
    BOOST_TEST(held.writes == 2);
    BOOST_TEST(directory->closed() == 1u);
    BOOST_TEST(directory->bytes() == 0u);
}

BOOST_FIXTURE_TEST_CASE(slow_peer_and_concurrent_posts, Fixture)
{
    auto s = connect();
    BOOST_REQUIRE(s->send(first));
    poll();
    std::atomic<int> accepted{0};
    std::vector<std::thread> producers;
    for (int i = 0; i < 4; ++i) {
        producers.emplace_back([&] {
            for (int j = 0; j < 100; ++j) {
                if (s->send(second)) ++accepted;
            }
        });
    }
    for (auto& thread : producers) thread.join();
    BOOST_TEST(accepted.load() == 1);
    BOOST_TEST(directory->bytes() == 14u);
    poll();
    BOOST_TEST(directory->closed() == 1u);
    BOOST_TEST(directory->bytes() == 7u);
    BOOST_TEST(held.bytes() == first);
    held.complete(asio::error::operation_aborted);
    poll();
    BOOST_TEST(held.peak == 1u);
    BOOST_TEST(held.writes == 1);
    BOOST_TEST(directory->bytes() == 0u);
    std::cout << "producers=4 peak=" << held.peak << " bytes=" << directory->bytes() << '\n';
}

BOOST_FIXTURE_TEST_CASE(node_budget_and_precise_removal, Fixture)
{
    auto a = connect();
    auto b = connect();
    BOOST_REQUIRE(a->send(first));
    BOOST_REQUIRE(a->send(second));
    BOOST_REQUIRE(b->send(first));
    BOOST_TEST(!b->send(second));
    BOOST_TEST(directory->bytes() == 21u);
    poll();
    BOOST_TEST(directory->size() == 1u);
    BOOST_TEST(directory->closed() == 1u);
    a->stop();
    poll();
    while (!held.pending.empty()) {
        auto done = std::move(held.pending.front());
        held.pending.pop_front();
        done(asio::error::operation_aborted);
    }
    poll();
    BOOST_TEST(directory->bytes() == 0u);
    BOOST_TEST(directory->size() == 0u);
    BOOST_TEST(directory->closed() == 2u);
}

BOOST_FIXTURE_TEST_CASE(stop_interrupts_drain, Fixture)
{
    auto s = connect();
    BOOST_REQUIRE(s->send(first));
    poll();
    s->drain();
    poll();
    BOOST_TEST(!s->send(second));
    BOOST_TEST(directory->size() == 1u);
    s->stop();
    poll();
    BOOST_TEST(directory->size() == 0u);
    BOOST_TEST(held.bytes() == first);
    held.complete();
    poll();
    BOOST_TEST(directory->closed() == 1u);
    BOOST_TEST(directory->bytes() == 0u);
}

BOOST_FIXTURE_TEST_CASE(drain_deadline_cancels_stuck_writer, Fixture)
{
    auto s = connect();
    BOOST_REQUIRE(s->send(first));
    BOOST_REQUIRE(s->send(second));
    poll();
    s->drain();
    io.run_for(std::chrono::seconds(3));
    BOOST_TEST(directory->size() == 0u);
    BOOST_TEST(directory->timeouts() == 1u);
    BOOST_TEST(directory->bytes() == first.size());
    BOOST_TEST(held.bytes() == first);
    held.complete();
    poll();
    BOOST_TEST(held.writes == 1);
    BOOST_TEST(directory->bytes() == 0u);
}

BOOST_FIXTURE_TEST_CASE(four_runners_race_stop_and_completion, Fixture)
{
    auto s = connect();
    BOOST_REQUIRE(s->send(first));
    poll();
    BOOST_REQUIRE_EQUAL(held.pending.size(), 1u);
    // 与投递前预算测试互补，真正让 4 个 run 线程竞争同一个会话。
    std::vector<std::thread> runners;
    auto guard = asio::make_work_guard(io);
    for (int i = 0; i < 4; ++i) runners.emplace_back([this] { io.run(); });
    std::thread producer([&] {
        for (int i = 0; i < 100; ++i) s->send(second);
    });
    std::thread closer([&] {
        s->drain();
        s->stop();
    });
    // 首个写操作未完成，直到此处移出回调前，替身不会再收到新写。
    auto done = std::move(held.pending.front());
    held.pending.pop_front();
    done(asio::error::operation_aborted);
    producer.join();
    closer.join();
    guard.reset();
    for (auto& runner : runners) runner.join();
    done = {};
    BOOST_TEST(held.writes == 1);
    BOOST_TEST(directory->closed() == 1u);
    BOOST_TEST(directory->size() == 0u);
    BOOST_TEST(directory->bytes() == 0u);
}
