# SPDX-License-Identifier: LGPL-3.0-or-later

import unittest

from vm_console import verify_exit, verify_probe


class VmGuestProofTest(unittest.TestCase):
    image = "p256702077b.exe"
    status = b"Runtime 2 generation 1: EFI_STATUS=0x0000000000000000 valid=1 exit=0\r\n"

    def state(self, *processes, bugcheck=None):
        return {"processes": [{"pid": pid, "name": name} for pid, name in processes],
                "bugcheck": bugcheck or ["0x0"] * 5}

    def test_accepts_fresh_child_under_a_live_winpe_shell(self):
        state = self.state((114, "winpeshl.exe"), (297, self.image.upper()), (46, "cmd.exe"))
        self.assertTrue(verify_probe(state, self.image))

    def test_rejects_the_ordinary_or_a_stale_command(self):
        for processes in (((114, "winpeshl.exe"), (46, "cmd.exe")),
                          ((114, "winpeshl.exe"), (297, "p38231597ce.exe")),
                          ((297, self.image),),
                          ((114, "winpeshl.exe"), (297, self.image), (300, self.image))):
            with self.subTest(processes=processes):
                self.assertFalse(verify_probe(self.state(*processes), self.image))

    def test_rejects_one_pid_claiming_both_winpe_identities(self):
        state = self.state((114, "winpeshl.exe"), (114, self.image))
        self.assertFalse(verify_probe(state, self.image))

    def test_rejects_a_guest_bugcheck_even_if_the_child_exists(self):
        state = self.state((114, "winpeshl.exe"), (297, self.image), bugcheck=["0x1"] + ["0x0"] * 4)
        with self.assertRaisesRegex(RuntimeError, "bugchecked"):
            verify_probe(state, self.image)

    def test_clean_exit_only_completes_after_observed_guest_process(self):
        self.assertTrue(verify_exit(self.status, b"2", True))
        self.assertFalse(verify_exit(b"", b"2", True))
        self.assertFalse(verify_exit(self.status.replace(b"generation 1", b"generation=1"), b"2", True))
        with self.assertRaisesRegex(RuntimeError, "fresh WinPE command"):
            verify_exit(self.status, b"2", False)

    def test_rejects_timeout_or_another_runtime(self):
        for status in (self.status.replace(b"exit=0", b"exit=1"), self.status.replace(b"Runtime 2", b"Runtime 3")):
            with self.subTest(status=status), self.assertRaisesRegex(RuntimeError, "did not return successfully"):
                verify_exit(status, b"2", True)


if __name__ == "__main__":
    unittest.main()
