# SPDX-License-Identifier: LGPL-3.0-or-later
"""Reject partial or unsuccessful context results before attempting EBS."""
import importlib.util
import contextlib
import io
import os
from pathlib import Path
import sys
import tempfile
import types
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location('mmu_console', Path(__file__).with_name('mmu-console.py'))
console = importlib.util.module_from_spec(spec)
spec.loader.exec_module(console)


class ContextResultTest(unittest.TestCase):
    markers = b'EFI_EL2_BANKS_PASS:\nEFI_HVC_BOOT_EXIT_CONTEXT_PASS:\n'
    result = b'Runtime 2 generation 1: EFI_STATUS=0x0000000000000000 valid=1 exit=0\r\n'

    def test_partial_status_or_exit_fields_never_start_the_handoff(self):
        for size in range(len(self.result)):
            with self.subTest(size=size):
                self.assertIsNone(console.context_result(self.markers + self.result[:size], '2'))
        self.assertTrue(console.context_result(self.markers + self.result, '2'))

    def test_markers_cannot_hide_a_fault_or_a_reported_error(self):
        for result in (
            self.result.replace(b'valid=1', b'valid=0'),
            self.result.replace(b'exit=0', b'exit=139'),
            self.result.replace(b'exit=0', b'exit=-9'),
            self.result.replace(b'0x0000000000000000', b'0x8000000000000003'),
        ):
            with self.subTest(result=result):
                self.assertFalse(console.context_result(self.markers + result, '2'))

    def test_another_runtime_or_missing_proof_is_not_accepted(self):
        self.assertIsNone(console.context_result(self.markers + self.result, '3'))
        self.assertFalse(console.context_result(self.result, '2'))
        self.assertFalse(console.context_result(b'EFI_EL2_BANKS_PASS:\n' + self.result, '2'))


class FailureOwnershipTest(unittest.TestCase):
    def exercise_return(self, level):
        output = Path(os.environ.get('O', 'build-agent2'))
        output.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='efi-mmu-owner-', dir=output) as temporary:
            directory = Path(temporary)
            events = []
            packets = [
                b'kernel login:', b'\n$ ',
                b'\n2 generation=1 execution=el0 state=live pages=4096 free=4096\n',
                b'\nRuntime 2 generation 1: EFI_STATUS=0x8000000000000006 valid=1 exit=1\n',
            ]

            class Input(io.BytesIO):
                def close(self):
                    self.sent = self.getvalue()
                    super().close()

            class Guest:
                stdin = Input()
                stdout = io.BytesIO()
                returncode = None

                def poll(self):
                    return self.returncode

                def terminate(self):
                    events.append('terminate')
                    self.returncode = -15

                def wait(self, **_options):
                    return self.returncode

            class Selector:
                def register(self, *_args):
                    pass

                def select(self, **_options):
                    return [(types.SimpleNamespace(fd=1), None)]

                def get_map(self):
                    return bool(packets)

                def close(self):
                    events.append('selector-close')

            class Observer:
                def __init__(self, *_args, **_options):
                    events.append('observer-start')

                def check_early_return(self):
                    pass

                def close(self):
                    events.append('observer-close')

            def capture(destination, elf):
                expected = ['observer-start', 'observer-close'] if level == 2 else []
                self.assertEqual(events, expected)
                self.assertEqual(destination, str(directory))
                self.assertEqual(elf, str(directory / 'matching-kernel.elf'))
                events.append('trace')

            arguments = [
                'mmu-console.py', '--log', str(directory / 'serial.log'), '--cpus', '1',
                '--diagnostics', str(directory), '--kernel-elf', str(directory / 'matching-kernel.elf'),
                '--target-level', str(level),
            ]
            if level == 2:
                arguments += ['--gdb-socket', str(directory / 'gdb.sock')]
            arguments += ['--', 'owned-qemu']
            guest = Guest()
            with contextlib.ExitStack() as stack:
                stack.enter_context(patch.object(sys, 'argv', arguments))
                start = stack.enter_context(patch.object(console.subprocess, 'Popen', return_value=guest))
                stack.enter_context(patch.object(console.selectors, 'DefaultSelector', Selector))
                stack.enter_context(patch.object(console.os, 'read', side_effect=lambda *_args: packets.pop(0)))
                stack.enter_context(patch.object(console, 'HandoffObserver', Observer))
                stack.enter_context(patch.object(console, 'capture_handoff', side_effect=capture))
                failure_capture = stack.enter_context(patch.object(console, 'capture_failure'))
                with self.assertRaisesRegex(RuntimeError, 'returned before physical continuation'):
                    console.run()
            prefix = ['observer-start', 'observer-close'] if level == 2 else []
            self.assertEqual(events, prefix + ['trace', 'selector-close', 'terminate'])
            self.assertEqual(start.call_count, 1)
            self.assertEqual(guest.poll(), -15)
            self.assertTrue(guest.stdin.closed and guest.stdout.closed)
            self.assertIn(b'efi run --runtime 2 /efi/MmuHandoff.efi 1\n', guest.stdin.sent)
            failure_capture.assert_called_once()

    def test_untraced_el1_return_keeps_matching_handoff_state_and_cleans_guest(self):
        self.exercise_return(1)

    def test_el2_return_reaps_the_observer_before_reading_failure_state(self):
        self.exercise_return(2)


if __name__ == '__main__':
    unittest.main()
