"""Independent codec routes must roundtrip even if the selector rarely picks one."""
from pathlib import Path
import os
import subprocess

import pytest


def test_all_native_codec_routes():
    root = Path(__file__).resolve().parents[1]
    executable = root / "build" / ("native-checks.exe" if os.name == "nt" else "native-checks")
    if not executable.is_file():
        pytest.skip("Build tests/native_checks.cpp to verify all individual codec routes")
    result = subprocess.run([str(executable)], capture_output=True, timeout=30)
    assert result.returncode == 0, result.stderr.decode(errors="replace")
    assert b"PPM" in result.stdout and b"BWT" in result.stdout
