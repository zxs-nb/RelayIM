#include "notify/hint_queue.hpp"
#include <iostream>
#include <stdexcept>

int main()
{
    using Queue = relayim::notify::HintQueue;
    Queue q(2);
    auto check = [](bool ok) {
        if (!ok) throw std::runtime_error("hint queue invariant");
    };
    check(q.push(1) == Queue::Result::wake);
    for (int i = 0; i < 10000; ++i) check(q.push(1) == Queue::Result::merged);
    check(q.push(2) == Queue::Result::queued);
    check(q.push(3) == Queue::Result::full);
    check(q.pop() == 1);
    // 正在发布的 uid 又有新提交，不能被旧请求吞掉。
    check(q.push(1) == Queue::Result::queued);
    check(q.pop() == 2 && q.pop() == 1 && !q.pop());
    check(q.push(4) == Queue::Result::wake);
    q.stop();
    check(!q.pop() && q.push(5) == Queue::Result::closed);
    std::cout << "merged=10000 overflow=1 in_flight_requeued=1 stopped=1\n";
}
