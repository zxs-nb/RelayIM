#pragma once

#include <boost/mysql/connect_params.hpp>
#include <cstddef>
#include <filesystem>

namespace relayim::storage {

struct MigrationReport {
    std::size_t already_applied = 0;
    std::size_t applied = 0;
};

// 仅在独立迁移进程或阻塞线程调用。使用专用连接，退出时关闭并释放迁移锁。
MigrationReport migrate(const boost::mysql::connect_params& params,
                        const std::filesystem::path& directory);

} // namespace relayim::storage
