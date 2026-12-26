#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check the window manager's Scene contract on a real desktop session."""

import argparse
from importlib.util import module_from_spec, spec_from_file_location
import json
from pathlib import Path
import re
import time

from test_wait import Wait

spec = spec_from_file_location("desktop", Path(__file__).with_name("test-confd-desktop.py"))
desktop = module_from_spec(spec)
spec.loader.exec_module(desktop)


def output_rows(value):
    if not isinstance(value, dict) or not isinstance(value.get("outputs"), list):
        raise AssertionError(f"unexpected output inventory: {value!r}")
    return value["outputs"]


def read(guest, path, name):
    output = guest.command(f"busctl --json get {path} {name}")
    for line in output.splitlines():
        if line.startswith("{"):
            result = json.loads(line)
            if "value" in result:
                return result["value"]
    raise AssertionError(output)


def wait_scene(guest, path, predicate, description):
    for _ in Wait(description, 90).poll(guest.wait_diagnostics):
        scene = read(guest, path, "Scene")
        if predicate(scene):
            return scene
        time.sleep(0.05)


def check_principal(guest, output):
    ids = re.search(r"splitwin IPC selftest: all checks passed; app uid=(\d+) gid=(\d+)", output)
    assert ids, output
    uid, gid = ids.groups()
    assert int(uid) > 0 and int(gid) > 0, output
    users = [row.split(":") for row in guest.command("cat /etc/passwd").splitlines() if row.count(":") == 6]
    groups = [row.split(":") for row in guest.command("cat /etc/group").splitlines() if row.count(":") == 3]
    assert [(row[0], row[3]) for row in users if row[2] == uid] == [("session-app", gid)], users
    assert [row[0] for row in users if row[3] == gid] == ["session-app"], users
    assert [(row[0], row[3]) for row in groups if row[2] == gid] == [("gui-client", "")], groups
    # The session's own group names no App account.
    assert [row[3] for row in groups if row[2] == "950"] == ["desktop"], groups


def check_root_scene(guest, path):
    value = read(guest, path, "Scene")
    assert isinstance(value, dict) and isinstance(value.get("tasks"), list), value


def check_first_frame(guest, path):
    """The Scene tells an App's first frame in every layout, whatever else is quiet."""
    failed = []
    for mode in ("desktop", "mobile", "tablet", "mobile", "desktop"):
        policy = "desktop" if mode == "desktop" else "mobile"
        guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": mode})
        wait_scene(guest, path, lambda scene: scene["policy"] == policy, f"the {mode} layout")
        output = guest.command("window-manager-selftest --scene-first-frame 2>&1; true")
        print(f"{mode}: {output.strip()}", flush=True)
        if "splitwin first frame: Scene has frame" not in output:
            failed.append(mode)
    assert not failed, f"the Scene missed the first frame in {failed}"


def check_new_frames(guest, path):
    """The windows of a tablet get frames as it is docked, and keep the focus and the order they had."""
    log = "/tmp/splitwin-frames.log"

    def wait_log(text):
        for _ in Wait(text, 90).poll(guest.wait_diagnostics):
            output = guest.command(f"cat {log}")
            assert " failed (" not in output, output
            if text in output:
                return
            time.sleep(0.2)

    guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": "tablet"})
    wait_scene(guest, path, lambda scene: scene["policy"] == "mobile", "the tablet layout")
    guest.command(f"window-manager-selftest --scene-frames >{log} 2>&1 &")
    wait_log("splitwin frames: ready")
    guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": "desktop"})
    wait_scene(guest, path, lambda scene: scene["policy"] == "desktop", "the desktop layout")
    wait_log("splitwin frames: the focus and the order stay")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--smp", type=int, choices=(1, 4), default=1)
    parser.add_argument("--unbound-only", action="store_true")
    args = parser.parse_args()
    args.output.mkdir(parents=True)
    guest = desktop.Desktop.__new__(desktop.Desktop)
    try:
        guest.__init__(args.build.resolve(), args.output.resolve(),
                       initrd="test-initramfs.cpio", smp=args.smp,
                       cmdline="loglevel=6 usb_gadget_functions=adb driver_selftest=window-output-hotplug")
        guest.desktop()
        outputs = output_rows(guest.call("/kernel/window", "Outputs"))
        assert len(outputs) == 1, outputs
        path = f'/desktop/wm/{outputs[0]["index"]}'
        if args.unbound_only:
            guest.command("calculator >/tmp/splitwin-calculator.log 2>&1 &")
            check_root_scene(guest, path)
            print(f"PASS splitwin Scene: SMP{args.smp}, root readers allowed", flush=True)
            return
        check_root_scene(guest, path)
        try:
            guest.command(f"busctl --json set {path} Scene null")
        except RuntimeError as error:
            assert "busctl: Scene:" in str(error), error
        else:
            raise AssertionError("an external property write was accepted")
        check_principal(guest, guest.command("window-manager-selftest --scene-ipc"))
        check_first_frame(guest, path)
        check_new_frames(guest, path)
        guest.command("touch /tmp/splitwin-scene-shell")
        guest.command("rm /bin/desktopd && ln -s /kifs/bin/ktests /bin/desktopd")
        guest.call("/test/window-output", "Add")
        # The fixture holds the added output's manager claim until it is handed over.
        guest.call("/test/window-output", "ReleaseManager")
        extended = output_rows(guest.call("/kernel/window", "Outputs"))
        assert len(extended) == 2, extended
        secondary = next(item["index"] for item in extended if item not in outputs)
        marker = f"/tmp/splitwin-scene-shell-{secondary}.result"
        def wait_shell():
            for _ in Wait("supervised shell Scene checks", 200).poll(guest.wait_diagnostics):
                result = guest.command(f"if test -s {marker}; then cat {marker}; fi")
                ready = re.search(r"^PASS: bound shell pid=(\d+)", result, re.MULTILINE)
                if ready:
                    return int(ready[1])
                assert not re.search(r"^FAIL:", result, re.MULTILINE), result
                time.sleep(0.2)

        try:
            first = wait_shell()
        except (AssertionError, TimeoutError):
            print(guest.command("logctl -j | grep desktop-session; true", 120), flush=True)
            raise
        guest.command(f"touch /tmp/splitwin-scene-shell-restart && rm {marker} && kill -TERM {first}")
        assert wait_shell() != first, "supervisor must replace the dead bound shell"
        check_root_scene(guest, f"/desktop/wm/{secondary}")
        print(f"PASS splitwin Scene: SMP{args.smp}, ownership, stale selection, read-only and LOST", flush=True)
    finally:
        if guest.process is not None:
            guest.close()


if __name__ == "__main__":
    main()
