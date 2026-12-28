#pragma once
#include <csignal>
#include <cstdlib>
#include <string_view>

namespace relayim::message::test {
// 仅测试节点编译。夹具以 waitpid(WUNTRACED) 确认屏障，再结束自己创建的进程。
inline void barrier(std::string_view cid, std::string_view phase)
{
    const char* key = std::getenv("RELAYIM_TEST_CID");
    const char* point = std::getenv("RELAYIM_TEST_PHASE");
    if (key && point && cid == key && phase == point) std::raise(SIGSTOP);
}
} // namespace relayim::message::test
