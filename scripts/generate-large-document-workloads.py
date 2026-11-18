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
    parser.add_argument(
        "--sustained-single-line-only",
        action="store_true",
        help="generate only the ASCII fixture for the sustained horizontal edit profile",
    )
    parser.add_argument(
        "--pending-append-mib",
        type=int,
        default=0,
        help=(
            "also create an oversized first row followed by 14 editable rows "
            "for the pending-append profile"
        ),
    )
    args = parser.parse_args()
    if args.large_mib < 1 or args.dense_mib < 1:
        parser.error("large and dense workload sizes must be at least one MiB")
    if args.pending_append_mib < 0:
        parser.error("pending-append workload size cannot be negative")

    args.output_dir.mkdir(parents=True, exist_ok=True)
    if args.sustained_single_line_only:
        path = args.output_dir / "sustained-single-line.txt"
        actual = write_repeated(
            path, b"PlainrootEditor0123456789abcdef-", args.large_mib * MIB
        )
        print(f"fixture={path} bytes={actual} logical-lines=1")
        return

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

    if args.pending_append_mib:
        pending_path = args.output_dir / "pending-append-edit.txt"
        long_row_bytes = args.pending_append_mib * MIB
        row_bytes = 6000
        editable_rows = 14
        with pending_path.open("wb") as output:
            remaining = long_row_bytes
            block = b"x" * MIB
            while remaining >= len(block):
                output.write(block)
                remaining -= len(block)
            if remaining:
                output.write(block[:remaining])
            output.write(b"\n")
            for row in range(1, editable_rows + 1):
                prefix = f"row-{row:02d} ".encode("ascii")
                output.write(prefix + b"a" * (row_bytes - len(prefix)))
                if row != editable_rows:
                    output.write(b"\n")
        print(
            f"fixture={pending_path} bytes={pending_path.stat().st_size} "
            f"oversized-first-row-bytes={long_row_bytes} "
            f"editable-rows={editable_rows} editable-row-bytes={row_bytes}"
        )


if __name__ == "__main__":
    main()
