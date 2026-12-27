#include "auth/auth_service.hpp"
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/post.hpp>
#include <sodium.h>
#include <stdexcept>
#include <utility>

namespace relayim::auth {
namespace asio = boost::asio;

CpuPool::CpuPool(unsigned threads, unsigned capacity) : capacity_(capacity), pool_(threads)
{
    if (!threads || capacity < threads) throw std::invalid_argument("invalid CPU pool size");
    if (sodium_init() < 0) throw std::runtime_error("libsodium unavailable");
}

CpuPool::~CpuPool()
{
    pool_.join();
}

bool CpuPool::submit(std::function<void()> work)
{
    unsigned used = pending_.load();
    do {
        if (used == capacity_) return false;
    } while (!pending_.compare_exchange_weak(used, used + 1));
    try {
        asio::post(pool_, [this, work = std::move(work)] {
            work();
            --pending_;
        });
    } catch (...) {
        --pending_;
        throw;
    }
    return true;
}

namespace {

struct PasswordHasher {
    static Account hash(const std::string& input)
    {
        char encoded[crypto_pwhash_STRBYTES];
        if (crypto_pwhash_str(encoded, input.data(), input.size(),
                              crypto_pwhash_OPSLIMIT_INTERACTIVE,
                              crypto_pwhash_MEMLIMIT_INTERACTIVE)) return {Status::temporary};
        return {Status::ok, 0, encoded};
    }

    static Account verify(const std::string& input, const Account& user)
    {
        if (user.status == Status::failed) {
            // 未知账号也承担一次同档计算，返回相同错误。
            hash(input);
            return {Status::failed};
        }
        if (user.hash.size() >= crypto_pwhash_STRBYTES ||
            user.hash.find('\0') != std::string::npos ||
            crypto_pwhash_str_needs_rehash(user.hash.c_str(), crypto_pwhash_OPSLIMIT_INTERACTIVE,
                                           crypto_pwhash_MEMLIMIT_INTERACTIVE) != 0 ||
            crypto_pwhash_str_verify(user.hash.c_str(), input.data(), input.size()))
            return {Status::failed};
        return {Status::ok, user.uid};
    }
};

struct Request : std::enable_shared_from_this<Request> {
    Request(CpuPool& cpu, UserStore& users, bool create, std::string name, std::string password,
            asio::any_io_executor executor, AuthService::Live live, AuthService::Done done)
        : cpu(cpu), users(users), create(create), name(std::move(name)), password(std::move(password)),
          executor(std::move(executor)), live(std::move(live)), done(std::move(done)) {}

    ~Request() { sodium_memzero(password.data(), password.size()); }

    void start()
    {
        if (create) compute({Status::ok});
        else users.find(name, [self = shared_from_this()](Account account) {
            asio::post(self->executor, [self, account = std::move(account)] {
                if (!self->live()) return;
                if (account.status == Status::ok || account.status == Status::failed)
                    self->compute(account);
                else self->done(account.status, 0);
            });
        });
    }

    void compute(Account account)
    {
        auto self = shared_from_this();
        if (!cpu.submit([self, guard = asio::make_work_guard(executor), account = std::move(account)] {
            auto result = self->create ? PasswordHasher::hash(self->password)
                                       : PasswordHasher::verify(self->password, account);
            sodium_memzero(self->password.data(), self->password.size());
            asio::post(self->executor, [self, result = std::move(result)]() mutable {
                if (!self->live()) return;
                if (!self->create || result.status != Status::ok)
                    return self->done(result.status, result.uid);
                self->users.create(self->name, std::move(result.hash), [self](Account saved) {
                    asio::post(self->executor, [self, saved] {
                        if (self->live()) self->done(saved.status, saved.uid);
                    });
                });
            });
        })) {
            done(Status::busy, 0);
        }
    }

    CpuPool& cpu;
    UserStore& users;
    const bool create;
    std::string name, password;
    asio::any_io_executor executor;
    AuthService::Live live;
    AuthService::Done done;
};
} // namespace

void AuthService::start(bool create, std::string name, std::string password,
                        asio::any_io_executor executor, Live live, Done done)
{
    auto request = std::make_shared<Request>(cpu_, users_, create, std::move(name),
        std::move(password), std::move(executor), std::move(live), std::move(done));
    request->start();
}

} // namespace relayim::auth
