"""Roundtrip, standalone decoding and malformed input properties of the format."""
import os
from pathlib import Path
import random
import struct
import subprocess
import sys

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from scripts.build import TARGET


def codec(data, operation, cwd=None):
    return subprocess.run([str(TARGET), operation], input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=cwd, timeout=30)


@pytest.mark.parametrize("source", [
    b"", b"a", bytes(range(256)), bytes(262144), b"abc" * 100000,
    "Собственный архиватор. Данные восстановлены побайтово!\n".encode() * 2000,
    random.Random(10).randbytes(65536),
    b"salt-16-bytes!!!!" + bytes(262144),
    b"".join(struct.pack("<Id", i, i / 7) for i in range(10000)),
    bytes(range(251)) * 8500,
    ("id,city,value\r\n" + "\r\n".join(f"{i},Moscow,{i * 17}" for i in range(10000)) + "\r\n").encode() + b"incomplete,row",
])
def test_roundtrip_on_clean_process(source, tmp_path):
    packed = codec(source, "compress")
    assert packed.returncode == 0, packed.stderr
    assert len(packed.stdout) <= 2 * len(source) + 1024
    # Decoder is launched from an empty directory and is a fresh process.
    unpacked = codec(packed.stdout, "decompress", cwd=tmp_path)
    assert unpacked.returncode == 0, unpacked.stderr
    assert unpacked.stdout == source


def test_small_random_lengths():
    rng = random.Random(64)
    for length in [0, 1, 2, 3, 4, 7, 8, 9, 15, 16, 31, 127, 128, 255, 256, 1023, 1024, 4095]:
        source = rng.randbytes(length)
        packed = codec(source, "compress")
        assert packed.returncode == 0
        restored = codec(packed.stdout, "decompress")
        assert restored.returncode == 0 and restored.stdout == source


def test_numeric_csv_uses_reversible_digit_prediction():
    from scripts.benchmark import corpus

    source = corpus()["table.csv"]
    packed = codec(source, "compress")
    assert packed.returncode == 0, packed.stderr
    assert len(packed.stdout) < len(source) // 5
    restored = codec(packed.stdout, "decompress")
    assert restored.returncode == 0 and restored.stdout == source


def test_repeated_word_dictionary_roundtrip():
    source = (b"lossless compression repeats a useful word and the useful word appears again. " * 5000)
    packed = codec(source, "compress")
    assert packed.returncode == 0, packed.stderr
    restored = codec(packed.stdout, "decompress")
    assert restored.returncode == 0 and restored.stdout == source


def test_rle_payload_roundtrip():
    source = b"\0" * 262144 + b"tail" + b"\xff" * 4096
    packed = codec(source, "compress")
    assert packed.returncode == 0, packed.stderr
    restored = codec(packed.stdout, "decompress")
    assert restored.returncode == 0 and restored.stdout == source


def test_corruption_truncation_and_trailing_data():
    packed = codec(b"example lossless text for checksum\n" * 1000, "compress").stdout
    for cut in [0, 1, 4, 8, len(packed) // 2, len(packed) - 1]:
        assert codec(packed[:cut], "decompress").returncode == 2
    for position in [0, 3, 7, len(packed) - 1]:
        damaged = bytearray(packed)
        damaged[position] ^= 128
        assert codec(damaged, "decompress").returncode == 2
    assert codec(packed + b"extra", "decompress").returncode == 2
    assert codec(b"not an archive", "decompress").returncode == 2


def test_no_crash_on_random_archives():
    rng = random.Random(12)
    for _ in range(150):
        data = (b"SFA\x01" if rng.randrange(2) else b"") + rng.randbytes(rng.randrange(100))
        assert codec(data, "decompress").returncode == 2
