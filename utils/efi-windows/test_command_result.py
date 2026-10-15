# SPDX-License-Identifier: LGPL-3.0-or-later

import unittest

from verify_result import validate_result


class CommandResultTest(unittest.TestCase):
    case = "EFI-TEST-CASE-native-usb"
    version = "10.0.19045.3803"
    invocation = "9f842c31"
    result = (
        b"\r\nMicrosoft Windows [\xb0\xe6\xb1\xbe 10.0.19045.3803]\r\n"
        b"EFI-WINPE-CMD-PASS \r\nEFI-COMMAND-RUN-9f842c31 \r\n"
        b"EFI-TEST-CASE-native-usb\nEFI-OPTICAL-NATIVE-PASS E: \r\n"
        b"EFI-WINPE-COMMAND-END \r\n"
    )

    def test_accepts_native_oem_console_output(self):
        self.assertEqual(
            validate_result(self.result, self.case, self.version, True, self.invocation),
            ["EFI-OPTICAL-NATIVE-PASS E:"],
        )

    def test_rejects_old_invocation_in_existing_result(self):
        with self.assertRaisesRegex(RuntimeError, "invocation|EFI-COMMAND-RUN"):
            validate_result(self.result, self.case, self.version, True, "another-run")

    def test_rejects_wrong_case_and_version(self):
        for case, version in (("another-vm", self.version), (self.case, "10.0.26100.1742")):
            with self.subTest(case=case, version=version), self.assertRaises(RuntimeError):
                validate_result(self.result, case, version, True, self.invocation)

    def test_echoed_markers_do_not_prove_execution(self):
        result = self.result.replace(b"EFI-WINPE-CMD-PASS", b"X:\\>echo EFI-WINPE-CMD-PASS")
        with self.assertRaisesRegex(RuntimeError, "EFI-WINPE-CMD-PASS"):
            validate_result(result, self.case, self.version)

    def test_partial_or_mixed_encoding_completion_is_rejected(self):
        for result in (
            self.result.replace(b"EFI-WINPE-COMMAND-END \r\n", b""),
            self.result.replace(b"EFI-WINPE-COMMAND-END", b"\0EFI-WINPE-COMMAND-END"),
        ):
            with self.subTest(result=result), self.assertRaisesRegex(RuntimeError, "EFI-WINPE-COMMAND-END"):
                validate_result(result, self.case, self.version)

    def test_optical_acceptance_cannot_be_substituted_by_ram_disk(self):
        result = self.result.replace(b"EFI-OPTICAL-NATIVE-PASS E: \r\n", b"")
        self.assertEqual(validate_result(result, self.case, self.version), [])
        with self.assertRaisesRegex(RuntimeError, "optical"):
            validate_result(result, self.case, self.version, True)

    def test_requires_the_fresh_native_smp_result(self):
        result = self.result + b"EFI-WINPE-CPUS-4\r\n"
        self.assertTrue(validate_result(result, self.case, self.version, True, self.invocation, 4))
        for invalid in (self.result, result.replace(b"CPUS-4", b"CPUS-1"), result + b"EFI-WINPE-CPUS-4\r\n"):
            with self.subTest(result=invalid), self.assertRaisesRegex(RuntimeError, "EFI-WINPE-CPUS-4"):
                validate_result(invalid, self.case, self.version, True, self.invocation, 4)


if __name__ == "__main__":
    unittest.main()
