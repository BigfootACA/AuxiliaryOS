# SPDX-License-Identifier: LGPL-3.0-or-later
import json
import os
from pathlib import Path
import tempfile
import types
import unittest
from unittest.mock import patch

import owner_progress


class OwnerProgressTest(unittest.TestCase):
    def setUp(self):
        output = Path(os.environ.get('O', 'build-agent2'))
        output.mkdir(parents=True, exist_ok=True)
        temporary = tempfile.TemporaryDirectory(prefix='efi-owner-progress-', dir=output)
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        self.now = 0.0
        self.clock = patch.object(owner_progress.time, 'monotonic', side_effect=lambda: self.now)
        self.clock.start()
        self.addCleanup(self.clock.stop)
        self.progress = owner_progress.OwnerProgress(self.directory)
        self.addCleanup(self.progress.close)
        self.children = {'qemu.log': types.SimpleNamespace(pid=123, poll=lambda: None)}

    def rows(self):
        return [json.loads(line) for line in (self.directory / 'owner-progress.jsonl').read_text().splitlines()]

    def test_phase_boundary_is_persisted_with_owned_process_identity(self):
        with patch.object(self.progress, 'observe_qmp') as query:
            self.progress.record('starting', 1800, self.children, force=True)
            query.assert_not_called()
        row, = self.rows()
        self.assertEqual(row['children'], {'qemu.log': {'pid': 123, 'returncode': None}})
        self.assertEqual(row['owner_pid'], os.getpid())
        self.assertEqual((row['elapsed'], row['remaining']), (0, 1800))

    def test_periodic_recording_is_bounded_without_extending_the_deadline(self):
        with patch.object(self.progress, 'observe_qmp', return_value={'status': 'running'}) as query:
            self.assertTrue(self.progress.record('pre-ebs', 100, self.children))
            self.now = 29
            self.assertFalse(self.progress.record('pre-ebs', 100, self.children))
            self.now = 30
            self.assertTrue(self.progress.record('pre-ebs', 100, self.children))
            self.assertEqual(query.call_count, 2)
        self.assertEqual([row['remaining'] for row in self.rows()], [100, 70])

    def test_no_qmp_request_can_consume_the_final_observation_budget(self):
        with patch.object(self.progress, 'observe_qmp') as query:
            self.progress.record('pre-ebs', 20, self.children, force=True)
            self.progress.record('native', -1, self.children, force=True)
            query.assert_not_called()
        self.assertEqual(self.rows()[-1]['remaining'], 0)

    def test_live_native_console_keeps_exclusive_ownership_of_qmp(self):
        self.children['native-commands.log'] = types.SimpleNamespace(pid=124, poll=lambda: None)
        with patch.object(self.progress, 'observe_qmp') as query:
            self.assertTrue(self.progress.record('native', 1800, self.children, force=True))
            query.assert_not_called()
        row, = self.rows()
        self.assertEqual(row['phase'], 'native')
        self.assertEqual(row['remaining'], 1800)
        self.assertEqual(row['children']['native-commands.log'], {'pid': 124, 'returncode': None})
        self.assertEqual(row['qmp'], {'skipped': 'native command controller owns this monitor'})

    def test_live_optical_prompt_keeps_exclusive_ownership_of_qmp(self):
        self.children['boot-prompt.log'] = types.SimpleNamespace(pid=125, poll=lambda: None)
        with patch.object(self.progress, 'observe_qmp', return_value={'status': 'running'}) as query:
            self.assertTrue(self.progress.record('pre-ebs', 1800, self.children, force=True))
            query.assert_not_called()
        row, = self.rows()
        self.assertEqual(row['children']['boot-prompt.log'], {'pid': 125, 'returncode': None})
        self.assertEqual(row['qmp'], {'skipped': 'optical prompt controller owns this monitor'})

    def test_exited_optical_prompt_releases_qmp_for_read_only_observation(self):
        self.children['boot-prompt.log'] = types.SimpleNamespace(pid=125, poll=lambda: 0)
        with patch.object(self.progress, 'observe_qmp', return_value={'status': 'running'}) as query:
            self.assertTrue(self.progress.record('pre-ebs', 1800, self.children, force=True))
            query.assert_called_once_with()
        self.assertEqual(self.rows()[0]['qmp'], {'status': 'running'})

    def test_exited_native_console_releases_qmp_for_read_only_observation(self):
        self.children['native-commands.log'] = types.SimpleNamespace(pid=124, poll=lambda: 0)
        with patch.object(self.progress, 'observe_qmp', return_value={'status': 'running'}) as query:
            self.assertTrue(self.progress.record('native', 1800, self.children, force=True))
            query.assert_called_once_with()
        row, = self.rows()
        self.assertEqual(row['qmp'], {'status': 'running'})

    def test_final_process_return_codes_are_kept_without_querying_a_dead_guest(self):
        self.children['qemu.log'] = types.SimpleNamespace(pid=123, poll=lambda: -15)
        with patch.object(self.progress, 'observe_qmp') as query:
            self.progress.record('cleaned', 100, self.children, outcome='interrupted', force=True)
            query.assert_not_called()
        row, = self.rows()
        self.assertEqual(row['outcome'], 'interrupted')
        self.assertEqual(row['children']['qemu.log']['returncode'], -15)

    def test_read_only_queries_keep_partial_evidence_and_close_on_failure(self):
        calls = []

        class Connection:
            def command(self, name, arguments=None):
                calls.append((name, arguments))
                if name == 'query-status':
                    return {'running': True}
                raise RuntimeError('observation unavailable')

            def close(self):
                calls.append(('close', None))

        with patch.object(owner_progress, 'EfiInputQmp', return_value=Connection()):
            row = self.progress.observe_qmp()
        self.assertEqual(row['status'], {'running': True})
        self.assertTrue(row['non_atomic'])
        self.assertIn('observation unavailable', row['error'])
        self.assertEqual(calls, [('query-status', None), ('query-blockstats', None), ('close', None)])

    def test_existing_progress_is_never_overwritten(self):
        with self.assertRaises(FileExistsError):
            owner_progress.OwnerProgress(self.directory)

    def test_successful_queries_never_deliver_input_or_change_execution(self):
        calls = []

        class Connection:
            def command(self, name, arguments=None):
                calls.append((name, arguments))
                if name == 'query-status':
                    return {'running': True}
                if name == 'query-blockstats':
                    return [{'device': 'optical', 'stats': {
                        'rd_bytes': 4096, 'wr_bytes': 0, 'failed_rd_operations': 0, 'failed_wr_operations': 0,
                    }}]
                return 'CPU#0 PC=0x408da000'

            def close(self):
                calls.append(('close', None))

        with patch.object(owner_progress, 'EfiInputQmp', return_value=Connection()):
            row = self.progress.observe_qmp()
        self.assertEqual([name for name, _ in calls], ['query-status', 'query-blockstats', 'human-monitor-command', 'close'])
        self.assertEqual(calls[2][1], {'command-line': 'info registers -a'})
        self.assertEqual(row['blocks'][0]['read_bytes'], 4096)

    def test_observation_failure_cannot_prevent_phase_recording_and_cleanup(self):
        with patch.object(self.progress, 'observe_qmp', side_effect=OSError('observer disappeared')):
            self.assertFalse(self.progress.record('pre-ebs', 100, self.children))
        self.assertTrue(self.progress.record('cleaned', 100, {}, outcome='interrupted', force=True))
        row, = self.rows()
        self.assertEqual((row['phase'], row['outcome']), ('cleaned', 'interrupted'))


if __name__ == '__main__':
    unittest.main()
