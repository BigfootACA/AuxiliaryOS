#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise the imported parser and the repository configuration contract."""
import os
from pathlib import Path
import fcntl
import pty
import select
import struct
import subprocess
import tempfile
import termios
import time


root = Path(__file__).resolve().parent.parent
output = Path(os.environ.get("O", root / "build-codex")).resolve()
conf = output / "scripts/kconfig/conf"


def environment(directory):
    return dict(os.environ, ARCH=os.environ.get("ARCH", "arm64"), srctree=str(root),
               KCONFIG_CONFIG=str(directory / ".config"),
               KCONFIG_AUTOCONFIG=str(directory / "include/config/auto.conf"),
               KCONFIG_AUTOHEADER=str(directory / "include/generated/autoconf.h"),
               KCONFIG_RUSTCCFG=str(directory / "include/generated/rustc_cfg"))


def run(directory, kconfig, *args):
    subprocess.run([str(conf), *args, str(kconfig)], env=environment(directory), check=True,
                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)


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
''')
    run(directory, fixture, "--alldefconfig")
    run(directory, fixture, "--syncconfig")
    text = (directory / ".config").read_text()
    assert "CONFIG_DRIVER=m" in text and "CONFIG_CORE=y" in text
    assert "CONFIG_DRIVER_MODULE 1" in (directory / "include/generated/autoconf.h").read_text()
    (directory / ".config").write_text("CONFIG_MODULES=y\n# CONFIG_BUS is not set\nCONFIG_DRIVER=m\n")
    run(directory, fixture, "--olddefconfig")
    text = (directory / ".config").read_text()
    assert "CONFIG_DRIVER=m" not in text and "CONFIG_CORE=y" not in text
    for profile in ("full", "qemu", "minimal", "modules", "module-selftest"):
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
        assert "CONFIG_FULL_SELFTEST=y" in make if profile == "full" else "CONFIG_FULL_SELFTEST=y" not in make
        assert "CONFIG_MMC=y" in make if profile == "full" else "CONFIG_MMC=y" not in make
        if profile == "minimal":
            assert "CONFIG_SELFTEST=y" not in make
        if profile != "full":
            for option in ("QCOM_SOC", "GPIO_ROCKCHIP", "SPI_ROCKCHIP",
                           "COMMON_CLK_SUNXI", "SCSI_MPTSAS", "ARM_GIC_V5"):
                assert f"CONFIG_{option}=y" not in make, option
        if profile == "module-selftest":
            assert "CONFIG_MODULE_SELFTEST=y" in make
            assert "CONFIG_NET_ETHERNET=y" not in make
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 100, 0, 0))
    process = subprocess.Popen([str(output / "scripts/kconfig/mconf"), str(root / "Kconfig")],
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
print("Kconfig: tristate, dependencies, generated files and five profile round trips passed")
print("menuconfig: terminal menu and exit passed")
