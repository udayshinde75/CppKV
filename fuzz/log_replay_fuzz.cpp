// Fuzz target: crash recovery (AppendLog::open) on an arbitrary log file.
//
// Input format, so the fuzzer can get past the CRC check (it cannot guess a
// CRC-32): byte 0 selects the mode.
// - Even: the rest of the input is written after the header, unchanged.
// - Odd:  the rest is a sequence of [L][L bytes] chunks; each chunk is written
//         as a record with the correct length and CRC, so it reaches the
//         decoder and the store. L's high bit set means "write a wrong CRC"
//         (a damaged record that real records may follow). L == 0xFF means
//         "the rest is raw bytes" (a torn or zero-filled tail).
//
// Properties:
// 1. Recovery never crashes, and fails only by refusing a corrupted log
//    (LogCorruptedError) in strict mode — never with another error.
// 2. Truncate mode always starts.
// 3. A log repaired by truncate mode is clean: reopened in strict mode it
//    discards nothing and yields the same records and store size.
// 4. Strict mode, when it starts, recovers exactly what truncate mode does.
// 5. Recovery applies only records the server could have written: no SET of
//    an invalid key, no value containing CR or LF.

#include "fuzz_check.hpp"

#include "cppkv/common/config.hpp"
#include "cppkv/common/logger.hpp"
#include "cppkv/persistence/append_log.hpp"
#include "cppkv/persistence/log_format.hpp"
#include "cppkv/protocol/request_parser.hpp"
#include "cppkv/store/kv_store.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace fmt = cppkv::log_format;

namespace {

void append_u32(std::string& out, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        out += static_cast<char>((value >> shift) & 0xFFU);
    }
}

struct Built {
    std::string file;                     // header + body
    std::vector<std::string> good_payloads;   // payloads written with a correct CRC
};

Built build(std::string_view input) {
    Built built;
    built.file = fmt::encode_header();
    if (input.empty()) {
        return built;
    }
    const auto mode = static_cast<unsigned char>(input[0]);
    std::string_view rest = input.substr(1);
    if (mode % 2 == 0) {
        built.file += rest;
        return built;
    }
    while (!rest.empty()) {
        const auto l = static_cast<unsigned char>(rest[0]);
        rest.remove_prefix(1);
        if (l == 0xFF) {
            built.file += rest;
            break;
        }
        const std::size_t length = std::min<std::size_t>(l & 0x7FU, rest.size());
        const std::string payload{rest.substr(0, length)};
        rest.remove_prefix(length);
        const bool wrong_crc = (l & 0x80U) != 0;
        append_u32(built.file, static_cast<std::uint32_t>(payload.size()));
        append_u32(built.file, fmt::crc32(payload) ^ (wrong_crc ? 1U : 0U));
        built.file += payload;
        if (!wrong_crc) {
            built.good_payloads.push_back(payload);
        }
    }
    return built;
}

const std::filesystem::path& log_path() {
    static const std::filesystem::path path = [] {
        std::string pattern = (std::filesystem::temp_directory_path() / "cppkv-fuzz-XXXXXX").string();
        if (::mkdtemp(pattern.data()) == nullptr) {
            std::abort();
        }
        return std::filesystem::path{pattern} / "cppkv.log";
    }();
    return path;
}

void write_file(const std::string& bytes) {
    std::ofstream out{log_path(), std::ios::binary | std::ios::trunc};
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    FUZZ_CHECK(out.good(), "the harness could write the log file");
}

struct Recovery {
    bool refused = false;   // strict mode threw LogCorruptedError
    cppkv::RecoveryReport report;
    std::size_t store_size = 0;
};

Recovery recover(cppkv::RecoveryMode mode, cppkv::KvStore& store) {
    static std::ostream null_stream{nullptr};   // discards the log messages
    static cppkv::Logger logger{null_stream, cppkv::LogLevel::error};
    cppkv::LogOptions options;
    options.sync = cppkv::SyncPolicy::never;
    options.recovery = mode;

    Recovery result;
    try {
        const auto log = cppkv::AppendLog::open(log_path(), store, options, logger, result.report);
        result.store_size = store.size();
    } catch (const cppkv::LogCorruptedError&) {
        FUZZ_CHECK(mode == cppkv::RecoveryMode::strict, "truncate mode never refuses to start");
        result.refused = true;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "unexpected exception: %s\n", e.what());
        FUZZ_CHECK(false, "recovery fails only with LogCorruptedError");
    }
    return result;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const Built built = build({reinterpret_cast<const char*>(data), size});

    write_file(built.file);
    cppkv::KvStore strict_store;
    const Recovery strict = recover(cppkv::RecoveryMode::strict, strict_store);

    write_file(built.file);
    cppkv::KvStore truncate_store;
    const Recovery truncated = recover(cppkv::RecoveryMode::truncate, truncate_store);
    FUZZ_CHECK(truncated.report.valid_bytes <= built.file.size(), "valid bytes are within the file");
    FUZZ_CHECK(truncated.report.discarded_bytes == built.file.size() - truncated.report.valid_bytes,
               "everything after the valid part is discarded");

    // The file is now repaired; it must be clean.
    cppkv::KvStore reopened_store;
    const Recovery reopened = recover(cppkv::RecoveryMode::strict, reopened_store);
    FUZZ_CHECK(!reopened.refused, "a repaired log is accepted in strict mode");
    FUZZ_CHECK(reopened.report.discarded_bytes == 0, "a repaired log has nothing left to discard");
    FUZZ_CHECK(reopened.report.records_applied == truncated.report.records_applied &&
                   reopened.store_size == truncated.store_size,
               "reopening a repaired log recovers the same records");

    if (!strict.refused) {
        FUZZ_CHECK(strict.report.records_applied == truncated.report.records_applied &&
                       strict.store_size == truncated.store_size,
                   "strict mode, when it starts, recovers what truncate mode recovers");
    }

    // An impossible key must not exist at all. An impossible value must not be
    // stored, but its key may legitimately hold a value from a valid record.
    // (A first version checked contains(key) for both cases; the fuzzer found
    // that false alarm: a valid SET followed by one with an LF in its value.)
    for (const std::string& payload : built.good_payloads) {
        const auto record = fmt::decode_payload(payload);
        if (!record || record->op != fmt::Op::set) {
            continue;
        }
        if (!cppkv::is_valid_key(record->key)) {
            FUZZ_CHECK(!truncate_store.contains(record->key), "recovery never stores an invalid key");
        } else if (record->value.find_first_of("\r\n") != std::string::npos) {
            FUZZ_CHECK(truncate_store.get(record->key) != record->value,
                       "recovery never stores a value containing CR or LF");
        }
    }
    return 0;
}
