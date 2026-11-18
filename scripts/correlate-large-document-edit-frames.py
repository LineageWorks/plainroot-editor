#!/usr/bin/env python3
"""Match successful single-line edits to compositor presentation feedback."""

import argparse
import bisect
import collections
import math
import re


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=argparse.FileType("r"))
    parser.add_argument("expected_edits", type=int)
    args = parser.parse_args()

    layouts = collections.defaultdict(set)
    queued = {}
    submitted = collections.defaultdict(list)
    presented = {}
    verified = {}
    confirmed = {}

    for line in args.log:
        if match := re.search(
            r"layout-fingerprint target=1 revision=(\d+) bytes=(\d+) fingerprint=(\w+)",
            line,
        ):
            layouts[int(match[1])].add((int(match[2]), match[3]))
        elif match := re.search(
            r"event=job-queued steady_ns=(\d+) target=1 sequence=(\d+) "
            r"presentation_sequence=(\d+) .*command_revision=(\d+)",
            line,
        ):
            queued[int(match[2])] = (int(match[1]), int(match[3]), int(match[4]))
        elif match := re.search(
            r"event=render-complete steady_ns=(\d+) target=1 sequence=(\d+) "
            r"presentation_sequence=(\d+) .*\bpresented=1 .*\bcommand_revision=(\d+)",
            line,
        ):
            job = queued.get(int(match[2]))
            if job is not None and job[1:] == (int(match[3]), int(match[4])):
                submitted[int(match[3])].append(job)
        elif match := re.search(
            r"event=presentation-received .*target=1 frame_sequence=(\d+) "
            r"outcome=1 clock_id=1 timestamp=(\d+):(\d+)\.(\d{9})",
            line,
        ):
            seconds = (int(match[2]) << 32) | int(match[3])
            presented[int(match[1])] = seconds * 1_000_000_000 + int(match[4])
        elif match := re.search(
            r"op=interaction-edit-fingerprint sample=(\d+) bytes=(\d+) fingerprint=(\w+)",
            line,
        ):
            verified[int(match[1])] = (int(match[2]), match[3])
        elif match := re.search(
            r"op=interaction-presented sample=(\d+) kind=edit "
            r"latency_ms=([\d.]+) frame_sequence=(\d+)",
            line,
        ):
            confirmed[int(match[1])] = (float(match[2]), int(match[3]))

    frames = sorted(
        (timestamp, frame, jobs[0])
        for frame, timestamp in presented.items()
        if len(jobs := submitted[frame]) == 1
    )
    samples = []
    print("action\tverified_text_frame\tverified_text_ms\tconfirmation_frame\tconfirmation_ms")
    for action, (confirmation_ms, confirmation_frame) in sorted(confirmed.items()):
        end = presented.get(confirmation_frame)
        if end is None or action not in verified:
            continue
        # The original trace stores the duration rounded to microseconds.
        begin = end - round(confirmation_ms * 1_000_000)
        for timestamp, frame, (job_start, _, revision) in frames[
            bisect.bisect_left(frames, (begin,)):bisect.bisect_right(frames, (end + 1,))
        ]:
            if job_start >= begin and verified[action] in layouts[revision]:
                elapsed = (timestamp - begin) / 1_000_000
                samples.append(elapsed)
                print(f"{action}\t{frame}\t{elapsed:.3f}\t"
                      f"{confirmation_frame}\t{confirmation_ms:.3f}")
                break

    expected = set(range(2, 2 * args.expected_edits + 1, 2))
    if set(confirmed) != expected or len(samples) != args.expected_edits:
        print(f"# result=incomplete matched={len(samples)}/{args.expected_edits}")
        return 1
    if not samples:
        print("# result=incomplete matched=0/0")
        return 1
    samples.sort()
    p95 = samples[math.ceil(0.95 * len(samples)) - 1]
    p99 = samples[math.ceil(0.99 * len(samples)) - 1]
    result = "within-target" if p95 <= 50 and p99 <= 66.7 else "failed"
    print(f"# result={result} matched={len(samples)}/{args.expected_edits} "
          f"p95_ms={p95:.3f} p99_ms={p99:.3f}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
