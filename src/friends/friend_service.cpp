#include "friends/friend_service.hpp"
#include "protocol/frame_codec.hpp"
#include "storage/transaction.hpp"
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>
#include <algorithm>

namespace relayim::friends {
namespace {
namespace json = boost::json;
using namespace storage;
using namespace std::chrono_literals;
using protocol::FriendCommand;
using Action = FriendCommand::Action;

std::string error(const FriendCommand& cmd, const char* code = "TEMPORARY", bool retryable = true)
{
    return json::serialize(json::object{{"v", 1}, {"type", "ERROR"}, {"rid", cmd.rid},
                                       {"code", code}, {"retryable", retryable}});
}

std::vector<Statement> plan(std::int64_t uid, const FriendCommand& cmd)
{
    if (cmd.action == Action::list) {
        // 每个方向至多读取 limit+1 条。两段不相交，外层最多排序 102 条。
        auto count = cmd.limit + 1;
        return {Statement::bind(
            "(SELECT hi AS peer,requested_by,state FROM friendships "
            "WHERE lo={} AND hi>{} ORDER BY hi LIMIT {}) UNION ALL "
            "(SELECT lo AS peer,requested_by,state FROM friendships "
            "WHERE hi={} AND lo>{} ORDER BY lo LIMIT {}) ORDER BY peer LIMIT {}",
            uid, cmd.after, count, uid, cmd.after, count, count)};
    }

    auto [lo, hi] = std::minmax(uid, cmd.peer);
    auto exists = [](const boost::mysql::results& r) { return !r.rows().empty(); };
    if (cmd.action == Action::request) {
        // 主键仲裁。重复键只取锁，保留首次申请人和当前状态。
        return {
            Statement::bind("SELECT uid FROM users WHERE uid={}", cmd.peer).require(exists),
            Statement::bind("INSERT INTO friendships(lo,hi,requested_by,state) VALUES({},{},{},'pending') "
                            "ON DUPLICATE KEY UPDATE requested_by=requested_by", lo, hi, uid),
            Statement::bind("SELECT state FROM friendships WHERE lo={} AND hi={}", lo, hi)
        };
    }
    // 先锁定同一对，缺行时终止，避免后续 UPDATE 接受刚刚并发插入的申请。
    return {
        Statement::bind("SELECT requested_by,state FROM friendships WHERE lo={} AND hi={} FOR UPDATE",
                        lo, hi).require(exists),
        Statement::bind("UPDATE friendships SET state='accepted' "
                        "WHERE lo={} AND hi={} AND requested_by={} AND state='pending'", lo, hi, cmd.peer)
    };
}

bool valid_state(std::string_view state)
{
    return state == "pending" || state == "accepted";
}

std::string page(std::int64_t uid, const FriendCommand& cmd, boost::mysql::rows_view rows)
{
    json::array items;
    auto next = cmd.after;
    for (auto row : rows) {
        if (items.size() == static_cast<std::size_t>(cmd.limit)) break;
        if (row.size() != 3 || !row[0].is_int64() || !row[1].is_int64() || !row[2].is_string())
            return error(cmd);
        const auto peer = row[0].as_int64();
        const auto owner = row[1].as_int64();
        const auto state = row[2].as_string();
        if (peer <= next || peer == uid || (owner != uid && owner != peer) || !valid_state(state))
            return error(cmd);
        const char* direction = state == "accepted" ? "both" : (owner == uid ? "out" : "in");
        items.emplace_back(json::object{{"peer", std::to_string(peer)}, {"state", state},
                                        {"direction", direction}});
        next = peer;
    }
    // 固定枚举与十进制 ID 每项不足 100 字节，最多 50 项。发送前仍核验实际帧预算。
    const bool more = items.size() < rows.size();
    auto body = json::serialize(json::object{{"v", 1}, {"type", "FRIENDS"}, {"rid", cmd.rid},
        {"items", std::move(items)}, {"next", std::to_string(next)}, {"more", more}});
    return body.size() <= protocol::FrameCodec::max_body_size ? body : error(cmd);
}

std::string response(std::int64_t uid, const FriendCommand& cmd, const TransactionResult& tx)
{
    if (tx.error.status != DbStatus::ok) {
        if (tx.check_failed && tx.rollback_confirmed) return error(cmd, "NOT_FOUND", false);
        if (tx.error.status == DbStatus::busy) return error(cmd, "BUSY");
        if (tx.error.status == DbStatus::unknown && cmd.action != Action::list)
            return error(cmd, "UNKNOWN");
        return error(cmd);
    }
    if (cmd.action == Action::list) {
        if (tx.results.empty()) return error(cmd);
        return page(uid, cmd, tx.results.front().rows());
    }

    json::object reply{{"v", 1}, {"type", "FRIEND_STATE"}, {"rid", cmd.rid},
                       {"peer", std::to_string(cmd.peer)}};
    if (cmd.action == Action::request) {
        if (tx.results.empty()) return error(cmd);
        auto rows = tx.results.back().rows();
        if (rows.size() != 1 || rows[0].size() != 1 || !rows[0][0].is_string()) return error(cmd);
        const auto state = rows[0][0].as_string();
        if (!valid_state(state)) return error(cmd);
        reply["state"] = state;
    } else {
        if (tx.results.size() != 2) return error(cmd);
        auto front_rows = tx.results.front().rows();
        if (front_rows.size() != 1 || front_rows[0].size() != 2 ||
            !front_rows[0][0].is_int64() || !front_rows[0][1].is_string())
            return error(cmd);
        const auto owner = front_rows[0][0].as_int64();
        const auto prev_state = front_rows[0][1].as_string();
        if ((owner != uid && owner != cmd.peer) || !valid_state(prev_state)) return error(cmd);
        if (owner != cmd.peer) return error(cmd, "FORBIDDEN", false);
        const auto expected_affected = prev_state == "pending" ? 1u : 0u;
        if (tx.results.back().affected_rows() != expected_affected) return error(cmd);
        reply["state"] = "accepted";
    }
    return json::serialize(reply);
}
} // namespace

void FriendService::start(std::int64_t uid, FriendCommand cmd, Done done)
{
    if (cmd.action != Action::list && cmd.peer == uid) return done(error(cmd, "FORBIDDEN", false));
    if (!async_transaction(runtime_, Clock::now() + 2s, 4s, plan(uid, cmd),
        [uid, cmd, done](TransactionResult tx) { done(response(uid, cmd, tx)); }))
        done(error(cmd, "BUSY"));
}

} // namespace relayim::friends
