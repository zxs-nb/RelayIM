#pragma once

#include "protocol/command_parser.hpp"
#include <functional>

namespace relayim::storage { class MySqlRuntime; }

namespace relayim::message {

class SyncInbox {
public:
    explicit SyncInbox(storage::MySqlRuntime& runtime) : runtime_(runtime) {}
    // 只接受会话身份与已校验的命令。完成时交付拥有所有字节的 PAGE 或 ERROR 正文。
    using Done = std::function<void(std::string)>;
    void start(std::int64_t uid, protocol::Sync request, Done done);

private:
    storage::MySqlRuntime& runtime_;
};

} // namespace relayim::message
