#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check the local commit format contract for a supplied revision range.

A message is a title, an optional blank line and body, a blank line, and a
trailer block.  Title, blank line and body together are at most 6 lines of
at most 80 columns; the trailer block is not counted.  The body may end with
a "Tested on: <board>" line.  Trailers are one "Key: value" line each, in
this order:

  Fixes: <sha> ("<title>")                  optional, never wrapped
  Originally-by: ...                        optional
  Reported-by: ...                          optional
  Bisected-by: ...                          optional
  Suggested-by: ...                         optional
  Signed-off-by: <original author>          optional, for ported commits
  Signed-off-by: AuxiliaryOS Developers <auxiliaryos@classfun.cn>
  Signed-off-by: BigfootACA <bigfoot@classfun.cn>
  Co-Authored-By: BigfootACA <bigfoot@classfun.cn>
  Co-Authored-By: <model> <noreply@...>     one or more
  Reported-by: ...                          optional, as main lands it
  Reviewed-by: ...                          optional
  Tested-by: ...                            optional
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys

MAX_HEAD_LINES = 6
MAX_COLUMNS = 80
SOB_AUXOS = "Signed-off-by: AuxiliaryOS Developers <auxiliaryos@classfun.cn>"
SOB_BIGFOOT = "Signed-off-by: BigfootACA <bigfoot@classfun.cn>"
CAB_BIGFOOT = "Co-Authored-By: BigfootACA <bigfoot@classfun.cn>"
TRAILER = re.compile(r"[A-Za-z][A-Za-z0-9-]*: \S")
FIXES = re.compile(r'Fixes: [0-9a-f]{7,40} \(".+"\)')
SOB_PERSON = re.compile(r"Signed-off-by: [^<>]*\S <[^<>@\s]+@[^<>\s]+>")
CAB_MODEL = re.compile(r"Co-Authored-By: [^<>]*\S <noreply@[^<>\s]+>")


def check_trailers(trailers: list[str]) -> str | None:
	"""Return an error for a trailer block out of the standard order."""
	index = 0

	def found() -> str:
		if index < len(trailers):
			return f"'{trailers[index]}'"
		return "end of message"

	def take(predicate) -> int:
		nonlocal index
		start = index
		while index < len(trailers) and predicate(trailers[index]):
			index += 1
		return index - start

	for line in trailers:
		if line.startswith("Fixes:") and not FIXES.fullmatch(line):
			return (f"Fixes: must be one unwrapped line "
				f"'Fixes: <sha> (\"<title>\")', found '{line}'")
	for key in ("Fixes", "Originally-by", "Reported-by", "Bisected-by",
		"Suggested-by"):
		take(lambda line: line.startswith(key + ": "))
	take(lambda line: SOB_PERSON.fullmatch(line) is not None
		and line not in (SOB_AUXOS, SOB_BIGFOOT))
	for line in (SOB_AUXOS, SOB_BIGFOOT, CAB_BIGFOOT):
		if index >= len(trailers) or trailers[index] != line:
			return f"trailer {index + 1}: expected '{line}', found {found()}"
		index += 1
	if not take(lambda line: CAB_MODEL.fullmatch(line) is not None):
		return (f"trailer {index + 1}: expected 'Co-Authored-By: <model> "
			f"<noreply@...>', found {found()}")
	take(lambda line: line.startswith("Reported-by: "))
	take(lambda line: line.startswith("Reviewed-by: "))
	take(lambda line: line.startswith("Tested-by: "))
	if index < len(trailers):
		return f"trailer {index + 1}: unexpected {found()} (order or key)"
	return None


def check_message(message: str) -> str | None:
	"""Return an error description, or None for a conforming message."""
	lines = message.rstrip("\n").splitlines()
	blank_lines = [index for index, line in enumerate(lines) if not line.strip()]
	if not blank_lines:
		return "missing blank line before the trailer block"
	trailers = lines[blank_lines[-1] + 1:]
	head = lines[:blank_lines[-1]]
	while head and not head[-1].strip():
		head.pop()
	if not head:
		return "missing title"
	if not trailers:
		return "missing trailer block"
	malformed = [line for line in trailers if not TRAILER.match(line)]
	if malformed:
		if any(line.startswith("Fixes:") for line in trailers):
			return f"Fixes: must not be wrapped, stray line '{malformed[0]}'"
		return f"trailer block has a non 'Key: value' line '{malformed[0]}'"
	if len(head) > 1 and head[1].strip():
		return "missing blank line after the title"
	if len(head) > MAX_HEAD_LINES:
		return (f"title, blank line and body are {len(head)} lines, "
			f"limit {MAX_HEAD_LINES}")
	for number, line in enumerate(head, 1):
		if line.startswith("Fixes:"):
			return f"line {number}: Fixes: belongs in the trailer block"
		if len(line) > MAX_COLUMNS:
			return (f"line {number} is {len(line)} columns, "
				f"limit {MAX_COLUMNS}: '{line}'")
	for line in trailers:
		if len(line) > MAX_COLUMNS and not line.startswith("Fixes: "):
			return (f"trailer is {len(line)} columns, "
				f"limit {MAX_COLUMNS}: '{line}'")
	return check_trailers(trailers)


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
		message = subprocess.check_output(
			["git", "show", "-s", "--format=%B", commit], text=True,
		)
		error = check_message(message)
		if error:
			print(f"commit-format: {commit}: {error}", file=sys.stderr)
			return 1
	print(f"commit-format: {len(commits)} commits passed")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())
