# SPDX-License-Identifier: LGPL-3.0-or-later
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

import test_command_result as results
from result_disk import create, image_spec


spec = importlib.util.spec_from_file_location('command_console', Path(__file__).with_name('command-console.py'))
command = importlib.util.module_from_spec(spec)
spec.loader.exec_module(command)


@unittest.skipUnless(shutil.which('mkfs.fat') and shutil.which('mcopy'), 'FAT host tools required')
class CommandConsoleTest(unittest.TestCase):
    def setUp(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        temporary = tempfile.TemporaryDirectory(prefix='native-command-', dir=output)
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name).resolve()
        self.image = self.directory / 'result.img'
        case = self.directory / 'case.id'
        case.write_text(results.CommandResultTest.case + '\n')
        create(self.image, Path(__file__).with_name('accept.cmd'), case)
        self.now = 0
        self.addCleanup(patch.stopall)
        self.connection = patch.object(command, 'EfiInputQmp').start().return_value
        self.connection.command.return_value = {'running': True}
        self.console = patch.object(command, 'NativeConsole').start().return_value
        patch.object(command.time, 'monotonic', side_effect=lambda: self.now).start()
        patch.object(command.time, 'sleep', side_effect=self.sleep).start()
        patch.object(command.uuid, 'uuid4', return_value=Mock(hex=results.CommandResultTest.invocation)).start()
        self.copy = patch.object(command.subprocess, 'run').start()
        self.copy.return_value = subprocess.CompletedProcess([], 1, b'', b'no result')
        arguments = [
            'command-console.py', str(self.directory), '--result-image', str(self.image),
            '--case', results.CommandResultTest.case, '--version', results.CommandResultTest.version,
            '--mcopy', 'mcopy', '--timeout', '5', '--require-optical',
        ]
        patch.object(sys, 'argv', arguments).start()

    def sleep(self, duration):
        self.now += duration

    def invoke(self):
        with contextlib.redirect_stdout(io.StringIO()):
            command.run()

    def test_complete_command_is_submitted_but_only_fresh_fat_result_is_acceptance(self):
        stale = results.CommandResultTest.result.replace(results.CommandResultTest.invocation.encode(), b'old-run')
        self.copy.side_effect = (
            subprocess.CompletedProcess([], 0, stale, b''),
            subprocess.CompletedProcess([], 0, results.CommandResultTest.result, b''),
        )
        self.invoke()
        submitted, deadline, _ = self.console.launch.call_args.args
        self.assertTrue(submitted.startswith('%ComSpec% /d /c C:\\EFITEST.CMD '))
        self.assertTrue(submitted.endswith(results.CommandResultTest.invocation))
        self.assertLessEqual(len(submitted), 259)
        self.assertEqual(deadline, 5)
        result = self.directory / ('windows-command-' + results.CommandResultTest.invocation + '.txt')
        self.assertEqual(result.read_bytes(), results.CommandResultTest.result)
        self.assertEqual(self.copy.call_args.args[0][2], image_spec(self.image))
        self.connection.close.assert_called_once()

    def test_failed_readiness_retries_the_same_short_path_promptly(self):
        self.console.launch.side_effect = (command.ConsoleNotReady('not ready yet'), None)

        def copy(*_args, **_options):
            if self.console.launch.call_count >= 2:
                return subprocess.CompletedProcess([], 0, results.CommandResultTest.result, b'')
            return subprocess.CompletedProcess([], 1, b'', b'no result')

        self.copy.side_effect = copy
        self.invoke()
        submitted = [call.args[0] for call in self.console.launch.call_args_list]
        self.assertEqual(len(submitted), 2)
        self.assertEqual(submitted[0], submitted[1])
        self.assertTrue(submitted[0].startswith('%ComSpec% /d /c C:\\EFITEST.CMD '))
        self.assertLess(self.now, 5)

    def test_submitted_probes_advance_then_keep_the_exhaustive_scan(self):
        sys.argv[sys.argv.index('--timeout') + 1] = '150'

        def copy(*_args, **_options):
            if self.console.launch.call_count >= 5:
                return subprocess.CompletedProcess([], 0, results.CommandResultTest.result, b'')
            return subprocess.CompletedProcess([], 1, b'', b'no result')

        self.copy.side_effect = copy
        self.invoke()
        submitted = [call.args[0] for call in self.console.launch.call_args_list]
        for value, drive in zip(submitted[:3], 'CDE'):
            self.assertEqual(value, '%ComSpec% /d /c ' + drive + ':\\EFITEST.CMD ' + results.CommandResultTest.invocation)
            self.assertLess(len(value), 75)
        self.assertEqual(submitted[3], submitted[4])
        self.assertTrue(submitted[3].startswith('%SystemRoot%\\System32\\cmd.exe /d /c for %d in (C D E F'))
        self.assertIn('W Y Z)', submitted[3])
        self.assertTrue(submitted[3].endswith(results.CommandResultTest.invocation))
        self.assertLessEqual(len(submitted[3]), 259)
        prefix = '%SystemRoot%\\System32\\cmd.exe /d /c '
        scan = submitted[3].removeprefix(prefix).replace(results.CommandResultTest.invocation, 'f' * 32)
        complete_ids = command.run_candidates('f' * 32, scan)
        self.assertTrue(all(len(value) < 75 and value.startswith('%ComSpec% /d /c ') for value in complete_ids[:3]))
        self.assertEqual(complete_ids[-1], prefix + scan)
        self.assertTrue(all(len(value) <= 259 and value.endswith('f' * 32) for value in complete_ids))

    def test_missing_visible_readiness_never_becomes_acceptance(self):
        self.console.launch.side_effect = command.ConsoleNotReady('no visible keyboard acknowledgement')
        with self.assertRaisesRegex(RuntimeError, 'no visible keyboard acknowledgement'):
            self.invoke()
        self.assertFalse(list(self.directory.glob('windows-command-*.txt')))
        self.connection.close.assert_called_once()

    def test_readiness_cancellation_closes_qmp_without_publishing_result(self):
        self.console.launch.side_effect = lambda *_: command.cancelled(command.signal.SIGTERM, None)
        with self.assertRaisesRegex(SystemExit, 'cancelled by signal'):
            self.invoke()
        self.assertFalse(list(self.directory.glob('windows-command-*.txt')))
        self.connection.close.assert_called_once()

    def test_stopped_guest_sends_no_input(self):
        self.connection.command.return_value = {'running': False}
        with self.assertRaisesRegex(RuntimeError, 'guest stopped'):
            self.invoke()
        self.console.launch.assert_not_called()
        self.connection.close.assert_called_once()


if __name__ == '__main__':
    unittest.main()
