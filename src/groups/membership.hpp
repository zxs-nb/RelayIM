#pragma once

#include "storage/transaction.hpp"
#include <cstdint>

namespace relayim::groups {
constexpr std::size_t max_members = 32;
using Members = std::vector<std::int64_t>;

// 加入和发送使用同一个串行化点。在群锁释放前，成员集合只能由本事务改变。
inline storage::Statement lock_group(std::int64_t gid)
{
    return storage::Statement::bind("SELECT gid FROM chat_groups WHERE gid={} FOR UPDATE", gid)
        .require([gid](const boost::mysql::results& r) {
            auto rows = r.rows();
            return rows.size() == 1 && rows[0].size() == 1 && rows[0][0] == boost::mysql::field_view(gid);
        });
}

inline storage::Statement read_members(std::int64_t gid)
{
    return storage::Statement::bind(
        "SELECT uid FROM group_members WHERE gid={} ORDER BY uid LIMIT {} FOR UPDATE", gid, max_members + 1);
}

inline bool decode_members(const boost::mysql::results& r, Members& members)
{
    if (r.rows().empty() || r.rows().size() > max_members) return false;
    for (auto row : r.rows()) {
        if (row.size() != 1 || !row[0].is_int64()) return false;
        auto uid = row[0].as_int64();
        if (uid <= 0 || (!members.empty() && uid <= members.back())) return false;
        members.push_back(uid);
    }
    return true;
}
} // namespace relayim::groups
