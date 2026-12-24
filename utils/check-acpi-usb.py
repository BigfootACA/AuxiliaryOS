#!/usr/bin/env python3
import pathlib
import struct
import sys

tables = pathlib.Path(sys.argv[1])
dsdt = (tables / "DSDT.aml").read_bytes()
if b"URS0" not in dsdt or b"XHC1" not in dsdt:
    raise SystemExit("USB default OTG or explicit host role is missing")
print("USB default OTG and explicit host roles passed")

dbg2 = (tables / "DBG2.aml").read_bytes()
offset, count = struct.unpack_from("<II", dbg2, 36)
addresses = []
oem = []
for _ in range(count):
    length = struct.unpack_from("<H", dbg2, offset + 1)[0]
    gas = struct.unpack_from("<H", dbg2, offset + 18)[0]
    addresses.append(struct.unpack_from("<Q", dbg2, offset + gas + 4)[0])
    oem_offset = struct.unpack_from("<H", dbg2, offset + 10)[0]
    oem_length = struct.unpack_from("<H", dbg2, offset + 8)[0]
    oem.append(dbg2[offset + oem_offset:offset + oem_offset + oem_length])
    offset += length
if addresses.count(0x0A600000) != 1 or addresses.count(0x0A800000) != 1:
    raise SystemExit("USB maximum-speed did not constrain DBG2 profiles")
print("USB maximum-speed DBG2 profiles passed")
if len(oem[0]) != 148 or struct.unpack_from("<I", oem[0], 8)[0] != 2:
    raise SystemExit("SDM845 debug fixups do not match the reference")
if oem[0][140] != 0 or oem[1][140] != 1:
    raise SystemExit("USB debug core selection does not match DT")
print("SDM845 debug fixups and core selection passed")

dbg2 = (pathlib.Path(sys.argv[2]) / "DBG2.aml").read_bytes()
offset, count = struct.unpack_from("<II", dbg2, 36)
profiles = []
for _ in range(count):
    length = struct.unpack_from("<H", dbg2, offset + 1)[0]
    gas = struct.unpack_from("<H", dbg2, offset + 18)[0]
    address = struct.unpack_from("<Q", dbg2, offset + gas + 4)[0]
    oem_length, oem_offset = struct.unpack_from("<HH", dbg2, offset + 8)
    data = dbg2[offset + oem_offset:offset + oem_offset + oem_length]
    profiles.append((address, data))
    offset += length
if [addr for addr, _ in profiles] != [0x0A600000, 0x0A800000, 0x0A900000, 0x0A800000]:
    raise SystemExit("maximum-speed or unmatched controller profile is incorrect")
if any(struct.unpack_from("<I", data, 8)[0] != 3 for _, data in (profiles[0], profiles[1], profiles[3])):
    raise SystemExit("SM8750 debug fixups do not match the reference")
if profiles[2][1]:
    raise SystemExit("unknown controller inherited another SoC's debug fixups")
print("SM8750 profiles, speed limits and unknown-controller isolation passed")

dbg2 = (pathlib.Path(sys.argv[3]) / "DBG2.aml").read_bytes()
offset, count = struct.unpack_from("<II", dbg2, 36)
ports = {}
for _ in range(count):
    length = struct.unpack_from("<H", dbg2, offset + 1)[0]
    gas, sizes = struct.unpack_from("<HH", dbg2, offset + 18)
    address = struct.unpack_from("<Q", dbg2, offset + gas + 4)[0]
    extent = struct.unpack_from("<I", dbg2, offset + sizes)[0]
    oem_length, oem_offset = struct.unpack_from("<HH", dbg2, offset + 8)
    ports[address] = (extent, dbg2[offset + oem_offset:offset + oem_offset + oem_length])
    offset += length
if sorted(ports) != [0x0A600000, 0x0A800000, 0x0A900000, 0x0AA00000]:
    raise SystemExit("a controller of the vendor device tree is missing")
for address, core in ((0x0A600000, 0), (0x0A800000, 1)):
    extent, data = ports[address]
    if len(data) != 148 or struct.unpack_from("<I", data, 8)[0] != 3 or data[140] != core:
        raise SystemExit("an eUSB2 controller lacks its debug fixups or core number")
    if extent <= 0xF88B4:
        raise SystemExit("the debug port does not cover the fixups' registers")
if ports[0x0A900000][1] or ports[0x0AA00000][1]:
    raise SystemExit("another PHY or vendor inherited the eUSB2 debug fixups")
print("eUSB2 profiles without debug properties passed")
