#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Keep the built-in account, group and filesystem ownership tables aligned."""

import re
from pathlib import Path

root = Path(__file__).resolve().parent.parent
accounts = (root / "include/kernel/fs/accounts.h").read_text()
contents = (root / "kernel/fs/kifs/contents.h").read_text()
fs_config = (root / "data/security/fs_config").read_text().splitlines()

def number(name):
    match = re.search(rf"#define\s+{name}\s+(\d+)", accounts)
    if not match:
        raise SystemExit(f"missing {name}")
    return int(match.group(1))

storaged_uid = number("AUX_ACCOUNT_STORAGED_UID")
storaged_gid = number("AUX_GROUP_STORAGED_GID")
adb_gid = number("AUX_GROUP_ADB_GID")
storage_gid = number("AUX_GROUP_STORAGE_GID")
if '"ntpd:x:994:994:' not in contents:
    raise SystemExit("ntpd passwd entry is missing")
if '"storage:x:" KIFS_STR(AUX_GROUP_STORAGE_GID)' not in contents:
    raise SystemExit("storage group entry is missing")
if '"adb:x:" KIFS_STR(AUX_GROUP_ADB_GID)' not in contents:
    raise SystemExit("adb group entry is missing")
if not re.search(
        r'"storaged:x:"\s*KIFS_STR\(AUX_ACCOUNT_STORAGED_UID\)\s*":"\s*'
        r'KIFS_STR\(AUX_GROUP_STORAGED_GID\)', contents):
    raise SystemExit("storaged passwd uid and gid are not aligned")
rules = [line.split() for line in fs_config if line and not line.startswith('#')]
adb = next((rule for rule in rules if rule[0] == "/etc/adb/adb_keys"), None)
if not adb or int(adb[1]) != 0 or int(adb[2]) != adb_gid:
    raise SystemExit("adb_keys fs_config does not use the adb group")
if len({storaged_gid, adb_gid, storage_gid}) != 3:
    raise SystemExit("storaged, adb and storage groups share a number")
if (storaged_uid != 995 or storaged_gid != 1015 or
        adb_gid != 999 or storage_gid != 1000):
    raise SystemExit("storage account constants changed without table review")
print("account tables: passwd/group/fs_config ownership is consistent")
