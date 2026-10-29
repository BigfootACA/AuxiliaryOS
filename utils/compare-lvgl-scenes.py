#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Compare saved GPU scenes with software captures without resizing or masking."""

import argparse
import csv
import hashlib
import json
import math
from pathlib import Path

import numpy as np
from PIL import Image


SCENES = ["shell", "settings", "settings-key", "files", "files-key", "touch"]
SCENES += [f"benchmark-{index}" for index in range(16)]


def metrics(a, b):
    delta = np.abs(a.astype(np.int16) - b.astype(np.int16))
    mse = float(np.mean(delta.astype(np.float64) ** 2))
    return {
        "max_abs": int(delta.max()),
        "different_pixels": int(np.any(delta != 0, axis=2).sum()),
        "over_two_pixels": int(np.any(delta > 2, axis=2).sum()),
        "mse": mse,
        "psnr_db": round(10 * math.log10(255 ** 2 / mse), 4) if mse else "inf",
    }


def windows(directory, scene, prefix=""):
    for key in (scene, scene.removesuffix("-key")):
        for suffix in (".json", ".txt"):
            path = directory / (prefix + key + "-windows" + suffix)
            if not path.exists():
                continue
            text = path.read_text()
            for pos, char in enumerate(text):
                if char != "[":
                    continue
                try:
                    value, _ = json.JSONDecoder().raw_decode(text[pos:])
                except ValueError:
                    continue
                if isinstance(value, list) and all(isinstance(entry, dict) and
                                                   "width" in entry for entry in value):
                    return value
    return None


def timing(path, index):
    if not path.exists():
        return None
    report = json.loads(path.read_text())
    assert report["status"] == "ok" and report["scenes"][0]["index"] == index, path
    return {"backend": report["backend"], **report["scenes"][0]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--gpu", type=Path, required=True)
    parser.add_argument("--gpu-prefix", default="gpu-")
    parser.add_argument("--cpu", type=Path, required=True)
    parser.add_argument("--cpu-metadata", type=Path, required=True)
    parser.add_argument("--report", type=Path, required=True, help="persistent text report stem")
    parser.add_argument("--diff-dir", type=Path, required=True, help="disposable PNG export buffer")
    args = parser.parse_args()
    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.diff_dir.mkdir(parents=True, exist_ok=True)
    rows = []
    for scene in SCENES:
        gpu = args.gpu / (args.gpu_prefix + scene + ".png")
        cpu = args.cpu / (scene + ".png")
        row = {"scene": scene, "status": "missing GPU capture"}
        if not gpu.exists():
            rows.append(row)
            continue
        a = np.asarray(Image.open(gpu).convert("RGB"))
        b = np.asarray(Image.open(cpu).convert("RGB"))
        assert a.shape == b.shape, (scene, a.shape, b.shape)
        row.update(status="compared", shape=list(a.shape), **metrics(a, b))
        row["gpu_sha256"] = hashlib.sha256(gpu.read_bytes()).hexdigest()
        row["cpu_sha256"] = hashlib.sha256(cpu.read_bytes()).hexdigest()
        if scene.split("-")[0] in ("settings", "files", "touch"):
            before = windows(args.gpu, scene, args.gpu_prefix)
            after = windows(args.cpu_metadata, scene)
            geometry = ("x", "y", "width", "height")
            if before and after and len(before) == len(after) == 1 and all(
                    before[0][key] == after[0][key] for key in geometry):
                x, y, width, height = (before[0][key] for key in geometry)
                row["content_geometry"] = [x, y, width, height]
                row["content"] = metrics(a[y:y+height, x:x+width], b[y:y+height, x:x+width])
            else:
                row["geometry_mismatch"] = [before, after]
        if scene.startswith("benchmark-"):
            index = int(scene.split("-")[1])
            row["gpu_timing"] = timing(args.gpu / (args.gpu_prefix + scene + ".json"), index)
            row["cpu_qemu_timing"] = timing(args.cpu_metadata / (scene + ".json"), index)
            if row["gpu_timing"] is None:
                row["status"] = "compared; GPU benchmark report incomplete"
        delta = np.minimum(np.abs(a.astype(np.int16) - b.astype(np.int16)) * 8, 255)
        Image.fromarray(delta.astype(np.uint8)).save(args.diff_dir / (scene + "-diff-x8.png"))
        rows.append(row)
    report = {
        "method": "RGB8 full frames; no resize, alignment, pixel replacement or masking",
        "limits": "platform state, labels, random colours and animation phases may differ; "
                  "QEMU CPU timings are not hardware CPU timings or a speedup measurement",
        "cpu_reference": json.loads((args.cpu_metadata / "manifest.json").read_text()),
        "scenes": rows,
    }
    args.report.with_suffix(".json").write_text(json.dumps(report, indent=2) + "\n")
    with args.report.with_suffix(".csv").open("w") as file:
        fields = ["scene", "status", "max_abs", "psnr_db", "different_pixels", "over_two_pixels",
                  "content_max_abs", "content_psnr_db", "gpu_fps", "gpu_total_us",
                  "cpu_qemu_fps", "cpu_qemu_total_us"]
        writer = csv.DictWriter(file, fields)
        writer.writeheader()
        for row in rows:
            value = {key: row[key] for key in fields if key in row}
            for key in ("max_abs", "psnr_db"):
                value["content_" + key] = row.get("content", {}).get(key, "")
            for key in ("fps", "total_us"):
                value["gpu_" + key] = (row.get("gpu_timing") or {}).get(key, "")
                value["cpu_qemu_" + key] = (row.get("cpu_qemu_timing") or {}).get(key, "")
            writer.writerow(value)
    print(args.report.with_suffix(".csv").read_text())


if __name__ == "__main__":
    main()
