#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run the native ARM64 and x86 kernel/userspace suites concurrently."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--arm64-command', required=True,
                        help='ARM64 full-suite command, including its host and O=')
    parser.add_argument('--x86-command', required=True,
                        help='native x86 runner command, including its host and O=')
    parser.add_argument('--logdir', type=Path, required=True)
    args = parser.parse_args()
    if not args.arm64_command.strip() or not args.x86_command.strip():
        parser.error('both suite commands must be nonempty')
    if args.logdir.exists():
        parser.error('logdir already exists')
    args.logdir.mkdir(parents=True)
    running = {}
    results = {}
    started = time.monotonic()
    for name, command in [('arm64', args.arm64_command), ('x86', args.x86_command)]:
        env = os.environ.copy()
        # A filtered diagnostic cannot replace either complete profile.
        for key in ('RUN_TEST_GROUPS', 'X86_KTEST_ONLY'):
            env.pop(key, None)
        if name == 'x86':
            env['X86_TEST_CASES'] = 'kernel user'
        log = (args.logdir / f'{name}.log').open('w')
        process = subprocess.Popen(['bash', '-lc', command], env=env,
                                   stdout=log, stderr=subprocess.STDOUT)
        running[name] = (process, log, time.monotonic())
        print(f'{name}: started pid={process.pid}', flush=True)
    while running:
        for name, (process, log, begin) in list(running.items()):
            status = process.poll()
            if status is None:
                continue
            log.close()
            elapsed = time.monotonic() - begin
            results[name] = {'status': status, 'seconds': elapsed}
            print(f'{name}: status={status} seconds={elapsed:.3f}', flush=True)
            del running[name]
        if running:
            time.sleep(.2)
    elapsed = time.monotonic() - started
    arm64 = results['arm64']['seconds']
    summary = {'profiles': results, 'seconds': elapsed,
               'added_seconds_over_arm64': max(0, elapsed - arm64)}
    (args.logdir / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
    good = all(result['status'] == 0 for result in results.values())
    print(f'{"PASS" if good else "FAIL"}: ARM64 full suite and x86 kernel/user; '
          f'wall={elapsed:.3f}s added={summary["added_seconds_over_arm64"]:.3f}s')
    return 0 if good else 1


if __name__ == '__main__':
    sys.exit(main())
