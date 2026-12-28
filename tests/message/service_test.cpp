#include "message/send_message.hpp"
#include <deque>
#include <iostream>
#include <stdexcept>

using namespace relayim::message;

namespace {
void check(bool value)
{
    if (!value) throw std::runtime_error("unexpected send state");
}

struct Fake : MessageStore {
    std::deque<Status> reads, writes;
    void lookup(const Intent& i, Done done) override { step(i, reads, done); }
    void append(const Intent& i, Done done) override { step(i, writes, done); }

    void step(const Intent& i, std::deque<Status>& queue, Done done)
    {
        check(!queue.empty() && i.sender == 7 && i.to == 8 && i.cid == "key");
        auto status = queue.front();
        queue.pop_front();
        done({status, status == Status::stored ? 42 : 0});
    }
};

void scenario(std::deque<Status> reads, std::deque<Status> writes, Status expected)
{
    Fake store;
    store.reads = reads;
    store.writes = writes;
    int calls = 0;
    SendMessage(store).start({7, 8, "key", {}}, [&](Result r) {
        ++calls;
        check(r.status == expected && r.mid == (expected == Status::stored ? 42 : 0));
    });
    check(calls == 1 && store.reads.empty() && store.writes.empty());
}
} // namespace

int main()
{
    using S = Status;
    scenario({S::absent, S::stored}, {S::duplicate}, S::stored);
    scenario({S::absent, S::conflict}, {S::duplicate}, S::conflict);
    scenario({S::absent, S::absent}, {S::duplicate}, S::temporary);
    scenario({S::absent, S::conflict}, {S::not_found}, S::conflict);
    scenario({S::absent, S::absent}, {S::lock_retry, S::stored}, S::stored);
    scenario({S::absent, S::absent, S::absent}, {S::lock_retry, S::lock_retry, S::lock_retry}, S::temporary);
    scenario({S::absent}, {S::unknown}, S::unknown);
    scenario({S::busy}, {}, S::busy);
    std::cout << "duplicate recheck rejection retry limit unknown busy OK\n";
}
