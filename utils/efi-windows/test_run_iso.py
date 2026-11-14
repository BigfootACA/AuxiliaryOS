# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise phase deadlines and child cleanup without starting any processes."""
import contextlib
import argparse
import importlib.util
import io
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import owned_process


spec = importlib.util.spec_from_file_location('windows_iso', Path(__file__).with_name('run-iso.py'))
runner = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runner)


class DiagnosticRamTest(unittest.TestCase):
    def test_handoff_must_match_the_loader_even_in_automatic_mode(self):
        for level in (1, 2):
            self.assertEqual(runner.handoff_level({'level': level, 'loader_level': level}, 0), level)
            with self.assertRaises(RuntimeError):
                runner.handoff_level({'level': level, 'loader_level': 3 - level}, 0)
            with self.assertRaises(RuntimeError):
                runner.handoff_level({'level': level}, level)
            with self.assertRaises(RuntimeError):
                runner.handoff_level({'level': level, 'loader_level': level}, 3 - level)

    def test_real_ram_is_parsed_as_an_explicit_half_open_range(self):
        self.assertEqual(runner.diagnostic_ram('0x40000000:0x100000000'), (0x40000000, 0x140000000))

    def test_invalid_ram_ranges_are_not_forwarded_to_the_observer(self):
        for value in ('', '1', '1:2:3', 'a:1', '-4096:4096', '0:0', '1:4096', '0x1000000000000:4096'):
            with self.subTest(value=value), self.assertRaises(argparse.ArgumentTypeError):
                runner.diagnostic_ram(value)


class PhaseDeadlineTest(unittest.TestCase):
    def setUp(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        output.mkdir(parents=True, exist_ok=True)
        temporary = tempfile.TemporaryDirectory(prefix='efi-owner-deadline-', dir=output)
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        self.now = 0.0
        self.children = []
        self.started = []
        self.spawn_options = []
        self.spawn_arguments = []
        self.native_checks = []
        self.command_duration = 7
        self.command_budget = 10
        self.total_budget = 1800
        self.cancel_native = False
        self.target_level = 1

    def sleep(self, duration):
        self.now += duration

    def start(self, _arguments, **options):
        owner = self
        name = Path(options['stdout'].name).name
        self.started.append(name)
        self.spawn_options.append(options)
        self.spawn_arguments.append(_arguments)
        if name == 'handoff-gdb.log':
            # Verified EBS arrives with only one second of its budget left.
            self.now = 4
            (self.directory / 'handoff.json').write_text(json.dumps({'level': self.target_level, 'loader_level': self.target_level}))
        if name == 'native-gdb.log':
            (self.directory / 'native.json').write_text('{}')

        class Child:
            def __init__(self):
                self.pid = 10000 + len(owner.children)
                self.returncode = 0 if name in ('handoff-gdb.log', 'native-gdb.log', 'native-storage.log') else None
                self.started = owner.now

            def poll(self):
                if name == 'native-commands.log' and owner.cancel_native:
                    owner.cancel_native = False
                    raise SystemExit('cancelled')
                if name == 'native-commands.log' and owner.now - self.started >= owner.command_duration:
                    self.returncode = 0
                return self.returncode

            def send_signal(self, number):
                self.returncode = -number

            def kill(self):
                self.returncode = -9

            def wait(self, timeout=None):
                return self.returncode

        child = Child()
        self.children.append(child)
        return child

    def signal_group(self, group, number):
        child = next(child for child in self.children if child.pid == group)
        if child.returncode is None:
            child.send_signal(number)

    def invoke(self):
        arguments = [
            'run-iso.py', '--case', 'fresh-case', '--version', '10.0', '--execution', 'el0',
            '--target-level', str(self.target_level), '--timeout', '5', '--command-timeout', str(self.command_budget),
            '--total-timeout', str(self.total_budget),
            str(self.directory), '--', 'qemu-system-aarch64',
        ]
        with contextlib.ExitStack() as stack:
            stack.enter_context(patch.object(runner.sys, 'argv', arguments))
            stack.enter_context(patch.object(runner.subprocess, 'Popen', side_effect=self.start))
            stack.enter_context(patch.object(owned_process.os, 'killpg', side_effect=self.signal_group))
            stack.enter_context(patch.object(runner.time, 'monotonic', side_effect=lambda: self.now))
            stack.enter_context(patch.object(runner.time, 'sleep', side_effect=self.sleep))
            stack.enter_context(patch.object(Path, 'is_socket', return_value=True))
            stack.enter_context(patch.object(runner, 'native_smp', side_effect=lambda _: self.native_checks.append(self.now)))
            stack.enter_context(contextlib.redirect_stdout(io.StringIO()))
            runner.run()

    def test_late_ebs_does_not_consume_the_native_command_budget(self):
        self.invoke()
        self.assertGreaterEqual(self.native_checks[0], 11)
        self.assertNotIn('native-storage.log', self.started)
        self.assertTrue(all(child.poll() is not None for child in self.children))
        rows = [json.loads(row) for row in (self.directory / 'owner-progress.jsonl').read_text().splitlines()]
        self.assertEqual(rows[-1]['phase'], 'cleaned')
        self.assertEqual(rows[-1]['outcome'], 'passed')
        self.assertTrue(all(options.get('start_new_session') for options in self.spawn_options))

    def test_qemu_has_an_independent_total_lifetime_bound(self):
        self.invoke()
        self.assertEqual(self.spawn_arguments[0], [
            'timeout', '--signal=KILL', '1800', 'qemu-system-aarch64',
        ])

    def test_total_lifetime_can_be_shortened_without_changing_phase_budgets(self):
        self.total_budget = 1700
        self.invoke()
        self.assertEqual(self.spawn_arguments[0][:3], ['timeout', '--signal=KILL', '1700'])
        self.assertGreaterEqual(self.native_checks[0], 11)

    def test_invalid_lifetime_never_starts_a_guest(self):
        for value in (0, -1):
            with self.subTest(value=value), contextlib.redirect_stderr(io.StringIO()):
                self.total_budget = value
                with self.assertRaises(SystemExit) as error:
                    self.invoke()
                self.assertEqual(error.exception.code, 2)
                self.assertFalse(self.children)

    def test_native_phase_still_has_a_bound_and_reaps_every_child(self):
        self.command_budget = 3
        with self.assertRaisesRegex(RuntimeError, 'native Windows observation ended'):
            self.invoke()
        self.assertFalse(self.native_checks)
        self.assertLess(self.now, 8)
        self.assertEqual(self.started.count('native-storage.log'), 1)
        self.assertTrue(all(child.poll() is not None for child in self.children))

    def test_software_execution_can_return_verified_physical_el2(self):
        self.target_level = 2
        self.invoke()
        self.assertGreaterEqual(self.native_checks[0], 11)
        self.assertNotIn('native-storage.log', self.started)
        self.assertTrue(all(child.poll() is not None for child in self.children))

    def test_cancellation_reaps_children_without_sending_more_diagnostic_input(self):
        self.cancel_native = True
        with self.assertRaisesRegex(SystemExit, 'cancelled'):
            self.invoke()
        self.assertNotIn('native-storage.log', self.started)
        self.assertTrue(all(child.poll() is not None for child in self.children))
        rows = [json.loads(row) for row in (self.directory / 'owner-progress.jsonl').read_text().splitlines()]
        self.assertEqual(rows[-1]['phase'], 'cleaned')
        self.assertEqual(rows[-1]['outcome'], 'interrupted')


if __name__ == '__main__':
    unittest.main()
