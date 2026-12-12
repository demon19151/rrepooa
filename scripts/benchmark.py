"""Reproducible, salted, synthetic benchmark; not the Arena's undisclosed corpus."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import random
import struct
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from scripts.build import TARGET


def corpus(large: bool = False):
    rng = random.Random(20261212)
    salt = rng.randbytes(16)
    vocabulary = "алгоритм данные файл архив сжатие без потерь скорость проверка система команда результат таблица число пользователь текст сообщение русский язык программирование".split()
    en = "the quick brown fox jumps over a lazy dog lossless data compression chooses the smallest representation of each block when testing on different file types".split()
    text = "\n".join(" ".join(rng.choices(vocabulary, k=rng.randrange(8, 23))) for _ in range(1600)).encode()
    english = "\n".join(" ".join(rng.choices(en, k=rng.randrange(8, 30))) for _ in range(2200)).encode()
    csv = ("id,city,temperature,value,time\n" + "\n".join(f"{i},{rng.choice(['Moscow', 'Berlin', 'Tokyo', 'Paris'])},{rng.randrange(-25,35)},{rng.randrange(100000)/100:.2f},2026-12-{i%28+1:02}" for i in range(7000))).encode()
    records = b"".join(struct.pack("<IIfd", i, i % 23, rng.random() * 100, 1700000000 + i) for i in range(12000))
    data = json.dumps([{"id": i, "name": rng.choice(vocabulary), "enabled": i % 3 == 0, "score": rng.randrange(10000), "tags": rng.choices(en, k=3)} for i in range(1800)], ensure_ascii=False).encode()
    samples = {
        "empty": b"", "one-byte": b"x", "tiny": "Привет, мир!\n".encode(),
        "russian.txt": salt + text, "english.txt": salt + english,
        "table.csv": salt + csv, "data.json": salt + data, "records.bin": salt + records,
        "zeros.bin": salt + bytes(262144), "sparse.bin": salt + b"".join(bytes(2046) + rng.randbytes(2) for _ in range(128)),
        "random.bin": rng.randbytes(65536), "all-bytes.bin": salt + bytes(range(256)) * 128,
    }
    if large:
        samples["random-100MiB.bin"] = rng.randbytes(100 * 1024 * 1024)
        samples["text-100MiB.txt"] = (text * (100 * 1024 * 1024 // len(text) + 1))[:100 * 1024 * 1024]
    return samples


def run(data: bytes, operation: str, fast: bool = False):
    started = time.perf_counter()
    args = [str(TARGET), operation]
    if fast and operation == "compress":
        args.append("--fast")
    result = subprocess.run(args, input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=210)
    if result.returncode:
        raise RuntimeError(result.stderr.decode(errors="replace"))
    return result.stdout, (time.perf_counter() - started) * 1000


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="*", type=Path)
    parser.add_argument("--large", action="store_true")
    parser.add_argument("--fast", action="store_true")
    parser.add_argument("--json", type=Path, default=Path("benchmark-results.json"))
    args = parser.parse_args()
    files = {p.name: p.read_bytes() for p in args.files} if args.files else corpus(args.large)
    rows = []
    print(f"{'File':26} {'Original':>11} {'Archive':>11} {'Ratio':>9} {'Comp ms':>10} {'Dec ms':>9}", flush=True)
    for name, original in files.items():
        archive, compress_ms = run(original, "compress", args.fast)
        restored, decompress_ms = run(archive, "decompress")
        verified = hashlib.sha256(original).digest() == hashlib.sha256(restored).digest()
        if not verified or len(archive) > 2 * len(original) + 1024:
            raise RuntimeError(f"Roundtrip failed: {name}")
        row = dict(name=name, original=len(original), archive=len(archive), ratio=len(original) / len(archive), compress_ms=round(compress_ms, 2), decompress_ms=round(decompress_ms, 2), sha256=hashlib.sha256(original).hexdigest(), verified=True)
        rows.append(row)
        print(f"{name:26} {len(original):11,d} {len(archive):11,d} {row['ratio']:9.3f} {compress_ms:10.1f} {decompress_ms:9.1f}", flush=True)
    original_total = sum(r["original"] for r in rows)
    archive_total = sum(r["archive"] for r in rows)
    report = {"corpus": "user files" if args.files else "synthetic; not Arena", "mode": "fast" if args.fast else "max", "original": original_total, "archive": archive_total, "ratio": original_total / archive_total, "files": rows}
    args.json.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"TOTAL: {report['ratio']:.4f}x; SHA-256 OK for {len(rows)}/{len(rows)} files", flush=True)


if __name__ == "__main__":
    main()
