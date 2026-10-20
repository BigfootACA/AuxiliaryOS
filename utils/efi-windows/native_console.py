# SPDX-License-Identifier: LGPL-3.0-or-later
"""Observe native keyboard readiness before launching a complete Run command."""
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import time
import uuid

from keyboard import encode, send_key


class ConsoleNotReady(RuntimeError):
    pass


class InputWindowChanged(ConsoleNotReady):
    pass


RUN_REOPEN_SECONDS = 5
LOST_WINDOW_SAMPLES = 2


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
        self.ocr_cache = None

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

    def recognize(self, stem, deadline, panel=False, expected_panel=None):
        if expected_panel is not None and not panel:
            raise ValueError('a required panel needs panel observation')
        self.remaining(deadline)
        snapshot = self.directory / (stem + '.ppm')
        enlarged = self.directory / (stem + '.png')
        self.connection.command('screendump', {'filename': str(snapshot)})
        digest = hashlib.sha256(snapshot.read_bytes()).hexdigest()
        key = (stem, panel, expected_panel, digest)
        metadata = {
            'captured_at': time.time(), 'image': snapshot.name, 'processed': enlarged.name,
            'frame_sha256': digest, 'panel': panel, 'geometry': None,
            'expected_panel': expected_panel, 'ocr_complete': False, 'ocr_cached': False, 'ocr_skipped': None,
        }
        record = self.directory / (stem + '.frame.json')
        if self.ocr_cache is not None and self.ocr_cache[0] == key:
            _, text, geometry = self.ocr_cache
            metadata.update(geometry=geometry, ocr_complete=True, ocr_cached=True)
            record.write_text(json.dumps(metadata, indent=2) + '\n')
            (self.directory / (stem + '.txt')).write_text(text)
            return text
        # A failed conversion must not leave an older cache entry pointing
        # at a PNG that the incomplete attempt may already have replaced.
        self.ocr_cache = None
        record.write_text(json.dumps(metadata, indent=2) + '\n')
        crop = []
        edit = None
        geometry = None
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
            metadata['geometry'] = geometry
            record.write_text(json.dumps(metadata, indent=2) + '\n')
            if expected_panel is not None and geometry != expected_panel:
                # Only a dialog previously observed as a solid light panel
                # enables this negative shortcut. It cannot acknowledge input.
                # Dark/unclassified dialogs still use the complete OCR path.
                metadata['ocr_skipped'] = 'confirmed dialog panel changed or absent'
                record.write_text(json.dumps(metadata, indent=2) + '\n')
                (self.directory / (stem + '.txt')).write_text('')
                return ''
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
        self.ocr_cache = (key, text, geometry)
        metadata['ocr_complete'] = True
        record.write_text(json.dumps(metadata, indent=2) + '\n')
        return text

    def wait(self, predicate, stem, deadline, panel=False, retry=None, expected_panel=None):
        next_retry = time.monotonic() + RUN_REOPEN_SECONDS
        while True:
            text = self.recognize(stem, deadline, panel=panel, expected_panel=expected_panel)
            if predicate(text):
                return text
            if retry is not None and time.monotonic() >= next_retry:
                retry()
                next_retry = time.monotonic() + RUN_REOPEN_SECONDS
            time.sleep(min(.5, self.remaining(deadline)))

    def request_run(self, deadline):
        # Startup may currently own a file-copy dialog. Request the shell's
        # Run window without cancelling or dismissing that operation.
        self.key(['meta_l', 'r'], deadline)
        print(f'REQUESTED: native Run dialog at {time.monotonic():.3f}', flush=True)

    def launch(self, command, deadline, stem):
        # ShellExecute's Run edit control has a bounded command line. Do not
        # type a prefix and later assume a new console has acquired focus.
        if not command or len(command) > 259 or any(char in command for char in '\r\n\t'):
            raise ValueError('Run command must contain 1..259 characters on one line')
        encode(command)
        while True:
            self.request_run(deadline)
            # OCR can finish after the requested window has appeared.
            # Reassert its hotkey without closing a newly rendered dialog.
            self.wait(run_dialog, stem + '-dialog', deadline, panel=True, retry=lambda: self.request_run(deadline))
            expected_panel = self.ocr_cache[2] if self.ocr_cache is not None else None
            marker = 'efiinput' + uuid.uuid4().hex[:12]
            print(f'CHECKING: native keyboard marker {marker} at {time.monotonic():.3f}', flush=True)
            self.key(['ctrl', 'a'], deadline)
            self.type(marker, deadline)
            missing = 0

            def acknowledged(text):
                nonlocal missing
                if not run_dialog(text):
                    missing += 1
                    if missing >= LOST_WINDOW_SAMPLES:
                        raise InputWindowChanged('Run window disappeared before keyboard acknowledgement')
                    return False
                missing = 0
                return marker in compact(text)

            try:
                self.wait(acknowledged, stem + '-ready', deadline, panel=True, expected_panel=expected_panel)
            except InputWindowChanged as error:
                # Startup applications can steal the foreground between the
                # title observation and marker input. A new window needs its
                # own fresh marker; never submit into the previous target.
                print(f'RETRYING: {error}; reopening with a fresh marker', flush=True)
                continue
            break
        self.key(['ctrl', 'a'], deadline)
        self.type(command, deadline)
        self.key(['ret'], deadline)
        print('SUBMITTED: complete native Run command after visible keyboard acknowledgement', flush=True)
