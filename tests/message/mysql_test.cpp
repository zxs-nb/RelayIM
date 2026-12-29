#include "app/lab.hpp"
#include "message/mysql_message_store.hpp"
#include "storage/migrations.hpp"
#include "storage/mysql_runtime.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/mysql/results.hpp>
#include <boost/mysql/with_params.hpp>
#include <iostream>
#include <optional>

using namespace relayim;
using namespace relayim::message;
namespace mysql = boost::mysql;

namespace {
void require(bool value, const char* reason)
{
    if (!value) throw std::runtime_error(reason);
}

void exercise()
{
    boost::asio::io_context io;
    auto params = lab::params();
    auto config = lab::pool_params();
    params.database = config.database = "relayim_m03_migrations_test";
    mysql::any_connection observer(io);
    observer.connect(params);
    mysql::results rows;
    auto reset = [&] {
        for (auto sql : {"DROP TABLE IF EXISTS group_fanout", "DROP TABLE IF EXISTS group_members",
                         "DROP TABLE IF EXISTS chat_groups", "DROP TABLE IF EXISTS friendships", "DROP TABLE IF EXISTS inbox", "DROP TABLE IF EXISTS messages",
                         "DROP TABLE IF EXISTS inbox_head", "DROP TABLE IF EXISTS users, relayim_schema_migrations"})
            observer.execute(sql, rows);
    };
    reset();
    require(storage::migrate(params, "db/migrations").applied == 8, "fresh migration");
    require(storage::migrate(params, "db/migrations").already_applied == 8, "migration repeat");
    observer.execute("SELECT VERSION(),@@transaction_isolation,@@innodb_flush_log_at_trx_commit,"
                     "@@log_bin,@@sync_binlog", rows);
    std::cout << "version isolation flush binlog sync";
    for (auto value : rows.rows().at(0)) std::cout << ' ' << value;
    std::cout << '\n';
    // 夹具只用于破坏头行不变量，不经认证，不存可用口令。
    observer.execute("INSERT INTO users(uid,name,pass_hash,created_at) VALUES"
                     "(1,'dm_source',X'00',UTC_TIMESTAMP(6)),(2,'dm_target',X'00',UTC_TIMESTAMP(6))", rows);
    observer.execute("INSERT INTO inbox_head(uid) VALUES(1)", rows);
    storage::MySqlRuntime runtime(io.get_executor(), std::move(config), 4);
    MySqlMessageStore store(runtime);
    SendMessage send(store);
    Intent intent{1, 2, "12345678-1234-4234-9234-123456789abc", std::string("a\0b ", 4)};
    auto attempt = [&](Status expected) {
        std::optional<Result> result;
        send.start(intent, [&](Result r) { result = r; });
        while (!result) require(io.run_one() != 0, "no completion");
        require(result->status == expected && (result->mid > 0) == (expected == Status::stored),
                "unexpected send result");
        return result->mid;
    };
    auto verify = [&](std::int64_t count, std::int64_t head) {
        observer.execute("SELECT (SELECT COUNT(*) FROM messages),(SELECT COUNT(*) FROM inbox),"
                         "COALESCE((SELECT last_seq FROM inbox_head WHERE uid=2),-1)", rows);
        auto row = rows.rows().at(0);
        require(row[0] == mysql::field_view(count) && row[1] == mysql::field_view(count) &&
                row[2] == mysql::field_view(head), "partial transaction");
    };
    attempt(Status::temporary);
    verify(0, -1);
    observer.execute("INSERT INTO inbox_head VALUES(2,9223372036854775807)", rows);
    attempt(Status::temporary);
    verify(0, INT64_MAX);
    observer.execute("UPDATE inbox_head SET last_seq=0 WHERE uid=2", rows);
    auto first = attempt(Status::stored);
    verify(1, 1);
    observer.execute(mysql::with_params("SELECT HEX(cid),HEX(body) FROM messages WHERE mid={}", first), rows);
    require(rows.rows().at(0)[0].as_string() == "12345678123442349234123456789ABC" &&
            rows.rows().at(0)[1].as_string() == "61006220", "UUID or binary encoding");
    observer.execute("UPDATE messages SET kind='group'", rows);
    attempt(Status::conflict);
    // 将头行故意回拨，令最后一条 INSERT 撞 inbox 主键，绝不能当作发送键重试。
    observer.execute("UPDATE inbox_head SET last_seq=0 WHERE uid=2", rows);
    intent.cid.back() = 'd';
    attempt(Status::temporary);
    verify(1, 0);
    observer.execute("UPDATE inbox_head SET last_seq=1 WHERE uid=2", rows);
    require(attempt(Status::stored) != first, "different key");
    verify(2, 2);
    runtime.stop();
    io.run();
    reset();
    std::cout << "missing_head overflow kind inbox_duplicate rollback binary OK\n";
}
} // namespace

int main()
{
    try {
        exercise();
    } catch (const boost::system::system_error& e) {
        std::cerr << "dm mysql error " << e.code() << '\n';
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "dm mysql: " << e.what() << '\n';
        return 1;
    }
}
