#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Count LVGL tasks and gfx2d commands in real desktop scenes under QEMU."""

import argparse
from collections import Counter
import importlib.util
import json
import os
from pathlib import Path
import re
import time


ROOT = Path(__file__).resolve().parent.parent
spec = importlib.util.spec_from_file_location("benchmark", ROOT / "utils/test-lvgl-benchmark.py")
benchmark = importlib.util.module_from_spec(spec)
spec.loader.exec_module(benchmark)
OPS = (
    "fill", "copy", "blend", "scale", "rotate", "convert", "round_rect",
    "border", "shadow", "gradient", "mask", "affine", "triangle", "line", "arc",
)
ENV = "AUX_LV_GFX2D=1 AUX_LV_GFX2D_STATS=1 AUX_LV_GFX2D_INVENTORY=1"


def inventory(text):
    commands, tasks, fallbacks, frames = Counter(), Counter(), Counter(), Counter()
    for op, count in re.findall(r"gfx2d inventory: command=(\d+) count=(\d+)", text):
        commands[OPS[int(op)]] += int(count)
    for task, count, fallback in re.findall(
        r"gfx2d inventory: task=(\d+) count=(\d+) fallback=(\d+)", text
    ):
        tasks[task] += int(count)
        fallbacks[task] += int(fallback)
    for line in text.splitlines():
        if "gfx2d frame: " in line:
            frames.update({key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", line)})
    assert commands and tasks, "scene did not emit its inventory on clean exit"
    assert not frames["gpu_ops"], "QEMU inventory must not claim Adreno hardware execution"
    return {"commands": commands, "tasks": tasks, "fallbacks": fallbacks, "frames": frames}


def pointer(guest, x, y, down):
    guest.control("input-send-event", {"events": [
        {"type": "abs", "data": {"axis": "x", "value": x * 32767 // 1023}},
        {"type": "abs", "data": {"axis": "y", "value": y * 32767 // 767}},
        {"type": "btn", "data": {"button": "left", "down": down}},
    ]})


def scene(guest, output, name, command, animate=False):
    path = f"/tmp/inventory-{name}.log"
    guest.command(f"{ENV} {command} >{path} 2>&1 & inventory_pid=$!")
    time.sleep(1)
    if name == "touch":
        for x, y in ((128, 128), (256, 256), (512, 384), (768, 512)):
            pointer(guest, x, y, True)
            pointer(guest, x, y, False)
    guest.screenshot(name + ".ppm")
    if not animate:
        guest.command('kill -TERM "$inventory_pid"; wait "$inventory_pid"')
    else:
        guest.command('wait "$inventory_pid"')
    text = guest.command(f"cat {path}")
    (output / (name + ".log")).write_text(text)
    result = inventory(text)
    if animate:
        report = benchmark.read_json(guest, f"/tmp/{name}.json")
        benchmark.check_result(report, "gfx2d", count=1, first=int(name.split("-")[1]))
        result["benchmark"] = report
    print(f"PASS: {name}: {sum(result['commands'].values())} commands, "
          f"{sum(result['tasks'].values())} tasks", flush=True)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", default=os.environ.get("O", "build-codex"))
    parser.add_argument("--output")
    parser.add_argument("--scenes", type=int, default=benchmark.SCENE_COUNT)
    args = parser.parse_args()
    assert 1 <= args.scenes <= benchmark.SCENE_COUNT
    build = Path(args.build).resolve()
    output = Path(args.output).resolve() if args.output else build / "gpu-inventory"
    output.mkdir(parents=True, exist_ok=True)
    guest = None
    results = {}
    try:
        guest = benchmark.Desktop.__new__(benchmark.Desktop)
        guest.__init__(build, output)
        guest.command("esysctl stop desktop-session")
        guest.command("while pidof desktop-session >/dev/null; do sleep 1; done; true")
        guest.command(f"{ENV} /bin/desktop-session --bootmenu >/tmp/gfx2d-desktop.log 2>&1 & desktop_pid=$!")
        guest.desktop()
        guest.screenshot("shell.ppm")
        for name, program in (("settings", "settings"), ("files", "file-manager /"),
                              ("touch", "touch-test")):
            results[name] = scene(guest, output, name, "/bin/" + program)
        for index in range(args.scenes):
            name = f"bench-{index:02d}"
            command = f"/bin/lvgl-benchmark --scene {index} --json /tmp/{name}.json"
            results[name] = scene(guest, output, name, command, animate=True)
        guest.command('kill -TERM "$desktop_pid"; wait "$desktop_pid"')
        text = guest.command("cat /tmp/gfx2d-desktop.log")
        (output / "shell.log").write_text(text)
        results["shell"] = inventory(text)
        (output / "inventory.json").write_text(json.dumps(results, indent=2) + "\n")
        guest.poweroff()
    finally:
        if guest:
            guest.close()


if __name__ == "__main__":
    main()
