#include "app/lab.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/mysql/any_connection.hpp>
#include <boost/mysql/results.hpp>
#include <boost/mysql/with_params.hpp>
#include <iostream>
#include <thread>

// 仅在独立测试进程持锁。确认节点正等在该 uid 的头行后，父进程才发送 SIGTERM。
int main(int argc, char** argv)
{
    namespace mysql = boost::mysql;
    using namespace std::chrono_literals;
    try {
        if (argc > 2) return 2;
        boost::asio::io_context io;
        mysql::any_connection db(io);
        db.connect(relayim::lab::params());
        mysql::results r;
        if (argc == 1) {
            db.execute("SELECT VERSION(),@@transaction_isolation,@@innodb_flush_log_at_trx_commit,"
                       "@@log_bin,@@sync_binlog", r);
            for (auto field : r.rows().at(0)) std::cout << field << ' ';
            std::cout << '\n';
            return 0;
        }
        const auto uid = std::stoll(argv[1]);
        db.execute("START TRANSACTION", r);
        db.execute(mysql::with_params("SELECT last_seq FROM inbox_head WHERE uid={} FOR UPDATE", uid), r);
        if (r.rows().size() != 1) return 1;
        std::cout << "locked" << std::endl;
        const auto until = std::chrono::steady_clock::now() + 3s;
        do {
            db.execute(mysql::with_params(
                "SELECT COUNT(*) FROM information_schema.PROCESSLIST WHERE DB=DATABASE() "
                "AND ID<>CONNECTION_ID() AND INFO={}",
                "SELECT last_seq FROM inbox_head WHERE uid=" + std::to_string(uid) + " FOR UPDATE"), r);
            if (r.rows().at(0).at(0).as_int64() == 1) {
                std::cout << "waiting" << std::endl;
                std::string cmd;
                if (!std::getline(std::cin, cmd) || cmd != "release") return 1;
                db.execute("ROLLBACK", r);
                return 0;
            }
            std::this_thread::sleep_for(10ms);
        } while (std::chrono::steady_clock::now() < until);
        std::cerr << "missing SQL barrier\n";
    } catch (const boost::system::system_error& e) {
        std::cerr << "lock error " << e.code() << '\n';
    } catch (const std::exception&) {
        std::cerr << "invalid fixture\n";
    }
    return 1;
}
