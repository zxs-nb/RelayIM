#include "net/session_directory.hpp"
#include "net/session.hpp"

namespace relayim::net {

void SessionDirectory::committed(std::int64_t uid)
{
    notify_local(uid);
    if (publish_) publish_(uid);
}

// Redis 回流只做本机投递，不再次发布。snapshot(0) 是停机专用的全量快照。
void SessionDirectory::notify_local(std::int64_t uid)
{
    if (uid <= 0) return;
    static const auto hint = protocol::FrameCodec::encode(R"({"v":1,"type":"CHANGED"})").value();
    for (auto& peer : snapshot(uid)) {
        if (auto target = peer.lock()) target->send(hint);
    }
}

void SessionDirectory::add(std::uint64_t id, const std::shared_ptr<Session>& session)
{
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.emplace(id, Entry{session});
}

bool SessionDirectory::bind_user(std::uint64_t id, std::int64_t uid)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(id);
    if (it == sessions_.end() || uid <= 0 || it->second.uid || it->second.session.expired()) return false;
    it->second.uid = uid;
    ++logins_;
    return true;
}

void SessionDirectory::remove(std::uint64_t id)
{
    std::function<void()> done;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sessions_.erase(id);
        ++closed_;
        if (sessions_.empty()) done = std::move(drained_);
    }
    if (done) done();
}

void SessionDirectory::when_empty(std::function<void()> done)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!sessions_.empty()) {
            drained_ = std::move(done);
            return;
        }
    }
    if (done) done();
}

std::vector<std::weak_ptr<Session>> SessionDirectory::snapshot(std::int64_t uid)
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::weak_ptr<Session>> result;
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        if (it->second.session.expired()) {
            it = sessions_.erase(it);
        } else {
            if (!uid || it->second.uid == uid) result.push_back(it->second.session);
            ++it;
        }
    }
    return result;
}

void SessionDirectory::record_pending(std::string cid)
{
    std::lock_guard<std::mutex> lock(mutex_);
    pending_.push_back(std::move(cid));
}

std::vector<std::string> SessionDirectory::pending_keys() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return pending_;
}

std::size_t SessionDirectory::size() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return sessions_.size();
}

} // namespace relayim::net
