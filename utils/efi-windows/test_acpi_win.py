# SPDX-License-Identifier: LGPL-3.0-or-later
"""Negative corpus for the Windows ACPI proof boundary."""

import struct
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

from acpi_graph import AcpiError, parse_windows_proof, write_windows_proof


def acpi_table(signature):
    data = bytearray(signature.encode() + b"\0\0\0\0\2\0")
    data.extend(b"AUXOS ")
    data.extend(b"AUXOS   ")
    data.extend(struct.pack("<I", 1))
    data.extend(b"AUX ")
    data.extend(struct.pack("<I", 1))
    struct.pack_into("<I", data, 4, len(data))
    data[9] = (-sum(data)) & 0xFF
    return bytes(data)


class AcpiWinTest(unittest.TestCase):
    case = "EFI-TEST-CASE-proof"
    token = "0123456789abcdef0123456789abcdef"

    def test_round_trip_proof(self):
        table = acpi_table("DSDT")
        raw = write_windows_proof(self.case, self.token, [b"DSDT", b"DSDT"], {"DSDT": table})
        proof = parse_windows_proof(raw, self.case, self.token)
        self.assertEqual(proof.enum_ids, (b"DSDT", b"DSDT"))
        self.assertEqual(proof.records_for("DSDT"), [table])

    def test_wrong_invocation_cannot_reuse_success(self):
        raw = write_windows_proof(self.case, self.token, [], {"DSDT": acpi_table("DSDT")})
        with self.assertRaisesRegex(AcpiError, "invocation"):
            parse_windows_proof(raw, self.case, "f" * 32)

    def test_bad_record_checksum_is_rejected(self):
        raw = bytearray(write_windows_proof(self.case, self.token, [], {"DSDT": acpi_table("DSDT")}))
        raw[-1] ^= 1
        with self.assertRaises(AcpiError):
            parse_windows_proof(bytes(raw), self.case, self.token)

    def test_record_order_and_case_are_strict(self):
        dsd = acpi_table("DSDT")
        facp = acpi_table("FACP")
        raw = write_windows_proof(self.case, self.token, [], {"DSDT": dsd, "FACP": facp})
        self.assertEqual([name for name, _ in parse_windows_proof(raw).records], ["DSDT", "FACP"])
        with self.assertRaises(AcpiError):
            parse_windows_proof(raw.replace(self.case.encode(), b"wrong-case"), self.case)

    def test_case_binding_is_fresh_and_single_use(self):
        path = Path(__file__).with_name("command-console.py")
        spec = importlib.util.spec_from_file_location("command_console_case_binding", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            (directory / "acpi-case.json").write_text(
                '{"schema_version": 1, "case": "EFI-TEST-CASE-proof"}', encoding="utf-8")
            module.bind_acpi_case(directory, self.token)
            self.assertEqual(json.loads((directory / "acpi-case.json").read_text())["invocation"], self.token)
            with self.assertRaisesRegex(RuntimeError, "another invocation"):
                module.bind_acpi_case(directory, "f" * 32)


if __name__ == "__main__":
    unittest.main()
