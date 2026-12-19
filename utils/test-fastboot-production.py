#!/usr/bin/env python3
"""Exercise the real installer service without fastboot selftest roles."""

import argparse
import importlib.util
import os
from pathlib import Path

from test_wait import Wait


spec = importlib.util.spec_from_file_location(
    "desktop", Path(__file__).with_name("test-confd-desktop.py"))
desktop = importlib.util.module_from_spec(spec)
spec.loader.exec_module(desktop)


def boot(build, output, install):
    output.mkdir(parents=True)
    cmdline = "loglevel=6 bootlogo=0"
    if install:
        cmdline += " install_mode=fastboot"
    guest = desktop.Desktop.__new__(desktop.Desktop)
    try:
        guest.__init__(build, output, cmdline=cmdline,
                       qemu_args=("-nic", "none"), memory=512, smp=1)
        if install:
            status = guest.command("esysctl status fastboot-installd")
            assert "running" in status, status
            logs = guest.command("logctl -j -u fastboot-installd")
            assert '"message":"fastboot-installd: bridge claimed"' in logs, logs
            print("PASS production fastboot-installd service claimed the bridge",
                  flush=True)
        else:
            for _ in Wait("fastboot-installd did not stop successfully", 30).poll(
                    guest.wait_diagnostics):
                status = guest.command("esysctl status fastboot-installd")
                if "stopped (success)" in status:
                    break
            status = guest.command("esysctl status fastboot-installd")
            assert "stopped (success)" in status, status
            logs = guest.command("logctl -j -u fastboot-installd")
            assert '"message":"fastboot-installd: bridge claimed"' not in logs, logs
            print("PASS non-install boot exits fastboot-installd successfully",
                  flush=True)
    finally:
        guest.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path,
                        default=Path(os.environ.get("O", "build-codex")))
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--install-only", action="store_true")
    args = parser.parse_args()
    build = args.build.resolve()
    boot(build, args.work / "install", True)
    if not args.install_only:
        boot(build, args.work / "normal", False)


if __name__ == "__main__":
    main()
