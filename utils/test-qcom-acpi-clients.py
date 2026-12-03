#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Generate and evaluate Qualcomm DSDT client devices from downstream trees; requires dtc and ACPICA tools."""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess


TOP = Path(__file__).resolve().parents[1]
TOUCH = TOP / "tests/acpi/qcom-touchscreen.dts"
TOUCH_NODE = "/soc/geniqup@ac0000/spi@a90000/touchscreen@0"


def aml_object(lines):
    line = next(lines)
    if integer := re.fullmatch(r"\[Integer\] = ([0-9A-Fa-f]+)", line):
        return int(integer[1], 16)
    if string := re.fullmatch(r'\[String\] Length [0-9A-F]+ = "(.*)"', line):
        return string[1]
    raise ValueError(f"unexpected AML object: {line}")


def evaluate(output, path):
    block = output.split(f"Evaluating {path}\n", 1)[1].split("\n\n", 1)[0]
    header, _, body = block.partition("\n")
    if header.endswith("failed with status AE_NOT_FOUND"):
        return None
    if " returned object " not in header:
        raise ValueError(header)
    return aml_object(iter(line.strip() for line in body.splitlines()))


def fdtput(dtb, *arguments):
    subprocess.run(["fdtput", str(dtb), *arguments], check=True)


def phandle(dtb, path):
    return int(subprocess.check_output(["fdtget", "-t", "u", str(dtb), path, "phandle"], text=True))


def generate(source, directory, dtb):
    log = directory / "generate.log"
    with log.open("w") as stream:
        subprocess.run(["bash", source / "utils/acpi-dt-dump.sh", dtb, directory],
                       cwd=source, env=os.environ | {"TMPDIR": str(directory)},
                       stdout=stream, stderr=subprocess.STDOUT, check=True)
    with (directory / "iasl.log").open("w") as stream:
        subprocess.run(["iasl", "-d", "DSDT.aml"], cwd=directory, stdout=stream, stderr=subprocess.STDOUT, check=True)
    return log.read_text(), (directory / "DSDT.dsl").read_text()


def device_block(dsl, name):
    match = re.search(rf"\n( +)Device \({name}\)\n\1\{{\n(.*?)\n\1\}}\n", dsl, re.S)
    return match[2] if match else None


def check(source, directory, dtb, expected, resources=None, warnings=()):
    log, dsl = generate(source, directory, dtb)
    paths = [f"\\_SB.{name}" for name in expected]
    output = subprocess.check_output(["acpiexec", "-di", "-b", "; ".join(f"evaluate {path}" for path in paths),
                                      "DSDT.aml"], cwd=directory, text=True, stderr=subprocess.STDOUT)
    (directory / "evaluate.log").write_text(output)
    problems = []
    for name, value in expected.items():
        actual = evaluate(output, f"\\_SB.{name}")
        if actual != value:
            problems.append(f"{name} is {actual!r}, expected {value!r}")
    for device, patterns in (resources or {}).items():
        block = device_block(dsl, device) or ""
        for pattern in patterns:
            if not re.search(pattern, block):
                problems.append(f"{device} has no resource matching {pattern!r}")
    for text in warnings:
        if not any(line.startswith("W ") and text in line for line in log.splitlines()):
            problems.append(f"no warning containing {text!r}")
    problems += [f"compiler: {line}" for line in log.splitlines() if re.search(r"\b(warning|error):", line)]
    if problems:
        print(f"FAIL {directory.name}: " + "; ".join(problems))
        return 1
    print(f"PASS {directory.name}")
    return 0


class Cases:
    def __init__(self, source, output, fixture):
        self.source = source
        self.output = output
        self.base = output / f"{fixture.stem}.dtb"
        subprocess.run(["dtc", "-q", "-o", self.base, fixture], check=True)
        self.cases = []

    def add(self, name, edit, *arguments, **keywords):
        directory = self.output / name
        directory.mkdir(parents=True, exist_ok=True)
        dtb = directory / "fixture.dtb"
        shutil.copyfile(self.base, dtb)
        if edit:
            edit(dtb)
        self.cases.append((directory, dtb, arguments, keywords))

    def run(self):
        return sum(check(self.source, directory, dtb, *arguments, **keywords)
                   for directory, dtb, arguments, keywords in self.cases), len(self.cases)


def touchscreen(source, output):
    cases = Cases(source, output, TOUCH)
    cases.add("nt36536", None, {"NTVT._HID": "CLFN0009", "NTVT.PWMM": 118, "NTVT.PHMM": 190},
              resources={"NTVT": (r'SpiSerialBusV2 \(0x0000,(?s:.*?)0x00989680,(?s:.*?)"\\\\_SB_\.SPI5"',
                                  r"GpioInt \(Edge, ActiveHigh,(?s:.*?)0x00A2")})

    def nt36532(dtb):
        fdtput(dtb, "-t", "s", TOUCH_NODE, "pinctrl-names", "default")
        fdtput(dtb, "-t", "u", TOUCH_NODE, "novatek,lcd_id-gpio", str(phandle(dtb, "/soc/pinctrl@f100000")), "50", "0")
    cases.add("nt36532", nt36532, {"NTVT._HID": "CLFN0001", "NTVT.PWMM": None, "NTVT.PHMM": None})

    def disagree(dtb):
        fdtput(dtb, "-t", "u", "/dsi-panels/panel-b", "qcom,mdss-pan-physical-width-dimension", "120")
    cases.add("nt36536-panels-disagree", disagree, {"NTVT._HID": "CLFN0009", "NTVT.PWMM": None, "NTVT.PHMM": None},
              warnings=("no single panel size",))

    def unsized(dtb):
        fdtput(dtb, "-d", TOUCH_NODE, "panel")
    cases.add("nt36536-no-panel", unsized, {"NTVT._HID": "CLFN0009", "NTVT.PWMM": None, "NTVT.PHMM": None},
              warnings=("no single panel size",))

    def partly_sized(dtb):
        fdtput(dtb, "-d", "/dsi-panels/panel-b", "qcom,mdss-pan-physical-height-dimension")
    cases.add("nt36536-partly-sized-panels", partly_sized,
              {"NTVT._HID": "CLFN0009", "NTVT.PWMM": None, "NTVT.PHMM": None}, warnings=("no single panel size",))

    def dangling(dtb):
        fdtput(dtb, "-t", "u", TOUCH_NODE, "panel", str(phandle(dtb, "/dsi-panels/panel-a")), "57005")
    cases.add("nt36536-dangling-panel", dangling, {"NTVT._HID": "CLFN0009", "NTVT.PWMM": None, "NTVT.PHMM": None},
              warnings=("no single panel size",))
    return cases.run()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--source", type=Path, default=TOP, help="generator source tree")
    args = parser.parse_args()
    source = args.source.resolve()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    failures = checks = 0
    for group in (touchscreen,):
        failed, run = group(source, output)
        failures += failed
        checks += run
    print(f"{checks} checks, {failures} failures")
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
