#include "net/session_directory.hpp"

namespace relayim::net {

void SessionDirectory::add(std::uint64_t id, const std::shared_ptr<Session>& session)
{
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.emplace(id, session);
}

void SessionDirectory::remove(std::uint64_t id)
{
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.erase(id);
    ++closed_;
}

std::vector<std::weak_ptr<Session>> SessionDirectory::snapshot()
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::weak_ptr<Session>> result;
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        if (it->second.expired()) {
            it = sessions_.erase(it);
        } else {
            result.push_back(it->second);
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
