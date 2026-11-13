#!/usr/bin/env python3
"""Validate guest wall clock against an independent request-time host sample."""

import argparse
import sys


MAX_CLOCK_SKEW_SECONDS = 600


def clock_skew_seconds(guest_epoch: int, host_epoch: int) -> int:
    return guest_epoch - host_epoch


def clock_skew_within_limit(guest_epoch: int, host_epoch: int) -> bool:
    delta = clock_skew_seconds(guest_epoch, host_epoch)
    return -MAX_CLOCK_SKEW_SECONDS <= delta <= MAX_CLOCK_SKEW_SECONDS


def validate_clock_report(
    guest_epoch: int,
    records_path: str,
) -> int:
    try:
        with open(records_path, encoding="ascii") as records:
            entries = [line.strip() for line in records if line.strip()]
    except OSError as error:
        raise ValueError(f"cannot read host request records: {error}") from error
    if len(entries) != 1:
        raise ValueError("expected one host request sample for this guest run")
    try:
        recorded_host_epoch = int(entries[0])
    except ValueError as error:
        raise ValueError("malformed host request sample") from error
    delta = clock_skew_seconds(guest_epoch, recorded_host_epoch)
    if not -MAX_CLOCK_SKEW_SECONDS <= delta <= MAX_CLOCK_SKEW_SECONDS:
        raise ValueError("guest clock is outside the ten-minute host window")
    return delta


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("guest_epoch", type=int)
    parser.add_argument("records_path")
    args = parser.parse_args()
    try:
        delta = validate_clock_report(
            args.guest_epoch,
            args.records_path,
        )
    except ValueError as error:
        print(f"network clock check: {error}", file=sys.stderr)
        return 1
    print(delta)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
