"""Portable file CLI: python scripts/cli.py compress input output.sfa."""
import argparse
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from scripts.build import TARGET


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=["compress", "decompress"])
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--fast", action="store_true")
    args = parser.parse_args()
    if args.input.resolve() == args.output.resolve():
        parser.error("input and output must be different files")
    command = [str(TARGET), args.operation]
    if args.fast and args.operation == "compress":
        command.append("--fast")
    # Exclusive creation avoids overwriting a user's existing output.
    with args.input.open("rb") as source, args.output.open("xb") as target:
        result = subprocess.run(command, stdin=source, stdout=target)
    if result.returncode:
        args.output.unlink(missing_ok=True)
        raise SystemExit(result.returncode)
    print(f"{args.input.stat().st_size} -> {args.output.stat().st_size} bytes: {args.output}")


if __name__ == "__main__":
    main()
