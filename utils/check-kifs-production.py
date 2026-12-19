#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Reject test inventory or a replaced confd in a production KIFS manifest."""

import importlib.util
from pathlib import Path
import sys

spec = importlib.util.spec_from_file_location(
    "kifs", Path(__file__).with_name("build-kifs-userspace.py"))
kifs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(kifs)
entries = {}
for raw in Path(sys.argv[1]).read_text().splitlines():
    line = kifs.manifest_line(raw)
    if not line:
        continue
    path, kind, source, mode = line.rstrip("\n").split("\t")
    if path in entries:
        raise SystemExit("duplicate KIFS path: " + path)
    entries[path] = (kind, source, mode)
    if (path.startswith("/etc/esysmgr/units/test-") or
            path == "/etc/esysmgr/units/role-probe.yaml" or
            Path(source).name.startswith(("ktest", "role-probe", "confd-test", "test-provider"))):
        raise SystemExit("test fixture in production KIFS: " + path)
confd = entries.get("/bin/confd")
if not confd or confd[0] != "F" or Path(confd[1]).name != "confd.stripped.elf":
    raise SystemExit("production KIFS must contain the production confd")
for path, source in (
        ("/bin/fastboot-installd", "fastboot-installd.stripped.elf"),
        ("/etc/esysmgr/units/fastboot-installd.yaml", "fastboot-installd.yaml")):
    entry = entries.get(path)
    if not entry or entry[0] != "F" or Path(entry[1]).name != source:
        raise SystemExit("production KIFS is missing the installer: " + path)
print(f"production KIFS: {len(entries)} unique paths, production confd and installer, no test fixtures")
