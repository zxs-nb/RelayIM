#pragma once

#include "net/session_directory.hpp"
#include "protocol/frame_codec.hpp"
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <chrono>
#include <deque>
#include <functional>
#include <string>

namespace relayim::auth {
class AuthService;
enum class Status;
}
namespace relayim::protocol { struct AuthCommand; struct SendCommand; struct Sync; }
namespace relayim::groups { class GroupService; }
namespace relayim::friends { class FriendService; }
namespace relayim::message { class SendMessage; class SyncInbox; struct Result; }

namespace relayim::net {

struct Limits {
    std::size_t session_bytes = 256 * 1024;
    std::size_t node_bytes = 64 * 1024 * 1024;
    std::size_t max_connections = 512;
    std::size_t accept_per_sec = 128;
    std::chrono::milliseconds idle{60000}, frame{10000}, drain{2000};
};

class Session : public std::enable_shared_from_this<Session> {
public:
    using Done = std::function<void(boost::system::error_code)>;
    // 替代写端借用视图，完成时调用一次 done。默认用 socket 的 async_write。
    using Writer = std::function<void(boost::asio::const_buffer, Done)>;

    Session(boost::asio::ip::tcp::socket socket, std::uint64_t id,
            std::shared_ptr<SessionDirectory> directory, Limits limits, Writer writer = {},
            auth::AuthService* auth = nullptr, message::SendMessage* messages = nullptr,
            message::SyncInbox* inbox = nullptr, friends::FriendService* friends = nullptr,
            groups::GroupService* groups = nullptr);
    void start();
    // 仅表示已预留并投递，关闭竞争可能丢弃尚未入队的帧。
    bool send(std::string encoded);
    void stop();
    void drain();

private:
    enum class State { created, open, draining, closed };
    struct Frame;
    using Pending = std::shared_ptr<const Frame>;

    void arm(std::chrono::milliseconds timeout);
    void read_first();
    void read_rest();
    void read_body();
    bool read_failed(boost::system::error_code ec);
    void respond();
    template<class Service, class Command>
    void authenticated_request(Service* service, Command cmd);
    void send_message(protocol::SendCommand cmd);
    void message_result(const std::string& rid, const std::string& cid, message::Result result);
    void authenticate(protocol::AuthCommand cmd);
    bool auth_live();
    void auth_result(const std::string& rid, bool create, auth::Status status, std::int64_t uid);
    void await_result();
    void complete_reply(Pending frame);
    void reply_body(std::string body, bool terminal = false);
    Pending reserve(std::string bytes);
    void enqueue(Pending frame);
    void write_next();
    void written(boost::system::error_code ec);
    void begin_drain();
    void close();

    boost::asio::ip::tcp::socket socket_;
    boost::asio::strand<boost::asio::any_io_executor> strand_;
    boost::asio::steady_timer timer_;
    const std::uint64_t id_;
    const std::shared_ptr<SessionDirectory> directory_;
    const Limits limits_;
    const std::shared_ptr<ByteBudget> budget_;
    Writer writer_;
    auth::AuthService* const auth_; // ServerApp 持有至 run 线程全部退出

    message::SendMessage* const messages_;
    message::SyncInbox* const inbox_;
    friends::FriendService* const friends_;
    groups::GroupService* const groups_;

    // 跨线程合并关闭请求。排空期间仍允许升级成立即关闭。
    enum class Gate { accepting, draining, stopped };
    std::atomic<Gate> gate_{Gate::accepting};
    // 以下状态只在 strand 上读写。
    std::int64_t uid_ = 0;
    State state_ = State::created;
    bool waiting_ = false; // 读链因异步业务暂停，排空仍须等待其唯一回复
    std::string pending_cid_;
    std::uint64_t generation_ = 0;
    protocol::FrameCodec::Header header_{};
    std::string body_;
    std::deque<Pending> queue_;
};

} // namespace relayim::net
