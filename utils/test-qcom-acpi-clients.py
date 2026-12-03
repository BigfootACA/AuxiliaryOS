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
BACKLIGHT = TOP / "tests/acpi/qcom-backlight.dts"
BACKLIGHT_BUS = "/soc/geniqup@8c0000/i2c@888000"
AMPLIFIER = TOP / "tests/acpi/qcom-amplifier.dts"
AMPLIFIER_BUS = "/soc/geniqup@8c0000/i2c@884000"
DISPATCH = TOP / "tests/acpi/dispatch-selftest.c"
DISPATCH_TREE = TOP / "tests/acpi/dispatch.dts"
LIBFDT = ("fdt.c", "fdt_ro.c", "fdt_strerror.c", "fdt_addresses.c", "fdt_rw.c", "fdt_wip.c")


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


def check(source, directory, dtb, expected, resources=None, warnings=(), absent=(), tables=()):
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
    for text in absent:
        if any(line.startswith(("W ", "E ")) and text in line for line in log.splitlines()):
            problems.append(f"unexpected diagnostic containing {text!r}")
    for pattern in tables:
        if not re.search(pattern, dsl):
            problems.append(f"no table text matching {pattern!r}")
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

    cases.add("spi-se4-clock", None, {"NTVT._HID": "CLFN0009"},
              absent=("which this table does not map",),
              tables=(r"Offset \(0x52008\),\s*\n\s*B000,\s*32", r"B000 \|= 0x04000000"))

    def unmapped_clock(dtb):
        fdtput(dtb, "-t", "u", "/soc/geniqup@ac0000/spi@a90000", "clocks",
               str(phandle(dtb, "/soc/clock-controller@100000")), "999")
    cases.add("spi-unmapped-clock", unmapped_clock, {"NTVT._HID": "CLFN0009"},
              warnings=("wants qcom,sm8750-gcc clock 999, which this table does not map",))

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


def backlight(source, output):
    cases = Cases(source, output, BACKLIGHT)
    cases.add("i2c-backlight", None, {"BKLT._HID": "CLFN0006", "BKLA._HID": "CLFN0008"},
              resources={"BKLT": (r'I2cSerialBusV2 \(0x0011,(?s:.*?)"\\\\_SB_\.I2C\d"',),
                         "BKLA": (r'I2cSerialBusV2 \(0x0076,(?s:.*?)"\\\\_SB_\.I2C\d"',)})

    def unknown(dtb):
        fdtput(dtb, "-t", "x", f"{BACKLIGHT_BUS}/backlight@11", "reg", "2c")
    cases.add("i2c-backlight-unknown-address", unknown, {"BKLT._HID": None, "BKLA._HID": "CLFN0008"},
              warnings=("no i2c-backlight part is known at address 0x2c",))

    def no_reg(dtb):
        fdtput(dtb, "-d", f"{BACKLIGHT_BUS}/backlight@11", "reg")
    cases.add("i2c-backlight-no-reg", no_reg, {"BKLT._HID": None, "BKLA._HID": "CLFN0008"},
              warnings=("backlight@11: i2c-backlight has no reg",))

    def two_cells(dtb):
        fdtput(dtb, "-t", "u", BACKLIGHT_BUS, "#address-cells", "2")
        fdtput(dtb, "-t", "u", f"{BACKLIGHT_BUS}/backlight@11", "reg", "0", "17")
        fdtput(dtb, "-t", "u", f"{BACKLIGHT_BUS}/backlight@76", "reg", "0", "118")
    cases.add("i2c-backlight-two-cell-address", two_cells, {"BKLT._HID": None, "BKLA._HID": None},
              warnings=("backlight@11: i2c-backlight reg is not one single-cell address",
                        "backlight@76: i2c-backlight reg is not one single-cell address"))

    def two_entries(dtb):
        fdtput(dtb, "-t", "u", f"{BACKLIGHT_BUS}/backlight@11", "reg", "17", "118")
    cases.add("i2c-backlight-two-reg-entries", two_entries, {"BKLT._HID": None, "BKLA._HID": "CLFN0008"},
              warnings=("backlight@11: i2c-backlight reg is not one single-cell address",))

    def second_bus(dtb, compatible="qcom,i2c-geni"):
        bus = "/soc/geniqup@8c0000/i2c@88c000"
        fdtput(dtb, "-c", bus, f"{bus}/backlight@76")
        fdtput(dtb, "-t", "s", bus, "compatible", compatible)
        fdtput(dtb, "-t", "u", bus, "reg", str(0x88c000), str(0x4000))
        fdtput(dtb, "-t", "u", bus, "interrupts", "0", "585", "4")
        fdtput(dtb, "-t", "u", bus, "#address-cells", "1")
        fdtput(dtb, "-t", "u", bus, "#size-cells", "0")
        fdtput(dtb, "-t", "s", f"{bus}/backlight@76", "compatible", "i2c-backlight")
        fdtput(dtb, "-t", "u", f"{bus}/backlight@76", "reg", str(0x76))
    cases.add("aw99706-second-part", second_bus, {"BKLT._HID": "CLFN0006", "BKLA._HID": "CLFN0008"},
              resources={"BKLA": (r'I2cSerialBusV2 \(0x0076,(?s:.*?)"\\\\_SB_\.I2C1"',
                                  r'_STR, Unicode \("/soc/geniqup@8c0000/i2c@88c000/backlight@76"\)')},
              warnings=("backlight@76 is a second CLFN0008; not published",))

    def first_unpublished(dtb):
        second_bus(dtb, "vendor,unknown-i2c")
    cases.add("aw99706-first-bus-unpublished", first_unpublished, {"BKLT._HID": "CLFN0006", "BKLA._HID": "CLFN0008"},
              resources={"BKLA": (r'I2cSerialBusV2 \(0x0076,(?s:.*?)"\\\\_SB_\.I2C0"',
                                  r'_STR, Unicode \("/soc/geniqup@8c0000/i2c@888000/backlight@76"\)')},
              warnings=("backlight@76 has no published I2C bus",))
    return cases.run()


def amplifier(source, output):
    cases = Cases(source, output, AMPLIFIER)
    cases.add("aw882xx", None, {"AWPA._HID": "CLFN000A", "AWPA.CHNL": 0x4},
              resources={"AWPA": (r'I2cSerialBusV2 \(0x0034,(?s:.*?)I2cSerialBusV2 \(0x0037,'
                                  r'(?s:.*?)GpioIo \((?s:.*?)0x0078(?s:.*?)GpioIo \((?s:.*?)0x0080',)})

    def no_reset(dtb):
        fdtput(dtb, "-d", f"{AMPLIFIER_BUS}/amplifier@37", "reset-gpio")
    cases.add("aw882xx-missing-reset", no_reset, {"AWPA._HID": None},
              warnings=("amplifier@37 has no usable reset GPIO", "AWPA is not published"))

    def wide_channel(dtb):
        fdtput(dtb, "-t", "u", f"{AMPLIFIER_BUS}/amplifier@34", "sound-channel", "4")
    cases.add("aw882xx-wide-channel", wide_channel, {"AWPA._HID": None},
              warnings=("amplifier@34 has no 2-bit sound-channel", "AWPA is not published"))

    def no_channel(dtb):
        fdtput(dtb, "-d", f"{AMPLIFIER_BUS}/amplifier@37", "sound-channel")
    cases.add("aw882xx-missing-channel", no_channel, {"AWPA._HID": None},
              warnings=("amplifier@37 has no 2-bit sound-channel", "AWPA is not published"))

    def five(dtb):
        tlmm = str(phandle(dtb, "/soc/pinctrl@f100000"))
        for address, pin in ((0x35, 121), (0x36, 122), (0x38, 123)):
            node = f"{AMPLIFIER_BUS}/amplifier@{address:x}"
            fdtput(dtb, "-c", node)
            fdtput(dtb, "-t", "s", node, "compatible", "awinic,aw882xx_smartpa")
            fdtput(dtb, "-t", "u", node, "reg", str(address))
            fdtput(dtb, "-t", "u", node, "reset-gpio", tlmm, str(pin), "0")
            fdtput(dtb, "-t", "u", node, "sound-channel", "0")
    cases.add("aw882xx-five-parts", five, {"AWPA._HID": None},
              warnings=("is past the 4 amplifiers CHNL holds", "AWPA is not published"))
    return cases.run()


def haptics(source, output):
    cases = Cases(source, output, AMPLIFIER)
    left = f"{AMPLIFIER_BUS}/amplifier@34"
    right = f"{AMPLIFIER_BUS}/amplifier@37"

    def pair(dtb):
        fdtput(dtb, "-t", "s", left, "compatible", "awinic,haptic_hv_l")
        fdtput(dtb, "-t", "s", right, "compatible", "awinic,haptic_hv_r")
        controller = str(phandle(dtb, "/soc/pinctrl@f100000"))
        fdtput(dtb, "-t", "u", left, "irq-gpio", controller, "96", "0")
        fdtput(dtb, "-t", "u", right, "irq-gpio", controller, "163", "0")

    def explicit_irq(dtb):
        pair(dtb)
        controller = str(phandle(dtb, "/soc/pinctrl@f100000"))
        fdtput(dtb, "-t", "u", left, "interrupt-parent", controller)
        fdtput(dtb, "-t", "u", left, "interrupts", "96", "1")
        fdtput(dtb, "-d", right, "irq-gpio")
        fdtput(dtb, "-t", "u", right, "interrupts-extended", controller, "163", "8")

    def missing_irq(dtb):
        pair(dtb)
        fdtput(dtb, "-d", right, "irq-gpio")

    def disabled(dtb):
        pair(dtb)
        fdtput(dtb, "-t", "s", left, "status", "disabled")
        fdtput(dtb, "-t", "s", right, "status", "disabled")

    cases.add("haptics-pair", pair, {"HAPT._HID": "CLFN000B", "HAPT._STA": 15},
              resources={"HAPT": (r'I2cSerialBusV2 \(0x0034,(?s:.*?)I2cSerialBusV2 \(0x0037,'
                                  r'(?s:.*?)GpioIo \((?s:.*?)0x0078(?s:.*?)GpioIo \((?s:.*?)0x0080'
                                  r'(?s:.*?)GpioInt \(Edge, ActiveLow,(?s:.*?)0x0060'
                                  r'(?s:.*?)GpioInt \(Edge, ActiveLow,(?s:.*?)0x00A3',)})
    cases.add("haptics-explicit", explicit_irq, {"HAPT._HID": "CLFN000B"},
              resources={"HAPT": (r'GpioInt \(Edge, ActiveHigh,(?s:.*?)0x0060'
                                  r'(?s:.*?)GpioInt \(Level, ActiveLow,(?s:.*?)0x00A3',)})
    cases.add("haptics-disabled", disabled, {"HAPT._HID": None})
    cases.add("haptics-missing-irq", missing_irq, {"HAPT._HID": None},
              warnings=("has no usable interrupt GPIO", "HAPT is not published"))
    return cases.run()


def dispatch(source, output):
    directory = output / "dispatch"
    directory.mkdir(parents=True, exist_ok=True)
    dt = source / "kernel/drivers/base/acpi/dt"
    fdt = source / "libs/libfdt/upstream/libfdt"
    drivers = subprocess.check_output(["make", "-s", "-f", source / "kernel/drivers/acpi.mk", "ACPI_DT_HOST=1",
                                       "acpi-sources"], cwd=source, text=True).split()
    sources = [DISPATCH, *sorted(p for p in dt.glob("*.c") if p.name not in ("provider.c", "dispatch.c")),
               *(source / driver for driver in drivers), source / "kernel/firmware/acpi/aml/bytes.c",
               source / "kernel/firmware/acpi/supply-ready.c", *(fdt / name for name in LIBFDT)]
    binary = directory / "dispatch-selftest"
    build = subprocess.run([os.environ.get("CC", "cc"), "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter",
                            "-DACPI_DT_HOST", f"-I{source / 'include'}", f"-I{fdt}", f"-I{dt}", "-o", binary,
                            *sources], text=True, capture_output=True)
    (directory / "build.log").write_text(build.stdout + build.stderr)
    if build.returncode:
        print(f"FAIL dispatch: build failed, see {directory / 'build.log'}")
        return 1, 1
    tree = directory / "dispatch.dtb"
    subprocess.run(["dtc", "-q", "-o", tree, DISPATCH_TREE], check=True)
    run = subprocess.run([binary, tree], text=True, capture_output=True)
    (directory / "run.log").write_text(run.stdout + run.stderr)
    results = [line for line in run.stdout.splitlines() if line.startswith(("PASS ", "FAIL "))]
    for line in results:
        print(f"{line.split(':')[0].replace(' ', ' dispatch-', 1)}{line[line.index(':'):]}")
    failures = sum(line.startswith("FAIL ") for line in results) + (run.returncode not in (0, 1))
    return failures, max(len(results), 1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--source", type=Path, default=TOP, help="generator source tree")
    args = parser.parse_args()
    source = args.source.resolve()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    failures = checks = 0
    for group in (dispatch, touchscreen, backlight, amplifier, haptics):
        failed, run = group(source, output)
        failures += failed
        checks += run
    print(f"{checks} checks, {failures} failures")
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
