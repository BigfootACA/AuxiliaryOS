#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later

"""Exercise the build-time filesystem policy security checks."""

from pathlib import Path
import subprocess
import tempfile
import unittest


class PolicyChecks(unittest.TestCase):
    def check_policy(self, policy, succeeds):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "manifest").write_text('"/file\\tF\\t/source\\t0644\\n"\n')
            (root / "policy").write_text(policy)
            result = subprocess.run(
                ["python3", str(Path(__file__).with_name("check-fs-config.py")),
                 str(root / "policy"), str(root / "manifest")],
                capture_output=True, text=True, check=False)
            self.assertEqual(result.returncode == 0, succeeds,
                             result.stdout + result.stderr)

    def test_safe_default(self):
        self.check_policy("/* 0 0 - - -\n", True)

    def test_missing_policy_path(self):
        self.check_policy("/* 0 0 - - -\n/missing 0 0 - - -\n", False)

    def test_policy_cannot_make_executable_world_writable(self):
        self.check_policy("/file 0 0 0777 - -\n", False)

    def test_unapproved_capabilities(self):
        self.check_policy("/file 0 0 - cap_net_admin -\n", False)

    def test_unapproved_setid(self):
        self.check_policy("/file 0 0 4755 - -\n", False)

    def test_builtin_text_is_in_policy_manifest(self):
        root = Path(__file__).resolve().parent.parent
        result = subprocess.run(
            ["cc", "-E", "-P", "-x", "c", "-DKIFS_MANIFEST",
             "-DOUTDIR=/out", "-DUNITDIR=/units", "-DSRCDIR=/source",
             "-include", str(root / "kernel/fs/kifs/kifs-manifest.h"),
             "/dev/null"], capture_output=True, text=True, check=True)
        self.assertIn('"/etc/passwd"', result.stdout)

    def test_external_image_keeps_builtin_text_fallback(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "manifest").write_text('"/etc/passwd\\tT\\t\\t0444\\n"\n')
            result = subprocess.run(
                ["python3", str(Path(__file__).with_name("build-kifs-userspace.py")),
                 str(root / "manifest"), str(root / "image")],
                capture_output=True, text=True, check=False)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertFalse((root / "image/etc/passwd").exists())


if __name__ == "__main__":
    unittest.main()
