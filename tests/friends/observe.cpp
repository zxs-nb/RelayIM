#include "app/lab.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/mysql/any_connection.hpp>
#include <boost/mysql/results.hpp>
#include <boost/mysql/with_params.hpp>
#include <iostream>

// 独立连接查两个方向，便于发现反向多写。只打印关系元数据。
int main(int argc, char** argv)
{
    namespace mysql = boost::mysql;
    if (argc != 3) return 2;
    try {
        auto a = std::stoll(argv[1]), b = std::stoll(argv[2]);
        if (a <= 0 || b <= 0 || a == b) return 2;
        boost::asio::io_context io;
        mysql::any_connection conn(io);
        conn.connect(relayim::lab::params());
        mysql::results result;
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
