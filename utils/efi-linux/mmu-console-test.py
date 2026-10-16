# SPDX-License-Identifier: LGPL-3.0-or-later
"""Reject partial or unsuccessful context results before attempting EBS."""
import importlib.util
from pathlib import Path
import unittest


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


if __name__ == '__main__':
    unittest.main()
