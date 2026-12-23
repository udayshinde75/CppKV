#!/usr/bin/env python3
"""Writes the seed corpus for the fuzz targets into fuzz/corpus/<target>/.

Seeds are small, realistic inputs that libFuzzer starts from and mutates; they
are also replayed by `ctest -L fuzz` in every build. Run once after changing
this script:   python3 fuzz/make_seeds.py
Files whose name starts with "seed-" are owned by this script (rewritten);
other files in the corpus (minimised fuzzer finds, crash reproducers) are kept.
"""

import os
import struct
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
SET, DEL = 1, 2


def payload_set(key: bytes, value: bytes) -> bytes:
    return bytes([SET]) + struct.pack("<I", len(key)) + key + struct.pack("<I", len(value)) + value


def payload_del(key: bytes) -> bytes:
    return bytes([DEL]) + struct.pack("<I", len(key)) + key


def record(payload: bytes) -> bytes:
    return struct.pack("<II", len(payload), zlib.crc32(payload)) + payload


def structured(chunks, tail: bytes | None = None, damaged=()) -> bytes:
    """log_replay_fuzz input, odd mode: [L][payload]...; L|0x80 = wrong CRC; 0xFF = raw tail."""
    out = bytearray([1])
    for i, chunk in enumerate(chunks):
        assert len(chunk) <= 0x7F
        out.append(len(chunk) | (0x80 if i in damaged else 0))
        out += chunk
    if tail is not None:
        out.append(0xFF)
        out += tail
    return bytes(out)


def write(target: str, seeds: dict[str, bytes]) -> None:
    directory = os.path.join(HERE, "corpus", target)
    os.makedirs(directory, exist_ok=True)
    for name in os.listdir(directory):
        if name.startswith("seed-"):
            os.remove(os.path.join(directory, name))
    for name, data in seeds.items():
        with open(os.path.join(directory, "seed-" + name), "wb") as f:
            f.write(data)


lines = {
    "ping": b"PING", "set": b"SET city Frankfurt am Main", "set-empty": b"SET k ", "get": b"GET city",
    "del": b"DEL city", "exists": b"exists city", "dbsize": b"DBSIZE", "quit": b"quit",
    "unknown": b"FLY away", "double-space": b"GET  city", "cr": b"GET a\r", "long-key": b"GET " + b"k" * 513,
    "wrong-args": b"SET k", "binary-value": b"SET k \x00\xff\x80",
}
write("request_parser_fuzz", lines)

sessions = {
    "commands": b"PING\nSET a 1\nGET a\nEXISTS a\nDEL a\nDBSIZE\nQUIT\n",
    "crlf": b"SET a 1\r\nGET a\r\n",
    "errors": b"FLY\nGET\nGET  a\nGET a\rb\nPING\n",
    "too-large": b"SET k " + b"v" * 100 + b"\nPING\n",
    "empty-lines": b"\n\r\n\nPING\n",
    "after-quit": b"QUIT\nSET a 1\n",
    "big-output": b"SET a " + b"x" * 50 + b"\n" + b"GET a\n" * 4,
}
write("connection_handler_fuzz", {name: bytes([pattern]) + data
                                  for pattern, (name, data) in zip([0x00, 0x1B, 0xFF, 0x55, 0x92, 0x07, 0xE4],
                                                                   sessions.items())})

write("log_record_fuzz", {
    "set": payload_set(b"city", b"Frankfurt am Main"), "set-empty-value": payload_set(b"k", b""),
    "del": payload_del(b"city"), "bad-op": b"\x07" + payload_del(b"k")[1:],
    "trailing": payload_del(b"k") + b"x", "short": payload_set(b"key", b"value")[:-1],
})

valid = [payload_set(b"a", b"1"), payload_set(b"city", b"Frankfurt"), payload_del(b"a"), payload_set(b"b", b"2")]
log_body = b"".join(record(p) for p in valid)
write("log_replay_fuzz", {
    "empty": b"",
    "raw-valid": b"\x00" + log_body,
    "raw-torn-header": b"\x00" + log_body + record(valid[0])[:5],
    "raw-torn-payload": b"\x00" + log_body + record(valid[1])[:-3],
    "raw-zero-tail": b"\x00" + log_body + b"\x00" * 40,
    "raw-huge-length": b"\x00" + log_body + struct.pack("<II", 0xFFFFFFF0, 0) + b"junk",
    "structured-valid": structured(valid),
    "structured-damaged-middle": structured(valid, damaged={1}),
    "structured-damaged-last": structured(valid, damaged={3}),
    "structured-malformed": structured([valid[0], b"\x09garbage", valid[1]]),
    "structured-tail": structured(valid, tail=b"\x04\x00\x00\x00ab"),
})
print("seed corpus written to", os.path.join(HERE, "corpus"))
