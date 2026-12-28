#include "message/mysql_message_store.hpp"
#include "storage/transaction.hpp"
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
        [done, to = intent.to, text = intent.text](TransactionResult tx) {
            if (tx.error.status != DbStatus::ok) return done({failure(tx)});
            auto rows = tx.results[0].rows();
            if (rows.empty()) return done({Status::absent});
            auto row = rows[0];
            auto bytes = row[3].as_blob();
            if (row[1].as_string() != "dm" || row[2].as_int64() != to ||
                std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()) != text)
                return done({Status::conflict});
            auto mid = row[0].as_int64();
            done(mid > 0 ? Result{Status::stored, mid} : Result{Status::temporary});
        })) done({Status::busy});
}

void MySqlMessageStore::append(const Intent& intent, Done done)
{
    // 锁住目标头行后，INSERT ... SELECT 读取本事务刚递增的值。
    // 两次 INSERT 之间没有其他自增操作，LAST_INSERT_ID() 属于本租约。
    enum Step : std::size_t { target, message };
    auto check_inbox = [cid = intent.cid](const mysql::results& r) {
        if (!changed_one(r)) return false;
#ifdef RELAYIM_DM_TEST_BARRIERS
        test::barrier(cid, "before");
#endif
        return true;
    };
    std::vector<Statement> steps{
        Statement::bind("SELECT uid FROM users WHERE uid={}", intent.to)
            .require([](const mysql::results& r) { return r.rows().size() == 1; }),
        Statement::bind("INSERT INTO messages(sender_id,cid,kind,target_id,body,created_at) "
                        "VALUES({},UUID_TO_BIN({}),'dm',{},{},UTC_TIMESTAMP(6))",
                        intent.sender, intent.cid, intent.to, mysql::blob(intent.text.begin(), intent.text.end()))
            .require([](const mysql::results& r) {
                return changed_one(r) && r.last_insert_id() > 0 && r.last_insert_id() <= INT64_MAX;
            }),
        Statement::bind("SELECT last_seq FROM inbox_head WHERE uid={} FOR UPDATE", intent.to)
            .require([](const mysql::results& r) {
                if (r.rows().size() != 1) return false;
                auto seq = r.rows()[0][0].as_int64();
                return seq >= 0 && seq < INT64_MAX;
            }),
        Statement::bind("UPDATE inbox_head SET last_seq=last_seq+1 WHERE uid={}", intent.to)
            .require(changed_one),
        Statement::bind("INSERT INTO inbox(uid,seq,mid) "
                        "SELECT uid,last_seq,LAST_INSERT_ID() FROM inbox_head WHERE uid={}", intent.to)
            .require(check_inbox)
    };
    if (!async_transaction(runtime_, Clock::now() + 2s, 4s, std::move(steps),
        [done, cid = intent.cid](TransactionResult tx) {
            if (tx.error.status == DbStatus::ok) {
#ifdef RELAYIM_DM_TEST_BARRIERS
                test::barrier(cid, "after");
#endif
                return done({Status::stored, static_cast<std::int64_t>(tx.results[message].last_insert_id())});
            }
            if (tx.phase == TxPhase::statement && tx.rollback_confirmed) {
                auto ec = tx.error.cause;
                if (tx.statement_index == message && ec == ServerError::er_dup_entry)
                    return done({Status::duplicate});
                if (ec == ServerError::er_lock_deadlock || ec == ServerError::er_lock_wait_timeout)
                    return done({Status::lock_retry});
                if (tx.check_failed) {
                    if (tx.statement_index == target) return done({Status::not_found});
                    std::cerr << "dm invariant failed step=" << tx.statement_index << '\n';
                }
            }
            done({failure(tx)});
        })) done({Status::busy});
}

} // namespace relayim::message
