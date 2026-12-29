#include "lab.hpp"
#include "net/listener.hpp"
#include "protocol/frame_codec.hpp"
#include "storage/migrations.hpp"
#include "storage/transaction.hpp"

#include <boost/asio/read.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/asio/write.hpp>
#include <boost/mysql/common_server_errc.hpp>
#include <array>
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
    // 与 SELECT 的结果集不同，被取消的 DML 会迟到一个可被 RESET 误认的 OK 包。
    auto probe = Statement::bind("SELECT CONNECTION_ID(), COUNT(*) FROM m03_tx_probe WHERE id=2");
    auto before = loop.transaction(runtime, {probe});
    auto old_id = before.results.at(0).rows().at(0).at(0).as_uint64();
    query(observer, "START TRANSACTION");
    query(observer, "SELECT id FROM m03_tx_probe WHERE id=0 FOR UPDATE");
    auto start = Clock::now();
    auto dml = loop.transaction(runtime, {make_insert(2), Statement::bind(
        "UPDATE m03_tx_probe SET id=id WHERE id=0")}, 500ms);
    require(dml.error.status == DbStatus::failed && dml.phase == TxPhase::statement &&
            dml.statement_index == 1 && dml.error.cause == asio::error::operation_aborted &&
            !dml.rollback_confirmed && dml.results.empty() && Clock::now() - start < 3s,
            "DML timeout or bounded close failed");
    query(observer, "ROLLBACK");
    auto after = loop.transaction(runtime, {probe});
    require(after.error.status == DbStatus::ok && after.results.at(0).rows().size() == 1,
            "late DML OK displaced SELECT result");
    auto fresh = after.results.at(0).rows().at(0);
    require(fresh.at(0).as_uint64() != old_id && fresh.at(1) == mysql::field_view(0),
            "cancelled DML connection reused or write visible");
    std::cout << "locked_dml=cancelled connection=" << old_id << "->" << fresh.at(0) << '\n';
    runtime.stop();
    loop.io.run();

    // 使用单线程回环代理延迟指定半双工回合的响应（含 TLS 记录），验证 isolation/COMMIT/ROLLBACK 超时后断连重连。
    class DelayProxy {
    public:
        DelayProxy(asio::io_context& io, unsigned short target_port)
            : io_(io), acceptor_(io, tcp::endpoint(asio::ip::address_v4::loopback(), 0)),
              target_(asio::ip::address_v4::loopback(), target_port)
        {
            accept();
        }

        unsigned short port() const { return acceptor_.local_endpoint().port(); }

        void arm(unsigned target_turn, Clock::duration delay)
        {
            turn_ = 0;
            client_turn_open_ = true;
            target_turn_ = target_turn;
            delay_ = delay;
        }

        void stop()
        {
            boost::system::error_code ec;
            acceptor_.close(ec);
            if (active_) active_->close();
            active_.reset();
        }

    private:
        struct Relay : std::enable_shared_from_this<Relay> {
            Relay(DelayProxy* proxy, tcp::socket client)
                : proxy_(proxy), client_(std::move(client)), server_(proxy->io_), timer_(proxy->io_)
            {
            }

            void start()
            {
                auto self = shared_from_this();
                server_.async_connect(proxy_->target_, [self](boost::system::error_code ec) {
                    if (ec) return self->close();
                    self->read_client();
                    self->read_server();
                });
            }

            void close()
            {
                if (closed_) return;
                closed_ = true;
                boost::system::error_code ec;
                timer_.cancel();
                client_.shutdown(tcp::socket::shutdown_both, ec);
                client_.close(ec);
                server_.shutdown(tcp::socket::shutdown_both, ec);
                server_.close(ec);
            }

            void read_client()
            {
                auto self = shared_from_this();
                client_.async_read_some(asio::buffer(c2s_), [self](boost::system::error_code ec, std::size_t n) {
                    if (ec) return self->close();
                    if (self->proxy_->target_turn_ > 0 && self->proxy_->client_turn_open_) {
                        ++self->proxy_->turn_;
                        self->proxy_->client_turn_open_ = false;
                    }
                    asio::async_write(self->server_, asio::buffer(self->c2s_.data(), n),
                        [self](boost::system::error_code write_ec, std::size_t) {
                            if (write_ec) return self->close();
                            self->read_client();
                        });
                });
            }

            void read_server()
            {
                auto self = shared_from_this();
                server_.async_read_some(asio::buffer(s2c_), [self](boost::system::error_code ec, std::size_t n) {
                    if (ec) return self->close();
                    self->proxy_->client_turn_open_ = true;
                    if (self->proxy_->target_turn_ > 0 && self->proxy_->turn_ == self->proxy_->target_turn_) {
                        auto delay = self->proxy_->delay_;
                        self->proxy_->target_turn_ = 0;
                        self->timer_.expires_after(delay);
                        self->timer_.async_wait([self, n](boost::system::error_code wait_ec) {
                            if (wait_ec || self->closed_) return;
                            self->write_client(n);
                        });
                        return;
                    }
                    self->write_client(n);
                });
            }

            void write_client(std::size_t n)
            {
                auto self = shared_from_this();
                asio::async_write(client_, asio::buffer(s2c_.data(), n),
                    [self](boost::system::error_code write_ec, std::size_t) {
                        if (write_ec) return self->close();
                        self->read_server();
                    });
            }

            DelayProxy* proxy_;
            tcp::socket client_;
            tcp::socket server_;
            asio::steady_timer timer_;
            std::array<char, 8192> c2s_{};
            std::array<char, 8192> s2c_{};
            bool closed_ = false;
        };

        void accept()
        {
            acceptor_.async_accept([this](boost::system::error_code ec, tcp::socket socket) {
                if (ec) return;
                auto relay = std::make_shared<Relay>(this, std::move(socket));
                active_ = relay;
                relay->start();
                accept();
            });
        }

        asio::io_context& io_;
        tcp::acceptor acceptor_;
        tcp::endpoint target_;
        std::shared_ptr<Relay> active_;
        unsigned turn_ = 0;
        bool client_turn_open_ = true;
        unsigned target_turn_ = 0;
        Clock::duration delay_{};
    };

    if (loop.io.stopped()) loop.io.restart();
    auto base_params = relayim::db_test::pool_params();
    DelayProxy proxy(loop.io, base_params.server_address.port());
    base_params.server_address.emplace_host_and_port("127.0.0.1", proxy.port());
    MySqlRuntime proxy_runtime(loop.io.get_executor(), std::move(base_params), 2);

    auto drain_idle = [&]() {
        auto idle = loop.acquire(proxy_runtime);
        idle.return_without_reset();
        loop.io.poll();
    };
    auto verify_recovered = [&](std::uint64_t previous_id, const char* label) {
        auto check = loop.transaction(proxy_runtime, {probe});
        require(check.error.status == DbStatus::ok && check.results.at(0).rows().size() == 1, label);
        auto check_row = check.results.at(0).rows().at(0);
        auto new_id = check_row.at(0).as_uint64();
        require(new_id != previous_id && check_row.at(1) == mysql::field_view(0), label);
        drain_idle();
        return new_id;
    };

    auto init = loop.transaction(proxy_runtime, {probe});
    require(init.error.status == DbStatus::ok && init.results.at(0).rows().size() == 1,
            "proxy init failed");
    auto id0 = init.results.at(0).rows().at(0).at(0).as_uint64();
    drain_idle();

    // 1) isolation 阶段超时（!active_ && !can_rollback）。
    proxy.arm(1, 450ms);
    auto iso = loop.transaction(proxy_runtime, {make_insert(2)}, 150ms);
    require(iso.error.status == DbStatus::failed && iso.phase == TxPhase::isolation &&
            iso.error.cause == asio::error::operation_aborted && !iso.rollback_confirmed &&
            iso.results.empty(), "isolation timeout mismatch");
    auto id1 = verify_recovered(id0, "isolation delayed OK polluted pool");

    // 2) COMMIT 阶段超时（DbStatus::unknown && !can_rollback）。
    proxy.arm(4, 450ms);
    auto unk = loop.transaction(proxy_runtime, {Statement::bind("SELECT 1")}, 150ms);
    require(unk.error.status == DbStatus::unknown && unk.phase == TxPhase::commit &&
            unk.error.cause == asio::error::operation_aborted && !unk.rollback_confirmed &&
            unk.results.empty(), "commit timeout mismatch");
    auto id2 = verify_recovered(id1, "commit delayed OK polluted pool");

    // 3) ROLLBACK 自身 2s 超时（mysql::is_fatal_error(rollback_ec)）。
    proxy.arm(4, 2350ms);
    auto rb = loop.transaction(proxy_runtime, {make_insert(2).require([](const auto&) { return false; })}, 4s);
    require(rb.error.status == DbStatus::failed && rb.phase == TxPhase::statement &&
            rb.check_failed && !rb.rollback_confirmed &&
            rb.rollback_error == asio::error::operation_aborted && rb.results.empty(),
            "rollback timeout mismatch");
    auto id3 = verify_recovered(id2, "rollback delayed OK polluted pool");
    (void)id3;

    proxy_runtime.stop();
    proxy.stop();
    loop.io.run();
    std::cout << "delayed_ok_recovery=isolation,commit,rollback\n";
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
