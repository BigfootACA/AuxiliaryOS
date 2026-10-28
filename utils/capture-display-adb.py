#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Save two AuxiliaryOS screenshots and display state using an explicit ADB target."""

import argparse
import hashlib
import json
import math
from pathlib import Path
import shlex
import struct
import subprocess
import sys
import time
import uuid

try:
    from PIL import Image, ImageChops, ImageStat
except ImportError:
    Image = None


STATE = """printf 'uptime: '; cat /proc/uptime
printf '\\ninterrupts:\\n'; cat /proc/interrupts
printf '\\nbacklight:\\n'
if [ -d /sys/class/backlight ]; then
    for light in /sys/class/backlight/*; do
        for name in brightness actual_brightness max_brightness bl_power; do
            path="$light/$name"
            if [ -f "$path" ]; then printf '%s: ' "$path"; cat "$path"; fi
        done
    done
else
    printf 'brightness unavailable: no exported backlight class\\n'
fi
printf '\\ndesktop:\\n'; esysctl status desktop-session
printf '\\nkernel log:\\n'; dmesg
"""


def peak(image):
    red, green, blue = image.split()
    return ImageChops.lighter(ImageChops.lighter(red, green), blue)


def image_stats(path):
    with Image.open(path) as source:
        image = source.convert("RGB")
    pixels = image.width * image.height
    lit = pixels - peak(image).histogram()[0]
    return image, {
        "width": image.width,
        "height": image.height,
        "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
        "non_black_pixels": lit,
        "non_black_fraction": lit / pixels,
        "mean_rgb": ImageStat.Stat(image).mean,
        "rgb_extrema": image.getextrema(),
    }


def analyze(output):
    metadata = json.loads((output / "capture.json").read_text())
    frames = []
    for index, started in enumerate(metadata["host_monotonic_seconds"], 1):
        path = output / f"frame-{index}.png"
        if Image:
            image, stats = image_stats(path)
        else:
            data = path.read_bytes()
            if data[:8] != b"\x89PNG\r\n\x1a\n" or data[12:16] != b"IHDR":
                raise RuntimeError(f"invalid PNG: {path}")
            width, height = struct.unpack(">II", data[16:24])
            image = None
            stats = {"width": width, "height": height,
                     "sha256": hashlib.sha256(data).hexdigest()}
        stats["host_monotonic_seconds"] = started
        frames.append((image, stats))
    first, second = frames[0][0], frames[1][0]
    same_size = all(frames[0][1][key] == frames[1][1][key]
                    for key in ("width", "height"))
    changed = None
    if Image and same_size:
        difference = peak(ImageChops.difference(first, second))
        changed = first.width * first.height - difference.histogram()[0]
    report = {
        "serial": metadata["serial"],
        "frames": [frame[1] for frame in frames],
        "same_dimensions": same_size,
        "changed_pixels": changed,
        "pixel_analysis": "complete" if Image else
                          "deferred: rerun --analyze on a host with Pillow",
        "note": "Pixels show compositor output; physical light and native IRQ sources "
                "need separate evidence. An unchanged desktop can be idle.",
    }
    result = json.dumps(report, indent=2) + "\n"
    (output / "comparison.json").write_text(result)
    print(result, end="")
    non_black = not Image or all(frame[1]["non_black_pixels"] for frame in frames)
    return 0 if same_size and non_black else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-s", "--serial", help="required for capture")
    parser.add_argument("--analyze", action="store_true",
                        help="analyze existing captures with Pillow; no ADB access")
    parser.add_argument("--adb", default="adb", help="ADB executable on this host")
    parser.add_argument("--interval", type=float, default=3.0,
                        help="seconds between captures (default: 3, maximum: 30)")
    parser.add_argument("output", type=Path,
                        help="capture directory (must be new unless --analyze)")
    args = parser.parse_args()
    if args.analyze:
        return analyze(args.output)
    if not args.serial:
        parser.error("capture requires an explicit serial")
    if not math.isfinite(args.interval) or not 0 < args.interval <= 30:
        parser.error("interval must be greater than zero and at most 30 seconds")
    args.output.mkdir(parents=True, exist_ok=False)
    command = [args.adb, "-s", args.serial]

    def adb(*words):
        return subprocess.check_output(command + list(words), stderr=subprocess.STDOUT,
                                       timeout=45).decode()

    def shell(*words):
        return adb("shell", shlex.join(words))

    system = shell("uname", "-s").strip()
    if system != "AuxiliaryOS":
        raise RuntimeError(f"expected AuxiliaryOS, found {system!r}")
    identity = adb("shell", "hostname; uname -a; cat /proc/cmdline")
    (args.output / "identity.txt").write_text(identity)
    remote = f"/tmp/aux-display-capture-{uuid.uuid4().hex}.png"
    timestamps = []
    try:
        for index in (1, 2):
            if index == 2:
                time.sleep(args.interval)
            name = f"frame-{index}"
            started = time.monotonic()
            log = shell("screenshot", remote)
            (args.output / f"{name}-capture.txt").write_text(log)
            state = adb("shell", STATE)
            (args.output / f"{name}-state.txt").write_text(state)
            path = args.output / f"{name}.png"
            adb("pull", remote, str(path))
            timestamps.append(started)
    finally:
        try:
            shell("rm", "-f", remote)
        except (OSError, subprocess.SubprocessError) as error:
            print(f"capture-display-adb: temporary PNG cleanup failed: {error}",
                  file=sys.stderr)

    metadata = {
        "serial": args.serial,
        "host_monotonic_seconds": timestamps,
    }
    (args.output / "capture.json").write_text(json.dumps(metadata, indent=2) + "\n")
    return analyze(args.output)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        raise SystemExit(f"capture-display-adb: {error}") from error
