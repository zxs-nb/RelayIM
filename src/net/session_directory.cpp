#include "net/session_directory.hpp"

namespace relayim::net {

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
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.erase(id);
    ++closed_;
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

std::size_t SessionDirectory::size() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return sessions_.size();
}

} // namespace relayim::net
