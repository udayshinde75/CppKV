# Fuzzing

How CppKV is fuzzed, what each fuzz target checks, what the fuzzing found, and what it cannot show. Every number
below comes from the runs recorded in §5, on 2026-12-23.

## 1. Why, and where

A fuzzer feeds a program millions of generated inputs and reports the ones that make it misbehave. The parts of
CppKV that read bytes from outside are where that pays off:

- **the network stream:** every byte a client sends goes through the line framer, the request parser, the
  dispatcher and the response encoder (`ConnectionHandler`);
- **the log file:** on every start, recovery reads `cppkv.log`, which may be cut short by a crash, zero-filled
  after a power loss, damaged on disk, or edited by hand.

The design of CppKV made this easy: `ConnectionHandler` has no sockets (sans-I/O, see the
[code tour](code-tour.md)), so a fuzz target can drive a whole connection with plain bytes, without a server.

## 2. The fuzz targets

Each target is one `LLVMFuzzerTestOneInput()` in [`fuzz/`](../fuzz/). All of them run with AddressSanitizer
and UndefinedBehaviorSanitizer, so memory errors and undefined behaviour count as findings. On top of that, each
target checks **properties**: rules that must hold for every input. A crash-only fuzzer would have missed both
findings below.

| Target | Input | Properties checked |
|--------|-------|--------------------|
| `request_parser_fuzz` | one request line | an accepted request is well formed (valid key, no stray arguments, no CR/LF in values); its canonical form (`SET <key> <value>`) parses to the same request |
| `connection_handler_fuzz` | a connection's byte stream, plus a split pattern | **differential:** the stream fed whole and fed in fuzzer-chosen chunks gives the same replies, the same close decision and the same store size (TCP may split a stream anywhere). Small limits (64-byte lines and output batches) reach the `TOO_LARGE` and back-pressure paths |
| `log_record_fuzz` | one record payload | decode → encode gives back the exact bytes (one encoding per record); encode → decode gives back any key and value |
| `log_replay_fuzz` | a log file body | recovery never crashes and fails only with `LogCorruptedError` in strict mode; truncate mode always starts; a repaired log reopens in strict mode with nothing to discard and the same records; strict mode, when it starts, agrees with truncate mode; recovery never stores what the server cannot have written |

**Getting past the checksum.** Every log record carries a CRC-32, and a fuzzer cannot guess a CRC: random
records would all be rejected before the decoder ever sees them. So `log_replay_fuzz` reads its input in two
modes. Even first byte: the bytes are written to the file as they are (torn and zero-filled tails, absurd
lengths). Odd first byte: the input is a list of chunks, and the target writes each one as a record with a
*correct* length and CRC, optionally a wrong CRC, optionally followed by raw bytes. That lets the fuzzer reach
the decoder and the store, and produce damage in the middle of a log as well as at its end.

**Seed corpus.** [`fuzz/make_seeds.py`](../fuzz/make_seeds.py) writes small realistic inputs for each target into
`fuzz/corpus/<target>/` (all commands, errors, pipelined and oversized requests; valid, torn, zero-filled and
damaged logs). The fuzzer starts from them. The minimised input of every finding is added there too.

**Regression tests in every build.** Without libFuzzer (GCC, or any normal test build), each target is linked
with a small driver (`fuzz/standalone_main.cpp`) and registered with CTest: `ctest -L fuzz` replays the whole
corpus. So the inputs that found bugs are re-checked by every CI job, with GCC and both sanitizer builds too.

## 3. How to run

```bash
scripts/fuzz.sh                         # all targets, 60 s each (builds the "fuzz" preset first)
scripts/fuzz.sh 600 log_replay_fuzz     # one target, 10 minutes
ctest --preset debug -L fuzz            # replay the corpus (any compiler)
```

The `fuzz` preset builds with Clang, libFuzzer, ASan and UBSan. Apple clang has no libFuzzer; on macOS use
Homebrew's LLVM: `brew install llvm && CXX="$(brew --prefix llvm)/bin/clang++" scripts/fuzz.sh`. CI runs every
target for 60 s on each push (job "Linux · libFuzzer").

A finding is written to `build/fuzz-artifacts/`. To keep it as a regression test: minimise it
(`./build/fuzz/fuzz/<target> -minimize_crash=1 -runs=20000 <file>`), copy it into `fuzz/corpus/<target>/`, fix
the bug, and add a unit test that states the rule in words.

## 4. Findings

### F1 — Recovery applied records that the server cannot have written (CppKV bug, fixed)

- **Found by:** `log_replay_fuzz`, property "recovery never stores what the server cannot have written", in the
  first run, after 211 inputs.
- **Minimised input:** one record with a correct checksum: `SET` with an empty key and an empty value.
- **What happened:** recovery checked the checksum and the record structure, but not whether the key and value
  are legal in protocol v1. It stored the empty key. No client can ever `GET` or `DEL` such a key (the parser
  rejects it), so it would sit in the store for good and only show up in `DBSIZE`. The same applied to keys with
  spaces, control bytes or more than 512 bytes, and to values containing CR or LF.
- **Severity:** low. It is not a crash and cannot be triggered over the network: it needs a log file with valid
  checksums that the server did not write (a hand-edited file, another program, a future format version).
  But it broke a rule the rest of the design relies on: the store only holds what the protocol can express.
- **Fix:** recovery now treats such a record like any malformed record (`fits_protocol()` in
  `append_log.cpp`), so the existing rules decide: at the end of the log it is discarded like a torn write; in
  the middle it is corruption, and strict mode refuses to start ([ADR 0003](adr/0003-persistence.md)). The log
  *format* stays binary-safe; only recovery applies the protocol rule.
- **Design change:** an earlier test, `BinaryKeysAndValuesSurvive`, expected a key with a NUL byte and a value with
  CR/LF to survive a restart. It was replaced by `BinaryValuesSurvive` (NUL and 0x80–0xFF bytes in values, which
  the protocol allows) and `RecordsTheServerCannotHaveWrittenAreNotApplied` (six impossible records, in the
  middle and at the end).
- **Regression:** `fuzz/corpus/log_replay_fuzz/regression-empty-key-set`, replayed by `ctest -L fuzz`; it fails
  without the fix, with GCC as well as Clang.

### F2 — A wrong property in the fuzz target itself (harness bug, fixed)

- **Found by:** `log_replay_fuzz`, about 79,000 inputs into the second run, after F1 was fixed.
- **Minimised input:** two records for the key `city`: a valid `SET`, then a `SET` whose value contains a line
  feed.
- **What happened:** recovery behaved correctly. It applied the first record and rejected the second. But the
  property asked only "is `city` in the store?", which was legitimately true. For a record rejected because of
  its *value*, the right question is whether that value was stored.
- **Fix:** the property now checks "an invalid key is never stored" and "a value with CR/LF is never stored"
  separately. The input is kept as `fuzz/corpus/log_replay_fuzz/regression-harness-valid-key-invalid-value`.
- **Lesson:** a property is code too, and can be wrong. Every finding must be understood before it is called a
  bug.

## 5. Run log

Linux container, 2 vCPUs, Clang 18.1.3, libFuzzer, ASan + UBSan, `RelWithDebInfo`, Boost 1.83. Each run started
from the seeds plus whatever earlier runs had added to the working corpus.

| Target | Runs | Time | Inputs/s | Result |
|--------|-----:|-----:|---------:|--------|
| `log_replay_fuzz` (before the fix) | 211 | < 1 s | — | F1 |
| `log_replay_fuzz` (fix, first property) | ~79,000 | ~45 s | ~1,800 | F2 |
| `log_replay_fuzz` (fix, corrected property) | 960,226 | 10 min | 1,597 | nothing |
| `connection_handler_fuzz` | 1,911,903 | 10 min | 3,181 | nothing |
| `request_parser_fuzz` | 82,353,890 | 5 min | 273,600 | nothing |
| `log_record_fuzz` | 8,695,561 + 30,217,585 | 1 + 5 min | ~100,000–140,000 | nothing |

`log_replay_fuzz` is slow because every input writes a real file and opens it three times (strict, truncate,
strict again); the others never touch the disk.

### Can the targets find bugs at all?

"Found nothing" only means something if the targets would have found a bug that was there. So, as in earlier
phases ([quality](quality.md#mutation-checks)), three bugs were planted on purpose, one at a time, and each target
run from the seeds:

| Planted bug | Caught by | After |
|-------------|-----------|------:|
| The record decoder accepts trailing bytes after the value | `log_record_fuzz`: "a decoded payload re-encodes to the same bytes" | 0.1 s |
| The framer forgets the rule that a line of exactly the limit may still end in `\r\n` | `connection_handler_fuzz`: "the close decision does not depend on how the stream is split" | 0.4 s |
| The parser skips key validation | `request_parser_fuzz`: "accepted keys are valid keys" | 0.1 s |

## 6. Limits

- **Short runs.** Minutes per target on 2 cores. Serious fuzzing campaigns run for days, on many cores, with
  coverage reports to find code the fuzzer never reaches. These runs show the targets work, not that the code has
  no bugs.
- **Not fuzzed:** the socket layer (`ClientSession`, `TcpServer`: timers, lingering close, shutdown), concurrency
  (several connections at once; covered by the TSan tests instead), the dispatcher *with* the log in the
  connection target (it uses an in-memory store), and command-line parsing.
- **The connection target checks consistency, not correctness.** Whole and split streams must agree, but if both
  were wrong in the same way, it would not notice. The unit tests and `docs/protocol.md` define what is correct.
