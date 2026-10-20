# SPDX-License-Identifier: LGPL-3.0-or-later
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch

import native_console as console
from keyboard import encode


class NativeConsoleTest(unittest.TestCase):
    def setUp(self):
        self.now = 0
        self.sent = []
        self.connection = Mock()
        self.connection.command.return_value = {'running': True}
        self.console = console.NativeConsole(self.connection, '.')
        self.addCleanup(patch.stopall)
        patch.object(console.time, 'monotonic', side_effect=lambda: self.now).start()
        patch.object(console.time, 'sleep', side_effect=self.sleep).start()
        patch.object(console, 'send_key', side_effect=self.send).start()
        patch.object(console.uuid, 'uuid4', return_value=Mock(hex='abcdefabcdef1234')).start()

    def sleep(self, duration):
        self.now += duration

    def send(self, _connection, codes, interval):
        self.sent.append(codes)
        self.sleep(interval)

    def test_delayed_dialog_and_visible_marker_precede_any_command_input(self):
        expected = [['meta_l', 'r'], ['ctrl', 'a']] + encode('efiinputabcdefabcdef')
        samples = iter(('desktop', '运 行\n', '运行\nefiinputabc', '运行\nefiinputabcdefabcdef'))

        def recognize(_stem, _deadline, **_options):
            value = next(samples)
            if value.endswith('abcdefabcdef'):
                self.assertEqual(self.sent, expected)
            return value

        with patch.object(self.console, 'recognize', side_effect=recognize):
            self.console.launch('cmd /c echo tested', 30, 'test')
        self.assertEqual(self.sent, expected + [['ctrl', 'a']] + encode('cmd /c echo tested') + [['ret']])

    def test_wrong_window_never_receives_a_command_or_return(self):
        with patch.object(self.console, 'recognize', return_value='cmd.exe\nC:\\>efiinputabcdefabcdef'):
            with self.assertRaises(console.ConsoleNotReady):
                self.console.launch('cmd /c echo tested', 3, 'test')
        self.assertEqual(self.sent, [['meta_l', 'r']])

    def test_lost_first_hotkey_is_retried_before_marker_or_command_input(self):
        def recognize(_stem, _deadline, **_options):
            if self.sent.count(['meta_l', 'r']) < 2:
                self.assertNotIn(['ret'], self.sent)
                self.assertNotIn(['ctrl', 'a'], self.sent)
                return 'desktop'
            if ['ctrl', 'a'] not in self.sent:
                return 'Run'
            return 'Run\nefiinputabcdefabcdef'

        with patch.object(self.console, 'recognize', side_effect=recognize):
            self.console.launch('cmd', 30, 'test')
        expected = [['meta_l', 'r'], ['meta_l', 'r']]
        expected += [['ctrl', 'a']] + encode('efiinputabcdefabcdef')
        expected += [['ctrl', 'a']] + encode('cmd') + [['ret']]
        self.assertEqual(self.sent, expected)

    def test_delayed_ocr_retry_does_not_close_a_newly_visible_dialog(self):
        appeared = False
        initial = True

        def send(_connection, codes, interval):
            if appeared:
                self.assertNotEqual(codes, ['esc'], 'a stale absent-window frame cannot close the current popup')
            self.send(_connection, codes, interval)

        def recognize(_stem, _deadline, **_options):
            nonlocal appeared, initial
            if initial:
                initial = False
                self.sleep(6)
                appeared = True
                return 'desktop'
            return 'Run\nefiinputabcdefabcdef'

        with patch.object(console, 'send_key', side_effect=send), patch.object(self.console, 'recognize', side_effect=recognize):
            self.console.launch('cmd', 30, 'test')
        self.assertEqual(self.sent[:2], [['meta_l', 'r'], ['meta_l', 'r']])
        self.assertEqual(self.sent.count(['esc']), 0)
        self.assertEqual(self.sent.count(['ret']), 1)

    def test_reopening_an_unready_window_is_bounded_and_never_types_into_it(self):
        with patch.object(self.console, 'recognize', return_value='desktop'):
            with self.assertRaises(console.ConsoleNotReady):
                self.console.launch('cmd', 12, 'test')
        self.assertGreaterEqual(self.sent.count(['meta_l', 'r']), 2)
        self.assertTrue(all(key == ['meta_l', 'r'] for key in self.sent))
        self.assertLessEqual(self.now, 12)

    def test_pause_before_reopen_prevents_more_keyboard_input(self):
        def recognize(_stem, _deadline, **_options):
            if self.now >= 5:
                self.connection.command.return_value = {'running': False}
            return 'desktop'

        with patch.object(self.console, 'recognize', side_effect=recognize):
            with self.assertRaisesRegex(RuntimeError, 'paused'):
                self.console.launch('cmd', 30, 'test')
        self.assertEqual(self.sent, [['meta_l', 'r']])

    def test_missing_or_mistyped_marker_never_submits(self):
        with patch.object(self.console, 'recognize', return_value='运行\nefiinputabc'):
            with self.assertRaises(console.ConsoleNotReady):
                self.console.launch('cmd /c echo tested', 10, 'test')
        self.assertNotIn(['ret'], self.sent)
        self.assertNotIn(['slash'], self.sent)

    def test_marker_wait_never_reopens_a_dialog_that_was_already_confirmed(self):
        with patch.object(self.console, 'recognize', return_value='Run\nwrong-marker'):
            with self.assertRaises(console.ConsoleNotReady):
                self.console.launch('cmd', 20, 'test')
        self.assertEqual(self.sent.count(['meta_l', 'r']), 1)
        self.assertNotIn(['ret'], self.sent)

    def test_stolen_window_restarts_with_a_fresh_marker_before_any_submission(self):
        samples = iter((
            'Run', 'cmd.exe\nX:\\imdisk.cmd', 'cmd.exe\nX:\\imdisk.cmd',
            'Run\nefiinput111111111111', 'Run\nefiinput111111111111', 'Run\nefiinput222222222222',
        ))

        def recognize(_stem, _deadline, **_options):
            self.assertNotIn(['ret'], self.sent)
            self.assertNotIn(['slash'], self.sent)
            return next(samples)

        identities = (Mock(hex='111111111111aaaa'), Mock(hex='222222222222bbbb'))
        with patch.object(console.uuid, 'uuid4', side_effect=identities), patch.object(self.console, 'recognize', side_effect=recognize):
            self.console.launch('cmd /c echo tested', 60, 'test')
        self.assertEqual(list(samples), [], 'the fresh marker must be observed, not only typed')
        expected = []
        for marker in ('efiinput111111111111', 'efiinput222222222222'):
            expected += [['meta_l', 'r'], ['ctrl', 'a']] + encode(marker)
        expected += [['ctrl', 'a']] + encode('cmd /c echo tested') + [['ret']]
        self.assertEqual(self.sent, expected)

    def test_one_missing_title_sample_does_not_discard_a_valid_marker(self):
        samples = iter(('Run', 'redrawing', 'Run\nefiinputabcdefabcdef'))
        with patch.object(self.console, 'recognize', side_effect=lambda *_args, **_options: next(samples)):
            self.console.launch('cmd', 30, 'test')
        self.assertEqual(self.sent.count(['meta_l', 'r']), 1)
        self.assertEqual(self.sent.count(['ret']), 1)

    def test_repeated_foreground_changes_never_submit_a_command(self):
        def recognize(stem, _deadline, **_options):
            return 'Run' if stem.endswith('-dialog') else 'X:\\imdisk.cmd'

        with patch.object(self.console, 'recognize', side_effect=recognize):
            with self.assertRaises(console.ConsoleNotReady):
                self.console.launch('cmd /c echo tested', 20, 'test')
        self.assertGreaterEqual(self.sent.count(['meta_l', 'r']), 2)
        self.assertNotIn(['esc'], self.sent)
        self.assertNotIn(['ret'], self.sent)
        self.assertNotIn(['slash'], self.sent)

    def test_paused_guest_and_expired_deadline_send_nothing(self):
        self.connection.command.return_value = {'running': False}
        with self.assertRaisesRegex(RuntimeError, 'paused'):
            self.console.launch('cmd', 10, 'test')
        self.connection.command.return_value = {'running': True}
        with self.assertRaises(console.ConsoleNotReady):
            self.console.launch('cmd', 0, 'test')
        self.assertFalse(self.sent)

    def test_cancellation_during_input_never_submits(self):
        def cancel(*_):
            raise SystemExit('cancelled')

        with patch.object(self.console, 'recognize', return_value='Run'), patch.object(self.console, 'type', side_effect=cancel):
            with self.assertRaises(SystemExit):
                self.console.launch('cmd', 10, 'test')
        self.assertNotIn(['ret'], self.sent)

    def test_cancellation_or_deadline_during_long_command_never_submits(self):
        with patch.object(self.console, 'recognize', return_value='Run\nefiinputabcdefabcdef'):
            with self.assertRaises(console.ConsoleNotReady):
                self.console.launch('cmd /c ' + 'x' * 100, 10, 'test')
        self.assertNotIn(['ret'], self.sent)

    def test_rejects_oversize_multiline_or_untypable_commands_before_input(self):
        for command in ('', 'x' * 260, 'cmd\necho unexpected', 'cmd\techo unexpected', '你好'):
            with self.subTest(command=command), self.assertRaises(ValueError):
                self.console.launch(command, 10, 'test')
        self.assertFalse(self.sent)

    def test_run_title_is_a_separate_line_and_supports_chinese_spacing(self):
        self.assertTrue(console.run_dialog('运 行\nOpen:'))
        self.assertTrue(console.run_dialog('回 运 行\nOpen:'))
        self.assertTrue(console.run_dialog('要 运 行\nOpen:'))
        self.assertTrue(console.run_dialog('回 运 行 X\nOpen:'))
        self.assertTrue(console.run_dialog('[] Run\nOpen:'))
        self.assertTrue(console.run_dialog('Run\nOpen:'))
        self.assertFalse(console.run_dialog('C:\\>run a command'))
        self.assertFalse(console.run_dialog('C:\\>run'))
        self.assertFalse(console.run_dialog('a command named Run'))


class NativeOcrTest(unittest.TestCase):
    @staticmethod
    def connection():
        connection = Mock()
        connection.frame = b'complete native framebuffer'

        def command(name, arguments=None):
            if name == 'query-status':
                return {'running': True}
            if name == 'screendump':
                Path(arguments['filename']).write_bytes(connection.frame)
                return {}
            raise AssertionError('unexpected QMP command ' + name)

        connection.command.side_effect = command
        return connection

    def test_window_geometry_excludes_dark_background_borders_and_edit_lines(self):
        report = (
            '  0: 800x600+0+0 436.6,280.7 354777 gray(0)\n'
            '  25: 420x223+16+325 224.5,436.1 86910 gray(255)\n'
            '  9: 784x510+8+27 498.2,107.1 31635 gray(255)\n'
            '  152: 318x21+80+425 238.5,435.0 6678 gray(255)\n'
        )
        self.assertEqual(console.panel_geometry(report), '420x223+16+325')
        self.assertEqual(console.edit_geometry(report, '420x223+16+325'), '318x21+80+425')
        self.assertEqual(console.panel_geometry(report.replace('gray(255)', 'gray(100%)')), '420x223+16+325')
        self.assertIsNone(console.panel_geometry('  0: 800x600+0+0 0,0 480000 gray(0)'))

    def test_the_smaller_solid_window_is_selected_above_another_light_window(self):
        report = ('  1: 700x400+20+10 350,200 250000 gray(255)\n'
                  '  2: 420x223+300+150 510,261 86910 gray(255)\n')
        self.assertEqual(console.panel_geometry(report), '420x223+300+150')

    def test_bordered_edit_text_and_title_come_from_the_same_frame(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        with tempfile.TemporaryDirectory(prefix='native-ocr-', dir=output) as name:
            connection = self.connection()
            helper = console.NativeConsole(connection, name)
            replies = [Mock(returncode=0, stdout=text) for text in ('', '回 运 行\n', '打开 (O): |efiinput6056cb9a6a23|\n')]
            with patch.object(console.subprocess, 'run', side_effect=replies) as run:
                text = helper.recognize('test', console.time.monotonic() + 60)
            self.assertTrue(console.run_dialog(text))
            self.assertIn('efiinput6056cb9a6a23', console.compact(text))
            commands = [call.args[0] for call in run.call_args_list]
            self.assertEqual(commands[1][-1], '11')
            self.assertEqual(commands[2][-1], '6')
            self.assertEqual(commands[1][1], commands[2][1])
            self.assertEqual((Path(name) / 'test.txt').read_text(), text)
            snapshots = [call for call in connection.command.call_args_list if call.args[0] == 'screendump']
            self.assertEqual(len(snapshots), 1)

    def test_ocr_failure_is_bounded_and_not_accepted_as_readiness(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        with tempfile.TemporaryDirectory(prefix='native-ocr-', dir=output) as name:
            connection = self.connection()
            helper = console.NativeConsole(connection, name)
            result = Mock(returncode=1, stderr='OCR failed')
            with patch.object(console.subprocess, 'run', return_value=result) as run:
                with self.assertRaisesRegex(RuntimeError, 'OCR failed'):
                    helper.recognize('test', console.time.monotonic() + 2)
            self.assertLessEqual(run.call_args.kwargs['timeout'], 2)
            self.assertEqual(run.call_args.kwargs['env']['OMP_THREAD_LIMIT'], '1')
            self.assertFalse((Path(name) / 'test.txt').exists())

    def test_identical_frames_reuse_only_their_complete_ocr(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        with tempfile.TemporaryDirectory(prefix='native-ocr-', dir=output) as name:
            connection = self.connection()
            helper = console.NativeConsole(connection, name)
            replies = [Mock(returncode=0, stdout=value) for value in ('', 'Run\n', 'Open: marker')]
            with patch.object(console.subprocess, 'run', side_effect=replies) as run:
                deadline = console.time.monotonic() + 60
                first = helper.recognize('same', deadline)
                second = helper.recognize('same', deadline)
            self.assertEqual(first, second)
            self.assertEqual(run.call_count, 3)
            captures = [call for call in connection.command.call_args_list if call.args[0] == 'screendump']
            self.assertEqual(len(captures), 2)
            metadata = json.loads((Path(name) / 'same.frame.json').read_text())
            self.assertTrue(metadata['ocr_complete'])
            self.assertTrue(metadata['ocr_cached'])
            self.assertEqual(metadata['image'], 'same.ppm')
            self.assertEqual(len(metadata['frame_sha256']), 64)

    def test_changed_frame_does_not_retain_a_previous_run_title(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        with tempfile.TemporaryDirectory(prefix='native-ocr-', dir=output) as name:
            connection = self.connection()
            helper = console.NativeConsole(connection, name)
            replies = [Mock(returncode=0, stdout=value) for value in ('', 'Run', '', '', 'desktop', '')]
            with patch.object(console.subprocess, 'run', side_effect=replies) as run:
                deadline = console.time.monotonic() + 60
                self.assertTrue(console.run_dialog(helper.recognize('change', deadline)))
                connection.frame = b'another native framebuffer'
                self.assertFalse(console.run_dialog(helper.recognize('change', deadline)))
            self.assertEqual(run.call_count, 6)
            metadata = json.loads((Path(name) / 'change.frame.json').read_text())
            self.assertFalse(metadata['ocr_cached'])
            self.assertTrue(metadata['ocr_complete'])

    def test_panel_mode_and_stem_each_require_their_own_analysis(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        with tempfile.TemporaryDirectory(prefix='native-ocr-', dir=output) as name:
            helper = console.NativeConsole(self.connection(), name)
            result = Mock(returncode=0, stdout='Run', stderr='')
            with patch.object(console.subprocess, 'run', return_value=result) as run:
                deadline = console.time.monotonic() + 60
                helper.recognize('one', deadline)
                self.assertEqual(run.call_count, 3)
                helper.recognize('one', deadline, panel=True)
                self.assertEqual(run.call_count, 7)
                helper.recognize('two', deadline, panel=True)
                self.assertEqual(run.call_count, 11)

    def test_partial_ocr_failure_invalidates_a_previous_cached_frame(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        with tempfile.TemporaryDirectory(prefix='native-ocr-', dir=output) as name:
            connection = self.connection()
            helper = console.NativeConsole(connection, name)
            good = [Mock(returncode=0, stdout=value) for value in ('', 'Run', '')]
            failure = Mock(returncode=1, stderr='conversion failed')
            with patch.object(console.subprocess, 'run', side_effect=good + [failure] + good) as run:
                deadline = console.time.monotonic() + 60
                helper.recognize('partial', deadline)
                original = connection.frame
                connection.frame = b'changed frame with failed conversion'
                with self.assertRaisesRegex(RuntimeError, 'conversion failed'):
                    helper.recognize('partial', deadline)
                metadata = json.loads((Path(name) / 'partial.frame.json').read_text())
                self.assertFalse(metadata['ocr_complete'])
                connection.frame = original
                self.assertTrue(console.run_dialog(helper.recognize('partial', deadline)))
            self.assertEqual(run.call_count, 7)

    def test_missing_confirmed_panel_cannot_acknowledge_or_cache_input(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        with tempfile.TemporaryDirectory(prefix='native-ocr-', dir=output) as name:
            helper = console.NativeConsole(self.connection(), name)
            result = Mock(returncode=0, stdout='  0: 800x600+0+0 0,0 480000 gray(0)', stderr='')
            with patch.object(console.subprocess, 'run', return_value=result) as run:
                deadline = console.time.monotonic() + 60
                self.assertEqual(helper.recognize('lost', deadline, panel=True, expected_panel='420x223+16+325'), '')
                self.assertEqual(helper.recognize('lost', deadline, panel=True, expected_panel='420x223+16+325'), '')
            self.assertEqual(run.call_count, 2)
            self.assertTrue(all(call.args[0][0] == 'magick' for call in run.call_args_list))
            metadata = json.loads((Path(name) / 'lost.frame.json').read_text())
            self.assertEqual(metadata['ocr_skipped'], 'confirmed dialog panel changed or absent')
            self.assertFalse(metadata['ocr_complete'])
            self.assertFalse(metadata['ocr_cached'])
            self.assertEqual((Path(name) / 'lost.txt').read_text(), '')

    def test_unclassified_dialog_still_uses_full_ocr_on_the_same_frame(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        with tempfile.TemporaryDirectory(prefix='native-ocr-', dir=output) as name:
            helper = console.NativeConsole(self.connection(), name)
            dark = Mock(returncode=0, stdout='  0: 800x600+0+0 0,0 480000 gray(0)', stderr='')
            replies = [dark, dark] + [Mock(returncode=0, stdout=value) for value in ('', 'Run', 'Open: marker')]
            with patch.object(console.subprocess, 'run', side_effect=replies) as run:
                deadline = console.time.monotonic() + 60
                self.assertFalse(console.run_dialog(helper.recognize('mode', deadline, panel=True, expected_panel='420x223+16+325')))
                self.assertTrue(console.run_dialog(helper.recognize('mode', deadline, panel=True)))
            self.assertEqual(run.call_count, 5)
            metadata = json.loads((Path(name) / 'mode.frame.json').read_text())
            self.assertTrue(metadata['ocr_complete'])
            self.assertIsNone(metadata['expected_panel'])
            self.assertIsNone(metadata['ocr_skipped'])

    def test_another_light_window_cannot_replace_the_confirmed_panel(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        with tempfile.TemporaryDirectory(prefix='native-ocr-', dir=output) as name:
            helper = console.NativeConsole(self.connection(), name)
            report = '  9: 438x188+19+35 237.5,128.5 82275 gray(255)\n'
            result = Mock(returncode=0, stdout=report, stderr='')
            with patch.object(console.subprocess, 'run', return_value=result) as run:
                text = helper.recognize('copy-dialog', console.time.monotonic() + 60, panel=True, expected_panel='420x223+16+325')
            self.assertEqual(text, '')
            self.assertEqual(run.call_count, 1)
            metadata = json.loads((Path(name) / 'copy-dialog.frame.json').read_text())
            self.assertEqual(metadata['geometry'], '438x188+19+35')
            self.assertEqual(metadata['expected_panel'], '420x223+16+325')
            self.assertFalse(metadata['ocr_complete'])


if __name__ == '__main__':
    unittest.main()
