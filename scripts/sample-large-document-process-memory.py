#!/usr/bin/env python3
"""Sample one editor process's RSS, PSS, private memory, and RSS high-water."""

from __future__ import annotations

import argparse
import csv
import pathlib
import sys
import time


def read_process_start_time(pid: int) -> int | None:
    try:
        stat = pathlib.Path(f"/proc/{pid}/stat").read_text()
    except (FileNotFoundError, PermissionError, ProcessLookupError):
        return None
    closing_parenthesis = stat.rfind(")")
    if closing_parenthesis < 0:
        return None
    fields = stat[closing_parenthesis + 1 :].split()
    # The remainder starts at field 3 (state); starttime is field 22.
    try:
        return int(fields[19])
    except (ValueError, IndexError):
        return None


def read_process_memory(pid: int) -> tuple[int, int, int, int] | None:
    process = pathlib.Path(f"/proc/{pid}")
    try:
        rollup = (process / "smaps_rollup").read_text()
        status = (process / "status").read_text()
    except (FileNotFoundError, PermissionError, ProcessLookupError):
        return None

    rollup_fields: dict[str, int] = {}
    for line in rollup.splitlines():
        name, separator, value = line.partition(":")
        if separator and name in {"Rss", "Pss", "Private_Clean", "Private_Dirty"}:
            try:
                rollup_fields[name] = int(value.strip().split()[0])
            except (ValueError, IndexError):
                return None

    high_water = None
    for line in status.splitlines():
        if line.startswith("VmHWM:"):
            try:
                high_water = int(line.partition(":")[2].strip().split()[0])
            except (ValueError, IndexError):
                return None
            break

    if len(rollup_fields) != 4 or high_water is None:
        return None
    private = rollup_fields["Private_Clean"] + rollup_fields["Private_Dirty"]
    return rollup_fields["Rss"], rollup_fields["Pss"], private, high_water


def write_summary(
    sample_path: pathlib.Path,
    interval_ms: float,
    first_sample_ns: int,
    last_sample_ns: int,
    samples: int,
    peaks: tuple[int, int, int, int],
) -> pathlib.Path:
    summary_path = sample_path.with_name(sample_path.stem + ".summary.tsv")
    summary_path.parent.mkdir(parents=True, exist_ok=True)
    with summary_path.open("w", newline="") as output:
        writer = csv.writer(output, delimiter="\t", lineterminator="\n")
        writer.writerow(
            (
                "samples",
                "interval_ms",
                "duration_ms",
                "rss_peak_kib",
                "pss_peak_kib",
                "private_peak_kib",
                "vmhwm_peak_kib",
            )
        )
        writer.writerow(
            (
                samples,
                interval_ms,
                f"{(last_sample_ns - first_sample_ns) / 1_000_000:.3f}",
                *peaks,
            )
        )
    return summary_path


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pid", type=int)
    parser.add_argument("output", type=pathlib.Path)
    parser.add_argument("--interval-ms", type=float, default=25.0)
    args = parser.parse_args()
    if args.pid <= 0 or args.interval_ms <= 0:
        parser.error("PID and sampling interval must be positive")

    args.output.parent.mkdir(parents=True, exist_ok=True)
    process_start_time = read_process_start_time(args.pid)
    if process_start_time is None:
        print(f"process sampler: cannot inspect PID {args.pid}", file=sys.stderr)
        return 1

    interval_ns = int(args.interval_ms * 1_000_000)
    first_sample_ns = 0
    last_sample_ns = 0
    peaks = [0, 0, 0, 0]
    samples = 0
    started_ns = time.monotonic_ns()
    next_sample_ns = started_ns

    try:
        with args.output.open("w", newline="") as output:
            writer = csv.writer(output, delimiter="\t", lineterminator="\n")
            writer.writerow(
                (
                    "monotonic_ns",
                    "elapsed_ms",
                    "rss_kib",
                    "pss_kib",
                    "private_kib",
                    "vmhwm_kib",
                )
            )
            output.flush()
            while True:
                current_start_time = read_process_start_time(args.pid)
                if current_start_time != process_start_time:
                    break
                memory = read_process_memory(args.pid)
                if memory is None:
                    if read_process_start_time(args.pid) != process_start_time:
                        break
                    if samples == 0 and time.monotonic_ns() - started_ns > 5_000_000_000:
                        raise RuntimeError(
                            f"memory snapshot unavailable for PID {args.pid}"
                        )
                else:
                    now_ns = time.monotonic_ns()
                    if samples == 0:
                        first_sample_ns = now_ns
                    last_sample_ns = now_ns
                    samples += 1
                    peaks = [max(previous, value) for previous, value in zip(peaks, memory)]
                    writer.writerow(
                        (
                            now_ns,
                            f"{(now_ns - first_sample_ns) / 1_000_000:.3f}",
                            *memory,
                        )
                    )
                    output.flush()

                next_sample_ns += interval_ns
                remaining_ns = next_sample_ns - time.monotonic_ns()
                if remaining_ns > 0:
                    time.sleep(remaining_ns / 1_000_000_000)
                else:
                    next_sample_ns = time.monotonic_ns()
    except (OSError, RuntimeError) as error:
        print(f"process sampler: {error}", file=sys.stderr)
        return 1

    if samples == 0:
        print(f"process sampler: collected no samples for PID {args.pid}", file=sys.stderr)
        return 1
    summary_path = write_summary(
        args.output,
        args.interval_ms,
        first_sample_ns,
        last_sample_ns,
        samples,
        tuple(peaks),
    )
    print(f"process_memory_samples={samples} summary={summary_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
