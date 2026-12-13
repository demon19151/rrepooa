"""Raw-byte Arena v1 API and the SFERA web interface."""
from __future__ import annotations

import asyncio
from contextlib import asynccontextmanager
import hashlib
import hmac
import os
from pathlib import Path
import tempfile
import time
from typing import BinaryIO

from fastapi import FastAPI, Request
from fastapi.exceptions import RequestValidationError
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import FileResponse, JSONResponse, Response
from fastapi.staticfiles import StaticFiles
from starlette.background import BackgroundTask
from starlette.exceptions import HTTPException

ROOT = Path(__file__).resolve().parents[1]
MAX_FILE = 100 * 1024 * 1024
MAX_ARCHIVE = MAX_FILE + 4096
CODEC = Path(os.getenv("SFERA_CODEC", str(ROOT / "build" / ("sfera-codec.exe" if os.name == "nt" else "sfera-codec"))))
TOKEN = os.getenv("ARENA_TOKEN", "")
MODE = os.getenv("SFERA_MODE", "max")
CONCURRENCY = max(1, min(8, int(os.getenv("SFERA_CONCURRENCY", "1"))))


class ApiError(Exception):
    def __init__(self, status: int, code: str, message: str):
        self.status, self.code, self.message = status, code, message


@asynccontextmanager
async def lifespan(app: FastAPI):
    if not CODEC.is_file():
        raise RuntimeError("Codec not built. Run: python scripts/build.py")
    if MODE not in {"max", "fast"}:
        raise RuntimeError("SFERA_MODE must be max or fast")
    app.state.slots = asyncio.Semaphore(CONCURRENCY)
    yield


app = FastAPI(title="СФЕРА — архиватор", version="1.0.0", lifespan=lifespan, docs_url="/docs")
app.add_middleware(
    CORSMiddleware,
    allow_origins=[origin.strip() for origin in os.getenv("CORS_ORIGINS", "*").split(",") if origin.strip()],
    allow_methods=["GET", "POST", "OPTIONS"],
    allow_headers=["Authorization", "Content-Type", "X-Arena-File", "X-Arena-Size", "X-Arena-Run", "X-Arena-Spec", "X-Arena-Mode", "X-Arena-Seq"],
    expose_headers=["Content-Disposition", "X-Original-Size", "X-Archive-Size", "X-Elapsed-Ms", "X-Content-SHA256", "X-Compression-Ratio", "X-Sfera-Mode"],
    allow_credentials=False,
    allow_private_network=True,
)


@app.exception_handler(ApiError)
async def api_error(_request: Request, error: ApiError):
    return JSONResponse({"error": {"code": error.code, "message": error.message}}, status_code=error.status)


@app.exception_handler(HTTPException)
async def http_error(_request: Request, error: HTTPException):
    return JSONResponse({"error": {"code": "http_error", "message": str(error.detail)}}, status_code=error.status_code)


@app.exception_handler(RequestValidationError)
async def validation_error(_request: Request, _error: RequestValidationError):
    return JSONResponse({"error": {"code": "bad_request", "message": "Некорректный запрос"}}, status_code=422)


@app.exception_handler(Exception)
async def internal_error(_request: Request, _error: Exception):
    return JSONResponse({"error": {"code": "internal_error", "message": "Не удалось обработать файл"}}, status_code=500)


@app.middleware("http")
async def local_network_access(request: Request, call_next):
    response = await call_next(request)
    # Browser Arena sandbox may issue a Private Network Access preflight.
    if request.headers.get("access-control-request-private-network") == "true":
        response.headers["Access-Control-Allow-Private-Network"] = "true"
    response.headers["X-Content-Type-Options"] = "nosniff"
    return response


def authorize(request: Request):
    if TOKEN and not hmac.compare_digest(request.headers.get("authorization", "").encode(), f"Bearer {TOKEN}".encode()):
        raise ApiError(401, "unauthorized", "Нужен корректный Bearer-токен")
    if request.headers.get("x-arena-spec", "v1") != "v1":
        raise ApiError(400, "unsupported_spec", "Поддерживается спецификация v1")


@app.get("/v1/health")
async def health():
    return {"status": "ok"}


@app.get("/v1/info")
async def info():
    return {
        "name": "SFERA", "version": "1.0.0", "project": "archiver", "specVersion": "v1",
        "maxFileSize": MAX_FILE, "mode": MODE, "authRequired": bool(TOKEN),
        "algorithms": ["LZ + range coding", "context mixing", "PPM + exclusion (orders 4/5/6)", "BWT + MTF + RLE + range coding", "stride delta", "byte shuffle", "CSV/TSV columns + digit/number prediction", "adaptive records", "word dictionary + RLE", "JSON string dictionary", "RTF hex-run lanes", "periodic pattern", "raw"],
    }


async def receive(request: Request, stream: BinaryIO, limit: int):
    media = request.headers.get("content-type", "application/octet-stream").split(";", 1)[0].lower()
    if media != "application/octet-stream":
        raise ApiError(415, "unsupported_media_type", "Передайте сырые байты с Content-Type: application/octet-stream")
    declared = request.headers.get("content-length")
    arena_size = request.headers.get("x-arena-size")
    for value in (declared, arena_size):
        if value is not None:
            if not value.isascii() or not value.isdecimal():
                raise ApiError(400, "bad_size", "Размер должен быть целым неотрицательным числом")
            if len(value) > 12 or int(value) > limit:
                raise ApiError(413, "file_too_large", "Превышен лимит размера файла")
    size = 0
    digest = hashlib.sha256()
    async for chunk in request.stream():
        size += len(chunk)
        if size > limit:
            raise ApiError(413, "file_too_large", "Превышен лимит размера файла")
        if chunk:
            digest.update(chunk)
            await asyncio.to_thread(stream.write, chunk)
    if arena_size is not None and int(arena_size) != size:
        raise ApiError(400, "size_mismatch", "X-Arena-Size не совпадает с размером тела")
    await asyncio.to_thread(stream.flush)
    stream.seek(0)
    return size, digest.hexdigest()


def sha256_file(path: Path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def archive_size(path: Path):
    with path.open("rb") as stream:
        header = stream.read(13)
    if header[:4] != b"SFA\x01":
        raise ApiError(400, "invalid_archive", "Это не архив СФЕРА v1")
    size = 0
    for index, byte in enumerate(header[4:]):
        size |= (byte & 127) << (7 * index)
        if not byte & 128:
            if size > MAX_FILE:
                raise ApiError(413, "file_too_large", "Исходный файл больше 100 МиБ")
            return size
    raise ApiError(400, "invalid_archive", "Повреждён заголовок архива")


async def process(request: Request, operation: str):
    authorize(request)
    started = time.perf_counter()
    # Per-request files exist only for transport/process I/O and are deleted after
    # the response. Decompression uses only the bytes supplied in that request.
    temporary = tempfile.TemporaryDirectory(prefix="sfera-")
    folder = Path(temporary.name)
    source, target = folder / "input", folder / "output"
    try:
        with source.open("w+b") as stream:
            input_size, input_hash = await receive(request, stream, MAX_FILE if operation == "compress" else MAX_ARCHIVE)
        original_size = input_size if operation == "compress" else archive_size(source)
        # Keep a margin for sending the reply before the Arena's deadline.
        deadline = max(0.1, 9.0 + 1.8 * original_size / (1024 * 1024) - (time.perf_counter() - started))
        args = [str(CODEC), operation]
        if operation == "compress" and MODE == "fast":
            args.append("--fast")
        try:
            async with asyncio.timeout(deadline):
                async with request.app.state.slots:
                    with source.open("rb") as stdin, target.open("wb") as stdout:
                        child = await asyncio.create_subprocess_exec(*args, stdin=stdin, stdout=stdout, stderr=asyncio.subprocess.PIPE)
                        try:
                            _, stderr = await child.communicate()
                        except BaseException:
                            if child.returncode is None:
                                child.kill()
                            await child.wait()
                            raise
        except TimeoutError as error:
            raise ApiError(504, "timeout", "Превышен лимит обработки файла") from error
        if child.returncode:
            if operation == "decompress" and child.returncode == 2:
                raise ApiError(400, "invalid_archive", "Архив повреждён, имеет неизвестный формат или не прошёл проверку CRC32")
            raise ApiError(500, "codec_error", "Ошибка вычислительного ядра")
        output_size = target.stat().st_size
        digest = input_hash if operation == "compress" else await asyncio.to_thread(sha256_file, target)
        if operation == "decompress" and output_size != original_size:
            raise ApiError(500, "size_mismatch", "Размер распакованного файла не совпал с заголовком")
        compressed_size = output_size if operation == "compress" else input_size
        elapsed = (time.perf_counter() - started) * 1000
        headers = {
            "X-Original-Size": str(original_size), "X-Archive-Size": str(compressed_size),
            "X-Elapsed-Ms": f"{elapsed:.1f}", "X-Content-SHA256": digest,
            "X-Compression-Ratio": f"{original_size / max(1, compressed_size):.6f}",
            "X-Sfera-Mode": MODE, "Cache-Control": "no-store",
        }
        return FileResponse(target, media_type="application/octet-stream", filename="archive.sfa" if operation == "compress" else "restored.bin", headers=headers, background=BackgroundTask(temporary.cleanup))
    except BaseException:
        temporary.cleanup()
        raise


@app.post("/v1/compress")
async def compress(request: Request):
    return await process(request, "compress")


@app.post("/v1/decompress")
async def decompress(request: Request):
    return await process(request, "decompress")


@app.get("/openapi.yaml", include_in_schema=False)
async def arena_spec():
    return FileResponse(ROOT / "openapi.yaml", media_type="application/yaml")


app.mount("/static", StaticFiles(directory=ROOT / "web"), name="static")


@app.get("/", include_in_schema=False)
async def index():
    return FileResponse(ROOT / "web" / "index.html")
