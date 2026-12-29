#include "app/lab.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/mysql/any_connection.hpp>
#include <boost/mysql/results.hpp>
#include <boost/mysql/with_params.hpp>
#include <iostream>
#include <thread>

namespace mysql = boost::mysql;
namespace {
using namespace std::chrono_literals;

// 独立测试连接设屏障，等待目标语句真正到达。只查数目，不取其他连接的 SQL。
void wait_for(mysql::any_connection& db, const std::string& pattern)
{
    mysql::results r;
    const auto until = std::chrono::steady_clock::now() + 2s;
    do {
        db.execute(mysql::with_params("SELECT COUNT(*) FROM information_schema.PROCESSLIST "
                                      "WHERE DB=DATABASE() AND ID<>CONNECTION_ID() AND INFO LIKE {}", pattern), r);
        if (r.rows()[0][0].as_int64() == 1) return;
        std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < until);
    throw std::runtime_error("missing SQL barrier");
}

void block(mysql::any_connection& db, std::string_view mode, long long uid, long long first)
{
    mysql::results r;
    db.execute("START TRANSACTION", r);
    if (mode == "--join")
        db.execute(mysql::with_params("SELECT uid FROM users WHERE uid={} FOR UPDATE", uid), r);
    else
        db.execute(mysql::with_params("SELECT last_seq FROM inbox_head WHERE uid={} FOR UPDATE", uid), r);
    if (r.rows().size() != 1) throw std::runtime_error("missing fixture");
    std::cout << "locked" << std::endl;
    wait_for(db, mode == "--join" ? "INSERT INTO group_members%" :
             "SELECT last_seq FROM inbox_head WHERE uid=" + std::to_string(uid) + " FOR UPDATE");
    if (mode == "--fail") {
        // 第二个头行已阻塞，此刻第一行必须仍由发送事务持有。
        mysql::error_code ec;
        mysql::diagnostics diag;
        db.execute(mysql::with_params("SELECT last_seq FROM inbox_head WHERE uid={} FOR UPDATE NOWAIT", first),
                   r, ec, diag);
        if (ec.value() != 3572) throw std::runtime_error("first head not locked");
        std::cout << "first-held" << std::endl;
        std::string release;
        if (!std::getline(std::cin, release) || release != "release") throw std::runtime_error("release");
    } else {
        std::cout << "first-held" << std::endl;
        wait_for(db, "SELECT gid FROM chat_groups WHERE gid=% FOR UPDATE");
        std::cout << "second-waiting" << std::endl;
    }
    db.execute("ROLLBACK", r);
}

void observe(mysql::any_connection& db, long long gid)
{
    mysql::results r;
    // 等所有先到的事务释放群锁，包括超时断连后的服务端清理。
    db.execute("START TRANSACTION", r);
    db.execute(mysql::with_params("SELECT gid FROM chat_groups WHERE gid={} FOR UPDATE", gid), r);
    if (r.rows().size() != 1) throw std::runtime_error("missing group");
    auto print = [&](const char* tag) {
        for (auto row : r.rows()) {
            std::cout << tag;
            for (auto value : row) std::cout << ' ' << value;
            std::cout << '\n';
        }
    };
    db.execute(mysql::with_params("SELECT g.uid,h.last_seq FROM group_members g "
                                  "JOIN inbox_head h USING(uid) WHERE g.gid={} ORDER BY g.uid", gid), r);
    print("member");
    db.execute(mysql::with_params("SELECT m.mid,m.sender_id,COALESCE(f.recipients,0),COUNT(i.uid) "
                                  "FROM messages m LEFT JOIN group_fanout f USING(mid) LEFT JOIN inbox i USING(mid) "
                                  "WHERE m.kind='group' AND m.target_id={} GROUP BY m.mid ORDER BY m.mid", gid), r);
    print("message");
    db.execute(mysql::with_params("SELECT i.mid,i.uid,i.seq FROM inbox i JOIN messages m USING(mid) "
                                  "WHERE m.kind='group' AND m.target_id={} ORDER BY i.mid,i.uid", gid), r);
    print("copy");
    db.execute("ROLLBACK", r);
}
} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc < 2) return 2;
        boost::asio::io_context io;
        mysql::any_connection db(io);
        db.connect(relayim::lab::params());
        std::string_view mode = argv[1];
        if (argc == 2) observe(db, std::stoll(argv[1]));
        else if (argc == 3 && (mode == "--join" || mode == "--send"))
            block(db, mode, std::stoll(argv[2]), 0);
        else if (argc == 4 && mode == "--fail")
            block(db, mode, std::stoll(argv[2]), std::stoll(argv[3]));
        else return 2;
    } catch (const boost::system::system_error& e) {
        std::cerr << "group observer error " << e.code() << '\n';
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "group observer: " << e.what() << '\n';
        return 1;
    }
}
