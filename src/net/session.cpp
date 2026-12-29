#include "net/session.hpp"
#include "auth/auth_service.hpp"
#include "message/send_message.hpp"
#include "message/sync_inbox.hpp"
#include "friends/friend_service.hpp"
#include "groups/group_service.hpp"
#include "protocol/command_parser.hpp"
#include <boost/asio/bind_executor.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>
#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>
#include <poll.h>
#include <algorithm>
#include <utility>

namespace relayim::net {
namespace asio = boost::asio;
using boost::system::error_code;
using protocol::FrameCodec;

struct Session::Frame {
    explicit Frame(std::string data) : bytes(std::move(data)) {}
    Frame(const Frame&) = delete;
    ~Frame() {
        if (local) local->release(bytes.size());
        if (node) node->release(bytes.size());
    }

    const std::string bytes;
    std::shared_ptr<ByteBudget> local, node;
};

Session::Session(asio::ip::tcp::socket socket, std::uint64_t id,
                 std::shared_ptr<SessionDirectory> directory, Limits limits, Writer writer,
                 auth::AuthService* auth, message::SendMessage* messages,
                 message::SyncInbox* inbox, friends::FriendService* friends, groups::GroupService* groups)
    : socket_(std::move(socket)), strand_(asio::make_strand(socket_.get_executor())),
      timer_(strand_), id_(id), directory_(std::move(directory)), limits_(limits),
      budget_(std::make_shared<ByteBudget>(limits.session_bytes)), writer_(std::move(writer)), auth_(auth),
      messages_(messages), inbox_(inbox), friends_(friends), groups_(groups)
{
}

void Session::start()
{
    asio::post(strand_, [self = shared_from_this()] {
        if (self->state_ != State::created) return;
        self->state_ = State::open;
        self->read_first();
    });
}

void Session::arm(std::chrono::milliseconds timeout)
{
    timer_.expires_after(timeout);
    timer_.async_wait([self = shared_from_this(), generation = ++generation_](error_code ec) {
        // cancel 无法撤回已就绪的成功回调。
        if (ec || generation != self->generation_) return;
        if (self->state_ == State::draining && !self->pending_cid_.empty())
            self->directory_->record_pending(std::move(self->pending_cid_));
        self->directory_->record_timeout();
        self->close();
    });
}

bool Session::read_failed(error_code ec)
{
    if (state_ != State::open) return true;
    if (!ec) return false;
    if (ec == asio::error::eof) begin_drain();
    else close();
    return true;
}

void Session::read_first()
{
    arm(limits_.idle);
    asio::async_read(socket_, asio::buffer(header_.data(), 1),
        asio::bind_executor(strand_, [self = shared_from_this()](error_code ec, std::size_t) {
            if (self->read_failed(ec)) return;
            self->arm(self->limits_.frame);
            self->read_rest();
        }));
}

void Session::read_rest()
{
    asio::async_read(socket_, asio::buffer(header_.data() + 1, header_.size() - 1),
        asio::bind_executor(strand_, [self = shared_from_this()](error_code ec, std::size_t) {
            if (self->read_failed(ec)) return;
            auto size = FrameCodec::decode_header(self->header_);
            if (!size) return self->begin_drain();
            self->body_.resize(*size);
            self->read_body();
        }));
}

void Session::read_body()
{
    asio::async_read(socket_, asio::buffer(body_),
        asio::bind_executor(strand_, [self = shared_from_this()](error_code ec, std::size_t) {
            if (!self->read_failed(ec)) self->respond();
        }));
}

void Session::respond()
{
    auto cmd = protocol::CommandParser::parse(body_);
    std::fill(body_.begin(), body_.end(), '\0');
    if (auto sync_cmd = std::get_if<protocol::Sync>(&cmd))
        return authenticated_request(inbox_, std::move(*sync_cmd));
    if (auto buddy = std::get_if<protocol::FriendCommand>(&cmd))
        return authenticated_request(friends_, std::move(*buddy));
    if (auto group = std::get_if<protocol::GroupCommand>(&cmd))
        return authenticated_request(groups_, std::move(*group));
    if (auto send = std::get_if<protocol::SendCommand>(&cmd))
        return send_message(std::move(*send));
    if (auto login = std::get_if<protocol::AuthCommand>(&cmd))
        return authenticate(std::move(*login));
    boost::json::object reply{{"v", 1}};
    bool terminal = false;
    if (auto ping = std::get_if<protocol::Ping>(&cmd)) {
        reply["type"] = "PONG";
        reply["rid"] = ping->rid;
    } else {
        const auto& error = std::get<protocol::CommandError>(cmd);
        if (!error.rid) return begin_drain();
        terminal = error.close_connection();
        reply["type"] = "ERROR";
        reply["rid"] = *error.rid;
        reply["code"] = terminal ? "UNSUPPORTED_VERSION" : "BAD_REQUEST";
        reply["retryable"] = false;
    }
    reply_body(boost::json::serialize(reply), terminal);
}

template<class Service, class Command>
void Session::authenticated_request(Service* service, Command cmd)
{
    if (!uid_ || !service) {
        return reply_body(boost::json::serialize(boost::json::object{
            {"v", 1}, {"type", "ERROR"}, {"rid", cmd.rid},
            {"code", uid_ ? "TEMPORARY" : "AUTH_REQUIRED"}, {"retryable", uid_ != 0}}));
    }
    await_result();
    service->start(uid_, std::move(cmd), [weak = weak_from_this(), uid = uid_](std::string body) {
        auto session = weak.lock();
        if (!session || session->gate_ == Gate::stopped) return;
        // 页可能占满一帧。跨线程 post 前先预留，关闭竞争由 Frame 归还预算。
        auto bytes = FrameCodec::encode(body);
        auto frame = bytes ? session->reserve(std::move(*bytes)) : Pending{};
        if (!frame) return session->stop();
        asio::post(session->strand_, [weak, uid, frame = std::move(frame)] {
            auto self = weak.lock();
            if (!self || !self->waiting_ || self->gate_ == Gate::stopped || self->uid_ != uid)
                return;
            self->complete_reply(frame);
        });
    });
}

void Session::send_message(protocol::SendCommand cmd)
{
    if (!uid_ || !messages_) {
        return reply_body(boost::json::serialize(boost::json::object{
            {"v", 1}, {"type", "ERROR"}, {"rid", cmd.rid},
            {"code", uid_ ? "TEMPORARY" : "AUTH_REQUIRED"}, {"retryable", uid_ != 0}}));
    }
    await_result();
    pending_cid_ = cmd.cid;
    message::Intent intent{uid_, cmd.to, cmd.cid, std::move(cmd.text), cmd.group};
    messages_->start(std::move(intent),
        [weak = weak_from_this(), executor = strand_, uid = uid_, rid = std::move(cmd.rid),
         cid = std::move(cmd.cid), directory = directory_, to = cmd.to, group = cmd.group](message::Result result) {
            // 发送端离线不影响已确认提交的提示，Redis 不参与 STORED 判定。
            if (result.status == message::Status::stored) {
                if (group) {
                    for (auto recipient : result.recipients) directory->committed(recipient);
                } else {
                    directory->committed(to);
                }
            }
            asio::post(executor, [weak, uid, rid, cid, result = message::Result{result.status, result.mid}] {
                auto self = weak.lock();
                if (self && self->waiting_ && self->gate_ != Gate::stopped && self->uid_ == uid)
                    self->message_result(rid, cid, result);
            });
        });
}

void Session::message_result(const std::string& rid, const std::string& cid, message::Result result)
{
    using message::Status;
    boost::json::object reply{{"v", 1}, {"rid", rid}};
    if (result.status == Status::stored) {
        reply["type"] = "STORED";
        reply["cid"] = cid;
        reply["mid"] = std::to_string(result.mid);
    } else {
        reply["type"] = "ERROR";
        switch (result.status) {
        case Status::conflict: reply["code"] = "IDEMPOTENCY_CONFLICT"; break;
        case Status::forbidden: reply["code"] = "FORBIDDEN"; break;
        case Status::empty_group: reply["code"] = "EMPTY_GROUP"; break;
        case Status::not_found: reply["code"] = "NOT_FOUND"; break;
        case Status::busy: reply["code"] = "BUSY"; break;
        case Status::unknown: reply["code"] = "UNKNOWN"; break;
        default: reply["code"] = "TEMPORARY"; break;
        }
        reply["retryable"] = result.status != Status::conflict && result.status != Status::forbidden &&
                             result.status != Status::not_found && result.status != Status::empty_group;
    }
    reply_body(boost::json::serialize(reply));
}

void Session::authenticate(protocol::AuthCommand cmd)
{
    if (uid_ || !auth_) {
        const auto code = uid_ ? "ALREADY_LOGGED_IN" : "TEMPORARY";
        return reply_body(boost::json::serialize(boost::json::object{
            {"v", 1}, {"type", "ERROR"}, {"rid", cmd.rid}, {"code", code}, {"retryable", !uid_}}));
    }
    // 暂停读链，timer 保活。等待期间只有本次认证可以完成或关闭会话。
    await_result();
    auto weak = weak_from_this();
    auth_->start(cmd.create, std::move(cmd.name), std::move(cmd.password), strand_,
        [weak] {
            auto self = weak.lock();
            return self && self->auth_live();
        },
        [weak, rid = std::move(cmd.rid), create = cmd.create](auth::Status status, std::int64_t uid) {
            if (auto self = weak.lock()) self->auth_result(rid, create, status, uid);
        });
}

bool Session::auth_live()
{
    if (!waiting_ || gate_ == Gate::stopped || uid_) return false;
    // Linux 非阻塞检查。即使下一帧已缓存，也能发现对端已发 FIN。
    pollfd fd{socket_.native_handle(), POLLRDHUP, 0};
    if (::poll(&fd, 1, 0) != 0) {
        close();
        return false;
    }
    return true;
}

void Session::auth_result(const std::string& rid, bool create, auth::Status status, std::int64_t uid)
{
    using auth::Status;
    boost::json::object reply{{"v", 1}, {"rid", rid}};
    if (status == Status::ok) {
        if (!create) {
            if (!directory_->bind_user(id_, uid)) return close();
            uid_ = uid;
            reply["node"] = directory_->node();
        }
        reply["type"] = create ? "REGISTERED" : "LOGGED_IN";
        reply["uid"] = std::to_string(uid);
    } else {
        reply["type"] = "ERROR";
        switch (status) {
        case Status::failed: reply["code"] = "AUTH_FAILED"; break;
        case Status::name_taken: reply["code"] = "NAME_TAKEN"; break;
        case Status::busy: reply["code"] = "BUSY"; break;
        case Status::unknown: reply["code"] = "UNKNOWN"; break;
        default: reply["code"] = "TEMPORARY"; break;
        }
        reply["retryable"] = status != Status::failed && status != Status::name_taken;
    }
    reply_body(boost::json::serialize(reply));
}

void Session::await_result()
{
    waiting_ = true;
    arm(limits_.idle);
}

void Session::complete_reply(Pending frame)
{
    waiting_ = false;
    pending_cid_.clear();
    enqueue(std::move(frame));
    // 排空只允许已接收请求的最后一帧，不重启读链，也不延长截止时间。
    if (state_ == State::open) read_first();
}

void Session::reply_body(std::string body, bool terminal)
{
    auto bytes = FrameCodec::encode(body);
    if (!bytes) return close();
    // 同步命令在本 strand 直接入队，防止下一次 EOF 先于回包入队。
    auto frame = reserve(std::move(*bytes));
    if (!frame) return close();
    if (!terminal) return complete_reply(std::move(frame));
    enqueue(std::move(frame));
    begin_drain();
}

Session::Pending Session::reserve(std::string bytes)
{
    auto frame = std::make_shared<Frame>(std::move(bytes));
    if (budget_->reserve(frame->bytes.size())) {
        frame->local = budget_;
        if (directory_->budget()->reserve(frame->bytes.size())) {
            frame->node = directory_->budget();
            return frame;
        }
    }
    directory_->record_overload();
    return {}; // 部分预留也由 Frame 析构归还
}

bool Session::send(std::string encoded)
{
    if (gate_ != Gate::accepting || encoded.empty()) return false;
    auto frame = reserve(std::move(encoded));
    if (!frame) {
        stop();
        return false;
    }
    asio::post(strand_, [self = shared_from_this(), frame = std::move(frame)] {
        if (self->state_ == State::open) self->enqueue(frame);
    });
    return true;
}

void Session::enqueue(Pending frame)
{
    queue_.push_back(std::move(frame));
    if (queue_.size() == 1) write_next();
}

void Session::write_next()
{
    auto frame = queue_.front();
    auto done = [self = shared_from_this(), frame](error_code ec) { self->written(ec); };
    if (writer_) {
        writer_(asio::buffer(frame->bytes), [executor = strand_, done](error_code ec) {
            asio::post(executor, [done, ec] { done(ec); });
        });
    } else {
        asio::async_write(socket_, asio::buffer(frame->bytes),
            asio::bind_executor(strand_, [done](error_code ec, std::size_t) { done(ec); }));
    }
}

void Session::written(error_code ec)
{
    if (state_ == State::closed) return;
    if (ec) return close();
    queue_.pop_front();
    if (!queue_.empty()) write_next();
    else if (state_ == State::draining && !waiting_) close();
}

void Session::stop()
{
    if (gate_.exchange(Gate::stopped) != Gate::stopped) {
        asio::post(strand_, [self = shared_from_this()] { self->close(); });
    }
}

void Session::drain()
{
    asio::post(strand_, [self = shared_from_this()] { self->begin_drain(); });
}

void Session::begin_drain()
{
    if (state_ == State::closed || state_ == State::draining) return;
    auto expected = Gate::accepting;
    gate_.compare_exchange_strong(expected, Gate::draining);
    if (queue_.empty() && !waiting_) return close();
    state_ = State::draining;
    arm(limits_.drain);
}

void Session::close()
{
    if (state_ == State::closed) return;
    state_ = State::closed;
    gate_ = Gate::stopped;
    directory_->remove(id_);
    ++generation_;
    timer_.cancel();
    error_code ignored;
    socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ignored);
    socket_.close(ignored);
    queue_.clear(); // 在途帧由 done 另持一份
}

} // namespace relayim::net
