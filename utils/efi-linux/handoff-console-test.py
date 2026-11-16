# SPDX-License-Identifier: LGPL-3.0-or-later
"""Require failure capture to reap the observer before a second GDB attaches."""
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import tempfile
import types
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location('handoff_console', Path(__file__).with_name('handoff-console.py'))
console = importlib.util.module_from_spec(spec)
spec.loader.exec_module(console)


class FailureOwnershipTest(unittest.TestCase):
    def test_early_return_captures_matching_elf_after_reaping_observer(self):
        self.check_early_return(False)

    def test_resident_driver_return_is_not_a_linux_return(self):
        self.check_early_return(True)

    def check_early_return(self, timer_driver):
        output = Path(os.environ.get('O', 'build-agent2'))
        output.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='efi-linux-owner-', dir=output) as temporary:
            directory = Path(temporary)
            events = []
            packets = [
                b'efi-test login:', b'\n# ',
                b'\n2 generation=1 execution=el0 state=live pages=4096 free=4096\n',
                b'\nRuntime 2 generation 1: EFI_STATUS=0x8000000000000001 valid=1 exit=1\n',
                b'Powering off\n',
            ]
            if timer_driver:
                packets[3:3] = [
                    b'EFI Timer resident driver ready\r\nRuntime 2 generation 1: EFI_STATUS=0x0 valid=1 exit=0\r\n',
                    b'EFI stub: Booting Linux Kernel\r\n',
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
                    if not packets:
                        self.returncode = 0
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
                def __init__(self, *_args):
                    events.append('observer-start')

                def close(self):
                    events.append('observer-close')

            def capture(destination, elf):
                self.assertEqual(events, ['observer-start', 'observer-close'])
                self.assertEqual(destination, str(directory))
                self.assertEqual(elf, str(directory / 'matching-kernel.elf'))
                events.append('trace')

            arguments = [
                'handoff-console.py', '--log', str(directory / 'serial.log'),
                '--diagnostics', str(directory), '--kernel-elf', str(directory / 'matching-kernel.elf'),
                '--target-level', '2', '--gdb-socket', str(directory / 'gdb.sock'), '--', 'owned-qemu',
            ]
            if timer_driver:
                arguments.insert(1, '--timer-driver')
            guest = Guest()
            with contextlib.ExitStack() as stack:
                stack.enter_context(patch.object(console.sys, 'argv', arguments))
                start = stack.enter_context(patch.object(console.subprocess, 'Popen', return_value=guest))
                stack.enter_context(patch.object(console.selectors, 'DefaultSelector', Selector))
                stack.enter_context(patch.object(console.os, 'read', side_effect=lambda *_args: packets.pop(0)))
                stack.enter_context(patch.object(console, 'HandoffObserver', Observer))
                stack.enter_context(patch.object(console, 'capture_handoff', side_effect=capture))
                failure_capture = stack.enter_context(patch.object(console, 'capture_failure'))
                with self.assertRaisesRegex(RuntimeError, 'Linux EFI returned before the required handoff: .*EFI_STATUS=0x8000000000000001'):
                    console.run()
            self.assertEqual(start.call_count, 1)
            self.assertEqual(events, ['observer-start', 'observer-close', 'trace', 'selector-close'])
            self.assertTrue(guest.stdin.sent.endswith(b'poweroff -f\n'))
            self.assertIn(
                b'efi run --runtime 2 --initrd /efi/linux-initramfs.cpio /efi/Linux.efi ',
                guest.stdin.sent,
            )
            self.assertNotIn(b'initrd=', guest.stdin.sent)
            if timer_driver:
                self.assertIn(b'efi run --runtime 2 /efi/timer-arch-driver.efi\n', guest.stdin.sent)
            self.assertTrue(guest.stdin.closed and guest.stdout.closed)
            self.assertEqual(guest.poll(), 0)
            failure_capture.assert_called_once()


if __name__ == '__main__':
    unittest.main()
