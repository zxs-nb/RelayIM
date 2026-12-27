#pragma once

#include <boost/mysql/connect_params.hpp>
#include <boost/mysql/pool_params.hpp>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace relayim::db_test {

inline boost::mysql::connect_params params()
{
    auto port_text = std::getenv("RELAYIM_DB_PORT");
    unsigned port = 33306;
    if (port_text) {
        std::string_view value(port_text);
        const auto end = value.data() + value.size();
        auto parsed = std::from_chars(value.data(), end, port);
        if (parsed.ec != std::errc{} || parsed.ptr != end || port < 1024 || port > 65535)
            throw std::invalid_argument("invalid RELAYIM_DB_PORT");
    }

    auto path = std::getenv("RELAYIM_DB_PASSWORD_FILE");
    std::ifstream file(path ? path : "build/m03-lab/db-password");
    boost::mysql::connect_params config;
    if (!std::getline(file, config.password) || config.password.empty())
        throw std::runtime_error("M03 lab password file unavailable");
    config.server_address.emplace_host_and_port("127.0.0.1", static_cast<unsigned short>(port));
    config.username = "relayim_m03";
    config.database = "relayim_m03";
    config.ssl = boost::mysql::ssl_mode::require;
    return config;
}

inline boost::mysql::pool_params pool_params()
{
    auto lab = params();
    boost::mysql::pool_params config;
    config.server_address = std::move(lab.server_address);
    config.username = std::move(lab.username);
    config.password = std::move(lab.password);
    config.database = std::move(lab.database);
    config.ssl = lab.ssl;
    config.max_size = 1;
    config.connect_timeout = std::chrono::seconds(2);
    config.retry_interval = std::chrono::milliseconds(100);
    return config;
}

} // namespace relayim::db_test
