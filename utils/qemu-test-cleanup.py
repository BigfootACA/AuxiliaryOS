#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Reclaim only the guests and child controllers registered by a test runner."""

import argparse
import os
from pathlib import Path
import signal
import sys
import time

from efi_input_qmp import EfiInputQmp


def process_info(pid):
    root = Path('/proc') / str(pid)
    try:
        stat = (root / 'stat').read_text().rpartition(')')[2].split()
        if stat[0] == 'Z':
            return None
        arguments = (root / 'cmdline').read_bytes().split(b'\0')
        return root.stat().st_uid, int(stat[1]), stat[19], arguments
    except (FileNotFoundError, ProcessLookupError):
        return None


def wait_for_exit(pid, identity, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        info = process_info(pid)
        if info is None or info[2] != identity:
            return True
        time.sleep(.02)
    info = process_info(pid)
    return info is None or info[2] != identity


def signal_process(pid, identity, signum):
    info = process_info(pid)
    if info is None or info[2] != identity:
        return
    try:
        os.kill(pid, signum)
    except ProcessLookupError:
        pass


def terminate_process(pid, identity):
    signal_process(pid, identity, signal.SIGTERM)
    if wait_for_exit(pid, identity, 1):
        return
    signal_process(pid, identity, signal.SIGKILL)
    if not wait_for_exit(pid, identity, 1):
        raise RuntimeError(f'process {pid} did not exit during test cleanup')


def close_child(pid, parent):
    info = process_info(pid)
    if info is None:
        return
    if info[0] != os.getuid() or info[1] != parent:
        raise RuntimeError(f'refusing to signal unowned test controller {pid}')
    terminate_process(pid, info[2])


def close_guest(pidfile, qmp_path):
    pidfile = Path(pidfile).resolve()
    try:
        pid = int(pidfile.read_text().strip())
    except FileNotFoundError:
        return
    if pid <= 1:
        raise RuntimeError(f'invalid test guest PID in {pidfile}')
    info = process_info(pid)
    if info is None:
        return
    arguments = info[3]
    owned = False
    for index, value in enumerate(arguments[:-1]):
        if value == b'-pidfile' and Path(os.fsdecode(arguments[index + 1])).resolve() == pidfile:
            owned = True
            break
    executable = Path(os.fsdecode(arguments[0])).name
    if info[0] != os.getuid() or not executable.startswith('qemu-system-') or not owned:
        raise RuntimeError(f'refusing to signal a different process from {pidfile}')
    if Path(qmp_path).is_socket():
        qmp = EfiInputQmp(str(qmp_path))
        try:
            try:
                qmp.command('quit')
            except (OSError, RuntimeError):
                # A missing monitor or EOF during quit still needs process cleanup.
                pass
        finally:
            qmp.close()
    if not wait_for_exit(pid, info[2], .3):
        terminate_process(pid, info[2])


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--guest', nargs=2, action='append', default=[], metavar=('PIDFILE', 'QMP'))
    parser.add_argument('--child', type=int, action='append', default=[], metavar='PID')
    args = parser.parse_args()
    errors = []
    for pid in args.child:
        try:
            if pid <= 1:
                raise RuntimeError('invalid child controller PID')
            close_child(pid, os.getppid())
        except (OSError, ValueError, RuntimeError) as error:
            errors.append(str(error))
    for pidfile, qmp_path in args.guest:
        try:
            close_guest(pidfile, qmp_path)
        except (OSError, ValueError, RuntimeError) as error:
            errors.append(str(error))
    for error in errors:
        print('Test cleanup: ' + error, file=sys.stderr)
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(run())
