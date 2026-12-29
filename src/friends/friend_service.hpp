#pragma once

#include "protocol/command_parser.hpp"
#include <functional>

namespace relayim::storage { class MySqlRuntime; }

namespace relayim::friends {

class FriendService {
public:
    explicit FriendService(storage::MySqlRuntime& runtime) : runtime_(runtime) {}
    using Done = std::function<void(std::string)>;
    // uid 来自会话。命令已经过协议校验，回调交付拥有字节的 v1 响应。
    void start(std::int64_t uid, protocol::FriendCommand command, Done done);

private:
    storage::MySqlRuntime& runtime_;
};

} // namespace relayim::friends
