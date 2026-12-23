#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise runtime UI density in a real desktop session."""

import argparse
from importlib.util import module_from_spec, spec_from_file_location
import json
from pathlib import Path
import re
import shlex
import time

import numpy as np
from PIL import Image
from test_wait import Wait


def load_desktop():
    spec = spec_from_file_location(
        "desktop", Path(__file__).with_name("test-busmgr-desktop.py")
    )
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.Desktop


Desktop = load_desktop()
WM = "/desktop/wm/0"
CONFIG = "/system/config"


def windows(guest):
    """The application windows: the scene leaves the shell's chrome out."""
    output = guest.command(f"busctl --json get {WM} Scene")
    for line in output.splitlines():
        if line.startswith('{"version":'):
            return [
                dict(task["rect"], id=task["ref"]["id"], title=task["title"])
                for task in json.loads(line)["value"]["tasks"]
            ]
    raise RuntimeError(output)


def titled(guest, title):
    return [window for window in windows(guest) if window["title"] == title]


def wait_titled(guest, title, predicate=lambda window: True, description=None,
                timeout=20):
    last = None
    text = description or title
    for _ in Wait(f"window {text}", timeout=timeout).poll(
            lambda: {"windows": last, **guest.wait_diagnostics()}):
        try:
            matches = titled(guest, title)
        except RuntimeError as error:
            if "TryAgain" not in str(error):
                raise
            time.sleep(0.05)
            continue
        for window in matches:
            if predicate(window):
                return window
        last = matches
        time.sleep(0.05)


def set_dpi(guest, dpi):
    guest.command(
        "busctl --timeout 300000 call "
        + CONFIG
        + " Set "
        + shlex.quote('{"path":"/desktop/shell/dpi","value":%d}' % dpi)
    )


def dump(guest, label):
    print(f"--- {label}", flush=True)
    for window in windows(guest):
        print(
            f"{window['id']:4} {window['x']:5} {window['y']:5} "
            f"{window['width']:5} {window['height']:5} "
            f"{window['title']}",
            flush=True,
        )


def wait_log(guest, text, start=0, timeout=20):
    for _ in Wait(f"console {text!r}", timeout=timeout).poll(lambda: {
        "history": guest.history[start:], **guest.wait_diagnostics()
    }):
        if re.search(text, guest.history[start:]):
            return
        time.sleep(0.05)


def crop_window(guest, name, window):
    path = guest.screenshot(name)
    image = np.asarray(Image.open(path).convert("RGB"))
    x = max(0, int(window["x"]))
    y = max(0, int(window["y"]))
    width = min(int(window["width"]), image.shape[1] - x)
    height = min(int(window["height"]), image.shape[0] - y)
    return image[y:y + height, x:x + width]


def blank_runs(rows, width):
    runs = []
    start = None
    for index, count in enumerate(rows):
        if count <= max(2, width // 50):
            if start is None:
                start = index
        elif start is not None:
            runs.append((start, index))
            start = None
    if start is not None:
        runs.append((start, len(rows)))
    return max(runs, key=lambda run: run[1] - run[0], default=(0, 0)), runs


def ime_metrics(guest, name, window):
    crop = crop_window(guest, name, window)
    height, width = crop.shape[:2]
    background = crop[min(1, height - 1), min(2, width - 1)].astype(np.int16)
    difference = np.abs(crop.astype(np.int16) - background).sum(axis=2)
    rows = (difference > 12).sum(axis=1)
    longest, runs = blank_runs(rows, width)
    print(
        f"{name}: crop={width}x{height} bg={background.tolist()} "
        f"longest_blank={longest[1] - longest[0]} at={longest[0]} "
        f"runs={runs[:12]} rows={rows[:min(len(rows), 140)].tolist()}",
        flush=True,
    )
    return longest[1] - longest[0], rows, width, height


def ime_stats(guest, name, window):
    return ime_metrics(guest, name, window)[0]


def dominant_stats(guest, name, window):
    crop = crop_window(guest, name, window)
    height, width = crop.shape[:2]
    colors, counts = np.unique(
        crop.reshape(-1, 3), axis=0, return_counts=True
    )
    background = colors[int(np.argmax(counts))].astype(np.int16)
    difference = np.abs(crop.astype(np.int16) - background).sum(axis=2)
    rows = (difference > 12).sum(axis=1)
    longest, runs = blank_runs(rows, width)
    print(
        f"{name}: crop={width}x{height} dominant={background.tolist()} "
        f"longest_blank={longest[1] - longest[0]} at={longest[0]} "
        f"runs={runs[:12]} rows={rows[:min(len(rows), 140)].tolist()}",
        flush=True,
    )
    return longest[1] - longest[0]


def provision_package_key(guest):
    guest.command(
        r"""{ printf '"'; while read line; do printf '%s\\n' "$line"; """
        r"""done </tests/extpkg/fixtures/signer.pem; printf '"'; } """
        r""">/tmp/signer.json"""
    )
    guest.command(
        "busctl --timeout 300000 call /system/config CreateNamespace "
        "'{\"name\":\"security/pkgd\",\"owner\":0,\"group\":0,\"mode\":448,"
        "\"quota\":65536,\"readonly\":false,\"parents\":[]}' "
        ">/dev/null 2>&1 || true"
    )
    guest.command(
        'key=$(cat /tmp/signer.json); '
        'busctl --timeout 300000 call /system/config Set '
        '"{\\"ns\\":\\"security/pkgd\\",\\"path\\":\\"/keys/selftest\\",'
        '\\"value\\":$key}"'
    )
    guest.command(
        "busctl --timeout 300000 call /system/config Set "
        "'{\"ns\":\"security/pkgd\",\"path\":\"/installers/1001\",\"value\":true}'"
    )
    print(guest.command(
        "busctl --json call /system/config Get "
        "'{\"ns\":\"security/pkgd\",\"path\":\"/keys/selftest\"}'"
    ), flush=True)


def pointer_extent(guest, name):
    """The pointer's drawn size: what a screenshot loses once it moves away."""
    shots = []
    for index, (x, y) in enumerate(((300, 300), (700, 200))):
        guest.control("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": x * 32767 // (guest.width - 1)}},
            {"type": "abs", "data": {"axis": "y", "value": y * 32767 // (guest.height - 1)}}]})
        time.sleep(0.5)
        image = Image.open(guest.screenshot(f"{name}-{index}")).convert("RGB")
        shots.append(np.asarray(image, dtype=np.int16))
    changed = np.abs(shots[0] - shots[1]).sum(axis=2) > 24
    rows, columns = np.nonzero(changed[240:400, 240:400])
    if not len(rows):
        return 0, 0
    width = int(columns.max() - columns.min()) + 1
    height = int(rows.max() - rows.min()) + 1
    print(f"{name}: pointer {width}x{height}", flush=True)
    return width, height


def probe(guest):
    guest.desktop()
    set_dpi(guest, 130)
    wait_titled(guest, "Pointer Cursor", lambda window: window["width"] < 20)
    dump(guest, "desktop 130")

    start = len(guest.history)
    guest.command("boot-config &")
    wait_log(guest, "lvgl-app: first present", start)
    boot = wait_titled(guest, "Boot Configuration")
    dump(guest, "boot-config 130")
    guest.call(WM, "ImeShow", {"id": boot["id"]})
    guest.call(WM, "ImeRequest", {"shown": True})
    ime = wait_titled(guest, "System IME")
    dump(guest, "ime 130")
    ime_stats(guest, "ime-130", ime)
    set_dpi(guest, 260)
    wait_titled(guest, "Pointer Cursor", lambda window: window["width"] >= 28)
    boot = wait_titled(guest, "Boot Configuration")
    ime = wait_titled(guest, "System IME", lambda window: window["height"] >= 400)
    dump(guest, "ime 260")
    ime_stats(guest, "ime-260", ime)
    guest.call(WM, "ImeHide")
    guest.command("killall -KILL boot-config 2>/dev/null || true")

    start = len(guest.history)
    guest.command("boot-config &")
    wait_log(guest, "lvgl-app: first present", start)
    boot = wait_titled(guest, "Boot Configuration")
    dump(guest, "boot-config 260")
    guest.screenshot("boot-config-260")
    guest.command("killall -KILL boot-config 2>/dev/null || true")

    start = len(guest.history)
    guest.command("registry-editor &")
    wait_log(guest, "lvgl-app: first present", start)
    editor = wait_titled(guest, "Registry Editor")
    dump(guest, "registry-editor 260")
    dominant_stats(guest, "registry-editor-260", editor)
    guest.command("killall -KILL registry-editor 2>/dev/null || true")

    start = len(guest.history)
    guest.command(
        "lvgl-benchmark --window --still --scene "
        + shlex.quote("Text")
        + " &"
    )
    wait_log(guest, "lvgl-app: first present", start)
    bench = wait_titled(guest, "LVGL Benchmark")
    dump(guest, "benchmark 260")
    time.sleep(1)
    dominant_stats(guest, "benchmark-260", bench)
    guest.command("killall -KILL lvgl-benchmark 2>/dev/null || true")

    guest.command(": >/tmp/bus.trace")
    start = len(guest.history)
    guest.command("BUSMGR_TRACE=/tmp/bus.trace busmgr --filter=/desktop/session &")
    wait_log(guest, "lvgl-app: first present", start)
    wait_titled(guest, "Bus Manager")
    time.sleep(0.5)
    print(guest.command("cat /tmp/bus.trace"), flush=True)
    for y in (460, 430, 490, 400, 520, 550):
        guest.click(240, y)
        time.sleep(0.2)
        trace = guest.command("cat /tmp/bus.trace")
        if "selected path=" in trace:
            print(f"selected at y={y}", flush=True)
            print(trace, flush=True)
            break
    for y in (580, 520, 640, 460, 700):
        for x in (700, 800, 900, 650):
            guest.click(x, y)
            time.sleep(0.15)
            trace = guest.command("cat /tmp/bus.trace")
            if "dialog kind=value" in trace or "dialog kind=call" in trace:
                print(f"dialog at {x},{y}", flush=True)
                print(trace, flush=True)
                break
        else:
            continue
        break
    guest.command("killall -KILL busmgr 2>/dev/null || true")

    provision_package_key(guest)
    try:
        print(guest.command("pkg install /tests/extpkg/fixtures/hello-world.zip"), flush=True)
    except RuntimeError as error:
        print(f"package install failed: {error}", flush=True)
    start = len(guest.history)
    guest.command("pkgd pkg launch hello-world hello-world.main")
    found = []
    for _ in range(80):
        try:
            found = [window for window in windows(guest)
                     if window["title"] in ("Package", "Hello World")]
        except RuntimeError:
            pass
        if found:
            break
        time.sleep(0.02)
    print("package windows:", found, flush=True)
    print(guest.command("pidof apphost pkgd-launch pkgd || true"), flush=True)
    time.sleep(1)
    print("package windows after:", [window for window in windows(guest)
                                    if window["title"] in ("Package", "Hello World")],
          flush=True)
    guest.command("pkgd pkg stop hello-world 2>/dev/null || true")
    guest.poweroff()


def package_probe(guest):
    guest.desktop()
    set_dpi(guest, 260)
    guest.command(
        "exec 3</tests/extpkg/fixtures/hello-world; "
        "PKGD_WINDOW_PROBE=/tmp/pkgd-window "
        "LD_PRELOAD=/usr/lib/libpkgd-window-probe.so "
        "pkgd apphost 3 apps/main.xml hello-world.main 100000 100000"
    )
    print(guest.command("cat /tmp/pkgd-window"), flush=True)
    guest.poweroff()


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def run_cases(guest):
    results = []

    def run(name, function):
        try:
            function()
        except Exception as error:
            results.append((name, str(error)))
            print(f"FAIL: {name}: {error}", flush=True)
        else:
            results.append((name, None))
            print(f"PASS: {name}", flush=True)

    skipped = []

    def skip(name, reason):
        skipped.append(name)
        print(f"SKIP: {name}: {reason}", flush=True)

    def cursor_case():
        set_dpi(guest, 130)
        time.sleep(1)
        small = pointer_extent(guest, "cursor-130")
        require(all(small), "no pointer in the 130 dpi screenshots")
        set_dpi(guest, 260)
        time.sleep(1)
        large = pointer_extent(guest, "cursor-260")
        require(large[0] >= small[0] * 3 // 2 and large[1] >= small[1] * 3 // 2,
                f"pointer stayed at {large} after {small}")

    def ime_case():
        try:
            set_dpi(guest, 130)
            wait_titled(guest, "Pointer Cursor", lambda window: window["width"] < 20)
            start = len(guest.history)
            guest.command("boot-config &")
            wait_log(guest, "lvgl-app: first present", start)
            boot = wait_titled(guest, "Boot Configuration")
            guest.call(WM, "ImeShow", {"id": boot["id"]})
            guest.call(WM, "ImeRequest", {"shown": True})
            ime = wait_titled(guest, "System IME")
            require(ime["height"] == 220, f"IME height {ime['height']} at 130 dpi")
            time.sleep(0.5)
            first = ime_stats(guest, "ime-130", ime)
            require(first <= 16, f"IME gap was {first} rows at 130 dpi")
            set_dpi(guest, 260)
            ime = wait_titled(
                guest, "System IME", lambda window: window["height"] >= 400
            )
            time.sleep(0.5)
            require(ime["height"] == 440, f"IME height {ime['height']} at 260 dpi")
            second = ime_stats(guest, "ime-260", ime)
            require(second <= 32,
                    f"IME textarea/keyboard gap was {second} rows at 260 dpi")
        finally:
            guest.call(WM, "ImeHide")
            guest.command("killall -KILL boot-config 2>/dev/null || true")
            set_dpi(guest, 260)

    def boot_config_case():
        start = len(guest.history)
        guest.command("boot-config &")
        try:
            wait_log(guest, "lvgl-app: first present", start)
            window = wait_titled(guest, "Boot Configuration")
            require(window["width"] >= 900,
                    f"boot-config width stayed at {window['width']}")
            require(window["height"] >= 600,
                    f"boot-config height stayed at {window['height']}")
        finally:
            guest.command("killall -KILL boot-config 2>/dev/null || true")

    def registry_editor_case():
        start = len(guest.history)
        guest.command("registry-editor &")
        try:
            wait_log(guest, "lvgl-app: first present", start)
            window = wait_titled(guest, "Registry Editor")
            require(window["width"] >= 900,
                    f"registry-editor width stayed at {window['width']}")
            require(window["height"] >= 600,
                    f"registry-editor height stayed at {window['height']}")
        finally:
            guest.command("killall -KILL registry-editor 2>/dev/null || true")

    def benchmark_case():
        start = len(guest.history)
        guest.command(
            "lvgl-benchmark --window --still --scene "
            + shlex.quote("Text")
            + " &"
        )
        try:
            wait_log(guest, "lvgl-app: first present", start)
            window = wait_titled(guest, "LVGL Benchmark")
            require(window["width"] >= 900,
                    f"benchmark width stayed at {window['width']}")
            time.sleep(0.5)
            longest = dominant_stats(guest, "benchmark-260", window)
            require(longest >= 40,
                    f"benchmark scene top padding stayed at {longest} rows")
        finally:
            guest.command("killall -KILL lvgl-benchmark 2>/dev/null || true")

    def busmgr_case():
        guest.command(": >/tmp/bus.trace")
        start = len(guest.history)
        guest.command("BUSMGR_TRACE=/tmp/bus.trace busmgr --filter=/desktop/session &")
        try:
            wait_log(guest, "lvgl-app: first present", start)
            wait_titled(guest, "Bus Manager")
            time.sleep(0.5)
            trace = ""
            for y in (430, 460, 490, 400, 520, 550):
                guest.click(240, y)
                time.sleep(0.2)
                trace = guest.command("cat /tmp/bus.trace")
                if "selected path=" in trace:
                    break
            require("selected path=" in trace, "bus manager selected no object")
            trace = ""
            for y in (580, 520, 640, 460, 700):
                for x in (700, 800, 900, 650):
                    guest.click(x, y)
                    time.sleep(0.15)
                    trace = guest.command("cat /tmp/bus.trace")
                    if "dialog kind=value" in trace:
                        break
                if "dialog kind=value" in trace:
                    break
            match = re.search(
                r"dialog kind=value x=-?\d+ y=-?\d+ width=(\d+)", trace
            )
            require(match is not None, "bus manager opened no value dialog")
            width = int(match.group(1))
            require(width >= 700,
                    f"bus manager dialog width stayed at {width}")
        finally:
            guest.command("killall -KILL busmgr 2>/dev/null || true")

    def pkgd_case():
        line = guest.command(
            "export PATH=/usr/bin:/bin:/sbin; pkgd-window-selftest"
        )
        require("PASS: pkgd window selftest" in line,
                "package apphost did not report the scaled window")

    def max_dpi_case():
        try:
            set_dpi(guest, 480)
            start = len(guest.history)
            guest.command("boot-config &")
            wait_log(guest, "lvgl-app: first present", start)
            boot = wait_titled(guest, "Boot Configuration")
            guest.call(WM, "ImeShow", {"id": boot["id"]})
            guest.call(WM, "ImeRequest", {"shown": True})
            ime = wait_titled(
                guest, "System IME",
                lambda window: window["height"] >= 300
            )
            time.sleep(0.5)
            require(ime["height"] == 384,
                    f"IME height {ime['height']} at 480 dpi")
            require(
                ime["x"] >= 0 and ime["y"] >= 0 and
                ime["x"] + ime["width"] <= 1024 and
                ime["y"] + ime["height"] <= 768,
                f"IME clipped at 480 dpi: {ime['x']},{ime['y']} "
                f"{ime['width']}x{ime['height']}"
            )
            gap, rows, width, height = ime_metrics(guest, "ime-480", ime)
            require(gap <= 32,
                    f"IME textarea/keyboard gap was {gap} rows at 480 dpi")
            content = [
                index for index, count in enumerate(rows)
                if count > width // 2
            ]
            require(content and content[0] <= 24,
                    "IME textarea is clipped at 480 dpi")
            require(content[-1] >= height - 4,
                    "IME keyboard is clipped at 480 dpi")
        finally:
            guest.call(WM, "ImeHide")
            guest.command("killall -KILL boot-config 2>/dev/null || true")
            set_dpi(guest, 260)

    guest.desktop()
    run("runtime dpi updates the pointer cursor", cursor_case)
    # The IME cases are kept for when the test can raise and locate the IME.
    ime_blocked = ("ImeShow refuses a caller that does not own the window, "
                   "and the scene does not list the IME")
    skip("runtime dpi relayouts the IME", ime_blocked)
    run("runtime dpi scales boot-config", boot_config_case)
    run("runtime dpi scales registry-editor", registry_editor_case)
    run("runtime dpi scales the LVGL benchmark padding", benchmark_case)
    run("runtime dpi scales bus manager dialogs", busmgr_case)
    run("runtime dpi scales package app windows", pkgd_case)
    skip("max dpi keeps IME text and keys visible", ime_blocked)
    guest.poweroff()
    failures = [name for name, error in results if error]
    print(f"{len(skipped)} UI DPI check(s) skipped", flush=True)
    if failures:
        raise SystemExit(f"{len(failures)} UI DPI check(s) failed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--probe", action="store_true")
    parser.add_argument("--package-probe", action="store_true")
    parser.add_argument("--test", action="store_true")
    args = parser.parse_args()
    build = Path(args.build).resolve()
    output = Path(args.output).resolve()
    output.mkdir(parents=True, exist_ok=True)
    guest = Desktop(build, output, width=1024, height=768,
                    initrd="test-initramfs.cpio")
    try:
        if args.test:
            run_cases(guest)
        elif args.package_probe:
            package_probe(guest)
        else:
            probe(guest)
    finally:
        guest.close()


if __name__ == "__main__":
    main()
