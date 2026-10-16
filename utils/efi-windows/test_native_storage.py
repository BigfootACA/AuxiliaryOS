# SPDX-License-Identifier: LGPL-3.0-or-later
import importlib.util
import os
from pathlib import Path
import subprocess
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
        patch.object(storage, 'send_key', side_effect=lambda _, codes: self.sent.append(codes)).start()
        patch.object(storage, 'type_text', side_effect=lambda _, text, **_kw: self.sent.append(text)).start()
        patch.object(storage.time, 'sleep').start()
        patch.object(storage.subprocess, 'run', return_value=subprocess.CompletedProcess([], 0, 'C: EFIPROOF\n', '')).start()

    def test_observation_retains_readonly_query_output_and_closes_qmp_before_ocr(self):
        def recognize(*_args, **_kwargs):
            self.assertTrue(self.closed)
            return subprocess.CompletedProcess([], 0, 'C: EFIPROOF\n', '')

        storage.subprocess.run.side_effect = recognize
        storage.observe(self.directory)
        self.assertEqual(self.sent, [['meta_l', 'r'], ['ctrl', 'a']] + [command for _, command in storage.STORAGE_QUERIES])
        for name, _ in storage.STORAGE_QUERIES:
            self.assertTrue((self.directory / f'native-storage-{name}.ppm').exists())
        self.assertEqual((self.directory / 'native-storage.txt').read_text().count('C: EFIPROOF\n'), 3)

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
        storage.type_text.side_effect = RuntimeError('input failed')
        with self.assertRaisesRegex(RuntimeError, 'input failed'):
            storage.observe(self.directory)
        self.assertTrue(self.closed)
        self.assertFalse((self.directory / 'native-storage-logical.ppm').exists())


if __name__ == '__main__':
    unittest.main()
