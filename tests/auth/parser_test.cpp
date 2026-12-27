#include "protocol/command_parser.hpp"
#include <boost/json/serialize.hpp>
#include <boost/json/object.hpp>
#include <iostream>
#include <stdexcept>

using namespace relayim::protocol;

int main()
{
    auto check = [](boost::json::object obj, bool valid) {
        auto command = CommandParser::parse(boost::json::serialize(obj));
        if (valid ? std::holds_alternative<CommandError>(command)
                  : !std::holds_alternative<CommandError>(command))
            throw std::runtime_error("unexpected auth parser decision");
    };
    for (auto type : {"LOGIN", "REGISTER"}) {
        boost::json::object obj{{"v", 1}, {"type", type}, {"rid", "a"},
                                {"name", "a_1"}, {"password", std::string(12, 'x')}};
        check(obj, true);
        for (auto field : {"uid", "sender_id", "node", "extra"}) {
            obj[field] = "1";
            check(obj, false);
            obj.erase(field);
        }
        for (auto name : {"ABc", "ab", "a b", "a-b", "中文"}) {
            obj["name"] = name;
            check(obj, false);
        }
        obj["name"] = std::string(33, 'z');
        check(obj, false);
        obj["name"] = std::string(32, 'z');
        for (auto n : {11, 12, 128, 129}) {
            obj["password"] = std::string(n, 'x');
            check(obj, n == 12 || n == 128);
        }
        obj["password"] = "四个汉字";
        check(obj, true);
        obj["password"] = false;
        check(obj, false);
        obj.erase("password");
        check(obj, false);
    }
    std::cout << "auth fields OK\n";
}
