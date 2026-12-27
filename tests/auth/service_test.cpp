#include "auth/auth_service.hpp"
#include "net/session.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <future>
#include <iostream>
#include <stdexcept>

using namespace relayim::auth;
namespace asio = boost::asio;

namespace {
void require(bool ok)
{
    if (!ok) throw std::runtime_error("auth invariant failed");
}

struct Users : UserStore {
    std::string encoded;
    void create(std::string, std::string hash, Done done) override {
        if (!encoded.empty()) return done({Status::name_taken});
        encoded = std::move(hash);
        done({Status::ok, 7});
    }
    void find(std::string name, Done done) override {
        if (name == "missing") return done({Status::failed});
        done({Status::ok, 7, encoded});
    }
};
}

int main()
{
    asio::io_context io;
    Users users;
    CpuPool pool(1, 2);
    AuthService service(pool, users);
    auto run = [&](bool create, std::string name, std::string password, Status expected) {
        int calls = 0;
        service.start(create, name, std::move(password), io.get_executor(), [] { return true; },
            [&](Status status, std::int64_t id) {
                require(status == expected && id == (status == Status::ok ? 7 : 0));
                ++calls;
            });
        io.restart();
        io.run();
        require(calls == 1);
    };

    // 卡住唯一工作线程，第二项必须在队列里，第三项必须被拒绝。
    std::promise<void> release;
    auto ready = release.get_future().share();
    require(pool.submit([ready] { ready.wait(); }));
    bool live = true;
    service.start(true, "abc", std::string(24, 'x'), io.get_executor(), [&] { return live; },
                  [](Status, std::int64_t) { throw std::runtime_error("stale completion"); });
    bool busy = false;
    service.start(true, "xyz", std::string(24, 'x'), io.get_executor(), [] { return true; },
                  [&](Status s, std::int64_t) { busy = s == Status::busy; });
    io.poll();
    live = false;
    release.set_value();
    require(busy);
    io.run();
    require(users.encoded.empty());
    std::string password(24, 'x');
    password[10] = '\0';
    run(true, "abc", password, Status::ok);
    require(users.encoded.find("$argon2id$") == 0 && users.encoded != password);
    run(true, "abc", password, Status::name_taken);
    run(false, "abc", password, Status::ok);
    password.back() ^= 1;
    run(false, "abc", password, Status::failed);
    run(false, "missing", password, Status::failed);
    // 无网络实验。用未打开的 socket 持有真实 Session，仅测试认证结果与目录。
    using namespace relayim::net;
    auto directory = std::make_shared<SessionDirectory>(65536);
    auto add = [&](unsigned id) {
        auto s = std::make_shared<Session>(asio::ip::tcp::socket(io), id, directory, Limits{});
        directory->add(id, s);
        return s;
    };
    auto first = add(1), second = add(2), late = add(3);
    password.back() ^= 1;
    auto login = [&](unsigned id, std::weak_ptr<Session> weak) {
        service.start(false, "abc", password, io.get_executor(), [weak] { return !weak.expired(); },
                      [id, directory](Status status, std::int64_t uid) {
                          require(status == Status::ok && directory->bind_user(id, uid));
                      });
    };
    io.restart();
    login(1, first);
    login(2, second);
    io.run();
    require(directory->snapshot(7).size() == 2 && directory->snapshot(8).empty());
    require(!directory->bind_user(2, 8));
    io.restart();
    login(3, late);
    require(io.run_one() == 1); // 查找完成，校验已提交，结果尚未分派
    late.reset();
    first->stop();
    io.run();
    auto remaining = directory->snapshot(7);
    require(remaining.size() == 1 && remaining[0].lock() == second && directory->size() == 1);
    require(!directory->bind_user(1, 7));
    io.restart();
    second->stop();
    io.run();
    require(directory->size() == 0);
    std::cout << "directory=2->1->0 stale_login=0\n";
    std::cout << "bounded=OK stale_create=0 hash=argon2id login=OK failures=uniform\n";
}
