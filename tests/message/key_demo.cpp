#include "app/lab.hpp"
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/mysql/any_connection.hpp>
#include <boost/mysql/common_server_errc.hpp>
#include <boost/mysql/results.hpp>
#include <boost/mysql/with_params.hpp>
#include <iostream>

namespace mysql = boost::mysql;
using namespace std::chrono_literals;

int main()
{
    try {
        boost::asio::io_context io;
        mysql::any_connection first(io), second(io);
        first.connect(relayim::lab::params());
        second.connect(relayim::lab::params());
        mysql::results a, b;
        first.execute("CREATE TABLE IF NOT EXISTS m05_key_demo (k BINARY(16) PRIMARY KEY) ENGINE=InnoDB", a);
        second.execute("SET SESSION innodb_lock_wait_timeout=5", b);
        for (bool commit : {true, false}) {
            first.execute("SELECT UUID()", a);
            std::string key(a.rows().at(0).at(0).as_string());
            auto insert = mysql::with_params("INSERT INTO m05_key_demo VALUES(UUID_TO_BIN({}))", key);
            first.execute("START TRANSACTION", a);
            first.execute(insert, a);
            second.execute("START TRANSACTION", b);
            bool waiting = false, released = false, finished = false, expected = false;
            second.async_execute(insert, b, [&](mysql::error_code ec) {
                finished = true;
                expected = commit ? ec == mysql::common_server_errc::er_dup_entry
                                  : !ec && b.affected_rows() == 1;
            });
            boost::asio::steady_timer timer(io, 250ms);
            timer.async_wait([&](mysql::error_code ec) {
                if (ec || finished) return;
                waiting = true;
                first.async_execute(commit ? "COMMIT" : "ROLLBACK", a,
                    [&](mysql::error_code error) { released = !error; });
            });
            io.run();
            if (!waiting || !released || !finished || !expected) return 1;
            second.execute("ROLLBACK", b);
            std::cout << "second=waiting " << (commit ? "commit=duplicate" : "rollback=inserted") << '\n';
            io.restart();
        }
    } catch (const boost::system::system_error& e) {
        std::cerr << "demo error " << e.code() << '\n';
        return 1;
    }
}
