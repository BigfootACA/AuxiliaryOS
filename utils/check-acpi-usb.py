#!/usr/bin/env python3
import pathlib
import sys

tables = pathlib.Path(sys.argv[1])
dsdt = (tables / "DSDT.aml").read_bytes()
if b"URS0" not in dsdt or b"XHC1" not in dsdt:
    raise SystemExit("USB default OTG or explicit host role is missing")
print("USB default OTG and explicit host roles passed")
