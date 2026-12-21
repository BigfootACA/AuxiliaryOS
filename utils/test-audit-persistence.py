#!/usr/bin/env python3
"""Check audit storage across a guest reboot."""

import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time

from test_wait import Wait

source = Path(__file__).with_name("test-confd-desktop.py")
spec = importlib.util.spec_from_file_location("confd_desktop", source)
desktop = importlib.util.module_from_spec(spec)
spec.loader.exec_module(desktop)


class AuditDesktop(desktop.Desktop):
    COMMAND_FILTER = re.compile(
        r"\[\s*\d+\.\d+\]\s+(?:TRACE|DEBUG|INFO|NOTICE|WARN|ERROR|CRIT|ALERT|EMERG): [^\r\n]*\r?\n"
    )


build = Path(os.environ["O"]).resolve()
output = Path(os.environ["AUDIT_TEST_OUTPUT"]).resolve()
output.mkdir(parents=True, exist_ok=True)
disk = output / "security.img"
with disk.open("wb") as image:
    image.truncate(32 * 1024 * 1024)
subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-O", "^dir_index", str(disk)], check=True)
seed = output / "seed.log"
seed.write_bytes(b" " * (1024 * 1024 - 64))
for command in ("mkdir /log", "mkdir /log/security", f"write {seed} /log/security/events.jsonl",
                "set_inode_field /log mode 040755", "set_inode_field /log/security mode 040700",
                "set_inode_field /log/security/events.jsonl mode 0100600"):
    subprocess.run(["debugfs", "-w", "-R", command, str(disk)], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)


def boot(name):
    directory = output / name
    directory.mkdir()
    guest = AuditDesktop(build, directory, disk, cmdline="loglevel=6 security_test=yes",
                         initrd="test-initramfs-concat.cpio", smp=1)
    try:
        guest.command("mkdir -p /data")
        guest.command("mount -w -t ext2 /dev/vda /data")
    except Exception:
        guest.close()
        raise
    return guest


guest = None
try:
    guest = boot("first")
    guest.command("logd-selftest --security-resume")
    guest.command("logd-selftest --security-sync")
    guest.command("ktest --only audit-security >/tmp/audit-test.log; echo $? > /tmp/audit-test-status")
    for _ in Wait("security audit persisted", 15).poll(guest.wait_diagnostics):
        try:
            guest.command("test -f /data/log/security/events.jsonl.1 && grep -q CAP_DENIED /data/log/security/events.jsonl", timeout=5)
            break
        except RuntimeError:
            time.sleep(0.1)
    guest.command("toolbox secaudit --type CAP_DENIED | grep CAP_DENIED")
    guest.command("grep AVC_DENIED /data/log/security/events.jsonl > /tmp/audit-real")
    guest.command("test -s /tmp/audit-real")
    guest.command("grep -F unknown /tmp/audit-real > /tmp/audit-invalid; test -s /tmp/audit-invalid")
    guest.command("toolbox secaudit -f /tmp/audit-invalid --allow > /tmp/audit-real-draft 2> /tmp/audit-real-diagnostic")
    guest.command("test ! -s /tmp/audit-real-draft && grep -q 'skipped ' /tmp/audit-real-diagnostic")
    if os.environ.get("SECPOLC"):
        response = guest.command("cat /tmp/audit-invalid")
        captured = [json.loads(line) for line in response.splitlines() if line.startswith('{')]
        if not captured:
            raise RuntimeError("no real AVC records captured")
        real_log = output / "real-audit.jsonl"
        real_log.write_text(''.join(json.dumps(record) + '\n' for record in captured))
        draft = subprocess.run([os.environ["SECPOLC"], "--audit2allow", str(real_log)],
                               capture_output=True, text=True, check=True)
        if draft.stdout or f"skipped {len(captured)} " not in draft.stderr:
            raise RuntimeError(f"unsafe real-record draft: {draft.stdout!r} {draft.stderr!r}")
    guest.command("grep CAP_DENIED /data/log/security/events.jsonl | head -n 1 > /tmp/audit-before-flood")
    guest.command("ktest --only audit-flood", timeout=180)
    for _ in Wait("audit flood accounting", 60).poll(guest.wait_diagnostics):
        flood_output = guest.command("grep '\"euid\":42421' /data/log/security/events.jsonl || true", timeout=15)
        records = []
        for line in flood_output.splitlines():
            if line.startswith('{'):
                records.append(json.loads(line))
        summaries = [record for record in records if record.get('type') == 'RATE_LIMITED']
        total = sum(record.get('count', 0) if record.get('type') == 'RATE_LIMITED' else 1
                    for record in records)
        if summaries and total == 10000:
            assert all(record['count'] > 0 and record['first_ns'] <= record['last_ns']
                       for record in summaries)
            break
        time.sleep(0.1)
    guest.command("grep -F \"$(cat /tmp/audit-before-flood)\" /data/log/security/events.jsonl /data/log/security/events.jsonl.1 >/dev/null")
    guest.command("test $(cat /tmp/audit-test-status) = 0 || { cat /tmp/audit-test.log; false; }")
    guest.command("test $(stat -c %a /data/log) = 755")
    guest.command("test $(stat -c %a /data/log/security) = 700")
    guest.command("test $(stat -c %a /data/log/security/events.jsonl) = 600")
    guest.command("test -f /data/log/security/events.jsonl.1")
    guest.command("printf '%s\\n' '{\"type\":\"AVC_DENIED\",\"scontext\":\"system_u:system_r:app_t:s0\",\"tcontext\":\"system_u:object_r:file_t:s0\",\"tclass\":\"file\",\"perms\":\"read write\"}' > /tmp/audit-input")
    guest.command("cat /tmp/audit-input >> /tmp/audit-copy; cat /tmp/audit-copy >> /tmp/audit-input")
    guest.command("printf '%s\\n' '{\"type\":\"AVC_DENIED\",\"scontext\":\"system_u:system_r:app_t:s0\",\"tcontext\":\"system_u:object_r:file_t:s0\",\"tclass\":\"file\",\"perms\":\"read }; allow attacker\"}' >> /tmp/audit-input")
    guest.command("toolbox secaudit -f /tmp/audit-input --allow | grep -Fx 'allow app_t file_t:file { read write };'")
    guest.command("test $(toolbox secaudit -f /tmp/audit-input --allow | wc -l) = 1")
    guest.command("grep CAP_DENIED /data/log/security/events.jsonl | head -n 1 > /tmp/audit-line")
    guest.command("pidof logd > /tmp/logd-pid")
    guest.command("esysctl restart logd")
    for _ in Wait("logd restarted and ready", 30).poll(guest.wait_diagnostics):
        try:
            guest.command("test -n \"$(pidof logd)\" && test \"$(pidof logd)\" != \"$(cat /tmp/logd-pid)\" && logctl -t no-such-tag >/dev/null", timeout=5)
            break
        except RuntimeError:
            time.sleep(0.1)
    guest.command("test $(grep -F -c \"$(cat /tmp/audit-line)\" /data/log/security/events.jsonl) = 1")
    guest.poweroff()
    guest.close()
    guest = boot("second")
    guest.command("toolbox secaudit --type CAP_DENIED | grep CAP_DENIED")
    guest.poweroff()
    guest.close()
    guest = None
    subprocess.run(["e2fsck", "-fn", str(disk)], check=True)
    print("PASS: denial rotates and persists with mode 0600 across reboot")
except Exception as error:
    print(f"FAIL: audit persistence: {error}", file=sys.stderr)
    raise
finally:
    if guest:
        guest.close()
