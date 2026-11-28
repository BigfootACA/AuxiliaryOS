#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check the local commit format contract for a supplied revision range."""

from __future__ import annotations

import argparse
import subprocess
import sys


def main() -> int:
	parser = argparse.ArgumentParser()
	parser.add_argument("--range", required=True, dest="revision_range")
	args = parser.parse_args()
	try:
		commits = subprocess.check_output(
			["git", "rev-list", "--reverse", args.revision_range], text=True,
		).splitlines()
	except subprocess.CalledProcessError as error:
		print(f"commit-format: cannot enumerate range: {error}", file=sys.stderr)
		return 2
	for commit in commits:
		body = subprocess.check_output(
			["git", "show", "-s", "--format=%B", commit], text=True,
		).rstrip("\n")
		lines = body.splitlines()
		if not 3 <= len(lines) <= 8:
			print(f"commit-format: {commit}: {len(lines)} lines", file=sys.stderr)
			return 1
		blank_lines = [index for index, line in enumerate(lines) if not line]
		if not blank_lines:
			print(f"commit-format: {commit}: missing body separator", file=sys.stderr)
			return 1
		trailer_start = blank_lines[-1] + 1
		trailers = lines[trailer_start:]
		if trailer_start == len(lines) or any(":" not in line for line in trailers):
			print(f"commit-format: {commit}: malformed trailer block", file=sys.stderr)
			return 1
		if any(len(line) > 80 for line in lines):
			print(f"commit-format: {commit}: line exceeds 80 columns", file=sys.stderr)
			return 1
	print(f"commit-format: {len(commits)} commits passed")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())
