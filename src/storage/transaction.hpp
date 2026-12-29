#pragma once

#include "storage/mysql_runtime.hpp"
#include <boost/asio/cancel_at.hpp>
#include <boost/mysql/field.hpp>
#include <boost/mysql/results.hpp>
#include <boost/mysql/with_params.hpp>
#include <string>
#include <tuple>
#include <vector>

namespace relayim::storage {

// SQL 结构由调用方代码提供，参数复制为拥有值的 field。
// 仅用于事务安全的 DML/查询。调用方禁止 DDL、会话设置和事务控制语句。
class Statement {
public:
    using Handler = std::function<void(boost::system::error_code)>;

    template <class... Args>
    static Statement bind(boost::mysql::constant_string_view sql, Args&&... args)
    {
        return Statement([sql = std::string(sql.get()),
                          fields = std::make_tuple(boost::mysql::field(std::forward<Args>(args))...)](
            boost::mysql::any_connection& connection, boost::mysql::results& result,
            Clock::time_point deadline, Handler done) {
            std::apply([&](const auto&... field) {
                connection.async_execute(boost::mysql::with_params(boost::mysql::runtime(sql), boost::mysql::field_view(field)...),
                                         result, boost::asio::cancel_at(deadline, std::move(done)));
            }, fields);
        });
    }

    // 在同一租约继续下一步前检验 SQL 后置条件。返回 false 时整笔回滚。
    Statement require(std::function<bool(const boost::mysql::results&)> check) &&
    {
        check_ = std::move(check);
        return std::move(*this);
    }

    // 最后一步可根据锁定读结果生成后续 DML。只允许扩展一次，沿用租约和绝对期限。
    using Expand = std::function<bool(const boost::mysql::results&, std::vector<Statement>&)>;
    Statement then(Expand expand) &&
    {
        expand_ = std::move(expand);
        return std::move(*this);
    }

    bool accepts(const boost::mysql::results& result, std::vector<Statement>* tail) const
    {
        return (!check_ || check_(result)) && (!expand_ || (tail && expand_(result, *tail)));
    }

    void execute(boost::mysql::any_connection& connection, boost::mysql::results& result,
                 Clock::time_point deadline, Handler done) const
    {
        execute_(connection, result, deadline, std::move(done));
    }

private:
    using Execute = std::function<void(boost::mysql::any_connection&, boost::mysql::results&,
                                      Clock::time_point, Handler)>;
    explicit Statement(Execute execute) : execute_(std::move(execute)) {}
    Execute execute_;
    Expand expand_;
    std::function<bool(const boost::mysql::results&)> check_;
};

enum class TxPhase { acquire, isolation, begin, statement, commit };

struct TransactionResult {
    DbError error;
    TxPhase phase = TxPhase::acquire;
    std::size_t statement_index = 0; // 从零起算，仅在 phase == statement 时有意义
    bool check_failed = false;
    bool rollback_confirmed = false;
    boost::system::error_code rollback_error;
    std::vector<boost::mysql::results> results; // 仅提交确认后交付
};

using TransactionHandler = std::function<void(TransactionResult)>;

// false 表示租借队列已满，回调不会执行。SQL 及 COMMIT 共用一个绝对期限，
// 从租借成功起算。ROLLBACK 另有独立的清理期限。
bool async_transaction(MySqlRuntime& runtime, Clock::time_point acquire_deadline,
                       Clock::duration sql_timeout, std::vector<Statement> statements,
                       TransactionHandler handler);

} // namespace relayim::storage
