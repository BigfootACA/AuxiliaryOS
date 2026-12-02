#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Generate and evaluate real Qualcomm DSDT devices; requires dtc and ACPICA tools."""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
from uuid import UUID


TOP = Path(__file__).resolve().parents[1]
FIXTURE = TOP / "tests/acpi/qcom-reserved-regions.dts"
PROPERTIES = UUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301").bytes_le
DEVICES = {"PILC": "QCOMF10C", "PEP0": "QCOMF100", "GPU0": "QCOMF18F"}
PIL = {
    "pil-ADSP": (0xB8200000, 0x5780000, 0),
    "pil-ADSP_DTB": (0x9ED80000, 0x80000, 0),
    "pil-CDSP": (0x9D200000, 0x1900000, 0),
    "pil-CDSP_DTB": (0x9EB00000, 0x80000, 0),
    "pil-GFXSUC": (0x19B09A000, 0x2000, 0x1000),
    "pil-VENUS": (0x9C300000, 0x800000, 0),
    "pil-region-SHR0": (0x82600000, 0x100000, 0),
}
CMD_DB = {"cmd-db": (0x81C60000, 0x20000, 0)}
GPU = {"compatible": ("qcom,sm8750-mdss",), "reg-names": "mdss"}


def aml_object(lines):
    line = next(lines)
    if package := re.fullmatch(r"\[Package\] Contains (\d+) Elements:", line):
        return tuple(aml_object(lines) for _ in range(int(package[1])))
    if integer := re.fullmatch(r"\[Integer\] = ([0-9A-Fa-f]+)", line):
        return int(integer[1], 16)
    if string := re.fullmatch(r'\[String\] Length [0-9A-F]+ = "(.*)"', line):
        return string[1]
    if buffer := re.match(r"\[Buffer\] Length 10 = +0000: (.*?)\s*//", line):
        return bytes.fromhex(buffer[1])
    raise ValueError(f"unexpected AML object: {line}")


def evaluate(output, path):
    block = output.split(f"Evaluating {path}\n", 1)[1].split("\n\n", 1)[0]
    header, _, body = block.partition("\n")
    if header.endswith("failed with status AE_NOT_FOUND"):
        return None
    if " returned object " not in header:
        raise ValueError(header)
    lines = iter(line.strip() for line in body.splitlines())
    value = aml_object(lines)
    if next(lines, None) is not None:
        raise ValueError(f"unexpected extra elements in {path}")
    return value


def check_table(source, directory, dtb, expected):
    with (directory / "generate.log").open("w") as log:
        subprocess.run(["bash", source / "utils/acpi-dt-dump.sh", dtb, directory],
                       cwd=source, env=os.environ | {"TMPDIR": str(directory)},
                       stdout=log, stderr=subprocess.STDOUT, check=True)
    with (directory / "iasl.log").open("w") as log:
        subprocess.run(["iasl", "-d", "DSDT.aml"], cwd=directory,
                       stdout=log, stderr=subprocess.STDOUT, check=True)
    paths = [f"\\_SB.{device}.{name}" for device in DEVICES for name in ("_HID", "_DSD")]
    output = subprocess.check_output(["acpiexec", "-di", "-b",
                                      "; ".join(f"evaluate {path}" for path in paths),
                                      "DSDT.aml"], cwd=directory, text=True, stderr=subprocess.STDOUT)
    (directory / "evaluate.log").write_text(output)
    failures = 0
    for device, hid in DEVICES.items():
        path = f"\\_SB.{device}"
        try:
            if evaluate(output, f"{path}._HID") != hid:
                raise ValueError(f"wrong or missing _HID, expected {hid}")
            dsd = evaluate(output, f"{path}._DSD")
            if expected[device] is None:
                if dsd is not None:
                    raise ValueError(f"unexpected _DSD: {dsd!r}")
            else:
                if dsd is None:
                    raise ValueError("missing _DSD")
                uuid, pairs = dsd
                if uuid != PROPERTIES or not isinstance(pairs, tuple):
                    raise ValueError(f"invalid Device Properties package: {dsd!r}")
                if len(pairs) != len(expected[device]) or dict(pairs) != expected[device]:
                    raise ValueError(f"expected {expected[device]!r}, got {pairs!r}")
        except (IndexError, TypeError, ValueError, StopIteration) as error:
            print(f"FAIL {directory.name} {device}: {error}")
            failures += 1
        else:
            print(f"PASS {directory.name} {device}")
    return failures


def downstream_variant(source, dest):
    shutil.copyfile(source, dest)
    names = {
        "adspslpi@9ee00000": "adspslpi_region",
        "q6-adsp-dtb@9ed80000": "q6_adsp_dtb_region",
        "cdsp@9d200000": "cdsp_region",
        "q6-cdsp-dtb@9eb00000": "q6_cdsp_dtb_region",
        "gpu-micro-code@19b09a000": "gpu_microcode_region",
        "spss@9b0a0000": "spss_region_region",
        "video@9c300000": "video_region",
        "global-sync@82600000": "global_sync_region",
    }
    subprocess.run(["fdtput", "-r", dest, "/reserved-memory/shared@81c60000"], check=True)
    for old, name in names.items():
        old_path = f"/reserved-memory/{old}"
        new_path = f"/reserved-memory/{name}@{old.split('@')[1]}"
        reg = subprocess.check_output(["fdtget", "-t", "x", dest, old_path, "reg"], text=True).split()
        subprocess.run(["fdtput", "-c", dest, new_path], check=True)
        subprocess.run(["fdtput", "-t", "x", dest, new_path, "reg", *reg[:4]], check=True)
        subprocess.run(["fdtput", "-r", dest, old_path], check=True)
    subprocess.run(["fdtput", "-t", "x", dest, "/reserved-memory/gpu_microcode_region@19b09a000",
                    "alignment", "0", "1000"], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--source", type=Path, default=TOP, help="generator source tree")
    args = parser.parse_args()
    source = args.source.resolve()
    fixed = args.output.resolve() / "regions"
    absent = fixed.with_name("downstream-without-cmd-db")
    for directory in (fixed, absent):
        directory.mkdir(parents=True, exist_ok=True)
    dtb = fixed / "fixture.dtb"
    subprocess.run(["dtc", "-q", "-o", dtb, FIXTURE], check=True)
    failures = check_table(source, fixed, dtb, {"PILC": PIL, "PEP0": CMD_DB, "GPU0": GPU | CMD_DB})

    variant = absent / dtb.name
    downstream_variant(dtb, variant)
    pil = PIL | {"pil-SPSS": (0x9B0A0000, 0x1E0000, 0)}
    failures += check_table(source, absent, variant, {"PILC": pil, "PEP0": None, "GPU0": GPU})
    print(f"{2 * len(DEVICES)} checks, {failures} failures")
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
