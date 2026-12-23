// Fuzz target: the on-disk record format (log_format).
//
// Properties:
// 1. decode -> encode: a payload that decodes re-encodes to exactly the same
//    bytes, i.e. there is only one way to write each record. A decoder that
//    accepted, say, trailing bytes would fail this.
// 2. encode -> decode: any key and value (here: the input split at a point
//    chosen by its first byte) survive a round trip unchanged.

#include "fuzz_check.hpp"

#include "cppkv/persistence/log_format.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace fmt = cppkv::log_format;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view bytes{reinterpret_cast<const char*>(data), size};

    // 1. The whole input as a payload.
    if (const std::optional<fmt::Record> record = fmt::decode_payload(bytes)) {
        const std::string encoded = record->op == fmt::Op::set ? fmt::encode_set(record->key, record->value)
                                                               : fmt::encode_del(record->key);
        FUZZ_CHECK(encoded.size() == fmt::kRecordHeaderBytes + bytes.size() &&
                       encoded.compare(fmt::kRecordHeaderBytes, std::string::npos, bytes) == 0,
                   "a decoded payload re-encodes to the same bytes");
        FUZZ_CHECK(fmt::read_u32(encoded) == bytes.size(), "the length field is the payload size");
        FUZZ_CHECK(fmt::read_u32(std::string_view{encoded}.substr(4)) == fmt::crc32(bytes),
                   "the checksum field is the payload's CRC-32");
    }

    // 2. Round trip of an arbitrary key and value.
    if (size > 0) {
        const std::size_t split = data[0] % size;
        const std::string_view key = bytes.substr(1, split > 0 ? split - 1 : 0);
        const std::string_view value = bytes.substr(split);
        const std::string set_record = fmt::encode_set(key, value);
        const auto set_back = fmt::decode_payload(std::string_view{set_record}.substr(fmt::kRecordHeaderBytes));
        FUZZ_CHECK(set_back && set_back->op == fmt::Op::set && set_back->key == key && set_back->value == value,
                   "SET records round-trip");
        const std::string del_record = fmt::encode_del(key);
        const auto del_back = fmt::decode_payload(std::string_view{del_record}.substr(fmt::kRecordHeaderBytes));
        FUZZ_CHECK(del_back && del_back->op == fmt::Op::del && del_back->key == key && del_back->value.empty(),
                   "DEL records round-trip");
    }
    return 0;
}
