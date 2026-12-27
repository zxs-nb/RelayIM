#include "storage/migrations.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/mysql/any_connection.hpp>
#include <boost/mysql/results.hpp>
#include <boost/mysql/with_params.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace relayim::storage {
namespace mysql = boost::mysql;
namespace fs = std::filesystem;
namespace {

struct Migration {
    unsigned version;
    std::string name;
    std::string sql;
};

std::string read_sql(const fs::path& path)
{
    constexpr std::size_t max_sql_size = 1024 * 1024;
    auto size = fs::file_size(path);
    if (!size || size > max_sql_size) throw std::runtime_error("invalid migration file size");
    std::ifstream file(path, std::ios::binary);
    std::string sql(size, '\0');
    if (!file.read(sql.data(), sql.size()) || file.peek() != std::char_traits<char>::eof() ||
        sql.find_first_not_of(" \r\n\t") == std::string::npos) {
        throw std::runtime_error("cannot read migration SQL");
    }
    return sql;
}

std::vector<Migration> load_migrations(const fs::path& directory)
{
    std::vector<Migration> migrations;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (entry.path().extension() != ".sql") continue;
        auto name = entry.path().filename().string();
        if (name == "000_schema_migrations.sql") continue;
        if (!entry.is_regular_file() || name.size() < 9 || name.size() > 128 ||
            name[3] != '_' || name.find_first_not_of("0123456789", 0) != 3 ||
            name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.") != std::string::npos) {
            throw std::runtime_error("invalid migration filename");
        }
        auto version = static_cast<unsigned>(std::stoi(name.substr(0, 3)));
        migrations.push_back({version, std::move(name), read_sql(entry.path())});
    }
    std::sort(migrations.begin(), migrations.end(), [](const Migration& a, const Migration& b) {
        return a.version < b.version;
    });
    for (std::size_t i = 0; i < migrations.size(); ++i) {
        if (migrations[i].version != i + 1) throw std::runtime_error("migration version gap or duplicate");
    }
    return migrations;
}

template <class Request>
void execute(mysql::any_connection& connection, const Request& query, mysql::results& result,
             const std::string& stage)
{
    mysql::error_code ec;
    mysql::diagnostics diagnostics;
    connection.execute(query, result, ec, diagnostics);
    if (ec) throw boost::system::system_error(ec, stage);
}

} // namespace

MigrationReport migrate(const mysql::connect_params& params, const fs::path& directory)
{
    if (params.database.empty() || params.multi_queries) {
        throw std::invalid_argument("migrations require a database and single statements");
    }
    const auto bootstrap = read_sql(directory / "000_schema_migrations.sql");
    const auto migrations = load_migrations(directory);

    boost::asio::io_context io;
    mysql::any_connection connection(io);
    mysql::error_code ec;
    mysql::diagnostics diagnostics;
    connection.connect(params, ec, diagnostics);
    if (ec) throw boost::system::system_error(ec, "migration connect");

    mysql::results result;
    execute(connection, "SET SESSION lock_wait_timeout = 10, autocommit = 1",
            result, "migration session setup");
    execute(connection, "SELECT GET_LOCK(CONCAT('relayim:', LEFT(DATABASE(), 56)), 5)",
            result, "migration lock");
    if (result.rows().at(0).at(0) != mysql::field_view(1)) {
        throw std::runtime_error("migration lock not acquired");
    }

    execute(connection, bootstrap, result, "migration ledger setup");
    execute(connection, "SELECT version, name FROM relayim_schema_migrations ORDER BY version",
            result, "migration ledger read");
    MigrationReport report;
    for (auto row : result.rows()) {
        if (report.already_applied == migrations.size()) {
            throw std::runtime_error("migration ledger has unknown version");
        }
        const auto& expected = migrations[report.already_applied];
        if (row.at(0).as_uint64() != expected.version || row.at(1).as_string() != expected.name) {
            throw std::runtime_error("migration ledger does not match local version sequence");
        }
        ++report.already_applied;
    }

    for (std::size_t i = report.already_applied; i < migrations.size(); ++i) {
        const auto& migration = migrations[i];
        execute(connection, migration.sql, result, migration.name);
        execute(connection, mysql::with_params(
            "INSERT INTO relayim_schema_migrations(version, name) VALUES ({}, {})",
            migration.version, migration.name), result, "migration ledger write");
        ++report.applied;
    }
    connection.close(ec, diagnostics); // 连接关闭亦释放命名锁
    return report;
}

} // namespace relayim::storage
