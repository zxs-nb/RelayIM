#include "app/lab.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/mysql/any_connection.hpp>
#include <boost/mysql/results.hpp>
#include <boost/mysql/with_params.hpp>
#include <iostream>
#include <thread>

// 独立连接查两个方向，便于发现反向多写。只打印关系元数据。
int main(int argc, char** argv)
{
    namespace mysql = boost::mysql;
    const bool lock = argc == 4 && std::string_view(argv[3]) == "--lock";
    if (!lock && argc != 3) return 2;
    try {
        auto a = std::stoll(argv[1]), b = std::stoll(argv[2]);
        if (a <= 0 || b <= 0 || a == b) return 2;
        boost::asio::io_context io;
        mysql::any_connection conn(io);
        conn.connect(relayim::lab::params());
        mysql::results result;
        if (lock) {
            using namespace std::chrono_literals;
            conn.execute("START TRANSACTION", result);
            conn.execute(mysql::with_params("SELECT lo FROM friendships WHERE lo={} AND hi={} FOR UPDATE",
                                            a, b), result);
            if (result.rows().size() != 1) return 1;
            const auto release = std::chrono::steady_clock::now() + 5500ms;
            std::cout << "locked" << std::endl;
            // 只取当前实验账号下阻塞的申请连接号，不输出 SQL 或其他会话内容。
            bool found = false;
            for (int i = 0; i < 40; ++i) {
                conn.execute("SELECT ID FROM information_schema.PROCESSLIST WHERE DB=DATABASE() "
                             "AND INFO LIKE 'INSERT INTO friendships%'", result);
                if (result.rows().size() == 1) {
                    found = true;
                    break;
                }
                std::this_thread::sleep_for(50ms);
            }
            if (!found) return 1;
            std::cout << result.rows()[0][0] << std::endl;
            std::this_thread::sleep_until(release);
            conn.execute("ROLLBACK", result);
            std::this_thread::sleep_for(500ms);
            conn.execute("SELECT ID FROM information_schema.PROCESSLIST "
                         "WHERE DB=DATABASE() AND ID<>CONNECTION_ID()", result);
            for (auto row : result.rows()) std::cout << row[0] << '\n';
            return 0;
        }
        conn.execute(mysql::with_params(
            "SELECT lo,hi,requested_by,state FROM friendships "
            "WHERE (lo={} AND hi={}) OR (lo={} AND hi={})", a, b, b, a), result);
        for (auto row : result.rows())
            std::cout << row[0] << ' ' << row[1] << ' ' << row[2] << ' ' << row[3].as_string() << '\n';
    } catch (const boost::system::system_error& e) {
        std::cerr << "friend observer error " << e.code() << '\n';
        return 1;
    } catch (const std::exception&) {
        return 2;
    }
}
