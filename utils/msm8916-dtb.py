#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Prepare a device tree for a RAM boot on MSM8916 with a downstream loader.

The loader matches QCDT-style device trees by qcom,msm-id and qcom,board-id,
which a device tree for the mainline kernel does not carry; both are taken
from the loader's own device table by the caller. The ramoops region keeps
the boot log in RAM across a reset so that it can be read back later.
"""

import argparse
import re
import subprocess
import tempfile


def decompile(dtb):
    return subprocess.run(['dtc', '-I', 'dtb', '-O', 'dts', dtb],
                          check=True, capture_output=True, text=True).stdout


def add_root_cells(text, name, cells):
    value = ' '.join('0x%x' % cell for cell in cells)
    prop = '\t%s = <%s>;\n' % (name, value)
    return re.sub(r'(?m)^(/\s*\{[ \t]*\n)', r'\1' + prop, text, count=1)


def add_ramoops(text, address, size, console, record):
    lines = ['\t\tramoops@%x {\n' % address,
             '\t\t\tcompatible = "ramoops";\n',
             '\t\t\treg = <0x00 0x%x 0x00 0x%x>;\n' % (address, size),
             '\t\t\tno-map;\n',
             '\t\t\trecord-size = <0x%x>;\n' % record,
             '\t\t\tconsole-size = <0x%x>;\n' % console,
             '\t\t\tpmsg-size = <0x00>;\n',
             '\t\t\tftrace-size = <0x00>;\n',
             '\t\t};\n\n']
    node = ''.join(lines)
    match = re.search(r'(?m)^\treserved-memory \{\n(?:.*?\n)*?\t\};\n', text)
    if not match:
        raise SystemExit('device tree has no /reserved-memory node')
    body = match.group(0)
    # Properties must precede subnodes: insert after the last property line.
    subnodes = re.search(r'(?m)^\t\t[a-zA-Z0-9,._-]+@?[a-zA-Z0-9,._-]* \{\n', body)
    if subnodes:
        head = body[:subnodes.start()]
        if not head.endswith('\n\n'):
            head = head.rstrip('\n') + '\n\n'
        body = head + node + body[subnodes.start():]
    else:
        body = body.rstrip('\n').rstrip('};').rstrip('\n') + '\n\n' + node + '\t};\n'
    return text[:match.start()] + body + text[match.end():]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--dtb', required=True, help='base device tree')
    parser.add_argument('--out', required=True)
    parser.add_argument('--msm-id', type=lambda v: int(v, 0), required=True)
    parser.add_argument('--msm-rev', type=lambda v: int(v, 0), default=0)
    parser.add_argument('--board-id', type=lambda v: int(v, 0), action='append',
                        required=True)
    parser.add_argument('--board-subtype', type=lambda v: int(v, 0), action='append',
                        required=True)
    parser.add_argument('--ramoops-address', type=lambda v: int(v, 0))
    parser.add_argument('--ramoops-size', type=lambda v: int(v, 0), default=0x40000)
    parser.add_argument('--ramoops-console', type=lambda v: int(v, 0), default=0x20000)
    parser.add_argument('--ramoops-record', type=lambda v: int(v, 0), default=0x10000)
    args = parser.parse_args()
    if args.board_subtype and len(args.board_subtype) != len(args.board_id):
        raise SystemExit('--board-id and --board-subtype must be given in pairs')

    text = decompile(args.dtb)
    cells = [args.msm_id, args.msm_rev]
    text = add_root_cells(text, 'qcom,msm-id', cells)
    board = []
    for index, ident in enumerate(args.board_id):
        board += [ident, args.board_subtype[index]]
    text = add_root_cells(text, 'qcom,board-id', board)
    if args.ramoops_address is not None:
        text = add_ramoops(text, args.ramoops_address, args.ramoops_size,
                           args.ramoops_console, args.ramoops_record)

    with tempfile.NamedTemporaryFile('w', suffix='.dts', delete=False) as dts:
        dts.write(text)
        path = dts.name
    subprocess.run(['dtc', '-I', 'dts', '-O', 'dtb', '-o', args.out, path],
                   check=True, capture_output=True)
    print('%s: msm-id %#x/%#x board-id %s ramoops %s' % (
        args.out, args.msm_id, args.msm_rev, board,
        '%#x' % args.ramoops_address if args.ramoops_address is not None else 'none'))


main()
