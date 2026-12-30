// 压测观察器只读取本轮账号。用一致性快照同时核对发送键、实际扇出、收件箱和头行。
#include "app/lab.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/mysql/any_connection.hpp>
#include <boost/mysql/results.hpp>
#include <boost/mysql/with_params.hpp>
#include <iostream>
#include <set>
#include <string>

int main(int argc, char** argv)
{
    namespace mysql = boost::mysql;
    try {
        if (argc < 3 || argc % 2 != 1) return 2;
        const auto port = std::getenv("RELAYIM_DB_PORT");
        if (!port || std::string_view(port) != "33341") return 2;

        std::set<std::int64_t> receivers;
        const int first_receiver = 1 + argc / 2;
        for (int i = first_receiver; i < argc; ++i)
            receivers.insert(std::stoll(argv[i]));

        boost::asio::io_context io;
        mysql::any_connection db(io);
        db.connect(relayim::lab::params());
        mysql::results result;
        db.execute("SHOW GLOBAL STATUS WHERE Variable_name IN "
                   "('Innodb_row_lock_waits','Innodb_row_lock_time')", result);
        for (auto row : result.rows())
            std::cout << "status " << row[0] << ' ' << row[1] << '\n';

        db.execute("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ", result);
        db.execute("START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY", result);
        for (int i = 1; i < first_receiver; ++i) {
            const auto sender = std::stoll(argv[i]);
            db.execute(mysql::with_params(
                "SELECT BIN_TO_UUID(cid),target_id,mid,kind='dm' AND OCTET_LENGTH(body)=128 "
                "FROM messages WHERE sender_id={}", sender), result);
            for (auto row : result.rows()) {
                if (row[3].as_int64() != 1) return 1;
                std::cout << "message " << sender << ' ' << row[0] << ' '
                          << row[1] << ' ' << row[2] << '\n';
            }
            // 也查目标集合之外的投递，否则多发给第三人的副本会漏检。
            db.execute(mysql::with_params(
                "SELECT i.uid,i.seq,i.mid FROM inbox i JOIN messages m ON i.mid=m.mid "
                "WHERE m.sender_id={}", sender), result);
            for (auto row : result.rows())
                if (!receivers.count(row[0].as_int64()))
                    std::cout << "inbox " << row[0] << ' ' << row[1] << ' ' << row[2] << '\n';
        }
        for (auto uid : receivers) {
            db.execute(mysql::with_params("SELECT last_seq FROM inbox_head WHERE uid={}", uid), result);
            std::cout << "head " << uid << ' ' << result.rows().at(0).at(0) << '\n';
            db.execute(mysql::with_params("SELECT seq,mid FROM inbox WHERE uid={} ORDER BY seq", uid), result);
            for (auto row : result.rows())
                std::cout << "inbox " << uid << ' ' << row[0] << ' ' << row[1] << '\n';
        }
        db.execute("COMMIT", result);
    } catch (const boost::system::system_error& error) {
        std::cerr << "bench observer error " << error.code() << '\n';
        return 1;
    } catch (const std::exception&) {
        std::cerr << "invalid benchmark snapshot\n";
        return 1;
    }
}
