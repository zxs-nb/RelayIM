#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace relayim::message {

struct Intent {
    std::int64_t sender, to;
    std::string cid, text;
    bool group = false;
};

enum class Status {
    stored, conflict, forbidden, not_found, empty_group, busy, temporary, unknown,
    // 仅存储端与用例内部使用。
    absent, duplicate, lock_retry
};

struct Result {
    Status status;
    std::int64_t mid = 0;
    std::vector<std::int64_t> recipients{}; // 仅新群发提交后提示快照中的目标
};

class MessageStore {
public:
    using Done = std::function<void(Result)>;
    virtual ~MessageStore() = default;
    // 意图只在调用期间借用。回调可内联（例如排队已满），至多交付一次。
    virtual void lookup(const Intent&, Done) = 0;
    virtual void append(const Intent&, Done) = 0;
};

class SendMessage {
public:
    explicit SendMessage(MessageStore& store) : store_(store) {}
    void start(Intent intent, MessageStore::Done done);

private:
    MessageStore& store_;
};

} // namespace relayim::message
