#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Regenerate time zone data fixtures; the signing key stays temporary."""
import json
import pathlib
import stat
import struct
import subprocess
import tempfile
import zipfile


ROOT = pathlib.Path(__file__).resolve().parents[2]
FIXTURES = ROOT / "tests" / "extpkg" / "fixtures"
DATA = ROOT / "tests" / "tzdata" / "Test"


def tzif(offset, transitions=(), dst=False, tail=None, indices=None, names=None):
    names = names or "TST\0TSTDST\0".encode("ascii")
    types = [(offset, int(dst), 0)]
    if transitions:
        types.append((offset + 3600, 1, 4))
    header = struct.pack(">4s c 15x 6I", b"TZif", b"2", 0, 0, 0,
                         len(transitions), len(types), len(names))
    info = b"".join(struct.pack(">iBB", value, isdst, index)
                    for value, isdst, index in types)
    indices = bytes(indices or ((i + 1) % len(types) for i in range(len(transitions))))
    first = struct.pack(">%di" % len(transitions), *transitions) + indices
    second = struct.pack(">%dq" % len(transitions), *transitions) + indices
    if tail is None:
        if transitions:
            tail = b"\nTST-1TSTDST-2,M3.2.0,M11.1.0\n"
        else:
            tail = b"\nTST-%d\n" % (offset // 3600)
    return header + first + info + names + header + second + info + names + tail


def zip_entry(name, data=None, mode=0o644):
    entry = zipfile.ZipInfo(name)
    entry.create_system = 3
    entry.external_attr = ((stat.S_IFDIR if data is None else stat.S_IFREG) | mode) << 16
    return entry, data


def package(path, version, data):
    manifest = {
        "schema": 1,
        "id": "tzdata-selftest",
        "version": {"name": str(version), "code": version},
        "minimumFramework": 1,
        "label": {"default": "Time zone data"},
        "tzdata": {"entry": "/zoneinfo"},
    }
    with zipfile.ZipFile(path, "w") as target:
        for entry, content in (zip_entry("manifest.json", json.dumps(manifest).encode()),
                               zip_entry("zoneinfo/", mode=0o755),
                               zip_entry("zoneinfo/Test/", mode=0o755),
                               zip_entry("zoneinfo/Test/Zone", data)):
            target.writestr(entry, content or b"")


def main():
    DATA.mkdir(parents=True, exist_ok=True)
    zone = tzif(3600)
    (DATA / "Zone").write_bytes(zone)
    (DATA / "Zone2").write_bytes(tzif(7200))
    (DATA / "Transitions").write_bytes(tzif(3600, (1700000000, 1800000000)))
    (DATA / "DstNoTransitions").write_bytes(tzif(
        3600, tail=b"\nTST-1TSTDST-2,M3.2.0,M11.1.0\n"))
    (DATA / "NoFooter").write_bytes(tzif(3600, tail=b""))
    (DATA / "BadTail").write_bytes(tzif(3600, tail=b"\nBROKEN\n"))
    (DATA / "BadIndex").write_bytes(tzif(3600, (1700000000, 1800000000),
                                         indices=(2, 0)))
    (DATA / "BadAbbrev").write_bytes(tzif(3600, names=b"X" * 11))
    bad_counts = bytearray(zone)
    struct.pack_into(">I", bad_counts, 32, 0xffffffff)
    (DATA / "BadCounts").write_bytes(bad_counts)
    with tempfile.TemporaryDirectory(prefix="tzdata-", dir=FIXTURES.parent) as scratch:
        key = pathlib.Path(scratch) / "key.pem"
        subprocess.run(["openssl", "genpkey", "-algorithm", "EC", "-pkeyopt",
                        "ec_paramgen_curve:P-256", "-out", str(key)], check=True)
        public = subprocess.check_output(["openssl", "pkey", "-in", str(key), "-pubout"])
        (FIXTURES / "tzdata.pem").write_bytes(public)
        for version, offset in ((1, 3600), (2, 7200)):
            archive = FIXTURES / ("tzdata-v%d.zip" % version)
            package(archive, version, tzif(offset))
            subprocess.run(["python3", str(ROOT / "utils" / "sign-package.py"),
                            str(archive), str(key), "tzdata"], check=True,
                           stdout=subprocess.DEVNULL)
        source = FIXTURES / "tzdata-v1.zip"
        with zipfile.ZipFile(source) as original:
            entries = [(entry, original.read(entry)) for entry in original.infolist()]
            comment = original.comment
        with zipfile.ZipFile(FIXTURES / "tzdata-tampered.zip", "w") as target:
            for entry, data in entries:
                if entry.filename == "zoneinfo/Test/Zone":
                    data = bytes((data[0] ^ 1,)) + data[1:]
                target.writestr(entry, data)
            target.comment = comment


if __name__ == "__main__":
    main()
