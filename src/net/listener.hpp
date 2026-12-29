#pragma once

#include "net/session.hpp"
#include <boost/asio/io_context.hpp>

namespace relayim::net {

class Listener : public std::enable_shared_from_this<Listener> {
public:
    Listener(boost::asio::io_context& io, unsigned short port,
             std::shared_ptr<SessionDirectory> directory, Limits limits,
             auth::AuthService* auth = nullptr, message::SendMessage* messages = nullptr,
             message::SyncInbox* inbox = nullptr, friends::FriendService* friends = nullptr,
             groups::GroupService* groups = nullptr);
    unsigned short port() const { return port_; }
    void start();
    void stop(std::function<void()> drained = {});

private:
    void accept_next();
    void admit(boost::asio::ip::tcp::socket socket);

    boost::asio::io_context& io_;
    boost::asio::ip::tcp::acceptor acceptor_;
    boost::asio::steady_timer retry_;
    const unsigned short port_;
    const std::shared_ptr<SessionDirectory> directory_;
    const Limits limits_;
    auth::AuthService* const auth_;
    message::SendMessage* const messages_;
    message::SyncInbox* const inbox_;
    friends::FriendService* const friends_;
    groups::GroupService* const groups_;
    std::deque<std::chrono::steady_clock::time_point> admissions_;
    std::uint64_t next_id_ = 0;
    bool started_ = false;
};

} // namespace relayim::net
