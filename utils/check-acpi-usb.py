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
for _ in range(count):
    length = struct.unpack_from("<H", dbg2, offset + 1)[0]
    gas = struct.unpack_from("<H", dbg2, offset + 18)[0]
    addresses.append(struct.unpack_from("<Q", dbg2, offset + gas + 4)[0])
    offset += length
if addresses.count(0x0A600000) != 1 or addresses.count(0x0A800000) != 2:
    raise SystemExit("USB maximum-speed did not constrain DBG2 profiles")
print("USB maximum-speed DBG2 profiles passed")
