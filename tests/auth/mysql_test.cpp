#include "app/lab.hpp"
#include "auth/mysql_users.hpp"
#include "storage/migrations.hpp"
#include "storage/mysql_runtime.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/mysql/with_params.hpp>
#include <boost/mysql/results.hpp>
#include <sodium.h>
#include <filesystem>
#include <iostream>

using namespace relayim;
using namespace relayim::auth;
namespace mysql = boost::mysql;
namespace fs = std::filesystem;

namespace {
void require(bool ok, const char* msg)
{
    if (!ok) throw std::runtime_error(msg);
}

struct TempDir {
    std::string path = (fs::temp_directory_path() / "relayim-m04-XXXXXX").string();
    TempDir() { require(::mkdtemp(path.data()), "mkdtemp"); }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void exercise()
{
    require(sodium_init() >= 0, "sodium");
    boost::asio::io_context io;
    auto params = lab::params();
    auto pool = lab::pool_params();
    // M03 预留的可重建迁移夹具库，和 M03 测试共用 CTest 资源锁。
    params.database = pool.database = "relayim_m03_migrations_test";
    pool.max_size = 2;
    mysql::any_connection observer(io);
    observer.connect(params);
    mysql::results result;
    auto reset = [&] {
        observer.execute("DROP TABLE IF EXISTS inbox_head", result);
        observer.execute("DROP TABLE IF EXISTS users, relayim_schema_migrations", result);
    };
    const fs::path source("db/migrations");
    auto install = [&](const fs::path& dir, unsigned applied, unsigned previous) {
        auto report = storage::migrate(params, dir);
        require(report.applied == applied && report.already_applied == previous, "migration count");
    };
    reset();
    install(source, 2, 0);
    install(source, 0, 2);
    reset();
    TempDir fixture;
    auto include = [&](const char* name) { fs::copy_file(source / name, fs::path(fixture.path) / name); };
    include("000_schema_migrations.sql");
    install(fixture.path, 0, 0);
    include("001_users.sql");
    install(fixture.path, 1, 0);

    storage::MySqlRuntime runtime(io.get_executor(), std::move(pool), 4);
    MySqlUsers users(runtime);
    CpuPool cpu(2, 4);
    AuthService service(cpu, users);
    std::string password(24, '\0');
    randombytes_buf(password.data(), password.size());
    auto name = "m04_" + std::to_string(randombytes_random());
    std::vector<std::pair<Status, std::int64_t>> replies;
    auto create = [&] {
        service.start(true, name, password, io.get_executor(), [] { return true; },
            [&](Status s, std::int64_t uid) { replies.emplace_back(s, uid); });
    };
    auto wait = [&](unsigned count) {
        while (replies.size() < count) require(io.run_one() != 0, "missing callback");
    };
    create();
    wait(1);
    require(replies[0].first == Status::temporary, "missing head table should fail");
    observer.execute("SELECT COUNT(*) FROM users", result);
    require(result.rows()[0][0] == mysql::field_view(0), "orphan user");
    install(source, 1, 1);
    replies.clear();
    create();
    create();
    wait(2);
    if (replies[1].first == Status::ok) std::swap(replies[0], replies[1]);
    require(replies[0].first == Status::ok && replies[1].first == Status::name_taken, "race");
    observer.execute(mysql::with_params(
        "SELECT u.uid,h.last_seq,LEFT(u.pass_hash,10)=BINARY '$argon2id$',"
        "(SELECT COUNT(*) FROM users),(SELECT COUNT(*) FROM inbox_head) "
        "FROM users u JOIN inbox_head h USING(uid) WHERE u.name={}", name), result);
    require(result.rows().size() == 1, "expected one pair");
    auto row = result.rows()[0];
    require(row[0] == mysql::field_view(replies[0].second) && replies[0].second > 0 &&
            row[1] == mysql::field_view(0) && row[2] == mysql::field_view(1) &&
            row[3] == mysql::field_view(1) && row[4] == mysql::field_view(1), "invalid account");
    runtime.stop();
    io.run();
    reset();
    std::cout << "fresh=2 upgrade=1+1 rollback=0 race=OK+NAME_TAKEN users=1 heads=1 seq=0\n";
}
}

int main()
{
    try {
        exercise();
    } catch (const boost::system::system_error& e) {
        std::cerr << "auth mysql: " << e.code().category().name() << "/" << e.code().value() << '\n';
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "auth mysql: " << e.what() << '\n';
        return 1;
    }
}
