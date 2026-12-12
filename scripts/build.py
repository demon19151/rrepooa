"""Build the native codec with GCC, Clang, MSVC, or a portable Zig compiler."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
TARGET = ROOT / "build" / ("sfera-codec.exe" if os.name == "nt" else "sfera-codec")


def build() -> Path:
    TARGET.parent.mkdir(exist_ok=True)
    source = ROOT / "native" / "codec.cpp"
    compiler = os.environ.get("CXX")
    if compiler:
        command = [compiler]
    elif shutil.which("g++"):
        command = ["g++"]
    elif shutil.which("clang++"):
        command = ["clang++"]
    elif shutil.which("zig"):
        command = ["zig", "c++"]
    else:
        portable = Path(os.environ.get("LOCALAPPDATA", "")) / "Temp/opencode/sfera-tools/zig-windows-x86_64-0.13.0/zig.exe"
        if portable.is_file():
            command = [str(portable), "c++"]
        else:
            raise SystemExit("Install a C++17 compiler (g++ / clang++ / Zig), then run python scripts/build.py")
    if Path(command[0]).name.lower() in {"cl", "cl.exe"}:
        args = ["/std:c++17", "/O2", "/EHsc", str(source), f"/Fe:{TARGET}"]
    else:
        args = ["-std=c++17", "-O3", "-DNDEBUG", str(source), "-o", str(TARGET)]
    subprocess.run(command + args, check=True, cwd=ROOT)
    print(TARGET)
    return TARGET


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.parse_args()
    build()
