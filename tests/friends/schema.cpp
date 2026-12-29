#include "app/lab.hpp"
#include "friends/friend_service.hpp"
#include "storage/migrations.hpp"
#include "storage/mysql_runtime.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/json/parse.hpp>
#include <boost/mysql/any_connection.hpp>
#include <boost/mysql/results.hpp>
#include <boost/mysql/with_params.hpp>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <tuple>
#include <vector>

namespace mysql = boost::mysql;
namespace json = boost::json;

namespace {
void require(bool ok, const char* msg)
{
    if (!ok) throw std::runtime_error(msg);
}

void test_numeric_order_and_busy()
{
    auto params = relayim::lab::params();
    auto pool = relayim::lab::pool_params();
    params.database = pool.database = "relayim_m03_migrations_test";
    pool.max_size = 1;

    boost::asio::io_context io;
    mysql::any_connection observer(io);
    observer.connect(params);
    mysql::results result;
    auto reset = [&] {
        for (const char* sql : {"DROP TABLE IF EXISTS group_fanout", "DROP TABLE IF EXISTS group_members",
                         "DROP TABLE IF EXISTS chat_groups", "DROP TABLE IF EXISTS friendships", "DROP TABLE IF EXISTS inbox",
                                "DROP TABLE IF EXISTS messages", "DROP TABLE IF EXISTS inbox_head",
                                "DROP TABLE IF EXISTS users, relayim_schema_migrations"})
            observer.execute(sql, result);
    };
    reset();
    require(relayim::storage::migrate(params, "db/migrations").applied == 8, "fresh migrate");
    observer.execute(
        "INSERT INTO users(uid,name,pass_hash,created_at) VALUES"
        "(2,'m08_u2',X'00',UTC_TIMESTAMP(6)),(7,'m08_u7',X'00',UTC_TIMESTAMP(6)),"
        "(9,'m08_u9',X'00',UTC_TIMESTAMP(6)),(10,'m08_u10',X'00',UTC_TIMESTAMP(6)),"
        "(11,'m08_u11',X'00',UTC_TIMESTAMP(6)),(15,'m08_u15',X'00',UTC_TIMESTAMP(6)),"
        "(20,'m08_u20',X'00',UTC_TIMESTAMP(6))",
        result);

    relayim::storage::MySqlRuntime runtime(io.get_executor(), std::move(pool), 1);
    relayim::friends::FriendService service(runtime);

    auto invoke = [&](std::int64_t uid, relayim::protocol::FriendCommand cmd) {
        std::optional<std::string> out;
        service.start(uid, std::move(cmd), [&](std::string reply) { out = std::move(reply); });
        while (!out) require(io.run_one() != 0, "missing friend callback");
        return json::parse(*out).as_object();
    };
    using Action = relayim::protocol::FriendCommand::Action;
    auto req = [&](std::int64_t uid, std::int64_t peer) {
        auto r = invoke(uid, {"r1", Action::request, peer, 0, 0});
        require(r.at("type").as_string() == "FRIEND_STATE" && r.at("state").as_string() == "pending", "req");
    };
    auto acc = [&](std::int64_t uid, std::int64_t peer) {
        auto r = invoke(uid, {"r2", Action::accept, peer, 0, 0});
        require(r.at("type").as_string() == "FRIEND_STATE" && r.at("state").as_string() == "accepted", "acc");
    };
    req(2, 10);
    req(10, 7);
    req(9, 10); acc(10, 9);
    req(10, 11); acc(11, 10);
    req(15, 10);
    req(10, 20);

    auto check_list = [&](std::int64_t after, std::int64_t limit, bool more, const char* next,
                          const std::vector<std::tuple<const char*, const char*, const char*>>& expected) {
        auto r = invoke(10, {"rl", Action::list, 0, after, limit});
        require(r.at("type").as_string() == "FRIENDS", "expected FRIENDS");
        require(r.at("more").as_bool() == more, "more mismatch");
        require(r.at("next").as_string() == next, "next mismatch");
        const auto& items = r.at("items").as_array();
        require(items.size() == expected.size(), "items size mismatch");
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto& obj = items[i].as_object();
            require(obj.at("peer").as_string() == std::get<0>(expected[i]) &&
                    obj.at("state").as_string() == std::get<1>(expected[i]) &&
                    obj.at("direction").as_string() == std::get<2>(expected[i]),
                    "item mismatch");
        }
    };
    check_list(0, 50, false, "20", {
        {"2", "pending", "in"}, {"7", "pending", "out"}, {"9", "accepted", "both"},
        {"11", "accepted", "both"}, {"15", "pending", "in"}, {"20", "pending", "out"},
    });
    check_list(7, 2, true, "11", {{"9", "accepted", "both"}, {"11", "accepted", "both"}});
    check_list(9, 5, false, "20", {{"11", "accepted", "both"}, {"15", "pending", "in"}, {"20", "pending", "out"}});
    check_list(10, 5, false, "20", {{"11", "accepted", "both"}, {"15", "pending", "in"}, {"20", "pending", "out"}});
    check_list(20, 5, false, "20", {});
    const auto max_cursor = std::numeric_limits<std::int64_t>::max();
    check_list(max_cursor, 5, false, "9223372036854775807", {});

    // max_pending=1 时，第 1 个已入队，第 2 个立即返回 BUSY 且可重试。
    std::vector<std::string> replies;
    bool saw_busy = false;
    for (int i = 0; i < 2; ++i) {
        service.start(10, {"rb" + std::to_string(i), Action::list, 0, 0, 1}, [&](std::string r) {
            replies.push_back(std::move(r));
        });
    }
    require(replies.size() == 1, "expected immediate BUSY");
    auto busy = json::parse(replies[0]).as_object();
    saw_busy = busy.at("type").as_string() == "ERROR" &&
               busy.at("code").as_string() == "BUSY" &&
               busy.at("retryable").as_bool();
    require(saw_busy, "queue-full must return retryable BUSY");
    while (replies.size() < 2) require(io.run_one() != 0, "missing queued callback");
    require(json::parse(replies[1]).as_object().at("type").as_string() == "FRIENDS", "queued list failed");

    runtime.stop();
    io.run();
    reset();
    std::cout << "numeric_order=2,7,9,11,15,20 cross_self=OK max_cursor=OK busy=OK\n";
}
} // namespace

int main()
{
    try {
        auto params = relayim::lab::params();
        auto versions = relayim::storage::migrate(params, "db/migrations");
        if (versions.applied + versions.already_applied != 8) return 1;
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
        test_numeric_order_and_busy();
    } catch (const boost::system::system_error& e) {
        std::cerr << "schema error " << e.code() << '\n';
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "schema error " << e.what() << '\n';
        return 1;
    }
}
