# SPDX-License-Identifier: LGPL-3.0-or-later
import struct
import unittest
from unittest.mock import Mock

from native_memory import lower_memory, lower_translation, stage1_memory, stage1_read, NativeMemoryError, PhysicalRamReader


class NativeMemoryTest(unittest.TestCase):
    root = 0x40000000
    address = 0x2708000
    data_page = 0x40010000
    tcr = 17 | (5 << 32)

    def setUp(self):
        self.pages = {self.root + index * 4096: bytearray(4096) for index in range(4)}
        self.pages[self.data_page] = bytearray(index % 256 for index in range(4096))
        self.pages[self.data_page + 8192] = bytearray(b'z' * 4096)
        for level in range(4):
            shift = 39 - 9 * level
            index = (self.address >> shift) & 511
            target = self.root + (level + 1) * 4096 if level < 3 else self.data_page
            struct.pack_into('<Q', self.pages[self.root + level * 4096], index * 8, target | 3)
        leaf = (self.address >> 12) & 511
        struct.pack_into('<Q', self.pages[self.root + 3 * 4096], (leaf + 1) * 8, (self.data_page + 8192) | 3)
        self.reads = []

    def read(self, address, size):
        self.reads.append((address, size))
        page = self.pages.get(address & -4096)
        if page is None or (address & 4095) + size > 4096:
            raise NativeMemoryError('outside fixture RAM')
        return bytes(page[address & 4095:(address & 4095) + size])

    def test_real_page_translation_ignores_asid_and_retains_full_walk(self):
        state = lower_memory(self.read, self.root | (0xc400 << 48), self.tcr, self.address + 0x778, 128)
        self.assertEqual(bytes.fromhex(state['bytes']), bytes(self.pages[self.data_page][0x778:0x7f8]))
        self.assertEqual(state['spans'][0]['physical'], hex(self.data_page + 0x778))
        self.assertEqual([row['level'] for row in state['spans'][0]['walk']], [0, 1, 2, 3])

    def test_cross_page_reads_follow_discontiguous_physical_backing(self):
        state = lower_memory(self.read, self.root, self.tcr, self.address + 4090, 16)
        self.assertEqual(bytes.fromhex(state['bytes']), bytes(range(250, 256)) + b'z' * 10)
        self.assertEqual([(row['physical'], row['length']) for row in state['spans']],
                         [(hex(self.data_page + 4090), 6), (hex(self.data_page + 8192), 10)])

    def test_half_page_initial_table_and_cnp_preserve_its_real_base(self):
        self.pages[self.root][2048:4096] = self.pages[self.root][:2048]
        state = lower_translation(self.read, (self.root + 2048) | 1, self.tcr, self.address + 0x778)
        self.assertEqual(state['physical'], self.data_page + 0x778)
        self.assertEqual(state['walk'][0]['slot'], hex(self.root + 2048))

    def test_level_one_and_two_blocks(self):
        for level, physical in ((1, 0x80000000), (2, 0x40200000)):
            with self.subTest(level=level):
                self.setUp()
                shift = 39 - 9 * level
                index = (self.address >> shift) & 511
                struct.pack_into('<Q', self.pages[self.root + level * 4096], index * 8, physical | 1)
                state = lower_translation(self.read, self.root, self.tcr, self.address + 0x778)
                self.assertEqual(state['physical'], physical + ((self.address + 0x778) & ((1 << shift) - 1)))
                self.assertEqual(len(state['walk']), level + 1)

    def test_unsupported_or_disabled_translations_never_read_memory(self):
        for tcr, ttbr, address in (
            (self.tcr | (1 << 14), self.root, self.address),
            (self.tcr | (2 << 14), self.root, self.address),
            (self.tcr | (1 << 59), self.root, self.address),
            (17 | (6 << 32), self.root, self.address),
            (self.tcr | (1 << 7), self.root, self.address),
            (self.tcr, self.root | 2, self.address),
            (self.tcr, self.root, 1 << 47),
            (self.tcr, self.root, 1 << 64),
        ):
            with self.subTest(tcr=tcr, ttbr=ttbr, address=address):
                read = Mock(side_effect=AssertionError('invalid format read memory'))
                with self.assertRaises(NativeMemoryError):
                    lower_translation(read, ttbr, tcr, address)
                read.assert_not_called()

    def test_tagged_lower_address_requires_tbi(self):
        tagged = (0xab << 56) | self.address
        with self.assertRaises(NativeMemoryError):
            lower_translation(self.read, self.root, self.tcr, tagged)
        state = lower_translation(self.read, self.root, self.tcr | (1 << 37), tagged)
        self.assertEqual(state['physical'], self.data_page)

    def test_invalid_or_unaligned_descriptors_are_rejected(self):
        for level, descriptor in ((0, 0), (0, 2), (0, 0x80000001), (3, self.data_page | 1), (2, 0x40201001)):
            with self.subTest(level=level, descriptor=descriptor):
                self.setUp()
                index = (self.address >> (39 - 9 * level)) & 511
                struct.pack_into('<Q', self.pages[self.root + level * 4096], index * 8, descriptor)
                with self.assertRaises(NativeMemoryError):
                    lower_translation(self.read, self.root, self.tcr, self.address)

    def test_bounded_requests_and_short_reads_are_rejected(self):
        for length in (-1, 0, 257):
            with self.subTest(length=length), self.assertRaises(NativeMemoryError):
                lower_memory(self.read, self.root, self.tcr, self.address, length)
        with self.assertRaisesRegex(NativeMemoryError, 'short native table'):
            lower_translation(lambda *_: b'\0', self.root, self.tcr, self.address)

        def short_data(address, size):
            data = self.read(address, size)
            return data[:-1] if address >= self.data_page else data

        with self.assertRaisesRegex(NativeMemoryError, 'short native physical'):
            lower_memory(short_data, self.root, self.tcr, self.address, 16)

    def test_shorter_va_uses_the_correct_initial_table_level(self):
        state = lower_translation(self.read, self.root + 4096, 25 | (5 << 32), self.address)
        self.assertEqual(state['physical'], self.data_page)
        self.assertEqual([row['level'] for row in state['walk']], [1, 2, 3])

    def test_upper_half_page_root_and_independent_lower_bank(self):
        upper = ((1 << 64) - (1 << 47)) | self.address
        tcr = self.tcr | (17 << 16) | (2 << 30)
        self.pages[self.root][2048:4096] = self.pages[self.root][:2048]
        result = stage1_memory(self.read, self.root, self.root + 2048, tcr, upper, 16)
        self.assertEqual(result['address'], hex(upper))
        self.assertEqual(result['spans'][0]['walk'][0]['slot'], hex(self.root + 2048))
        self.assertEqual(result['bytes'], bytes(range(16)).hex())
        result = stage1_memory(self.read, self.root, 0, tcr, self.address, 16)
        self.assertEqual(result['bytes'], bytes(range(16)).hex())

    def test_diagnostic_header_spans_multiple_bounded_packets(self):
        start = self.address + 4096 - 260
        actual = stage1_read(self.read, self.root, 0, self.tcr, start, 264)
        self.assertEqual(actual, bytes(self.pages[self.data_page][-260:]) + b'z' * 4)
        self.assertTrue(all(length <= 256 for _, length in self.reads))
        self.assertIn((self.data_page + 8192, 4), self.reads)

    def test_diagnostic_large_and_unmapped_spans_are_rejected(self):
        with self.assertRaises(NativeMemoryError):
            stage1_read(self.read, self.root, 0, self.tcr, self.address, 4097)
        self.assertEqual(self.reads, [])
        with self.assertRaises(NativeMemoryError):
            stage1_read(self.read, self.root, 0, self.tcr, self.address + 8192 - 32, 264)

    def test_invalid_upper_bank_is_rejected_before_ram_reads(self):
        tcr = self.tcr | (17 << 16) | (2 << 30)
        upper = ((1 << 64) - (1 << 47)) | self.address
        for control, address in ((tcr ^ (1 << 30), upper), (tcr | (1 << 23), upper), (tcr, 0x8000000000000000)):
            with self.subTest(control=control, address=address):
                read = Mock(side_effect=AssertionError('invalid upper format read memory'))
                with self.assertRaises(NativeMemoryError):
                    stage1_memory(read, self.root, self.root, control, address, 16)
                read.assert_not_called()


class PhysicalRamReaderTest(unittest.TestCase):
    def test_exact_monitor_response_and_command(self):
        execute = Mock(return_value='0000000040000000: 0x01 0xab 0x00\r\n0000000040000003: 0x80\r\n')
        read = PhysicalRamReader(execute, [(0x40000000, 0x40001000)])
        self.assertEqual(read(0x40000000, 4), b'\x01\xab\0\x80')
        execute.assert_called_once_with('monitor xp /4bx 0x40000000', to_string=True)

    def test_mmio_and_out_of_bounds_spans_never_reach_the_monitor(self):
        execute = Mock(side_effect=AssertionError('invalid span reached the monitor'))
        read = PhysicalRamReader(execute, [(0x40000000, 0x40001000)])
        for address, length in ((0x9000000, 8), (0x3fffffff, 8), (0x40000fff, 2), (0x40000000, 257), (0x40000000, 0)):
            with self.subTest(address=address, length=length), self.assertRaises(NativeMemoryError):
                read(address, length)
        execute.assert_not_called()

    def test_a_corrupt_table_pointer_never_reads_device_memory(self):
        descriptor = struct.pack('<Q', 0x9000000 | 3)
        execute = Mock(return_value='40000000: ' + ' '.join(f'0x{value:02x}' for value in descriptor) + '\n')
        read = PhysicalRamReader(execute, [(0x40000000, 0x40001000)])
        with self.assertRaisesRegex(NativeMemoryError, 'RAM bounds'):
            lower_translation(read, 0x40000000, 16 | (5 << 32), 0)
        execute.assert_called_once_with('monitor xp /8bx 0x40000000', to_string=True)

    def test_corrupt_monitor_responses_are_not_diagnostic_bytes(self):
        for response in ('', 'unknown command\n', '40000001: 0x01\n', '40000000: 0x1\n',
                         '40000000: 0x01 0x02\n', '40000000: 0x01\n40000000: 0x02\n'):
            with self.subTest(response=response), self.assertRaises(NativeMemoryError):
                PhysicalRamReader(Mock(return_value=response), [(0x40000000, 0x40001000)])(0x40000000, 1)

    def test_empty_or_overflowing_ram_bounds_are_rejected(self):
        for ranges in ([], [(-1, 4096)], [(4096, 4096)], [(0, (1 << 48) + 1)]):
            with self.subTest(ranges=ranges), self.assertRaises(NativeMemoryError):
                PhysicalRamReader(Mock(), ranges)


if __name__ == '__main__':
    unittest.main()
