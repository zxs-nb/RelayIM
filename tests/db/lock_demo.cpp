#include "lab.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/mysql/any_connection.hpp>
#include <boost/mysql/results.hpp>
#include <iostream>

int main()
{
    namespace asio = boost::asio;
    namespace mysql = boost::mysql;
    using namespace std::chrono_literals;
    try {
        asio::io_context io;
        mysql::any_connection first(io), second(io);
        const auto config = relayim::db_test::params();
        first.connect(config);
        second.connect(config);

        mysql::results first_result, second_result;
        first.execute("CREATE TABLE IF NOT EXISTS m03_lock_demo (id INT PRIMARY KEY) ENGINE=InnoDB",
                      first_result);
        first.execute("INSERT IGNORE INTO m03_lock_demo(id) VALUES (1)", first_result);
        first.execute("START TRANSACTION", first_result);
        first.execute("SELECT id FROM m03_lock_demo WHERE id = 1 FOR UPDATE", first_result);
        second.execute("START TRANSACTION", second_result);
        second.execute("SET SESSION innodb_lock_wait_timeout = 5", second_result);
        std::cout << "first=locked\n";
        bool second_finished = false;
        bool commit_started = false;
        bool committed = false;
        bool passed = false;

        second.async_execute("SELECT id FROM m03_lock_demo WHERE id = 1 FOR UPDATE", second_result,
            [&](mysql::error_code ec) {
                second_finished = true;
                passed = commit_started && !ec && second_result.rows().size() == 1;
            });

        asio::steady_timer observation(io, 250ms);
        observation.async_wait([&](mysql::error_code ec) {
            if (ec || second_finished) return;
            std::cout << "second=waiting first=committing\n";
            // Demo uses a separate physical connection, driven asynchronously on the same loop.
            first.async_execute("COMMIT", first_result, [&](mysql::error_code commit_ec) {
                committed = !commit_ec;
            });
            commit_started = true;
        });
        io.run();
        second.execute("ROLLBACK", second_result);
        if (!passed || !committed) return 1;
        std::cout << "second=acquired_after_commit\n";
        return 0;
    } catch (const boost::system::system_error& e) {
        std::cerr << "lock demo: " << e.code().category().name() << '/' << e.code().value() << '\n';
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "lock demo: " << e.what() << '\n';
        return 1;
    }
}
