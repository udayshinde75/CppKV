// A main() for the fuzz targets when they are built WITHOUT libFuzzer (GCC, or
// any build with CPPKV_BUILD_FUZZERS=OFF): it runs LLVMFuzzerTestOneInput once
// per file given on the command line, or per file in a given directory.
//
// This is how the saved corpus and every input that once crashed are replayed
// by `ctest` in every configuration — including GCC and the sanitizer builds —
// so a fixed bug stays fixed even where libFuzzer is not available.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace {

int run_file(const std::filesystem::path& path) {
    std::ifstream in{path, std::ios::binary};
    if (!in) {
        std::cerr << "cannot read " << path << '\n';
        return 1;
    }
    const std::vector<char> bytes{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    // An empty vector's data() may be null; libFuzzer passes a valid pointer.
    static const std::uint8_t empty = 0;
    const auto* data = bytes.empty() ? &empty : reinterpret_cast<const std::uint8_t*>(bytes.data());
    LLVMFuzzerTestOneInput(data, bytes.size());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::size_t files = 0;
    for (int i = 1; i < argc; ++i) {
        const std::filesystem::path arg{argv[i]};
        if (std::filesystem::is_directory(arg)) {
            for (const auto& entry : std::filesystem::recursive_directory_iterator{arg}) {
                if (entry.is_regular_file()) {
                    if (run_file(entry.path()) != 0) {
                        return 1;
                    }
                    ++files;
                }
            }
        } else {
            if (run_file(arg) != 0) {
                return 1;
            }
            ++files;
        }
    }
    std::cout << "replayed " << files << " input(s)\n";
    return files > 0 ? 0 : 1;   // an empty corpus means the test is not testing anything
}
