# SPDX-License-Identifier: LGPL-3.0-or-later
"""Do not accept incomplete numeric records from a wrapping EFI console."""
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location('memory_bench', Path(__file__).with_name('upper-memory-bench-console.py'))
bench = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bench)


class CounterRecordTest(unittest.TestCase):
    def test_complete_fixed_width_record(self):
        output = b'other\r\nEFI_UPPER_INDEX_BENCH ticks=0x00000000006d2c3a frequency=0x0000000002faf080\r\n'
        self.assertEqual(bench.counter_result(output, b'EFI_UPPER_INDEX_BENCH'), (7154746, 50000000))

    def test_actual_80_column_wrap_cannot_be_a_shorter_frequency(self):
        output = (
            b'EFI_UPPER_SPARSE_EMPTY_BENCH ticks=0x00000000006d2c3a frequency=0x0000000002faf0\r\n'
            b'80\r\nEFI_UPPER_SPARSE_EMPTY_BENCH rounds=256 branches=512\r\n'
        )
        self.assertIsNone(bench.counter_result(output, b'EFI_UPPER_SPARSE_EMPTY_BENCH'))

    def test_partial_or_overlong_fields_and_labels_are_not_records(self):
        valid = b'EFI_UPPER_INDEX_BENCH ticks=0x00000000006d2c3a frequency=0x0000000002faf080\n'
        for output in (valid[:-1], valid.replace(b'06d2c3a', b'6d2c3a'), valid.replace(b'2faf080', b'02faf080'), b'x'+valid):
            with self.subTest(output=output):
                self.assertIsNone(bench.counter_result(output, b'EFI_UPPER_INDEX_BENCH'))


if __name__ == '__main__':
    unittest.main()
