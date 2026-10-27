#!/usr/bin/env python3
"""Generate bounded, reproducible UTF-8 workload files for the editor probe."""

import argparse
from pathlib import Path

MIB = 1024 * 1024


def write_repeated(path: Path, pattern: bytes, target_bytes: int) -> int:
    units = target_bytes // len(pattern)
    chunk_units = max(1, MIB // len(pattern))
    chunk = pattern * chunk_units
    with path.open("wb") as output:
        while units >= chunk_units:
            output.write(chunk)
            units -= chunk_units
        if units:
            output.write(pattern * units)
    return path.stat().st_size


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output-dir", required=True, type=Path)
    parser.add_argument("--large-mib", type=int, default=256)
    parser.add_argument("--dense-mib", type=int, default=16)
    args = parser.parse_args()
    if args.large_mib < 1 or args.dense_mib < 1:
        parser.error("workload sizes must be at least one MiB")

    args.output_dir.mkdir(parents=True, exist_ok=True)
    ordinary = (b"The quick brown fox jumps over the lazy dog. ".ljust(120, b" ") + b"\n")
    dense = "شَّ مرحبا Plainroot 123! שלום\n".encode("utf-8")
    workloads = [
        ("ordinary-many-lines.txt", ordinary, args.large_mib * MIB),
        ("dense-short-lines.txt", dense, args.dense_mib * MIB),
    ]
    for name, pattern, target in workloads:
        path = args.output_dir / name
        actual = write_repeated(path, pattern, target)
        print(f"fixture={path} bytes={actual} record-bytes={len(pattern)}")

    oversized_path = args.output_dir / "oversized-single-line.txt"
    line_bytes = args.large_mib * MIB
    block = b"x" * MIB
    with oversized_path.open("wb") as output:
        output.write(b"before\n")
        remaining = line_bytes
        while remaining >= len(block):
            output.write(block)
            remaining -= len(block)
        if remaining:
            output.write(block[:remaining])
        output.write(b"\nafter\nlast")
    print(
        f"fixture={oversized_path} bytes={oversized_path.stat().st_size} "
        f"oversized-line-bytes={line_bytes}"
    )

    many_oversized_path = args.output_dir / "oversized-many-lines.txt"
    oversized_line = b"x" * (MIB + 1) + b"\n"
    with many_oversized_path.open("wb") as output:
        for _ in range(args.large_mib):
            output.write(oversized_line)
    print(
        f"fixture={many_oversized_path} "
        f"bytes={many_oversized_path.stat().st_size} "
        f"oversized-lines={args.large_mib} line-bytes={MIB + 1}"
    )


if __name__ == "__main__":
    main()
