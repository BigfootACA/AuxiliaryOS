# SPDX-License-Identifier: LGPL-3.0-or-later
import importlib.util
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location('boot_prompt', Path(__file__).with_name('boot-prompt.py'))
prompt = importlib.util.module_from_spec(spec)
spec.loader.exec_module(prompt)


class Clock:
    def __init__(self, cancel=False):
        self.value = 0
        self.cancel = cancel

    def monotonic(self):
        return self.value

    def sleep(self, duration):
        if self.cancel and duration == .5:
            raise KeyboardInterrupt()
        self.value += duration


class PromptTest(unittest.TestCase):
    def setUp(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        output.mkdir(parents=True, exist_ok=True)
        temporary = tempfile.TemporaryDirectory(prefix='efi-prompt-', dir=output)
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        self.clock = Clock()
        self.active = 0
        self.events = []
        self.frames = 0
        self.statuses = []
        self.ocr = ['kernel log', 'Press any key to boot from CD or DVD.']
        self.fail_ocr = False
        self.fail_down = False
        self.boot_frames = 0
        self.ocr_calls = 0
        owner = self

        class Connection:
            def __init__(self, _path):
                owner.active += 1

            def command(self, name, arguments):
                if name == 'query-status':
                    return {'running': owner.statuses.pop(0) if owner.statuses else True}
                if name == 'screendump':
                    owner.frames += 1
                    pixels = bytearray(64 * 96 * 3)
                    pixels[0] = owner.frames
                    if owner.frames <= owner.boot_frames:
                        pixels[64 * 48 * 3:] = b'\xff' * (64 * 48 * 3)
                    Path(arguments['filename']).write_bytes(b'P6\n64 96\n255\n' + pixels)
                elif name == 'input-send-event':
                    owner.events.append((owner.clock.value, arguments['events'][0]['data']['down']))
                    if owner.fail_down and arguments['events'][0]['data']['down']:
                        raise RuntimeError('key acknowledgement failed')
                return {}

            def close(self):
                owner.active -= 1

        self.addCleanup(patch.stopall)
        patch.object(prompt, 'EfiInputQmp', Connection).start()
        patch.object(prompt, 'time', self.clock).start()

        def ocr(*_args, **_kwargs):
            self.assertEqual(self.active, 0, 'the single-client QMP socket must be closed during OCR')
            self.ocr_calls += 1
            text = self.ocr.pop(0) if self.ocr else 'still booting'
            if self.fail_ocr:
                raise RuntimeError('OCR failed')
            return text

        patch.object(prompt, 'recognize', ocr).start()

    def test_only_the_observed_prompt_triggers_one_key_pair(self):
        prompt.observe(self.directory, 2)
        self.assertEqual([down for _, down in self.events], [True, False])
        self.assertGreaterEqual(self.events[0][0], .1)
        self.assertEqual(self.active, 0)
        data = json.loads((self.directory / 'boot-prompt-input.json').read_text())
        self.assertGreaterEqual(data['released_seconds'] - data['pressed_seconds'], .5)
        self.assertEqual((self.directory / 'boot-prompt-observed.ppm').read_bytes(), (self.directory / 'boot-prompt-current.ppm').read_bytes())

    def test_dense_boot_console_does_not_enter_ocr(self):
        self.boot_frames = 1
        self.ocr = ['Press any key to boot from CD or DVD.']
        prompt.observe(self.directory, 1)
        self.assertEqual(self.frames, 2)
        self.assertEqual(self.ocr_calls, 1)

    def test_malformed_snapshot_is_not_accepted_as_a_prompt(self):
        with self.assertRaisesRegex(RuntimeError, 'format'):
            prompt.console_candidate(b'not a PPM')
        with self.assertRaisesRegex(RuntimeError, 'dimensions'):
            prompt.console_candidate(b'P6\n64 96\n255\ntruncated')

    def test_missing_prompt_never_injects_input(self):
        self.ocr = []
        with self.assertRaisesRegex(RuntimeError, 'not observed'):
            prompt.observe(self.directory, .3)
        self.assertFalse(self.events)
        self.assertEqual(self.active, 0)

    def test_ocr_failure_is_not_a_prompt(self):
        self.fail_ocr = True
        with self.assertRaisesRegex(RuntimeError, 'OCR failed'):
            prompt.observe(self.directory, 1)
        self.assertFalse(self.events)
        self.assertEqual(self.active, 0)

    def test_cancelled_hold_still_releases_the_key(self):
        self.ocr = ['Press any key to boot from CD or DVD.']
        self.clock.cancel = True
        with self.assertRaises(KeyboardInterrupt):
            prompt.observe(self.directory, 1)
        self.assertEqual([down for _, down in self.events], [True, False])
        self.assertEqual(self.active, 0)

    def test_paused_guest_restarts_the_initial_running_interval(self):
        self.ocr = ['Press any key to boot from CD or DVD.']
        self.statuses = [True, False, True]
        prompt.observe(self.directory, 2, initial_delay=.25)
        self.assertGreaterEqual(self.events[0][0], .5)

    def test_late_debugger_pause_does_not_repeat_completed_startup_delay(self):
        self.statuses = [True, True, True, True, False, True]
        prompt.observe(self.directory, 2, initial_delay=.25)
        self.assertLess(self.events[0][0], .7)
        self.assertEqual([down for _, down in self.events], [True, False])

    def test_unacknowledged_press_still_attempts_key_up(self):
        self.ocr = ['Press any key to boot from CD or DVD.']
        self.fail_down = True
        with self.assertRaisesRegex(RuntimeError, 'acknowledgement failed'):
            prompt.observe(self.directory, 1)
        self.assertEqual([down for _, down in self.events], [True, False])
        self.assertEqual(self.active, 0)

    def test_failed_qmp_request_releases_its_socket(self):
        with patch.object(prompt.EfiInputQmp, 'command', side_effect=RuntimeError('QMP failed')):
            with self.assertRaisesRegex(RuntimeError, 'QMP failed'):
                prompt.qmp_command(self.directory, 'query-status')
        self.assertEqual(self.active, 0)

    def test_existing_prompt_evidence_prevents_a_second_key(self):
        evidence = self.directory / 'boot-prompt-observed.ppm'
        evidence.write_bytes(b'preserved')
        with self.assertRaises(FileExistsError):
            prompt.observe(self.directory, 1)
        self.assertEqual(evidence.read_bytes(), b'preserved')
        self.assertFalse(self.events)


if __name__ == '__main__':
    unittest.main()
