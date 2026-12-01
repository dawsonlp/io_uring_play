"""Run warmed, serial, order-rotated Phase 7 comparisons and emit raw CSV."""
import argparse
import csv
import subprocess
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("--rounds", type=int, default=2048)
    parser.add_argument("--repetitions", type=int, default=8)
    args = parser.parse_args()
    if not 8 <= args.rounds <= 100000 or args.repetitions < 1:
        parser.error("rounds must be 8..100000 and repetitions must be positive")
    cases = [(engine, profile) for profile in ("paired", "uneven")
             for engine in ("direct", "cpp23", "sender", "batched")]

    def run(case, rounds):
        engine, profile = case
        exe = "evaluation_cpp23" if engine == "cpp23" else "evaluation_cpp26"
        result = subprocess.run([args.build.resolve() / exe, engine, profile, str(rounds)],
                                stdout=subprocess.PIPE, text=True, timeout=120)
        if result.returncode == 77:
            sys.exit(77)
        result.check_returncode()
        row, = csv.reader(result.stdout.splitlines())
        if len(row) != 9 or row[:3] != [engine, profile, str(rounds)]:
            raise ValueError(f"unexpected measurement: {row!r}")
        return row

    for case in cases:
        run(case, 64)
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(["trial", "engine", "profile", "rounds", "round_p50_us", "round_p95_us",
                     "payload_mib_s", "owner_cpu_us_per_frame", "scalar_new", "nonempty_submits"])
    for trial in range(args.repetitions):
        offset = trial % len(cases)
        for case in cases[offset:] + cases[:offset]:
            writer.writerow([trial + 1, *run(case, args.rounds)])
            sys.stdout.flush()


if __name__ == "__main__":
    main()
