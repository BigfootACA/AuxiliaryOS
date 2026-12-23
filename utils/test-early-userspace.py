#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Boot product userspace with and without a resource archive."""

import json
import os
from pathlib import Path
import re
import select
import subprocess
import time
from test_wait import Wait, wait_process
from qemu_test_guard import guest_running, watch_guest
from qemu_env import capture_guest_cpu, default_guest_cpu

TOPDIR = Path(__file__).resolve().parent.parent
OUTPUT = Path(os.environ.get('O', TOPDIR)).resolve()
QEMU = os.environ.get('QEMU', 'qemu-system-aarch64')
REQUESTED_CPU = capture_guest_cpu()
ACCEL = os.environ.get('QEMU_ACCEL') or subprocess.check_output(
    [str(TOPDIR / 'utils/qemu-accel.sh'), QEMU], text=True).strip()
CPU = default_guest_cpu(ACCEL, REQUESTED_CPU)
KERNEL_LOG = re.compile(rb'\[[ \t]*[0-9]+\.[0-9]+\][ \t]+[A-Z]+:[^\r\n]*\r?\n')


def parse_registry(payload):
    try:
        registry = json.loads(payload)
        return registry['value']
    except (json.JSONDecodeError, KeyError, TypeError, UnicodeDecodeError) as error:
        raise RuntimeError('base application registry command '
                           f'returned invalid JSON: {error}') from error


def parse_devctl(payload, tag):
    text = KERNEL_LOG.sub(b'', payload)
    lines = text.splitlines(keepends=True)
    begin = tag + b'_BEGIN'
    end = re.compile(rb'^' + re.escape(tag) + rb'_EXIT_([0-9]+)$')
    marker = re.compile(rb'^DEVCTL_[A-Z0-9_]+_(?:BEGIN|EXIT_[0-9]+)$')
    begins, ends, foreign = [], [], False
    for index, line in enumerate(lines):
        if line.endswith(b'\r\n'):
            line = line[:-2]
        elif line.endswith(b'\n'):
            line = line[:-1]
        else:
            continue
        if line == begin:
            begins.append(index)
        elif match := end.fullmatch(line):
            ends.append((index, match.group(1)))
        elif marker.fullmatch(line):
            foreign = True
    if (len(begins) != 1 or len(ends) != 1 or begins[0] >= ends[0][0] or
            ends[0][0] != len(lines) - 1 or foreign):
        raise RuntimeError(f'{tag.decode()}: malformed devctl frame')
    if ends[0][1] != b'0':
        raise RuntimeError(f'{tag.decode()}: missing or unsuccessful devctl output')
    return b''.join(lines[begins[0] + 1:ends[0][0]])


def parse_check_status(payload, prefix):
    match = re.search(rb'(?m)^' + re.escape(prefix) + rb'([0-9]+)\r?\n',
                      KERNEL_LOG.sub(b'', payload))
    return match.group(1) if match else None


def remove_dtb_compatible(dtb, compatible):
    nodes = subprocess.check_output(['fdtget', '-l', str(dtb), '/'],
                                    text=True).split()
    removed = []
    for node in nodes:
        path = '/' + node
        try:
            value = subprocess.check_output(
                ['fdtget', '-t', 's', str(dtb), path, 'compatible'],
                text=True, stderr=subprocess.DEVNULL)
        except subprocess.CalledProcessError:
            continue
        if compatible in value.split():
            subprocess.run(['fdtput', '-r', str(dtb), path], check=True)
            removed.append(path)
    if len(removed) != 1:
        raise RuntimeError(f'dtb: expected one {compatible} node, removed {removed}')


def boot(directory, cpus, archive, degraded=False, real_config=False,
         data_disk=None, without_rtc=False, without_storage=False):
    if degraded:
        name = 'core-timeout'
    elif real_config:
        name = 'kconf-real'
    elif without_storage:
        name = f'no-storage-smp{cpus}'
    elif without_rtc:
        name = f'no-rtc-smp{cpus}'
    else:
        name = f'{"resources" if archive else "bare"}-smp{cpus}'
    dtb = directory / f'{name}.dtb'
    machine = [QEMU, '-machine', os.environ.get('QEMU_MACHINE', 'virt,virtualization=off'),
               '-accel', ACCEL, '-cpu', CPU, '-smp', str(cpus), '-m', '512M',
               '-display', 'none', '-monitor', 'none', '-no-reboot', '-device', 'virtio-rng-pci']
    import qemu_dtb
    qemu_dtb.dump(machine, dtb)
    if without_rtc:
        remove_dtb_compatible(dtb, 'arm,pl031')
    args = 'loglevel=6 usb_gadget_functions=adb'
    if degraded:
        args += ' bootserial=serial0 rdinit=/bin/sh init.core_wait=1 init.core_timeout_ms=100'
    if real_config:
        args += ' kconf_selftest'
    command = machine + ['-dtb', str(dtb), '-kernel', str(OUTPUT / 'kernel.kern'),
                         '-append', args, '-serial', 'stdio']
    if archive:
        command += ['-initrd', str(OUTPUT / 'initramfs.cpio')]
    if data_disk and not degraded:
        command += ['-drive', f'if=none,file={data_disk},format=raw,id=earlydata',
                    '-device', 'virtio-blk-pci,drive=earlydata']
    data = bytearray()
    with (directory / f'{name}.log').open('wb') as log, (directory / f'{name}.qemu.log').open('wb') as error:
        guest = watch_guest(subprocess.Popen(command, stdin=subprocess.PIPE,
                                             stdout=subprocess.PIPE, stderr=error))

        def receive(marker, since=0):
            wait = Wait(f"{name} reports {marker!r}")
            while True:
                output = KERNEL_LOG.sub(b'', data[since:])
                if hasattr(marker, 'search'):
                    found = marker.search(output)
                else:
                    found = marker in data[since:] or marker in output
                if found:
                    return
                wait.check({"pid":guest.pid,"returncode":guest.poll(),
                            "console_tail":bytes(data[-1024:]).decode(errors='replace')})
                if select.select([guest.stdout], [], [], .2)[0]:
                    chunk = os.read(guest.stdout.fileno(), 65536)
                    if not chunk:
                        raise RuntimeError(f'{name}: EOF before {marker!r}; last console={bytes(data[-1024:])!r}')
                    data.extend(chunk)
                    log.write(chunk)
                    log.flush()
                    if b'PANIC' in data or b'Unhandled CPU Exception' in data:
                        raise RuntimeError(f'{name}: kernel failure; see {log.name}')
                elif not guest_running(guest):
                    raise RuntimeError(f'{name}: exited before {marker!r}; last console={bytes(data[-1024:])!r}')

        last_send = 0

        def send(command, login=False):
            nonlocal last_send
            if not login:
                receive(b'# ', since=last_send)
            last_send = len(data)
            guest.stdin.write(command.encode() + b'\n')
            guest.stdin.flush()

        def devctl_result(kind, command):
            tag = f'DEVCTL_{kind}'
            send(f"printf '%s_BEGIN\\n' {tag}; {command}; "
                 f"printf '%s_EXIT_%s\\n' {tag} \"$?\"")
            marker = tag.encode() + b'_EXIT_'
            receive(marker, since=last_send)
            status = data.index(marker, last_send)
            receive(b'\n', since=status)
            return parse_devctl(data[last_send:data.index(b'\n', status) + 1], tag.encode())

        def query_unit(unit_name):
            start = len(data)
            request = json.dumps({'name': unit_name}, separators=(',', ':'))
            tag = f'EARLY_{unit_name.upper()}'
            send(f"busctl --json call /system/esysmgr Get '{request}'; "
                 f"printf '{tag}_%s\\n' DONE")
            receive(f'{tag}_DONE'.encode(), since=start)
            reply = KERNEL_LOG.sub(b'', data[start:])
            replies = re.findall(rb'(?m)^\{"status":0,"value":.*', reply)
            if not replies:
                raise RuntimeError(f'{name}: {unit_name}: missing manager reply')
            return json.loads(replies[-1])['value']

        def json_property(path, prop, tag):
            start = len(data)
            send(f"printf '%s_BEGIN\\n' {tag}; busctl --json get {path} {prop}; "
                 f"printf '%s_EXIT_%s\\n' {tag} \"$?\"; printf '%s_END\\n' {tag}")
            receive(f'{tag}_END'.encode(), since=start)
            reply = KERNEL_LOG.sub(b'', data[start:])
            marker = re.escape(tag.encode())
            match = re.search(marker + rb'_BEGIN\r?\n(.*?)' + marker +
                              rb'_EXIT_(\d+)\r?\n' + marker + rb'_END', reply, re.S)
            if not match or match.group(2) != b'0':
                raise RuntimeError(f'{name}: {path} {prop} property read failed')
            result = json.loads(match.group(1))
            if (not isinstance(result, dict) or 'value' not in result or
                    ('status' in result and result['status'] != 0)):
                raise RuntimeError(f'{name}: {path} {prop} returned an invalid reply')
            return result['value']

        def shell_output(command, tag):
            start = len(data)
            send(f"printf '%s_BEGIN\\n' {tag}; {command}; "
                 f"printf '%s_EXIT_%s\\n' {tag} \"$?\"; printf '%s_END\\n' {tag}")
            receive(f'{tag}_END'.encode(), since=start)
            reply = KERNEL_LOG.sub(b'', data[start:])
            marker = re.escape(tag.encode())
            match = re.search(marker + rb'_BEGIN\r?\n(.*?)' + marker +
                              rb'_EXIT_(\d+)\r?\n' + marker + rb'_END', reply, re.S)
            if not match or match.group(2) != b'0':
                raise RuntimeError(f'{name}: command failed: {command}')
            return match.group(1)

        def json_call(path, method, tag, value=None):
            start = len(data)
            arg = f" '{value}'" if value is not None else ''
            send(f"busctl --json call {path} {method}{arg}; "
                 f"printf '{tag}_%s\\n' DONE")
            receive(f'{tag}_DONE'.encode(), since=start)
            reply = KERNEL_LOG.sub(b'', data[start:])
            replies = re.findall(rb'(?m)^\{"status":0,"value":.*', reply)
            if not replies:
                raise RuntimeError(f'{name}: {path} {method}: missing manager reply')
            return json.loads(replies[-1])['value']

        try:
            receive(b'Command line: ' + args.encode())
            if not degraded:
                receive(b'login: ')
                send('root', login=True)
            receive(b'# ')
            if real_config:
                receive(b'kconf real self test done: 3 passed, 0 failed')
            if degraded:
                receive(b'kernel boot completed')
            if not degraded:
                try:
                    json_call('/system/esysmgr', 'DaemonReload', 'ALARM_RELOAD')
                except RuntimeError as error:
                    raise RuntimeError(
                        f'{name}: esysmgr parser rejected alarmd during DaemonReload: {error}') from error
                if not without_rtc:
                    before = query_unit('alarmd')
                    if (before.get('status') != 'start-waiting' or
                            before.get('main-pid') or not before.get('wanted')):
                        raise RuntimeError(f'{name}: alarmd ran before the storage gate: {before}')
                if not without_storage:
                    if not data_disk:
                        raise RuntimeError(f'{name}: no /data disk attached')
                    start = len(data)
                    send("mkdir -p /data && mount -t ext4 -o rw /dev/vda /data && "
                         "printf 'EARLY_DATA_%s\\n' MOUNTED")
                    receive(b'EARLY_DATA_MOUNTED', since=start)
                if without_rtc:
                    for _ in range(100):
                        alarmd = query_unit('alarmd')
                        status = alarmd.get('status')
                        if (status == 'stopped' and
                                alarmd.get('result') == 'success' and
                                not alarmd.get('reason')):
                            break
                        if status == 'failed' or alarmd.get('result') == 'failed':
                            raise RuntimeError(f'{name}: alarmd failed without RTC: {alarmd}')
                        time.sleep(0.1)
                    else:
                        raise RuntimeError(f'{name}: alarmd did not stop cleanly without RTC')
                    count = bytes(data).count(b'alarmd: no RTC alarm support')
                    if count != 1:
                        raise RuntimeError(f'{name}: expected one no-RTC log line, got {count}')
                    units = json_call('/system/esysmgr', 'List', 'ALARMLIST')
                    failed = [unit for unit in units
                              if unit.get('status') == 'failed' or
                              unit.get('result') == 'failed']
                    if failed:
                        raise RuntimeError(f'{name}: failed units without RTC: {failed}')
                elif not without_storage:
                    for _ in range(100):
                        alarmd = query_unit('alarmd')
                        status = alarmd.get('status')
                        if (status in ('running', 'started') and
                                alarmd.get('result') == 'success' and
                                not alarmd.get('reason')):
                            break
                        if status in ('failed', 'skipped', 'stopped'):
                            raise RuntimeError(f'{name}: alarmd unit unhealthy: {alarmd}')
                        time.sleep(0.1)
                    else:
                        raise RuntimeError(f'{name}: alarmd did not become healthy')
                    deps = alarmd.get('deps') or {}
                    if ('dropbox-storage-ready' not in deps.get('requires', []) or
                            'dropbox-storage-ready' not in deps.get('after', [])):
                        raise RuntimeError(f'{name}: alarmd storage gate order is wrong: {deps}')
                    alarmd = query_unit('alarmd')
                    if (alarmd.get('status') not in ('running', 'started') or
                            alarmd.get('result') != 'success' or alarmd.get('reason')):
                        raise RuntimeError(f'{name}: alarmd did not survive esysmgr parsing its unit: {alarmd}')
                    unit_text = shell_output(
                        'cat /kifs/etc/esysmgr/units/alarmd.yaml', 'ALARMUNIT')
                    if (b'limit: 5' not in unit_text or b'delay: 30' not in unit_text or
                            b'interval: 3600' not in unit_text or
                            b'conditions:' in unit_text):
                        raise RuntimeError(f'{name}: alarmd restart policy or RTC condition is wrong')
                    alarms = json_property('/system/alarm', 'Alarms', 'ALARMALARMS')
                    if not isinstance(alarms, list):
                        raise RuntimeError(f'{name}: alarmd Alarms is not an array')
                    caps = json_property('/system/alarm', 'Capabilities', 'ALARMCAPS')
                    if (not isinstance(caps, dict) or
                            not all(isinstance(caps.get(key), int)
                                    for key in ('granularity_sec', 'range_min_sec',
                                                'range_max_sec', 'horizon_sec')) or
                            caps['granularity_sec'] < 1 or
                            caps['range_min_sec'] > caps['range_max_sec'] or
                            caps['horizon_sec'] < 0):
                        raise RuntimeError(f'{name}: alarmd Capabilities is invalid: {caps}')
            send("ls / && printf 'EARLY_LS_%s\\n' OK")
            receive(b'EARLY_LS_OK')
            start = len(data)
            send("rm -f /early-child-done; sh -c 'sleep 1; printf done > /early-child-done; exit 7'; "
                 "child_status=$?; test \"$child_status\" = 7 && "
                 "test -f /early-child-done && printf 'EARLY_CHILD_EXIT_%s\\n' \"$child_status\"")
            receive(b'EARLY_CHILD_EXIT_7', since=start)
            finished = data.index(b'EARLY_CHILD_EXIT_7', start) + len(b'EARLY_CHILD_EXIT_7')
            receive(b'# ', since=finished)
            start = len(data)
            send("test \"$(cat /early-child-done)\" = done && rm /early-child-done && "
                 "printf 'EARLY_AFTER_CHILD_%s\\n' OK")
            receive(b'EARLY_AFTER_CHILD_OK', since=start)
            start = len(data)
            send("sh -c 'exit 9' && printf 'EARLY_BAD_%s\\n' SUCCESS; "
                 "printf 'EARLY_FAILED_CHILD_%s\\n' \"$?\"")
            receive(b'EARLY_FAILED_CHILD_9', since=start)
            if b'EARLY_BAD_SUCCESS' in KERNEL_LOG.sub(b'', data[start:]):
                raise RuntimeError('failed child incorrectly ran the success branch')
            if not degraded:
                checks = (
                    "test -x /usr/bin/bootmenu",
                    "test -s /usr/share/auxiliaryos/apps/bootmenu.desktop && "
                    "test ! -L /usr/share/auxiliaryos/apps/bootmenu.desktop",
                    "test -s /usr/share/auxiliaryos/apps/terminal.desktop",
                    "test -s /usr/share/icons/auxiliaryos/auxiliaryos-logo.svg && "
                    "test -s /usr/share/icons/auxiliaryos/application.svg",
                    "test ! -e /usr/share/auxiliaryos/apps/touch-test.desktop && "
                    "test ! -e /usr/share/auxiliaryos/apps/screen-test.desktop && "
                    "test ! -e /usr/share/auxiliaryos/apps/lvgl-benchmark.desktop",
                )
                checks += tuple(
                    f"test -x /usr/bin/{app} && "
                    f"test -s /usr/share/auxiliaryos/apps/{app}.desktop && "
                    f"test -s /usr/share/icons/auxiliaryos/{app}.svg"
                    for app in ('abootimg', 'acpi', 'boot-linux', 'uefi-dxe-load',
                                'clipboard', 'pointer-test')
                )
                if archive:
                    # Translations ship in the resource archive, not in kifs.
                    checks += (
                        "test -s /usr/share/locale/zh_CN/LC_MESSAGES/"
                        "uefi-dxe-load.mo && "
                        "test -s /usr/share/locale/zh_TW/LC_MESSAGES/"
                        "uefi-dxe-load.mo",
                    )
                for index, command in enumerate(checks):
                    file_start = len(data)
                    send(command + f"; printf 'F%s_%s\\n' {index} \"$?\"")
                    prefix = f'F{index}_'.encode()
                    receive(re.compile(rb'(?m)^' + re.escape(prefix) + rb'[0-9]+\r?\n'),
                            since=file_start)
                    if parse_check_status(data[file_start:], prefix) != b'0':
                        raise RuntimeError(f'{name}: resource check failed: {command}')
            tests = ("test -x /kifs/bin/sh && test -x /usr/bin/busctl && "
                     "test ! -e /usr/bin/ktests && test ! -e /usr/bin/ktest && ")
            send(tests +
                 "mkdir -p /lib/firmware && printf firmware > /lib/firmware/early-test && "
                 "printf 'EARLY_SHELL_OK\\n'")
            receive(b'EARLY_SHELL_OK')
            if not degraded:
                send('busctl get /kernel/boot State')
                receive(b'"completed"')
                start = len(data)
                send("devctl show /bad//path; printf 'DEVCTL_SHOW_EXIT_%s\\n' $?; "
                     "devctl why /bad//path; printf 'DEVCTL_WHY_EXIT_%s\\n' $?")
                receive(b'DEVCTL_WHY_EXIT_1')
                listing = devctl_result('JSON', 'devctl --json list all')
                tree = devctl_result('TREE', 'devctl tree')
                send("printf 'EARLY_DEVCTL_%s\\n' DONE")
                receive(b'EARLY_DEVCTL_DONE')
                errors = KERNEL_LOG.sub(b'', data[start:])
                if (errors.count(b'Invalid argument') != 2 or
                        b'DEVCTL_SHOW_EXIT_1' not in errors or b'DEVCTL_WHY_EXIT_1' not in errors):
                    raise RuntimeError('devctl did not preserve server EINVAL')
                devices = json.loads(listing)
                tree_lines = [line for line in tree.decode(errors='strict').splitlines() if line.strip()]
                if (not isinstance(devices, list) or not devices or
                        not all(isinstance(device, dict) and device.get('Id') for device in devices) or
                        len(tree_lines) != len(devices)):
                    raise RuntimeError('devctl list JSON or tree output is incomplete')
                units = {}
                for unit_name in ('core', 'kernel-boot', 'base', 'default'):
                    start = len(data)
                    request = json.dumps({'name': unit_name}, separators=(',', ':'))
                    send(f"busctl --json call /system/esysmgr Get '{request}'; "
                         f"printf 'EARLY_%s_DONE\\n' {unit_name}")
                    receive(f'EARLY_{unit_name}_DONE'.encode())
                    reply = KERNEL_LOG.sub(b'', data[start:])
                    replies = re.findall(rb'(?m)^\{"status":0,"value":.*', reply)
                    if not replies:
                        raise RuntimeError(f'{unit_name}: missing manager reply')
                    units[unit_name] = json.loads(replies[-1])['value']
                    if units[unit_name]['status'] != 'started':
                        raise RuntimeError(f'{unit_name}: unit has not started')
                start = len(data)
                send("printf 'EARLY_APPS_%s\\n' BEGIN; "
                     "busctl --json get /system/applications Applications; "
                     "printf 'EARLY_APPS_EXIT_%s\\n' $?; printf 'EARLY_APPS_%s\\n' END")
                receive(b'EARLY_APPS_END')
                reply = KERNEL_LOG.sub(b'', data[start:])
                listing = re.search(rb'EARLY_APPS_BEGIN\r?\n(.*?)EARLY_APPS_EXIT_(\d+)\r?\nEARLY_APPS_END',
                                    reply, re.S)
                if not listing or listing.group(2) != b'0':
                    raise RuntimeError(f'{name}: base application registry command failed')
                applications = parse_registry(listing.group(1))
                if not isinstance(applications, list) or not all(
                        isinstance(application, dict) and isinstance(application.get('id'), str)
                        for application in applications):
                    raise RuntimeError(f'{name}: base application registry command '
                                       'returned invalid entries')
                identifiers = {application['id'] for application in applications}
                if (not {'bootmenu', 'terminal', 'calculator', 'settings', 'system-monitor',
                         'abootimg', 'acpi', 'boot-linux', 'uefi-dxe-load', 'clipboard',
                         'pointer-test'} <= identifiers or
                        {'touch-test', 'screen-test', 'lvgl-benchmark'} & identifiers):
                    raise RuntimeError(f'{name}: base application registry has incorrect entries')
            if degraded:
                guest.terminate()
                guest.wait(timeout=10)
            else:
                send('poweroff')
                receive(b'Powering off')
                wait_process(guest, f'{name} powers off')
                if guest.returncode:
                    raise RuntimeError(f'{name}: QEMU exited with {guest.returncode}')
        finally:
            if guest.poll() is None:
                guest.terminate()
                try:
                    guest.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    guest.kill()
                    guest.wait()
            guest.stdin.close()
            guest.stdout.close()
    text = data.decode(errors='replace')
    if degraded:
        markers = ['init: starting /bin/sh', 'core-ready timed out; continuing device probing',
                   'kernel boot completed']
        positions = [text.index(marker) for marker in markers]
        if positions != sorted(positions) or 'init core ready' in text:
            raise RuntimeError(f'{name}: degraded boot did not bypass the missing handshake')
        print(f'PASS {name}: missing CoreReady still reaches device probe completion and shell', flush=True)
        return
    markers = ['init: starting', 'init core ready', 'kernel boot completed']
    positions = [text.index(marker) for marker in markers]
    if positions != sorted(positions):
        raise RuntimeError(f'{name}: boot handshake order is wrong')
    if ('core' not in units['kernel-boot']['deps']['requires'] or
            'kernel-boot' not in units['base']['deps']['requires'] or
            'base' not in units['default']['deps']['requires']):
        raise RuntimeError(f'{name}: boot dependency chain is missing')
    if archive:
        if not positions[1] < text.index('initrd at') < positions[2]:
            raise RuntimeError(f'{name}: archive was unpacked outside the handshake')
    elif 'initrd at' in text:
        raise RuntimeError(f'{name}: unexpected archive')
    times = {}
    for marker in markers:
        match = re.search(r'\[\s*([0-9.]+)\].*' + re.escape(marker), text)
        if not match:
            raise RuntimeError(f'{name}: missing timestamp for {marker}')
        times[marker] = round(float(match[1]) * 1000, 3)
    print(f'PASS {name}: shell, kifs aliases, no test programs, handshake; ms={times}', flush=True)


def main():
    directory = OUTPUT / 'early-userspace'
    directory.mkdir(parents=True, exist_ok=True)
    data_disk = directory / 'data.img'
    with data_disk.open('wb') as image:
        image.truncate(16 * 1024 * 1024)
    subprocess.run([
        'mke2fs', '-q', '-F', '-t', 'ext4',
        '-O', '^dir_index,^metadata_csum,^metadata_csum_seed,^orphan_file,^dir_nlink',
        str(data_disk),
    ], check=True)
    print(f'Early userspace logs: {directory}', flush=True)
    for cpus, archive in ((1, False), (4, False), (1, True)):
        boot(directory, cpus, archive, data_disk=data_disk)
    boot(directory, 1, False, without_storage=True)
    boot(directory, 1, False, data_disk=data_disk, without_rtc=True)
    boot(directory, 1, False, degraded=True)
    boot(directory, 1, False, real_config=True, data_disk=data_disk)


def test_registry_rejects_invalid_utf8():
    try:
        parse_registry(b'\xff')
    except RuntimeError as error:
        assert isinstance(error.__cause__, UnicodeDecodeError)
        return
    raise AssertionError('non-UTF-8 registry payload must be rejected')


def test_devctl_result_uses_complete_exit_line():
    json_tag = b'DEVCTL_JSON'
    tree_tag = b'DEVCTL_TREE'
    begin = json_tag + b'_BEGIN\r\n'
    end = json_tag + b'_EXIT_0\r\n'
    body = b'[\r\n{"Id":"system_EXIT_","Name":"DEVCTL_JSON_EXIT_0"}\r\n]\r\n'
    log = b'[   2.2500]  INFO: devctl fixture: fragmented log\r\n'
    frame = begin + body + end
    tree_begin = tree_tag + b'_BEGIN\n'
    tree_end = tree_tag + b'_EXIT_0\n'
    tree = b'system  started  system\n  subtree_EXIT_  new  DEVCTL_TREE_EXIT_0\n'
    assert parse_devctl(begin + log + body + end, json_tag) == body
    assert parse_devctl(tree_begin + tree + tree_end, tree_tag) == tree

    # All byte boundaries, including the two CRLF bytes and the status digits.
    cases = {
        'out of order': end + frame,
        'duplicate begin': begin + frame,
        'duplicate complete frame': frame + frame,
        'duplicate exit': frame + end,
        'foreign exit': begin + body + tree_end,
        'foreign frame before matching exit': begin + tree_begin + tree + tree_end + body + end,
        'no newline': frame[:-1],
        'nonzero status': begin + body + json_tag + b'_EXIT_13\r\n',
    }
    cases.update({f'chunk prefix {i}': frame[:i] for i in range(len(frame))})
    accepted = []
    for name, payload in cases.items():
        try:
            parse_devctl(payload, json_tag)
        except RuntimeError:
            continue
        accepted.append(name)
    assert not accepted, f'invalid devctl frames accepted: {accepted}'


def test_check_status_requires_complete_line():
    assert parse_check_status(b'F0_0\r\n', b'F0_') == b'0'
    assert parse_check_status(b'F0_0\n', b'F0_') == b'0'
    assert parse_check_status(b'F0_0extra\r\n', b'F0_') is None
    assert parse_check_status(b'xF0_0\r\n', b'F0_') is None


if __name__ == '__main__':
    test_registry_rejects_invalid_utf8()
    test_devctl_result_uses_complete_exit_line()
    test_check_status_requires_complete_line()
    main()
