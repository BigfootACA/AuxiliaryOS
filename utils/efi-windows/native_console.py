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
    # OCR can group one or two icon glyphs and a close button with the title.
    # Keep that allowance bounded; a complete command line is not a title.
    return any(re.fullmatch(r'.{0,2}(?:run|运行)[x×]?', compact(line)) for line in text.splitlines())


def light_regions(report):
    for line in report.splitlines():
        match = re.fullmatch(r'\s*\d+: (\d+)x(\d+)\+(\d+)\+(\d+) \S+ ([\d.]+) gray\((?:255|100%)\)', line)
        if match is None:
            continue
        width, height, x, y = map(int, match.groups()[:4])
        area = float(match[5])
        yield width, height, x, y, area


def panel_geometry(report):
    """Select a solid light window region, excluding borders and edit lines."""
    candidates = []
    for width, height, x, y, area in light_regions(report):
        if width >= 200 and height >= 100 and area >= width * height * .75:
            candidates.append((width * height, f'{width}x{height}+{x}+{y}'))
    return min(candidates)[1] if candidates else None


def edit_geometry(report, panel):
    if not panel:
        return None
    pw, ph, px, py = map(int, re.fullmatch(r'(\d+)x(\d+)\+(\d+)\+(\d+)', panel).groups())
    candidates = []
    for width, height, x, y, area in light_regions(report):
        if (width >= pw / 2 and 10 <= height <= ph / 4 and width > height * 5 and area >= width * height * .75
                and px <= x and x + width <= px + pw and py <= y and y + height <= py + ph):
            candidates.append((width * height, f'{width}x{height}+{x}+{y}'))
    return max(candidates)[1] if candidates else None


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

    def recognize(self, stem, deadline, panel=False):
        self.remaining(deadline)
        snapshot = self.directory / (stem + '.ppm')
        enlarged = self.directory / (stem + '.png')
        self.connection.command('screendump', {'filename': str(snapshot)})
        crop = []
        edit = None
        if panel:
            result = subprocess.run(
                ['magick', str(snapshot), '-colorspace', 'gray', '-threshold', '90%',
                 '-define', 'connected-components:verbose=true', '-define', 'connected-components:area-threshold=5000',
                 '-connected-components', '4', 'null:'],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                timeout=min(30, self.remaining(deadline)), env=dict(os.environ, OMP_THREAD_LIMIT='1'),
            )
            if result.returncode:
                raise RuntimeError('native panel detection failed: ' + result.stderr.strip()[:160])
            report = result.stdout + '\n' + result.stderr
            geometry = panel_geometry(report)
            edit = edit_geometry(report, geometry)
            if geometry:
                crop = ['-crop', geometry, '+repage']
        observed = []
        commands = [
            ['magick', str(snapshot)] + crop + ['-resize', '300%', str(enlarged)],
            ['tesseract', str(enlarged), 'stdout', '-l', 'chi_sim+eng', '--psm', '11'],
            ['tesseract', str(enlarged), 'stdout', '-l', 'eng+chi_sim', '--psm', '6'],
        ]
        if edit:
            field = self.directory / (stem + '-edit.png')
            commands.extend([
                ['magick', str(snapshot), '-crop', edit, '+repage', '-resize', '300%',
                 '-bordercolor', 'white', '-border', '10', str(field)],
                ['tesseract', str(field), 'stdout', '-l', 'eng', '--psm', '7'],
            ])
        for arguments in commands:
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

    def wait(self, predicate, stem, deadline, panel=False):
        while True:
            text = self.recognize(stem, deadline, panel=panel)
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
        self.wait(run_dialog, stem + '-dialog', deadline, panel=True)
        marker = 'efiinput' + uuid.uuid4().hex[:12]
        self.key(['ctrl', 'a'], deadline)
        self.type(marker, deadline)
        self.wait(lambda text: run_dialog(text) and marker in compact(text), stem + '-ready', deadline, panel=True)
        self.key(['ctrl', 'a'], deadline)
        self.type(command, deadline)
        self.key(['ret'], deadline)
        print('SUBMITTED: complete native Run command after visible keyboard acknowledgement', flush=True)
