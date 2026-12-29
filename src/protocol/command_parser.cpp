#include "protocol/command_parser.hpp"

#include "protocol/frame_codec.hpp"

#include <boost/json/basic_parser_impl.hpp>
#include <boost/json/parse.hpp>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <set>
#include <utility>
#include <vector>

namespace relayim::protocol {
namespace {

namespace json = boost::json;
using boost::system::error_code;

// 按对象分别保存解码后的键。Boost.JSON 在 DOM 中会合并同名键。
struct UniqueKeys {
    static constexpr std::size_t max_array_size = FrameCodec::max_body_size / 2;
    static constexpr std::size_t max_object_size = FrameCodec::max_body_size / 3;
    static constexpr std::size_t max_string_size = FrameCodec::max_body_size;
    static constexpr std::size_t max_key_size = FrameCodec::max_body_size;

    bool duplicate = false;

    bool on_object_begin(error_code&)
    {
        objects_.emplace_back();
        return true;
    }

    bool on_object_end(std::size_t, error_code&)
    {
        objects_.pop_back();
        return true;
    }

    bool on_key_part(json::string_view part, std::size_t, error_code&)
    {
        if (!part.empty()) {
            key_.append(part.data(), part.size());
        }
        return true;
    }

    bool on_key(json::string_view part, std::size_t size, error_code& ec)
    {
        on_key_part(part, size, ec);
        if (!objects_.back().insert(std::exchange(key_, {})).second) {
            duplicate = true;
            ec = json::error::syntax;
            return false;
        }
        return true;
    }

    bool on_document_begin(error_code&) { return true; }
    bool on_document_end(error_code&) { return true; }
    bool on_array_begin(error_code&) { return true; }
    bool on_array_end(std::size_t, error_code&) { return true; }
    bool on_string_part(json::string_view, std::size_t, error_code&) { return true; }
    bool on_string(json::string_view, std::size_t, error_code&) { return true; }
    bool on_number_part(json::string_view, error_code&) { return true; }
    bool on_int64(std::int64_t, json::string_view, error_code&) { return true; }
    bool on_uint64(std::uint64_t, json::string_view, error_code&) { return true; }
    bool on_double(double, json::string_view, error_code&) { return true; }
    bool on_bool(bool, error_code&) { return true; }
    bool on_null(error_code&) { return true; }
    bool on_comment_part(json::string_view, error_code&) { return true; }
    bool on_comment(json::string_view, error_code&) { return true; }

private:
    std::vector<std::set<std::string>> objects_;
    std::string key_;
};

bool valid_rid(json::string_view rid) noexcept
{
    return !rid.empty() && rid.size() <= 64 &&
        std::all_of(rid.begin(), rid.end(), [](unsigned char c) {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                   (c >= '0' && c <= '9') || c == '_' || c == '-';
        });
}

bool valid_cid(json::string_view cid)
{
    if (cid.size() != 36 || cid[14] != '4' || std::string_view("89ab").find(cid[19]) == std::string_view::npos)
        return false;
    for (std::size_t i = 0; i < cid.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (cid[i] != '-') return false;
        } else if (!(cid[i] >= '0' && cid[i] <= '9') && !(cid[i] >= 'a' && cid[i] <= 'f')) {
            return false;
        }
    }
    return true;
}

std::optional<std::int64_t> decimal(const json::string* text, bool allow_zero)
{
    if (!text || text->empty()) return std::nullopt;
    if (allow_zero && *text == "0") return 0;
    if (text->front() < '1' || text->front() > '9') return std::nullopt;
    std::int64_t id;
    const auto end = text->data() + text->size();
    auto parsed = std::from_chars(text->data(), end, id);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return std::nullopt;
    return id;
}

CommandResult parse_envelope(const json::object& object)
{
    const auto* field = object.if_contains("rid");
    const auto* rid = field ? field->if_string() : nullptr;
    if (!rid || !valid_rid(*rid)) {
        return CommandError{CommandErrorCode::invalid_rid, std::nullopt};
    }
    std::string request_id(rid->data(), rid->size());
    const auto* version = object.if_contains("v");
    if (!version || (!version->is_int64() && !version->is_uint64())) {
        return CommandError{CommandErrorCode::bad_request, std::move(request_id)};
    }
    if (!(version->is_int64() ? version->as_int64() == 1 : version->as_uint64() == 1)) {
        return CommandError{CommandErrorCode::unsupported_version, std::move(request_id)};
    }
    const auto* field_type = object.if_contains("type");
    const auto* type = field_type ? field_type->if_string() : nullptr;
    auto string_field = [&](const char* key) {
        const auto* value = object.if_contains(key);
        return value ? value->if_string() : nullptr;
    };
    if (type && (*type == "FRIEND_REQUEST" || *type == "FRIEND_ACCEPT") && object.size() == 4) {
        bool accept = *type == "FRIEND_ACCEPT";
        auto peer = decimal(string_field(accept ? "peer" : "to"), false);
        if (peer) return FriendCommand{std::move(request_id),
            accept ? FriendCommand::Action::accept : FriendCommand::Action::request, *peer};
    }
    if (type && (*type == "SYNC" || *type == "FRIEND_LIST") && object.size() == 5) {
        auto after = decimal(string_field("after"), true);
        auto limit = object.if_contains("limit");
        if (after && limit && limit->is_int64() && limit->as_int64() >= 1 && limit->as_int64() <= 50) {
            if (*type == "FRIEND_LIST")
                return FriendCommand{std::move(request_id), FriendCommand::Action::list, 0, *after, limit->as_int64()};
            return Sync{std::move(request_id), *after, limit->as_int64()};
        }
    }
    if (type && *type == "CREATE_GROUP" && object.size() == 5) {
        auto cid = string_field("cid"), name = string_field("name");
        if (cid && valid_cid(*cid) && name && !name->empty() && name->size() <= 64)
            return GroupCommand{std::move(request_id), {cid->data(), cid->size()}, {name->data(), name->size()}};
    }
    if (type && *type == "JOIN_GROUP" && object.size() == 4) {
        if (auto gid = decimal(string_field("gid"), false))
            return GroupCommand{std::move(request_id), {}, {}, *gid};
    }
    if (type && (*type == "SEND_DM" || *type == "SEND_GROUP") && object.size() == 6) {
        const bool group = *type == "SEND_GROUP";
        auto cid = string_field("cid"), text = string_field("text");
        auto to = decimal(string_field(group ? "gid" : "to"), false);
        if (cid && valid_cid(*cid) && text && !text->empty() && text->size() <= 4096 && to)
            return SendCommand{std::move(request_id), {cid->data(), cid->size()},
                                 {text->data(), text->size()}, *to, group};
    }
    if (type && (*type == "REGISTER" || *type == "LOGIN") && object.size() == 5) {
        const auto* n = object.if_contains("name");
        const auto* p = object.if_contains("password");
        const auto* name = n ? n->if_string() : nullptr;
        const auto* password = p ? p->if_string() : nullptr;
        if (name && name->size() >= 3 && name->size() <= 32 &&
            name->find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == json::string::npos &&
            password && password->size() >= 12 && password->size() <= 128) {
            return AuthCommand{std::move(request_id), {name->data(), name->size()},
                               {password->data(), password->size()}, *type == "REGISTER"};
        }
    }
    if (!type || *type != "PING" || object.size() != 3) {
        return CommandError{CommandErrorCode::bad_request, std::move(request_id)};
    }
    return Ping{std::move(request_id)};
}

} // namespace

CommandResult CommandParser::parse(std::string_view body)
{
    if (body.empty() || body.size() > FrameCodec::max_body_size) {
        return CommandError{CommandErrorCode::invalid_json, std::nullopt};
    }

    json::parse_options options;
    options.max_depth = 16;
    error_code ec;
    {
        json::basic_parser<UniqueKeys> validator(options);
        validator.write_some(false, body.data(), body.size(), ec);
        if (ec || !validator.done()) {
            return CommandError{
                validator.handler().duplicate ? CommandErrorCode::duplicate_key : CommandErrorCode::invalid_json,
                std::nullopt
            };
        }
    }

    // parse 校验整个正文，允许尾部 JSON 空白，拒绝第二个值。
    const auto value = json::parse({body.data(), body.size()}, ec, {}, options);
    if (ec) {
        return CommandError{CommandErrorCode::invalid_json, std::nullopt};
    }
    const auto* object = value.if_object();
    if (!object) {
        return CommandError{CommandErrorCode::invalid_root, std::nullopt};
    }
    return parse_envelope(*object);
}

} // namespace relayim::protocol
