#include "groups/group_service.hpp"
#include "groups/membership.hpp"
#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>
#include <algorithm>

namespace relayim::groups {
namespace {
namespace mysql = boost::mysql;
namespace json = boost::json;
using namespace storage;
using namespace std::chrono_literals;

struct Decision {
    std::int64_t gid;
    const char* rejection = nullptr;
};

std::vector<Statement> create(std::int64_t uid, const protocol::GroupCommand& cmd,
                              std::shared_ptr<Decision> result)
{
    // 唯一键仲裁并持有群行锁。用二进制参数比较完整群名，冲突时不改名、不写成员。
    mysql::blob name(cmd.name.begin(), cmd.name.end());
    return {
        Statement::bind("INSERT INTO chat_groups(owner_id,create_cid,name,created_at) "
                        "VALUES({},UUID_TO_BIN({}),{},UTC_TIMESTAMP(6)) ON DUPLICATE KEY UPDATE gid=gid",
                        uid, cmd.cid, name),
        Statement::bind("SELECT gid,name FROM chat_groups WHERE owner_id={} AND create_cid=UUID_TO_BIN({}) "
                        "FOR UPDATE", uid, cmd.cid)
            .then([uid, name, result](const mysql::results& r, std::vector<Statement>& tail) {
                auto rows = r.rows();
                if (rows.size() != 1 || rows[0].size() != 2 || !rows[0][0].is_int64() ||
                    rows[0][0].as_int64() <= 0 || !rows[0][1].is_blob()) return false;
                auto saved = rows[0][1].as_blob();
                if (!std::equal(name.begin(), name.end(), saved.begin(), saved.end())) {
                    result->rejection = "IDEMPOTENCY_CONFLICT";
                    return false;
                }
                result->gid = rows[0][0].as_int64();
                tail.push_back(Statement::bind("INSERT INTO group_members(gid,uid) VALUES({},{}) "
                                               "ON DUPLICATE KEY UPDATE uid=uid", result->gid, uid)
                                   .require([](const mysql::results& m) { return m.affected_rows() <= 1; }));
                return true;
            })
    };
}

std::vector<Statement> join(std::int64_t uid, std::shared_ptr<Decision> result)
{
    return {
        lock_group(result->gid),
        read_members(result->gid).then([uid, result](const mysql::results& r, std::vector<Statement>& tail) {
            Members members;
            if (!decode_members(r, members)) return false;
            if (std::binary_search(members.begin(), members.end(), uid)) return true;
            if (members.size() == max_members) {
                result->rejection = "GROUP_FULL";
                return false;
            }
            tail.push_back(Statement::bind("INSERT INTO group_members(gid,uid) VALUES({},{})", result->gid, uid)
                               .require([](const mysql::results& m) { return m.affected_rows() == 1; }));
            return true;
        })
    };
}

std::string error(const std::string& rid, const char* code, bool retryable = true)
{
    return json::serialize(json::object{{"v", 1}, {"rid", rid}, {"type", "ERROR"},
                                        {"code", code}, {"retryable", retryable}});
}
} // namespace

void GroupService::start(std::int64_t uid, protocol::GroupCommand cmd, Done done)
{
    auto result = std::make_shared<Decision>(Decision{cmd.gid});
    auto steps = cmd.gid ? join(uid, result) : create(uid, cmd, result);
    if (!async_transaction(runtime_, Clock::now() + 2s, 4s, std::move(steps),
        [result, joining = cmd.gid != 0, rid = cmd.rid, done](TransactionResult tx) {
            if (tx.error.status == DbStatus::ok)
                return done(json::serialize(json::object{{"v", 1}, {"rid", rid}, {"type", "GROUP"},
                                                         {"gid", std::to_string(result->gid)}}));
            if (tx.check_failed && tx.rollback_confirmed) {
                if (joining && tx.statement_index == 0) return done(error(rid, "NOT_FOUND", false));
                if (result->rejection) return done(error(rid, result->rejection, false));
            }
            if (tx.error.status == DbStatus::unknown) return done(error(rid, "UNKNOWN"));
            done(error(rid, tx.error.status == DbStatus::busy ? "BUSY" : "TEMPORARY"));
        })) done(error(cmd.rid, "BUSY"));
}
} // namespace relayim::groups
