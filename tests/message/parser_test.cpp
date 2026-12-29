#include "protocol/command_parser.hpp"
#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>
#include <iostream>
#include <stdexcept>

using namespace relayim::protocol;

int main()
{
    const boost::json::object base{{"v", 1}, {"rid", "r"}, {"type", "SEND_DM"}, {"to", "2"},
        {"cid", "12345678-1234-4234-9234-123456789abc"}, {"text", " "}};
    auto check = [](boost::json::object obj, bool valid) {
        auto cmd = CommandParser::parse(boost::json::serialize(obj));
        auto error = std::get_if<CommandError>(&cmd);
        if (valid && error) throw std::runtime_error("valid SEND_DM rejected");
        if (valid) {
            const auto& dm = std::get<SendCommand>(cmd);
            if (dm.group || dm.rid != "r" || dm.cid != obj.at("cid").as_string() ||
                dm.text != obj.at("text").as_string() || std::to_string(dm.to) != obj.at("to").as_string())
                throw std::runtime_error("decoded fields");
        }
        if (!valid && (!error || error->code != CommandErrorCode::bad_request || error->rid != "r"))
            throw std::runtime_error("SEND_DM validation");
    };
    check(base, true);
    for (auto field : {"to", "cid", "text"}) {
        auto obj = base;
        obj.erase(field);
        check(obj, false);
        obj[field] = 1;
        check(obj, false);
    }
    for (auto field : {"uid", "sender_id", "kind"}) {
        auto obj = base;
        obj[field] = "2";
        check(obj, false);
    }
    auto obj = base;
    for (auto id : {"", "0", "02", "+2", "-2", "2 ", "2x", "9223372036854775808"}) {
        obj["to"] = id;
        check(obj, false);
    }
    obj["to"] = "9223372036854775807";
    check(obj, true);
    for (auto id : {"", "12345678-1234-4234-9234-123456789abC", "12345678-1234-1234-9234-123456789abc",
                    "12345678-1234-4234-c234-123456789abc", "1234567801234-4234-9234-123456789abc"}) {
        obj["cid"] = id;
        check(obj, false);
    }
    obj = base;
    obj["text"] = "";
    check(obj, false);
    obj["text"] = std::string(4093, '\0') + "文";
    check(obj, true);
    obj["text"].as_string().push_back(' ');
    check(obj, false);
    std::cout << "SEND_DM fields OK\n";
}
