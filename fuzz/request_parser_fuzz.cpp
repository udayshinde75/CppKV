// Fuzz target: parse_request(), one request line.
//
// Properties, beyond "does not crash":
// 1. Whatever is accepted is a well-formed request: keys obey the key rules,
//    commands without arguments carry none, SET values contain no CR or LF.
// 2. Accepting is consistent: the request written back in canonical form
//    ("SET <key> <value>", upper-case name) parses to the same request.

#include "fuzz_check.hpp"

#include "cppkv/protocol/protocol.hpp"
#include "cppkv/protocol/request_parser.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view line{reinterpret_cast<const char*>(data), size};
    // The framer never passes a line containing LF to the parser.
    if (line.find('\n') != std::string_view::npos) {
        return 0;
    }

    const cppkv::ParseResult result = cppkv::parse_request(line);
    const auto* request = std::get_if<cppkv::Request>(&result);
    if (request == nullptr) {
        return 0;   // rejected: fine, as long as nothing crashed
    }

    using cppkv::CommandType;
    switch (request->command) {
    case CommandType::ping:
    case CommandType::dbsize:
    case CommandType::quit:
        FUZZ_CHECK(request->key.empty() && request->value.empty(), "commands without arguments carry none");
        break;
    case CommandType::get:
    case CommandType::del:
    case CommandType::exists:
        FUZZ_CHECK(cppkv::is_valid_key(request->key), "accepted keys are valid keys");
        FUZZ_CHECK(request->value.empty(), "only SET has a value");
        break;
    case CommandType::set:
        FUZZ_CHECK(cppkv::is_valid_key(request->key), "accepted keys are valid keys");
        FUZZ_CHECK(request->value.find_first_of("\r\n") == std::string::npos, "values contain no CR or LF");
        break;
    }

    std::string canonical{cppkv::to_string(request->command)};
    if (request->command != CommandType::ping && request->command != CommandType::dbsize &&
        request->command != CommandType::quit) {
        canonical += ' ';
        canonical += request->key;
    }
    if (request->command == CommandType::set) {
        canonical += ' ';
        canonical += request->value;
    }
    const cppkv::ParseResult again = cppkv::parse_request(canonical);
    const auto* reparsed = std::get_if<cppkv::Request>(&again);
    FUZZ_CHECK(reparsed != nullptr && *reparsed == *request, "the canonical form parses to the same request");
    return 0;
}
