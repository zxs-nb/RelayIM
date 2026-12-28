// 专用实验库。先占用 mid，等另一发送者经真实节点完成提交和首次拉取。
#include "app/lab.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/mysql/any_connection.hpp>
#include <boost/mysql/results.hpp>
#include <boost/mysql/with_params.hpp>
#include <iostream>

namespace mysql = boost::mysql;

int main(int argc, char** argv)
{
    if (argc != 4) return 2;
    try {
        auto sender = std::stoll(argv[1]), target = std::stoll(argv[2]);
        boost::asio::io_context io;
        mysql::any_connection conn(io);
        conn.connect(relayim::lab::params());
        mysql::results r;
        conn.execute("SELECT VERSION(),@@transaction_isolation,@@innodb_flush_log_at_trx_commit,"
                     "@@log_bin,@@sync_binlog", r);
        std::cout << "mysql isolation flush log_bin sync_binlog:";
        for (auto value : r.rows().at(0)) std::cout << ' ' << value;
        std::cout << '\n';
        conn.execute("START TRANSACTION", r);
        conn.execute(mysql::with_params(
            "INSERT INTO messages(sender_id,cid,kind,target_id,body,created_at) "
            "VALUES({},UUID_TO_BIN({}),'dm',{},'a',UTC_TIMESTAMP(6))", sender, argv[3], target), r);
        auto mid = r.last_insert_id();
        std::cout << mid << std::endl;
        std::uint64_t later;
        if (!(std::cin >> later) || later <= mid) return 1;
        conn.execute(mysql::with_params(
            "UPDATE inbox_head SET last_seq=2 WHERE uid={} AND last_seq=1", target), r);
        if (r.affected_rows() != 1) return 1;
        conn.execute(mysql::with_params("INSERT INTO inbox(uid,seq,mid) VALUES({},2,{})", target, mid), r);
        conn.execute("COMMIT", r);
        conn.execute(mysql::with_params("SELECT mid FROM inbox WHERE uid={} AND mid>{}", target, later), r);
        if (!r.rows().empty()) return 1;
        conn.execute(mysql::with_params("SELECT mid FROM inbox WHERE uid={} AND seq>1", target), r);
        if (r.rows().size() != 1 || r.rows()[0][0].as_int64() != static_cast<std::int64_t>(mid)) return 1;
        std::cout << "mid_filter=0 seq_filter=1\n";
    } catch (const boost::system::system_error& e) {
        std::cerr << "demo error " << e.code() << '\n';
        return 1;
    }
}
