#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Inject real UART bytes at native EFI console and SerialIo checkpoints."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
import socket
import sys
import time
from efi_input_qmp import EfiInputQmp


def popup_checkpoint(gate, payload=None, draw=None, inject=None):
    return {
        "gate": gate,
        "payload": payload,
        "draw": draw,
        "inject": gate if inject is None else inject,
    }


def normalize_checkpoints(items):
    result = []
    for item in items:
        if isinstance(item, dict):
            result.append(item)
        else:
            gate, payload = item
            result.append(popup_checkpoint(gate, payload=payload))
    return result


def render_screen(data):
    text = data.decode("utf-8", errors="replace")
    rows = [[" "] * 80 for _ in range(25)]
    row = 0
    col = 0

    def scroll():
        rows.pop(0)
        rows.append([" "] * 80)

    i = 0
    while i < len(text):
        character = text[i]
        if character == "\x1b":
            if i + 1 < len(text) and text[i + 1] == "[":
                end = i + 2
                while end < len(text) and not ("@" <= text[end] <= "~"):
                    end += 1
                if end >= len(text):
                    break
                params = text[i + 2:end]
                final = text[end]
                i = end + 1
                if final in "Hf":
                    numbers = [int(part) if part.isdigit() else 0 for part in params.split(";")]
                    row = max(0, min(24, (numbers[0] or 1) - 1))
                    col = max(0, min(79, ((numbers[1] if len(numbers) > 1 else 0) or 1) - 1))
                elif final == "J" and params == "2":
                    rows = [[" "] * 80 for _ in range(25)]
                elif final == "K":
                    start = 0 if params == "2" else col
                    for position in range(start, 80):
                        rows[row][position] = " "
                elif final == "A":
                    row = max(0, row - (int(params) if params.isdigit() and int(params) else 1))
                elif final == "B":
                    row = min(24, row + (int(params) if params.isdigit() and int(params) else 1))
                elif final == "C":
                    col = min(79, col + (int(params) if params.isdigit() and int(params) else 1))
                elif final == "D":
                    col = max(0, col - (int(params) if params.isdigit() and int(params) else 1))
                continue
            i += 1
            continue
        i += 1
        if character == "\r":
            col = 0
        elif character == "\n":
            if row < 24:
                row += 1
            else:
                scroll()
        elif character == "\b":
            col = max(0, col - 1)
        elif ord(character) >= 32:
            rows[row][col] = character
            col += 1
            if col >= 80:
                col = 0
                if row < 24:
                    row += 1
                else:
                    scroll()
    return ["".join(line) for line in rows]


def verify_bottom_popup(accumulated):
    gate = b"EFI HII popup bottom ready"
    start = accumulated.find(gate)
    if start < 0:
        raise RuntimeError("missing bottom-row popup gate")
    start = accumulated.find(b"\n", start)
    if start < 0:
        raise RuntimeError("incomplete bottom-row popup gate")
    start += 1
    end = accumulated.find(b"EFI HII popup bottom passed", start)
    if end < 0:
        raise RuntimeError("missing bottom-row popup completion")
    segment = accumulated[start:end]
    rows = render_screen(segment)
    option_rows = [line for line in rows if "\u25ba" in line]
    if len(option_rows) != 1:
        raise RuntimeError(f"bottom-row popup option line occupies {len(option_rows)} rows, expected 1")
    markers = [b"[\xe2\x96\xbaYes]", b"[\xe2\x96\xbaCancel]", b"[\xe2\x96\xbaNo]"]
    positions = []
    for marker in markers:
        position = segment.find(marker)
        if position < 0:
            raise RuntimeError(f"bottom-row popup missing highlight marker {marker!r}")
        positions.append(position)
    if positions != sorted(positions):
        raise RuntimeError(f"bottom-row popup highlight order is {positions}")
    return len(option_rows)


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--socket", required=True)
    parser.add_argument("--log", required=True)
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--qmp", required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--display-only", action="store_true")
    mode.add_argument("--input-only", action="store_true")
    mode.add_argument("--form-browser-only", action="store_true")
    mode.add_argument("--hii-popup-only", action="store_true")
    args = parser.parse_args()
    uart_checkpoints = (
        (b"EFI console input ready", b"a"),
        (b"EFI console first key received", b"\x1b[A\t\xc3\xa9\r"),
        (b"EFI console notify ready", b"b"),
        (b"EFI console reset ready", b"z"),
        (b"EFI console service probe passed", b""),
        (b"EFI serial input ready", b"\x00\x0d\x0a\xc3\xa9"),
        (b"EFI serial partial ready", b"xy"),
        (b"EFI serial reset ready", b"z"),
        (b"EFI serial service probe passed", b""),
    )
    input_checkpoints = (
        (b"EFI keyboard input ready", None),
        (b"EFI keyboard notify ready", None),
        (b"EFI keyboard modifier input ready", None),
        (b"EFI keyboard layout ready", None),
        (b"EFI keyboard layout switched", None),
        (b"EFI relative input ready", None),
        (b"EFI absolute input ready", None),
        (b"EFI standard keyboard input ready", None),
        (b"EFI physical input service probe passed", b""),
    )
    display_checkpoints = (
        (b"EFI GOP scanout ready", None),
        (b"EFI GOP framebuffer service probe passed", b""),
    )
    form_browser_checkpoints = (
        (b"EFI FormBrowser2 edit ready", None),
        (b"EFI FormBrowser2 defaults ready", None),
        (b"EFI FormBrowser2 cancel ready", None),
    )
    hii_popup_checkpoints = (
        popup_checkpoint(b"EFI HII popup OK ready", draw=b"Popup Message"),
        popup_checkpoint(b"EFI HII popup cancel ready", draw=b"Popup Message"),
        popup_checkpoint(b"EFI HII popup yes ready", draw=b"Popup Message"),
        popup_checkpoint(b"EFI HII popup yes-no-cancel ready", draw=b"Popup Message"),
        popup_checkpoint(b"EFI HII popup esc ready", draw=b"Popup Message"),
        popup_checkpoint(b"EFI HII popup esc no-cancel ready", draw=b"Popup Message"),
        popup_checkpoint(b"EFI HII popup o ready", draw=b"Popup Message"),
        popup_checkpoint(b"EFI HII popup stale ready"),
        popup_checkpoint(b"EFI HII popup stale arrived", draw=b"Stale Message"),
        popup_checkpoint(b"EFI HII popup stale passed", payload=b""),
        popup_checkpoint(b"EFI HII popup nav ready", draw=b"Navigate Message"),
        popup_checkpoint(b"EFI HII popup nav done", payload=b""),
        popup_checkpoint(b"EFI HII popup bottom ready", draw=b"Bottom Message"),
        popup_checkpoint(b"EFI HII popup bottom passed", payload=b""),
        popup_checkpoint(b"EFI HII popup null ready", payload=b""),
        popup_checkpoint(b"EFI HII popup null passed", payload=b""),
        popup_checkpoint(b"EFI HII popup changing form ready"),
        popup_checkpoint(b"EFI HII popup changing ready", draw=b"Popup Message"),
        popup_checkpoint(b"EFI HII popup changing closed"),
    )
    if args.hii_popup_only:
        checkpoints = normalize_checkpoints(hii_popup_checkpoints)
    elif args.form_browser_only:
        checkpoints = normalize_checkpoints(form_browser_checkpoints)
    elif args.display_only:
        checkpoints = normalize_checkpoints(display_checkpoints)
    elif args.input_only:
        checkpoints = normalize_checkpoints(input_checkpoints)
    else:
        checkpoints = normalize_checkpoints(
            uart_checkpoints + input_checkpoints + display_checkpoints + form_browser_checkpoints
        )
    deadline = time.monotonic() + (600 if args.hii_popup_only else 170)
    connection = None
    log = None
    accumulated = b""
    checkpoint = 0
    checkpoint_cursor = 0
    quick_deadline = None
    qmp = EfiInputQmp(args.qmp)
    commands = ThreadPoolExecutor(max_workers=1)
    pending_input = None
    try:
        while time.monotonic() < deadline:
            if connection is None:
                candidate = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                candidate.settimeout(0.01)
                try:
                    candidate.connect(args.socket)
                except (FileNotFoundError, ConnectionRefusedError):
                    candidate.close()
                else:
                    connection = candidate
            if connection is not None:
                while True:
                    try:
                        received = connection.recv(65536)
                    except socket.timeout:
                        break
                    if not received:
                        break
            if log is None:
                try:
                    log = open(args.log, "rb", buffering=0)
                except FileNotFoundError:
                    pass
            if log is not None:
                accumulated += log.read(65536)
            failed = b"EFI console service probe failed" in accumulated or b"EFI serial probe failed" in accumulated
            failed |= b"EFI physical input probe failed" in accumulated
            failed |= b"EFI GOP probe failed" in accumulated
            if failed or b"PANIC:" in accumulated:
                raise RuntimeError("the VM reported a console failure or kernel panic")
            while checkpoint < len(checkpoints):
                entry = checkpoints[checkpoint]
                gate = entry["gate"]
                if "gate_end" not in entry:
                    position = accumulated.find(gate, checkpoint_cursor)
                    if position < 0:
                        break
                    entry["gate_end"] = position + len(gate)
                    if gate == b"EFI HII popup null ready":
                        quick_deadline = time.monotonic() + 5
                draw = entry["draw"]
                if draw is not None:
                    position = accumulated.find(draw, entry["gate_end"])
                    if position < 0:
                        break
                    entry["draw_end"] = position + len(draw)
                payload = entry["payload"]
                if payload is None:
                    if pending_input is None:
                        pending_input = commands.submit(qmp.inject, entry["inject"])
                    if not pending_input.done():
                        break
                    pending_input.result()
                    pending_input = None
                elif payload:
                    if connection is None:
                        break
                    connection.sendall(payload)
                source = "acknowledged QMP input" if payload is None else f"{len(payload)} UART bytes"
                print(f"PASS: {gate.decode()} ({source})", flush=True)
                checkpoint_cursor = max(entry["gate_end"], entry.get("draw_end", entry["gate_end"]))
                checkpoint += 1
                if gate != b"EFI HII popup null ready":
                    quick_deadline = None
            if quick_deadline is not None and time.monotonic() >= quick_deadline:
                raise RuntimeError("NULL selection popup waited for keyboard input")
            if checkpoint == len(checkpoints):
                if not (args.display_only or args.input_only or args.form_browser_only or args.hii_popup_only) and accumulated.count(b"EFI serial raw output\r\n") != 1:
                    raise RuntimeError("physical SerialIo output did not preserve a single raw CR/LF pair")
                if args.hii_popup_only:
                    rows = verify_bottom_popup(accumulated)
                    print(f"PASS: EFI HII popup bottom ANSI option rows={rows} highlight=Yes,Cancel,No", flush=True)
                return 0
            try:
                os.kill(args.pid, 0)
            except ProcessLookupError:
                # Consume the VM's final log write before declaring a missing gate.
                if log is not None:
                    final = log.read(65536)
                    if final:
                        accumulated += final
                        continue
                raise RuntimeError(f"VM exited before {checkpoints[checkpoint]['gate'].decode()}")
            time.sleep(0.01)
        raise RuntimeError(f"timed out waiting for {checkpoints[checkpoint]['gate'].decode()}")
    finally:
        commands.shutdown(wait=True, cancel_futures=True)
        qmp.close()
        if connection is not None:
            connection.close()
        if log is not None:
            log.close()


if __name__ == "__main__":
    try:
        sys.exit(run())
    except (OSError, RuntimeError) as error:
        print(f"FAIL: EFI UART input: {error}", file=sys.stderr)
        sys.exit(1)
