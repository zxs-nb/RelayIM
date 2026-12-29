#include "app/lab.hpp"
#include "storage/migrations.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/mysql/any_connection.hpp>
#include <boost/mysql/results.hpp>
#include <boost/mysql/with_params.hpp>
#include <iostream>

namespace mysql = boost::mysql;

int main()
{
    try {
        auto params = relayim::lab::params();
        auto versions = relayim::storage::migrate(params, "db/migrations");
        if (versions.applied + versions.already_applied != 5) return 1;
        boost::asio::io_context io;
        mysql::any_connection conn(io);
        conn.connect(params);
        mysql::results result;
        conn.execute("START TRANSACTION", result);
        // 仅本事务可见，不用真实口令。自增号在回滚后允许留洞。
        auto user = [&]() {
            conn.execute("INSERT INTO users(name,pass_hash,created_at) "
                         "VALUES(CONCAT('m08_',UUID_SHORT()),X'00',UTC_TIMESTAMP(6))", result);
            return static_cast<std::int64_t>(result.last_insert_id());
        };
        auto a = user(), b = user(), c = user();
        auto insert = [&](std::int64_t lo, std::int64_t hi, std::int64_t owner,
                          const std::string& state, int expected) {
            mysql::error_code ec;
            mysql::diagnostics diag;
            conn.execute(mysql::with_params("INSERT INTO friendships(lo,hi,requested_by,state) "
                                          "VALUES({},{},{},{})", lo, hi, owner, state), result, ec, diag);
            if (ec.value() != expected) {
                std::cerr << "expected " << expected << " got " << ec << '\n';
                throw std::runtime_error("friendships constraint");
            }
        };
        insert(b, a, a, "pending", 3819);
        insert(a, a, a, "pending", 3819);
        insert(a, b, c, "pending", 3819);
        insert(a, b, a, "other", 3819);
        insert(a, b, a, "pending ", 3819);
        insert(a, INT64_MAX, a, "pending", 1452);
        insert(a, b, b, "pending", 0);
        insert(a, b, a, "accepted", 1062);
        conn.execute("ROLLBACK", result);
        std::cout << "checks=5 fk=1452 duplicate=1062 rollback=OK\n";
    } catch (const boost::system::system_error& e) {
        std::cerr << "schema error " << e.code() << '\n';
        return 1;
    } catch (const std::exception&) {
        return 1;
    }
}
