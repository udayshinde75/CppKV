#pragma once

// FUZZ_CHECK: abort with a message when a property does not hold. Unlike
// assert() it stays active in release builds, and abort() is what libFuzzer
// (and the standalone driver, via the sanitizer or the OS) reports as a crash.

#include <cstdio>
#include <cstdlib>

#define FUZZ_CHECK(condition, message)                                                       \
    do {                                                                                     \
        if (!(condition)) {                                                                  \
            std::fprintf(stderr, "FUZZ_CHECK failed at %s:%d: %s\n  property: %s\n", __FILE__, \
                         __LINE__, #condition, message);                                     \
            std::abort();                                                                    \
        }                                                                                    \
    } while (false)
