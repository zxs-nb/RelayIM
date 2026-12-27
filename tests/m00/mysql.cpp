#include <utility>

#include <boost/asio/io_context.hpp>
#include <boost/mysql/connection_pool.hpp>
#include <boost/mysql/pool_params.hpp>
#include <boost/test/unit_test.hpp>

BOOST_AUTO_TEST_CASE(mysql_pool_offline)
{
    boost::asio::io_context io;
    boost::mysql::pool_params params;
    boost::mysql::connection_pool pool(io, std::move(params));
    BOOST_CHECK(&pool.get_executor().context() == &io);
}
