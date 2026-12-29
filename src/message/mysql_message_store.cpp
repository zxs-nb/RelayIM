#include "message/mysql_message_store.hpp"
#include "groups/membership.hpp"
#include <algorithm>
#include <boost/mysql/common_server_errc.hpp>
#include <iostream>

#ifdef RELAYIM_DM_TEST_BARRIERS
#include "commit_barrier.hpp"
#endif

namespace relayim::message {
namespace {
using namespace storage;
using namespace std::chrono_literals;
namespace mysql = boost::mysql;
using ServerError = mysql::common_server_errc;

Status failure(const TransactionResult& tx)
{
    if (tx.error.status == DbStatus::busy) return Status::busy;
    if (tx.error.status == DbStatus::unknown) return Status::unknown;
    return Status::temporary;
}

bool changed_one(const mysql::results& result)
{
    return result.affected_rows() == 1;
}
} // namespace

void MySqlMessageStore::lookup(const Intent& intent, Done done)
{
    auto query = Statement::bind(
        "SELECT mid,kind,target_id,body FROM messages WHERE sender_id={} AND cid=UUID_TO_BIN({})",
        intent.sender, intent.cid);
    if (!async_transaction(runtime_, Clock::now() + 2s, 4s, {std::move(query)},
        [done, to = intent.to, text = intent.text, group = intent.group](TransactionResult tx) {
            if (tx.error.status != DbStatus::ok) return done({failure(tx)});
            auto rows = tx.results[0].rows();
            if (rows.empty()) return done({Status::absent});
            auto row = rows[0];
            auto bytes = row[3].as_blob();
            if (row[1].as_string() != (group ? "group" : "dm") || row[2].as_int64() != to ||
                std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()) != text)
                return done({Status::conflict});
            auto mid = row[0].as_int64();
            done(mid > 0 ? Result{Status::stored, mid} : Result{Status::temporary});
        })) done({Status::busy});
}

namespace {
using Steps = std::vector<Statement>;

Statement insert_message(const Intent& intent)
{
    return Statement::bind("INSERT INTO messages(sender_id,cid,kind,target_id,body,created_at) "
                           "VALUES({},UUID_TO_BIN({}),{},{},{},UTC_TIMESTAMP(6))",
                           intent.sender, intent.cid, intent.group ? "group" : "dm", intent.to,
                           mysql::blob(intent.text.begin(), intent.text.end()))
        .require([](const mysql::results& r) {
            return changed_one(r) && r.last_insert_id() > 0 && r.last_insert_id() <= INT64_MAX;
        });
}

// 本租约自 messages INSERT 起不再执行自增写。锁住头行再读回本事务刚递增的值。
void deliver(Steps& steps, std::int64_t uid, const std::string& cid)
{
    steps.push_back(Statement::bind("SELECT last_seq FROM inbox_head WHERE uid={} FOR UPDATE", uid)
        .require([](const mysql::results& r) {
            if (r.rows().size() != 1 || r.rows()[0].size() != 1 || !r.rows()[0][0].is_int64()) return false;
            auto seq = r.rows()[0][0].as_int64();
            return seq >= 0 && seq < INT64_MAX;
        }));
    steps.push_back(Statement::bind("UPDATE inbox_head SET last_seq=last_seq+1 WHERE uid={}", uid)
        .require(changed_one));
    steps.push_back(Statement::bind("INSERT INTO inbox(uid,seq,mid) "
                                    "SELECT uid,last_seq,LAST_INSERT_ID() FROM inbox_head WHERE uid={}", uid)
        .require([cid](const mysql::results& r) {
            if (!changed_one(r)) return false;
#ifdef RELAYIM_DM_TEST_BARRIERS
            test::barrier(cid, "before");
#endif
            return true;
        }));
}

Steps group_plan(const Intent& intent, std::shared_ptr<Result> outcome)
{
    return {
        groups::lock_group(intent.to),
        groups::read_members(intent.to).then([intent, outcome](const mysql::results& r, Steps& tail) {
            auto& targets = outcome->recipients;
            if (!groups::decode_members(r, targets)) return false;
            auto sender = std::find(targets.begin(), targets.end(), intent.sender);
            if (sender == targets.end()) {
                outcome->status = Status::forbidden;
                return false;
            }
            targets.erase(sender);
            if (targets.empty()) {
                outcome->status = Status::empty_group;
                return false;
            }
            tail.push_back(insert_message(intent));
            tail.push_back(Statement::bind("INSERT INTO group_fanout(mid,recipients) VALUES(LAST_INSERT_ID(),{})",
                                           targets.size()).require(changed_one));
            for (auto uid : targets) deliver(tail, uid, intent.cid);
            return true;
        })
    };
}
} // namespace

void MySqlMessageStore::append(const Intent& intent, Done done)
{
    auto outcome = std::make_shared<Result>(Result{Status::temporary});
    Steps steps;
    if (intent.group) {
        steps = group_plan(intent, outcome);
    } else {
        steps.push_back(Statement::bind("SELECT uid FROM users WHERE uid={}", intent.to)
            .require([](const mysql::results& r) { return r.rows().size() == 1; }));
        steps.push_back(insert_message(intent));
        deliver(steps, intent.to, intent.cid);
    }
    // 私聊检查用户后插入，群聊先锁群、再读成员。只有 messages 唯一冲突才可回查。
    const std::size_t message = intent.group ? 2 : 1;
    if (!async_transaction(runtime_, Clock::now() + 2s, 4s, std::move(steps),
        [done, cid = intent.cid, outcome, message](TransactionResult tx) {
            if (tx.error.status == DbStatus::ok) {
#ifdef RELAYIM_DM_TEST_BARRIERS
                test::barrier(cid, "after");
#endif
                return done({Status::stored, static_cast<std::int64_t>(tx.results[message].last_insert_id()),
                             std::move(outcome->recipients)});
            }
            if (tx.phase == TxPhase::statement && tx.rollback_confirmed) {
                auto ec = tx.error.cause;
                if (tx.statement_index == message && ec == ServerError::er_dup_entry)
                    return done({Status::duplicate});
                if (ec == ServerError::er_lock_deadlock || ec == ServerError::er_lock_wait_timeout)
                    return done({Status::lock_retry});
                if (tx.check_failed) {
                    if (tx.statement_index == 0) return done({Status::not_found});
                    if (outcome->status != Status::temporary) return done({outcome->status});
                    std::cerr << "message invariant failed step=" << tx.statement_index << '\n';
                }
            }
            done({failure(tx)});
        })) done({Status::busy});
}
} // namespace relayim::message
