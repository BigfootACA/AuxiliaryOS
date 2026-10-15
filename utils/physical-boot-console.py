#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run serial boot commands through a PTY and verify received boot markers."""

import argparse
import codecs
import datetime
import errno
import json
import math
import os
from pathlib import Path
import pty
import re
import selectors
import signal
import subprocess
import sys
import time
import tty


class ConsoleCleaner:
    """Discard terminal escapes even when a read splits an escape sequence."""

    def __init__(self):
        self.decoder = codecs.getincrementaldecoder("utf-8")("replace")
        self.state = "text"

    def feed(self, data, final=False):
        result = []
        for char in self.decoder.decode(data, final=final):
            if self.state == "escape":
                if char == "[":
                    self.state = "csi"
                elif char in "]PX^_":
                    self.state = "string"
                else:
                    self.state = "text"
                continue
            if self.state == "csi":
                if "@" <= char <= "~":
                    self.state = "text"
                continue
            if self.state == "string":
                if char == "\x07":
                    self.state = "text"
                elif char == "\x1b":
                    self.state = "string-escape"
                continue
            if self.state == "string-escape":
                self.state = "text" if char == "\\" else "string"
                continue
            if char == "\x1b":
                self.state = "escape"
            elif char in "\n\t" or (char >= " " and char != "\x7f"):
                result.append(char)
        return "".join(result)


def output_without_echoes(text, commands, prompts):
    output = []
    for line in text.splitlines(keepends=True):
        stripped = line.rstrip("\n").strip()
        echoed = False
        for command in commands:
            command = command.strip()
            if not command or not stripped.endswith(command):
                continue
            prefix = stripped[:len(stripped) - len(command)]
            if not prefix or any(
                (match := pattern.search(prefix)) and match.end() == len(prefix)
                for pattern in prompts
            ):
                echoed = True
                break
        if not echoed:
            output.append(line)
    return "".join(output)


def positive_seconds(value):
    number = float(value)
    if not math.isfinite(number) or number <= 0:
        raise argparse.ArgumentTypeError("must be a finite positive number")
    return number


def nonnegative_seconds(value):
    number = float(value)
    if not math.isfinite(number) or number < 0:
        raise argparse.ArgumentTypeError("must be a finite nonnegative number")
    return number


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True, help="Serial multiplexer host")
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--log-dir", type=Path, required=True,
                        help="Directory for console.raw, console.log and outcome.json")
    parser.add_argument("--command", action="append", default=[],
                        help="Preparation command; wait for a new prompt after each")
    parser.add_argument("--boot-command", required=True,
                        help="Final command; observe boot markers instead of a prompt")
    parser.add_argument("--prompt", action="append", required=True,
                        help="Prompt regex, repeat for alternative firmware prompts")
    parser.add_argument("--require", action="append", required=True,
                        help="Required boot-output regex; prefer complete output lines")
    parser.add_argument("--fatal", action="append", required=True,
                        help="Fatal console-output regex, checked in every phase")
    parser.add_argument("--boot-fatal", action="append", default=[],
                        help="Fatal regex checked only after the boot command is fully sent")
    parser.add_argument("--timeout", type=positive_seconds, default=180,
                        help="Total command and boot deadline in seconds (default: 180)")
    parser.add_argument("--settle-seconds", type=nonnegative_seconds, default=1,
                        help="Observe after all required output appears (default: 1)")
    parser.add_argument("--send-chunk-bytes", type=int, default=0,
                        help="Paced write size; 0 keeps unpaced sending (default: 0)")
    parser.add_argument("--send-interval", type=nonnegative_seconds, default=0.02,
                        help="Seconds between paced writes, including final CR (default: 0.02)")
    parser.add_argument("--wake", action="store_true",
                        help="Request a prompt with an empty line if none arrives")
    args = parser.parse_args()
    if not args.host or "\x00" in args.host:
        parser.error("host must not be empty or contain NUL")
    if not 1 <= args.port <= 65535:
        parser.error("port must be between 1 and 65535")
    for command in [*args.command, args.boot_command]:
        if not command.strip() or any(char in command for char in "\r\n\x00"):
            parser.error("commands must be nonempty single lines without NUL")
    if args.settle_seconds >= args.timeout:
        parser.error("settle-seconds must be shorter than timeout")
    if args.send_chunk_bytes < 0:
        parser.error("send-chunk-bytes must be nonnegative")
    for name in ("prompt", "require", "fatal", "boot_fatal"):
        compiled = []
        for expression in getattr(args, name):
            try:
                pattern = re.compile(expression, re.MULTILINE)
            except re.error as error:
                parser.error(f"invalid {name} regex: {error}")
            if pattern.search(""):
                parser.error(f"{name} regex must not match empty output")
            compiled.append(pattern)
        setattr(args, name + "_patterns", compiled)
    return args


def utc_now():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def interrupted(number, _frame):
    raise KeyboardInterrupt(f"received {signal.Signals(number).name}")


def stop_transport(process):
    if process is None:
        return
    # Kill only the local transport group, including a surviving ncat child.
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        pass
    try:
        process.wait(timeout=2)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait(timeout=2)


def run(args):
    args.log_dir.mkdir(parents=True, exist_ok=True)
    paths = {name: args.log_dir / filename for name, filename in (
        ("raw", "console.raw"), ("clean", "console.log"),
        ("outcome", "outcome.json"),
    )}
    if any(path.exists() for path in paths.values()):
        raise RuntimeError("log files already exist; choose a fresh log directory")
    started = time.monotonic()
    deadline = started + args.timeout
    transport = ["bash", "-c", 'stty raw -echo; ncat -- "$1" "$2"',
                 "physical-console", args.host, str(args.port)]
    outcome = {
        "status": "fail", "reason": "runner did not finish",
        "started_at": utc_now(), "host": args.host, "port": args.port,
        "transport": transport, "commands": args.command,
        "boot_command": args.boot_command, "commands_sent": [],
        "required_patterns": args.require, "fatal_patterns": args.fatal,
        "boot_fatal_patterns": args.boot_fatal,
        "send_chunk_bytes": args.send_chunk_bytes, "send_interval": args.send_interval,
        "prompt_patterns": args.prompt, "missing_requirements": args.require,
        "matched_requirements": [], "fatal_match": None,
        "logs": {name: str(path.resolve()) for name, path in paths.items()},
    }
    process = None
    master = slave = None
    selector = selectors.DefaultSelector()
    cleaner = ConsoleCleaner()
    console_text = prompt_text = boot_text = ""
    pending = b""
    next_write = started
    wake_pending = args.wake
    wake_time = started + min(0.1, args.timeout / 4)
    pending_command = None
    pending_boot = False
    boot_sent = False
    command_index = 0
    complete_since = None
    actual = ""
    phase = "initial prompt"
    try:
        with paths["raw"].open("xb", buffering=0) as raw_log, \
                paths["clean"].open("x", encoding="utf-8", buffering=1) as clean_log:
            master, slave = pty.openpty()
            tty.setraw(slave)
            process = subprocess.Popen(transport, stdin=slave, stdout=slave,
                                       stderr=slave, start_new_session=True,
                                       close_fds=True)
            os.close(slave)
            slave = None
            os.set_blocking(master, False)
            selector.register(master, selectors.EVENT_READ)
            while time.monotonic() < deadline:
                now = time.monotonic()
                write_ready = pending and now >= next_write
                selector.modify(master, selectors.EVENT_READ |
                                (selectors.EVENT_WRITE if write_ready else 0))
                wait = min(0.1, max(0, deadline - now))
                if pending and not write_ready:
                    wait = min(wait, max(0, next_write - now))
                events = selector.select(timeout=wait)
                closed = False
                changed = False
                for _, mask in events:
                    if mask & selectors.EVENT_READ:
                        try:
                            data = os.read(master, 65536)
                        except BlockingIOError:
                            data = None
                        except OSError as error:
                            if error.errno != errno.EIO:
                                raise
                            data = b""
                        if data == b"":
                            closed = True
                        elif data:
                            raw_log.write(data)
                            text = cleaner.feed(data)
                            clean_log.write(text)
                            console_text += text
                            prompt_text += text
                            changed = True
                            if boot_sent:
                                boot_text += text
                    if mask & selectors.EVENT_WRITE and pending and not closed:
                        data = pending
                        if args.send_chunk_bytes:
                            # Keep the command terminator in its own final write.
                            size = min(args.send_chunk_bytes, max(1, len(pending) - 1))
                            data = pending[:size]
                        try:
                            count = os.write(master, data)
                        except BlockingIOError:
                            count = 0
                        pending = pending[count:]
                        if count and args.send_chunk_bytes:
                            next_write = time.monotonic() + args.send_interval
                        if not pending and pending_command is not None:
                            outcome["commands_sent"].append(pending_command)
                            prompt_text = ""
                            changed = True
                            if pending_boot:
                                boot_sent = True
                                phase = "boot markers"
                            pending_command = None
                if changed:
                    actual = output_without_echoes(console_text,
                                                   outcome["commands_sent"],
                                                   args.prompt_patterns)
                    for pattern in args.fatal_patterns:
                        if (match := pattern.search(actual)):
                            outcome["fatal_match"] = {"pattern": pattern.pattern,
                                                      "text": match.group()}
                            raise RuntimeError(f"fatal output during {phase}: {match.group()}")
                if boot_sent and changed:
                    actual_boot = output_without_echoes(boot_text,
                                                        [args.boot_command],
                                                        args.prompt_patterns)
                    for pattern in args.boot_fatal_patterns:
                        if (match := pattern.search(actual_boot)):
                            outcome["fatal_match"] = {"pattern": pattern.pattern,
                                                      "text": match.group()}
                            raise RuntimeError(f"fatal boot output during {phase}: {match.group()}")
                    matched = [pattern.pattern for pattern in args.require_patterns
                               if pattern.search(actual_boot)]
                    missing = [pattern for pattern in args.require if pattern not in matched]
                    outcome["matched_requirements"] = matched
                    outcome["missing_requirements"] = missing
                if closed:
                    raise RuntimeError(f"serial transport disconnected during {phase}")
                if process.poll() is not None and not events:
                    raise RuntimeError(f"serial transport exited during {phase}: {process.returncode}")
                if boot_sent and not outcome["missing_requirements"]:
                    if complete_since is None:
                        complete_since = time.monotonic()
                    if time.monotonic() - complete_since >= args.settle_seconds:
                        outcome["status"] = "pass"
                        outcome["reason"] = "all required boot output received without fatal output"
                        break
                else:
                    complete_since = None
                if not boot_sent and not pending and any(
                    pattern.search(prompt_text) for pattern in args.prompt_patterns
                ):
                    wake_pending = False
                    if command_index < len(args.command):
                        pending_command = args.command[command_index]
                        command_index += 1
                        phase = f"prompt after command {command_index}"
                    else:
                        pending_command = args.boot_command
                        pending_boot = True
                        phase = "sending boot command"
                    pending = pending_command.encode("utf-8") + b"\r"
                    prompt_text = ""
                elif wake_pending and not pending and time.monotonic() >= wake_time:
                    pending = b"\r"
                    wake_pending = False
            else:
                missing = ", ".join(outcome["missing_requirements"])
                raise RuntimeError(f"timeout during {phase}; missing boot output: {missing}")
            clean_log.write(cleaner.feed(b"", final=True))
    except (OSError, RuntimeError, KeyboardInterrupt) as error:
        outcome["reason"] = str(error) or "interrupted"
    finally:
        outcome["phase"] = phase
        outcome["transport_returncode"] = process.poll() if process else None
        stop_transport(process)
        selector.close()
        for descriptor in (master, slave):
            if descriptor is not None:
                os.close(descriptor)
        outcome["finished_at"] = utc_now()
        outcome["elapsed_seconds"] = round(time.monotonic() - started, 3)
        with paths["outcome"].open("x", encoding="utf-8") as output:
            json.dump(outcome, output, ensure_ascii=False, indent=2)
            output.write("\n")
    print(f"{outcome['status'].upper()}: {outcome['reason']}")
    print(f"Console evidence: {args.log_dir.resolve()}")
    return 0 if outcome["status"] == "pass" else 1


if __name__ == "__main__":
    try:
        signal.signal(signal.SIGTERM, interrupted)
        sys.exit(run(parse_args()))
    except (OSError, RuntimeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        sys.exit(1)
