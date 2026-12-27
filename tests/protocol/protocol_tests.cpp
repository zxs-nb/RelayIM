#define BOOST_TEST_MODULE relayim_protocol
#include <boost/test/unit_test.hpp>

#include "protocol/command_parser.hpp"
#include "protocol/frame_codec.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace relayim::protocol;

namespace {

std::string ping_body(std::string_view rid)
{
    return "{\"v\":1,\"type\":\"PING\",\"rid\":\"" + std::string(rid) + "\"}";
}

std::string wire(std::string_view body)
{
    auto frame = FrameCodec::encode(body);
    BOOST_REQUIRE(frame.has_value());
    return std::move(*frame);
}

void feed(FrameCodec& codec, std::string_view chunk, std::vector<std::string>& bodies)
{
    while (!chunk.empty()) {
        const auto before = chunk.size();
        auto result = codec.push(chunk);
        BOOST_REQUIRE_LT(chunk.size(), before);
        if (auto* body = std::get_if<std::string>(&result)) {
            bodies.push_back(std::move(*body));
        } else {
            BOOST_REQUIRE(std::holds_alternative<NeedMore>(result));
            BOOST_CHECK(chunk.empty());
        }
    }
}

void command_error(std::string_view body, CommandErrorCode code, bool close,
                   std::optional<std::string> rid = std::nullopt)
{
    const auto result = CommandParser::parse(body);
    const auto* error = std::get_if<CommandError>(&result);
    BOOST_REQUIRE(error);
    BOOST_CHECK(error->code == code);
    BOOST_CHECK_EQUAL(error->close_connection(), close);
    BOOST_CHECK(error->rid == rid);
}

} // namespace

BOOST_AUTO_TEST_SUITE(frame)

BOOST_AUTO_TEST_CASE(network_byte_order_and_utf8_length)
{
    const std::string text = u8"中𐍈";
    BOOST_TEST(text.size() == 7u);
    BOOST_CHECK(wire(text) == std::string("\x00\x00\x00\x07", 4) + text);
    const auto header = FrameCodec::encode_header(65536);
    BOOST_REQUIRE(header);
    BOOST_CHECK((*header == FrameCodec::Header{0, 1, 0, 0}));
    BOOST_CHECK(FrameCodec::decode_header(*header) == 65536);
    BOOST_CHECK(FrameCodec::decode_header({0, 0, 0x80, 0xff}) == 33023);
}

BOOST_AUTO_TEST_CASE(reject_invalid_length_at_header_end)
{
    BOOST_CHECK(!FrameCodec::encode(""));
    BOOST_CHECK(!FrameCodec::encode_header(FrameCodec::max_body_size + 1));
    BOOST_CHECK(!FrameCodec::encode(std::string(FrameCodec::max_body_size + 1, ' ')));
    for (const auto header : {FrameCodec::Header{0, 0, 0, 0},
                              FrameCodec::Header{0, 1, 0, 1},
                              FrameCodec::Header{255, 255, 255, 255}}) {
        BOOST_CHECK(!FrameCodec::decode_header(header));
        FrameCodec codec;
        const auto bytes = std::string_view(reinterpret_cast<const char*>(header.data()), header.size());
        auto first = bytes.substr(0, 3);
        BOOST_CHECK(std::holds_alternative<NeedMore>(codec.push(first)));
        BOOST_CHECK(first.empty());
        const std::string tail = std::string(bytes.substr(3)) + "untouched";
        std::string_view rest(tail);
        auto result = codec.push(rest);
        BOOST_REQUIRE(std::holds_alternative<FrameError>(result));
        BOOST_CHECK(std::get<FrameError>(result) == FrameError::invalid_length);
        BOOST_TEST(rest == "untouched");
        BOOST_CHECK(codec.finish() == FrameError::invalid_length);
        result = codec.push(rest);
        BOOST_REQUIRE(std::holds_alternative<FrameError>(result));
        BOOST_CHECK(std::get<FrameError>(result) == FrameError::invalid_length);
        BOOST_TEST(rest == "untouched");
    }
}

BOOST_AUTO_TEST_CASE(exact_limit_with_json_whitespace)
{
    auto body = ping_body("limit");
    body.resize(FrameCodec::max_body_size, ' ');
    const auto encoded = wire(body);
    FrameCodec codec;
    std::vector<std::string> actual;
    feed(codec, std::string_view(encoded).substr(0, encoded.size() - 1), actual);
    BOOST_TEST(actual.empty());
    feed(codec, std::string_view(encoded).substr(encoded.size() - 1), actual);
    BOOST_REQUIRE_EQUAL(actual.size(), 1u);
    BOOST_TEST(actual.front() == body);
    BOOST_CHECK(std::holds_alternative<Ping>(CommandParser::parse(actual.front())));
    BOOST_CHECK(!codec.finish());
}

BOOST_AUTO_TEST_CASE(exhaustive_short_stream_partitions)
{
    const std::string bytes("\x00\x00\x00\x01" "A" "\x00\x00\x00\x01\x00", 10);
    const std::vector<std::string> expected{"A", std::string(1, '\0')};
    const std::size_t partitions = std::size_t{1} << (bytes.size() - 1);
    for (std::size_t mask = 0; mask < partitions; ++mask) {
        BOOST_TEST_CONTEXT("partition mask " << mask) {
            FrameCodec codec;
            std::vector<std::string> actual;
            std::size_t start = 0;
            for (std::size_t end = 1; end < bytes.size(); ++end) {
                if ((mask & (std::size_t{1} << (end - 1))) != 0) {
                    feed(codec, std::string_view(bytes).substr(start, end - start), actual);
                    start = end;
                }
            }
            feed(codec, std::string_view(bytes).substr(start), actual);
            BOOST_CHECK(actual == expected);
            BOOST_CHECK(!codec.finish());
        }
    }
}

BOOST_AUTO_TEST_CASE(seed_fragmentation_of_long_stream)
{
    std::string stream;
    std::vector<std::string> expected;
    for (unsigned i = 0; i < 1200; ++i) {
        expected.push_back(ping_body("req-" + std::to_string(i)));
        stream += wire(expected.back());
    }
    for (const std::uint32_t seed : {0x17u, 0x23u, 0x101u}) {
        std::mt19937 random(seed);
        FrameCodec codec;
        std::vector<std::string> actual;
        std::size_t start = 0;
        while (start < stream.size()) {
            const std::size_t length = std::min<std::size_t>(1 + random() % 113u, stream.size() - start);
            feed(codec, std::string_view(stream).substr(start, length), actual);
            start += length;
        }
        BOOST_CHECK(actual == expected);
        BOOST_CHECK(!codec.finish());
    }
}

BOOST_AUTO_TEST_CASE(eof_discards_each_incomplete_prefix)
{
    const auto full = wire(ping_body("eof"));
    for (std::size_t length = 1; length < full.size(); ++length) {
        FrameCodec codec;
        std::vector<std::string> actual;
        feed(codec, std::string_view(full).substr(0, length), actual);
        BOOST_TEST(actual.empty());
        BOOST_CHECK(codec.finish() == FrameError::truncated_frame);
        BOOST_CHECK(codec.finish() == FrameError::truncated_frame);
        auto tail = std::string_view(full).substr(length);
        const auto remaining = tail.size();
        const auto result = codec.push(tail);
        BOOST_REQUIRE(std::holds_alternative<FrameError>(result));
        BOOST_CHECK(std::get<FrameError>(result) == FrameError::truncated_frame);
        BOOST_TEST(tail.size() == remaining);
    }

    FrameCodec clean;
    std::string_view empty;
    BOOST_CHECK(std::holds_alternative<NeedMore>(clean.push(empty)));
    BOOST_CHECK(!clean.finish());
    auto next = std::string_view(full);
    const auto result = clean.push(next);
    BOOST_REQUIRE(std::holds_alternative<FrameError>(result));
    BOOST_CHECK(std::get<FrameError>(result) == FrameError::stream_closed);
    BOOST_TEST(next.size() == full.size());
}

BOOST_AUTO_TEST_CASE(complete_frame_before_invalid_header_is_preserved)
{
    const auto first = wire("X");
    const auto tail = wire("Y");
    const auto bytes = first + std::string("\x00\x01\x00\x01", 4) + tail;
    std::string_view remaining(bytes);
    FrameCodec codec;
    auto result = codec.push(remaining);
    BOOST_REQUIRE(std::holds_alternative<std::string>(result));
    BOOST_TEST(std::get<std::string>(result) == "X");
    result = codec.push(remaining);
    BOOST_REQUIRE(std::holds_alternative<FrameError>(result));
    BOOST_CHECK(std::get<FrameError>(result) == FrameError::invalid_length);
    BOOST_CHECK(remaining == tail);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(command)

BOOST_AUTO_TEST_CASE(ping_shape_and_rid_ownership)
{
    const std::string rid = "_-Aa09" + std::string(58, 'r');
    auto body = ping_body(rid);
    auto result = CommandParser::parse(body);
    body.clear();
    BOOST_REQUIRE(std::holds_alternative<Ping>(result));
    BOOST_TEST(std::get<Ping>(result).rid == rid);
    result = CommandParser::parse(R"({"rid":"\u0041","type":"P\u0049NG","\u0076":1})");
    BOOST_REQUIRE(std::holds_alternative<Ping>(result));
    BOOST_TEST(std::get<Ping>(result).rid == "A");
}

BOOST_AUTO_TEST_CASE(reject_json_errors_and_duplicates_at_each_scope)
{
    for (std::string_view malformed : {"", "{", "{\"x\":1,}", "{} {}", "/*comment*/{}",
                                       R"({"rid":"\ud800","v":1,"type":"PING"})"}) {
        command_error(malformed, CommandErrorCode::invalid_json, true);
    }
    for (std::string_view root : {"[]", "null", "123", "\"PING\""}) {
        command_error(root, CommandErrorCode::invalid_root, true);
    }
    for (std::string_view duplicate : {
        R"({"v":1,"type":"PING","rid":"r","rid":"r"})",
        R"({"v":1,"type":"PING","rid":"r","ri\u0064":"different"})",
        R"({"x":[{"a":1,"\u0061":2}],"v":1,"type":"PING","rid":"r"})",
        R"({"x":{"":1,"":2}})"
    }) {
        command_error(duplicate, CommandErrorCode::duplicate_key, true);
    }
    command_error(R"({"v":1,"type":"PING","rid":"r","x":[{"z":1},{"z":2}]})",
                  CommandErrorCode::bad_request, false, "r");
    command_error(R"({"x":"\u12","rid":"r"})", CommandErrorCode::invalid_json, true);
    const auto invalid_utf8 = std::string(R"({"v":1,"type":"PING","rid":"r","x":")") +
        "\xc0\xaf" + "\"}";
    command_error(invalid_utf8, CommandErrorCode::invalid_json, true);
    const auto invalid_key = std::string("{\"") + "\xed\xa0\x80" + "\":0}";
    command_error(invalid_key, CommandErrorCode::invalid_json, true);
}

BOOST_AUTO_TEST_CASE(depth_and_direct_size_are_bounded)
{
    const auto nested = [](std::size_t depth) {
        return R"({"v":1,"type":"PING","rid":"r","x":)" +
            std::string(depth, '[') + "0" + std::string(depth, ']') + "}";
    };
    command_error(nested(15), CommandErrorCode::bad_request, false, "r");
    command_error(nested(16), CommandErrorCode::invalid_json, true);
    auto body = ping_body("r");
    body.resize(FrameCodec::max_body_size + 1, ' ');
    command_error(body, CommandErrorCode::invalid_json, true);
}

BOOST_AUTO_TEST_CASE(validate_rid_before_recoverable_errors)
{
    for (std::string_view invalid : {"{}", R"({"rid":12})", R"({"rid":"a b"})",
            R"({"rid":"a.b"})", R"({"rid":"a\u0000b"})", R"({"rid":""})", u8R"({"rid":"中"})",
            R"({"v":2,"type":"PING"})"}) {
        command_error(invalid, CommandErrorCode::invalid_rid, true);
    }
    command_error(ping_body(std::string(65, 'a')), CommandErrorCode::invalid_rid, true);
    for (std::string_view bad : {R"({"rid":"r","type":"PING"})",
            R"({"rid":"r","v":1.0,"type":"PING"})", R"({"rid":"r","v":true})",
            R"({"rid":"r","v":1})", R"({"rid":"r","v":1,"type":7})",
            R"({"rid":"r","v":1,"type":"ping"})", R"({"rid":"r","v":1,"type":"SEND_DM"})",
            R"({"rid":"r","v":1,"type":"PING","sender_id":"2"})",
            R"({"rid":"r","v":1,"type":"PING","uid":"2"})"}) {
        command_error(bad, CommandErrorCode::bad_request, false, "r");
    }
    command_error(R"({"rid":"r","v":2,"type":"PING"})", CommandErrorCode::unsupported_version, true, "r");
    command_error(R"({"rid":"r","v":18446744073709551615,"type":"PING"})",
                  CommandErrorCode::unsupported_version, true, "r");
}

BOOST_AUTO_TEST_CASE(complete_frames_require_command_validation)
{
    const auto bytes = wire(R"({"v":1,"type":"NOPE","rid":"bad"})") + wire(ping_body("ok")) +
        wire(R"({"v":1,"type":"PING","rid":"a","rid":"b"})") + wire(ping_body("after"));
    std::string_view remaining(bytes);
    FrameCodec codec;
    std::vector<std::string> accepted;
    std::size_t recoverable_errors = 0;
    bool closed = false;
    while (!remaining.empty()) {
        const auto frame = codec.push(remaining);
        BOOST_REQUIRE(std::holds_alternative<std::string>(frame));
        const auto result = CommandParser::parse(std::get<std::string>(frame));
        if (const auto* ping = std::get_if<Ping>(&result)) {
            accepted.push_back(ping->rid);
        } else {
            const auto& error = std::get<CommandError>(result);
            if (error.close_connection()) {
                BOOST_CHECK(error.code == CommandErrorCode::duplicate_key);
                closed = true;
                break;
            }
            BOOST_CHECK(error.rid == "bad");
            ++recoverable_errors;
        }
    }
    BOOST_CHECK((accepted == std::vector<std::string>{"ok"}));
    BOOST_TEST(recoverable_errors == 1u);
    BOOST_TEST(closed);
    BOOST_CHECK(remaining == wire(ping_body("after")));
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(demo)

BOOST_AUTO_TEST_CASE(manual_fragments)
{
    const auto one = ping_body("one");
    const auto two = ping_body("two");
    const auto three = ping_body("three");
    const auto first_two = wire(one) + wire(two);
    const auto third = wire(three);
    const std::vector<std::string> expected{one, two, three};

    FrameCodec bytewise;
    std::vector<std::string> actual;
    for (char byte : first_two) {
        feed(bytewise, std::string_view(&byte, 1), actual);
    }
    BOOST_CHECK((actual == std::vector<std::string>{one, two}));
    BOOST_CHECK(!bytewise.finish());
    const auto bytewise_count = actual.size();

    FrameCodec combined;
    actual.clear();
    feed(combined, first_two + third.substr(0, 2), actual);
    BOOST_CHECK((actual == std::vector<std::string>{one, two}));
    const auto before_tail = actual.size();
    feed(combined, std::string_view(third).substr(2), actual);
    BOOST_CHECK(actual == expected);
    BOOST_CHECK(!combined.finish());
    std::vector<std::string> actual_rids;
    for (const auto& body : actual) {
        const auto result = CommandParser::parse(body);
        BOOST_REQUIRE(std::holds_alternative<Ping>(result));
        actual_rids.push_back(std::get<Ping>(result).rid);
    }
    BOOST_CHECK((actual_rids == std::vector<std::string>{"one", "two", "three"}));
    std::cout << "bytewise=" << bytewise_count << " combined_before_tail=" << before_tail
              << " combined_after_tail=" << actual.size() << '\n';
}

BOOST_AUTO_TEST_SUITE_END()
