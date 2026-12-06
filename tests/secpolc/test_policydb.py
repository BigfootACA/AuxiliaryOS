#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run the kernel policy reader against the compiler's hostile corpus."""
import json
import os
import pathlib
import hashlib
import struct
import subprocess
import sys

directory = pathlib.Path(sys.argv[1])
runner = os.environ['POLICYDB_TEST']
failures = 0
manifest = json.loads((directory / 'manifest.json').read_text())
original = bytearray((directory / 'valid.bin').read_bytes())


def section(number):
    return struct.unpack_from('<QQ', original, 80 + (number - 1) * 24 + 8)[0]


def mutate(name, offset, value, width=4):
    data = original.copy()
    struct.pack_into('<I' if width == 4 else '<Q', data, offset, value)
    data[32:64] = bytes(32)
    data[32:64] = hashlib.sha256(data).digest()
    filename = 'reader-' + name + '.bin'
    (directory / filename).write_bytes(data)
    manifest.append({'file': filename, 'previous_serial': 0, 'accepted': False})


mutate('class-schema', section(2) + 8, 2)
mutate('class-reserved', section(2) + 12, 1)
mutate('permission-owner', section(3) + 4, 1)
mutate('type-flags', section(4) + 4, 1)
mutate('member-range-overflow', section(5) + 8, 0xffffffff)
mutate('condition-self-reference', section(11) + 4, 0xffffffff)
mutate('condition-underflow', section(11), 2)
mutate('condition-node-limit', section(10) + 4, 65)
mutate('constraint-type-confusion', section(13) + 4, 0)
mutate('constraint-stack', section(12) + 8, 1)
mutate('transition-result', section(8) + 16, 0xffffffff)
mutate('level-category-range', section(15) + 8, 0xffffffff)
mutate('context-reserved', section(17) + 12, 1)
mutate('noncanonical-string-offset', section(4), 2)
mutate('unknown-header-flag', 80 + 4, 2)
mutate('symbol-cycle', section(6), 0xffffffff)
oversized = directory / 'reader-oversized.bin'
with oversized.open('wb') as output:
    output.truncate(16 * 1024 * 1024 + 1)
manifest.append({'file': oversized.name, 'previous_serial': 0, 'accepted': False})
for item in manifest:
    result = subprocess.run([runner, str(directory / item['file']),
                             str(item['previous_serial'])], check=False)
    accepted = result.returncode == 0
    passed = result.returncode in (0, 3) and accepted == item['accepted']
    print(f"policydb: {item['file']}: {'PASS' if passed else 'FAIL'}", flush=True)
    failures += not passed
print(f'policydb: {len(manifest)} checks, {failures} failures')
sys.exit(bool(failures))
