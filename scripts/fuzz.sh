#!/usr/bin/env bash
# Runs the libFuzzer targets for a while each and reports any finding.
#
#   scripts/fuzz.sh                       # every target, 60 s each
#   scripts/fuzz.sh 600 log_replay_fuzz   # one target, 10 minutes
#
# Builds the "fuzz" preset first (Clang + libFuzzer + ASan + UBSan). On macOS,
# Apple clang has no libFuzzer; use Homebrew's LLVM:
#   brew install llvm && CXX="$(brew --prefix llvm)/bin/clang++" scripts/fuzz.sh
#
# New interesting inputs are kept in build/fuzz-work/<target>/ (not committed).
# A finding is written to build/fuzz-artifacts/; to keep it as a regression
# test, minimise it and copy it into fuzz/corpus/<target>/ (docs/quality.md).

set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
SECONDS_EACH=${1:-60}
shift || true
TARGETS=("$@")
if [ ${#TARGETS[@]} -eq 0 ]; then
    TARGETS=(request_parser_fuzz connection_handler_fuzz log_record_fuzz log_replay_fuzz)
fi

cd "$ROOT"
configure_args=(--preset fuzz)
if [ -n "${CXX:-}" ]; then
    configure_args+=("-DCMAKE_CXX_COMPILER=$CXX")
fi
cmake "${configure_args[@]}" > /dev/null
cmake --build --preset fuzz

mkdir -p build/fuzz-artifacts
status=0
for target in "${TARGETS[@]}"; do
    work="build/fuzz-work/$target"
    mkdir -p "$work"
    echo "== $target: ${SECONDS_EACH} s"
    if "build/fuzz/fuzz/$target" "$work" "fuzz/corpus/$target" -max_total_time="$SECONDS_EACH" \
        -timeout=10 -rss_limit_mb=2048 -print_final_stats=1 \
        -artifact_prefix="build/fuzz-artifacts/$target-" > "$work.log" 2>&1; then
        grep -E "^Done|stat::number_of_executed_units|cov:" "$work.log" | tail -n 2
    else
        status=1
        echo "FINDING in $target:"
        grep -E "FUZZ_CHECK|property:|ERROR:|SUMMARY|Test unit written" "$work.log" || tail -n 30 "$work.log"
    fi
done
exit $status
