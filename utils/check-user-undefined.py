#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Ensure the normal user executable rule rejects an undefined function."""
from pathlib import Path
import subprocess
import sys

output = Path(sys.argv[1]).resolve()
target = output / "user/undefined-link.elf"
log = output / "user/undefined-link.log"
target.unlink(missing_ok=True)
result = subprocess.run(
    ["make", "--no-print-directory", f"O={output}", f"ARCH={sys.argv[2]}",
     str(target)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
)
log.write_bytes(result.stdout)
target.unlink(missing_ok=True)
if result.returncode == 0:
    sys.exit("FAIL: a user binary linked an undefined function")
if b"user_link_missing_function" not in result.stdout or not any(
    message in result.stdout for message in (b"undefined reference", b"undefined symbol")
):
    sys.stdout.buffer.write(result.stdout)
    sys.exit("FAIL: the fixture failed without its undefined-symbol diagnostic")
print(f"PASS: undefined user function rejected ({sys.argv[2]}); log: {log}")
