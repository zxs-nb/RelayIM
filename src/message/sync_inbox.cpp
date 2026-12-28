#include "message/sync_inbox.hpp"
#include "protocol/frame_codec.hpp"
#include "storage/transaction.hpp"
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>

namespace relayim::message {
namespace {
namespace json = boost::json;
using namespace storage;
using namespace std::chrono_literals;

std::string error(const std::string& rid, bool busy = false)
{
    return json::serialize(json::object{{"v", 1}, {"type", "ERROR"}, {"rid", rid},
        {"code", busy ? "BUSY" : "TEMPORARY"}, {"retryable", true}});
}

std::string page(const protocol::Sync& request, boost::mysql::rows_view rows)
{
    auto next = request.after;
    json::object reply{{"v", 1}, {"type", "PAGE"}, {"rid", request.rid},
                       {"items", json::array{}}, {"next", ""}, {"more", false}};
    // 空数组已计入括号。false 比 true 多一个字节，next 只补十进制数字。
    auto size = json::serialize(reply).size();
    auto& items = reply.at("items").as_array();
    for (auto row : rows) {
        if (items.size() == static_cast<std::size_t>(request.limit)) break;
        auto seq = row[0].as_int64();
        if (seq <= next || seq - next != 1) return error(request.rid);
        auto body = row[5].as_blob();
        json::object item{{"seq", std::to_string(seq)}, {"mid", std::to_string(row[1].as_int64())},
                          {"from", std::to_string(row[2].as_int64())}, {"kind", row[3].as_string()},
                          {"target", std::to_string(row[4].as_int64())},
                          {"text", json::string_view(reinterpret_cast<const char*>(body.data()), body.size())}};
        size += json::serialize(item).size() + (items.empty() ? 0 : 1);
        const bool more = items.size() + 1 < rows.size();
        if (size + item.at("seq").as_string().size() - (more ? 1 : 0) > protocol::FrameCodec::max_body_size)
            break;
        items.emplace_back(std::move(item));
        next = seq;
    }
    if (items.empty() && !rows.empty()) return error(request.rid);
    reply.at("next") = std::to_string(next);
    reply.at("more") = items.size() < rows.size();
    return json::serialize(reply);
}
} // namespace

void SyncInbox::start(std::int64_t uid, protocol::Sync request, Done done)
{
    auto select = Statement::bind(
        "SELECT i.seq,m.mid,m.sender_id,m.kind,m.target_id,m.body "
        "FROM inbox AS i JOIN messages AS m ON m.mid=i.mid "
        "WHERE i.uid={} AND i.seq>{} ORDER BY i.seq LIMIT {}", uid, request.after, request.limit + 1);
    if (!async_transaction(runtime_, Clock::now() + 2s, 4s, {std::move(select)},
        [request, done](TransactionResult tx) {
            if (tx.error.status != DbStatus::ok)
                return done(error(request.rid, tx.error.status == DbStatus::busy));
            done(page(request, tx.results[0].rows()));
        })) done(error(request.rid, true));
}

} // namespace relayim::message
