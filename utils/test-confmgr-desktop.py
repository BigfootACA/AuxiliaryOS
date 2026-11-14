#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise Config Manager through a real QEMU desktop and QMP input."""

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import socket
import subprocess
import threading
import time
from test_wait import GuestWaitMixin, Wait, wait_process, wait_thread
from qemu_test_guard import guest_running, watch_guest

DIALOG_NONE, DIALOG_MENU, DIALOG_LOAD, DIALOG_FLUSH, DIALOG_EDIT, \
    DIALOG_ADD, DIALOG_DELETE, DIALOG_SAVE, DIALOG_IMPORT = range(9)

TEST_LOG = re.compile(r"confmgr-test: [^\r\n]*\r?\n")






class Desktop(GuestWaitMixin):
    COMMAND_PREFIX = "CONF_CM"
    COMMAND_FILTER = TEST_LOG
    def __init__(self, build, output):
        self.output = output
        self.sockets = output / "sockets"
        shutil.rmtree(self.sockets, ignore_errors=True)
        self.sockets.mkdir()
        self.serial = None
        self.qmp = None
        self.process = None
        self.reader = None
        self.stopping = threading.Event()
        self.condition = threading.Condition()
        self.sequence = 0
        self.history = ""
        self.marker_cursor = 0
        self.transcript = (output / "commands.log").open("w")
        qemu = os.environ.get("QEMU", "qemu-system-aarch64")
        accel = os.environ.get("QEMU_ACCEL", "kvm")
        cpu = os.environ.get("QEMU_CPU", "host" if accel == "kvm" else "cortex-a710")
        common = [qemu, "-machine", "virt,virtualization=off", "-accel", accel,
                  "-cpu", cpu, "-m", "512", "-smp", "2", "-display", "none",
                  "-device", "virtio-rng-pci",
                  "-device", "virtio-gpu-pci,xres=1024,yres=768",
                  "-device", "virtio-tablet-pci", "-device", "virtio-keyboard-pci"]
        dtb = output / "desktop.dtb"
        subprocess.run(common + ["-machine", f"dumpdtb={dtb}"], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        subprocess.run(["dtc", "-I", "dtb", "-O", "dtb", "-o", str(dtb), str(dtb)],
                       check=True, stderr=subprocess.PIPE)
        command = common + [
            "-no-reboot", "-dtb", str(dtb), "-kernel", str(build / "kernel.kern"),
            "-initrd", str(build / "test-initramfs.cpio"),
            "-append", "loglevel=1 usb_gadget_functions=adb",
            "-qmp", f"unix:{self.sockets}/qmp,server=on,wait=off",
            "-chardev", f"socket,id=con,path={self.sockets}/con,server=on,wait=off,"
            f"logfile={output}/serial.log", "-serial", "chardev:con",
        ]
        (output / "qemu-cmdline.txt").write_text(shlex.join(command) + "\n")
        self.process = watch_guest(subprocess.Popen(command, stdout=subprocess.DEVNULL,
                                                    stderr=self.transcript))
        self.serial = self.connect("con")
        self.serial.settimeout(None)
        self.reader = threading.Thread(target=self.read_console, daemon=True)
        self.reader.start()
        self.open_qmp()
        self.wait_log(" login:")
        self.serial.sendall(b"root\n")
        self.command("true")




    def wait_log_regex(self, pattern, start=0):
        expression = re.compile(pattern)
        with self.condition:
            for _ in Wait(f'console pattern {pattern!r}').poll(self.wait_diagnostics):
                match = expression.search(self.history, start)
                if match:
                    return match.end()
                if not guest_running(self.process):
                    raise RuntimeError(f"guest exited before reporting /{pattern}/")
                self.condition.wait(0.1)

    def record(self, data):
        text = data.decode(errors="replace")
        with self.condition:
            self.history += text
            self.condition.notify_all()
        self.transcript.write(text)
        self.transcript.flush()

    def wait_marker(self, marker, start=None):
        if start is None:
            start = self.marker_cursor
        end = self.wait_log(f"confmgr-test: {marker}", start)
        self.marker_cursor = end
        return end

    def wait_line(self, start):
        with self.condition:
            for _ in Wait('complete Config Manager state line').poll(self.wait_diagnostics):
                found = self.history.find("confmgr-test: state selected", start)
                if found >= 0:
                    end = self.history.find("\n", found)
                    if end >= 0:
                        end += 1
                        self.marker_cursor = end
                        return end
                if not guest_running(self.process):
                    raise RuntimeError("guest exited before completing state markers")
                self.condition.wait(0.1)

    def read_console(self):
        while not self.stopping.is_set():
            try:
                data = self.serial.recv(65536)
                if not data:
                    return
                self.record(data)
            except socket.timeout:
                pass
            except OSError:
                return



    def call(self, path, method, value=None):
        result = self.call_result(path, method, value)
        if result.get("status", 0) < 0 or "value" not in result:
            raise RuntimeError(result)
        return result["value"]

    def call_result(self, path, method, value=None):
        args = "" if value is None else " " + shlex.quote(json.dumps(value))
        output = self.command(f"busctl --json --timeout 300000 call {path} {method}{args}")
        for match in re.finditer(r'\{"status":', output):
            try:
                result, _ = json.JSONDecoder().raw_decode(output, match.start())
            except json.JSONDecodeError:
                continue
            return result
        raise RuntimeError(output)

    def desktop(self):
        self.command("busctl --timeout 300000 wait /desktop/session Continue")
        self.call("/desktop/session", "Continue")
        self.command("busctl --timeout 300000 wait /desktop/wm/0 List")
        with self.condition:
            start = len(self.history)
        self.command("busctl --json watch /desktop/session "
                     "DesktopShown >/dev/console 2>&1 & WPID=$!")
        self.wait_log_regex(
            r'"name":"DesktopShown"[^}\n]*"value":1', start)
        self.command("kill \"$WPID\" 2>/dev/null || true")
        self.command("sh -c 'p=999999; "
                     "pidof -s bootmenu >/run/bootmenu.pid; "
                     "read p </run/bootmenu.pid; "
                     "while kill -0 \"$p\" 2>/dev/null; do :; done; true'")

    def click(self, x, y):
        self.control("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": x * 32767 // 1023}},
            {"type": "abs", "data": {"axis": "y", "value": y * 32767 // 767}},
            {"type": "btn", "data": {"down": True, "button": "left"}}]})
        time.sleep(0.1)
        self.control("input-send-event", {"events": [
            {"type": "btn", "data": {"down": False, "button": "left"}}]})

    def key(self, *codes):
        self.control("send-key", {"keys": [{"type": "qcode", "data": code}
                                           for code in codes], "hold-time": 30})

    def key_repeat(self, code, count):
        for _ in range(count):
            self.control("send-key", {"keys": [{"type": "qcode", "data": code}],
                                      "hold-time": 30})

    def type_text(self, text, enter=False):
        names = {
            "-": ("minus",), ".": ("dot",), "_": ("shift", "minus"),
            "/": ("slash",), "[": ("bracket_left",),
            "]": ("bracket_right",), "{": ("shift", "bracket_left"),
            "}": ("shift", "bracket_right"), '"': ("shift", "apostrophe"),
            "'": ("apostrophe",), ":": ("shift", "semicolon"),
            ",": ("comma",), "=": ("equal",), " ": ("spc",),
        }
        for character in text:
            if character in names:
                self.key(*names[character])
            elif character.isalnum():
                self.key(character.lower())
            else:
                raise ValueError(f"unsupported test character: {character!r}")
        if enter:
            self.key("ret")

    def type_field(self, text, field="value_len"):
        state = self.sync_state()
        length = state[field]
        for offset, character in enumerate(text, 1):
            self.type_text(character)
            expected = length + offset
            for _ in range(4):
                state = self.sync_state()
                if state[field] == expected:
                    break
                if state[field] > expected:
                    raise RuntimeError(f"{field} gained extra text: {state}")
            else:
                raise RuntimeError(f"{field} did not accept {character!r}: {state}")
        return state

    def clear_text(self, field="value_len"):
        state = self.sync_state()
        self.key("end")
        state = self.sync_state()
        for _ in range(16):
            remaining = state[field]
            if remaining == 0:
                return state
            self.key_repeat("backspace", min(remaining, 16))
            state = self.sync_state()
        if state[field]:
            raise RuntimeError(f"{field} did not clear: {state}")
        return state

    def wait_portal_file_chooser(self, name, title="System request"):
        try:
            for _ in Wait('portal file chooser presented', 30).poll(
                    self.wait_diagnostics):
                try:
                    windows = self.call("/desktop/wm/0", "List", {"system": True})
                except RuntimeError as error:
                    if "TryAgain" in str(error):
                        continue
                    raise
                chooser = next((window for window in windows
                                if window.get("title") == title), None)
                if chooser is not None and int(chooser["frame"]) > 0:
                    break
        except TimeoutError:
            self.screenshot(f"{name}-missing")
            raise
        time.sleep(2)
        self.screenshot(name)

    def select_portal_file(self, path, title="System request"):
        self.wait_portal_file_chooser("load-file-picker", title)
        self.click(512, 525)
        self.type_text(path.rsplit("/", 1)[-1])
        time.sleep(2)
        self.screenshot("load-file-selection")
        self.click(297, 626)
        self.wait_marker(f"load file selected path={path}")

    def save_portal_file(self, path, title="System request"):
        self.wait_portal_file_chooser("save-file-picker", title)
        self.click(297, 626)
        self.wait_marker(f"save file selected path={path}")

    def screenshot(self, name):
        path = self.output / f"{name}.ppm"
        self.control("screendump", {"filename": str(path)})
        if not re.match(rb"P6\s+1024\s+768\s+255\s", path.read_bytes()[:32]):
            raise RuntimeError(f"unexpected screenshot format: {path}")
        return path

    def screenshot_digest(self, name):
        return hashlib.sha256(self.screenshot(name).read_bytes()).digest()

    def evidence(self, name):
        self.screenshot(name)
        return self.screenshot_digest(name)

    def pixel(self, name, x, y):
        data = (self.output / f"{name}.ppm").read_bytes()
        header = re.match(rb"P6\s+1024\s+768\s+255\s", data)
        if not header:
            raise RuntimeError(f"unexpected screenshot format: {name}")
        offset = header.end() + (y * 1024 + x) * 3
        return data[offset:offset + 3]

    def search(self, text):
        state = self.focus_search()
        if state["dialog"] != 0:
            raise RuntimeError(f"search field blocked by dialog {state['dialog']}")
        state = self.clear_text("search_len")
        if state["search_len"] != 0:
            raise RuntimeError(f"search field did not clear: {state}")
        state = self.type_field(text, "search_len")
        if state["search_len"] != len(text):
            raise RuntimeError(f"search text was not accepted: {state}")
        self.key("ret")
        self.wait_marker("search applied")
        self.wait_render()
        state = self.sync_state()
        if state["search_len"] != len(text):
            raise RuntimeError(f"search text changed while applying: {state}")
        return state

    def focus_search(self):
        for _ in range(2):
            self.click(500, 192)
            state = self.sync_state()
            if state["search_focused"]:
                return state
        raise RuntimeError(f"search field did not take focus: {state}")

    def wait_frame(self, after):
        for _ in Wait(f'Config Manager compositor frame >= {after}').poll(self.wait_diagnostics):
            windows = self.call("/desktop/wm/0", "List")
            for window in windows:
                if window.get("title") != "Config Manager":
                    continue
                frame = int(window["frame"])
                if frame >= after:
                    return frame
            if not guest_running(self.process):
                raise RuntimeError("guest exited before presenting the Config Manager frame")

    def ocr(self, name):
        executable = shutil.which("tesseract")
        if not executable:
            return None
        image = self.output / f"{name}.ppm"
        result = subprocess.run([executable, str(image), "stdout"],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                text=True)
        if result.returncode:
            raise RuntimeError(result.stderr)
        return result.stdout.lower()

    def ocr_region(self, name, box, scale=3):
        tesseract = shutil.which("tesseract")
        magick = shutil.which("magick")
        if not tesseract or not magick:
            return None
        image = self.output / f"{name}.ppm"
        prepared = self.output / f"{name}-ocr.png"
        x, y, width, height = box
        subprocess.run([magick, str(image), "-crop",
                        f"{width}x{height}+{x}+{y}", "+repage",
                        "-resize", f"{scale * 100}%", "-colorspace", "Gray",
                        "-threshold", "50%", str(prepared)],
                       check=True, stdout=subprocess.DEVNULL,
                       stderr=subprocess.PIPE)
        result = subprocess.run([tesseract, str(prepared), "stdout", "--psm", "6"],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                text=True)
        if result.returncode:
            raise RuntimeError(result.stderr)
        return result.stdout.lower()

    def launch_app(self, command="confmgr"):
        with self.condition:
            start = len(self.history)
        self.marker_cursor = start
        self.command(f"CONFMGR_TEST_LOG=1 {command} >/dev/console 2>&1 & "
                     "CM_PID=$!")
        self.wait_marker("ready", start)
        self.wait_log("lvgl-app: first present Config Manager", start)
        self.click(500, 55)
        self.wait_marker("keyboard focus", start)
        state = self.focus_search()
        if state["dialog"] != 0:
            raise RuntimeError(f"launch dialog state: {state}")
        return start

    def sync_state(self):
        with self.condition:
            start = len(self.history)
        self.key("f12")
        end = self.wait_line(start)
        with self.condition:
            lines = self.history[start:end].splitlines()
        prefix = "confmgr-test: state "
        selected_prefix = prefix + "selected "
        status_prefix = prefix + "status "
        state_lines = [line[line.find(prefix):] for line in lines
                       if prefix in line and selected_prefix not in line
                       and status_prefix not in line]
        selected_lines = [line[line.find(selected_prefix):] for line in lines
                          if selected_prefix in line]
        status_lines = [line[line.find(status_prefix):] for line in lines
                        if status_prefix in line]
        if not state_lines or not selected_lines or not status_lines:
            raise RuntimeError(f"incomplete state markers: {lines!r}")
        line = state_lines[-1]
        selected_line = selected_lines[-1]
        status_line = status_lines[-1]
        if " path=" not in selected_line:
            raise RuntimeError(f"missing selected-path marker: {selected_line!r}")
        if " path=" not in status_line:
            raise RuntimeError(f"missing status marker: {status_line!r}")
        state = {}
        for field in line.split()[2:]:
            if "=" not in field:
                continue
            key, value = field.split("=", 1)
            state[key] = int(value)
        state["selected_path"] = selected_line.split(" path=", 1)[1]
        state["status"] = status_line.split(" path=", 1)[1]
        return state

    def refresh(self):
        self.key("f5")
        self.wait_marker("refresh")

    def wait_render(self, start=None):
        if start is None:
            start = self.marker_cursor
        rendered = re.compile(r"confmgr-test: render revision=(\d+) frame=")
        drawn = re.compile(r"confmgr-test: drawn revision=(\d+)")
        presented = re.compile(
            r"confmgr-test: presented revision=(\d+) frame=(\d+)")
        with self.condition:
            for _ in Wait('Config Manager revision drawn and presented').poll(self.wait_diagnostics):
                text = self.history[start:]
                frame = None
                revision = None
                render_match = rendered.search(text)
                if render_match:
                    revision = int(render_match.group(1))
                    for draw_match in drawn.finditer(text, render_match.end()):
                        if int(draw_match.group(1)) < revision:
                            continue
                        for present_match in presented.finditer(
                                text, draw_match.end()):
                            if int(present_match.group(1)) >= revision:
                                frame = int(present_match.group(2))
                                self.marker_cursor = start + present_match.end()
                                break
                        break
                if frame is not None:
                    break
                if not guest_running(self.process):
                    raise RuntimeError(f"guest exited before presenting revision {revision}")
                self.condition.wait(0.1)
        return self.wait_frame(frame)

    def wait_dialog(self, marker):
        end = self.wait_marker(marker)
        return self.wait_render(start=end)

    def wait_dialog_closed(self):
        end = self.wait_marker("dialog closed")
        return self.wait_render(start=end)

    def close(self):
        if self.process and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.stopping.set()
        if self.serial:
            self.serial.close()
        if self.reader:
            wait_thread(self.reader, "console reader stops during cleanup", self.wait_diagnostics)
        if self.qmp:
            self.qmp.close()
        if getattr(self, "qmp_connection", None):
            self.qmp_connection.close()
        self.transcript.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", default=os.environ.get("O", "build-codex"))
    parser.add_argument("--output")
    parser.add_argument("--selftest-only", action="store_true")
    args = parser.parse_args()
    build = Path(args.build).resolve()
    output = Path(args.output).resolve() if args.output else build / "confmgr-desktop"
    canary = "confmgr-secret-canary"
    encoded_canary = base64.b64encode(canary.encode()).decode()
    output.mkdir(parents=True, exist_ok=True)
    guest = Desktop(build, output)
    try:
        guest.desktop()
        guest.command("set -o pipefail; /usr/bin/gui-lvgl-selftest | "
                      "tee /run/gui-lvgl-selftest.log")
        guest.command("grep -q 'gui-lvgl-selftest passed' /run/gui-lvgl-selftest.log")
        print("PASS: LVGL present-observer lifetime and accessibility", flush=True)
        guest.command("set -o pipefail; /usr/bin/confmgr-selftest --bus | "
                      "tee /run/confmgr-selftest.log")
        guest.command("grep -q 'all checks passed' /run/confmgr-selftest.log")
        print("PASS: typed model and encrypted-secret bus selftest", flush=True)
        if args.selftest_only:
            print(f"artifacts: {output}", flush=True)
            return
        guest.call("/system/config", "Set", {"path": "/probe/toggle", "value": False})
        guest.call("/system/config", "Set", {"path": "/probe/enabled", "value": False})
        guest.call("/system/config", "Set", {"path": "/probe/count", "value": 7})
        guest.call("/system/config", "Set", {"path": "/probe/message", "value": "old"})
        guest.call("/system/config", "Import",
                   {"path": "/probe/items", "format": "json",
                    "data": "[1,2]", "tree": True})
        guest.launch_app()
        state = guest.search("/probe/message")
        assert state["dialog"] == DIALOG_NONE
        print("PASS: Config Manager window opened on the live desktop", flush=True)

        guest.screenshot("search-message")
        guest.click(500, 260)
        guest.wait_marker("row selected")
        guest.wait_marker("row expand")
        guest.wait_render()
        state = guest.sync_state()
        assert state["selected_path"] == "/probe"
        guest.screenshot("selected-tree")
        assert guest.pixel("selected-tree", 700, 260) != guest.pixel(
            "selected-tree", 700, 337)
        guest.call("/system/config", "Set", {"path": "/probe/message", "value": "external"})
        guest.wait_marker("live refresh")
        guest.wait_render()
        state = guest.sync_state()
        assert state["selected_path"] == "/probe"
        guest.screenshot("external-refresh")
        assert guest.pixel("external-refresh", 700, 260) != guest.pixel(
            "external-refresh", 700, 337)
        assert guest.call("/system/config", "Get", {"path": "/probe/message"}) == "external"
        print("PASS: tree expansion and async refresh preserve path selection", flush=True)

        guest.click(500, 337)
        guest.wait_dialog("dialog edit path=/probe/message")
        state = guest.sync_state()
        assert state["dialog"] == DIALOG_EDIT
        assert state["selected_path"] == "/probe/message"
        assert state["value_len"] == len("external")
        guest.screenshot("edit-message")
        guest.click(500, 368)
        state = guest.clear_text()
        assert state["value_len"] == 0
        state = guest.type_field("updated")
        assert state["value_len"] == len("updated")
        guest.screenshot("edited-message")
        guest.click(663, 497)
        guest.wait_marker("edit saved path=/probe/message")
        guest.wait_dialog_closed()
        guest.screenshot("saved-message")
        assert guest.call("/system/config", "Get", {"path": "/probe/message"}) == "updated"
        print("PASS: string edit updates confd", flush=True)

        guest.search("count")
        guest.click(500, 337)
        guest.wait_dialog("dialog edit path=/probe/count")
        guest.screenshot("edit-count")
        guest.click(500, 369)
        state = guest.clear_text()
        assert state["value_len"] == 0
        state = guest.type_field("invalid")
        assert state["value_len"] == len("invalid")
        guest.screenshot("invalid-count-input")
        guest.click(663, 455)
        guest.wait_marker("dialog error operation=Invalid value")
        guest.wait_render()
        state = guest.sync_state()
        assert state["dialog"] == DIALOG_EDIT
        guest.screenshot("invalid-count-error")
        assert guest.call("/system/config", "Get", {"path": "/probe/count"}) == 7
        invalid_ocr = guest.ocr("invalid-count-error")
        if invalid_ocr is not None:
            assert "invalid" in invalid_ocr
        guest.key("esc")
        guest.wait_dialog_closed()
        state = guest.sync_state()
        assert state["dialog"] == DIALOG_NONE
        guest.screenshot("invalid-count-closed")

        guest.search("count")
        guest.click(500, 337)
        guest.wait_dialog("dialog edit path=/probe/count")
        guest.screenshot("edit-count-valid")
        guest.click(500, 369)
        state = guest.clear_text()
        assert state["value_len"] == 0
        state = guest.type_field("42")
        assert state["value_len"] == 2
        guest.screenshot("valid-count-input")
        guest.click(663, 455)
        guest.wait_marker("edit saved path=/probe/count")
        guest.wait_dialog_closed()
        guest.screenshot("saved-count")
        assert guest.call("/system/config", "Get", {"path": "/probe/count"}) == 42
        print("PASS: invalid values stay rejected and integer edits commit", flush=True)

        guest.search("toggle")
        guest.click(500, 337)
        guest.wait_marker("row toggle path=/probe/toggle")
        guest.wait_render()
        assert guest.call("/system/config", "Get", {"path": "/probe/toggle"}) is True
        guest.screenshot("toggled")
        print("PASS: boolean row toggles through confd", flush=True)

        guest.search("items")
        guest.click(500, 337)
        guest.wait_dialog("dialog edit path=/probe/items")
        state = guest.sync_state()
        assert state["value_len"] == len("[1,2]")
        guest.screenshot("edit-items")
        guest.click(500, 380)
        state = guest.clear_text()
        assert state["value_len"] == 0
        state = guest.type_field("[3,4]")
        assert state["value_len"] == len("[3,4]")
        guest.screenshot("list-input")
        guest.click(665, 505)
        guest.wait_marker("edit saved path=/probe/items")
        guest.wait_dialog_closed()
        guest.screenshot("saved-list")
        assert guest.call("/system/config", "Get", {"path": "/probe/items"}) == [3, 4]
        print("PASS: list edit retains typed array content", flush=True)

        guest.click(720, 88)
        guest.wait_dialog("dialog add path=/probe")
        state = guest.sync_state()
        assert state["dialog"] == DIALOG_ADD
        guest.screenshot("add-dialog")
        state = guest.type_field("created", "name_len")
        assert state["name_len"] == len("created")
        guest.click(500, 405)
        guest.screenshot("before-add-types")
        guest.click(500, 555)
        guest.wait_marker("add type changed")
        state = guest.sync_state()
        assert state["type"] == 3
        assert state["value_len"] == 0
        guest.screenshot("add-string")
        guest.click(500, 469)
        state = guest.clear_text()
        assert state["value_len"] == 0
        state = guest.type_field("created-value")
        assert state["value_len"] == len("created-value")
        guest.screenshot("add-value")
        guest.click(664, 526)
        guest.wait_marker("add saved path=/probe/created")
        guest.wait_dialog_closed()
        guest.screenshot("added")
        assert guest.call("/system/config", "Get", {"path": "/probe/created"}) == "created-value"
        print("PASS: string key added below the selected directory", flush=True)

        guest.search("created")
        guest.click(500, 337)
        guest.wait_dialog("dialog edit path=/probe/created")
        guest.screenshot("created-dialog")
        guest.key("esc")
        guest.wait_dialog_closed()
        state = guest.sync_state()
        assert state["selected_path"] == "/probe/created"
        guest.screenshot("created-selected")
        guest.click(760, 88)
        guest.wait_dialog("dialog menu")
        guest.screenshot("delete-menu")
        guest.click(500, 481)
        guest.wait_dialog("dialog delete path=/probe/created")
        guest.screenshot("delete-dialog")
        guest.click(662, 441)
        guest.wait_marker("delete saved path=/probe/created")
        guest.wait_dialog_closed()
        guest.screenshot("deleted")
        guest.command("! busctl --json --timeout 300000 call /system/config Get "
                      "'{\"path\": \"/probe/created\"}'")
        print("PASS: deleted key disappears from confd", flush=True)

        guest.search("/confmgr-selftest/token")
        guest.click(500, 337)
        guest.wait_marker("row secret readonly")
        guest.wait_render()
        state = guest.sync_state()
        assert state["selected_path"] == "/confmgr-selftest/token"
        assert state["status"] == "Secrets are read-only"
        guest.screenshot("secret-read-only")
        secret_list = guest.call("/system/secrets", "List", {"path": "/confmgr-selftest"})
        assert "/confmgr-selftest/token" in secret_list
        secret_ocr = guest.ocr("secret-read-only")
        if secret_ocr is not None:
            assert "confmgr-secret-canary" not in secret_ocr
            assert "secret" in secret_ocr and "masked" in secret_ocr
        guest.click(760, 88)
        guest.wait_dialog("dialog menu")
        guest.screenshot("secret-menu")
        guest.click(500, 481)
        guest.wait_marker("delete refused")
        guest.wait_render()
        state = guest.sync_state()
        assert state["status"] == "This key cannot be deleted"
        guest.screenshot("secret-delete-refused")
        status_card = guest.pixel("secret-delete-refused", 300, 170)
        assert status_card[0] > status_card[1] + 40
        assert status_card[0] > status_card[2] + 40
        secret_list = guest.call("/system/secrets", "List", {"path": "/confmgr-selftest"})
        assert "/confmgr-selftest/token" in secret_list
        print("PASS: secret row is masked, read-only and cannot be deleted", flush=True)

        guest.command("mv /run/confmgr-selftest/key /run/confmgr-selftest/key.away")
        guest.refresh()
        guest.wait_render()
        state = guest.sync_state()
        assert state["secret_error"] == 2
        assert state["rows"] == 0
        assert guest.call("/system/config", "Get", {"path": "/probe/message"}) == "updated"
        guest.screenshot("secret-list-unavailable")
        error_card = guest.pixel("secret-list-unavailable", 300, 170)
        assert error_card[0] > error_card[1] + 40
        assert error_card[0] > error_card[2] + 40
        unavailable_ocr = guest.ocr_region(
            "secret-list-unavailable", (245, 140, 540, 60))
        if unavailable_ocr is not None:
            assert "secret list unavailable" in unavailable_ocr
            assert "no such file" in unavailable_ocr
        guest.command("mv /run/confmgr-selftest/key.away /run/confmgr-selftest/key")
        guest.refresh()
        guest.wait_render()
        state = guest.sync_state()
        assert state["secret_error"] == 0
        assert state["rows"] == 2
        guest.screenshot("secret-list-restored")
        print("PASS: secret-list failure is explicit and preserves the ordinary tree", flush=True)

        guest.search("")
        guest.click(760, 88)
        guest.wait_dialog("dialog menu")
        guest.screenshot("load-menu")
        guest.click(500, 257)
        guest.wait_dialog("dialog load")
        guest.screenshot("load-dialog")
        guest.click(500, 444)
        state = guest.clear_text()
        assert state["value_len"] == 0
        state = guest.type_field("/run/confmgr-missing.json")
        assert state["value_len"] == len("/run/confmgr-missing.json")
        guest.screenshot("load-missing-input")
        guest.click(662, 504)
        guest.wait_marker("dialog error operation=Load file failed")
        guest.wait_render()
        state = guest.sync_state()
        assert state["dialog"] == DIALOG_LOAD
        guest.screenshot("load-missing-error")
        assert guest.call("/system/config", "Get", {"path": "/probe/message"}) == "updated"
        load_error_ocr = guest.ocr("load-missing-error")
        if load_error_ocr is not None:
            assert "failed" in load_error_ocr
            assert "no such" in load_error_ocr
        guest.key("esc")
        guest.wait_dialog_closed()
        guest.screenshot("load-error-closed")

        guest.command("printf '%s\\n' '{\"value\":\"from-file\"}' "
                      "> /run/confmgr-load.json")
        guest.click(760, 88)
        guest.wait_dialog("dialog menu")
        guest.screenshot("load-valid-menu")
        guest.click(500, 257)
        guest.wait_dialog("dialog load path=/")
        guest.screenshot("load-valid-dialog")
        state = guest.sync_state()
        assert state["dialog"] == DIALOG_LOAD
        assert state["name_len"] == len("/")
        guest.click(500, 365)
        guest.clear_text("name_len")
        state = guest.type_field("/probe", "name_len")
        assert state["name_len"] == len("/probe")
        guest.click(500, 504)
        guest.wait_marker("load chooser opened")
        guest.select_portal_file("/run/confmgr-load.json")
        guest.wait_render()
        state = guest.sync_state()
        assert state["value_len"] == len("/run/confmgr-load.json")
        guest.screenshot("load-valid-confirmation")
        guest.command("printf '%s\\n' '{\"value\":\"mutated\"}' "
                      "> /run/confmgr-load.next && "
                      "mv /run/confmgr-load.next /run/confmgr-load.json")
        guest.click(662, 504)
        guest.wait_marker("file load saved path=/run/confmgr-load.json")
        guest.wait_dialog_closed()
        guest.screenshot("loaded")
        assert guest.call("/system/config", "Get", {"path": "/probe/value"}) == "from-file"
        guest.command("printf '%s\\n' '{\"value\":\"nested\"}' > /run/confmgr-load.json")
        guest.click(760, 88)
        guest.wait_dialog("dialog menu")
        guest.click(500, 257)
        guest.wait_dialog("dialog load path=/")
        guest.click(500, 444)
        state = guest.clear_text()
        assert state["value_len"] == 0
        state = guest.type_field("/run/confmgr-load.json")
        assert state["value_len"] == len("/run/confmgr-load.json")
        guest.click(500, 365)
        guest.clear_text("name_len")
        state = guest.type_field("/probe/nested", "name_len")
        assert state["name_len"] == len("/probe/nested")
        guest.screenshot("load-typed-input")
        guest.click(662, 504)
        guest.wait_marker("file load saved path=/run/confmgr-load.json")
        guest.wait_dialog_closed()
        guest.screenshot("loaded")
        assert guest.call("/system/config", "Get", {"path": "/probe/nested/value"}) == "nested"
        print("PASS: file picker and typed destination import JSON into confd", flush=True)

        guest.command("rm -f /run/confmgr-flush.json")
        guest.click(760, 88)
        guest.wait_dialog("dialog menu")
        guest.screenshot("flush-menu")
        guest.click(500, 313)
        guest.wait_dialog("dialog flush")
        guest.screenshot("flush-dialog")
        guest.click(500, 386)
        state = guest.clear_text()
        assert state["value_len"] == 0
        state = guest.type_field("/run/confmgr-flush.json")
        assert state["value_len"] == len("/run/confmgr-flush.json")
        guest.screenshot("flush-input")
        guest.click(668, 474)
        guest.wait_marker("file flush saved")
        guest.wait_dialog_closed()
        guest.screenshot("flushed")
        guest.command("test -s /run/confmgr-flush.json")
        guest.command(f"needle=$(printf %s {encoded_canary} | base64 -d); "
                      "! grep -q \"$needle\" /run/confmgr-flush.json")
        guest.command(f"! grep -q {encoded_canary} /run/confmgr-flush.json")
        guest.call("/system/config", "Load",
                   {"path": "/run/confmgr-flush.json", "defaults": False})
        assert guest.call("/system/config", "Get",
                          {"path": "/probe/nested/value"}) == "nested"
        print("PASS: explicit flush writes ordinary configuration without secrets", flush=True)

        guest.wait_marker("live refresh")
        guest.wait_render()
        guest.click(760, 88)
        guest.wait_dialog("dialog menu")
        guest.screenshot("import-menu")
        guest.click(500, 369)
        guest.wait_dialog("dialog import")
        guest.screenshot("import-dialog")
        guest.click(500, 367)
        state = guest.clear_text()
        assert state["value_len"] == 0
        state = guest.type_field('{"imported":{"value":7}}')
        assert state["value_len"] == len('{"imported":{"value":7}}')
        guest.screenshot("import-input")
        guest.click(663, 541)
        guest.wait_marker("import saved")
        guest.wait_dialog_closed()
        guest.screenshot("imported")
        assert guest.call("/system/config", "Get", {"path": "/imported/value"}) == 7
        guest.click(760, 88)
        guest.wait_dialog("dialog menu")
        guest.screenshot("save-menu")
        guest.click(500, 425)
        guest.wait_dialog("dialog save path=/")
        state = guest.sync_state()
        assert state["dialog"] == DIALOG_SAVE
        assert state["name_len"] == 1
        guest.screenshot("save-dialog")
        guest.click(500, 504)
        guest.wait_marker("save chooser opened")
        guest.save_portal_file("/run/config.json")
        guest.wait_render()
        state = guest.sync_state()
        assert state["value_len"] == len("/run/config.json")
        guest.screenshot("save-confirmation")
        guest.click(662, 504)
        guest.wait_marker("file save saved path=/run/config.json")
        guest.wait_dialog_closed()
        guest.screenshot("saved-file")
        guest.command("test -s /run/config.json")
        guest.command("grep -q '\"imported\"' /run/config.json")
        guest.command(f"needle=$(printf %s {encoded_canary} | base64 -d); "
                      "! grep -q \"$needle\" /run/config.json")
        guest.command(f"! grep -q {encoded_canary} /run/config.json")
        print("PASS: JSON import replaces the tree and a file save omits secrets", flush=True)

        guest.click(760, 88)
        guest.wait_dialog("dialog menu")
        guest.click(500, 425)
        guest.wait_dialog("dialog save path=/")
        guest.click(500, 365)
        guest.clear_text("name_len")
        state = guest.type_field("/confmgr-selftest/token", "name_len")
        assert state["name_len"] == len("/confmgr-selftest/token")
        guest.click(500, 444)
        guest.clear_text()
        state = guest.type_field("/run/confmgr-secret-save.json")
        assert state["value_len"] == len("/run/confmgr-secret-save.json")
        guest.click(662, 504)
        guest.wait_marker("dialog error operation=Save file failed")
        guest.command("test ! -e /run/confmgr-secret-save.json")
        guest.screenshot("secret-save-refused")
        guest.key("esc")
        guest.wait_dialog_closed()
        print("PASS: a secret save is refused without creating the destination", flush=True)

        guest.click(780, 55)
        guest.wait_marker("destroyed")
        guest.command("wait \"$CM_PID\"")
        guest.command("! pidof confmgr")
        guest.launch_app()
        guest.search("imported")
        state = guest.sync_state()
        assert state["search_len"] == len("imported")
        guest.screenshot("reopened")
        assert guest.call("/system/config", "Get", {"path": "/imported/value"}) == 7
        guest.click(780, 55)
        guest.wait_marker("destroyed")
        guest.command("wait \"$CM_PID\"")
        guest.command("! pidof confmgr")
        print("PASS: close, reopen and teardown leave no stale application process", flush=True)

        # The window bus admits the root group; the root-only secret is 0600.
        guest.launch_app("confmgr-drop 1001 0 confmgr")
        state = guest.search(canary)
        assert state["rows"] == 0
        guest.screenshot("nonroot-search-canary")
        canary_ocr = guest.ocr_region(
            "nonroot-search-canary", (245, 225, 540, 70))
        if canary_ocr is not None:
            assert canary not in canary_ocr
            assert "no matching keys" in canary_ocr
        state = guest.search("user-token")
        assert state["secret_error"] == 0
        assert state["rows"] >= 2
        guest.click(500, 337)
        guest.wait_marker("row secret readonly")
        guest.wait_render()
        state = guest.sync_state()
        assert state["selected_path"] == "/confmgr-selftest/user-token"
        assert state["status"] == "Secrets are read-only"
        guest.screenshot("nonroot-secret")
        state = guest.search("/confmgr-selftest/token")
        assert state["rows"] == 0
        guest.screenshot("nonroot-root-secret-hidden")
        guest.click(780, 55)
        guest.wait_marker("destroyed")
        guest.command("wait \"$CM_PID\"")
        guest.command("! pidof confmgr")
        print("PASS: non-root ACL view exposes only the permitted secret", flush=True)

        guest.command("confmgr-drop 1001 0 busctl --json --timeout 300000 "
                      "call /kernel/window/0 Open | grep -q '\"client\"'")
        denied = ("BootLogo DesktopCreate DesktopDestroy DesktopGet "
                  "DesktopActivate ManagerClaim ManagerRelease ManagerStatus "
                  "ManagerWindow ManagerAction ManagerSnapshot ManagerCapture "
                  "AccessibilityClaim AccessibilityRelease AccessibilityStatus "
                  "AccessibilityWindow AccessibilityRead AccessibilityAction").split()
        for method in denied:
            try:
                guest.command("confmgr-drop 1001 0 busctl --json --timeout 300000 "
                              f"call /kernel/window/0 {method} "
                              f"{shlex.quote(json.dumps({}))} 2>/run/window-denied")
            except RuntimeError:
                pass
            else:
                raise AssertionError(f"{method} accepted a group caller")
            guest.command("grep -q 'permission denied' /run/window-denied")
        print("PASS: group callers get per-client methods but not owner-only methods", flush=True)

        guest.command(f"needle=$(printf %s {encoded_canary} | base64 -d); "
                      "! grep -q \"$needle\" /run/confmgr-selftest.log "
                      "/run/gui-lvgl-selftest.log /run/confmgr-flush.json")
        print("PASS: secret values never reach search, errors, logs or exports", flush=True)
        print("PASS: full Config Manager GUI flow", flush=True)
        print(f"artifacts: {output}", flush=True)
    finally:
        guest.close()


if __name__ == "__main__":
    main()
