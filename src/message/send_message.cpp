#include "message/send_message.hpp"
#include <memory>
#include <utility>

namespace relayim::message {
namespace {

class Request : public std::enable_shared_from_this<Request> {
public:
    Request(MessageStore& store, Intent intent, MessageStore::Done done)
        : store_(store), intent_(std::move(intent)), done_(std::move(done)) {}

    void lookup(Status if_absent = Status::absent)
    {
        store_.lookup(intent_, [self = shared_from_this(), if_absent](Result result) {
            if (result.status != Status::absent) return self->done_(std::move(result));
            if (if_absent != Status::absent) return self->done_({if_absent});
            if (!self->intent_.group && self->intent_.sender == self->intent_.to) return self->done_({Status::forbidden});
            self->append();
        });
    }

private:
    void append()
    {
        store_.append(intent_, [self = shared_from_this()](Result result) {
            // 只有在原事务已回滚后才能走以下路径。重新租借，读主库的最新结果。
            if (result.status == Status::duplicate) return self->lookup(Status::temporary);
            if (result.status == Status::not_found || result.status == Status::forbidden ||
                result.status == Status::empty_group) return self->lookup(result.status);
            if (result.status == Status::lock_retry) {
                if (++self->retries_ <= 2) return self->lookup();
                return self->done_({Status::temporary});
            }
            self->done_(std::move(result));
        });
    }

    MessageStore& store_;
    const Intent intent_;
    MessageStore::Done done_;
    unsigned retries_ = 0;
};
} // namespace

void SendMessage::start(Intent intent, MessageStore::Done done)
{
    std::make_shared<Request>(store_, std::move(intent), std::move(done))->lookup();
}
} // namespace relayim::message
