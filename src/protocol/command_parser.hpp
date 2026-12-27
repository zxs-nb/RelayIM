#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace relayim::protocol {

struct Ping {
    std::string rid;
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

using CommandResult = std::variant<Ping, AuthCommand, CommandError>;

class CommandParser {
public:
    static CommandResult parse(std::string_view body);
};

} // namespace relayim::protocol
