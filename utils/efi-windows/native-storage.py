#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Retain native Windows storage state after an original-media acceptance failure."""
import argparse
from pathlib import Path
import signal
import subprocess
import time

from keyboard import EfiInputQmp, send_key, type_text


STORAGE_QUERIES = (
    ('logical', 'cmd /k wmic logicaldisk get deviceid,drivetype,volumename'),
    ('physical', 'cls & wmic diskdrive get model,size,status'),
    ('mounts', 'cls & mountvol'),
)


def observe(directory):
    snapshots = [directory / f'native-storage-{name}.ppm' for name, _ in STORAGE_QUERIES]
    text = directory / 'native-storage.txt'
    if text.exists() or any(snapshot.exists() for snapshot in snapshots):
        raise FileExistsError('refusing to overwrite native storage evidence')
    connection = EfiInputQmp(str(directory / 'qmp.sock'))
    try:
        if not connection.command('query-status')['running']:
            raise RuntimeError('native guest is paused; no diagnostic input sent')
        send_key(connection, ['meta_l', 'r'])
        time.sleep(2)
        send_key(connection, ['ctrl', 'a'])
        for (_, command), snapshot in zip(STORAGE_QUERIES, snapshots):
            type_text(connection, command, enter=True)
            time.sleep(8)
            connection.command('screendump', {'filename': str(snapshot)})
    finally:
        connection.close()
    print('CAPTURED: native logical disks, physical disks and mount points', flush=True)
    with text.open('x') as output:
        for (name, _), snapshot in zip(STORAGE_QUERIES, snapshots):
            result = subprocess.run(
                ['tesseract', str(snapshot), 'stdout', '--psm', '6'],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=10,
            )
            output.write(name + '\n' + result.stdout)
            if result.returncode:
                raise RuntimeError('native storage OCR failed: ' + result.stderr.strip()[:160])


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
