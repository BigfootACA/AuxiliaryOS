#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check downstream display resources in compiled DTBs without hardware."""

import pathlib
import struct
import sys


def cells(data):
    if len(data) % 4:
        raise ValueError("unaligned cells")
    return struct.unpack(">" + "I" * (len(data) // 4), data)


def string(data):
    return data.rstrip(b"\0").decode()


def tree(path):
    data = pathlib.Path(path).read_bytes()
    magic, total, pos, strings = struct.unpack_from(">4I", data)
    if magic != 0xD00DFEED or total > len(data):
        raise ValueError("bad DTB header")
    nodes, stack = {}, []
    while pos < total:
        token, = struct.unpack_from(">I", data, pos)
        pos += 4
        if token == 1:
            end = data.index(0, pos)
            name = data[pos:end].decode()
            stack.append(name)
            nodes["/".join(stack) or "/"] = {}
            pos = (end + 4) & ~3
        elif token == 2:
            stack.pop()
        elif token == 3:
            length, offset = struct.unpack_from(">2I", data, pos)
            pos += 8
            start = strings + offset
            name = data[start:data.index(0, start)].decode()
            nodes["/".join(stack) or "/"][name] = data[pos:pos + length]
            pos = (pos + length + 3) & ~3
        elif token == 9:
            return nodes
        elif token != 4:
            raise ValueError("bad DTB token")
    raise ValueError("unterminated DTB")


def enabled(nodes, path):
    while path:
        if nodes.get(path, {}).get("status", b"okay\0") not in (b"okay\0", b"ok\0"):
            return False
        path = path.rpartition("/")[0]
    return True


def commands(blob):
    count = 0
    while blob:
        if len(blob) < 7 or blob[1] > 1 or blob[2] > 3:
            raise ValueError("bad DSI command header")
        size = int.from_bytes(blob[5:7], "big")
        if size > len(blob) - 7:
            raise ValueError("truncated DSI command")
        blob = blob[7 + size:]
        count += 1
    return count


def check(path):
    nodes = tree(path)
    refs = {cells(p["phandle"])[0]: n for n, p in nodes.items() if "phandle" in p}
    panels = set()
    for name, props in nodes.items():
        if b"qcom,dsi-display" not in props.get("compatible", b"").split(b"\0"):
            continue
        if not enabled(nodes, name):
            continue
        for key in ("qcom,dsi-panel", "qcom,dsi-default-panel"):
            if key in props:
                panels.add(refs[cells(props[key])[0]])
    checked = 0
    for panel in sorted(panels):
        props = nodes[panel]
        kind = string(props.get("qcom,mdss-dsi-bl-pmic-control-type", b""))
        if kind not in ("bl_ctrl_dcs", "bl_ctrl_wled"):
            continue
        low = cells(props.get("qcom,mdss-dsi-bl-min-level", bytes(4)))[0]
        high = cells(props.get("qcom,mdss-dsi-bl-max-level", struct.pack(">I", 4095)))[0]
        if not 0 <= low <= high <= 65535 or not high:
            raise ValueError(f"{panel}: invalid brightness range")
        timings = [(n, p) for n, p in nodes.items() if n.startswith(panel + "/qcom,mdss-dsi-display-timings/")]
        if not timings:
            raise ValueError(f"{panel}: no timings")
        for name, timing in timings:
            if "qcom,mdss-dsi-panel-width" not in timing:
                continue
            counts = [commands(timing.get(f"qcom,mdss-dsi-{state}-command", b"")) for state in ("on", "off", "post-panel-on")]
            if not counts[0] or not counts[1]:
                raise ValueError(f"{name}: missing on/off sequence")
            width = cells(timing["qcom,mdss-dsi-panel-width"])[0]
            height = cells(timing["qcom,mdss-dsi-panel-height"])[0]
            print(f"  {panel.rsplit('/', 1)[1]}: {width}x{height} {kind} {low}..{high}, commands {counts}")
            checked += 1
    for name, props in nodes.items():
        if props.get("compatible") != b"qcom,qpnp-wled\0" or not enabled(nodes, name):
            continue
        reg = cells(props["reg"])
        if len(reg) != 4 or reg[1] < 0x100 or reg[3] < 0x100:
            raise ValueError(f"{name}: invalid WLED resources")
        strings = props["qcom,led-strings-list"]
        if not 1 <= len(strings) <= 4 or len(set(strings)) != len(strings) or max(strings) >= 4:
            raise ValueError(f"{name}: invalid WLED strings")
        print(f"  WLED4: ctrl={reg[0]:#x}, sink={reg[2]:#x}, strings={list(strings)}")
    if not checked:
        raise ValueError("no supported downstream panels")
    print(f"{path}: {checked} panel timing resources checked; hardware unverified")


if __name__ == "__main__":
    for argument in sys.argv[1:]:
        check(argument)
