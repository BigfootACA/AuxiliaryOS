# SPDX-License-Identifier: LGPL-3.0-or-later
import importlib.util
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location('native_storage', Path(__file__).with_name('native-storage.py'))
storage = importlib.util.module_from_spec(spec)
spec.loader.exec_module(storage)


class NativeStorageTest(unittest.TestCase):
    def setUp(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        output.mkdir(parents=True, exist_ok=True)
        temporary = tempfile.TemporaryDirectory(prefix='efi-native-storage-', dir=output)
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        self.running = True
        self.closed = False
        self.sent = []
        owner = self

        class Connection:
            def __init__(self, _path):
                pass

            def command(self, name, arguments=None):
                if name == 'query-status':
                    return {'running': owner.running}
                if name == 'screendump':
                    Path(arguments['filename']).write_bytes(b'actual framebuffer fixture')
                return {}

            def close(self):
                owner.closed = True

        self.addCleanup(patch.stopall)
        patch.object(storage, 'EfiInputQmp', Connection).start()
        self.console = patch.object(storage, 'NativeConsole').start().return_value
        self.console.launch.side_effect = lambda text, *_: self.sent.append(text)
        self.console.wait.side_effect = self.observation

    def observation(self, predicate, stem, _deadline):
        name = stem.removeprefix('native-storage-')
        marker = 'EFISTORAGE' + name.upper() + 'COMPLETE'
        self.assertFalse(predicate(self.sent[-1]))
        self.assertTrue(predicate('C: EFIPROOF\n' + marker))
        (self.directory / (stem + '.ppm')).write_bytes(b'framebuffer fixture')
        return 'C: EFIPROOF\n' + marker

    def test_observation_retains_verified_query_output_and_closes_qmp(self):
        storage.observe(self.directory)
        self.assertEqual(len(self.sent), 3)
        for command, (_, query) in zip(self.sent, storage.STORAGE_QUERIES):
            self.assertTrue(command.startswith('%SystemRoot%\\System32\\cmd.exe /d /k ' + query + ' && echo '))
            self.assertIn('^', command)
        for name, _ in storage.STORAGE_QUERIES:
            self.assertTrue((self.directory / f'native-storage-{name}.ppm').exists())
        self.assertEqual((self.directory / 'native-storage.txt').read_text().count('C: EFIPROOF\n'), 3)
        self.assertTrue(self.closed)

    def test_paused_guest_sends_no_input(self):
        self.running = False
        with self.assertRaisesRegex(RuntimeError, 'paused'):
            storage.observe(self.directory)
        self.assertFalse(self.sent)
        self.assertTrue(self.closed)

    def test_existing_evidence_is_never_overwritten_or_repeated(self):
        (self.directory / 'native-storage-logical.ppm').write_bytes(b'keep')
        with self.assertRaises(FileExistsError):
            storage.observe(self.directory)
        self.assertFalse(self.sent)

    def test_failed_input_releases_the_connection_without_claiming_a_capture(self):
        self.console.launch.side_effect = RuntimeError('input failed')
        with self.assertRaisesRegex(RuntimeError, 'input failed'):
            storage.observe(self.directory)
        self.assertTrue(self.closed)
        self.assertFalse((self.directory / 'native-storage-logical.ppm').exists())

    def test_unexecuted_query_is_incomplete_and_does_not_claim_output(self):
        self.console.wait.side_effect = RuntimeError('no command output')
        with self.assertRaisesRegex(RuntimeError, 'no command output'):
            storage.observe(self.directory)
        self.assertEqual((self.directory / 'native-storage.txt').read_text(), '')
        self.assertTrue(self.closed)


if __name__ == '__main__':
    unittest.main()
