#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <chrono>
#include <iostream>
#include <thread>

int main() {
    boost::asio::io_context io;
    boost::asio::steady_timer timer(io, std::chrono::seconds(30));
    bool cancelled = false;
    timer.async_wait([generation = 7, &cancelled](boost::system::error_code ec) {
        cancelled = ec == boost::asio::error::operation_aborted;
        std::cout << "thread=" << std::this_thread::get_id()
                  << " generation=" << generation << " cancelled=" << cancelled << '\n';
    });
    const auto count = timer.cancel();
    const auto handlers = io.run();
    return count == 1 && handlers == 1 && cancelled ? 0 : 1;
}
