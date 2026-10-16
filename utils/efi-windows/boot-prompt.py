#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Observe an original Windows optical prompt and deliver one acknowledged key."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import signal
import subprocess
import time

from keyboard import EfiInputQmp


def qmp_command(directory, name, arguments=None):
    connection = EfiInputQmp(str(directory / 'qmp.sock'))
    try:
        return connection.command(name, arguments)
    finally:
        connection.close()


def key_event(down):
    return {'type': 'key', 'data': {'down': down, 'key': {'type': 'qcode', 'data': 'ret'}}}


def console_candidate(contents):
    header = re.match(rb'P6\s+(\d+)\s+(\d+)\s+255(?:\r\n|[ \t\r\n])', contents)
    if not header:
        raise RuntimeError('unexpected QMP prompt snapshot format')
    width, height = map(int, header.groups())
    pixels = contents[header.end():]
    if not width or not height or len(pixels) != width * height * 3:
        raise RuntimeError('invalid QMP prompt snapshot dimensions')
    split = width * min(height, 48) * 3
    top, bottom = pixels[:split], pixels[split:]
    # The optical prompt occupies the top of a cleared console. Avoid OCR
    # layout analysis of the dense boot log; allow a small cursor below it.
    return any(top) and len(bottom) - bottom.count(0) <= 512 * 3


def recognize(current):
    cropped = current.with_name('boot-prompt-line.pgm')
    result = subprocess.run(
        ['magick', str(current), '-crop', '8192x48+0+0', '+repage', str(cropped)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5,
    )
    if result.returncode:
        raise RuntimeError('prompt crop failed: ' + result.stderr.strip()[:160])
    result = subprocess.run(
        ['tesseract', str(cropped), 'stdout', '--psm', '6'],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5,
    )
    if result.returncode:
        raise RuntimeError('prompt OCR failed: ' + result.stderr.strip()[:160])
    return result.stdout


def observe(directory, timeout, initial_delay=0, interval=.1, hold=.5):
    if timeout <= 0 or initial_delay < 0 or interval <= 0 or hold <= 0:
        raise ValueError('observation intervals must be positive, with a nonnegative initial delay')
    evidence = directory / 'boot-prompt-observed.ppm'
    if evidence.exists():
        raise FileExistsError('refusing a second prompt input in the same case')
    current = directory / 'boot-prompt-current.ppm'
    started = time.monotonic()
    deadline = started + timeout
    running_since = None
    initial_complete = False
    previous = None
    while time.monotonic() < deadline:
        if not qmp_command(directory, 'query-status')['running']:
            if not initial_complete:
                running_since = None
            time.sleep(interval)
            continue
        if running_since is None:
            running_since = time.monotonic()
        if not initial_complete and time.monotonic() - running_since < initial_delay:
            time.sleep(interval)
            continue
        initial_complete = True
        qmp_command(directory, 'screendump', {'filename': str(current)})
        contents = current.read_bytes()
        digest = hashlib.sha256(contents).hexdigest()
        if digest != previous and console_candidate(contents):
            previous = digest
            text = recognize(current)
            if re.search(r'press\s+any\s+key\s+to\s+boot.*(?:cd|dvd)', text, re.IGNORECASE | re.DOTALL):
                with evidence.open('xb') as stream:
                    stream.write(contents)
                with (directory / 'boot-prompt-observed.txt').open('x') as stream:
                    stream.write(text)
                try:
                    qmp_command(directory, 'input-send-event', {'events': [key_event(True)]})
                    pressed = time.monotonic() - started
                    time.sleep(hold)
                finally:
                    qmp_command(directory, 'input-send-event', {'events': [key_event(False)]})
                with (directory / 'boot-prompt-input.json').open('x') as stream:
                    json.dump({'sha256': digest, 'pressed_seconds': pressed, 'released_seconds': time.monotonic() - started}, stream)
                    stream.write('\n')
                print('PASS: original optical prompt observed; one Return down/up acknowledged', flush=True)
                return
        time.sleep(interval)
    raise RuntimeError('original optical prompt was not observed before the deadline')


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    parser.add_argument('--timeout', type=float, default=180)
    parser.add_argument('--initial-delay', type=float, default=0)
    args = parser.parse_args()
    observe(args.directory.resolve(), args.timeout, args.initial_delay)


if __name__ == '__main__':
    def cancelled(signum, _frame):
        raise SystemExit(f'optical prompt observation cancelled by signal {signum}')

    signal.signal(signal.SIGTERM, cancelled)
    signal.signal(signal.SIGHUP, cancelled)
    try:
        run()
    except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
        raise SystemExit('INCOMPLETE: ' + str(error))
