#!/usr/bin/env python3
"""Fail-closed tests for the public userdata P0 fixture."""

import pathlib
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parent.parent
FIXTURE = ROOT / "utils" / "userdata-rw-fixture.py"


class UserdataFixtureTest(unittest.TestCase):
    def run_fixture(self, command, path):
        return subprocess.run(
            ["python3", str(FIXTURE), command, str(path)],
            check=False,
            capture_output=True,
            text=True,
        )

    def test_valid_fixture(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "fixture.bin"
            self.assertEqual(self.run_fixture("generate", path).returncode, 0)
            self.assertEqual(self.run_fixture("check", path).returncode, 0)

    def test_bad_policy_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "fixture.bin"
            self.assertEqual(self.run_fixture("generate", path).returncode, 0)
            data = bytearray(path.read_bytes())
            data[16] = 1
            path.write_bytes(data)
            self.assertNotEqual(self.run_fixture("check", path).returncode, 0)

    def test_bad_dm_order_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "fixture.bin"
            self.assertEqual(self.run_fixture("generate", path).returncode, 0)
            data = bytearray(path.read_bytes())
            data[80:] = data[80:].replace(b"wrappedkey=1,skip=1",
                                          b"skip=1,wrappedkey=1")
            path.write_bytes(data)
            self.assertNotEqual(self.run_fixture("check", path).returncode, 0)

    def test_bad_context_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "fixture.bin"
            self.assertEqual(self.run_fixture("generate", path).returncode, 0)
            data = bytearray(path.read_bytes())
            data[40] = 1
            path.write_bytes(data)
            self.assertNotEqual(self.run_fixture("check", path).returncode, 0)


if __name__ == "__main__":
    unittest.main()
