#pragma once

#include "message/send_message.hpp"

namespace relayim::storage { class MySqlRuntime; }

namespace relayim::message {

class MySqlMessageStore final : public MessageStore {
public:
    explicit MySqlMessageStore(storage::MySqlRuntime& runtime) : runtime_(runtime) {}
    void lookup(const Intent&, Done) override;
    void append(const Intent&, Done) override;

private:
    storage::MySqlRuntime& runtime_;
};

} // namespace relayim::message
