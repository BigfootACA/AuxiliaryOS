#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Tests for test-commit-format.py on main history and synthetic commits."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOPDIR = Path(__file__).resolve().parent.parent
CHECKER = Path(os.environ.get(
	"COMMIT_FORMAT_CHECKER", TOPDIR / "utils" / "test-commit-format.py"))
# 24908c8902 has a 5-line head and a 7-line trailer block; 0045965f71 has
# a title and trailers only.  3e8fed9d0c ends its body with "Tested on:" and
# its trailers with Tested-by.  3a5125a1a5 has a 10-digit Fixes and
# Reported-by lines before the SOBs.
MAIN_RANGES = ("e9bd170dba~3..e9bd170dba", "3e8fed9d0c^..3e8fed9d0c",
	"3a5125a1a5^..3a5125a1a5")
STANDARD = """\
Signed-off-by: AuxiliaryOS Developers <auxiliaryos@classfun.cn>
Signed-off-by: BigfootACA <bigfoot@classfun.cn>
Co-Authored-By: BigfootACA <bigfoot@classfun.cn>
Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>
"""
REPORTER = "DeepSeek V4 Flash <noreply@deepseek.com>"
BEFORE_SOB = ("Originally-by", "Reported-by", "Bisected-by", "Suggested-by")
FIXES = ('Fixes: 0123456789ab ("mm: a title long enough that this Fixes '
	'trailer runs past eighty columns")')


def run_checker(cwd, revision_range):
	return subprocess.run(
		[sys.executable, str(CHECKER), "--range", revision_range],
		cwd=cwd, capture_output=True, text=True, check=False)


class MainHistory(unittest.TestCase):
	def test_real_main_commits_pass(self):
		for revision_range in MAIN_RANGES:
			with self.subTest(revision_range):
				probe = subprocess.run(
					["git", "rev-list", revision_range],
					cwd=TOPDIR, capture_output=True, check=False)
				if probe.returncode:
					self.skipTest("main history is not in this repository")
				result = run_checker(TOPDIR, revision_range)
				self.assertEqual(result.returncode, 0, result.stderr)
				count = len(probe.stdout.split())
				self.assertIn(f"{count} commits passed", result.stdout)


class Synthetic(unittest.TestCase):
	@classmethod
	def setUpClass(cls):
		cls.temporary = tempfile.TemporaryDirectory(prefix="commit-format.")
		cls.repo = cls.temporary.name
		cls.env = dict(os.environ, GIT_CONFIG_NOSYSTEM="1",
			GIT_CONFIG_GLOBAL=os.devnull,
			GIT_AUTHOR_NAME="AuxiliaryOS Developers",
			GIT_AUTHOR_EMAIL="auxiliaryos@classfun.cn",
			GIT_COMMITTER_NAME="BigfootACA",
			GIT_COMMITTER_EMAIL="bigfoot@classfun.cn")
		subprocess.run(["git", "init", "-q", cls.repo], env=cls.env, check=True)
		cls.commit("root")

	@classmethod
	def tearDownClass(cls):
		cls.temporary.cleanup()

	@classmethod
	def commit(cls, message):
		subprocess.run(
			["git", "commit", "-q", "--allow-empty", "--cleanup=verbatim",
			 "-F", "-"], input=message, text=True, cwd=cls.repo,
			env=cls.env, check=True)

	def check(self, message):
		self.commit(message)
		return run_checker(self.repo, "HEAD^..HEAD")

	def assert_passes(self, message):
		result = self.check(message)
		self.assertEqual(result.returncode, 0, result.stderr)

	def assert_fails(self, message, reason):
		result = self.check(message)
		self.assertEqual(result.returncode, 1, result.stdout)
		self.assertIn(reason, result.stderr)

	def test_title_only(self):
		self.assert_passes("efi: tests: cover a protocol\n\n" + STANDARD)

	def test_six_line_head(self):
		body = "".join(f"Body line {n}.\n" for n in range(4))
		self.assert_passes("mm: six lines\n\n" + body + "\n" + STANDARD)

	def test_tested_on_body_line(self):
		self.assert_passes(
			"spmi: report status\n\nRetain the status.\nKeep errors.\n\n"
			"Tested on: Example Device\n\n" + STANDARD
			+ f"Reviewed-by: {REPORTER}\nTested-by: {REPORTER}\n")

	def test_full_trailer_block(self):
		self.assert_passes(
			"usb: port a fix\n\n" + FIXES + "\n"
			+ "".join(f"{key}: {REPORTER}\n" for key in BEFORE_SOB) +
			"Signed-off-by: lateautumn233 <lateautumn233@foxmail.com>\n"
			+ STANDARD +
			"Co-Authored-By: GPT-6.1 Sol <noreply@openai.com>\n"
			"Reported-by: Tencent HY4 <noreply@tencent.com>\n"
			"Reviewed-by: GPT-6.2 Sol <noreply@openai.com>\n"
			f"Tested-by: {REPORTER}\n")

	def test_optional_trailer_slots(self):
		for key in BEFORE_SOB:
			with self.subTest(key):
				self.assert_passes(
					f"mm: {key}\n\n{key}: {REPORTER}\n" + STANDARD)
		self.assert_passes(f"mm: tested\n\n{STANDARD}Tested-by: {REPORTER}\n")

	def test_optional_trailer_order(self):
		cases = {
			"after the SOBs": STANDARD.replace(
				"Co-Authored-By: BigfootACA",
				f"Suggested-by: {REPORTER}\nCo-Authored-By: BigfootACA"),
			"after the CABs": STANDARD + f"Bisected-by: {REPORTER}\n",
			"swapped": f"Suggested-by: {REPORTER}\n"
				f"Originally-by: {REPORTER}\n" + STANDARD,
			"Fixes late": f"Suggested-by: {REPORTER}\n{FIXES}\n" + STANDARD,
			"Tested-by first": STANDARD + f"Tested-by: {REPORTER}\n"
				f"Reviewed-by: {REPORTER}\n",
		}
		for name, trailers in cases.items():
			with self.subTest(name):
				self.assert_fails(f"mm: {name}\n\n" + trailers, "trailer ")

	def test_body_seven_lines(self):
		body = "".join(f"Body line {n}.\n" for n in range(5))
		self.assert_fails("mm: seven lines\n\n" + body + "\n" + STANDARD,
			"title, blank line and body are 7 lines, limit 6")

	def test_line_81_columns(self):
		self.assert_fails("mm: wide\n\n" + "x" * 81 + "\n\n" + STANDARD,
			"line 3 is 81 columns, limit 80")

	def test_trailer_order(self):
		lines = STANDARD.splitlines(keepends=True)
		self.assert_fails("mm: order\n\n" + lines[1] + lines[0] + "".join(lines[2:]),
			"trailer 1: expected 'Signed-off-by: AuxiliaryOS Developers")

	def test_missing_bigfoot_coauthor(self):
		self.assert_fails(
			"mm: coauthor\n\n" + STANDARD.replace(
				"Co-Authored-By: BigfootACA <bigfoot@classfun.cn>\n", ""),
			"trailer 3: expected 'Co-Authored-By: BigfootACA")

	def test_missing_model_coauthor(self):
		self.assert_fails(
			"mm: model\n\n" + STANDARD.replace(
				"Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>\n", ""),
			"expected 'Co-Authored-By: <model> <noreply@...>'")

	def test_wrapped_fixes(self):
		head, tail = FIXES.split(" this ")
		self.assert_fails(
			"mm: fixes\n\n" + head + "\n  this " + tail + "\n" + STANDARD,
			"Fixes: must not be wrapped")

	def test_short_fixes(self):
		self.assert_passes(
			'mm: fixes\n\nFixes: 0123456789 ("mm: a title")\n' + STANDARD)

	def test_truncated_fixes(self):
		self.assert_fails(
			"mm: fixes\n\n" + FIXES.split(" this ")[0] + "\n" + STANDARD,
			"Fixes: must be one unwrapped line")

	def test_fixes_in_body(self):
		self.assert_fails("mm: fixes\n\n" + FIXES[:60] + '")\n\n' + STANDARD,
			"Fixes: belongs in the trailer block")

	def test_bad_range(self):
		result = run_checker(self.repo, "no-such-ref")
		self.assertEqual(result.returncode, 2)


if __name__ == "__main__":
	unittest.main()
