"""Run an Arena-style check against a live server, including chunked upload."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import random
import time

import httpx


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("url", nargs="?", default="http://localhost:8088")
    parser.add_argument("--large", action="store_true", help="include a streamed 100 MiB file")
    args = parser.parse_args()
    headers = {"X-Arena-Spec": "v1", "X-Arena-Mode": "check", "Content-Type": "application/octet-stream"}
    if os.getenv("ARENA_TOKEN"):
        headers["Authorization"] = f"Bearer {os.environ['ARENA_TOKEN']}"
    with httpx.Client(base_url=args.url.rstrip("/"), timeout=215, headers=headers) as client:
        health = client.get("/v1/health", timeout=3)
        assert health.status_code == 200 and health.json() == {"status": "ok"}, health.text
        samples = [b"", b"a", bytes(65536), "Проверка сжатия без потерь.\n".encode() * 1000, bytes(range(256)) * 100, random.Random(27).randbytes(65536)]
        if args.large:
            samples.append(random.Random(345).randbytes(100 * 1024 * 1024))
        archives = []
        for index, source in enumerate(samples):
            started = time.perf_counter()
            def chunks():
                for pos in range(0, len(source), 65536):
                    yield source[pos:pos + 65536]
            result = client.post("/v1/compress", content=chunks(), headers={"X-Arena-Size": str(len(source)), "X-Arena-Seq": "1"})
            elapsed = (time.perf_counter() - started) * 1000
            assert result.status_code == 200, result.text
            assert result.headers["content-type"] == "application/octet-stream"
            assert len(result.content) <= 2 * len(source) + 1024
            assert elapsed < 10000 + 2000 * len(source) / (1024 * 1024)
            archives.append((source, result.content))
            print(f"compress {index}: {len(source)} -> {len(result.content)} in {elapsed:.1f} ms", flush=True)
    # New HTTP connections and a different order: no source-to-archive request link.
    for index, (source, archive) in enumerate(reversed(archives)):
        with httpx.Client(base_url=args.url.rstrip("/"), timeout=215, headers=headers) as fresh:
            started = time.perf_counter()
            restored = fresh.post("/v1/decompress", content=archive, headers={"X-Arena-Seq": "2"})
            elapsed = (time.perf_counter() - started) * 1000
            assert restored.status_code == 200, restored.text
            assert hashlib.sha256(source).digest() == hashlib.sha256(restored.content).digest()
            assert elapsed < 10000 + 2000 * len(source) / (1024 * 1024)
            print(f"decompress {index}: SHA-256 OK in {elapsed:.1f} ms", flush=True)
    with httpx.Client(base_url=args.url.rstrip("/"), timeout=3, headers=headers) as client:
        invalid = client.post("/v1/decompress", content=b"invalid archive")
        assert 400 <= invalid.status_code < 500 and "error" in invalid.json()
        assert client.get("/v1/health").json() == {"status": "ok"}
    print(f"PASS: {len(samples)} files, chunked upload, reordered fresh connections, invalid archive, health")


if __name__ == "__main__":
    main()
