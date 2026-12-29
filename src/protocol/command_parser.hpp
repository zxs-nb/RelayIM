#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace relayim::protocol {

struct Ping {
    std::string rid;
};

struct Sync {
    std::string rid;
    std::int64_t after, limit;
};

struct FriendCommand {
    enum class Action { request, accept, list };
    std::string rid;
    Action action;
    std::int64_t peer = 0;
    std::int64_t after = 0, limit = 0;
};

struct GroupCommand {
    std::string rid, cid, name;
    std::int64_t gid = 0; // 0 表示创建，加入时为已校验的正数
};

struct SendCommand {
    std::string rid, cid, text;
    std::int64_t to;
    bool group;
};

struct AuthCommand {
    std::string rid, name, password;
    bool create;
};

enum class CommandErrorCode {
    invalid_json,
    invalid_root,
    duplicate_key,
    invalid_rid,
    bad_request,
    unsupported_version
};

struct CommandError {
    CommandErrorCode code;
    // 有值时可用该 rid 回应。无值时直接关闭。
    std::optional<std::string> rid;
    bool close_connection() const noexcept { return code != CommandErrorCode::bad_request; }
};

using CommandResult = std::variant<Ping, AuthCommand, SendCommand, GroupCommand, Sync, FriendCommand, CommandError>;

class CommandParser {
public:
    static CommandResult parse(std::string_view body);
};

} // namespace relayim::protocol
