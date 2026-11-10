#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Ensure Kconfig fixtures build host-native tools on the test host."""
import os
from pathlib import Path
import platform
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parent.parent
RUNNER = ROOT / "utils/test-kconfig.py"


def machine(path):
	result = subprocess.run(["file", "-b", str(path)], check=True,
		text=True, capture_output=True)
	for name in ("ARM aarch64", "x86-64"):
		if name in result.stdout:
			return name
	return result.stdout.split(",", 1)[0]


class HostToolTest(unittest.TestCase):
	def test_staged_tool_is_not_used(self):
		self.assertIn("host_tools", RUNNER.read_text())
		self.assertIn("kconfig-host", RUNNER.read_text())

	def test_host_tools_match_this_host(self):
		with tempfile.TemporaryDirectory(prefix="kconfig-host-test.") as tmp:
			output = Path(tmp)
			staged = output / "scripts/kconfig/conf"
			staged.parent.mkdir(parents=True)
			staged.write_bytes(b"ELF")
			cached = output / "kconfig-host/scripts/kconfig"
			cached.mkdir(parents=True)
			for name in ("conf", "mconf"):
				tool = cached / name
				tool.write_bytes(b"foreign host executable")
				tool.chmod(0o755)
			(output / "kconfig-host/.host-machine").write_text("foreign\n")
			run = subprocess.run(["python3", str(RUNNER)],
				env=dict(os.environ, O=str(output)),
				text=True, capture_output=True)
			self.assertEqual(run.returncode, 0, run.stderr)
			conf = output / "kconfig-host/scripts/kconfig/conf"
			mconf = output / "kconfig-host/scripts/kconfig/mconf"
			self.assertTrue(conf.is_file())
			self.assertTrue(mconf.is_file())
			expected = {"x86_64": "x86-64", "aarch64": "ARM aarch64"}.get(
				platform.machine())
			if expected:
				self.assertEqual(machine(conf), expected)
				self.assertEqual(machine(mconf), expected)


if __name__ == "__main__":
	unittest.main()
