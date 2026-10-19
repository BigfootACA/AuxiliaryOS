# SPDX-License-Identifier: LGPL-3.0-or-later
import struct
import unittest

from native_state import collect_native_state
from native_threads import collect_process_threads
import test_native_state as fixtures


class NativeThreadsTest(unittest.TestCase):
    first = 0xffffcd0200100000
    second = 0xffffcd0200200000

    def setUp(self):
        fixture = fixtures.ModernNativeStateTest()
        fixture.setUp()
        self.memory, self.read, self.process = fixture.memory, fixture.read, fixture.other
        self.head = self.process + 0x360
        self.state = collect_native_state(self.read, fixture.base + 0x203000)
        struct.pack_into('<QQ', self.memory[self.process], 0x360, self.first + 0x558, self.second + 0x558)
        for address, tid, state, following, previous in (
            (self.first, 100, 5, self.second + 0x558, self.head),
            (self.second, 104, 2, self.head, self.first + 0x558),
        ):
            record = bytearray(0x800)
            struct.pack_into('<QQ', record, 0x558, following, previous)
            struct.pack_into('<QQ', record, 0x4e8, 80, tid)
            struct.pack_into('<Q', record, 0x240, self.process)
            struct.pack_into('<Q', record, 0xb0, fixture.process)  # attached process differs from owner
            record[0x17c], record[0x2a3] = state, 17
            struct.pack_into('<Q', record, 0x48, 123456)
            struct.pack_into('<Q', record, 0x58, address + 0x10000)
            struct.pack_into('<Q', record, 0xe8, 0x100000 + tid * 4096)
            struct.pack_into('<I', record, 0x2ac, 20)
            struct.pack_into('<I', record, 0x2fc, 30)
            self.memory[address] = record

    def observe(self, **options):
        return collect_process_threads(self.read, self.state, **options)

    def test_validated_owner_cid_and_actual_ethread_links_select_correct_objects(self):
        result = self.observe()
        self.assertTrue(result['available'])
        self.assertEqual(len(result['processes']), 1)
        process = result['processes'][0]
        self.assertNotIn('read_error', process)
        self.assertEqual(process['head'], hex(self.head))
        threads = process['threads']
        self.assertEqual([row['address'] for row in threads], [hex(self.first), hex(self.second)])
        self.assertEqual([row['tid'] for row in threads], [100, 104])
        self.assertEqual(threads[0]['state'], 'Waiting')
        self.assertEqual(threads[0]['wait_reason'], {'value': 17, 'name': 'WrLpcReply'})
        self.assertEqual(threads[1]['state'], 'Running')
        self.assertIsNone(threads[1]['wait_reason'])  # stale wait reason is not a live wait
        self.assertEqual((threads[0]['cycles'], threads[0]['kernel_time'], threads[0]['user_time']), (123456, 20, 30))

    def test_wrong_owner_or_cid_is_not_a_valid_thread_identity(self):
        for offset, value in ((0x240, self.first), (0x4e8, 4), (0x4f0, 0)):
            with self.subTest(offset=offset):
                old = bytes(self.memory[self.first][offset:offset + 8])
                struct.pack_into('<Q', self.memory[self.first], offset, value)
                result = self.observe()['processes'][0]
                self.assertFalse(result['threads'])
                self.assertIn('read_error', result)
                self.memory[self.first][offset:offset + 8] = old

    def test_corrupt_backlink_keeps_only_previously_valid_threads(self):
        struct.pack_into('<Q', self.memory[self.second], 0x560, 0)
        process = self.observe()['processes'][0]
        self.assertEqual(len(process['threads']), 1)
        self.assertIn('backlink', process['read_error'])

    def test_cycles_and_short_reads_are_bounded_partial_errors(self):
        struct.pack_into('<Q', self.memory[self.second], 0x558, self.first + 0x558)
        process = self.observe()['processes'][0]
        self.assertEqual(len(process['threads']), 2)
        self.assertIn('cyclic', process['read_error'])
        del self.memory[self.second]
        process = self.observe()['processes'][0]
        self.assertEqual(len(process['threads']), 1)
        self.assertIn('read_error', process)

    def test_intentional_limit_is_reported_as_truncation(self):
        process = self.observe(limit=1)['processes'][0]
        self.assertEqual(len(process['threads']), 1)
        self.assertTrue(process['truncated'])
        self.assertNotIn('read_error', process)
        for limit in (0, -1, 33):
            with self.subTest(limit=limit), self.assertRaises(ValueError):
                self.observe(limit=limit)

    def test_process_identity_and_list_tail_are_checked(self):
        struct.pack_into('<Q', self.memory[self.process], 0x368, 0)
        self.assertIn('tail', self.observe()['processes'][0]['read_error'])
        struct.pack_into('<Q', self.memory[self.process], 0x1c0, 4)
        self.assertIn('PID', self.observe()['processes'][0]['read_error'])

    def test_version_mismatch_never_reads_private_fields(self):
        self.state['image']['age'] = 6

        def forbidden(*_):
            self.fail('unknown layout accessed private memory')

        self.assertFalse(collect_process_threads(forbidden, self.state)['available'])

    def test_names_are_matched_without_case_and_unselected_processes_are_not_read(self):
        self.assertEqual(len(self.observe(names=('CMD.EXE',))['processes']), 1)
        self.assertFalse(self.observe(names=('not-present',))['processes'])

    def test_unknown_wait_reason_is_retained_without_inventing_a_label(self):
        self.memory[self.first][0x2a3] = 255
        row = self.observe()['processes'][0]['threads'][0]
        self.assertEqual(row['wait_reason'], {'value': 255, 'name': None})

    def test_selected_process_count_is_bounded(self):
        self.state['processes'] = [self.state['processes'][1]] * 9
        observed = self.observe()
        self.assertTrue(observed['processes_truncated'])
        self.assertEqual(len(observed['processes']), 8)


if __name__ == '__main__':
    unittest.main()
