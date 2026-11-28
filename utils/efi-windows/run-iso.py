#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Own one Windows ISO boot, its physical EBS observer and native command oracle."""
import argparse
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time

from owner_progress import OwnerProgress
from owned_process import start as start_owned, stop


def diagnostic_ram(value):
    try:
        start, size = (int(part, 0) for part in value.split(':'))
    except ValueError as error:
        raise argparse.ArgumentTypeError('expected physical RAM START:SIZE integers') from error
    if start < 0 or size <= 0 or start + size > 1 << 48 or (start | size) & 4095:
        raise argparse.ArgumentTypeError('physical RAM must be page aligned and below 48 bits')
    return start, start + size


def native_smp(directory):
    data = json.loads((directory / 'native.json').read_text())
    if len(data['cpus']) != 4:
        raise RuntimeError('native debugger did not capture all four Windows CPUs')
    high = False
    for cpu in data['cpus']:
        registers = cpu['registers']
        if not int(registers.get('TTBR1_EL1', '0'), 16) or int(registers['cpsr'], 16) & 15 not in (0, 4, 5):
            raise RuntimeError('a Windows CPU did not enter the native OS address space')
        high |= int(registers['pc'], 16) >= 0xffff800000000000
    if not high:
        raise RuntimeError('no CPU was observed executing the native Windows kernel')
    if data.get('psci_error'):
        raise RuntimeError('the retained PSCI CPU entry records could not be captured')
    if 'psci' in data:
        slots = data['psci']
        if len(slots) != 4 or any(slot['state'] != 2 or slot['level'] != 1 or slot['result'] for slot in slots):
            raise RuntimeError('PSCI did not start every Windows CPU at the BSP handoff EL')
        if sum(bool(slot['calls']) for slot in slots) != 3:
            raise RuntimeError('PSCI did not record all three Windows AP starts')


def check_acpi_case(directory):
    checker = Path(__file__).with_name('acpi-check.py')
    report = directory / 'acpi-report.json'
    result = subprocess.run(
        [sys.executable, str(checker), '--input', str(directory), '--output', str(report)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120,
    )
    if result.returncode or not report.is_file():
        raise RuntimeError('ACPI checker did not pass: ' + result.stdout[-1000:])
    verdict = json.loads(report.read_text()).get('verdict')
    if verdict != 'pass':
        raise RuntimeError('ACPI checker verdict was ' + str(verdict))


def handoff_level(handoff, requested):
    level = handoff['level']
    if level not in (1, 2) or handoff.get('loader_level') != level or requested not in (0, level):
        raise RuntimeError('the physical EBS level did not match the loader')
    return level


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    parser.add_argument('--case', required=True)
    parser.add_argument('--version', required=True)
    parser.add_argument('--execution', choices=('el0', 'el1'), required=True)
    parser.add_argument('--target-level', type=int, choices=(0, 1, 2), default=0, help='0 verifies the loader current EL dynamically')
    parser.add_argument('--timeout', type=int, default=7200, help='Maximum seconds before verified physical EBS')
    parser.add_argument('--command-timeout', type=int, default=1800, help='Maximum native command observation seconds after EBS')
    parser.add_argument('--total-timeout', type=int, default=1800, help='Hard QEMU lifetime limit in seconds, including diagnostics')
    parser.add_argument('--boot-key-delay', type=float, default=5, help='Minimum continuous running seconds before observing the optical prompt')
    parser.add_argument('--acpi-source', choices=('generated', 'incoming'), help='Require ACPIWIN proof for this source')
    parser.add_argument('--acpi-probe', type=Path, help='ARM64 PE helper staged on the proof disk')
    parser.add_argument('--diagnostic-ram', action='append', type=diagnostic_ram, help='Actual physical RAM START:SIZE for read-only native diagnostics')
    parser.add_argument('command', nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if args.timeout <= 0 or args.command_timeout <= 0 or args.total_timeout <= 0 or args.boot_key_delay <= 0:
        parser.error('observation intervals must be positive')
    command = args.command[1:] if args.command[:1] == ['--'] else args.command
    if not command:
        parser.error('missing QEMU command')
    directory = args.directory.resolve()
    source = Path(__file__).resolve().parent
    if args.acpi_source and (not args.acpi_probe or not args.acpi_probe.is_file()):
        parser.error('--acpi-source requires an existing --acpi-probe')
    environment = dict(os.environ, EFI_WINDOWS_DIRECTORY=str(directory), EFI_WINDOWS_LEVEL=str(args.target_level), EFI_WINDOWS_CASE=args.case)
    if args.acpi_source:
        environment['EFI_WINDOWS_ACPI'] = args.acpi_source
    else:
        environment.pop('EFI_WINDOWS_ACPI', None)
    if args.diagnostic_ram:
        environment['EFI_WINDOWS_RAM_RANGES'] = json.dumps(args.diagnostic_ram)
    else:
        environment.pop('EFI_WINDOWS_RAM_RANGES', None)
    children = []
    owned = {}
    streams = []
    guest = console = debugger = commands = prompt = None
    handoff_verified = False
    outcome = 'interrupted'
    progress = OwnerProgress(directory)
    deadline = time.monotonic() + args.timeout

    def start(arguments, filename, **options):
        stream = (directory / filename).open('xb')
        streams.append(stream)
        child = start_owned(arguments, stdin=subprocess.DEVNULL, stdout=stream, stderr=subprocess.STDOUT, **options)
        children.append(child)
        owned[filename] = child
        return child

    def capture_native():
        if guest is None or guest.poll() is not None or (directory / 'native.json').exists():
            return
        capture = start(
            ['gdb', '-batch', '-nx', '-q', str(directory / 'kernel.elf'), '-ex', 'set pagination off',
             '-ex', 'set confirm off', '-ex', f'target remote {directory / "gdb.sock"}',
             '-ex', f'source {source / "handoff-gdb.py"}', '-ex', 'detach'],
            'native-gdb.log', env=dict(environment, EFI_WINDOWS_CAPTURE_ONLY='1'),
        )
        try:
            capture.wait(timeout=120 if environment.get('EFI_WINDOWS_DUMP_NATIVE') == '1' else 20)
        finally:
            stop(capture)

    try:
        guest = start(['timeout', '--signal=KILL', str(args.total_timeout), *command], 'qemu.log')
        deadline = time.monotonic() + args.timeout
        progress.record('starting', deadline, owned, force=True)
        ready = time.monotonic() + 10
        while not all((directory / name).is_socket() for name in ('gdb.sock', 'qmp.sock', 'uart.sock')):
            if guest.poll() is not None or time.monotonic() >= ready:
                raise RuntimeError('QEMU did not create the owned diagnostic sockets')
            time.sleep(.02)
        console = start(
            [sys.executable, str(source / 'catalog-console.py'), str(directory), '--stop-desktop',
             '--execution', args.execution, '--observe-seconds', str(args.timeout), '--no-boot-key'],
            'controller.log',
        )
        debugger = start(
            ['gdb', '-batch', '-nx', '-q', str(directory / 'kernel.elf'), '-ex', 'set pagination off',
             '-ex', 'set confirm off', '-ex', f'target remote {directory / "gdb.sock"}',
             '-ex', f'source {source / "handoff-gdb.py"}', '-ex', 'detach'],
            'handoff-gdb.log', env=environment,
        )
        prompt = start(
            [sys.executable, str(source / 'boot-prompt.py'), str(directory), '--timeout', str(args.timeout),
             '--initial-delay', str(args.boot_key_delay)],
            'boot-prompt.log', env=dict(os.environ, OMP_THREAD_LIMIT='1'),
        )
        progress.record('pre-ebs', deadline, owned, force=True)
        while True:
            progress.record('pre-ebs', deadline, owned)
            if (directory / 'handoff.json').exists():
                debugger.wait(timeout=5)
                handoff = json.loads((directory / 'handoff.json').read_text())
                if debugger.returncode:
                    raise RuntimeError('the physical EBS level was not verified')
                level = handoff_level(handoff, args.target_level)
                handoff_verified = True
                break
            if guest.poll() is not None or debugger.poll() is not None or console.poll() is not None:
                raise RuntimeError('Windows EFI boot ended before verified physical EBS; see captured diagnostics')
            if prompt.poll() not in (None, 0):
                raise RuntimeError('original optical prompt control failed; see boot-prompt.log')
            if time.monotonic() >= deadline:
                raise RuntimeError('the EFI observation interval ended before physical EBS')
            time.sleep(.1)
        stop(prompt)
        stop(console)
        print(f'OBSERVING: actual EFI {args.execution} returned physical EL{level}; native command oracle starting', flush=True)
        deadline = time.monotonic() + args.command_timeout
        commands = start(
            [sys.executable, str(source / 'command-console.py'), str(directory), '--result-image', str(directory / 'result.img'),
             '--case', args.case, '--version', args.version, '--cpus', '4', '--require-optical', '--snapshot',
             '--timeout', str(args.command_timeout)] + (['--acpi-proof'] if args.acpi_source else []),
            'native-commands.log',
        )
        progress.record('native', deadline, owned, force=True)
        while commands.poll() is None:
            progress.record('native', deadline, owned)
            if guest.poll() is not None or time.monotonic() >= deadline:
                raise RuntimeError('native Windows observation ended without command acceptance')
            time.sleep(.1)
        if commands.returncode:
            raise RuntimeError('Windows did not publish fresh native command/optical/SMP proof')
        capture_native()
        native_smp(directory)
        if args.acpi_source:
            check_acpi_case(directory)
            print('WINDOWS-ACPI-PASS: EFI graph and Windows proof matched', flush=True)
        outcome = 'passed'
        print(f'PASS: Windows {args.version}, actual {args.execution}->EL{level}, four native CPUs, USB and original ISO', flush=True)
    except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired):
        outcome = 'failed'
        stop(commands)
        if handoff_verified and guest is not None and guest.poll() is None:
            storage = None
            try:
                storage = start(
                    [sys.executable, str(source / 'native-storage.py'), str(directory)],
                    'native-storage.log', env=dict(environment, OMP_THREAD_LIMIT='1'),
                )
                storage.wait(timeout=180)
            except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
                print('Storage diagnostic: ' + str(error), file=sys.stderr, flush=True)
            finally:
                stop(storage)
        raise
    finally:
        progress.record('cleaning', deadline, owned, force=True, outcome=outcome)
        stop(commands)
        stop(prompt)
        stop(console)
        stop(debugger, interrupt=True)
        try:
            capture_native()
        except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
            print('Diagnostic capture: ' + str(error), file=sys.stderr, flush=True)
        for child in reversed(children):
            stop(child)
        for stream in streams:
            stream.close()
        progress.record('cleaned', deadline, owned, force=True, outcome=outcome)
        progress.close()
        print('CLEANED: owned QEMU, GDB, UART, prompt and command processes', flush=True)


if __name__ == '__main__':
    def cancelled(signum, _frame):
        raise SystemExit(f'Windows ISO acceptance cancelled by signal {signum}')

    signal.signal(signal.SIGTERM, cancelled)
    signal.signal(signal.SIGHUP, cancelled)
    try:
        run()
    except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
        raise SystemExit('INCOMPLETE: ' + str(error))
