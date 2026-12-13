"""Arena contract including chunked body, isolation, malformed archives and CORS."""
import hashlib
from pathlib import Path
import random
import sys

import pytest
from fastapi.testclient import TestClient

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from app import main


@pytest.fixture
def client():
    with TestClient(main.app) as value:
        yield value


def test_service_and_interface(client):
    assert client.get("/v1/health").json() == {"status": "ok"}
    info = client.get("/v1/info").json()
    assert info["specVersion"] == "v1"
    assert "adaptive records" in info["algorithms"]
    assert "RTF hex-run lanes" in info["algorithms"]
    assert "JSON string dictionary" in info["algorithms"]
    assert client.get("/").status_code == 200
    assert client.get("/static/app.js").status_code == 200
    assert client.get("/static/zip.js").status_code == 200
    assert client.get("/openapi.yaml").status_code == 200


@pytest.mark.parametrize("source", [b"", b"x", bytes(16384), bytes(range(256)) * 64, "Арена, сжатие без потерь!".encode() * 1000, random.Random(90).randbytes(65536)])
def test_arena_roundtrip(client, source):
    compressed = client.post("/v1/compress", content=source, headers={"content-type": "application/octet-stream", "X-Arena-Spec": "v1", "X-Arena-Size": str(len(source))})
    assert compressed.status_code == 200, compressed.text
    assert compressed.headers["content-type"] == "application/octet-stream"
    assert len(compressed.content) <= 2 * len(source) + 1024
    # Separate application instance, without the original request context.
    with TestClient(main.app) as fresh:
        restored = fresh.post("/v1/decompress", content=compressed.content, headers={"content-type": "application/octet-stream"})
    assert restored.status_code == 200, restored.text
    assert hashlib.sha256(source).digest() == hashlib.sha256(restored.content).digest()
    assert restored.headers["x-content-sha256"] == hashlib.sha256(source).hexdigest()


def test_streaming_body(client):
    chunks = [b"chunk1", bytes(range(256)), b"x" * 32000]
    packed = client.post("/v1/compress", content=iter(chunks), headers={"content-type": "application/octet-stream"})
    assert packed.status_code == 200
    assert client.post("/v1/decompress", content=packed.content).content == b"".join(chunks)


def test_invalid_requests_keep_service_alive(client):
    bad = client.post("/v1/decompress", content=b"not an archive")
    assert bad.status_code == 400
    assert {"code", "message"} <= bad.json()["error"].keys()
    assert client.get("/v1/health").json() == {"status": "ok"}
    assert client.post("/v1/compress", content=b"x", headers={"x-arena-size": "3"}).status_code == 400
    assert client.post("/v1/compress", content=b"x", headers={"x-arena-size": "-1"}).status_code == 400
    assert client.post("/v1/compress", content=b"x", headers={"x-arena-size": str(main.MAX_FILE + 1)}).status_code == 413
    assert client.post("/v1/compress", json={"file": "x"}).status_code == 415
    assert client.post("/v1/compress", content=b"x", headers={"x-arena-spec": "v2"}).status_code == 400


def test_bearer_token(client, monkeypatch):
    monkeypatch.setattr(main, "TOKEN", "local-test-token")
    assert client.get("/v1/health").status_code == 200
    assert client.post("/v1/compress", content=b"x").status_code == 401
    assert client.post("/v1/compress", content=b"x", headers={"authorization": "Bearer local-test-token"}).status_code == 200


def test_browser_arena_preflight(client):
    response = client.options("/v1/compress", headers={
        "origin": "https://arena.example", "access-control-request-method": "POST",
        "access-control-request-headers": "content-type,x-arena-spec,x-arena-size,authorization",
        "access-control-request-private-network": "true",
    })
    assert response.status_code == 200
    assert response.headers["access-control-allow-origin"] == "*"
    assert response.headers["access-control-allow-private-network"] == "true"
