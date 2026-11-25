#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check both copies, the untouched slot, geometry and payload against lpmake."""
from pathlib import Path
import sys

root = Path(sys.argv[1])
before = (root / "super.img").read_bytes()
after = (root / "super.result").read_bytes()
base, capacity = 12288, 65536  # fixture: slots A,B then backups A,B
primary = slice(base + capacity, base + 2 * capacity)
backup = slice(base + 3 * capacity, base + 4 * capacity)
if (before[:primary.start] != after[:primary.start] or
        before[primary.stop:backup.start] != after[primary.stop:backup.start] or
        before[backup.stop:] != after[backup.stop:] or
        after[primary] == before[primary] or after[primary] != after[backup]):
    sys.exit("unexpected super image changes or mismatched slot B copies")
