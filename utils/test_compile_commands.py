#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Compile database escaping and argv fidelity regression tests."""
from pathlib import Path
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
GENERATOR = ROOT / 'utils' / 'gen-compile-commands.py'
MAKEFILE = ROOT / 'Makefile'


def generator_rule():
    """Return a standalone Makefile with the live compile_commands.json rule."""
    lines = MAKEFILE.read_text().splitlines()
    start = next(index for index, line in enumerate(lines)
                 if line.startswith('$(O)/compile_commands.json:'))
    recipe = []
    for line in lines[start + 1:]:
        if line and not line.startswith('\t'):
            break
        recipe.append(line)
    return ('O ?= .\nTOPDIR ?= .\n$(O)/compile_commands.json: $(O)/commands.lst\n' +
            '\n'.join(recipe) + '\n')


class CompileDatabase(unittest.TestCase):
    def encoder(self, value):
        source = GENERATOR.read_text()
        namespace = {}
        exec(compile(source.split('def main()')[0], str(GENERATOR), 'exec'),
             namespace)
        return namespace['encode'](value)

    def build(self, source, commands):
        self.directory = tempfile.TemporaryDirectory()
        work = Path(self.directory.name)
        self.addCleanup(self.directory.cleanup)
        (work / 'commands.lst').write_bytes(commands)
        (work / 'source.c').write_text('int fixture(void){return 0;}\n')
        makefile = work / 'Makefile'
        makefile.write_text(generator_rule())
        result = subprocess.run(
            ['make', '-s', '-f', str(makefile), 'O=' + str(work),
             'TOPDIR=' + str(ROOT), str(work / 'compile_commands.json')],
            cwd=work, env={**os.environ, 'PWD': str(work)},
            capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return work / 'compile_commands.json'

    def parse(self, database):
        result = subprocess.run(['jq', '-e', '.'], cwd=database.parent,
                                input=database.read_text(), text=True,
                                capture_output=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return json.loads(result.stdout)

    def assert_no_raw_controls(self, database):
        payload = database.read_text()
        for code in range(32):
            if code in (9, 10, 13):
                continue
            self.assertNotIn(chr(code), payload)

    def test_control_characters_in_every_field(self):
        controls = ''.join(chr(code) for code in range(1, 8)) + chr(11) + \
            chr(14) + chr(15) + chr(27) + chr(31) + chr(127)
        raw = ('source.c out.o cc -DCTRL=' + controls +
               ' -DQUOTE=\\"q\\" -DBACK=\\\\ -DUTF8=ü -DSPACE=a\\ b\n')
        database = self.build('source.c', raw.encode())
        entries = self.parse(database)
        self.assertEqual(len(entries), 1)
        entry = entries[0]
        self.assertEqual(entry['file'], 'source.c')
        self.assertEqual(entry['output'], 'out.o')
        self.assertEqual(entry['directory'], str(database.parent))
        self.assertEqual(entry['arguments'], [
            'cc', '-DCTRL=' + controls, '-DQUOTE="q"', '-DBACK=\\',
            '-DUTF8=ü', '-DSPACE=a b'])
        self.assert_no_raw_controls(database)

    def test_encoder_covers_all_control_characters(self):
        for code in range(32):
            escaped = self.encoder('a' + chr(code) + 'b')
            self.assertNotIn(chr(code), escaped)
            self.assertEqual(json.loads(escaped), 'a' + chr(code) + 'b')
        self.assertEqual(json.loads(self.encoder('a' + chr(127) + 'b')),
                         'a' + chr(127) + 'b')
        self.assertEqual(self.encoder('ü"\\'), '"ü\\"\\\\"')

    def test_spaces_and_non_ascii_paths(self):
        raw = b'source.c out.o cc -DPATH="with space" -DUTF8=\xc3\xbc\n'
        database = self.build('source.c', raw)
        entries = self.parse(database)
        self.assertEqual(len(entries), 1)
        self.assertEqual(entries[0]['file'], 'source.c')
        self.assertEqual(entries[0]['output'], 'out.o')
        self.assertEqual(entries[0]['arguments'], [
            'cc', '-DPATH=with space', '-DUTF8=ü'])

    def test_clangd_reads_the_database(self):
        if not shutil.which('clangd'):
            self.skipTest('clangd is not installed')
        raw = b'source.c out.o cc -DCTRL=\x01\x7f -DQUOTE=\\"q\\"\n'
        database = self.build('source.c', raw)
        entries = self.parse(database)
        self.assertEqual(len(entries), 1)
        result = subprocess.run(
            ['clangd', '--check=source.c',
             '--compile-commands-dir=' + str(database.parent)],
            cwd=database.parent, capture_output=True, text=True, timeout=60)
        self.assertIn('Loaded compilation database', result.stderr)
        self.assertIn('All checks completed', result.stderr)


if __name__ == '__main__':
    unittest.main()
