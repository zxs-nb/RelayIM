#include "lab.hpp"
#include "net/listener.hpp"
#include "protocol/frame_codec.hpp"
#include "storage/migrations.hpp"
#include "storage/transaction.hpp"

#include <boost/asio/read.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/asio/write.hpp>
#include <boost/mysql/common_server_errc.hpp>
#include <filesystem>
#include <future>
#include <iostream>

namespace {
namespace asio = boost::asio;
namespace mysql = boost::mysql;
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace relayim::storage;
using asio::ip::tcp;

void require(bool value, const char* message)
{
    if (!value) throw std::runtime_error(message);
}

class TestLoop {
public:
    asio::io_context io;

    template <class T>
    T wait(std::future<T>&& future)
    {
        if (io.stopped()) io.restart();
        while (future.wait_for(0ms) != std::future_status::ready) {
            require(io.run_one() != 0, "operation missing completion");
        }
        return future.get();
    }

    using LeaseResult = std::pair<DbError, mysql::pooled_connection>;

    std::future<LeaseResult> request(MySqlRuntime& runtime, Clock::duration timeout)
    {
        auto promise = std::make_shared<std::promise<LeaseResult>>();
        auto future = promise->get_future();
        require(runtime.async_acquire(Clock::now() + timeout,
            [promise](DbError error, mysql::pooled_connection lease) {
                promise->set_value({error, std::move(lease)});
            }), "lease request rejected");
        return future;
    }

    mysql::pooled_connection acquire(MySqlRuntime& runtime)
    {
        auto [error, lease] = wait(request(runtime, 4s));
        if (error.status != DbStatus::ok)
            throw boost::system::system_error(error.cause, "lease failed");
        require(lease.valid(), "successful lease must be valid");
        return std::move(lease);
    }

    TransactionResult transaction(MySqlRuntime& runtime, std::vector<Statement> plan,
                                  Clock::duration timeout = 4s)
    {
        auto promise = std::make_shared<std::promise<TransactionResult>>();
        auto future = promise->get_future();
        require(async_transaction(runtime, Clock::now() + 4s, timeout, std::move(plan),
            [promise](TransactionResult result) { promise->set_value(std::move(result)); }),
            "transaction request rejected");
        return wait(std::move(future));
    }
};

mysql::results query(mysql::any_connection& connection, mysql::string_view sql)
{
    mysql::results result;
    connection.execute(sql, result);
    return result;
}

void prepare_probe(mysql::any_connection& observer)
{
    query(observer, "CREATE TABLE IF NOT EXISTS m03_tx_probe (id INT PRIMARY KEY) ENGINE=InnoDB");
    query(observer, "DELETE FROM m03_tx_probe WHERE id IN (0, 1, 2)");
    query(observer, "INSERT INTO m03_tx_probe(id) VALUES (0)");
}

void transaction_case()
{
    TestLoop loop;
    mysql::any_connection observer(loop.io);
    observer.connect(relayim::db_test::params());
    prepare_probe(observer);
    MySqlRuntime runtime(loop.io.get_executor(), relayim::db_test::pool_params(), 2);
    auto lease = loop.acquire(runtime);
    auto original_id = query(lease.get(), "SELECT CONNECTION_ID()").rows().at(0).at(0).as_uint64();
    query(lease.get(), "SET @m03_marker = 1");
    lease = {};

    auto make_insert = [](int id) { return Statement::bind("INSERT INTO m03_tx_probe(id) VALUES ({})", id); };
    auto committed = loop.transaction(runtime, {make_insert(1), Statement::bind(
        "SELECT @@session.transaction_isolation, @m03_marker IS NULL, CONNECTION_ID()")});
    require(committed.error.status == DbStatus::ok && committed.results.size() == 2, "commit failed");
    auto session = committed.results.at(1).rows().at(0);
    require(session.at(0) == mysql::field_view("READ-COMMITTED"), "incorrect isolation");
    require(session.at(1) == mysql::field_view(1) && session.at(2) == mysql::field_view(original_id),
            "leased session was not reset and reused");
    std::cout << "isolation=" << session.at(0).as_string() << " commit=OK\n";

    auto failed = loop.transaction(runtime, {make_insert(2), make_insert(1)});
    require(failed.error.status == DbStatus::failed && failed.phase == TxPhase::statement &&
            failed.statement_index == 1 && failed.error.cause == mysql::common_server_errc::er_dup_entry &&
            failed.rollback_confirmed && !failed.rollback_error && failed.results.empty(),
            "expected second write error and acknowledged rollback");
    auto visible = query(observer, "SELECT id FROM m03_tx_probe WHERE id = 1 OR id = 2");
    require(visible.rows().size() == 1 && visible.rows().at(0).at(0) == mysql::field_view(1),
            "only the committed row should be visible");

    auto reused = loop.acquire(runtime);
    auto reset = query(reused.get(), "SELECT CONNECTION_ID(), @@autocommit, @@transaction_isolation, "
                                   "(SELECT COUNT(*) FROM m03_tx_probe WHERE id = 2)");
    auto row = reset.rows().at(0);
    require(row.at(0) == mysql::field_view(original_id) && row.at(1) == mysql::field_view(1) &&
            row.at(2) == mysql::field_view("REPEATABLE-READ") && row.at(3) == mysql::field_view(0),
            "physical session leaked transaction state");
    reused = {};
    std::cout << "second_write=1062 committed_rows=1 rolled_back_rows=0 reuse=clean\n";

    query(observer, "START TRANSACTION");
    query(observer, "SELECT id FROM m03_tx_probe WHERE id = 0 FOR UPDATE");
    auto timed_out = loop.transaction(runtime, {make_insert(2), Statement::bind(
        "SELECT id FROM m03_tx_probe WHERE id = 0 FOR UPDATE")}, 500ms);
    require(timed_out.error.status == DbStatus::failed && timed_out.phase == TxPhase::statement &&
            timed_out.statement_index == 1 && timed_out.error.cause == asio::error::operation_aborted,
            "locked SQL should time out in second statement");
    query(observer, "ROLLBACK");
    auto recovered = loop.transaction(runtime, {Statement::bind("SELECT COUNT(*) FROM m03_tx_probe WHERE id = 2")});
    require(recovered.error.status == DbStatus::ok &&
            recovered.results.at(0).rows().at(0).at(0) == mysql::field_view(0),
            "cancelled SQL left a transaction or broke future leases");
    std::cout << "locked_query=cancelled cancelled_write_rows=0 recovery=OK\n";
    runtime.stop();
    loop.io.run();
}

void busy_case()
{
    using relayim::net::Limits;
    using relayim::net::Listener;
    using relayim::net::SessionDirectory;
    using relayim::protocol::FrameCodec;

    TestLoop loop;
    MySqlRuntime runtime(loop.io.get_executor(), relayim::db_test::pool_params(), 1);
    auto held = loop.acquire(runtime);
    auto busy = loop.request(runtime, 500ms);
    bool rejected = !runtime.async_acquire(Clock::now() + 500ms,
        [](DbError, mysql::pooled_connection) { throw std::runtime_error("rejected request ran"); });
    require(rejected, "unbounded pool admission");

    Limits limits;
    auto directory = std::make_shared<SessionDirectory>(limits.node_bytes);
    auto listener = std::make_shared<Listener>(loop.io, 0, directory, limits);
    listener->start();

    tcp::socket client(loop.io);
    loop.wait(client.async_connect({asio::ip::address_v4::loopback(), listener->port()}, asio::use_future));
    const auto ping = FrameCodec::encode(R"({"v":1,"type":"PING","rid":"m03"})").value();
    loop.wait(asio::async_write(client, asio::buffer(ping), asio::use_future));
    FrameCodec::Header header{};
    loop.wait(asio::async_read(client, asio::buffer(header), asio::use_future));
    std::string pong(FrameCodec::decode_header(header).value(), '\0');
    loop.wait(asio::async_read(client, asio::buffer(pong), asio::use_future));
    require(pong == R"({"v":1,"type":"PONG","rid":"m03"})", "PING did not get the expected response");
    require(busy.wait_for(0ms) == std::future_status::timeout, "PONG arrived after the wait ended");

    auto [error, invalid] = loop.wait(std::move(busy));
    require(error.status == DbStatus::busy && error.cause == asio::error::timed_out &&
            !invalid.valid(), "expected BUSY at acquire deadline");
    held = {};
    auto next = loop.acquire(runtime);
    query(next.get(), "SELECT 1");

    auto stopping = loop.request(runtime, 4s);
    loop.io.poll();
    require(stopping.wait_for(0ms) == std::future_status::timeout,
            "waiting request completed while the only lease was held");
    runtime.stop();
    auto [stopped, stopped_lease] = loop.wait(std::move(stopping));
    require(stopped.status == DbStatus::unavailable && !stopped_lease.valid(),
            "stop must release pending acquire");
    next = {};
    listener->stop();
    client.close();
    loop.io.run();
    require(directory->size() == 0, "listener did not drain");
    std::cout << "pool=1 pending=1 pong_before_busy=1 extra=rejected timeout=BUSY "
                 "reacquire=OK shutdown=OK\n";
}

class TempDirectory {
public:
    TempDirectory()
    {
        auto entry = (fs::temp_directory_path() / "relayim-m03-test-XXXXXX").string();
        if (!::mkdtemp(entry.data())) throw std::runtime_error("cannot create migration fixture directory");
        path = std::move(entry);
    }

    ~TempDirectory()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }

    fs::path path;
};

void write_sql(const fs::path& path, const char* sql)
{
    std::ofstream file(path);
    file << sql;
    file.close();
    require(file.good(), "cannot write migration fixture");
}

void migration_case(const fs::path& source)
{
    TempDirectory directory;
    auto file = [&](const char* name) { return directory.path / name; };
    fs::copy_file(source / "000_schema_migrations.sql", file("000_schema_migrations.sql"));

    asio::io_context io;
    auto params = relayim::db_test::params();
    params.database = "relayim_m03_migrations_test";
    mysql::any_connection observer(io);
    observer.connect(params);
    query(observer, "DROP TABLE IF EXISTS relayim_schema_migrations, upgrade_m03_a, upgrade_m03_b");
    write_sql(file("001_probe.sql"), "CREATE TABLE IF NOT EXISTS upgrade_m03_a (id INT PRIMARY KEY) ENGINE=InnoDB");
    auto install = [&] { return migrate(params, directory.path); };
    auto installed = install();
    require(installed.applied == 1 && installed.already_applied == 0, "fresh migration did not apply v1");
    auto second_file = file("002_upgrade.sql");
    write_sql(second_file, "CREATE TABL broken");

    bool failed = false;
    try {
        install();
    } catch (const boost::system::system_error& e) {
        failed = (e.code() == mysql::common_server_errc::er_parse_error);
    }
    auto after_failure = query(observer, "SELECT MAX(version) FROM relayim_schema_migrations");
    require(failed && after_failure.rows().at(0).at(0) == mysql::field_view(1u),
            "unsuccessful migration was recorded");

    // 模拟 DDL 已生效但进程来不及记账，重试必须收敛。
    const auto ddl = "CREATE TABLE IF NOT EXISTS upgrade_m03_b (id INT PRIMARY KEY) ENGINE=InnoDB";
    query(observer, ddl);
    write_sql(second_file, ddl);
    auto parallel = std::async(std::launch::async, install);
    auto upgraded = install();
    auto other = parallel.get();
    require(upgraded.applied + other.applied == 1 &&
            upgraded.already_applied + other.already_applied == 3, "concurrent upgrades did not serialize");
    auto repeat = install();
    require(repeat.applied == 0 && repeat.already_applied == 2, "migration repeat reapplied changes");

    fs::remove(second_file);
    bool rejected = false;
    try {
        install();
    } catch (const std::runtime_error& e) {
        rejected = std::string_view(e.what()) == "migration ledger has unknown version";
    }
    require(rejected, "older migration list accepted newer database");
    auto versions = query(observer, "SELECT version FROM relayim_schema_migrations ORDER BY version");
    require(versions.rows().size() == 2 &&
            versions.rows().at(0).at(0) == mysql::field_view(1u) &&
            versions.rows().at(1).at(0) == mysql::field_view(2u), "migration ledger mismatch");
    std::cout << "install=1 failed_version=not_recorded retry=1 concurrent=serialized "
                 "repeat=0 downgrade=rejected\n";
}
} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 2 && std::string_view(argv[1]) == "transaction") transaction_case();
        else if (argc == 2 && std::string_view(argv[1]) == "busy") busy_case();
        else if (argc == 3 && std::string_view(argv[1]) == "migration") migration_case(argv[2]);
        else return 2;
        return 0;
    } catch (const boost::system::system_error& e) {
        std::cerr << "db test: " << e.code().category().name() << '/' << e.code().value() << '\n';
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "db test: " << e.what() << '\n';
        return 1;
    }
}
