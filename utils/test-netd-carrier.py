#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check that a live netd follows virtio-net carrier transitions."""

import argparse
from pathlib import Path
import time

from importlib.machinery import SourceFileLoader

Guest = SourceFileLoader("netctl_renew", str(Path(__file__).with_name(
    "test-netctl-renew.py"))).load_module().Guest


def wait_for_online(guest, deadline):
    while True:
        try:
            status = guest.command("nettools netctl --json status")
        except RuntimeError as error:
            if "NotFound" not in str(error):
                raise
            status = {}
        if status.get("online4"):
            return status
        if time.monotonic() >= deadline:
            raise RuntimeError("DHCP did not become online: " + repr(status))
        time.sleep(0.1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    guest = Guest(Path(args.build).resolve(), Path(args.output).resolve())
    try:
        wait_for_online(guest, time.monotonic() + 40)
        links = guest.command("nettools netctl --json link list")
        link = next(item["id"] for item in links if item["name"] == "eth0")
        for carrier in (False, True, False, True):
            generation = guest.property("/kernel/network", "Generation")
            guest.control("set_link", {"name": "net0", "up": carrier})
            deadline = time.monotonic() + 8
            while True:
                kernel = guest.property(f"/kernel/network/Links/{link}", "State")
                links = guest.command("nettools netctl --json link list")
                state = next(item for item in links if item["id"] == link)
                prop = guest.property(f"/system/network/Links/{link}", "State")
                if (kernel["carrier"] == carrier and state["carrier"] == carrier
                        and prop["carrier"] == carrier):
                    break
                if time.monotonic() >= deadline:
                    current = guest.property("/kernel/network", "Generation")
                    raise RuntimeError(f"carrier={carrier}: generation={generation}->{current}, "
                                       f"kernel={kernel}, netd={state}, property={prop}")
                time.sleep(0.1)
            print(f"PASS: carrier={carrier}", flush=True)
    finally:
        guest.close()


if __name__ == "__main__":
    main()
