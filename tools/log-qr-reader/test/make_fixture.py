#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Create a deterministic, realistically varied kernel-log test payload."""
import random
import sys

SUBSYS = ['clk', 'pci', 'iommu', 'usb', 'drm', 'net', 'mmc', 'regulator',
          'gpio', 'irq', 'sched', 'rcu', 'block', 'input', 'firmware']
MSG = ['probe complete', 'requested resource busy, retrying', 'link up',
       'link down', 'clock rate changed to %d Hz', 'assigned IRQ %d',
       'failed to get supplier', 'deferred probe pending',
       'firmware loaded from flash', 'registered device',
       'power domain enabled', 'reset released', 'timeout waiting for ready']


def make(out, size):
    rnd = random.Random(0x8750)
    lines = [
        'Linux version 6.12.0-test (build@host) (gcc 15.2.0) #1 SMP\n',
        'Command line: console=tty0 loglevel=6 quiet\n',
        'Uptime: 42.318 s\n',
        'Memory: 3921404K total, 3182448K available, 738956K used\n',
        'not-started: example@0 (supplier clock missing)\n',
        'not-started: display@1 (panel not found)\n',
        'last error: example 1234:5678: deferred probe pending\n',
        'boot reason: power key\n',
    ]
    total = sum(len(line.encode()) for line in lines)
    i = 0
    while total < size:
        i += 1
        t = i * 0.013
        sub = SUBSYS[rnd.randrange(len(SUBSYS))]
        msg = MSG[rnd.randrange(len(MSG))]
        if '%d' in msg:
            msg = msg % rnd.randrange(100, 100000)
        level = ''
        if i % 97 == 0:
            level = 'ERROR: '
        elif i % 37 == 0:
            level = 'WARNING: '
        line = '[%12.6f] %s%d: %s%s (id %08x, irq %d, cpu %d)\n' % (
            t, level, i, sub, msg, rnd.getrandbits(32), rnd.randrange(64),
            rnd.randrange(8))
        lines.append(line)
        total += len(line.encode())
        if i % 211 == 0:
            extra = '[%12.6f] state: 溫度 %d.%d C, 電壓 %d mV, 風扇 %d rpm\n' % (
                t, rnd.randrange(30, 80), rnd.randrange(10), rnd.randrange(700, 1200),
                rnd.randrange(0, 5000))
            lines.append(extra)
            total += len(extra.encode())
    with open(out, 'w', encoding='utf-8') as f:
        f.write(''.join(lines))


if __name__ == '__main__':
    make(sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 120000)
