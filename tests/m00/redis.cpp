#include <boost/asio/io_context.hpp>
#include <boost/redis/connection.hpp>
#include <boost/redis/request.hpp>
#include <boost/redis/src.hpp> // 仅此翻译单元编译 Redis 实现。
#include <boost/test/unit_test.hpp>

BOOST_AUTO_TEST_CASE(redis_request_offline)
{
    boost::asio::io_context io;
    boost::redis::connection connection(io);
    boost::redis::request request;
    request.push("PING");
    BOOST_CHECK(&connection.get_executor().context() == &io);
    BOOST_CHECK(request.payload() == "*1\r\n$4\r\nPING\r\n");
}
