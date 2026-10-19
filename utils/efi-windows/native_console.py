# SPDX-License-Identifier: LGPL-3.0-or-later
"""Observe native keyboard readiness before launching a complete Run command."""
import os
from pathlib import Path
import re
import subprocess
import time
import uuid

from keyboard import encode, send_key


class ConsoleNotReady(RuntimeError):
    pass


def compact(text):
    return re.sub(r'\s+', '', text).lower()


def run_dialog(text):
    # OCR can group the small application icon with the title. Restrict
    # that prefix to icon-like glyphs rather than accepting arbitrary text
    # ending in "run" (for example a command line in another window).
    return any(re.fullmatch(r'[□口回囗日▣\[\]|]*(?:run|运行)', compact(line)) for line in text.splitlines())


class NativeConsole:
    def __init__(self, connection, directory):
        self.connection = connection
        self.directory = Path(directory)

    def remaining(self, deadline):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise ConsoleNotReady('native console readiness deadline expired')
        if not self.connection.command('query-status')['running']:
            raise RuntimeError('native guest is paused; no diagnostic input sent')
        return remaining

    def key(self, codes, deadline):
        self.remaining(deadline)
        send_key(self.connection, codes, interval=.25)

    def type(self, text, deadline):
        for chord in encode(text):
            self.key(chord, deadline)

    def recognize(self, stem, deadline):
        self.remaining(deadline)
        snapshot = self.directory / (stem + '.ppm')
        enlarged = self.directory / (stem + '.png')
        self.connection.command('screendump', {'filename': str(snapshot)})
        observed = []
        for arguments in (
            ['magick', str(snapshot), '-resize', '300%', str(enlarged)],
            ['tesseract', str(enlarged), 'stdout', '-l', 'chi_sim+eng', '--psm', '11'],
            ['tesseract', str(enlarged), 'stdout', '-l', 'eng+chi_sim', '--psm', '6'],
        ):
            result = subprocess.run(
                arguments, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                timeout=min(30, self.remaining(deadline)), env=dict(os.environ, OMP_THREAD_LIMIT='1'),
            )
            if result.returncode:
                raise RuntimeError('native console OCR failed: ' + result.stderr.strip()[:160])
            if arguments[0] == 'tesseract':
                observed.append(result.stdout)
        # Sparse layout finds the title, while block layout retains text
        # inside bordered edit controls. Both observe the same framebuffer.
        text = '\n'.join(observed)
        (self.directory / (stem + '.txt')).write_text(text)
        return text

    def wait(self, predicate, stem, deadline):
        while True:
            text = self.recognize(stem, deadline)
            if predicate(text):
                return text
            time.sleep(min(.5, self.remaining(deadline)))

    def launch(self, command, deadline, stem):
        # ShellExecute's Run edit control has a bounded command line. Do not
        # type a prefix and later assume a new console has acquired focus.
        if not command or len(command) > 259 or any(char in command for char in '\r\n\t'):
            raise ValueError('Run command must contain 1..259 characters on one line')
        encode(command)
        self.key(['esc'], deadline)
        self.key(['meta_l', 'r'], deadline)
        self.wait(run_dialog, stem + '-dialog', deadline)
        marker = 'efiinput' + uuid.uuid4().hex[:12]
        self.key(['ctrl', 'a'], deadline)
        self.type(marker, deadline)
        self.wait(lambda text: run_dialog(text) and marker in compact(text), stem + '-ready', deadline)
        self.key(['ctrl', 'a'], deadline)
        self.type(command, deadline)
        self.key(['ret'], deadline)
        print('SUBMITTED: complete native Run command after visible keyboard acknowledgement', flush=True)
