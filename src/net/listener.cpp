#include "net/listener.hpp"
#include <boost/asio/post.hpp>
#include <utility>

namespace relayim::net {
namespace asio = boost::asio;
using asio::ip::tcp;
using boost::system::error_code;

Listener::Listener(asio::io_context& io, unsigned short port,
                   std::shared_ptr<SessionDirectory> directory, Limits limits,
                   auth::AuthService* auth, message::SendMessage* messages,
                   message::SyncInbox* inbox, friends::FriendService* friends, groups::GroupService* groups)
    : io_(io), acceptor_(asio::make_strand(io), {asio::ip::address_v4::loopback(), port}),
      retry_(acceptor_.get_executor()), port_(acceptor_.local_endpoint().port()),
      directory_(std::move(directory)), limits_(limits), auth_(auth), messages_(messages), inbox_(inbox), friends_(friends), groups_(groups)
{
}

void Listener::start()
{
    asio::post(acceptor_.get_executor(), [self = shared_from_this()] {
        if (self->started_ || !self->acceptor_.is_open()) return;
        self->started_ = true;
        self->accept_next();
    });
}

void Listener::accept_next()
{
    // accept 的完成处理属于监听器；新 socket 使用原始 io_context，避免会话共用监听 strand。
    acceptor_.async_accept(io_, [self = shared_from_this()](error_code ec, tcp::socket socket) {
        if (!self->acceptor_.is_open()) return;
        if (ec) {
            // 文件描述符等临时耗尽时避免空转。
            self->retry_.expires_after(std::chrono::milliseconds(100));
            self->retry_.async_wait([self](error_code error) {
                if (!error && self->acceptor_.is_open()) self->accept_next();
            });
            return;
        }
        self->admit(std::move(socket));
        self->accept_next();
    });
}

void Listener::admit(tcp::socket socket)
{
    const auto now = std::chrono::steady_clock::now();
    while (!admissions_.empty() && now - admissions_.front() >= std::chrono::seconds(1)) {
        admissions_.pop_front();
    }
    if (admissions_.size() >= limits_.accept_per_sec ||
        directory_->size() >= limits_.max_connections) {
        directory_->record_rejection();
        return;
    }
    admissions_.push_back(now);
    const auto id = ++next_id_;
    auto session = std::make_shared<Session>(std::move(socket), id, directory_, limits_, Session::Writer{},
                                             auth_, messages_, inbox_, friends_, groups_);
    directory_->add(id, session);
    session->start();
}

void Listener::stop(std::function<void()> drained)
{
    asio::post(acceptor_.get_executor(), [self = shared_from_this(), drained = std::move(drained)]() mutable {
        if (!self->acceptor_.is_open()) return;
        error_code ignored;
        self->acceptor_.close(ignored);
        self->retry_.cancel();
        for (auto& weak : self->directory_->snapshot()) {
            if (auto session = weak.lock()) session->drain();
        }
        self->directory_->when_empty(std::move(drained));
    });
}

} // namespace relayim::net
