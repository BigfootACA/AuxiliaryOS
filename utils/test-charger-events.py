#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Boot one charger fixture and check the machine's reset or poweroff event."""

import json
from pathlib import Path
import re
import subprocess
import sys


def verify(event, serial, events):
    restart = event in ("key", "key-normal", "alarm")
    reason = "guest-reset" if restart else "guest-shutdown"
    causes = [m["data"]["reason"] for m in events if m.get("event") == "SHUTDOWN"]
    if causes != [reason]:
        raise ValueError(f"{event}: expected {reason}, got {causes}")
    if "PANIC:" in serial or "init: starting" in serial or "FAIL:" in serial:
        raise ValueError(f"{event}: unexpected guest failure or normal init")

    def timestamp(marker):
        match = re.search(r"^\[\s*([0-9.]+)\][^\n]*" + re.escape(marker),
                          serial, flags=re.MULTILINE)
        if not match:
            raise ValueError(f"{event}: missing {marker}")
        return float(match[1])

    ready = timestamp("charger target started")
    start = timestamp(f"charger fixture injecting {event}")
    if event.startswith("key"):
        start = timestamp("charger fixture long press")
    elif event in ("unplug", "battery"):
        start = timestamp("charger fixture supply changed")
    elif event == "thermal":
        timestamp("reached critical temperature")
    try:
        end = timestamp("Rebooting" if restart else "Powering off")
    except ValueError:
        if event != "key-normal":
            raise
        end = timestamp("charger restart notifier received zero priority and null data")
    minimum = {"unplug": 3, "key": 2, "key-normal": 2, "alarm": 0.9}.get(event, 0)
    if end < ready or not minimum <= end - start < 10:
        raise ValueError(f"{event}: transition after {end-start:.3f}s")
    if restart:
        timestamp("charger restart notifier received zero priority and null data")
        spare = "0xd" if event == "key-normal" else "0x2f"
        actual = re.findall(r"charger fixture PON spare=(0x[0-9a-f]+)", serial)
        if actual != [spare]:
            raise ValueError(f"{event}: expected PON spare {spare}, got {actual}")
    print(f"PASS {event} {reason} after {end-start:.3f}s", flush=True)


def main():
    event, prefix, *command = sys.argv[1:]
    serial = Path(prefix + ".log")
    qmp = Path(prefix + ".qmp")
    with qmp.open("w") as output, open(prefix + ".stderr", "w") as err:
        with subprocess.Popen(command + ["-S", "-qmp", "stdio", "-serial", f"file:{serial}"],
                              stdin=subprocess.PIPE, stdout=output, stderr=err) as guest:
            try:
                guest.stdin.write(b'{"execute":"qmp_capabilities"}\n{"execute":"cont"}\n')
                guest.stdin.flush()
                if guest.wait(timeout=60):
                    raise RuntimeError(f"{event}: QEMU failed")
            finally:
                if guest.poll() is None:
                    guest.kill()
    verify(event, serial.read_text(errors="replace"),
           [json.loads(line) for line in qmp.read_text().splitlines()])


if __name__ == "__main__":
    main()
