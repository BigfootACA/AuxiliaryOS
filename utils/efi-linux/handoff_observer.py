# SPDX-License-Identifier: LGPL-3.0-or-later
"""Own and reap one debugger that verifies the physical continuation EL."""
from pathlib import Path
import subprocess
import time


def capture_failure(guest, socket, elf, output):
    if guest.poll() is not None or not socket or not elf:
        return
    with Path(output).open('wb') as capture:
        try:
            subprocess.run(
                ['gdb', '-batch', '-nx', '-q', str(elf),
                 '-ex', 'set pagination off', '-ex', f'target remote {socket}',
                 '-ex', 'info threads', '-ex', 'thread apply all info registers',
                 '-ex', 'thread apply all bt', '-ex', 'p/x last_crash', '-ex', 'detach'],
                stdin=subprocess.DEVNULL, stdout=capture, stderr=subprocess.STDOUT, timeout=10,
            )
        except (OSError, subprocess.TimeoutExpired) as error:
            capture.write(f'Diagnostic capture failed: {error}\n'.encode())


class HandoffObserver:
    def __init__(self, guest, socket, elf, level, output):
        self.process = None
        self.output = Path(output)
        self.level = level
        self.stream = None
        deadline = time.monotonic() + 10
        while not Path(socket).is_socket():
            if guest.poll() is not None or time.monotonic() >= deadline:
                raise RuntimeError('handoff GDB socket did not become ready')
            time.sleep(.02)
        self.stream = self.output.open('wb')
        script = Path(__file__).with_name('handoff-level-gdb.py')
        try:
            self.process = subprocess.Popen(
                ['gdb', '-batch', '-nx', '-q', str(elf), '-ex', 'set pagination off',
                 '-ex', 'set confirm off', '-ex', f'target remote {socket}',
                 '-ex', f'source {script}', '-ex', f'verify-handoff-level {level}',
                 '-ex', 'continue', '-ex', 'detach'],
                stdin=subprocess.DEVNULL, stdout=self.stream, stderr=subprocess.STDOUT,
            )
        except BaseException:
            self.stream.close()
            raise

    def check(self):
        try:
            result = self.process.wait(timeout=2)
        except subprocess.TimeoutExpired as error:
            raise RuntimeError('physical continuation observer did not finish') from error
        self.stream.flush()
        marker = f'PHY_HANDOFF_LEVEL_PASS: EL{self.level} '.encode()
        if result or marker not in self.output.read_bytes():
            raise RuntimeError(f'physical EL{self.level} continuation was not verified; see {self.output}')

    def close(self):
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=2)
        if self.stream is not None:
            self.stream.close()
