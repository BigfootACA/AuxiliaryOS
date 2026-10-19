# SPDX-License-Identifier: LGPL-3.0-or-later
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
        expected = [['esc'], ['meta_l', 'r'], ['ctrl', 'a']] + encode('efiinputabcdefabcdef')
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
        self.assertEqual(self.sent, [['esc'], ['meta_l', 'r']])

    def test_missing_or_mistyped_marker_never_submits(self):
        with patch.object(self.console, 'recognize', return_value='运行\nefiinputabc'):
            with self.assertRaises(console.ConsoleNotReady):
                self.console.launch('cmd /c echo tested', 10, 'test')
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
            connection = Mock()
            connection.command.return_value = {'running': True}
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
            connection = Mock()
            connection.command.return_value = {'running': True}
            helper = console.NativeConsole(connection, name)
            result = Mock(returncode=1, stderr='OCR failed')
            with patch.object(console.subprocess, 'run', return_value=result) as run:
                with self.assertRaisesRegex(RuntimeError, 'OCR failed'):
                    helper.recognize('test', console.time.monotonic() + 2)
            self.assertLessEqual(run.call_args.kwargs['timeout'], 2)
            self.assertEqual(run.call_args.kwargs['env']['OMP_THREAD_LIMIT'], '1')
            self.assertFalse((Path(name) / 'test.txt').exists())


if __name__ == '__main__':
    unittest.main()
