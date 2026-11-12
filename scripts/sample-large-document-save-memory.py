#!/usr/bin/env python3
"""Sample an editor process's private pages during marked large-file saves."""

from __future__ import annotations

import argparse
import csv
import pathlib
import re
import sys
import time


MARKER = re.compile(
    r"op=line-window-key-profile save-memory "
    r"stage=(same-path|overwrite) event=(start|complete)"
)
EXPECTED = ("same-path", "overwrite")


def read_memory(pid: int) -> tuple[int, int, int, int] | None:
    root = pathlib.Path(f"/proc/{pid}")
    try:
        rollup = (root / "smaps_rollup").read_text()
        status = (root / "status").read_text()
    except (FileNotFoundError, PermissionError, ProcessLookupError):
        return None

    fields: dict[str, int] = {}
    for line in rollup.splitlines():
        name, separator, rest = line.partition(":")
        if separator and name in {
            "Rss", "Pss", "Private_Clean", "Private_Dirty"
        }:
            try:
                fields[name] = int(rest.strip().split()[0])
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
    if len(fields) != 4 or high_water is None:
        return None
    private = fields["Private_Clean"] + fields["Private_Dirty"]
    return fields["Rss"], fields["Pss"], private, high_water


def write_process_samples(
    output_path: pathlib.Path,
    interval_ms: float,
    samples: list[tuple[int, int, int, int, int]],
) -> pathlib.Path:
    output_path.parent.mkdir(parents=True, exist_ok=True)
    with output_path.open("w", newline="") as output:
        writer = csv.writer(output, delimiter="\t", lineterminator="\n")
        writer.writerow(
            ("monotonic_ns", "elapsed_ms", "rss_kib", "pss_kib", "private_kib", "vmhwm_kib")
        )
        first_sample_ns = samples[0][0]
        for now_ns, rss, pss, private, high_water in samples:
            writer.writerow(
                (
                    now_ns,
                    f"{(now_ns - first_sample_ns) / 1_000_000:.3f}",
                    rss,
                    pss,
                    private,
                    high_water,
                )
            )

    summary_path = output_path.with_name(output_path.stem + ".summary.tsv")
    peaks = [max(sample[index] for sample in samples) for index in range(1, 5)]
    with summary_path.open("w", newline="") as output:
        writer = csv.writer(output, delimiter="\t", lineterminator="\n")
        writer.writerow(
            (
                "samples", "interval_ms", "duration_ms", "rss_peak_kib",
                "pss_peak_kib", "private_peak_kib", "vmhwm_peak_kib",
            )
        )
        writer.writerow(
            (
                len(samples), interval_ms,
                f"{(samples[-1][0] - samples[0][0]) / 1_000_000:.3f}",
                *peaks,
            )
        )
    return summary_path


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pid", type=int)
    parser.add_argument("log", type=pathlib.Path)
    parser.add_argument("output", type=pathlib.Path)
    parser.add_argument(
        "--process-output",
        type=pathlib.Path,
        help="also write the process-wide periodic memory sample stream",
    )
    parser.add_argument("--interval-ms", type=float, default=25.0)
    args = parser.parse_args()
    if args.pid <= 0 or args.interval_ms <= 0:
        parser.error("PID and sampling interval must be positive")

    phases: dict[str, dict[str, int | None]] = {}
    pending_line = ""
    last_memory: tuple[int, int, int, int] | None = None
    process_samples: list[tuple[int, int, int, int, int]] = []
    try:
        with args.log.open("r", encoding="utf-8", errors="replace") as log:
            while True:
                line = pending_line or log.readline()
                pending_line = ""
                while line:
                    match = MARKER.search(line)
                    if match:
                        stage, event = match.groups()
                        memory = read_memory(args.pid)
                        if memory is None:
                            memory = last_memory
                        if memory is None:
                            raise RuntimeError(
                                f"cannot read memory for editor PID {args.pid}"
                            )
                        last_memory = memory
                        rss, pss, private, high_water = memory
                        if args.process_output is not None:
                            process_samples.append(
                                (time.monotonic_ns(), rss, pss, private, high_water)
                            )
                        if event == "start":
                            if stage in phases:
                                raise RuntimeError(f"duplicate start marker: {stage}")
                            phases[stage] = {
                                "samples": 1,
                                "private_start": private,
                                "private_peak": private,
                                "private_end": None,
                                "hwm_start": high_water,
                                "hwm_peak": high_water,
                                "hwm_end": None,
                            }
                        else:
                            state = phases.get(stage)
                            if state is None or state["private_end"] is not None:
                                raise RuntimeError(f"unexpected completion marker: {stage}")
                            state["samples"] = int(state["samples"]) + 1
                            state["private_peak"] = max(
                                int(state["private_peak"]), private
                            )
                            state["private_end"] = private
                            state["hwm_peak"] = max(int(state["hwm_peak"]), high_water)
                            state["hwm_end"] = high_water
                    line = log.readline()

                memory = read_memory(args.pid)
                if memory is None:
                    if all(
                        stage in phases and phases[stage]["private_end"] is not None
                        for stage in EXPECTED
                    ):
                        break
                    if not pathlib.Path(f"/proc/{args.pid}").exists():
                        # Give the log one final chance to expose buffered markers.
                        time.sleep(args.interval_ms / 1000)
                        pending_line = log.readline()
                        if not pending_line:
                            break
                        continue
                else:
                    rss, pss, private, high_water = memory
                    last_memory = memory
                    if args.process_output is not None:
                        process_samples.append(
                            (time.monotonic_ns(), rss, pss, private, high_water)
                        )
                    for state in phases.values():
                        if state["private_end"] is None:
                            state["samples"] = int(state["samples"]) + 1
                            state["private_peak"] = max(
                                int(state["private_peak"]), private
                            )
                            state["hwm_peak"] = max(
                                int(state["hwm_peak"]), high_water
                            )
                time.sleep(args.interval_ms / 1000)
    except (OSError, RuntimeError) as error:
        print(f"save memory sampler: {error}", file=sys.stderr)
        return 1

    if args.process_output is not None:
        if not process_samples:
            print("save memory sampler: no process-wide samples collected", file=sys.stderr)
            return 1
        summary_path = write_process_samples(
            args.process_output, args.interval_ms, process_samples
        )
        print(
            f"process_memory_samples={len(process_samples)} "
            f"summary={summary_path}"
        )

    missing = [
        stage for stage in EXPECTED
        if stage not in phases or phases[stage]["private_end"] is None
    ]
    if missing:
        print(
            "save memory sampler: missing completed phase(s): "
            + ", ".join(missing),
            file=sys.stderr,
        )
        return 1

    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w", newline="") as output:
        writer = csv.writer(output, delimiter="\t", lineterminator="\n")
        writer.writerow(
            (
                "stage", "samples", "interval_ms", "private_start_kib",
                "private_peak_kib", "private_end_kib", "private_peak_delta_kib",
                "vmhwm_start_kib", "vmhwm_peak_kib", "vmhwm_end_kib",
            )
        )
        for stage in EXPECTED:
            state = phases[stage]
            private_start = int(state["private_start"])
            private_peak = int(state["private_peak"])
            writer.writerow(
                (
                    stage,
                    state["samples"],
                    args.interval_ms,
                    private_start,
                    private_peak,
                    state["private_end"],
                    max(0, private_peak - private_start),
                    state["hwm_start"],
                    state["hwm_peak"],
                    state["hwm_end"],
                )
            )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
