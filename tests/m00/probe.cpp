#define BOOST_TEST_MODULE relayim_dependencies
#include <boost/test/unit_test.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/beast/http.hpp>
#include <boost/charconv.hpp>
#include <boost/json.hpp>
#include <boost/version.hpp>

#include <iostream>
#include <memory>
#include <system_error>

static_assert(BOOST_VERSION == 109200, "RelayIM requires Boost 1.92.0 headers");

BOOST_AUTO_TEST_CASE(post_and_json)
{
    std::cout << "BOOST_VERSION=" << BOOST_VERSION << '\n';
    boost::asio::io_context io;
    auto calls = std::make_shared<int>(0);
    boost::asio::post(io, [calls] { ++*calls; });
    BOOST_TEST(*calls == 0);
    BOOST_TEST(io.run() == 1u);
    BOOST_TEST(*calls == 1);

    const boost::json::object original{{"calls", *calls}};
    const auto decoded = boost::json::parse(boost::json::serialize(original));
    BOOST_TEST(decoded.at("calls").as_int64() == 1);
}

BOOST_AUTO_TEST_CASE(charconv_round_trip)
{
    char buffer[32];
    const auto written = boost::charconv::to_chars(buffer, buffer + sizeof(buffer), 42.5);
    BOOST_REQUIRE(written.ec == std::errc{});
    double value = 0;
    const auto read = boost::charconv::from_chars(buffer, written.ptr, value);
    BOOST_REQUIRE(read.ec == std::errc{});
    BOOST_CHECK(read.ptr == written.ptr);
    BOOST_TEST(value == 42.5);
}

BOOST_AUTO_TEST_CASE(http_request)
{
    namespace http = boost::beast::http;
    const http::request<http::empty_body> req{http::verb::get, "/", 11};
    BOOST_CHECK(req.method() == http::verb::get);
    BOOST_CHECK(req.target() == "/");
    BOOST_TEST(req.version() == 11u);
}
