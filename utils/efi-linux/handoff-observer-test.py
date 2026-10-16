# SPDX-License-Identifier: LGPL-3.0-or-later
"""Require the real continuation and reject an earlier software success."""
import io
import os
from pathlib import Path
import tempfile
import types
import unittest
from handoff_observer import HandoffObserver


class FirmwareReturnGuardTest(unittest.TestCase):
    def setUp(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        output.mkdir(parents=True, exist_ok=True)
        temporary = tempfile.TemporaryDirectory(prefix='efi-return-guard-', dir=output)
        self.addCleanup(temporary.cleanup)
        self.observer = object.__new__(HandoffObserver)
        self.observer.output = Path(temporary.name) / 'observer.log'
        self.observer.require_service_return = True
        self.observer.level = 2
        self.observer.stream = io.BytesIO()
        self.observer.process = types.SimpleNamespace(wait=lambda **_options: 0)

    def test_a_later_physical_marker_cannot_hide_early_success(self):
        self.observer.output.write_bytes(
            b'EFI_EBS_RETURN_GUARD_ARMED: PC=0x43004000\n'
            b'EFI_EBS_EARLY_SUCCESS: PC=0x43004000 mode=0x0\n'
            b'PHY_HANDOFF_LEVEL_PASS: EL2 PC=0x430011a8\n'
        )
        with self.assertRaisesRegex(RuntimeError, 'returned success before'):
            self.observer.check_early_return()
        with self.assertRaisesRegex(RuntimeError, 'not guarded'):
            self.observer.check()

    def test_physical_evidence_alone_does_not_prove_the_return_guard_ran(self):
        self.observer.output.write_bytes(b'PHY_HANDOFF_LEVEL_PASS: EL2 PC=0x430011a8\n')
        with self.assertRaisesRegex(RuntimeError, 'not guarded'):
            self.observer.check()

    def test_an_armed_guard_and_physical_continuation_are_both_required(self):
        self.observer.output.write_bytes(b'EFI_EBS_RETURN_GUARD_ARMED: PC=0x43004000\n')
        with self.assertRaisesRegex(RuntimeError, 'was not verified'):
            self.observer.check()
        self.observer.output.write_bytes(
            b'EFI_EBS_RETURN_GUARD_ARMED: PC=0x43004000\n'
            b'PHY_HANDOFF_LEVEL_PASS: EL2 PC=0x430011a8\n'
        )
        self.observer.check_early_return()
        self.observer.check()


if __name__ == '__main__':
    unittest.main()
