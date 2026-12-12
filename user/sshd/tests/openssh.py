#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run on the build host through aux-slot; all artifacts stay below O."""
import base64
import concurrent.futures
import json
import os
from pathlib import Path
import re
import select
import shlex
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

import paramiko


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "utils"))
from qemu_env import capture_guest_cpu, default_guest_cpu
from test_wait import Wait
REQUESTED_CPU = capture_guest_cpu()
OUT = Path(os.environ.get("O", ROOT / "build-codex")).resolve()
if sys.argv[1:] not in ([], ["--service"], ["--large"], ["--standalone"]):
    raise SystemExit("usage: openssh.py [--service|--large|--standalone]")
service_mode = sys.argv[1:] == ["--service"]
large_mode = sys.argv[1:] == ["--large"]
standalone_mode = sys.argv[1:] == ["--standalone"]
WORK = OUT / ("sshd-service-tests" if service_mode else "sshd-large-tests" if large_mode
              else "sshd-standalone-tests" if standalone_mode else "sshd-tests")
WORK.mkdir(parents=True, exist_ok=True)
passed = 0
accel = os.environ.get("QEMU_ACCEL") or "kvm"


def run(args, **kwargs):
    return subprocess.run(args, check=True, capture_output=True, timeout=90, **kwargs)


def check(ok, name):
    global passed
    if not ok:
        raise AssertionError(name)
    passed += 1
    print("ok:", name, flush=True)


def wait_socket(path, process):
    for _ in range(300):
        if process.poll() is not None:
            raise RuntimeError("QEMU exited before its console was ready")
        try:
            s = socket.socket(socket.AF_UNIX)
            s.connect(str(path))
            s.setblocking(False)
            return s
        except OSError:
            s.close()
            time.sleep(.1)
    raise TimeoutError(path)


for name, kind in (("ed25519", "ed25519"), ("rsa", "rsa"), ("unknown", "ed25519")):
    key = WORK / name
    if not key.exists():
        run(["ssh-keygen", "-q", "-t", kind, "-N", "", "-f", str(key)])
fixture = WORK / "root"
if fixture.exists():
    shutil.rmtree(fixture)
(fixture / ".ssh").mkdir(parents=True, exist_ok=True)
(fixture / ".ssh").chmod(0o700)
(fixture / ".ssh/authorized_keys").write_bytes(
    (WORK / "ed25519.pub").read_bytes() + (WORK / "rsa.pub").read_bytes())
(fixture / ".ssh/authorized_keys").chmod(0o600)
(fixture / "home/tester/.ssh").mkdir(parents=True, exist_ok=True)
(fixture / "home/tester").chmod(0o700)
(fixture / "home/tester/.ssh").chmod(0o700)
shutil.copyfile(fixture / ".ssh/authorized_keys", fixture / "home/tester/.ssh/authorized_keys")
(fixture / "home/tester/.ssh/authorized_keys").chmod(0o600)
(fixture / "sshd-passwd").write_text(
    "root::0:0:root:/:/bin/sh\ntester::1001:1001:SSH test:/home/tester:/bin/sh\n"
    "other::1002:1002:Other test:/home/other:/bin/sh\n"
    # The system service accounts of kernel/fs/kifs/contents.h: this file
    # replaces it, and the boot's service units name them.
    "deviced:x:986:986:Device service:/:/bin/false\n"
    "modemd:x:991:991:Modem service:/:/bin/false\n"
    "dnsd:x:992:992:DNS service:/:/bin/false\n"
    "dhcpd:x:993:993:DHCP service:/:/bin/false\n"
    "ntpd:x:994:994:Network time service:/:/bin/false\n"
    "sshd:x:987:987:SSH pre-authentication:/:/bin/false\n")
(fixture / "sshd-group").write_text(
    "tester:x:1001:\nstaff:x:2000:tester\n"
    "modemd:x:991:\ndnsd:x:992:\ndhcpd:x:993:\nntpd:x:994:\n"
    "deviced:x:986:\nsshd:x:987:\n")
(fixture / "etc").mkdir(exist_ok=True)
shutil.copyfile(fixture / "sshd-passwd", fixture / "etc/passwd")
shutil.copyfile(fixture / "sshd-group", fixture / "etc/group")
(fixture / "sshd-standalone.sh").write_text(
    "/bin/confd > /confd-test.log 2>&1 &\n"
    "/bin/busctl --timeout 300000 wait /system/secrets Initialize || exit 1\n"
    "/sshd-session-test setup-fixture-link || exit 1\n"
    "/bin/sshd -f /sshd-test.conf > /sshd-test.log 2>&1 &\n")
(fixture / "sshd-test.conf").write_text(
    "Port 22\nHostKeyDirectory /var/lib/sshd\nPermitRootLogin yes\nRekeyLimit "
    + ("1073741824\n" if large_mode else "1048576\n"))
(fixture / "sshd-test.conf").chmod(0o600)
(fixture / "sshd-chroot.conf").write_text(
    "Port 22\nHostKeyDirectory /var/lib/sshd\nPermitRootLogin yes\n"
    "ChrootDirectory /srv/sshd-root\n")
(fixture / "sshd-chroot.conf").chmod(0o600)
shutil.copyfile(OUT / "user/ktests.stripped.elf", fixture / "ktests")
(fixture / "ktests").chmod(0o755)
(fixture / "sshd-session-test").symlink_to("ktests")
(fixture / "ktest").symlink_to("ktests")
shutil.copyfile(ROOT / "user/sshd/tests/askpass.sh", WORK / "askpass")
(WORK / "askpass").chmod(0o700)
with (WORK / "root.cpio").open("wb") as archive:
    if os.environ.get("SSH_TEST_INITRAMFS"):
        archive.write(Path(os.environ["SSH_TEST_INITRAMFS"]).read_bytes())
    subprocess.run("find . -mindepth 1 | sort | cpio -o --quiet -H newc --owner=0:0",
                   shell=True, cwd=fixture, stdout=archive, check=True)
with socket.socket() as probe:
    probe.bind(("127.0.0.1", 0))
    port = probe.getsockname()[1]
console_dir = tempfile.mkdtemp(prefix="aux-sshd-")
console = Path(console_dir) / "console"
machine = [os.environ.get("QEMU", "qemu-system-aarch64"), "-machine", "virt,virtualization=off",
           "-accel", accel,
           "-cpu", default_guest_cpu(accel, REQUESTED_CPU), "-smp",
           os.environ.get("QEMU_SMP", "4"), "-m", "1024",
           "-display", "none", "-no-reboot", "-device", "virtio-rng-pci"]
run(machine + ["-machine", f"dumpdtb={WORK / 'virt.dtb'}"])
run(["dtc", "-I", "dtb", "-O", "dtb", "-o", str(WORK / "virt.dtb"), str(WORK / "virt.dtb")])
qemu_log = (WORK / "qemu.log").open("wb")
qemu = subprocess.Popen(machine + [
    "-kernel", str(OUT / "kernel.kern"), "-dtb", str(WORK / "virt.dtb"),
    "-initrd", str(WORK / "root.cpio"), "-append",
    ("loglevel=6" if service_mode else "rdinit=/bin/sh" if standalone_mode
     else "rdinit=/bin/sh init.core_wait=0")
    + " usb_gadget_functions=adb",
    "-netdev", f"user,id=net,hostfwd=tcp:127.0.0.1:{port}-:22",
    "-device", "virtio-net-pci,netdev=net", "-chardev",
    f"socket,id=con,path={console},server=on,wait=off,logfile={WORK / 'serial.log'}",
    "-serial", "chardev:con"], stdout=qemu_log, stderr=qemu_log)
serial = None
counter = 0


def wait_shell_prompt(timeout=90):
    data = bytearray()
    limit = time.monotonic() + timeout
    while time.monotonic() < limit:
        if not select.select([serial], [], [], 1)[0]:
            continue
        chunk = serial.recv(65536)
        if not chunk:
            raise RuntimeError("console disconnected before the shell prompt")
        data.extend(chunk)
        if re.search(rb"(?:^|[\r\n])[^\r\n]+: / # $", data):
            return
    raise TimeoutError("guest shell prompt not ready\n" + data.decode(errors="replace"))


def shell(command, timeout=90):
    global counter
    counter += 1
    marker = f"__SSH_TEST_{counter}__"
    separator = " " if command.rstrip().endswith("&") else "; "
    serial.sendall((command + separator + "echo " + marker + ":$?\n").encode())
    data = bytearray()
    limit = time.monotonic() + timeout
    while time.monotonic() < limit:
        if not select.select([serial], [], [], 1)[0]:
            continue
        chunk = serial.recv(65536)
        if not chunk:
            raise RuntimeError("console disconnected")
        data.extend(chunk)
        text = data.decode(errors="replace").replace("\r", "")
        result = re.search(r"\n" + marker + r":(\d+)\n", text)
        if result:
            if int(result[1]):
                raise AssertionError(command + "\n" + text)
            return text
    raise TimeoutError(command + "\n" + data.decode(errors="replace"))


options = ["-F", "/dev/null", "-o", "StrictHostKeyChecking=no", "-o",
           "UserKnownHostsFile=/dev/null", "-o", "ConnectTimeout=10", "-o",
           "IdentitiesOnly=yes", "-o", "BatchMode=yes"]


def ssh(command, key="ed25519", extra=(), expected=0, user="root"):
    args = ["ssh", *options, "-i", str(WORK / key), "-p", str(port),
            *extra, user + "@127.0.0.1", command]
    p = subprocess.run(args, capture_output=True, timeout=90)
    (WORK / "client.log").open("ab").write(p.stderr)
    if p.returncode != expected:
        raise AssertionError(f"{args}: {p.returncode}\n{p.stderr.decode(errors='replace')}")
    return p.stdout


def connect(password=None, user="root", key=None):
    c = paramiko.SSHClient()
    c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    try:
        auth = {"key_filename": str(WORK / key)} if key else {"password": password}
        c.connect("127.0.0.1", port, user, **auth, look_for_keys=False,
                  allow_agent=False, timeout=10, auth_timeout=20)
    except BaseException:
        c.close()
        raise
    return c


def execute(client, command):
    _, stdout, stderr = client.exec_command(command)
    channel = stdout.channel
    channel.settimeout(30)
    out = bytearray()
    err = bytearray()
    deadline = time.monotonic() + 30
    while True:
        if channel.recv_ready():
            out.extend(channel.recv(65536))
        if channel.recv_stderr_ready():
            err.extend(channel.recv_stderr(65536))
        if (channel.exit_status_ready() and not channel.recv_ready()
                and not channel.recv_stderr_ready()):
            break
        if time.monotonic() >= deadline:
            raise TimeoutError(f"SSH command timed out: {command}")
        time.sleep(0.01)
    check(channel.recv_exit_status() == 0, "SSH command completed: " + command)
    return bytes(out) + bytes(err)


def worker_status(client):
    """The status of the sshd worker that serves a session: the process that started its shell."""
    parent = re.search(rb"(?m)^PPid:\t(\d+)$", execute(client, "cat /proc/$$/status"))
    check(parent is not None, "the shell of a session names its parent")
    return ssh("cat /proc/" + parent[1].decode() + "/status")


def check_worker_roles(expected):
    """What each account's worker still holds while it serves that account: expected pairs an account with a pattern."""
    for account, pattern in expected:
        client = connect(user=account, key="ed25519")
        try:
            status = worker_status(client)
        finally:
            client.close()
        check(re.search(rb"(?m)^" + pattern + rb"$", status) is not None,
              f"the sshd worker of a {account} session shows {pattern.decode()}: " + repr(status[-300:]))


def wait_listener():
    deadline = time.monotonic() + 90
    probe = None
    banner = bytearray()
    boot = bytearray()
    wait = Wait("complete SSH listener banner")
    try:
        while True:
            wait.check({"qemu_pid":qemu.pid,"returncode":qemu.poll(),
                        "banner":bytes(banner),"console_tail":bytes(boot[-1024:])})
            if qemu.poll() is not None:
                raise RuntimeError("QEMU stopped before the SSH listener was ready")
            if probe is None:
                try:
                    probe = socket.create_connection(("127.0.0.1", port), timeout=1)
                    probe.setblocking(False)
                except OSError:
                    probe = None
            readable = select.select([serial] + ([probe] if probe else []), [], [], .1)[0]
            if serial in readable:
                chunk = serial.recv(65536)
                if not chunk:
                    raise RuntimeError("console disconnected before SSH listener readiness")
                boot.extend(chunk)
                if b"PANIC" in boot or b"Unhandled CPU Exception" in boot:
                    raise RuntimeError("kernel failed during SSH listener startup")
                deadline = time.monotonic() + 90
            if probe in readable:
                try:
                    chunk = probe.recv(256)
                except ConnectionResetError:
                    chunk = b""
                if not chunk:
                    probe.close()
                    probe = None
                    banner.clear()
                else:
                    banner.extend(chunk)
                    deadline = time.monotonic() + 90
                    if b"\n" in banner:
                        if not banner.startswith(b"SSH-2.0-"):
                            raise RuntimeError("unexpected SSH listener banner")
                        return
            if time.monotonic() >= deadline:
                raise TimeoutError("SSH listener stopped making startup progress")
    finally:
        if probe is not None:
            probe.close()


def rejected(payload):
    padding = 8 - (len(payload) + 5) % 8
    if padding < 4:
        padding += 8
    wire = struct.pack(">IB", len(payload) + padding + 1, padding) + payload + bytes(padding)
    with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
        s.sendall(b"SSH-2.0-protocol-test\r\n" + wire)
        try:
            banner = b""
            while not banner.endswith(b"\n"):
                byte = s.recv(1)
                if not byte:
                    return False
                banner += byte
            if not banner.startswith(b"SSH-2.0-"):
                return False
            while s.recv(4096):
                pass
            return True
        except ConnectionResetError:
            return True
        except TimeoutError:
            return False


def interrupted(number, frame):
    raise TimeoutError("SSH integration test interrupted")


signal.signal(signal.SIGTERM, interrupted)
try:
    serial = wait_socket(console, qemu)
    if not service_mode:
        wait_shell_prompt()
        text = shell("/bin/sh -c 'sleep 30 & echo ORPHAN_PID:$!'", timeout=10)
        orphan = re.search(r"\nORPHAN_PID:(\d+)\n", text.replace("\r", ""))
        if not orphan:
            raise AssertionError("background child PID missing: " + text)
        shell("kill -0 " + orphan[1] + " && kill " + orphan[1])
        text = shell("wait " + orphan[1] + "; echo ADOPTED_STATUS:$?")
        check(f"\nADOPTED_STATUS:{128 + signal.SIGTERM}\n" in text.replace("\r", ""),
              "direct wait retains the adopted child's signal status")
        check(True, "console foreground wait excludes adopted background children")
        text = shell("/bin/sh -c 'sleep 1; kill -STOP $$; exit 3' | "
                     "/bin/sh -c 'exit 7'; echo STOPPED:$?")
        check(f"\nSTOPPED:{128 + signal.SIGSTOP}\n" in text.replace("\r", ""),
              "console returns control when a pipeline member stops")
        text = shell("fg; echo RESUMED:$?")
        check("\nRESUMED:7\n" in text.replace("\r", ""),
              "resumed pipeline preserves the completed last member status")
        text = shell("/bin/sh -c 'kill -STOP $$; kill -STOP $$; exit 3' | "
                     "/bin/sh -c 'sleep 1; echo LAST_DONE; exit 7'; echo FIRST_STOP:$?")
        clean = text.replace("\r", "")
        check("\nLAST_DONE\n" in clean
              and f"\nFIRST_STOP:{128 + signal.SIGSTOP}\n" in clean
              and clean.index("\nLAST_DONE\n") < clean.index("\nFIRST_STOP:"),
              "foreground stop waits for the other pipeline member to finish")
        text = shell("fg; echo SECOND_STOP:$?", timeout=10)
        check(f"\nSECOND_STOP:{128 + signal.SIGSTOP}\n" in text.replace("\r", ""),
              "fg preserves a job that immediately stops again")
        text = shell("bg; wait; echo REPEATED_EXIT:$?", timeout=10)
        check("\nREPEATED_EXIT:7\n" in text.replace("\r", ""),
              "bg and wait preserve the completed last status after repeated stops")
        text = shell("/bin/sh -c 'kill -STOP $$; sleep 1; exit 3' | "
                     "/bin/sh -c 'kill -STOP $$; kill -STOP $$; exit 7' & echo BG_PID:$!")
        background = re.search(r"\nBG_PID:(\d+)\n", text.replace("\r", ""))
        if not background:
            raise AssertionError("background pipeline PID missing: " + text)
        text = shell("wait " + background[1] + "; echo BG_STOP1:$?", timeout=10)
        check(f"\nBG_STOP1:{128 + signal.SIGSTOP}\n" in text.replace("\r", ""),
              "wait retains a background pipeline whose members stop during startup")
        text = shell("bg; wait " + background[1] + "; echo BG_STOP2:$?", timeout=10)
        check(f"\nBG_STOP2:{128 + signal.SIGSTOP}\n" in text.replace("\r", ""),
              "bg resumes all members and wait handles another stop")
        text = shell("bg; wait " + background[1] + "; echo BG_EXIT:$?", timeout=10)
        check("\nBG_EXIT:7\n" in text.replace("\r", ""),
              "repeated bg and wait return the background pipeline's last status")
        text = shell("rm -f /tmp/sh-first-exited; "
                     "/bin/sh -c 'sleep 1; echo FIRST_DONE > /tmp/sh-first-exited; exit 3' | "
                     "/bin/sh -c 'kill -STOP $$; exit 9'; echo LAST_STOP:$?; "
                     "cat /tmp/sh-first-exited")
        check(f"\nLAST_STOP:{128 + signal.SIGSTOP}\n" in text.replace("\r", "")
              and "\nFIRST_DONE\n" in text.replace("\r", ""),
              "a stopped last member remains tracked while the first exits")
        text = shell("fg; echo LAST_EXIT:$?", timeout=10)
        check("\nLAST_EXIT:9\n" in text.replace("\r", ""),
              "fg returns the last member's later exit status")
    if standalone_mode:
        shell("/bin/sh /sshd-standalone.sh")
        wait_listener()
        check(b"/sessions/" not in ssh("cat /proc/self/cgroup"),
              "standalone SSH has no esysmgr scope")
        shell("chown -R 1001:1001 /home/tester")
        check_worker_roles([("tester", rb"AuxRole:\tnone")])
        for closing in ("transport", "channel", "exit"):
            client = paramiko.SSHClient()
            client.set_missing_host_key_policy(paramiko.AutoAddPolicy())
            pids = []
            try:
                client.connect("127.0.0.1", port, "root", key_filename=str(WORK / "ed25519"),
                               look_for_keys=False, allow_agent=False, timeout=10)
                channel = client.get_transport().open_session()
                channel.settimeout(10)
                marker = "/standalone-hup-" + closing
                kind = "tree-exit" if closing == "exit" else "tree"
                channel.exec_command("exec /sshd-session-test " + kind + " " + marker)
                pids = [int(pid) for pid in channel.makefile("rb").readline().split()]
                check(len(pids) == 3, closing + " forks detached descendants")
                before = 0
                if closing == "transport":
                    message = paramiko.Message()
                    message.add_byte(b"\x62")
                    message.add_int(channel.remote_chanid)
                    message.add_string("signal")
                    message.add_boolean(True)
                    message.add_string("HUP")
                    channel._event_pending()
                    client.get_transport()._send_user_message(message)
                    channel._wait_for_event()
                    before = ssh("sleep 1; cat " + marker).count(b"HUP\n")
                    check(before > 0, "SSH signal delivers HUP to the process group")
                    client.close()
                elif closing == "channel":
                    channel.close()
                else:
                    check(channel.recv_exit_status() == 0, "the standalone leader exits normally")
                time.sleep(1)
                check(ssh("cat " + marker).count(b"HUP\n") > before,
                      closing + " delivers HUP before KILL")
                check(ssh(f"kill -0 {pids[1]} && kill -0 {pids[2]}") == b"",
                      closing + " leaves detached descendants to their owner")
                status = ssh(f"cat /proc/{pids[1]}/status /proc/{pids[2]}/status")
                check(len(re.findall(rb"(?m)^State:", status)) == 2
                      and not re.search(rb"(?m)^State:\s+Z", status),
                      closing + " leftovers are live processes")
            finally:
                client.close()
                if len(pids) == 3:
                    ssh("kill -KILL " + " ".join(str(pid) for pid in pids) + " 2>/dev/null || true")
        print(f"sshd standalone OpenSSH: {passed} checks, 0 failures", flush=True)
        raise SystemExit(0)
    if service_mode:
        wait_listener()
        # nothing reads the console from here on and QEMU stalls the guest once a connected client stops draining it
        serial.close()
        serial = None
        check(ssh("echo SERVICE_OK").strip() == b"SERVICE_OK", "default esysmgr SSH login")
        check(ssh("/bin/role-probe --mac-context").rstrip(b"\0") == b"system_u:system_r:user_t:s0",
              "the managed SSH session leaves the daemon MAC domain")
        cgroup = ssh("cat /proc/self/cgroup")
        check(b"/sessions/" in cgroup, "service SSH session has an esysmgr session scope")
        status = None
        for _ in Wait("SSH service state becomes running").poll(lambda:{"status":status,"qemu":qemu.poll()}):
            state = ssh("/bin/busctl --json --timeout 300000 call /system/esysmgr Get '{\"name\":\"sshd\"}'")
            status = json.loads(state)["value"]["status"]
            if status != "starting":
                break
        check(status == "running", "service startup pipe reports ready")
        check(b"Sessions" in ssh("/bin/busctl props /system/sshd"), "default service bus properties")
        text = ssh("/bin/sshd --selftest-scope 2>&1; true").decode(errors="replace")
        check("0 failures" in text and "FAIL" not in text,
              "what the pre-authentication child starts outside its process group ends with its scope: " + text)
        ssh("chown -R 1001:1001 /home/tester")
        check(ssh("/sshd-session-test credentials", user="tester").splitlines()[0]
              == b"1001 1001 1001 1001 2 1001 2000", "service SSH runs as uid 1001")
        for account, role in (("root", b"admin"), ("tester", b"none")):
            check(re.search(rb"(?m)^AuxRole:\t" + role + rb"$", ssh("cat /proc/self/status", user=account)) is not None,
                  f"service SSH {account} shell has the role {role.decode()}")
        check_worker_roles([("root", rb"AuxGrant:\tadmin"), ("tester", rb"AuxGrant:\tnone")])
        with socket.create_connection(("127.0.0.1", port), timeout=5) as held:
            check(held.recv(256).startswith(b"SSH-2.0-"), "an unauthenticated connection is being served")
            listing = ssh("for d in $(ls /proc); do cat /proc/$d/status; done 2>/dev/null; true")
            procs = [p for p in (dict(re.findall(rb"(?m)^(\w+):\t(.*)$", block)) for block in re.split(rb"(?m)^(?=Name:\t)", listing))
                     if {b"Name", b"Pid", b"PPid", b"AuxRole"} <= p.keys()]
            main = [p for p in procs if p[b"AuxRole"] == b"service sshd" and p[b"PPid"] == b"1"]
            workers = [p[b"Pid"] for p in procs if main and p[b"AuxRole"] == b"service sshd" and p[b"PPid"] == main[0][b"Pid"]]
            readers = [p for p in procs if p[b"PPid"] in workers and main and p[b"Name"] == main[0][b"Name"]]
            check(len(main) == 1 and len(workers) >= 2 and [p[b"AuxRole"] for p in readers] == [b"none"],
                  "only the child that reads an unauthenticated peer has no role")
            check(len(readers) == 1 and all(
                      p[b"Uid"] == b"987\t987\t987\t987" and p[b"Gid"] == b"987\t987\t987\t987" and p[b"Groups"] == b" "
                      and p[b"CapPrm"] == p[b"CapEff"] == p[b"CapBnd"] == b"0000000000000000"
                      and p[b"NoNewPrivs"] == b"1" for p in readers),
                  "the child that reads an unauthenticated peer is the sshd account with no group, "
                  "capability or new privilege: " + repr(readers))
            check(not any(p[b"AuxRole"].startswith(b"admin") for p in main + readers
                          + [p for p in procs if p[b"Pid"] in workers]),
                  "no sshd process holds admin while it serves a peer")
            reader_cgroup = ssh("cat /proc/" + readers[0][b"Pid"].decode() + "/cgroup") if len(readers) == 1 else b""
            check(re.search(rb"/sessions/\d+", reader_cgroup) is not None,
                  "the child that reads an unauthenticated peer runs in a session scope of its own: "
                  + repr(reader_cgroup))
        for account, uid in (("root", 0), ("tester", 1001)):
            client = connect(user=account, key="ed25519")
            try:
                scope = re.search(rb"/sessions/(\d+)", execute(client, "cat /proc/self/cgroup"))
                check(scope is not None, f"{account} service SSH session reports its scope id")
                # Each channel has a scope of its own that ends with it, so the call names the scope of the shell that
                # makes it; a new scope takes a process of its own, which its end may take along.
                for method, args in (("State", '\'{"scope":\'"$S"\'}\''),
                                     ("Signal", '\'{"scope":\'"$S"\',"signal":18}\''),
                                     ("CreateScope", f'\'{{"user":{uid},"leader":\'"$L"\'}}\'')):
                    call = ('S=$(basename "$(cat /proc/self/cgroup)"); sleep 30 & L=$!; '
                            "/bin/busctl call /system/esysmgr/sessions " + method + " ")
                    out = execute(client, call + args + " 2>&1; echo RC:$?; kill $L 2>/dev/null; true")
                    denied = (b"AccessDenied" in out or b"permission denied" in out.lower()) and b"RC:0" not in out
                    if account == "root":
                        check(not denied and b"RC:0" in out,
                              f"the root admin SSH session may call {method}: {out!r}")
                    else:
                        check(denied, f"uid {uid} SSH session is denied {method}: {out!r}")
            finally:
                client.close()
        client = connect(user="tester", key="ed25519")
        pids = []
        try:
            channel = client.get_transport().open_session()
            channel.settimeout(10)
            channel.exec_command("/sshd-session-test tree /home/tester/scoped-hup")
            pids = [int(pid) for pid in channel.makefile("rb").readline().split()]
            check(len(pids) == 3, "service session forks detached descendants")
            client.close()
            members = " ".join(str(pid) for pid in pids)
            out = ssh(f"sleep 1; for p in {members}; do "
                      "if kill -0 $p; then echo SURVIVED:$p; else echo GONE:$p; fi; done")
            check(b"SURVIVED:" not in out and out.count(b"GONE:") == 3,
                  "service logout removes every detached descendant")
            pids.clear()
        finally:
            client.close()
            if pids:
                ssh("kill -KILL " + " ".join(str(pid) for pid in pids) + " 2>/dev/null || true")
        audit = (WORK / "serial.log").read_bytes()
        check(not re.search(rb"avc: denied \{send\}[^\r\n]*tclass=ipcbus_channel", audit),
              "kernel task events are not checked as SSH session sends")
        print(f"sshd service OpenSSH: {passed} checks, 0 failures", flush=True)
        raise SystemExit(0)
    sources = (ROOT / "user/sshd").glob("*.c")
    check(all(b"/kernel/cgroup" not in source.read_bytes() for source in sources),
          "sshd does not address the kernel cgroup interface")
    text = shell("/bin/sshd --selftest")
    check("0 failures" in text and "FAIL" not in text, "protocol selftests")
    text = shell("/ktest --only cgroup")
    check("0 failed" in text and "FAIL:" not in text, "cgroup lifecycle and stable signal targets")
    shell("rm /etc/passwd; cp /sshd-passwd /etc/passwd; chmod 644 /etc/passwd")
    shell("rm -f /etc/group; cp /sshd-group /etc/group; chmod 644 /etc/group")
    shell("chown -R 1001:1001 /home/tester")
    shell("mkdir -p /home/other /srv/sshd-group")
    shell("echo OTHER_SECRET > /home/other/secret; chmod 700 /home/other; chmod 600 /home/other/secret; "
          "chown -R 1002:1002 /home/other")
    shell("echo GROUP_READ > /srv/sshd-group/readable; chmod 750 /srv/sshd-group; "
          "chmod 640 /srv/sshd-group/readable; chown root:2000 /srv/sshd-group; "
          "chown root:2000 /srv/sshd-group/readable")
    shell("/bin/confd > /confd-test.log 2>&1 &")
    shell("/bin/busctl --timeout 300000 wait /system/secrets Initialize")
    shell("/sshd-session-test setup-fixture-link")
    shell("mkdir -p /var/lib/sshd-tests; chmod 700 /var/lib/sshd-tests")
    shell("/bin/busctl call /system/secrets Initialize " + shlex.quote(json.dumps({
        "path": "/var/lib/sshd-tests/secrets", "key": "/var/lib/sshd-tests/secret.key"})))
    shell("/bin/busctl call /system/secrets Set " + shlex.quote(json.dumps({
        "path": "/users/root/password", "kind": 3,
        "value": {"$blob": base64.b64encode(b"ssh-test-password").decode()}})))
    shell("/bin/busctl call /system/secrets Set " + shlex.quote(json.dumps({
        "path": "/users/tester/password", "kind": 3,
        "value": {"$blob": base64.b64encode(b"ssh-test-password").decode()}})))
    text = shell("/bin/sshd --selftest-child")
    check("0 failures" in text and "FAIL" not in text,
          "the child that reads an unauthenticated peer cannot reach root's files or confd's secrets: " + text)
    text = shell("/bin/sshd -f /sshd-test.conf > /sshd-test.log 2>&1 & echo SSHD_PID:$!")
    pid = int(re.search(r"\nSSHD_PID:(\d+)\n", text)[1])
    for _ in range(60):
        text = shell(f"sleep 1; cat /sshd-test.log; kill -0 {pid}")
        if "sshd: listening on" in text:
            break
    else:
        raise TimeoutError("server startup: " + text)
    check("Sessions" in shell("/bin/busctl props /system/sshd"), "server publishes its bus interface")
    if large_mode:
        total = 1025 * 1048576
        with (WORK / "large-client.log").open("wb") as error, (WORK / "large-output").open("wb") as output:
            child = subprocess.Popen(["ssh", *options, "-vv", "-i", str(WORK / "ed25519"),
                "-p", str(port), "-c", "aes256-gcm@openssh.com", "-o", "RekeyLimit=4G",
                "root@127.0.0.1", "/sshd-session-test drain"], stdin=subprocess.PIPE, stdout=output, stderr=error)
            try:
                data = bytes(1048576)
                for _ in range(1025):
                    child.stdin.write(data)
                child.stdin.close()
                check(child.wait(timeout=480) == 0, "AES-GCM upload above one GiB completes")
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait()
        check((WORK / "large-output").read_bytes().strip() == str(total).encode(), "large upload preserves every byte")
        check((WORK / "large-client.log").read_text().count("SSH2_MSG_NEWKEYS received") >= 2,
              "server initiates rekey below client four-GiB threshold")
        print(f"sshd large upload: {passed} checks, 0 failures", flush=True)
        raise SystemExit(0)
    check(rejected(b"\x02\0\0\0\0"), "strict KEX rejects an injected initial IGNORE")
    lists = ["curve25519-sha256", "ssh-ed25519", "aes256-gcm@openssh.com",
             "aes256-gcm@openssh.com", "hmac-sha2-256", "hmac-sha2-256", "none", "none", "", ""]
    payload = b"\x14" + bytes(16)
    for value in lists:
        payload += struct.pack(">I", len(value)) + value.encode()
    check(rejected(payload + bytes(5)), "clients without strict KEX are rejected")
    check(ssh("echo SSH_EXEC_OK", extra=("-vvv",)).strip() == b"SSH_EXEC_OK", "OpenSSH Ed25519 exec")
    for cipher in ("chacha20-poly1305@openssh.com", "aes256-gcm@openssh.com"):
        for host in ("ssh-ed25519", "rsa-sha2-256", "rsa-sha2-512"):
            check(ssh("echo ALG_OK", extra=("-c", cipher, "-o", "HostKeyAlgorithms=" + host)).strip()
                  == b"ALG_OK", cipher + " / " + host)
    for algorithm in ("rsa-sha2-256", "rsa-sha2-512"):
        check(ssh("echo RSA_OK", key="rsa", extra=("-o", "PubkeyAcceptedAlgorithms=" + algorithm)).strip()
              == b"RSA_OK", "RSA user key " + algorithm)
    check(ssh("exit 7", expected=7) == b"", "remote exit status")
    check(b"PTY_OK" in ssh("echo PTY_OK", extra=("-tt",)), "PTY allocation")
    login = run(["ssh", *options, "-i", str(WORK / "ed25519"), "-p", str(port),
                 "-tt", "root@127.0.0.1"], input=b"echo SHELL_OK\nexit\n")
    check(b"\nSHELL_OK\n" in login.stdout.replace(b"\r", b""), "interactive login shell")
    (WORK / "input").write_bytes(bytes(range(256)) * 4096)
    remote = "root@127.0.0.1:/var/lib/sshd-tests/copy"
    for program in ("scp", "sftp"):
        opts = [*options, "-i", str(WORK / "ed25519"), "-P", str(port)]
        if program == "scp":
            run(["scp", *opts, str(WORK / "input"), remote])
            run(["scp", *opts, remote, str(WORK / "output")])
        else:
            batch = f"put {WORK / 'input'} /var/lib/sshd-tests/copy\nget /var/lib/sshd-tests/copy {WORK / 'output'}\nls /var/lib/sshd-tests\n"
            run(["sftp", *opts, "-b", "-", "root@127.0.0.1"], input=batch.encode())
        check((WORK / "input").read_bytes() == (WORK / "output").read_bytes(), program + " binary round trip")
    credentials = ssh("/sshd-session-test credentials", user="tester").splitlines()
    check(credentials == [b"1001 1001 1001 1001 2 1001 2000", b"/home/tester"],
          "unprivileged UID, GID, supplementary groups and home: " + repr(credentials))
    check(ssh("cat /srv/sshd-group/readable", user="tester").strip() == b"GROUP_READ",
          "session receives supplementary group credentials")
    check_worker_roles([("tester", rb"AuxRole:\tnone")])
    check(ssh("cat /var/lib/sshd/ed25519.seed", user="tester", expected=1) == b"",
          "unprivileged session cannot read host secrets")
    check(ssh("cat /home/other/secret", user="tester", expected=1) == b"",
          "unprivileged session cannot read another account's private file")
    opts = [*options, "-i", str(WORK / "ed25519"), "-P", str(port)]
    run(["scp", *opts, str(WORK / "input"), "tester@127.0.0.1:/home/tester/copy"])
    run(["scp", *opts, "tester@127.0.0.1:/home/tester/copy", str(WORK / "output")])
    check((WORK / "input").read_bytes() == (WORK / "output").read_bytes(), "unprivileged SFTP binary round trip")
    user = connect("ssh-test-password", user="tester")
    sf = user.open_sftp()
    try:
        with sf.open("/home/other/secret"):
            pass
        denied = False
    except IOError:
        denied = True
    sf.close()
    check(denied, "SFTP uses account credentials for filesystem permission checks")
    _, stdout, _ = user.exec_command("/sshd-session-test credentials")
    check(stdout.read().splitlines()[0] == b"1001 1001 1001 1001 2 1001 2000",
          "unprivileged confd password login")
    user.close()
    env = dict(os.environ, DISPLAY="sshd-test:0", SSH_ASKPASS=str(WORK / "askpass"),
               SSH_ASKPASS_REQUIRE="force", SSHD_TEST_PASSWORD="ssh-test-password")
    password_options = ["BatchMode=no" if item == "BatchMode=yes" else item for item in options]
    args = ["ssh", *password_options, "-p", str(port), "-o",
            "PreferredAuthentications=password", "-o", "NumberOfPasswordPrompts=1",
            "root@127.0.0.1", "echo PASSWORD_OK"]
    result = run(args, env=env, stdin=subprocess.DEVNULL)
    check(result.stdout.strip() == b"PASSWORD_OK", "OpenSSH password authentication")
    env["SSHD_TEST_PASSWORD"] = "wrong-password"
    result = subprocess.run(args, env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=30)
    check(result.returncode == 255, "OpenSSH wrong password rejected")
    ssh("echo DENIED", key="unknown", expected=255)
    check(True, "OpenSSH unknown key rejected")
    c = connect("ssh-test-password")
    identity = c.get_transport().get_remote_server_key().asbytes()
    check(c.get_transport().is_authenticated(), "confd password authentication")
    try:
        c.get_transport().open_channel("direct-tcpip", ("127.0.0.1", 22), ("127.0.0.1", 12345))
        check(False, "local forwarding disabled")
    except paramiko.ChannelException:
        check(True, "local forwarding disabled")
    channel = c.get_transport().open_session()
    channel.get_pty(term="xterm", width=100, height=40)
    channel.resize_pty(width=120, height=50)
    channel.exec_command("/sshd-session-test")
    check(b"50 120" in channel.makefile("rb").read(), "PTY window change")
    for _ in range(10):
        _, stdout, _ = c.exec_command("echo MULTIPLEX_OK")
        check(stdout.read().strip() == b"MULTIPLEX_OK", "sequential session on one transport")
    channel = c.get_transport().open_session()
    channel.update_environment({"LANG": "C"})
    channel.exec_command("echo $LANG")
    check(channel.makefile("rb").read().strip() == b"C", "session environment")
    channel = c.get_transport().open_session()
    channel.exec_command("sleep 30")
    message = paramiko.Message()
    message.add_byte(b"\x62")
    message.add_int(channel.remote_chanid)
    message.add_string("signal")
    message.add_boolean(False)
    message.add_string("TERM")
    c.get_transport()._send_user_message(message)
    check(channel.recv_exit_status() == -1, "signal exit uses exit-signal instead of exit-status")
    c.close()
    opts = [*options, "-i", str(WORK / "ed25519"), "-P", str(port), "-o", "RekeyLimit=64K"]
    run(["scp", *opts, str(WORK / "input"), remote])
    run(["scp", *opts, remote, str(WORK / "output")])
    check((WORK / "input").read_bytes() == (WORK / "output").read_bytes(), "file transfer across strict rekey")
    try:
        connect("wrong-password").close()
        check(False, "wrong password rejected")
    except paramiko.AuthenticationException:
        check(True, "wrong password rejected")
    time.sleep(30)
    with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
        check(all(x.strip() == b"CONCURRENT_OK" for x in pool.map(
            ssh, ["echo CONCURRENT_OK"] * 8)), "eight OpenSSH sessions with bounded concurrent authentication")
    c = connect("ssh-test-password")
    channel = c.get_transport().open_session()
    channel.exec_command("while true; do echo BUSY; done")
    c.close()
    check(ssh("echo ALIVE").strip() == b"ALIVE", "busy disconnect leaves server responsive")
    check(b"Sessions" in ssh("/bin/busctl props /system/sshd"), "ipcbus session properties")
    c = connect("ssh-test-password")
    for _ in range(20):
        text = shell("/bin/busctl --json get /system/sshd Sessions")
        sessions = next(json.loads(line)["value"] for line in text.splitlines()
                        if line.startswith('{"version":'))
        if len(sessions) == 1:
            break
        time.sleep(.1)
    check(len(sessions) == 1, "session property tracks authenticated worker")
    shell("/bin/busctl call /system/sshd Kill " + shlex.quote(json.dumps({"pid": sessions[0]["pid"]})))
    for _ in range(50):
        if not c.get_transport().is_active():
            break
        time.sleep(.1)
    check(not c.get_transport().is_active(), "ipcbus Kill disconnects the worker")
    c.close()
    shell(f"kill {pid}; sleep 1")
    text = shell("/bin/sshd -f /sshd-test.conf >> /sshd-test.log 2>&1 & echo SSHD_PID:$!")
    pid = int(re.search(r"\nSSHD_PID:(\d+)\n", text)[1])
    shell("/bin/busctl --timeout 300000 wait /system/sshd Kill", timeout=75)
    c = connect("ssh-test-password")
    check(c.get_transport().get_remote_server_key().asbytes() == identity, "host identity persists across restart")
    c.close()
    from regressions import run as review_tests
    review_tests(globals())
    shell(f"kill {pid}; sleep 1")
    shell("mkdir -p /srv/sshd-root/inside; chown 1001:1001 /srv/sshd-root/inside")
    shell("echo INSIDE > /srv/sshd-root/inside/file; chown 1001:1001 /srv/sshd-root/inside/file")
    shell("echo OUTSIDE > /srv/outside; chmod 600 /srv/outside")
    shell("ln -sfn /srv/outside /srv/sshd-root/escape")
    text = shell("/bin/sshd -f /sshd-chroot.conf > /sshd-chroot.log 2>&1 & echo SSHD_PID:$!")
    pid = int(re.search(r"\nSSHD_PID:(\d+)\n", text)[1])
    for _ in range(60):
        text = shell(f"sleep 1; cat /sshd-chroot.log; kill -0 {pid}")
        if "sshd: listening on" in text:
            break
    else:
        raise TimeoutError("chroot server startup: " + text)
    confined = connect("ssh-test-password", user="tester")
    try:
        sf = confined.open_sftp()
        with sf.open("/inside/new", "w") as f:
            f.write("CONFINED\n")
        check(shell("cat /srv/sshd-root/inside/new").find("CONFINED") >= 0,
              "chroot keeps absolute SFTP paths inside its root")
        sf.rename("/inside/new", "/inside/renamed")
        check(sf.stat("/inside/renamed").st_size == 9, "chroot anchors both rename operands")
        blocked = 0
        for attempt in ("/../outside", "/../../srv/outside", "/srv/outside", "/escape"):
            try:
                sf.open(attempt).close()
            except IOError:
                blocked += 1
        check(blocked == 4, "chroot rejects parent and absolute escapes and external symlinks")
        shell("(i=0; while [ $i -lt 400 ]; do "
              "ln -sfn /srv/outside /srv/sshd-root/swap; "
              "ln -sfn /srv/sshd-root/inside /srv/sshd-root/swap; i=$((i+1)); done) &")
        leaked = False
        for _ in range(200):
            try:
                with sf.open("/swap/file") as f:
                    if f.read() != b"INSIDE\n":
                        leaked = True
            except IOError:
                pass
        check(not leaked, "symlink replacement cannot move an SFTP lookup outside the root")
        sf.close()
    finally:
        confined.close()
    shell("/bin/busctl call /system/secrets Lock")
    try:
        connect("ssh-test-password").close()
        check(False, "locked secret store rejects passwords")
    except paramiko.AuthenticationException:
        check(True, "locked secret store rejects passwords")
    check(ssh("echo KEY_OK").strip() == b"KEY_OK", "public keys work with locked secrets")
    refused = 0
    for _ in range(34):
        with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
            try:
                if not s.recv(256).startswith(b"SSH-2.0-"):
                    refused += 1
            except ConnectionResetError:
                refused += 1
        time.sleep(.02)
    check(refused > 0, "connection burst rate limit")
    print(f"sshd OpenSSH: {passed} checks, 0 failures", flush=True)
finally:
    if serial is not None:
        if not service_mode:
            try:
                print(shell("cat /sshd-test.log", timeout=5), flush=True)
            except Exception:
                pass
        serial.close()
    qemu.terminate()
    try:
        qemu.wait(timeout=10)
    except subprocess.TimeoutExpired:
        qemu.kill()
        qemu.wait()
    qemu_log.close()
    shutil.rmtree(console_dir, ignore_errors=True)
