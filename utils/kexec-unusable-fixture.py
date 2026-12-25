#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Turn a QEMU virt tree into a kexec handover's: kexec-unusable-fixture.py
MODE TREE KERNEL INITRD.

frag    the handover marker and an unusable-memory bitmap that keeps one page
        in every 64 KiB of RAM away from the loaded kernel, initramfs and
        tree, so no run holds the page tables or the page array; plus a
        reusable and a mapped /reserved-memory node inside that RAM
dense   the same with a page out of every 32 KiB
single  the same with every other page, so no two follow one another
marker  the marker alone (AuxOS must refuse to boot)
badcrc  the frag bitmap with one bit flipped (AuxOS must refuse to boot)

Where QEMU puts things (hw/arm/boot.c): the Image 2 MiB into RAM (plus its
text_offset), the initrd at RAM + min(RAM / 2, 128 MiB) or after the kernel,
the tree after the initrd. Those stay usable with a little room.
"""
import struct
import subprocess
import sys
import zlib

MAGIC, VERSION, GRANULE = 0x4158554D, 2, 4096
STRIDE = {"dense": 32 * 1024, "single": 8 * 1024}
MiB = 1 << 20


def fdtput(tree, *args):
    subprocess.run(["fdtput", tree, *args], check=True)


def memory(tree):
    nodes = subprocess.run(["fdtget", "-l", tree, "/"], check=True, capture_output=True, text=True).stdout.split()
    banks = []
    for node in nodes:
        if not node.startswith("memory"):
            continue
        cells = subprocess.run(["fdtget", "-t", "x", tree, "/" + node, "reg"], check=True,
                               capture_output=True, text=True).stdout.split()
        cells = [int(c, 16) for c in cells]
        for i in range(0, len(cells), 4):
            banks.append(((cells[i] << 32) | cells[i + 1], (cells[i + 2] << 32) | cells[i + 3]))
    return sorted(banks)


def bitmap(banks, keep, flip, stride):
    table, bits = b"", bytearray()
    first = 0
    for base, size in banks:
        pages = size // GRANULE
        table += struct.pack(">QQ", base, pages)
        need = (first + pages + 7) // 8
        bits.extend(b"\0" * (need - len(bits)))
        for off in range(0, size, stride):
            addr = base + off
            if any(lo <= addr < hi for lo, hi in keep):
                continue
            bit = first + off // GRANULE
            bits[bit // 8] |= 1 << (bit % 8)
        first += pages
    head = struct.pack(">IIII", MAGIC, VERSION, GRANULE, len(banks))
    crc = zlib.crc32(head + b"\0" * 8 + table + bytes(bits))
    blob = bytearray(head + struct.pack(">II", crc, 0) + table + bytes(bits))
    if flip:
        blob[-1] ^= 0x80
    return bytes(blob)


def main():
    mode, tree, kernel, initrd = sys.argv[1:5]
    banks = memory(tree)
    ram, ram_size = banks[0]
    with open(kernel, "rb") as f:
        head = f.read(64)
    text_offset, image_size = struct.unpack_from("<QQ", head, 8)
    kernel_end = ram + 2 * MiB + text_offset + image_size
    with open(initrd, "rb") as f:
        f.seek(0, 2)
        initrd_size = f.tell()
    initrd_start = ram + min(ram_size // 2, 128 * MiB)
    if initrd_start < kernel_end:
        initrd_start = kernel_end
    # the tree follows the initrd at a 2 MiB boundary; less room than the page tables need
    keep = [(ram, kernel_end + MiB), (initrd_start, initrd_start + initrd_size + 3 * MiB)]

    fdtput(tree, "-p", "-c", "/chosen")
    fdtput(tree, "/chosen", "auxiliaryos,kexec-handover")
    if mode == "marker":
        return
    # the old system had 2 MiB more than /memory gives this boot (QEMU writes /memory itself), and a pool lies there
    outside = ram + ram_size
    blob = bitmap([(ram, ram_size + 2 * MiB)] + banks[1:], keep, mode == "badcrc",
                  STRIDE.get(mode, 64 * 1024))
    fdtput(tree, "-t", "bx", "/chosen", "auxiliaryos,unusable-memory", *("%02x" % b for b in blob))
    # an ACPI root in a marked page (acpi=on reads it): the firmware source is
    # chosen before the memory map is read and must already leave that page
    # unmapped, which the handover self test checks
    acpi = ram + ram_size // 2
    fdtput(tree, "-t", "x", "/", "auxiliaryos,acpi-root", "%x" % (acpi >> 32), "%x" % (acpi & 0xffffffff))
    # the list of memory the old system shares: that page, by an address in it alone
    fdtput(tree, "-t", "x", "/chosen", "auxiliaryos,shared-memory", "1", "1",
           "%x" % (acpi >> 32), "%x" % ((acpi & 0xffffffff) + 0x40), "0", "0")
    # reserved nodes inside the fragmented RAM: their marked pages stay unmapped
    hole = ram + ram_size // 2 + 64 * MiB
    fdtput(tree, "-p", "-c", "/reserved-memory")
    fdtput(tree, "-t", "x", "/reserved-memory", "#address-cells", "2")
    fdtput(tree, "-t", "x", "/reserved-memory", "#size-cells", "2")
    fdtput(tree, "/reserved-memory", "ranges")
    for name, base, extra in (("handover-reusable", hole, "reusable"), ("handover-mapped", hole + 4 * MiB, None)):
        node = "/reserved-memory/%s@%x" % (name, base)
        fdtput(tree, "-p", "-c", node)
        fdtput(tree, "-t", "x", node, "reg", "%x" % (base >> 32), "%x" % (base & 0xffffffff), "0", "200000")
        if extra:
            fdtput(tree, node, extra)
    # a device without a driver names the reusable one: only its marked pages stay reserved
    pool = "/reserved-memory/handover-reusable@%x" % hole
    fdtput(tree, "-t", "s", pool, "compatible", "shared-dma-pool")
    fdtput(tree, "-t", "x", pool, "phandle", "7e57")
    fdtput(tree, "-p", "-c", "/handover-consumer")
    fdtput(tree, "-t", "s", "/handover-consumer", "compatible", "auxiliaryos,test-no-driver")
    fdtput(tree, "-t", "x", "/handover-consumer", "memory-region", "7e57")
    # one past the RAM the bitmap covers, one in RAM this boot is not given: neither is AuxOS's to hand out
    for name, base in (("handover-uncovered", outside + 2 * MiB), ("handover-outside", outside)):
        pool = "/reserved-memory/%s@%x" % (name, base)
        fdtput(tree, "-p", "-c", pool)
        fdtput(tree, "-t", "x", pool, "reg", "%x" % (base >> 32), "%x" % (base & 0xffffffff), "0", "200000")
        fdtput(tree, "-t", "s", pool, "compatible", "shared-dma-pool")
        fdtput(tree, pool, "reusable")


if __name__ == "__main__":
    main()
