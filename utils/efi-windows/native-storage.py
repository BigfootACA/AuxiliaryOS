#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Retain native Windows storage state after an original-media acceptance failure."""
import argparse
from pathlib import Path
import signal
import subprocess
import time

from keyboard import EfiInputQmp
from native_console import NativeConsole, compact


STORAGE_QUERIES = (
    ('logical', 'wmic logicaldisk get deviceid,drivetype,volumename'),
    ('physical', 'wmic diskdrive get model,size,status'),
    ('mounts', 'mountvol'),
)


def observe(directory, timeout=150):
    snapshots = [directory / f'native-storage-{name}.ppm' for name, _ in STORAGE_QUERIES]
    text = directory / 'native-storage.txt'
    if text.exists() or any(snapshot.exists() for snapshot in snapshots):
        raise FileExistsError('refusing to overwrite native storage evidence')
    connection = EfiInputQmp(str(directory / 'qmp.sock'))
    console = NativeConsole(connection, directory)
    deadline = time.monotonic() + timeout
    try:
        if not connection.command('query-status')['running']:
            raise RuntimeError('native guest is paused; no diagnostic input sent')
        with text.open('x') as output:
            for name, query in STORAGE_QUERIES:
                marker = 'EFISTORAGE' + name.upper() + 'COMPLETE'
                echo = marker[:10] + '^' + marker[10:]
                command = '%SystemRoot%\\System32\\cmd.exe /d /k ' + query + ' && echo ' + echo
                console.launch(command, deadline, 'native-storage-input')
                # An echoed command line is not evidence that a query ran.
                # The success marker must occupy its own output line.
                observed = console.wait(
                    lambda data: any(compact(line) == marker.lower() for line in data.splitlines()),
                    'native-storage-' + name, deadline,
                )
                output.write(name + '\n' + observed + '\n')
                output.flush()
                print('CAPTURED: verified native ' + name + ' query output', flush=True)
    finally:
        connection.close()


if __name__ == '__main__':
    def cancelled(signum, _frame):
        raise SystemExit(f'native storage observation cancelled by signal {signum}')

    signal.signal(signal.SIGTERM, cancelled)
    signal.signal(signal.SIGHUP, cancelled)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    arguments = parser.parse_args()
    try:
        observe(arguments.directory.resolve())
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        raise SystemExit('INCOMPLETE: ' + str(error))
