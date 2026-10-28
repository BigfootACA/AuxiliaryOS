#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Find one complete DT root which includes a requested Qualcomm SoC DTSI."""

import glob
import os
import sys


def main():
    if len(sys.argv) != 3:
        return 2
    soc, reference = sys.argv[1:]
    root = os.path.join(reference, "arch/arm64/boot/dts/qcom")
    graph = {}
    for path in glob.glob(os.path.join(root, "*.dts*")):
        try:
            with open(path, encoding="utf-8") as source:
                text = source.read()
        except OSError:
            continue
        graph[os.path.basename(path)] = [
            os.path.basename(line.split('"')[1])
            for line in text.splitlines()
            if "#include" in line and '"' in line
        ]

    def reaches(name, seen):
        if name == soc + ".dtsi":
            return True
        if name in seen:
            return False
        seen.add(name)
        return any(reaches(child, seen) for child in graph.get(name, ()))

    for path in sorted(glob.glob(os.path.join(root, "*.dts"))):
        name = os.path.basename(path)
        if reaches(name, set()):
            print("qcom/" + name)
            return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
