// Fuzz target: a whole connection's byte stream through ConnectionHandler
// (framer -> parser -> dispatcher -> encoder), against an in-memory store.
//
// Differential property: TCP may split a stream anywhere, so feeding the
// bytes all at once and feeding them in arbitrary chunks must produce the same
// replies, the same close decision and the same store size. The chunk sizes
// come from the first input byte, so the fuzzer explores splits as well as
// contents. Small limits (64-byte lines, 64-byte output batches) make the
// TOO_LARGE and back-pressure paths reachable with short inputs.

#include "fuzz_check.hpp"

#include "cppkv/server/command_dispatcher.hpp"
#include "cppkv/server/connection_handler.hpp"
#include "cppkv/store/kv_store.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr std::size_t kMaxLineBytes = 64;
constexpr std::size_t kOutputSoftLimit = 64;

struct Outcome {
    std::string replies;
    bool closed = false;
    std::size_t store_size = 0;
};

Outcome run(std::string_view stream, const std::vector<std::size_t>& chunk_sizes) {
    cppkv::KvStore store;
    cppkv::CommandDispatcher dispatcher{store};
    cppkv::ConnectionHandler handler{dispatcher, kMaxLineBytes};
    Outcome outcome;
    std::string out;

    std::size_t pos = 0;
    std::size_t next_chunk = 0;
    while (pos < stream.size() && !outcome.closed) {
        const std::size_t n = std::min(chunk_sizes[next_chunk++ % chunk_sizes.size()], stream.size() - pos);
        handler.feed(stream.substr(pos, n));
        pos += n;
        for (;;) {
            const auto progress = handler.process(out, kOutputSoftLimit);
            outcome.replies += out;   // what the session would write to the socket
            out.clear();
            if (progress == cppkv::ConnectionHandler::Progress::close) {
                outcome.closed = true;
                break;
            }
            if (progress == cppkv::ConnectionHandler::Progress::need_input) {
                break;
            }
        }
    }
    outcome.store_size = store.size();
    return outcome;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0) {
        return 0;
    }
    // First byte: a split pattern. Chunks cycle through 1..8 bytes, so every
    // request boundary falls at some offset inside a chunk.
    const unsigned pattern = data[0];
    std::vector<std::size_t> chunks;
    for (unsigned i = 0; i < 4; ++i) {
        chunks.push_back(1 + ((pattern >> (2 * i)) & 0x7U));
    }
    const std::string_view stream{reinterpret_cast<const char*>(data) + 1, size - 1};

    const Outcome whole = run(stream, {stream.size() + 1});
    const Outcome split = run(stream, chunks);
    FUZZ_CHECK(whole.closed == split.closed, "the close decision does not depend on how the stream is split");
    FUZZ_CHECK(whole.replies == split.replies, "the replies do not depend on how the stream is split");
    FUZZ_CHECK(whole.store_size == split.store_size, "the store does not depend on how the stream is split");
    return 0;
}
