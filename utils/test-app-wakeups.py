#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Count how often each built-in application wakes while its window shows nothing new."""

import argparse
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import re
import shutil
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
spec = spec_from_file_location("settings", Path(__file__).with_name("test-settings-desktop.py"))
settings = module_from_spec(spec)
spec.loader.exec_module(settings)

WINDOW = 10
# A quiet page may still answer a late event or two; a 1 Hz loop wakes ten times.
QUIET = 3
# (name, home page label, allowed wakeups); the date page draws its seconds.
PAGES = [
    ("home", None, QUIET),
    ("wifi", "Wi-Fi", QUIET),
    ("bluetooth", "Bluetooth", QUIET),
    ("usb", "USB Gadget", QUIET),
    ("notifications", "Notifications", QUIET),
    ("performance", "Performance", QUIET),
    ("logging", "Logging", QUIET),
    ("boot", "Boot entries", QUIET),
    ("firmware", "Firmware", QUIET),
    # Nothing announces the lock state, the page asks for it while shown.
    ("security", "Security", 50),
    ("storage", "Storage", QUIET),
    ("datetime", "Date & time", 80),
]
# The system monitor samples live readings every second while shown: each sample
# costs its own reads, so it is judged paused and at a slower interval.
APPS = [
    ("busmgr", QUIET),
    ("confmgr", QUIET),
    ("file-manager", QUIET),
    ("calendar", QUIET),
    ("terminal", QUIET),
    ("uefi-dxe-load", QUIET),
    ("text-editor", QUIET),
    ("log-viewer", QUIET),
    ("system-monitor -p", QUIET),
    ("system-monitor -i 5000", 1500),
]


def measure(guest, pid):
    # Builtins only: a program started here is news on the bus, which wakes whoever watches it.
    script = (
        "while read line; do case \"$line\" in AuxCtxSwitches:*) echo COUNT \"${line##*[!0-9]}\";; "
        f"esac; done </proc/{pid}/status"
    )

    def count():
        output = guest.command(script)
        found = re.search(r"(?m)^COUNT (\d+)", output)
        # A count of nothing is not the count of a program that has drawn a page.
        if not found or not int(found[1]):
            raise RuntimeError(f"no count for pid {pid}: {output!r}")
        return int(found[1])

    # Past the listing Bus Manager owes ten seconds after the last name it saw.
    time.sleep(15)
    first = count()
    time.sleep(WINDOW)
    return count() - first


def report(failures, name, wakeups, limit):
    ok = wakeups <= limit
    print(f"{'ok  ' if ok else 'FAIL'} {name}: {wakeups} wakeups in {WINDOW} s (limit {limit})",
          flush=True)
    if not ok:
        failures.append(name)


def run(build, output):
    failures = []
    guest = settings.Guest(build, output, 1024, 768)
    try:
        guest.desktop()
        guest.command("esysctl stop bootmgrd")
        guest.start_mock_owner()
        guest.start_settings(False)
        guest.accessibility()
        guest.stop_settings()
        for name, label, limit in PAGES:
            try:
                if label:
                    guest.settings(label)
                else:
                    guest.start_settings()
                report(failures, f"settings {name}", measure(guest, guest.settings_pid), limit)
            except (RuntimeError, TimeoutError, AssertionError) as error:
                print(f"FAIL settings {name}: {str(error)[:300]}", flush=True)
                failures.append(name)
            if guest.settings_pid:
                guest.stop_settings()
        # Behind another window the page has nobody to ask for.
        try:
            guest.settings("Security")
            behind = guest.settings_pid
            started = guest.command("calendar >/behind.log 2>&1 &")
            report(failures, "settings security behind", measure(guest, behind), QUIET)
            over = re.search(r"\[\d+\]\s+(\d+)", started)[1]
            guest.command(f"kill -TERM {over}; sleep 2; true")
            guest.stop_settings()
        except (RuntimeError, TimeoutError, AssertionError) as error:
            print(f"FAIL settings security behind: {str(error)[:300]}", flush=True)
            failures.append("settings security behind")
        for index, (name, limit) in enumerate(APPS):
            log = f"/app{index}.log"
            try:
                started = guest.command(f"{name} >{log} 2>&1 &")
                match = re.search(r"\[\d+\]\s+(\d+)", started)
                if not match:
                    raise RuntimeError(f"did not start: {started!r}")
                report(failures, name, measure(guest, match[1]), limit)
                guest.command(f"kill -TERM {match[1]}; sleep 2; true")
                if "EXITED" not in guest.command(f"kill -0 {match[1]} 2>/dev/null || echo EXIT\"\"ED"):
                    print(f"FAIL {name}: still running after SIGTERM", flush=True)
                    failures.append(name)
                    guest.command(f"kill -KILL {match[1]}; true")
            except (RuntimeError, TimeoutError) as error:
                print(f"FAIL {name}: {str(error)[:300]}", flush=True)
                print(guest.command(f"cat {log}; true")[-1500:], flush=True)
                failures.append(name)
    finally:
        guest.close()
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    output = args.output.resolve()
    if output.exists():
        shutil.rmtree(output)
    (output / "guest").mkdir(parents=True)
    failures =run(args.build.resolve(), output / "guest")
    print(f"app wakeups: {len(failures)} failures: {' '.join(failures)}", flush=True)
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
