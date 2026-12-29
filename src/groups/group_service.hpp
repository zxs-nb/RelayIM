#pragma once

#include "protocol/command_parser.hpp"
#include <functional>

namespace relayim::storage { class MySqlRuntime; }

namespace relayim::groups {

class GroupService {
public:
    explicit GroupService(storage::MySqlRuntime& runtime) : runtime_(runtime) {}
    using Done = std::function<void(std::string)>;
    void start(std::int64_t uid, protocol::GroupCommand command, Done done);

private:
    storage::MySqlRuntime& runtime_;
};

} // namespace relayim::groups
