#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Build the network sandbox packages into a ramdisk for one test run.

Three packages carry the same probe: one that asks for the network and gets
the grant, one whose manifest does not ask, and one that asks and gets no
grant. They are signed with a key made for this run, whose public half goes
into the ramdisk with the certificate the guest has to trust.
"""

import argparse
import json
import pathlib
import stat
import subprocess
import sys
import zipfile

HERE = pathlib.Path(__file__).resolve().parent
UTILS = HERE.parents[2] / "utils"
sys.path.insert(0, str(UTILS))
import auxinstall_image_cpio as cpio  # noqa: E402

KEY_ID = "net-sandbox"
NETWORK = {"permissions": {"uses": ["aux.permission.network"]}}
PACKAGES = {
    "net-sandbox": NETWORK,
    "net-sandbox-noperm": {},
    "net-sandbox-nogrant": NETWORK,
}
ACTIVITY = """<?xml version="1.0" encoding="UTF-8" ?>
<SimpleInitActivity compatible="2">
	<Name>%s.main</Name>
	<Title>Network sandbox probe</Title>
	<ShowApp>true</ShowApp>
	<LayoutFile>/layout/main.xml</LayoutFile>
</SimpleInitActivity>
"""
LAYOUT = """<?xml version="1.0" encoding="UTF-8" ?>
<SimpleInitGUI compatible="2">
	<Code id="probe" src="/src/probe.lua" autorun="true"/>
	<Label id="state" attr:x="8" attr:y="8" attr:text="probe"/>
</SimpleInitGUI>
"""
DESKTOP = """[Desktop Entry]
Type=Application
Name=Network sandbox probe
Exec=/bin/pkgd pkg launch %s %s.main
"""


def manifest(package, extra):
    return json.dumps({
        "schema": 1,
        "id": package,
        "version": {"name": "1", "code": 1},
        "minimumFramework": 1,
        "label": {"default": "Network sandbox probe"},
        "desktopEntry": "/%s.desktop" % package,
        "runtime": {"kind": "script", "engine": "lua"},
        "instances": {"supportsMultiple": False},
        "activities": [{
            "id": package + ".main",
            "exported": True,
            "entry": {"view": "/apps/main.xml"},
        }],
        **extra,
    }, indent="\t")


def build(path, package, extra):
    files = (
        (package + ".desktop", DESKTOP % (package, package)),
        ("manifest.json", manifest(package, extra)),
        ("apps/", ""),
        ("apps/main.xml", ACTIVITY % package),
        ("layout/", ""),
        ("layout/main.xml", LAYOUT),
        ("src/", ""),
        ("src/probe.lua", (HERE / "probe.lua").read_text()),
    )
    with zipfile.ZipFile(path, "w") as archive:
        for name, text in files:
            directory = name.endswith("/")
            entry = zipfile.ZipInfo(name)
            entry.create_system = 3
            entry.external_attr = (stat.S_IFDIR | 0o755 if directory else stat.S_IFREG | 0o644) << 16
            entry.compress_type = zipfile.ZIP_STORED if directory else zipfile.ZIP_DEFLATED
            archive.writestr(entry, text)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=pathlib.Path, required=True, help="a directory of this run")
    parser.add_argument("--trust", type=pathlib.Path, required=True, help="the certificate to trust")
    parser.add_argument("--output", type=pathlib.Path, required=True, help="the ramdisk to write")
    args = parser.parse_args()
    key = args.work / "signer.key"
    subprocess.run(["openssl", "genpkey", "-algorithm", "EC", "-pkeyopt",
                    "ec_paramgen_curve:P-256", "-out", str(key)], check=True)
    files = {"trust.pem": args.trust.read_bytes()}
    for package, extra in PACKAGES.items():
        path = args.work / (package + ".zip")
        build(path, package, extra)
        public = subprocess.run([sys.executable, str(UTILS / "sign-package.py"), str(path), str(key), KEY_ID],
                                check=True, capture_output=True, text=True).stdout
        files["key.json"] = json.dumps(public).encode()
        files[path.name] = path.read_bytes()
    image = cpio.entry(b"net-sandbox", stat.S_IFDIR | 0o755)
    for name, data in files.items():
        image += cpio.entry(b"net-sandbox/" + name.encode(), stat.S_IFREG | 0o444, data)
    args.output.write_bytes(image + cpio.entry(b"TRAILER!!!"))


if __name__ == "__main__":
    main()
