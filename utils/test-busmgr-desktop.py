#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise the IPC Bus Manager in QEMU desktop and mobile sessions."""

import argparse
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
from qemu_test_guard import watch_guest
from qemu_env import capture_guest_cpu, default_guest_cpu


TRACE = "/tmp/busmgr-ui.trace"
KERNEL_CMDLINE = "loglevel=6 usb_gadget_functions=adb"
SUN_PATH_MAX = 108
REQUESTED_CPU = capture_guest_cpu()
CONSOLE_RECORD = re.compile(
    r"\[\s*\d+\.\d+\]\s+[A-Z]+:\s*[^\r\n]*(?:\r?\n)?")


class Desktop(GuestWaitMixin):
    COMMAND_PREFIX = "BUSMGR"
    def __init__(self, build, output, width=1024, height=768,
                 initrd="initramfs.cpio"):
        build = build.resolve()
        output = output.resolve()
        self.output = output
        self.width = width
        self.height = height
        self.sockets = None
        self.serial = None
        self.qmp = None
        self.process = None
        self.reader = None
        self.record_error = None
        self.stopping = threading.Event()
        self.sequence = 0
        self.history = ""
        self.transcript = None
        try:
            self.output.mkdir(parents=True, exist_ok=True)
            self.sockets = self.output / "sockets"
            self.sockets.mkdir()
            self.transcript = (output / "commands.log").open("w")
            qemu = os.environ.get("QEMU", "qemu-system-aarch64")
            accel = os.environ.get("QEMU_ACCEL", "kvm")
            cpu = default_guest_cpu(accel, REQUESTED_CPU)
            common = [qemu, "-machine", "virt,virtualization=off", "-accel", accel,
                      "-cpu", cpu, "-m", "512", "-smp", "2", "-display", "none",
                      "-device", "virtio-rng-pci", "-device",
                      f"virtio-gpu-pci,xres={width},yres={height}", "-device",
                      "virtio-tablet-pci", "-device", "virtio-keyboard-pci"]
            assert KERNEL_CMDLINE.split().count("usb_gadget_functions=adb") == 1
            dtb = output / "desktop.dtb"
            import qemu_dtb
            qemu_dtb.dump(common, dtb)
            qmp = self.socket_name("qmp")
            con = self.socket_name("con")
            self.process = watch_guest(subprocess.Popen(common + [
                "-no-reboot", "-dtb", str(dtb), "-kernel", str(build / "kernel.kern"),
                "-initrd", str(build / initrd), "-append", KERNEL_CMDLINE,
                "-qmp", f"unix:{qmp},server=on,wait=off",
                "-chardev", f"socket,id=con,path={con},server=on,wait=off,"
                f"logfile={output}/serial.log", "-serial", "chardev:con"],
                cwd=self.sockets, stdout=subprocess.DEVNULL, stderr=self.transcript),
                limit=os.environ.get("DESKTOP_TEST_GUARD"))
            self.serial = self.connect("con")
            self.serial.settimeout(0.2)
            self.reader = threading.Thread(target=self.read_console, daemon=True)
            self.reader.start()
            self.open_qmp()
            self.wait_log("login:")
            self.serial.sendall(b"root\n")
            self.wait_log("/ # ")
            self.command(
                "test \"$(tr ' ' '\\n' </proc/cmdline | "
                "grep -c '^usb_gadget_functions=adb$')\" = 1"
            )
        except BaseException:
            self.close()
            raise

    @staticmethod
    def socket_name(name):
        # QEMU and connect() use this basename from the socket directory, so
        # the length of the build path cannot reach sockaddr_un.sun_path.
        size = len(os.fsencode(name)) + 1
        if size > SUN_PATH_MAX:
            raise ValueError(
                f"UNIX socket path {name!r} needs {size} bytes, but sun_path "
                f"allows at most {SUN_PATH_MAX} including the terminator")
        return name

    def connect(self, name):
        name = self.socket_name(name)
        previous = os.open(".", os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.chdir(self.sockets)
            for wait in Wait(f"QEMU socket {name}").poll(self.wait_diagnostics):
                self.check_running()
                sock = socket.socket(socket.AF_UNIX)
                sock.settimeout(wait.check(self.wait_diagnostics()))
                try:
                    sock.connect(name)
                    return sock
                except (FileNotFoundError, ConnectionRefusedError):
                    sock.close()
                    time.sleep(0.05)
                except TimeoutError:
                    sock.close()
                    wait.fail(self.wait_diagnostics())
        finally:
            os.fchdir(previous)
            os.close(previous)



    def record(self, data):
        text = data.decode(errors="replace")
        self.history += text
        self.transcript.write(text)
        self.transcript.flush()

    def read_console(self):
        while not self.stopping.is_set():
            try:
                data = self.serial.recv(65536)
                if not data:
                    return
                try:
                    self.record(data)
                except Exception as error:
                    self.record_error = error
            except socket.timeout:
                pass
            except OSError:
                return



    def call(self, path, method, value=None):
        args = "" if value is None else " " + shlex.quote(json.dumps(value))
        sequence = self.sequence + 1
        begin = f"__{self.COMMAND_PREFIX}_JSON_{sequence}_BEGIN__"
        end = f"__{self.COMMAND_PREFIX}_JSON_{sequence}_END__"
        output = self.command(
            f"printf '%s\\n' {begin}; busctl --json --timeout 300000 "
            f"call {path} {method}{args}; printf '%s\\n' {end}")
        stop = output.rfind(end)
        start = output.rfind(begin, 0, stop) if stop >= 0 else -1
        if start < 0 or stop < 0:
            raise RuntimeError(output)
        payload = output[start + len(begin):stop]
        payload = CONSOLE_RECORD.sub("", payload)
        payload = payload.strip("\r\n")
        reply = re.search(r"\{\"status\":.*", payload, re.S)
        if not reply:
            raise RuntimeError(output)
        try:
            return json.loads(reply[0])["value"]
        except json.JSONDecodeError as error:
            raise RuntimeError(output) from error

    def click(self, x, y):
        self.control("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": x * 32767 // (self.width - 1)}},
            {"type": "abs", "data": {"axis": "y", "value": y * 32767 // (self.height - 1)}},
            {"type": "btn", "data": {"down": True, "button": "left"}}]})
        time.sleep(0.1)
        self.control("input-send-event", {"events": [
            {"type": "btn", "data": {"down": False, "button": "left"}}]})
        time.sleep(0.5)

    def screenshot(self, name):
        path = self.output / f"{name}.ppm"
        self.control("screendump", {"filename": str(path)})
        data = path.read_bytes()
        header = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", data)
        assert header and int(header[1]) == self.width and int(header[2]) == self.height
        pixels = data[header.end():]
        assert max(pixels) - min(pixels) > 80, (name, "blank screen")
        return path

    def wait_painted(self, name):
        for _ in Wait(f'painted Bus Manager frame {name}').poll(self.wait_diagnostics):
            self.check_running()
            path = self.screenshot(name)
            data = path.read_bytes()
            header = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", data)
            pixels = data[header.end():]
            colors = set()
            for y in range(self.height // 6, self.height * 5 // 6, 20):
                for x in range(self.width // 16, self.width * 15 // 16,
                               max(8, self.width // 30)):
                    offset = (y * self.width + x) * 3
                    colors.add(pixels[offset:offset + 3])
            if len(colors) > 8:
                return path
            time.sleep(0.1)

    def clear_trace(self):
        self.command(f": > {TRACE}")

    def trace(self):
        return self.command(f"cat {TRACE} 2>/dev/null || true")

    def wait_trace(self, pattern):
        for _ in Wait(f'Bus Manager trace {pattern!r}').poll(self.wait_diagnostics):
            text = self.trace()
            if re.search(pattern, text):
                return text
            time.sleep(0.1)

    def select_row(self, x, y, pattern):
        """Click down the tree around y until the wanted row's selection is traced.

        The rows appear only once the deferred listing is in, below the search
        field and the breadcrumbs, so their height is not assumed.
        """
        for _ in Wait(f'Bus Manager row {pattern!r}').poll(self.wait_diagnostics):
            for offset in range(-80, 140, 20):
                self.click(x, y + offset)
                text = self.trace()
                if re.search(pattern, text):
                    return text

    def open_method(self, tab, row, pattern):
        """Open a method of the already selected path once its row is listed."""
        for _ in Wait(f'Bus Manager method {pattern!r}').poll(self.wait_diagnostics):
            self.click(*tab)
            self.click(*row)
            text = self.trace()
            if re.search(pattern, text):
                return text

    def client_origin(self):
        """Where the compositor put the Bus Manager surface on the screen."""
        text = self.command("busctl --json get /desktop/wm/0 Scene")
        scene = next(line for line in text.splitlines() if line.startswith('{"version":'))
        rect = next(task["rect"] for task in json.loads(scene)["value"]["tasks"]
                    if task["title"] == "Bus Manager")
        return rect["x"], rect["y"]

    def select_no_argument(self, trace):
        """Pick the None chip and return where the Call action is afterwards.

        Dialog coordinates are traced relative to the client surface, and
        hiding the argument field resizes the dialog, so both are read anew.
        """
        left, top = self.client_origin()
        pattern = r"dialog kind=call x=(\d+) y=(\d+) width=(\d+) height=(\d+) "
        x, y, _, _ = (int(value) for value in re.findall(pattern, trace)[-1])
        self.click(left + x + 33, top + y + 15)
        trace = self.wait_trace(rf"argument type=0\s+{pattern}")
        x, y, width, height = (int(value) for value in re.findall(pattern, trace)[-1])
        return left + x + width - 36, top + y + height + 40

    def launch(self, filter_text):
        self.clear_trace()
        start = len(self.history)
        self.command(f"BUSMGR_TRACE={TRACE} busmgr --filter={shlex.quote(filter_text)} &")
        self.wait_log("lvgl-app: first present Bus Manager", start)
        # The session logs stdout at INFO and stderr at ERROR: a program that
        # came up belongs on the first, or every start reads as a failure.
        for line in self.history[start:].splitlines():
            if re.search(r"desktop-shell: launch .* pid \d+$|"
                         r"lvgl-app: (created|built|first present) ", line):
                assert " ERROR: " not in line, line

    def stop_app(self):
        self.command(
            "killall -KILL busmgr 2>/dev/null || true; wait 2>/dev/null || true")

    def desktop(self):
        self.command("busctl --timeout 300000 wait /desktop/session Continue")
        self.call("/desktop/session", "Continue")
        for _ in Wait('desktop shown').poll(self.wait_diagnostics):
            result = self.command("busctl --json get /desktop/session DesktopShown")
            if '"value":1' in result:
                self.command("while pidof bootmenu >/dev/null; do sleep 1; done; true")
                return
            time.sleep(0.2)

    def poweroff(self):
        if self.record_error is not None:
            raise AssertionError(f"console recording failed: {self.record_error}")
        if not self.reader or not self.reader.is_alive():
            raise AssertionError("console reader stopped before poweroff")
        self.serial.sendall(b"esysctl poweroff\n")
        wait_process(self.process, "desktop shutdown completes")
        assert self.process.returncode == 0
        wait_thread(self.reader, "console EOF after desktop shutdown", self.wait_diagnostics)
        if self.record_error is not None:
            raise AssertionError(f"console recording failed: {self.record_error}")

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
        if self.transcript:
            self.transcript.close()
        if self.sockets:
            shutil.rmtree(self.sockets, ignore_errors=True)


def check_dialog(text, kind, screen_width, screen_height):
    matches = list(re.finditer(
        rf"dialog kind={kind} x=(-?\d+) y=(-?\d+) width=(\d+) height=(\d+) "
        rf"screen=(\d+),(\d+)", text))
    assert matches, text
    match = matches[-1]
    x, y, width, height, sw, sh = (int(value) for value in match.groups())
    assert sw <= screen_width and sh <= screen_height, match.group(0)
    assert x >= 0 and y >= 0, match.group(0)
    assert x + width <= min(sw, screen_width), match.group(0)
    assert y + height <= min(sh, screen_height), match.group(0)
    assert width <= sw * 92 // 100 + 2, match.group(0)
    return width, height


def harness_selftest(output):
    class Process:
        def __init__(self):
            self.terminations = 0

        def poll(self):
            return None if not self.terminations else -15

        def terminate(self):
            self.terminations += 1

        def kill(self):
            self.terminations += 1

        def wait(self, timeout=None):
            return 0

    class Wire:
        def __init__(self):
            self.buffer = b""
            self.greeted = False
            self.request = {}

        def settimeout(self, value):
            pass

        def sendall(self, data):
            if data.startswith(b"{"):
                self.request = json.loads(data)

        def makefile(self, mode, buffering=0):
            return self

        def readline(self):
            return b'{"return":{}}\n'

        def write(self, data):
            self.sendall(data)

        def read(self, count):
            if not self.buffer:
                if not self.greeted:
                    self.buffer = b'{"QMP":{}}\n'
                    self.greeted = True
                else:
                    self.buffer = json.dumps({"return": {}, "id": self.request.get("id")}).encode() + b"\n"
            result, self.buffer = self.buffer[:count], self.buffer[count:]
            return result

        def close(self):
            pass

    def fail(self, *args, **kwargs):
        raise TimeoutError("injected startup failure")

    saved = (subprocess.Popen, subprocess.run, Desktop.connect,
             Desktop.wait_log, Desktop.read_console)
    subprocess.run = lambda *args, **kwargs: subprocess.CompletedProcess(args[0], 0)
    Desktop.read_console = lambda self: time.sleep(0.01)
    output.mkdir(parents=True, exist_ok=True)
    try:
        for stage in ("connect", "login"):
            process = Process()
            subprocess.Popen = lambda *args, _process=process, **kwargs: _process
            Desktop.connect = fail if stage == "connect" else (lambda self, name: Wire())
            Desktop.wait_log = fail if stage == "login" else saved[3]
            try:
                Desktop(Path(".").resolve(), output)
            except TimeoutError:
                pass
            else:
                raise AssertionError(f"a failed {stage} did not raise")
            assert process.terminations, f"a failed {stage} left QEMU running"
            assert not list(output.glob("sockets-*")), \
                f"a failed {stage} left socket scratch files"
    finally:
        (subprocess.Popen, subprocess.run, Desktop.connect,
         Desktop.wait_log, Desktop.read_console) = saved
    try:
        Desktop.socket_name("q" * SUN_PATH_MAX)
    except ValueError as error:
        assert "sun_path" in str(error), error
    else:
        raise AssertionError("an overlong UNIX socket name was accepted")
    framed = (
        "command echo __BUSMGR_JSON_1_BEGIN__; "
        "[    1.0] INFO: bootlogo: interrupt\n"
        "__BUSMGR_JSON_1_BEGIN__\n"
        "{\"status\":0,\"value\":null}\n"
        "__BUSMGR_JSON_1_END__\n"
        "__BUSMGR_1__:0"
    )
    begin = "__BUSMGR_JSON_1_BEGIN__"
    end = "__BUSMGR_JSON_1_END__"
    match = re.search(
        r"(?m)^" + re.escape(begin) + r"\r?\n(.*?)\r?\n" +
        re.escape(end) + r"\r?$", framed, re.S)
    assert match and json.loads(CONSOLE_RECORD.sub("", match[1])) == {
        "status": 0, "value": None
    }, framed
    print("PASS: a failed startup stops QEMU and removes its scratch files", flush=True)


def run_desktop(build, output):
    guest = None
    try:
        guest = Desktop(build, output)
        guest.desktop()
        for command in ("busctl --self-test", "busmgr --self-test"):
            result = guest.command(command)
            assert re.search(r"selftest: \d+ passed, 0 failed", result), result
        print("PASS: shared formatter and inspector model regressions", flush=True)

        guest.launch("/desktop/session")
        guest.wait_painted("desktop-open")
        guest.wait_trace(r"build path=\S* mobile=0")
        screen_width, screen_height = guest.width, guest.height
        guest.select_row(120, 230, r"selected path=/desktop/session name= kind=0")
        guest.wait_trace(r"property-preview path=/desktop/session name=DesktopShown value=1")
        guest.clear_trace()
        guest.command("busctl set /desktop/session DesktopShown 0")
        guest.wait_trace(r"property-preview path=/desktop/session name=DesktopShown value=0")
        guest.command("busctl set /desktop/session DesktopShown 1")
        guest.wait_trace(r"property-preview path=/desktop/session name=DesktopShown value=1")
        guest.click(500, 290)
        trace = guest.wait_trace(r"value path=/desktop/session name=DesktopShown")
        assert "value-body request=0 1" in trace, trace
        check_dialog(trace, "value", screen_width, screen_height)
        guest.screenshot("desktop-value")
        print("PASS: selected object and viewed its property value", flush=True)
        guest.stop_app()

        guest.launch("ipcbus")
        guest.wait_painted("desktop-methods")
        # /bus is selected by default, and the filter leaves its row out of the tree.
        trace = guest.open_method((586, 230), (500, 372), r"method path=/bus name=ListPage")
        screen_width, screen_height = guest.width, guest.height
        check_dialog(trace, "call", screen_width, screen_height)
        guest.screenshot("desktop-call")
        button = guest.select_no_argument(trace)
        guest.screenshot("desktop-call-none")
        guest.click(*button)
        trace = guest.wait_trace(r"call request=\d+ path=/bus name=ListPage result=0")
        request = re.search(r"call request=(\d+)", trace)
        assert request, trace
        trace = guest.wait_trace(rf"reply request={request[1]} kind=1 status=0")
        length = re.search(rf"reply request={request[1]} kind=1 status=0 length=(\d+)", trace)
        assert length and int(length[1]) > 1024, trace
        view = re.search(rf"call-view request={request[1]} box=(\d+) content=(\d+)", trace)
        assert view and int(view[2]) > int(view[1]), trace
        assert f"reply-body request={request[1]}" in trace
        assert '"entries"' in trace and '"next"' in trace, trace
        guest.screenshot("desktop-reply")
        print("PASS: submitted a method call and displayed its full long reply", flush=True)
        guest.stop_app()

        unique = f"busmgr-e2e-{os.getpid()}-{int(time.time())}"
        # confd publishes changes on a channel of the namespace that was written.
        namespace = guest.call("/system/config", "CurrentNamespace")["name"]
        source = f"/system/config/ns/{namespace.encode().hex()}"
        guest.launch(source)
        guest.wait_painted("desktop-channels")
        guest.select_row(120, 230, rf"selected path={source} name= kind=0")
        guest.click(744, 230)
        guest.click(500, 300)
        guest.wait_trace(rf"channel path={source} name=Changed listening=1")
        guest.click(900, 230)
        guest.command(
            "busctl call /system/config Set "
            + shlex.quote(json.dumps({"path": f"/{unique}", "value": unique}))
        )
        guest.wait_trace(rf"event .*{re.escape(unique)}")
        guest.screenshot("desktop-event")
        print("PASS: subscribed to a channel and logged its unique live payload", flush=True)
        guest.stop_app()
        guest.poweroff()
    finally:
        if guest:
            guest.close()


def run_mobile(build, output):
    guest = None
    try:
        guest = Desktop(build, output, width=480, height=800)
        guest.desktop()
        guest.launch("ListPage")
        guest.wait_painted("mobile-tree")
        trace = guest.wait_trace(r"build path=\S* mobile=1")
        screen = re.search(r"screen=\d+,\d+ tree=(\d+),(\d+)", trace)
        assert screen, trace
        tree_width = int(screen[1])
        screen_width, screen_height = guest.width, guest.height
        assert abs(tree_width - screen_width) <= 2, trace
        guest.select_row(150, 185, r"selected path=/bus name= kind=0")
        guest.click(175, 183)
        guest.click(190, 327)
        trace = guest.wait_trace(r"method path=/bus name=ListPage")
        width, height = check_dialog(trace, "call", screen_width, screen_height)
        assert width >= screen_width * 80 // 100, trace
        assert height < screen_height, trace
        guest.screenshot("mobile-dialog")
        button = guest.select_no_argument(trace)
        guest.screenshot("mobile-dialog-none")
        guest.click(*button)
        trace = guest.wait_trace(r"call request=\d+ path=/bus name=ListPage result=0")
        request = re.search(r"call request=(\d+)", trace)
        assert request, trace
        guest.wait_trace(rf"reply request={request[1]} kind=1 status=0")
        guest.screenshot("mobile-reply")
        print("PASS: mobile tree uses the full width and its dialog stays on screen",
              flush=True)
        guest.stop_app()
        guest.poweroff()
    finally:
        if guest:
            guest.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", default=os.environ.get("O", "build-codex"))
    parser.add_argument("--output")
    parser.add_argument("--desktop-only", action="store_true")
    parser.add_argument("--mobile-only", action="store_true")
    args = parser.parse_args()
    build = Path(args.build).resolve()
    output = Path(args.output).resolve() if args.output else Path(
        build / "busmgr-desktop")
    output.mkdir(parents=True, exist_ok=True)
    try:
        harness_selftest(output)
        if not args.mobile_only:
            desktop = output / "desktop"
            desktop.mkdir()
            run_desktop(build, desktop)
        if not args.desktop_only:
            mobile = output / "mobile"
            mobile.mkdir()
            run_mobile(build, mobile)
    finally:
        print(f"artifacts: {output}", flush=True)


if __name__ == "__main__":
    main()
