# Fuzz targets (docs/quality.md §Fuzzing).
#
# Each target is one LLVMFuzzerTestOneInput() in fuzz/<name>.cpp, built two ways:
#
# - With CPPKV_BUILD_FUZZERS=ON (Clang only, preset "fuzz"): linked with
#   libFuzzer, for actual fuzzing:
#       ./build/fuzz/fuzz/<name> fuzz/corpus/<name> -max_total_time=600
#
# - Otherwise, when tests are built: linked with standalone_main.cpp as
#   <name>_replay, and registered with CTest to run every file in
#   fuzz/corpus/<name>/ once. That replays the seeds and every input that once
#   found a bug, in every configuration (GCC, Clang, sanitizers), as a
#   regression test.

set(cppkv_fuzz_targets
    request_parser_fuzz
    connection_handler_fuzz
    log_record_fuzz
    log_replay_fuzz
)

foreach(name IN LISTS cppkv_fuzz_targets)
    if(CPPKV_BUILD_FUZZERS)
        add_executable(${name} ${name}.cpp)
        target_link_options(${name} PRIVATE -fsanitize=fuzzer)
    else()
        set(target ${name}_replay)
        add_executable(${target} ${name}.cpp standalone_main.cpp)
        add_test(NAME fuzz.${name} COMMAND ${target} "${CMAKE_CURRENT_SOURCE_DIR}/corpus/${name}")
        set_tests_properties(fuzz.${name} PROPERTIES LABELS fuzz TIMEOUT 120)
        set(name ${target})
    endif()
    target_link_libraries(${name} PRIVATE cppkv_core)
    cppkv_set_warnings(${name})
endforeach()
