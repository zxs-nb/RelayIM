#include "app/lab.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/mysql/any_connection.hpp>
#include <boost/mysql/results.hpp>
#include <boost/mysql/with_params.hpp>
#include <iostream>

// 只读实验核对器。按 sender、receiver、cid 限定，绝不输出正文。
int main(int argc, char** argv)
{
    namespace mysql = boost::mysql;
    if (argc != 4) return 2;
    try {
        boost::asio::io_context io;
        mysql::any_connection conn(io);
        conn.connect(relayim::lab::params());
        mysql::results r;
        const auto sender = std::stoll(argv[1]), target = std::stoll(argv[2]);
        conn.execute("SET SESSION innodb_lock_wait_timeout=5", r);
        conn.execute("START TRANSACTION", r);
        // 崩溃后等待原租约释放头行锁，再读已提交的计数。
        conn.execute(mysql::with_params("SELECT last_seq FROM inbox_head WHERE uid={} FOR UPDATE", target), r);
        auto head = r.rows().at(0).at(0).as_int64();
        conn.execute(mysql::with_params(
            "SELECT COUNT(DISTINCT m.mid),COALESCE(MIN(m.mid),0),COUNT(i.uid),"
            "COUNT(IF(i.uid={} AND m.kind='dm' AND m.target_id=i.uid,1,NULL)),"
            "COALESCE(MIN(i.seq),0) FROM messages m LEFT JOIN inbox i ON i.mid=m.mid "
            "WHERE m.sender_id={} AND m.cid=UUID_TO_BIN({})", target, sender, std::string(argv[3])), r);
        for (auto value : r.rows().at(0)) std::cout << value << ' ';
        conn.execute(mysql::with_params(
            "SELECT COUNT(*),COALESCE(MIN(seq),0),COALESCE(MAX(seq),0) FROM inbox WHERE uid={}", target), r);
        std::cout << head;
        for (auto value : r.rows().at(0)) std::cout << ' ' << value;
        std::cout << '\n';
        conn.execute("ROLLBACK", r);
    } catch (const boost::system::system_error& e) {
        std::cerr << "observer error " << e.code() << '\n';
        return 1;
    }
}
