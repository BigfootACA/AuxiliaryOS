#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Capture the application chooser on a QEMU desktop."""

import argparse
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import time
from test_wait import Wait
from PIL import Image, ImageChops

spec = spec_from_file_location(
	"desktop", Path(__file__).with_name("test-busmgr-desktop.py"))
desktop = module_from_spec(spec)
spec.loader.exec_module(desktop)
def central_image(guest, name):
	with Image.open(guest.screenshot(name)) as screen:
		w, h = screen.size
		return screen.convert("RGB").crop((w // 4, h // 4, 3 * w // 4, 3 * h // 4))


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
		before = central_image(guest, "before-open-with")
		guest.command("open --choose /tmp/open-with.txt >/tmp/open-with.log 2>&1 & chooser_pid=$!")
		for _ in Wait("Open with dialog is presented").poll(guest.wait_diagnostics):
			guest.command('kill -0 "$chooser_pid"')
			if ImageChops.difference(before, central_image(guest, "open-with")).getbbox():
				break
			time.sleep(0.1)
		guest.control("send-key", {"keys": [{"type": "qcode", "data": "esc"}]})
		for _ in Wait("Open with dialog closes after Escape").poll(guest.wait_diagnostics):
			result = guest.command('if kill -0 "$chooser_pid" 2>/dev/null; then echo CHOOSER_ACTIVE; fi')
			if not any(line == "CHOOSER_ACTIVE" for line in result.splitlines()):
				break
			time.sleep(0.1)
		assert not ImageChops.difference(before, central_image(guest, "open-with-dismissed")).getbbox()
		print("PASS: Open with was presented and Escape dismissed the chooser", flush=True)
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
