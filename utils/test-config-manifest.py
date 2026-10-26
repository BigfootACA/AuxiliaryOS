#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Reject physical platform drivers accidentally linked into the QEMU profile."""
from pathlib import Path
import re
import sys


objects = Path(sys.argv[1]).read_text().splitlines()
physical = re.compile(
    r"qcom|rockchip|sunxi|sun[0-9]|bcm[0-9]|brcm|allwinner|"
    r"gic-v5|mptsas|megaraid|/dc390/|/scsi/esp/|/scsi/sym/|/scsi/pvscsi/|"
    r"/touchscreen/|nanosic|/input/button/|/input/remote-control/|"
    r"/display/panel/|/display/bridge/|/display/blit2d/|"
    r"/usb/dwc3/|/usb/musb/|/usb/gadget/|/usb/host/(xhci|ehci|ohci)-platform|"
    r"/hwmon/(?!core|iio-hwmon)|/power/supply/(?!supply)|"
    r"pca95|fan53555|sy8106a|ktz8866|fusb302|st-magn|tc956|ipoctal|tpci200"
)
# Shared format, DT compatibility and early console helpers.
helpers = {"kernel/drivers/interaction/display/qcom/format.c.o",
           "kernel/drivers/soc/qcom/acpi-downstream.c.o",
           "kernel/drivers/serial/boot-trace/geni.c.o"}
drivers = ["kernel/drivers/" + item.split("/kernel/drivers/", 1)[1]
           for item in objects if "/kernel/drivers/" in item]
unexpected = [item for item in drivers if physical.search(item) and item not in helpers]
assert not unexpected, "physical drivers in QEMU profile:\n" + "\n".join(unexpected)
for required in ("soc/intc/gic-v2.c.o", "serial/pl01x.c.o", "pci/ecam.c.o",
                 "virtio/core.c.o", "storage/block/virtio-block.c.o"):
    assert "kernel/drivers/" + required in drivers, required
print(f"PASS QEMU archive: {len(drivers)} driver/core objects, no physical platform drivers")
