#!/usr/bin/env python3
"""Exercise the ring-3 worker protocol with the full, verified sidecar."""

import hashlib
import re
import struct
import subprocess
import sys
import unicodedata
from pathlib import Path


FRAME = struct.Struct("<7I")
FEATURES = struct.Struct("<768h")
PART_BYTES = 4 * 1024 * 1024
COMPONENTS = (
    ("model/model.safetensors", 536223056),
    ("runtime/tokenizer.bpe", 8546204),
    ("selector-ptbr/selector.safetensors", 91656),
)


def send_request(proc, serial, text, flags):
    folded = "".join(c for c in unicodedata.normalize("NFD", text.casefold())
                     if not unicodedata.combining(c))
    words = re.findall(r"\w+", folded)
    compact = " ".join(words)
    grams = words + [" ".join(pair) for pair in zip(words, words[1:])]
    for width in (3, 4, 5):
        grams.extend(compact[i:i + width] for i in range(len(compact) - width + 1))
    vector = [0] * 768
    for gram in grams:
        value = int.from_bytes(hashlib.blake2b(gram.encode(), digest_size=4).digest(), "little")
        vector[value % 768] += 1 if value > 2**31 else -1
    encoded = text.encode()
    proc.stdin.write(FRAME.pack(1, 1, serial, 0, 0, len(encoded), flags))
    proc.stdin.write(FEATURES.pack(*vector))
    proc.stdin.write(encoded)
    proc.stdin.flush()


def transfer_asset(proc, bundle, component, offset, length):
    name, size = COMPONENTS[component]
    assert length > 0 and offset + length <= size
    proc.stdin.write(struct.pack("<I", 0))
    while length:
        index, within = divmod(offset, PART_BYTES)
        count = min(length, PART_BYTES - within)
        with (bundle / f"{name}.part{index:03}").open("rb") as part:
            part.seek(within)
            payload = part.read(count)
        assert len(payload) == count
        proc.stdin.write(payload)
        offset += count
        length -= count
    proc.stdin.flush()


def read_result(proc, bundle, serial, *, refuse_asset=False):
    loads = []
    while True:
        version, kind, request, component, offset, length, flags = FRAME.unpack(proc.stdout.read(FRAME.size))
        assert version == 1 and request == serial and flags == 0
        if kind == 2:
            assert component < len(COMPONENTS)
            loads.append(component)
            if refuse_asset:
                proc.stdin.write(struct.pack("<I", 1))
                proc.stdin.flush()
            else:
                transfer_asset(proc, bundle, component, offset, length)
        else:
            assert (component, offset) == (0, 0)
            if kind == 4:
                assert length == 0
                return None, loads
            assert kind == 3 and length == 16
            rank = list(proc.stdout.read(length))
            assert sorted(rank) == list(range(16))
            return rank, loads


def main():
    worker = Path(sys.argv[1]).resolve()
    bundle = Path(sys.argv[2]).resolve()
    proc = subprocess.Popen([worker], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    try:
        greeting = (1 << 5) | (1 << 8) | (1 << 12)
        send_request(proc, 1, "Oi", greeting)
        rank, loads = read_result(proc, bundle, 1, refuse_asset=True)
        assert rank is None and loads == [1]
        send_request(proc, 2, "Oi", greeting)
        rank, loads = read_result(proc, bundle, 2)
        assert rank[0] == 10 and loads[:2] == [1, 2] and 0 in loads
        create = (1 << 6) | (1 << 9) | (1 << 12) | (1 << 17)
        send_request(proc, 3, 'Crie nota.txt com "Olá"', create)
        rank, loads = read_result(proc, bundle, 3)
        assert rank[0] == 8 and loads and set(loads) == {0}
        proc.stdin.close()
        assert proc.wait(timeout=3) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
    invalid = FRAME.pack(2, 1, 4, 0, 0, 1, 0)
    denied = subprocess.run([worker], input=invalid, capture_output=True, timeout=3, check=False)
    assert denied.returncode == 1 and denied.stdout == b""
    print("[ok] full worker IPC rejected failed asset loading and ranked two requests")
    print("[ok] incompatible request framing was rejected before asking for weights")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
