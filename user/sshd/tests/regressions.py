# SPDX-License-Identifier: LGPL-3.0-or-later
"""State transitions and process lifetime checks from the SSH review."""
import concurrent.futures
import re
import socket
import struct
import threading
import time

import paramiko


def wait(predicate, seconds=5):
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        if predicate():
            return True
        time.sleep(.02)
    return False


def message(transport, kind, *fields):
    m = paramiko.Message()
    m.add_byte(bytes([kind]))
    for value in fields:
        if isinstance(value, bool):
            m.add_boolean(value)
        elif isinstance(value, int):
            m.add_int(value)
        else:
            m.add_string(value)
    transport._send_user_message(m)


def exact(channel, size):
    out = bytearray()
    while len(out) < size:
        chunk = channel.recv(size - len(out))
        if not chunk:
            raise EOFError("short protocol reply")
        out.extend(chunk)
    return bytes(out)


def run(s):
    check, shell, connect, port = (s[key] for key in ("check", "shell", "connect", "port"))
    time.sleep(10)
    t = paramiko.Transport(("127.0.0.1", port))
    replies, extensions = [], []
    t._handler_table = dict(t._handler_table)
    old_ext = t._handler_table[7]
    t._handler_table[7] = lambda m: (extensions.append(1), old_ext(m))
    t._handler_table[3] = lambda m: replies.append(m.get_int())
    try:
        t.start_client(timeout=10)
        check(wait(lambda: len(extensions) == 1), "initial EXT_INFO received")
        t.renegotiate_keys()
        time.sleep(.1)
        check(len(extensions) == 1, "pre-auth rekey does not repeat EXT_INFO")
        seq = t.packetizer._Packetizer__sequence_number_out
        message(t, 192)
        check(wait(lambda: seq in replies) and t.is_active(), "unknown pre-auth packet gets UNIMPLEMENTED with its sequence")
        auth_replies = []
        for kind in (6, 51, 60):
            t._handler_table[kind] = lambda m, kind=kind: auth_replies.append(kind)
        message(t, 5, "ssh-userauth")
        check(wait(lambda: 6 in auth_replies), "public-key query service accepted")
        rsa = paramiko.RSAKey.from_private_key_file(str(s["WORK"] / "rsa"))
        message(t, 50, "tester", "ssh-connection", "publickey", False, "ssh-ed25519", rsa.asbytes())
        check(wait(lambda: 51 in auth_replies or 60 in auth_replies) and 51 in auth_replies,
              "public-key query rejects a mismatched key family")
        for kind in (6, 51, 60):
            del t._handler_table[kind]
        try:
            t.auth_interactive("tester", lambda *args: [])
            check(False, "unsupported authentication rejected")
        except paramiko.AuthenticationException:
            check(t.is_active(), "unsupported method parameters allow authentication fallback")
        t.auth_password("tester", "ssh-test-password")
        check(t.is_authenticated(), "password succeeds on transport after unsupported method")
        seq = t.packetizer._Packetizer__sequence_number_out
        message(t, 192)
        check(wait(lambda: seq in replies) and t.is_active(), "unknown post-auth packet keeps transport alive")
        message(t, 3, 0)
        message(t, 50, "tester", "ssh-connection", "none")
        ch = t.open_session()
        ch.exec_command("echo STILL_OK")
        check(ch.makefile("rb").read().strip() == b"STILL_OK", "UNIMPLEMENTED and post-auth requests are ignored")
    finally:
        t.close()

    # A client that asks for the key exchange again after its service request has one packet to send under the
    # new keys, its signed request, and the server one to answer with: the worker takes that login all the same.
    for algorithm, key_class, key_file in (("ssh-ed25519", paramiko.Ed25519Key, "ed25519"),
                                           ("rsa-sha2-256", paramiko.RSAKey, "rsa"),
                                           ("rsa-sha2-512", paramiko.RSAKey, "rsa")):
        t = paramiko.Transport(("127.0.0.1", port))
        seen = []
        try:
            t.start_client(timeout=10)
            for kind in (6, 51, 52):
                t._handler_table[kind] = lambda m, kind=kind: seen.append(kind)
            message(t, 5, "ssh-userauth")
            check(wait(lambda: 6 in seen), f"service accepted before the {algorithm} rekey")
            t.renegotiate_keys()
            key = key_class.from_private_key_file(str(s["WORK"] / key_file))
            body = paramiko.Message()
            body.add_byte(bytes([50]))
            for field in ("tester", "ssh-connection", "publickey"):
                body.add_string(field)
            body.add_boolean(True)
            body.add_string(algorithm)
            body.add_string(key.asbytes())
            data = paramiko.Message()
            data.add_string(t.session_id)
            data.add_bytes(body.asbytes())
            signature = key.sign_ssh_data(data.asbytes(), algorithm)
            message(t, 50, "tester", "ssh-connection", "publickey", True, algorithm, key.asbytes(), signature.asbytes())
            check(wait(lambda: 52 in seen) and 51 not in seen, f"{algorithm} request after a mid-auth rekey is accepted")
            try:
                ch = t.open_session()
                ch.exec_command("echo MID_AUTH_OK")
                check(ch.makefile("rb").read().strip() == b"MID_AUTH_OK",
                      f"the worker serves a {algorithm} login whose rekey came after its service request")
            except (paramiko.SSHException, EOFError, OSError):
                check(False, f"the worker serves a {algorithm} login whose rekey came after its service request")
        finally:
            t.close()

    for name in ("tester", "no-such-user"):
        start = time.monotonic()
        try:
            connect("incorrect", user=name).close()
            check(False, "incorrect password rejected")
        except paramiko.AuthenticationException:
            check(time.monotonic() - start >= .18, "password failure does not expose a fast missing account")

    c = connect("ssh-test-password", user="tester")
    try:
        t = c.get_transport()
        t._sanitize_window_size = lambda n: t.default_window_size if n is None else n
        for window, command, expected in ((0, "exit 0", b""), (2, "printf OK", b"OK")):
            ch = t.open_session(window_size=window)
            ch.exec_command(command)
            check(wait(ch.exit_status_ready), "zero or exhausted window still closes an empty output stream")
            check(ch.recv_exit_status() == 0 and ch.makefile("rb").read() == expected,
                  "window-bound output keeps bytes and exit status")
        ch = t.open_session(window_size=1)
        ch.exec_command("printf ABC")
        time.sleep(.3)
        ch.close()
        other = t.open_session()
        other.exec_command("echo CLOSE_OK")
        check(other.makefile("rb").read().strip() == b"CLOSE_OK", "blocked output permits channel close and further sessions")

        for mode in ("raw", "canonical"):
            ch = t.open_session()
            ch.get_pty()
            ch.exec_command("/sshd-session-test pty " + mode)
            f = ch.makefile("rb")
            check(b"READY" in f.readline(), "PTY mode probe ready")
            ch.shutdown_write()
            data = f.read()
            check(b"INPUT 0" in data and ch.recv_exit_status() == 0,
                  "SSH EOF injects no bytes in " + mode + " PTY")

        sf = c.open_sftp()
        directory, path = "/home/tester/review-dir", "/home/tester/review-file"
        sf.mkdir(directory)
        with sf.open(path, "w") as f:
            f.write("review")
        check(sf.stat(directory).st_mode & 0o777 == 0o755 and sf.stat(path).st_mode & 0o777 == 0o644,
              "SFTP creation uses login umask 022")
        sf.chmod(path, 0o444)
        sf.chmod(path, 0o600)
        sf.chmod(directory, 0o700)
        check(sf.stat(path).st_mode & 0o777 == 0o600 and sf.stat(directory).st_mode & 0o777 == 0o700,
              "owner can chmod directories and restore a readonly file")
        sf.remove(path)
        sf.rmdir(directory)
        sf.close()

        for version, extensions in ((2, b""), (3, b""), (3, b"\0\0\0\1x\0\0\0\1y")):
            ch = t.open_session()
            ch.invoke_subsystem("sftp")
            payload = b"\x01" + struct.pack(">I", version) + extensions
            ch.sendall(struct.pack(">I", len(payload)) + payload)
            ch.settimeout(5)
            size = struct.unpack(">I", exact(ch, 4))[0]
            reply = exact(ch, size)
            check(reply[:5] == b"\x02" + struct.pack(">I", version), "SFTP INIT negotiates version and extensions")
            ch.close()

        ch = t.open_session()
        ch.exec_command("/sshd-session-test defaults")
        defaults = ch.makefile("rb").read().split()
        baseline = shell("/sshd-session-test defaults")
        core = re.search(r"022 (\d+) (\d+)", baseline)
        check(defaults[0] == b"022" and defaults[1].decode() == core[1] and defaults[2].decode() == core[2],
              "session restores login umask and inherited resource limits")

        signals = []
        t._channel_handler_table = dict(t._channel_handler_table)
        old_request = t._channel_handler_table[98]

        def request(channel, m):
            copy = paramiko.Message(m.get_remainder())
            name = copy.get_text()
            copy.get_boolean()
            if name == "exit-signal":
                signals.append(copy.get_text())
            old_request(channel, m)

        t._channel_handler_table[98] = request
        for command in ("/sshd-session-test hold /home/tester/signal-hup",
                        "/sshd-session-test hold /home/tester/signal-hup | cat",
                        "(/sshd-session-test hold /home/tester/signal-hup)",
                        "/sshd-session-test hold /home/tester/signal-hup & wait",
                        "/sshd-session-test hold /home/tester/signal-hup | cat & wait"):
            signals.clear()
            ch = t.open_session()
            ch.settimeout(5)
            ch.exec_command(command)
            stream = ch.makefile("rb")
            for _ in range(4):
                line = stream.readline().strip()
                if line.isdigit():
                    break
            child = int(line)
            message(t, 98, ch.remote_chanid, "signal", False, "TERM")
            check(wait(ch.exit_status_ready) and "TERM" in signals and ch.recv_exit_status() == -1,
                  "signal reaches actual command and reports exit-signal: " + command)
        ch = t.open_session(window_size=0)
        ch.exec_command("printf Z")
        time.sleep(.3)
        for _ in range(3):
            message(t, 98, ch.remote_chanid, "signal", False, "KILL")
        other = t.open_session()
        other.exec_command("echo REAPED_OK")
        check(other.makefile("rb").read().strip() == b"REAPED_OK", "late signals cannot target a reaped process group")
        message(t, 93, ch.remote_chanid, 1)
        check(ch.makefile("rb").read() == b"Z", "reaped channel retains its pending output")

        original_kex = t._send_kex_init
        rekeys = []

        def kex():
            rekeys.append(1)
            for kind, fields in ((2, ("in-flight",)), (3, (0,)), (4, (False, "debug", ""))):
                m = paramiko.Message()
                m.add_byte(bytes([kind]))
                for value in fields:
                    if isinstance(value, bool):
                        m.add_boolean(value)
                    elif isinstance(value, int):
                        m.add_int(value)
                    else:
                        m.add_string(value)
                t._send_message(m)
            original_kex()

        t._send_kex_init = kex

        def upload(_):
            ch = t.open_session()
            ch.exec_command("/sshd-session-test drain")
            for _ in range(64):
                ch.sendall(b"u" * 32768)
            ch.shutdown_write()
            return ch.makefile("rb").read().strip() == b"2097152" and ch.recv_exit_status() == 0

        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            check(all(pool.map(upload, range(2))) and rekeys,
                  "two busy channels survive server rekey with in-flight transport messages")
    finally:
        c.close()

    c = connect("ssh-test-password", user="tester")
    try:
        t = c.get_transport()
        server_rekey = []
        old_kex = t._handler_table[20]

        def server_kex(m):
            if not server_rekey:
                server_rekey.append(1)
                message(t, 2, b"i" * 200000)
                message(t, 2, b"j" * 200000)
            return old_kex(m)

        t._handler_table[20] = server_kex
        ch = t.open_session()
        ch.exec_command("/sshd-session-test drain")
        for _ in range(40):
            ch.sendall(b"k" * 32768)
        ch.shutdown_write()
        output = ch.makefile("rb").read().strip()
        check(output == str(40 * 32768).encode() and server_rekey,
              "large ignored messages do not disturb server-initiated rekey")
    finally:
        c.close()

    for closing in ("channel", "transport", "exit"):
        c = connect("ssh-test-password", user="tester")
        pids = set()
        try:
            ch = c.get_transport().open_session()
            marker = "/home/tester/disconnect-" + closing
            kind = "tree-exit" if closing == "exit" else "tree"
            command = "exec /sshd-session-test " + kind + " " + marker
            ch.exec_command(command)
            stream = ch.makefile("rb")
            ch.settimeout(5)
            for _ in range(10):
                line = stream.readline().strip()
                if re.fullmatch(rb"\d+ \d+ \d+", line):
                    break
            pids = set(int(n) for n in line.split())
            top = int(line.split()[0])
            check(len(pids) == 3, "detached multigeneration session tree started")
            if closing == "transport":
                c.close()
            elif closing == "channel":
                ch.close()
            else:
                check(wait(ch.exit_status_ready), "standalone shell exit reports its status")
            members = " ".join(str(n) for n in pids)
            text = shell(f"sleep 1; cat {marker}; for p in {members}; do "
                         "if kill -0 $p; then echo SURVIVED:$p; else echo GONE:$p; fi; done")
            gone = set(int(n) for n in re.findall(r"(?m)^GONE:(\d+)$", text))
            check(re.search(r"(?m)^HUP$", text), closing + " delivers HUP before cleanup")
            check(not (gone & (pids - {top})),
                  closing + " leaves detached descendants to their owner")
        finally:
            c.close()
            if pids:
                shell("kill -KILL " + " ".join(str(n) for n in pids) + " 2>/dev/null || true")

    held = []
    c = connect("ssh-test-password", user="tester")
    try:
        time.sleep(5)
        for _ in range(3):
            sock = socket.create_connection(("127.0.0.1", port), timeout=2)
            check(sock.recv(256).startswith(b"SSH-2.0-"), "bounded pre-auth connection accepted")
            held.append(sock)
        with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
            try:
                dropped = not sock.recv(256)
            except ConnectionResetError:
                dropped = True
            check(dropped, "per-source unauthenticated connection cap")
        _, stdout, _ = c.exec_command("echo RESERVED_OK")
        check(stdout.read().strip() == b"RESERVED_OK", "pre-auth pressure preserves authenticated sessions")
        time.sleep(11)
        check(all(not sock.recv(256) for sock in held), "idle identification expires before full login grace")
        for sock in held:
            sock.close()
        held.clear()
        with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
            check(sock.recv(256).startswith(b"SSH-2.0-"),
                  "timed-out connection releases startup quota before immediate reconnect")
    finally:
        for sock in held:
            sock.close()
        c.close()
    shell("/sshd-session-test flood > /source-flood.log 2>&1 &")
    check("READY" in shell("sleep 1; cat /source-flood.log"), "another source holds its bounded pre-auth slots")
    c = connect("ssh-test-password", user="tester")
    try:
        _, stdout, _ = c.exec_command("echo ADMIN_OK")
        check(stdout.read().strip() == b"ADMIN_OK", "administrator can authenticate from a different source")
    finally:
        c.close()
