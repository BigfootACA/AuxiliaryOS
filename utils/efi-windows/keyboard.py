#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Type ASCII commands through a running Windows guest's real QMP keyboard."""

import argparse
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from efi_input_qmp import EfiInputQmp


PLAIN_KEYS = {
    " ": "spc", "-": "minus", "=": "equal", "[": "bracket_left", "]": "bracket_right",
    "\\": "backslash", ";": "semicolon", "'": "apostrophe", ",": "comma", ".": "dot",
    "/": "slash", "`": "grave_accent", "\n": "ret", "\t": "tab",
}
SHIFTED_KEYS = dict(zip("!@#$%^&*()_+{}|:\"<>?~", "1234567890-=[]\\;',./`"))


def encode(text):
    result = []
    for character in text:
        if character.isascii() and character.isalnum():
            codes = [character.lower()]
            if character.isupper():
                codes.insert(0, "shift")
        elif character in PLAIN_KEYS:
            codes = [PLAIN_KEYS[character]]
        elif character in SHIFTED_KEYS:
            plain = SHIFTED_KEYS[character]
            codes = ["shift", PLAIN_KEYS.get(plain, plain)]
        else:
            raise ValueError(f"unsupported keyboard character U+{ord(character):04X}")
        result.append(codes)
    return result


def send_key(qmp, codes, interval=0.12):
    qmp.command("send-key", {"keys": [{"type": "qcode", "data": code} for code in codes], "hold-time": 50})
    time.sleep(interval)


def type_text(qmp, text, interval=0.12, enter=False):
    chords = encode(text)
    for codes in chords:
        send_key(qmp, codes, interval)
    if enter and not text.endswith("\n"):
        send_key(qmp, ["ret"], interval)


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qmp", required=True, help="Existing VM's QMP Unix socket")
    text_source = parser.add_mutually_exclusive_group(required=True)
    text_source.add_argument("--text", help="ASCII text to type")
    text_source.add_argument("--text-file", type=Path, help="UTF-8 file containing ASCII text to type")
    parser.add_argument("--run-dialog", action="store_true", help="Open Windows Run and select its existing text first")
    parser.add_argument("--enter", action="store_true", help="Press Return after the text")
    parser.add_argument("--interval", type=float, default=0.12, help="Seconds between key chords (0.08 to 2, default 0.12)")
    args = parser.parse_args()
    if not 0.08 <= args.interval <= 2:
        parser.error("interval must be between 0.08 and 2 seconds")
    text = args.text if args.text is not None else args.text_file.read_text(encoding="utf-8")
    if not text or len(text) > 4096:
        parser.error("text must contain between 1 and 4096 characters")
    encode(text)
    qmp = EfiInputQmp(args.qmp)
    try:
        if not qmp.command("query-status")["running"]:
            raise RuntimeError("VM is paused; resume it through its existing debugger before typing")
        if args.run_dialog:
            send_key(qmp, ["meta_l", "r"], args.interval)
            time.sleep(2)
            send_key(qmp, ["ctrl", "a"], args.interval)
        type_text(qmp, text, args.interval, args.enter)
    finally:
        qmp.close()
    print(f"DELIVERED: {len(text)} characters through the real QMP keyboard", flush=True)


if __name__ == "__main__":
    try:
        run()
    except (OSError, RuntimeError, ValueError) as error:
        raise SystemExit(f"FAIL: {error}; existing VM retained")
