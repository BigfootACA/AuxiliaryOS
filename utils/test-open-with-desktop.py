#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Capture the application chooser on a QEMU desktop."""

import argparse
from importlib.util import module_from_spec, spec_from_file_location
import json
from pathlib import Path
import time

spec = spec_from_file_location(
	"desktop", Path(__file__).with_name("test-busmgr-desktop.py"))
desktop = module_from_spec(spec)
spec.loader.exec_module(desktop)
WM = "/desktop/wm/0"


def wait_dialog(guest):
	deadline = time.monotonic() + 20
	last = None
	while time.monotonic() < deadline:
		try:
			last = guest.call(WM, "List", {"system": True})
		except json.JSONDecodeError:
			time.sleep(0.1)
			continue
		except RuntimeError as error:
			if "TryAgain" not in str(error):
				raise
			time.sleep(0.1)
			continue
		opened = [window for window in last if window["title"] == "Open with"]
		if len(opened) >= 2:
			modal=max(opened,key=lambda window:window["z"])
			if modal["flags"]&2 and modal["frame"]>=3:return opened
		time.sleep(0.1)
	raise AssertionError(last)


def run(build, output):
	output.mkdir(parents=True, exist_ok=True)
	guest = desktop.Desktop(build, output, initrd="test-initramfs.cpio")
	try:
		guest.desktop()
		for program, expected in (
			("app-launcher-selftest", "Application launcher selftest: all checks passed"),
			("desktop-shell-selftest", "desktop-shell selftest: all checks passed"),
		):
			result = guest.command(program)
			if expected not in result:
				raise AssertionError(result)
			print(f"PASS: {program}", flush=True)
		guest.command("printf 'sample text\\n' >/tmp/open-with.txt")
		guest.command("open --choose /tmp/open-with.txt >/tmp/open-with.log 2>&1 &")
		try:
			windows = wait_dialog(guest)
		except AssertionError:
			print(guest.command("cat /tmp/open-with.log 2>&1 || true"), flush=True)
			raise
		path = guest.screenshot("open-with")
		print(f"PASS: focused Open with dialog captured at {path}", flush=True)
		guest.call(WM, "InjectKey", {"code": 1, "pressed": True})
		guest.call(WM, "InjectKey", {"code": 1, "pressed": False})
		closed = False
		for _ in range(100):
			try:
				windows = guest.call(WM, "List", {"system": True})
			except json.JSONDecodeError:
				time.sleep(0.1)
				continue
			if not any(window["title"] == "Open with" for window in windows):
				closed = True
				break
			time.sleep(0.1)
		if not closed:
			raise AssertionError("Open with stayed open after Escape")
	finally:
		guest.close()


def main():
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("--build", required=True)
	parser.add_argument("--output", required=True)
	args = parser.parse_args()
	run(Path(args.build).resolve(), Path(args.output).resolve())


if __name__ == "__main__":
	main()
