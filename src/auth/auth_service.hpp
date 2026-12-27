#pragma once

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/thread_pool.hpp>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace relayim::auth {

enum class Status { ok, failed, name_taken, busy, temporary, unknown };

struct Account {
    Status status;
    std::int64_t uid = 0;
    std::string hash;
};

class UserStore {
public:
    using Done = std::function<void(Account)>;
    virtual ~UserStore() = default;
    virtual void create(std::string name, std::string hash, Done done) = 0;
    virtual void find(std::string name, Done done) = 0;
};

class CpuPool {
public:
    CpuPool(unsigned threads, unsigned capacity);
    ~CpuPool();
    bool submit(std::function<void()> work);
    unsigned pending() const { return pending_.load(); }

private:
    const unsigned capacity_;
    std::atomic<unsigned> pending_{0};
    boost::asio::thread_pool pool_;
};

// 由应用持有至 I/O 排空。回到调用方的执行器后才检查连接和交付结果。
class AuthService {
public:
    using Live = std::function<bool()>;
    using Done = std::function<void(Status, std::int64_t)>;

    AuthService(CpuPool& cpu, UserStore& users) : cpu_(cpu), users_(users) {}
    void start(bool create, std::string name, std::string password,
               boost::asio::any_io_executor executor, Live live, Done done);

private:
    CpuPool& cpu_;
    UserStore& users_;
};

} // namespace relayim::auth
