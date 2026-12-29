#include "storage/transaction.hpp"

#include <boost/asio/cancel_after.hpp>
#include <boost/mysql/is_fatal_error.hpp>
#include <stdexcept>

namespace relayim::storage {
namespace asio = boost::asio;
namespace mysql = boost::mysql;

namespace {

class Transaction : public std::enable_shared_from_this<Transaction> {
public:
    Transaction(Clock::duration timeout, std::vector<Statement> statements, TransactionHandler handler)
        : timeout_(timeout), statements_(std::move(statements)), handler_(std::move(handler))
    {
        result_.results.resize(statements_.size());
    }

    void acquired(DbError error, mysql::pooled_connection lease)
    {
        if (error.status != DbStatus::ok) {
            result_.error = error;
            finish();
            return;
        }
        lease_ = std::move(lease);
        deadline_ = Clock::now() + timeout_;
        run_control(TxPhase::isolation, "SET SESSION TRANSACTION ISOLATION LEVEL READ COMMITTED");
    }

private:
    void run_control(TxPhase phase, mysql::string_view sql)
    {
        result_.phase = phase;
        if (Clock::now() >= deadline_) {
            fail(asio::error::timed_out, true);
            return;
        }
        lease_->async_execute(sql, control_result_, asio::cancel_at(deadline_,
            [self = shared_from_this()](mysql::error_code ec) { self->advance(ec); }));
    }

    void advance(mysql::error_code ec)
    {
        if (ec) {
            if (result_.phase == TxPhase::commit) result_.error.status = DbStatus::unknown;
            fail(ec, !mysql::is_fatal_error(ec));
            return;
        }
        switch (result_.phase) {
        case TxPhase::isolation:
            run_control(TxPhase::begin, "START TRANSACTION");
            break;
        case TxPhase::begin:
            active_ = true;
            next_statement();
            break;
        case TxPhase::statement: {
            const auto i = result_.statement_index;
            std::vector<Statement> tail;
            auto output = !expanded_ && i + 1 == statements_.size() ? &tail : nullptr;
            if (!statements_[i].accepts(result_.results[i], output)) {
                result_.check_failed = true;
                fail(asio::error::invalid_argument, true);
                return;
            }
            // 当前 SQL 回调及校验均已完成，扩容不会使在途操作的引用失效。
            if (!tail.empty()) {
                expanded_ = true;
                for (auto& step : tail) statements_.push_back(std::move(step));
                result_.results.resize(statements_.size());
            }
            ++result_.statement_index;
            next_statement();
            break;
        }
        case TxPhase::commit:
            finish();
            break;
        case TxPhase::acquire:
            break;
        }
    }

    void next_statement()
    {
        auto index = result_.statement_index;
        if (index == statements_.size()) {
            run_control(TxPhase::commit, "COMMIT AND NO CHAIN NO RELEASE");
            return;
        }
        result_.phase = TxPhase::statement;
        if (Clock::now() >= deadline_) {
            fail(asio::error::timed_out, true);
            return;
        }
        statements_[index].execute(lease_.get(), result_.results[index], deadline_,
            [self = shared_from_this()](mysql::error_code ec) { self->advance(ec); });
    }

    void fail(mysql::error_code ec, bool can_rollback)
    {
        if (result_.error.status != DbStatus::unknown) result_.error.status = DbStatus::failed;
        result_.error.cause = ec;

        // 超时取消或传输/协议错误后连接可能残留迟到包，先显式断连再归还触发池重连。
        if (!can_rollback) {
            close_and_finish();
            return;
        }
        if (!active_) {
            finish();
            return;
        }
        auto cleanup_deadline = Clock::now() + std::chrono::seconds(2);
        lease_->async_execute("ROLLBACK AND NO CHAIN NO RELEASE", control_result_,
            asio::cancel_at(cleanup_deadline, [self = shared_from_this()](mysql::error_code rollback_ec) {
                self->result_.rollback_confirmed = !rollback_ec;
                self->result_.rollback_error = rollback_ec;
                if (mysql::is_fatal_error(rollback_ec)) {
                    self->close_and_finish();
                    return;
                }
                self->finish();
            }));
    }

    void close_and_finish()
    {
        if (!lease_.valid()) {
            finish();
            return;
        }
        // TLS 下服务端若仍阻塞于行锁不会发 close_notify，限时取消后底层仍同步关闭 TCP 套接字。
        lease_->async_close(asio::cancel_after(std::chrono::milliseconds(200),
            [self = shared_from_this()](mysql::error_code) { self->finish(); }));
    }

    void finish()
    {
        if (result_.error.status != DbStatus::ok) result_.results.clear();
        lease_ = {}; // COM_RESET_CONNECTION 清理会话字段和残余事务
        handler_(std::move(result_));
    }

    const Clock::duration timeout_;
    std::vector<Statement> statements_;
    bool expanded_ = false;
    TransactionHandler handler_;
    mysql::pooled_connection lease_;
    mysql::results control_result_;
    TransactionResult result_;
    Clock::time_point deadline_;
    bool active_ = false;
};

} // namespace

bool async_transaction(MySqlRuntime& runtime, Clock::time_point acquire_deadline,
                       Clock::duration sql_timeout, std::vector<Statement> statements,
                       TransactionHandler handler)
{
    if (sql_timeout <= Clock::duration::zero()) throw std::invalid_argument("invalid SQL timeout");
    auto op = std::make_shared<Transaction>(sql_timeout, std::move(statements), std::move(handler));
    return runtime.async_acquire(acquire_deadline,
        [op](DbError error, mysql::pooled_connection lease) { op->acquired(error, std::move(lease)); });
}

} // namespace relayim::storage
