#include "auth/auth_service.hpp"
#include "net/session.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/asio/write.hpp>
#include <boost/asio/read.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <future>
#include <iostream>

namespace asio = boost::asio;
using namespace relayim::auth;
using namespace relayim::net;
using relayim::protocol::FrameCodec;
using asio::ip::tcp;
using namespace std::chrono_literals;

namespace {
void require(bool ok)
{
    if (!ok) throw std::runtime_error("session auth assertion failed");
}

struct Users : UserStore {
    std::string hash;
    int lookups = 0, created = 0;
    void create(std::string, std::string encoded, Done done) override {
        ++created;
        hash = std::move(encoded);
        done({Status::ok, 42});
    }
    void find(std::string, Done done) override {
        ++lookups;
        done({Status::ok, 42, hash});
    }
};

void exercise()
{
    asio::io_context io;
    tcp::acceptor acceptor(io, {asio::ip::address_v4::loopback(), 0});
    Users users;
    CpuPool pool(1, 2);
    AuthService auth(pool, users);
    auto directory = std::make_shared<SessionDirectory>(65536);
    auto connect = [&](int id) {
        tcp::socket client(io);
        client.connect(acceptor.local_endpoint());
        auto session = std::make_shared<Session>(acceptor.accept(), id, directory, Limits{},
                                                  Session::Writer{}, &auth);
        directory->add(id, session);
        session->start();
        return client;
    };
    auto send = [](tcp::socket& client, std::string type, std::string rid) {
        boost::json::object request{{"v", 1}, {"type", type}, {"rid", rid}};
        if (type != "PING") {
            request["name"] = "lab";
            request["password"] = std::string(24, 'x');
        }
        auto frame = FrameCodec::encode(boost::json::serialize(request)).value();
        asio::write(client, asio::buffer(frame));
    };
    auto until = [&](auto condition) {
        auto deadline = std::chrono::steady_clock::now() + 3s;
        while (!condition()) {
            require(std::chrono::steady_clock::now() < deadline);
            io.run_one_for(10ms);
        }
    };
    auto receive = [&](tcp::socket& client, std::string rid, std::string expected) {
        FrameCodec::Header header;
        until([&] { return client.available() >= header.size(); });
        asio::read(client, asio::buffer(header));
        std::string body(FrameCodec::decode_header(header).value(), '\0');
        until([&] { return client.available() >= body.size(); });
        asio::read(client, asio::buffer(body));
        auto reply = boost::json::parse(body).as_object();
        require(reply.at("rid").as_string() == rid && (reply.at("type").as_string() == expected ||
                (reply.at("type").as_string() == "ERROR" && reply.at("code").as_string() == expected)));
    };
    auto a = connect(1);
    send(a, "REGISTER", "r");
    send(a, "LOGIN", "a");
    receive(a, "r", "REGISTERED");
    receive(a, "a", "LOGGED_IN");
    auto b = connect(2);
    send(b, "LOGIN", "b");
    receive(b, "b", "LOGGED_IN");
    auto both = directory->snapshot(42);
    require(both.size() == 2);
    a.close();
    until([&] { return directory->size() == 1; });
    auto remaining = directory->snapshot(42);
    require(remaining.size() == 1 && !remaining.front().expired());
    send(b, "LOGIN", "again");
    receive(b, "again", "ALREADY_LOGGED_IN");

    auto late = connect(3);
    std::promise<void> release;
    auto hold = release.get_future().share();
    until([&] { return pool.pending() == 0; });
    require(pool.submit([hold] { hold.wait_for(5s); }));
    send(late, "LOGIN", "late");
    until([&] { return users.lookups == 3; });
    until([&] { return pool.pending() == 2; });
    auto extra = connect(4);
    send(extra, "LOGIN", "full");
    receive(extra, "full", "BUSY");
    send(b, "PING", "p");
    receive(b, "p", "PONG");
    late.close();
    release.set_value();
    until([&] { return directory->size() == 2; });
    require(directory->snapshot(42).size() == 1 && directory->snapshot(42)[0].lock() == remaining[0].lock());
    require(directory->logins() == 2); // 不能先绑定再靠下一次读 EOF 清理

    auto stale = connect(5);
    std::promise<void> resume;
    auto blocked = resume.get_future().share();
    until([&] { return pool.pending() == 0; });
    require(pool.submit([blocked] { blocked.wait_for(5s); }));
    send(stale, "REGISTER", "stale");
    until([&] { return pool.pending() == 2; });
    send(extra, "LOGIN", "full2");
    receive(extra, "full2", "BUSY");
    stale.close();
    resume.set_value();
    until([&] { return directory->size() == 2; });
    require(users.created == 1);
    extra.close();
    b.close();
    io.run();
    require(directory->size() == 0 && directory->closed() == 5);
    std::cout << "sessions=2->1->0 queued_close=OK busy=OK pong=OK\n";
}
}

int main()
{
    try {
        exercise();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
