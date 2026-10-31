#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Emit reproducible synthetic trees; no device tree is copied from hardware."""
import argparse
from pathlib import Path
import random


def generate(count, properties, phandles, branches, compatibles):
    names = ["", "soc", "interrupt-controller", "provider", "aliases",
             "chosen", "reserved-memory"]
    names += [f"device@{i * 4096:x}" for i in range(7, count)]
    parents = [-1, 0, 0, 0, 0, 0, 0]
    depths = [0, 1, 1, 1, 1, 1, 1]
    rng = random.Random(8750)
    candidates = []
    for i in range(7, count):
        if i < 7 + branches:
            parent = 1
        elif i < 11 + branches:
            parent = i - 1
        else:
            parent = candidates[rng.randrange(len(candidates))]
        parents.append(parent)
        depths.append(depths[parent] + 1)
        if depths[i] < 6:
            candidates.append(i)
    children = [[] for _ in names]
    props = [[] for _ in names]
    for i in range(1, count):
        children[parents[i]].append(i)
    for i in range(count):
        if i < compatibles:
            props[i].append(f'compatible = "test,shape-{i % 23}", "test,shape";')
        if 2 <= i < phandles + 2:
            key = "linux,phandle" if i == phandles + 1 else "phandle"
            props[i].append(f"{key} = <{i - 1}>;")
        if i >= 7:
            status = "disabled" if i % 17 == 0 else "ok" if i % 19 == 0 else "okay"
            props[i] += [f"reg = <0 {i * 4096} 0 4096>;",
                         f'status = "{status}";']
        if children[i]:
            props[i] += ["#address-cells = <2>;", "#size-cells = <2>;"]
            if i != 0:
                props[i].append("ranges;")
    props[1] += ["interrupt-parent = <1>;"]
    props[2] += ["interrupt-controller;", "#interrupt-cells = <3>;",
                 "#address-cells = <0>;"]
    props[3] += ["#clock-cells = <1>;"]
    props[4] += ['shape = "/soc";']
    props[5] += ['bootargs = "fixture";', 'stdout-path = "shape";']
    props[6] += ["#address-cells = <2>;", "#size-cells = <2>;", "ranges;"]
    props[7] += ["test,flag;", "test,words = <7 0x12345678>;",
                 "interrupts = <0 4 4>;", "clocks = <2 7>;",
                 'clock-names = "core";', 'test,strings = "first", "second";',
                 "test,bytes = [01 02 03 04 05 06 07 08];"]
    used = sum(map(len, props))
    # One repeatable property name per pass keeps the requested property count.
    for j in range(properties - used):
        props[j % count].append(f"test,padding-{j // count} = <{j}>;")
    assert sum(map(len, props)) == properties, (used, properties)
    assert max(depths) == 6
    lines = ["/dts-v1/;", "/ {"]

    def emit(node, level):
        indent = "\t" * level
        if node:
            lines.append(indent + names[node] + " {")
        lines.extend(indent + "\t" + prop for prop in props[node])
        for child in children[node]:
            emit(child, level + 1)
        lines.append(indent + "};")

    emit(0, 0)
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--profile", choices=("small", "medium", "large"),
                        default="small")
    args = parser.parse_args()
    shapes = {"small": (300, 1600, 80, 30, 90),
              "medium": (2655, 12500, 1073, 282, 494),
              "large": (5310, 24511, 2147, 564, 987)}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(generate(*shapes[args.profile]), encoding="ascii")


if __name__ == "__main__":
    main()
