#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Publish a second output after the desktop's initial discovery in QEMU."""

import argparse
import hashlib
import json
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import re
import time
from test_wait import Wait

spec = spec_from_file_location("desktop", Path(__file__).with_name("test-confd-desktop.py"))
desktop = module_from_spec(spec)
spec.loader.exec_module(desktop)


def session_pid(guest):
    result = guest.command("pidof desktop-session")
    return next(line for line in result.splitlines() if re.fullmatch(r"[0-9]+", line))


def listing(guest, path):
    result = guest.command(f"busctl --json list {path}")
    for line in result.splitlines():
        if line.startswith("[{") or line == "[]":
            return json.loads(line)
    raise RuntimeError(result)


def owner_pid(guest, path, name=None):
    if name is not None:
        result = guest.command(
            f"busctl --json list {path} | tr '}}' '\\n' | "
            f"grep '\"name\":\"{name}\"' || true"
        )
        match = re.search(r'"pid":([0-9]+)', result)
        return int(match.group(1)) if match else None
    return next((entry["pid"] for entry in listing(guest, path)
                 if entry["kind"] == 2), None)


def workarea(guest, output):
    result = guest.command(f"busctl --json get /desktop/wm/{output} Workarea")
    return next(json.loads(line)["value"] for line in result.splitlines() if line.startswith('{"version":'))


def shell_pids(guest):
    result = guest.command("pidof desktop-shell")
    return next(set(line.split()) for line in result.splitlines() if re.fullmatch(r"[0-9]+(?: [0-9]+)*", line))


def output_rows(value):
    if isinstance(value, list):
        return value
    assert isinstance(value, dict), value
    assert value["inventoryGeneration"] > 0, value
    rows = value.get("outputs")
    assert isinstance(rows, list), value
    return rows


def output_snapshot(guest):
    """Retry a snapshot while a hotplug supervisor is retiring its children."""
    last = None
    for _ in range(20):
        try:
            return output_rows(guest.call("/kernel/window", "Outputs"))
        except (json.JSONDecodeError, RuntimeError) as error:
            last = error
            time.sleep(0.1)
    raise last


def wait_for(observe, ready, description):
    wait = Wait(description)
    while True:
        value = observe()
        if ready(value):
            return value
        wait.check({"observed":value})
        time.sleep(0.1)


def ppm_digest(path):
    data = path.read_bytes()
    fields = []
    position = 0
    while len(fields) < 4:
        while position < len(data) and data[position] in b" \t\r\n":
            position += 1
        if data[position:position + 1] == b"#":
            position = data.index(b"\n", position) + 1
            continue
        end = position
        while end < len(data) and data[end] not in b" \t\r\n":
            end += 1
        fields.append(data[position:end])
        position = end
    assert fields[0] == b"P6" and fields[3] == b"255", fields
    width, height = int(fields[1]), int(fields[2])
    while position < len(data) and data[position] in b" \t\r\n":
        position += 1
    pixels = data[position:]
    assert len(pixels) == width * height * 3, (width, height, len(pixels))
    return width, height, hashlib.sha256(pixels).hexdigest()

def check_mixed_shells(guest, primary, late):
    # Reverse the geometry defaults of the landscape GPU and the small software output.
    guest.command("esysctl stop desktop-session")
    mode_path = "/desktop/shell/mode"
    guest.call("/system/config", "Set", {"path": mode_path, "value": "desktop"})
    guest.command("printf '%s\\n' 'name: mixed-session' 'type: service' 'service:' "
                  "'  mode: foreground' '  security:' '    role: service' '  actions:' "
                  "'    start:' '      command: /bin/desktopd desktop-session --no-assistive "
                  f"-d {primary}:mobile -d {late}' >/etc/esysmgr/units/mixed-session.yaml")
    guest.command("esysctl daemon-reload && esysctl start mixed-session")
    def check_controls(index, expected, excluded):
        tree = wait_for(lambda: guest.command(f"assistive --once -d {index} || true"),
                        lambda value: f'"{expected}"' in value,
                        f"output {index} presents {expected}")
        assert f'"{excluded}"' not in tree, (index, tree)

    phone, desktop_panel = "Status and notifications", "Desktop panel"
    check_controls(primary, phone, desktop_panel)
    check_controls(late, desktop_panel, phone)
    guest.call("/system/config", "Set", {"path": mode_path, "value": "mobile"})
    check_controls(late, phone, desktop_panel)
    guest.call("/system/config", "Set", {"path": mode_path, "value": "desktop"})
    check_controls(late, desktop_panel, phone)
    check_controls(primary, phone, desktop_panel)
    print("PASS: two live shells keep their output modes across preference reloads", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--multi-output", action="store_true")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    guest = desktop.Desktop.__new__(desktop.Desktop)
    try:
        if args.multi_output:
            import os
            os.environ["QEMU_GPU_DEVICES"] = "1"
        qemu_args = ("-device", "virtio-gpu-pci,id=display1,xres=1024,yres=768") \
            if args.multi_output else ()
        guest.__init__(args.build.resolve(), args.output.resolve(),
                       qemu_args=qemu_args,
                       initrd="test-initramfs.cpio",
                       cmdline="loglevel=6 usb_gadget_functions=adb driver_selftest=window-output-hotplug")
        if args.multi_output:
            # Exercise client revoke while desktop-session is stopped.
            guest.command("busctl --timeout 10000 wait /desktop/session Continue")
            guest.desktop(wait_for_continue=False)
            initial_outputs = output_snapshot(guest)
            assert len(initial_outputs) >= 2, initial_outputs
            for item in initial_outputs:
                guest.command(
                    f"busctl --timeout 10000 wait /desktop/wm/{item['index']} Screenshot")
            guest.command("esysctl status desktop-session; pidof desktop-session || true")
            stopped = guest.command(
                "esysctl stop desktop-session >/run/session-stop.log 2>&1 & stop_pid=$!; "
                "done=0; for i in $(seq 1 100); do "
                "if ! pidof desktop-session >/dev/null; then "
                "done=1; printf 'SESSION_STOPPED_%s\\n' READY; break; fi; "
                "sleep 0.1; done; "
                "if [ \"$done\" -eq 1 ]; then wait \"$stop_pid\"; "
                "else printf 'SESSION_STOP_%s\\n' TIMEOUT; "
                "for p in $(cat /sys/fs/cgroup/esysmgr/desktop-session/cgroup.procs); do "
                "echo PID=$p; cat /proc/$p/comm /proc/$p/status /proc/$p/syscall 2>&1; "
                "ps -o pid,ppid,pgid,stat,comm -p $p 2>&1; done; fi; "
                "cat /run/session-stop.log; esysctl status desktop-session; "
                "logctl -j -u desktop-session")
            if "SESSION_STOPPED_READY" not in stopped:
                raise RuntimeError(f"desktop-session did not stop cleanly: {stopped!r}")
            before_hotplug = output_snapshot(guest)
            guest.call("/test/window-output", "Add")
            added = output_snapshot(guest)
            assert len(added) == len(before_hotplug) + 1, added
            guest.call("/test/window-output", "Remove")
            assert output_snapshot(guest) == before_hotplug
            hotplug_log = guest.command(
                "logctl -j -t window-output-hotplug-test")
            if "stale Present and input rejected" not in hotplug_log:
                hotplug_log = guest.history
            assert "stale Present and input rejected" in hotplug_log, hotplug_log
            guest.call("/test/window-output", "Add")
            readded = output_snapshot(guest)
            assert len(readded) == len(before_hotplug) + 1, readded
            guest.call("/test/window-output", "Remove")
            assert readded[-1]["connectorKey"] == "hotplug:test", readded
            guest.command("esysctl start desktop-session")
            ready = guest.command(
                "busctl --timeout 10000 wait /desktop/session Continue; "
                "echo __CONTINUE_READY__:$?")
            if "__CONTINUE_READY__:0" not in ready:
                diagnostics = guest.command(
                    "esysctl status desktop-session; pidof desktop-session || true; "
                    "busctl --json list /desktop/session; logctl -j -u desktop-session; "
                    "busctl --json --timeout 30000 call /kernel/window Outputs")
                raise RuntimeError(
                    "desktop-session did not publish Continue after output restart; "
                    f"wait={ready!r}; state={diagnostics!r}")
        guest.desktop()
        initial = output_rows(guest.call("/kernel/window", "Outputs"))
        failures = []
        denied = guest.command(
            "if confmgr-drop 1001 0 busctl --json --timeout 300000 call "
            "/kernel/window Outputs '{}' 2>/run/window-outputs-denied; then "
            "echo ALLOWED; else echo DENIED; fi; cat /run/window-outputs-denied")
        if "DENIED" in denied and "permission denied" in denied:
            print("PASS: ordinary app cannot enumerate /kernel/window Outputs", flush=True)
        else:
            print("FAIL: ordinary app enumerated /kernel/window Outputs", flush=True)
            failures.append("Outputs authorization")
        if args.multi_output:
            assert len(initial) >= 2, initial
            keys = {item.get("connectorKey") for item in initial}
            attachments = {item.get("attachment") for item in initial}
            assert len(keys) == len(initial) and None not in keys, initial
            assert len(attachments) == len(initial), initial
            assert all(item.get("role") == "external" and
                       item.get("scanout") == "independent" and
                       item.get("enabled") for item in initial), initial
            wm_pids = {}
            for item in initial:
                index = item["index"]
                guest.command(f"busctl --timeout 300000 wait /desktop/wm/{index} Screenshot")
                wm_pids[index] = owner_pid(guest, f"/desktop/wm/{index}", "Screenshot")
                assert wm_pids[index], (index, wm_pids)
            assert len(set(wm_pids.values())) == len(wm_pids), wm_pids
            guest.control("input-send-event", {"events": [
                {"type": "abs", "data": {"axis": "x", "value": 32000}},
                {"type": "abs", "data": {"axis": "y", "value": 16000}},
            ]})
            try:
                call_output = guest.command(
                    "busctl --json --timeout 300000 call /test/window-output Move")
                assert '"status":0' in call_output, call_output
                handoff_output = call_output
                match = re.search(
                    r"window-output-move: moved source=(\d+) target=(\d+) "
                    r"window=(\d+)/(\d+) revoked=(\d+) source-events=(\d+) "
                    r"target-events=(\d+)", handoff_output)
                assert match, handoff_output
                source_output, target_output, source_window, target_window, revoked, source_events, target_events = map(
                    int, match.groups())
                output_indices = {item["index"] for item in initial}
                assert {source_output, target_output} <= output_indices, match.groups()
                assert source_output != target_output, match.groups()
                assert source_window == target_window, match.groups()
                assert revoked == 1, match.groups()
                assert source_events == 0, match.groups()
                assert target_events > 0, match.groups()
            except Exception as error:
                print(f"FAIL: cross-output window move authorization/input assertions: {error}", flush=True)
                print(f"DEBUG: handoff fixture log: {guest.command('logctl -j -t window-output-hotplug-test')}",
                      flush=True)
                failures.append("cross-output surface handoff")
            else:
                print("PASS: cross-output window move revokes source authorization and routes input only to target",
                      flush=True)
            session_supervisor = session_pid(guest)
            guest.call("/test/window-output", "Add")
            late = max(item["index"] for item in output_snapshot(guest))

            def late_ready():
                try:
                    return bool(guest.command(
                        f"logctl -j -u desktop-session | "
                        f"grep 'ready on output {late}' || true"))
                except RuntimeError:
                    return False

            wait_for(late_ready, lambda ready: ready,
                     "live hotplug output WM did not finish opening")
            guest.call("/test/window-output", "Remove")
            assert output_snapshot(guest) == initial
            assert session_pid(guest) == session_supervisor
            print("PASS: live output Remove waits for the late WM and preserves the session",
                  flush=True)
            host_heads = []
            for device in ("display0", "display1"):
                path = args.output / f"{device}.ppm"
                try:
                    guest.control("screendump", {
                        "filename": str(path), "device": device, "head": 0, "format": "ppm",
                    })
                    host_heads.append((device, ppm_digest(path)))
                except (RuntimeError, AssertionError):
                    pass
            assert len(host_heads) >= 2, host_heads
            assert len({digest for _, (_, _, digest) in host_heads}) >= 2, host_heads
            if failures:
                raise AssertionError("; ".join(failures))
            print(f"PASS: QEMU has {len(initial)} active independent heads, two WMs, "
                  "cross-output move/input, and distinct host patterns", flush=True)
            return
        assert len(initial) == 1, initial
        assert {"role", "scanout"} <= initial[0].keys(), initial
        assert initial[0]["scanout"] in ("independent", "mirror", "unknown"), initial
        primary = initial[0]["index"]
        guest.command(f"busctl --timeout 300000 wait /desktop/wm/{primary} Screenshot")
        supervisor = session_pid(guest)
        primary_wm = owner_pid(guest, f"/desktop/wm/{primary}", "Screenshot")
        assert primary_wm, "the primary WM has no owner"
        shared = {path: owner_pid(guest, path) for path in
                  ("/desktop/images", "/desktop/notifications")}
        assert all(shared.values()), shared
        first_area = workarea(guest, primary)
        first_shells = shell_pids(guest)
        guest.command("desktop-session-selftest")
        assert "desktop-session selftest: all checks passed" in guest.history
        guest.command("cp /bin/desktopd /tmp/desktopd-real && chmod 755 /tmp/desktopd-real")
        guest.command(f"echo {primary} >/tmp/desktop-output-primary")
        guest.command("rm /bin/desktopd && ln -s /bin/desktop-output-gate /bin/desktopd")
        guest.call("/test/window-output", "Add")
        outputs = output_rows(guest.call("/kernel/window", "Outputs"))
        assert len(outputs) == 2, outputs
        assert all(item.get("role") and item.get("scanout") for item in outputs), outputs
        late = next(item["index"] for item in outputs if item["index"] != primary)
        expected = {"window-manager", "assistive", "desktop-shell"}
        wait_for(lambda: {entry["name"] for entry in listing(guest, "/test/desktop-output-gate")},
                 lambda names: names == expected,
                 "late children did not reach the gate before opening their output")
        assert owner_pid(guest, f"/desktop/wm/{late}", "Screenshot") is None
        guest.call("/test/window-output", "Remove")
        assert output_rows(guest.call("/kernel/window", "Outputs")) == initial
        wait_for(lambda: listing(guest, "/test/desktop-output-gate"), lambda entries: not entries,
                 "removed output's children were not retired")
        assert session_pid(guest) == supervisor
        assert owner_pid(guest, f"/desktop/wm/{primary}", "Screenshot") == primary_wm
        assert {path: owner_pid(guest, path) for path in shared} == shared
        guest.command("rm /tmp/desktop-output-primary")
        guest.call("/test/window-output", "Add")
        outputs = output_rows(guest.call("/kernel/window", "Outputs"))
        assert len(outputs) == 2, outputs
        late = next(item["index"] for item in outputs if item["index"] != primary)
        guest.command(f"busctl --timeout 300000 wait /desktop/wm/{late} Screenshot")
        assert session_pid(guest) == supervisor, "the supervisor restarted"
        assert owner_pid(guest, f"/desktop/wm/{primary}", "Screenshot") == primary_wm, "the primary WM restarted"
        assert {path: owner_pid(guest, path) for path in shared} == shared, "shared children restarted"
        assert first_shells <= shell_pids(guest), "the first output's shell restarted"
        assert workarea(guest, primary) == first_area, "primary workarea changed during hotplug"
        assert workarea(guest, late), f"late output {late} has no workarea"
        guest.command("rm /bin/desktopd && ln -s /kifs/bin/desktopd /bin/desktopd")
        for index in (primary, late):
            guest.command(f"screenshot -w /desktop/wm/{index} /tmp/output-{index}.png")
            guest.command(f"test -s /tmp/output-{index}.png")
        check_mixed_shells(guest, primary, late)
        assert "PANIC:" not in guest.history
        print("PASS: remove-before-open and readd preserve primary WM and shared PIDs", flush=True)
    finally:
        if guest.process is not None:
            guest.close()


if __name__ == "__main__":
    main()
