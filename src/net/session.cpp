#include "net/session.hpp"
#include "protocol/command_parser.hpp"
#include <boost/asio/bind_executor.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>
#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>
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
                 std::shared_ptr<SessionDirectory> directory, Limits limits, Writer writer)
    : socket_(std::move(socket)), strand_(asio::make_strand(socket_.get_executor())),
      timer_(strand_), id_(id), directory_(std::move(directory)), limits_(limits),
      budget_(std::make_shared<ByteBudget>(limits.session_bytes)), writer_(std::move(writer))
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
    const auto cmd = protocol::CommandParser::parse(body_);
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
    auto bytes = FrameCodec::encode(boost::json::serialize(reply));
    if (!bytes) return close();
    // 同步命令在本 strand 直接入队，防止下一次 EOF 先于回包入队。
    auto frame = reserve(std::move(*bytes));
    if (!frame) return close();
    enqueue(std::move(frame));
    if (terminal) begin_drain();
    else read_first();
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
    else if (state_ == State::draining) close();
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
    if (queue_.empty()) return close();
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
