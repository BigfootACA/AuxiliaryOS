#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise the imported parser and the repository configuration contract."""
import os
from pathlib import Path
import platform
import fcntl
import pty
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import termios
import time


root = Path(__file__).resolve().parent.parent
output = Path(os.environ.get("O", root / "build-codex")).resolve()


def host_tools(output):
	host = output / "kconfig-host"
	stamp = host / ".host-machine"
	machine = platform.machine()
	if not stamp.is_file() or stamp.read_text().strip() != machine:
		shutil.rmtree(host, ignore_errors=True)
		host.mkdir(parents=True)
		stamp.write_text(machine + "\n")
	conf = host / "scripts/kconfig/conf"
	mconf = host / "scripts/kconfig/mconf"
	command = ["make", "-s", "-C", str(root), "O=" + str(host),
		"skip-config=y", str(conf), str(mconf)]
	result = subprocess.run(command, stdout=subprocess.PIPE,
		stderr=subprocess.PIPE)
	if result.returncode:
		sys.stderr.buffer.write(result.stdout)
		sys.stderr.buffer.write(result.stderr)
		raise subprocess.CalledProcessError(result.returncode, command)
	return conf, mconf


conf, mconf = host_tools(output)


def environment(directory, arch="arm64"):
    return dict(os.environ, ARCH=arch, srctree=str(root),
               KCONFIG_CONFIG=str(directory / ".config"),
               KCONFIG_AUTOCONFIG=str(directory / "include/config/auto.conf"),
               KCONFIG_AUTOHEADER=str(directory / "include/generated/autoconf.h"),
               KCONFIG_RUSTCCFG=str(directory / "include/generated/rustc_cfg"))


def run(directory, kconfig, *args, arch="arm64", check=True):
    return subprocess.run([str(conf), *args, str(kconfig)],
                   env=environment(directory, arch), check=check,
                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)


with tempfile.TemporaryDirectory(prefix="kconfig-test.", dir=output) as tmp:
    directory = Path(tmp)
    fixture = directory / "Kconfig"
    fixture.write_text('''mainmenu "Parser test"
config MODULES
    bool "Modules"
    modules
    default y
config BUS
    bool "Bus"
    default y
config CORE
    bool
config DRIVER
    tristate "Driver"
    depends on BUS
    select CORE
    default m
    help
      A module needs its common core.
config SOURCE
    string "Source"
    default "/tmp/source with space"
''')
    run(directory, fixture, "--alldefconfig")
    run(directory, fixture, "--syncconfig")
    text = (directory / ".config").read_text()
    assert "CONFIG_DRIVER=m" in text and "CONFIG_CORE=y" in text
    assert "CONFIG_DRIVER_MODULE 1" in (directory / "include/generated/autoconf.h").read_text()
    make = (directory / "include/config/auto.conf").read_text()
    assert 'CONFIG_SOURCE=/tmp/source with space' in make
    (directory / ".config").write_text("CONFIG_MODULES=y\n# CONFIG_BUS is not set\nCONFIG_DRIVER=m\n")
    run(directory, fixture, "--olddefconfig")
    text = (directory / ".config").read_text()
    assert "CONFIG_DRIVER=m" not in text and "CONFIG_CORE=y" not in text
    profiles = ("full", "qemu", "minimal", "modules", "module-selftest",
                "msm8916", "qcs8750", "sc8280xp", "sdm660", "sdm845",
                "sm8550", "sm8750", "sm8850")
    for profile in profiles:
        run(directory, root / "Kconfig",
            f"--defconfig={root}/configs/{profile}_defconfig")
        before = (directory / ".config").read_bytes()
        run(directory, root / "Kconfig", "--olddefconfig")
        assert (directory / ".config").read_bytes() == before
        saved = directory / "defconfig"
        run(directory, root / "Kconfig", f"--savedefconfig={saved}")
        run(directory, root / "Kconfig", f"--defconfig={saved}")
        assert (directory / ".config").read_bytes() == before
        run(directory, root / "Kconfig", "--syncconfig")
        make = (directory / "include/config/auto.conf").read_text()
        assert ("CONFIG_FULL_SELFTEST=y" in make) == (profile == "full")
        generic = ("minimal", "modules", "module-selftest", "qemu")
        assert ("CONFIG_MMC=y" in make) == (profile not in generic)
        if profile == "minimal":
            assert "CONFIG_SELFTEST=y" not in make
        if profile in generic:
            for option in ("QCOM_SOC", "GPIO_ROCKCHIP", "SPI_ROCKCHIP",
                           "COMMON_CLK_SUNXI", "SCSI_MPTSAS"):
                assert f"CONFIG_{option}=y" not in make, option
        if profile == "module-selftest":
            assert "CONFIG_MODULE_SELFTEST=y" in make
            assert "CONFIG_NET_ETHERNET=y" not in make
        if profile == "full":
            for option in ("INPUT_TOUCHPAD", "INPUT_TABLET",
                           "VIRTIO_INPUT", "DISPLAY_PANEL_NOVATEK_NT36532"):
                assert f"CONFIG_{option}=y" in make, option
        if profile == "qemu":
            assert "CONFIG_VIRTIO_INPUT=y" in make
        if profile in ("qemu", "full"):
            configuration = dict(
                line.split("=", 1) for line in make.splitlines()
                if line.startswith("CONFIG_")
            )
            caller_environment = environment(directory)
            caller_environment.update(configuration)
            selection = ("@echo $(filter %/qcom-smp.c.o,$(target-kernel-drivers-soc-cpu)) "
                         "$(filter %/qcom-scm/boot.c.o,$(target-kernel-drivers-soc-firmware))")
            caller = subprocess.run(
                ["make", "-s", "-C", str(root), "O=" + str(output), "skip-config=y",
                 f"--eval=print:;{selection}", "print"],
                env=caller_environment, text=True, capture_output=True, check=True)
            objects = caller.stdout.split()
            assert ("qcom-smp.c.o" in caller.stdout) == (profile == "full")
            assert ("qcom-smp.c.o" in caller.stdout) == (
                "qcom-scm/boot.c.o" in caller.stdout), objects
    for arch in ("x86_64", "riscv64"):
        panel = directory / "nonarm-panel.config"
        panel.write_text("# CONFIG_FULL is not set\n# CONFIG_QEMU is not set\n"
                         "CONFIG_DISPLAY_PANEL_HARDWARE=y\n")
        result = run(directory, root / "Kconfig",
                     f"--defconfig={panel}", arch=arch, check=False)
        assert result.returncode == 0, result.stderr
        (directory / ".config").write_text(
            (directory / ".config").read_text()
            + "CONFIG_DISPLAY_PANEL_NOVATEK_NT36532=y\n")
        result = run(directory, root / "Kconfig", "--olddefconfig",
                     arch=arch, check=False)
        assert result.returncode == 0, result.stderr
        assert "warning:" not in result.stderr.lower(), result.stderr
        assert "unmet direct dependencies" not in result.stderr.lower(), result.stderr
        assert "CONFIG_DISPLAY_PANEL_NOVATEK_NT36532=y" not in (
            directory / ".config").read_text()
        run(directory, root / "Kconfig", "--syncconfig", arch=arch)
        make = (directory / "include/config/auto.conf").read_text()
        assert "CONFIG_DISPLAY_PANEL_NOVATEK_NT36532=y" not in make
        assert "CONFIG_QCOM_SOC=y" not in make
    fixture = directory / "rpmh-supply.config"
    fixture.write_text("# CONFIG_FULL is not set\n# CONFIG_QEMU is not set\n"
                       "CONFIG_ARM64=y\nCONFIG_TOUCHSCREEN_I2C=y\n"
                       "CONFIG_DISPLAY_PANEL_HARDWARE=y\n"
                       "CONFIG_DISPLAY_PANEL_NOVATEK_NT36532=y\n")
    run(directory, root / "Kconfig", f"--defconfig={fixture}")
    run(directory, root / "Kconfig", "--syncconfig")
    make = (directory / "include/config/auto.conf").read_text()
    assert "CONFIG_TOUCHSCREEN_I2C=y" in make
    assert "CONFIG_DISPLAY_PANEL_NOVATEK_NT36532=y" in make
    configuration = dict(
        line.split("=", 1) for line in make.splitlines()
        if line.startswith("CONFIG_")
    )
    assert configuration.get("CONFIG_QCOM_SOC") == "y"
    assert "CONFIG_REGULATOR_QCOM" not in configuration
    caller_environment = environment(directory)
    caller_environment.update(configuration)
    selection = ("@echo $(driver-acpi-$(CONFIG_DISPLAY_PANEL_NOVATEK_NT36532)) "
                 "$(filter %/supply-ready.c.o,$(target-kernel))")
    caller = subprocess.run(["make", "-s", "-C", str(root), "O=" + str(output), "skip-config=y",
                            f"--eval=print:;{selection}", "print"],
                            env=caller_environment,
                            text=True, capture_output=True, check=True)
    assert "novatek-nt36532/acpi.c" in caller.stdout
    assert "supply-ready.c.o" in caller.stdout
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 100, 0, 0))
    process = subprocess.Popen([str(mconf), str(root / "Kconfig")],
                               stdin=slave, stdout=slave, stderr=slave,
                               env=dict(environment(directory), TERM="linux"))
    os.close(slave)
    try:
        screen = bytearray()
        deadline = time.monotonic() + 10
        while b"AuxiliaryOS" not in screen:
            remaining = deadline - time.monotonic()
            assert remaining > 0, "menuconfig did not draw its menu"
            assert select.select([master], [], [], remaining)[0]
            screen.extend(os.read(master, 65536))
        os.write(master, b"\x1b\x1b")
        assert process.wait(timeout=10) == 0
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
        os.close(master)
print(f"Kconfig: tristate, dependencies, generated files and {len(profiles)} profile round trips passed")
print("Kconfig: input gates and non-ARM panel rejection passed")
print("RPMh supply: Novatek dependencies select and link the shared helper")
print("menuconfig: terminal menu and exit passed")
