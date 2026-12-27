#include "auth/mysql_users.hpp"
#include "storage/transaction.hpp"
#include <boost/mysql/common_server_errc.hpp>

namespace relayim::auth {
namespace {
using namespace storage;
using namespace std::chrono_literals;

Status failure(const TransactionResult& result)
{
    if (result.error.status == DbStatus::busy) return Status::busy;
    if (result.error.status == DbStatus::unknown) return Status::unknown;
    return Status::temporary;
}
} // namespace

void MySqlUsers::create(std::string name, std::string hash, Done done)
{
    // LAST_INSERT_ID 只在刚插入用户的同一租约内读取。
    std::vector<Statement> steps{
        Statement::bind("INSERT INTO users(name,pass_hash,created_at) VALUES ({},{},UTC_TIMESTAMP(6))",
                        name, hash),
        Statement::bind("INSERT INTO inbox_head(uid) VALUES (LAST_INSERT_ID())")
    };
    if (!async_transaction(runtime_, Clock::now() + 2s, 4s, std::move(steps),
        [done](TransactionResult result) {
            if (result.error.status == DbStatus::ok) {
                auto uid = result.results[0].last_insert_id();
                if (uid && uid <= INT64_MAX) return done({Status::ok, static_cast<std::int64_t>(uid)});
                return done({Status::unknown});
            }
            if (result.phase == TxPhase::statement && result.statement_index == 0 &&
                result.error.cause == boost::mysql::common_server_errc::er_dup_entry)
                return done({Status::name_taken});
            done({failure(result)});
        })) done({Status::busy});
}

void MySqlUsers::find(std::string name, Done done)
{
    if (!async_transaction(runtime_, Clock::now() + 2s, 4s,
        {Statement::bind("SELECT uid,pass_hash FROM users WHERE name={}", name)},
        [done](TransactionResult result) {
            if (result.error.status != DbStatus::ok) return done({failure(result)});
            auto rows = result.results[0].rows();
            if (rows.empty()) return done({Status::failed});
            const auto uid = rows[0][0].as_int64();
            auto hash = rows[0][1].as_blob();
            if (uid <= 0 || hash.empty()) return done({Status::failed});
            done({Status::ok, uid, std::string(hash.begin(), hash.end())});
        })) done({Status::busy});
}

} // namespace relayim::auth
