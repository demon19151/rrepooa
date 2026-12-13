"""Roundtrip, standalone decoding and malformed input properties of the format."""
import os
import json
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


def test_quoted_csv_with_embedded_newlines_and_incomplete_tail_roundtrips():
    rows = ['"id","description","note"']
    rows.extend(f'"{i}","line {i}\nembedded","say ""hi"""' for i in range(40))
    source = ("\r\n".join(rows) + "\r\nincomplete,\"unfinished").encode()
    packed = codec(source, "compress")
    assert packed.returncode == 0, packed.stderr
    restored = codec(packed.stdout, "decompress")
    assert restored.returncode == 0 and restored.stdout == source


def test_quote_aware_columns_improve_arena_like_csv_samples():
    root = Path(__file__).resolve().parents[1] / "TestFile"
    samples = [root / "sample2.csv", root / "sample3.csv", root / "sample4.csv"]
    if not all(path.is_file() for path in samples):
        pytest.skip("optional TestFile corpus is not present")
    for path in samples:
        source = path.read_bytes()
        packed = codec(source, "compress")
        assert packed.returncode == 0, packed.stderr
        restored = codec(packed.stdout, "decompress")
        assert restored.returncode == 0 and restored.stdout == source
        if path.name == "sample4.csv":
            # Guard the actual measured use case, not merely transform invertibility.
            assert len(packed.stdout) < len(source) // 4
        if path.name == "sample2.csv":
            assert len(packed.stdout) < len(source) // 5
        if path.name == "sample3.csv":
            assert len(packed.stdout) < len(source) // 3


def test_rtf_hex_lane_transform_roundtrips_user_samples():
    root = Path(__file__).resolve().parents[1] / "TestFile"
    samples = [root / "file-sample_100kB.rtf", root / "file-sample_1MB.rtf", root / "sample1.rtf"]
    if not all(path.is_file() for path in samples):
        pytest.skip("optional TestFile corpus is not present")
    for path in samples:
        source = path.read_bytes()
        packed = codec(source, "compress")
        assert packed.returncode == 0, packed.stderr
        restored = codec(packed.stdout, "decompress")
        assert restored.returncode == 0 and restored.stdout == source
        assert len(packed.stdout) < len(source)




def test_wav_samples_roundtrip_without_codec_timeout():
    root = Path(__file__).resolve().parents[1] / "TestFile"
    samples = [root / "sample-3s.wav", root / "sample-9s.wav", root / "sample-15s.wav"]
    if not all(path.is_file() for path in samples):
        pytest.skip("optional TestFile corpus is not present")
    for path in samples:
        source = path.read_bytes()
        packed = codec(source, "compress")
        assert packed.returncode == 0, packed.stderr
        restored = codec(packed.stdout, "decompress")
        assert restored.returncode == 0 and restored.stdout == source




def test_repeated_word_dictionary_roundtrip():
    source = (b"lossless compression repeats a useful word and the useful word appears again. " * 5000)
    packed = codec(source, "compress")
    assert packed.returncode == 0, packed.stderr
    restored = codec(packed.stdout, "decompress")
    assert restored.returncode == 0 and restored.stdout == source


def test_repeated_json_string_dictionary_roundtrip():
    rows = [
        {"id": index, "name": f"Record {index}", "city": ["London", "Paris", "Tokyo"][index % 3],
         "active": index % 2 == 0, "note": "A repeated phrase with escaped \"quotes\"."}
        for index in range(1200)
    ]
    source = json.dumps(rows, ensure_ascii=False, separators=(",", ":")).encode()
    packed = codec(source, "compress")
    assert packed.returncode == 0, packed.stderr
    assert len(packed.stdout) < len(source) // 20
    restored = codec(packed.stdout, "decompress")
    assert restored.returncode == 0 and restored.stdout == source


def test_json_dictionary_does_not_replace_a_better_existing_method():
    value = {"records": [{"id": i, "name": "repeated"} for i in range(120)]}
    source = json.dumps(value, separators=(",", ":")).encode()
    packed = codec(source, "compress")
    assert packed.returncode == 0, packed.stderr
    restored = codec(packed.stdout, "decompress")
    assert restored.returncode == 0 and restored.stdout == source
    assert len(packed.stdout) < len(source) // 2


def test_formatted_json_keeps_whitespace_and_trailing_bytes_exact():
    source = b'{\n  "a": "repeated",\n  "b": "repeated"\n}\r\n' + b"\xfftail"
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
