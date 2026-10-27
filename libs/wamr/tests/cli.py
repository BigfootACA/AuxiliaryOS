#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
import pathlib
import subprocess
import sys

binary, directory = map(pathlib.Path, sys.argv[1:])
cases = [
    (['--selftest', str(directory)], 0, ''),
    (['--help'], 0, 'wasm'),
    ([str(directory / 'ok.wasm')], 0, ''),
    (['-l', 'wasm', str(directory / 'ok.wasm')], 0, ''),
    (['-l', 'wasm'], 2, 'requires a binary file'),
    (['-l', 'wasm', '-e', 'anything'], 2, 'requires a binary file'),
    ([str(directory / 'loop.wasm')], 1, 'instruction limit exceeded'),
    ([str(directory / 'nonzero.wasm')], 1, 'returned 7'),
    ([str(directory / 'grow.wasm')], 0, ''),
    ([str(directory / 'start.wasm')], 1, 'unsupported'),
    ([str(directory / 'loop-__wasm_call_ctors.wasm')], 1, 'unsupported'),
    ([str(directory / 'import.wasm')], 1, 'unsupported'),
    ([str(directory / 'large-memory.wasm')], 1, 'unsupported'),
    ([str(directory / 'bad-section.wasm')], 1, 'malformed'),
]
for args, status, message in cases:
    result = subprocess.run([str(binary), *args], timeout=10,
                            capture_output=True, text=True)
    assert result.returncode == status, (args, result.returncode, result.stderr)
    assert message in result.stderr + result.stdout, (args, result.stderr)
print(f'wasm CLI: {len(cases)} cases passed (host backend stubs)')
