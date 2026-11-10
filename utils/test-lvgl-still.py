#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check repeatable LVGL stills and measure gfx2d differences in QEMU."""

import argparse
import importlib.util
import json
import math
import os
from pathlib import Path
import re
import time
from test_wait import Wait

from PIL import Image, ImageChops, ImageFilter, ImageStat


ROOT = Path(__file__).resolve().parent.parent
spec = importlib.util.spec_from_file_location("benchmark", ROOT / "utils/test-lvgl-benchmark.py")
benchmark = importlib.util.module_from_spec(spec)
spec.loader.exec_module(benchmark)


def compare(reference, rendered, tolerance=4):
    assert reference.size == rendered.size
    diff = ImageChops.difference(reference, rendered)
    stats = ImageStat.Stat(diff)
    mse = sum(value * value for value in stats.rms) / 3
    low = reference.filter(ImageFilter.MinFilter(3))
    high = reference.filter(ImageFilter.MaxFilter(3))
    excess = ImageChops.lighter(ImageChops.subtract(low, rendered), ImageChops.subtract(rendered, high))
    return {
        "max_error": max(high for low, high in diff.getextrema()),
        "mse": mse,
        "psnr_db": 10 * math.log10(255 ** 2 / mse) if mse else "inf",
        "sample_radius": 1,
        "rounding_tolerance": tolerance,
        "envelope_error": max(high for low, high in excess.getextrema()),
        "outside_tolerance_pixels": sum(max(value) > tolerance for value in excess.get_flattened_data()),
    }


def capture(guest, name, scene, backend):
    previous = getattr(guest, "wait_details", {})
    observed = {"scene": scene, "backend": backend, "still_log": "",
                "still_pid": None, "window": None, "ppm_bytes": 0,
                "diff_bbox": None, "content_bbox": None}
    guest.wait_details = observed
    try:
        return capture_published(guest, name, scene, backend, observed)
    finally:
        guest.wait_details = previous


def capture_published(guest, name, scene, backend, observed):
    guest.command(": >/tmp/still.log")
    guest.command(
        f"AUX_LV_GFX2D={backend} AUX_LV_GFX2D_STATS=1 "
        f"lvgl-benchmark --scene {scene} --still >/tmp/still.log 2>&1 & still_pid=$!"
    )
    output = guest.command('echo "$still_pid"')
    pids = [int(line) for line in output.splitlines() if line.isdigit()]
    assert len(pids) == 1, f"still PID missing: {output!r}"
    observed["still_pid"] = pids[0]
    for _ in Wait(f"still {name} first present marker").poll(guest.wait_diagnostics):
        log = guest.command("cat /tmp/still.log")
        observed["still_log"] = log[-2048:]
        if "lvgl-app: first present" in log:
            break
        guest.command('kill -0 "$still_pid"')
        time.sleep(0.1)
    for _ in Wait(f"compositor publishes still PID {pids[0]}").poll(guest.wait_diagnostics):
        try:
            windows = guest.call("/desktop/wm/0", "List")
        except RuntimeError as error:
            if "TryAgain" not in str(error):
                raise
            continue
        window = next((item for item in windows if item.get("pid") == pids[0]), None)
        observed["window"] = window
        if window and window.get("flags", 0) & 1 and int(window.get("frame", 0)) > 0:
            break
        time.sleep(0.05)
    image = Image.open(guest.screenshot(name + ".ppm")).convert("RGB")
    for _ in Wait(f"still {name} scene becomes nonblack and image settles").poll(guest.wait_diagnostics):
        guest.check_running()
        time.sleep(0.3)
        second = Image.open(guest.screenshot(name + "-held.ppm")).convert("RGB")
        observed["ppm_bytes"] = (guest.output / (name + "-held.ppm")).stat().st_size
        observed["diff_bbox"] = ImageChops.difference(image, second).getbbox()
        # bench.c reserves48px above the scene for its statistics overlay.
        content = second.crop((0, min(48, second.height // 2), second.width, second.height))
        observed["content_bbox"] = content.getbbox()
        if observed["content_bbox"] and observed["diff_bbox"] is None:
            break
        image = second
    image.save(guest.output / (name + ".png"))
    guest.command('kill -TERM "$still_pid"; wait "$still_pid"; true')
    log = guest.command("cat /tmp/still.log")
    (guest.output / (name + ".log")).write_text(log)
    frames = [dict((key, int(value)) for key, value in re.findall(r"(\w+)=(\d+)", line))
              for line in log.splitlines() if "gfx2d frame:" in line]
    if backend == 1:
        assert frames and sum(frame.get("cpu_ops", 0) for frame in frames), log
        assert not any(frame.get(key, 0) for frame in frames
                       for key in ("gpu_ops", "software", "unknown")), log
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", default=os.environ.get("O", "build-codex"))
    parser.add_argument("--output", required=True)
    parser.add_argument("--size", default="1024x768")
    parser.add_argument("--scenes", type=int, default=16)
    parser.add_argument("--first", type=int, default=0)
    args = parser.parse_args()
    assert 0 <= args.first < 16 and 1 <= args.scenes <= 16 - args.first
    size = tuple(map(int, args.size.split("x")))
    assert len(size) == 2 and min(size) > 0
    output = Path(args.output).resolve()
    output.mkdir(parents=True, exist_ok=True)
    guest = None
    results = []
    try:
        guest = benchmark.Desktop(Path(args.build).resolve(), output, size=size, memory=1024, smp=4)
        guest.desktop()
        for scene in range(args.first, args.first + args.scenes):
            reference = capture(guest, f"software-{scene}", scene, 0)
            repeat = capture(guest, f"repeat-{scene}", scene, 0)
            assert ImageChops.difference(reference, repeat).getbbox() is None, f"scene {scene} differs on replay"
            rendered = capture(guest, f"gfx2d-{scene}", scene, 1)
            diff = ImageChops.difference(reference, rendered)
            result = {"scene": scene, **compare(reference, rendered)}
            results.append(result)
            diff.save(output / f"diff-{scene}.png")
            (output / "metrics.json").write_text(json.dumps(results, indent=2) + "\n")
            assert result["outside_tolerance_pixels"] == 0, result
            print(f"PASS still {scene}: repeatable, no fallback; gfx2d max={result['max_error']} "
                  f"mse={result['mse']:.6f} envelope={result['envelope_error']}", flush=True)
        guest.poweroff()
    finally:
        if guest:
            guest.close()


if __name__ == "__main__":
    main()
