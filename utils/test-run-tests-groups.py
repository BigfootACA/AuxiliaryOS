#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise the suite's actual Bash selection and alias functions without booting."""
from concurrent.futures import ThreadPoolExecutor
import functools
import hashlib
from pathlib import Path
import json
import io
import os
import re
import signal
import socket
import subprocess
import sys
import tempfile
import time
import unittest


def host_scaled_timeout(base):
    """Scale nested runner budgets with host load instead of a blind bump."""
    try:
        load = os.getloadavg()[0]
    except OSError:
        load = 0.0
    cpus = max(1, os.cpu_count() or 1)
    return min(base * 10, max(base, int(base * (1.0 + load / cpus))))


RUNNER = Path(os.environ.get(
    'RUN_TESTS_GROUPS_RUNNER', Path(__file__).with_name('run-tests.sh'))).resolve()
SOURCE = RUNNER.read_text()
# A suite that runs this check exports its log directory, images and guest
# settings; a nested runner must see none of them.
HOST_ENV = {name: os.environ[name] for name in (
    'PATH', 'HOME', 'USER', 'LANG', 'LC_ALL', 'TMPDIR', 'PYTHONDONTWRITEBYTECODE')
    if name in os.environ}


def process_stat(pid):
    try:
        stat = (Path('/proc') / str(pid) / 'stat').read_text()
        fields = stat.rpartition(')')[2].split()
        return fields[0], int(fields[19])
    except (FileNotFoundError, ProcessLookupError, ValueError, IndexError):
        return None


def process_identity(pid):
    stat = process_stat(pid)
    return None if stat is None or stat[0] == 'Z' else stat[1]


def process_descendants(pid):
    found = []
    pending = [pid]
    while pending:
        parent = pending.pop()
        try:
            children = (Path('/proc') / str(parent) / 'task' / str(parent) /
                        'children').read_text().split()
        except (FileNotFoundError, ProcessLookupError):
            continue
        for child in map(int, children):
            found.append(child)
            pending.append(child)
    return found


def process_command(pid):
    try:
        command = (Path('/proc') / str(pid) / 'cmdline').read_bytes()
        return command.replace(b'\0', b' ')
    except (FileNotFoundError, ProcessLookupError):
        return b''


def process_fds(pid):
    directory = Path('/proc') / str(pid) / 'fd'
    try:
        links = []
        for fd in directory.iterdir():
            try:
                links.append(f'{fd.name}->{fd.resolve(strict=False)}')
            except OSError:
                pass
        return ' '.join(sorted(links))
    except (FileNotFoundError, ProcessLookupError):
        return ''


@functools.lru_cache(maxsize=None)
def definitions():
    groups = '\n'.join(re.findall(r'^VALID_GROUPS=.*$', SOURCE, re.M))
    known_start = SOURCE.index('KNOWN_CASE_NAMES=')
    known_end = SOURCE.index('\nOF_CASES=', known_start)
    known = SOURCE[known_start:known_end]
    names = ('group_is_valid', 'case_has_group', 'case_is_known', 'load_case_groups',
             'case_group', 'case_groups', 'case_is_registered',
             'case_dependencies', 'group_dependency_runs_case',
             'of_case_baseline', 'validate_of_selection',
             'validate_group_registry', 'select_groups', 'case_is_selectable',
             'register_case', 'group_selected', 'group_matches_case',
             'group_runs_case', 'f2fs_recovery_skip_reason', 'expected_log',
             'record_case_log', 'record_group_case', 'record_group_check',
             'expect_in', 'fat_check_host_image')
    return groups + '\n' + known + '\n' + '\n'.join(
        re.search(r'^' + name + r'\(\)\{\n.*?^\}', SOURCE, re.M | re.S)[0]
        for name in names)


class Groups(unittest.TestCase):
    def run_shell(self, script, ok=True):
        result = subprocess.run(['bash', '-c', definitions() + '\n' + script,
                                 str(RUNNER)], env=HOST_ENV, capture_output=True, text=True)
        self.assertEqual(result.returncode == 0, ok, result.stdout + result.stderr)
        return result.stdout.strip()

    def test_registry(self):
        self.run_shell('validate_group_registry')

    def test_exact_selection(self):
        self.run_shell('RUN_GROUP_LIST=(kconf); group_runs_case kconf && '
                       '! group_runs_case all-smp1 && ! group_runs_case early-userspace')
        self.run_shell('RUN_GROUP_LIST=(efi-grub); group_selected efi-grub && '
                       '! group_runs_case all-smp1 && ! group_runs_case early-userspace')
        self.run_shell('RUN_GROUP_LIST=(of-api); group_runs_case of-api-smp1 && '
                       '! group_runs_case all-smp1')

    def test_ext_selection_does_not_pull_smp_producers(self):
        self.run_shell('RUN_TEST_GROUPS=ext; select_groups; '
                       'group_runs_case ext && ! group_runs_case all-smp1 && '
                       '! group_runs_case all-kernel-smp1')

    def test_prefix_case_selection(self):
        for group, case in [('boot', 'boot-config'),
                            ('window', 'window-manager'),
                            ('video', 'video-memory'),
                            ('gui', 'gui-lvgl')]:
            with self.subTest(group=group):
                self.run_shell(f'RUN_GROUP_LIST=({group}); '
                               f'group_runs_case {case} && '
                               '! group_runs_case kconf')

    def test_unselected_group_alias_does_not_recurse(self):
        self.run_shell('RUN_GROUP_LIST=(gesture2); group_runs_case gesture2')
        result = subprocess.run(
            ['bash', '-c', definitions() +
             '\nRUN_GROUP_LIST=(dvfs); ! group_runs_case gesture2', str(RUNNER)],
            capture_output=True, text=True, timeout=2)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_gesture_group_pulls_gesture2_without_reverse_recursion(self):
        self.run_shell('RUN_GROUP_LIST=(gesture); group_runs_case gesture2')
        self.run_shell('RUN_GROUP_LIST=(gesture2); group_runs_case gesture2; '
                       '! group_runs_case gesture')

    def test_all_smp1_does_not_select_bare(self):
        self.run_shell('RUN_GROUP_LIST=(all-smp1); '
                       'group_runs_case all-kernel-smp1 && '
                       'group_runs_case all-smp1 && '
                       '! group_runs_case bare-smp1 && '
                       '! group_runs_case bare-smp4')

    def test_assertion_groups_pull_kernel_producer(self):
        for group in ('mm', 'drivers', 'fat'):
            with self.subTest(group=group):
                self.run_shell(f'RUN_GROUP_LIST=({group}); '
                               'group_runs_case all-kernel-smp1 && '
                               'group_runs_case all-smp1')

    def test_irq_selection_pulls_both_smp_producers(self):
        self.run_shell('RUN_GROUP_LIST=(irq); group_runs_case all-kernel-smp1 && '
                       'group_runs_case all-smp1 && group_runs_case all-smp4 && '
                       'group_runs_case irq-smp1 && group_runs_case irq-smp4')

    def test_irq_checks_follow_their_log_producer(self):
        self.run_shell('RUN_GROUP_LIST=(all-smp1); group_runs_case irq-smp1 && '
                       '! group_runs_case irq-smp4')
        self.run_shell('RUN_GROUP_LIST=(all-smp4); group_runs_case irq-smp4 && '
                       '! group_runs_case irq-smp1')
        self.run_shell('RUN_GROUP_LIST=(irq); group_runs_case irq-smp1 && '
                       'group_runs_case irq-smp4')

    def test_exact_irq_selection_pulls_producers(self):
        self.run_shell('RUN_GROUP_LIST=(irq-smp1); '
                       'group_runs_case all-kernel-smp1 && '
                       'group_runs_case all-smp1 && '
                       '! group_runs_case all-smp4')
        self.run_shell('RUN_GROUP_LIST=(irq-smp4); '
                       'group_runs_case all-smp4 && '
                       '! group_runs_case all-smp1')

    def test_exact_arch_cases_pull_their_producers(self):
        self.run_shell('RUN_GROUP_LIST=(smccc-smp1); group_runs_case smccc-smp1')
        self.run_shell('RUN_GROUP_LIST=(riscv-task-irq-smp4); group_runs_case riscv-task-irq-smp4')
        self.run_shell('RUN_GROUP_LIST=(irq-action-race-smp1); group_runs_case irq-action-race-smp1')

    def test_exact_gunyah_cases_pull_smp4_producer(self):
        self.run_shell('RUN_GROUP_LIST=(gunyah-rpc-smp4); group_runs_case gunyah-smp4')
        self.run_shell('RUN_GROUP_LIST=(gunyah-backend-smp4); group_runs_case gunyah-smp4')

    def test_bootmgrd_firmware_result_selects_only_firmware_case(self):
        selected = self.run_shell(
            'RUN_GROUP_LIST=(bootmgrd-firmware-result); '
            'for name in bootmgrd-ovmf-firmware bootmgrd-ovmf-mock '
            'bootmgrd-selftest; do '
            'group_runs_case "$name" && echo "$name"; done; true')
        self.assertEqual(selected.splitlines(), ['bootmgrd-ovmf-firmware'])
        groups = self.run_shell('case_groups bootmgrd-ovmf-firmware')
        self.assertIn('bootmgrd-firmware-result', groups.splitlines())

    def test_bootmem_group_pulls_kernel_producers(self):
        self.run_shell('RUN_TEST_GROUPS=bootmem; select_groups; '
                       'group_runs_case all-kernel-smp1 && group_runs_case all-smp1')

    def test_every_registered_exact_name_selects_a_case(self):
        self.run_shell('for name in $KNOWN_CASE_NAMES; do '
                       'RUN_GROUP_LIST=("$name"); CASE_REGISTRY=(); '
                       'SELECTED_CASES=(); register_case "$name"; '
                       '[ "${#SELECTED_CASES[@]}" -gt 0 ] || exit 1; '
                       'done')
        self.run_shell('RUN_GROUP_LIST=(all-kernel-smp1); '
                       'CASE_REGISTRY=(); SELECTED_CASES=(); '
                       'register_case all-kernel-smp1; register_case all-smp1; '
                       '[ "${#SELECTED_CASES[@]}" = 1 ] && '
                       '[ "${SELECTED_CASES[0]}" = all-kernel-smp1 ]')

    def test_new_group_cases_use_open_registration(self):
        self.run_shell('RUN_GROUP_LIST=(all); CASE_REGISTRY=(); '
                       'SELECTED_CASES=(); '
                       'register_case ff-handheld-smoke; register_case window-caps; '
                       '[ "${#SELECTED_CASES[@]}" = 2 ]')

    def test_irq_checks_have_matching_logs_for_each_selection(self):
        script = r'''
LOGDIR="${0%/*}/.irq-check.$$"
trap 'rm -rf "$LOGDIR"' EXIT
mkdir "$LOGDIR"
reset_checks(){
    CASE_REGISTRY=(); SELECTED_CASES=(); CASE_LOGS=(); GROUP_CASES=()
    TESTS=0; FAILURES=0
}
reset_checks
printf '%s\n' 'interrupt controller: gic-v3' 'clockevent: arch_sys_timer irq 27 at 100 Hz' \
    'pass: the cpu comes back from a task that never yields' >"$LOGDIR/all-smp1.log"
cp "$LOGDIR/all-smp1.log" "$LOGDIR/plain.log"
RUN_GROUP_LIST=(all-smp1)
expect_in irq-smp1 "$LOGDIR/all-smp1.log" 'interrupt controller: gic-v[23]' irq1
expect_in irq-smp1 "$LOGDIR/all-smp1.log" 'clockevent: arch_sys_timer irq [0-9]+ at [0-9]+ Hz' irq2
expect_in irq-smp1 "$LOGDIR/plain.log" 'pass: the cpu comes back from a task that never yields' irq3
expect_in irq-smp4 "$LOGDIR/all-smp4.log" 'irq-selftest' irq4
[ "$FAILURES" = 0 ]
reset_checks
printf '%s\n' 'irq-selftest: irq 27/hw 100 arch_sys_timer: 1 interrupts (enabled)' \
    '100 interrupts serviced, 0 spurious' >"$LOGDIR/all-smp4.log"
RUN_GROUP_LIST=(all-smp4)
expect_in irq-smp4 "$LOGDIR/all-smp4.log" 'irq-selftest: irq 27/hw [0-9]+ arch_sys_timer: [1-9][0-9]* interrupts \(enabled\)' irq5
expect_in irq-smp4 "$LOGDIR/all-smp4.log" '[0-9]+ interrupts serviced, 0 spurious' irq6
expect_in irq-smp1 "$LOGDIR/all-smp1.log" 'interrupt controller' irq7
[ "$FAILURES" = 0 ]
reset_checks
RUN_GROUP_LIST=(irq)
expect_in irq-smp1 "$LOGDIR/all-smp1.log" 'interrupt controller: gic-v[23]' irq8
expect_in irq-smp1 "$LOGDIR/all-smp1.log" 'clockevent: arch_sys_timer irq [0-9]+ at [0-9]+ Hz' irq9
expect_in irq-smp1 "$LOGDIR/plain.log" 'pass: the cpu comes back from a task that never yields' irq10
expect_in irq-smp4 "$LOGDIR/all-smp4.log" 'irq-selftest: irq 27/hw [0-9]+ arch_sys_timer: [1-9][0-9]* interrupts \(enabled\)' irq11
expect_in irq-smp4 "$LOGDIR/all-smp4.log" '[0-9]+ interrupts serviced, 0 spurious' irq12
[ "$FAILURES" = 0 ]
'''
        self.run_shell(script)

    def test_all(self):
        self.run_shell('RUN_GROUP_LIST=(all); group_runs_case kconf && '
                       'group_runs_case all-smp1 && group_runs_case memtestdbg && '
                       'group_selected runner-groups && ! group_selected userdata')
        self.run_shell('RUN_GROUP_LIST=(all userdata); group_selected userdata')

    def test_bootmgrd(self):
        for case in ('startup', 'selftest', 'writer', 'ovmf-mock',
                     'ovmf-firmware', 'no-runtime'):
            self.run_shell(f'RUN_GROUP_LIST=(bootmgrd); group_runs_case bootmgrd-{case}')

    def test_aliases(self):
        for group, case in [('memtest', 'memtestdbg'), ('uefi', 'uefi-smp4'),
                            ('product', 'product-programs'),
                            ('of-api', 'of-api-high-index-smp4'),
                            ('plain', 'all-smp1'), ('debug', 'all-smp1'),
                            ('verbose', 'all-smp4'),
                            ('nomap', 'nomap-smp1'), ('nomap', 'nomap-smp4'),
                            ('efi-nv', 'efi-nv-smp1'),
                            ('efi-el1', 'efi-el1-vhe-smp4'),
                            ('dvfs', 'dvfs-smp4'), ('gunyah', 'gunyah-backend-smp4'),
                            ('media', 'media-gst'),
                            ('splitwin', 'splitwin-scene-smp1'),
                            ('splitwin', 'splitwin-scene-smp4'),
                            ('boot', 'boot-config'), ('bare', 'bare-smp1'),
                            ('bare', 'bare-smp4'), ('bare-smp4', 'bare-smp4'),
                            ('dmabuf', 'dmabuf-smp1'), ('dmabuf', 'dmabuf-smp4'),
                            ('userdata', 'userdata-qemu-fixtures')]:
            with self.subTest(group=group):
                self.run_shell(f'RUN_GROUP_LIST=({group}); group_runs_case {case} && '
                               '! group_runs_case kconf')

    def test_workingset_group_is_explicit(self):
        self.assertIn('if group_selected workingset;then', SOURCE)
        self.assertNotIn('if [ "${RUN_TEST_GROUPS:-all}" != all ];then', SOURCE)

    def test_alias_selection_does_not_reenter_lookup(self):
        self.run_shell('FUNCNEST=2; RUN_GROUP_LIST=(gesture); '
                       'group_runs_case gesture2 && '
                       'RUN_GROUP_LIST=(all-kernel) && ! group_runs_case gesture2')

    def test_of_api_and_bluetooth_aliases(self):
        self.run_shell('RUN_GROUP_LIST=(of-api); group_runs_case of-api-smp1 && '
                       '! group_runs_case kconf')

    def test_of_api_exact_case_is_not_another_case(self):
        self.run_shell('RUN_GROUP_LIST=(of-api-smp4); '
                       'group_runs_case of-api-smp4 && '
                       '! group_runs_case of-api-smp1 && '
                       '! group_runs_case of-api-high-auto-smp4')
        self.run_shell('RUN_GROUP_LIST=(bluetooth); '
                       'group_runs_case bluetooth-backend && '
                       '! group_runs_case kconf')

    def test_shared_boot_variants(self):
        for group in ('plain', 'debug', 'initrd', 'memtest'):
            self.run_shell(f'RUN_GROUP_LIST=({group}); group_runs_case all-kernel-smp1 && '
                           '! group_runs_case all-smp4')
        self.run_shell('RUN_GROUP_LIST=(verbose); ! group_runs_case all-smp1 && '
                       '! group_runs_case all-kernel-smp1')
        self.run_shell('RUN_GROUP_LIST=(irq); group_runs_case all-smp1 && group_runs_case all-smp4')
        for legacy, expected in [('plain', 'all-smp1'), ('debug', 'all-smp1'),
                                 ('verbose', 'all-smp4')]:
            self.assertEqual(self.run_shell(f'LOGDIR=/logs; expected_log {expected} /logs/{legacy}.log'),
                             f'/logs/{expected}.log')
    def test_registration_and_logs(self):
        self.run_shell('RUN_GROUP_LIST=(all); CASE_REGISTRY=(); '
                       'register_case all-smp1; register_case memtestdbg; '
                       '[ "${#CASE_REGISTRY[@]}" = 2 ]')
        self.assertEqual(self.run_shell('LOGDIR=/logs; expected_log /logs/memtest.log'),
                         '/logs/memtest.log')

    def test_counts_include_boot_and_assertions_only(self):
        for function in ('run_case', 'expect_in', 'expect_count'):
            body = re.search(r'^' + function + r'\(\)\{\n.*?^\}', SOURCE,
                             re.M | re.S)[0]
            self.assertEqual(body.count('TESTS=$((TESTS+1))'), 1, function)
        body = re.search(r'^register_case\(\)\{\n.*?^\}', SOURCE, re.M | re.S)[0]
        self.assertNotIn('TESTS=', body)

    def test_unknown_case_rejected(self):
        self.run_shell('RUN_GROUP_LIST=(all); register_case unknown-case', ok=False)
        self.run_shell('RUN_GROUP_LIST=(all); register_case "invalid/name"', ok=False)

    def test_missing_fat_image_is_failure(self):
        output = self.run_shell(
            'TESTS=0; FAILURES=0; '
            'fat_check_host_image /no/such/image /no/such/log; rc=$?; '
            'printf "%s %s %s\n" "$rc" "$TESTS" "$FAILURES"; exit "$rc"',
            ok=False)
        self.assertIn('FAIL fat: missing host verification image', output)
        self.assertIn('1 1 1', output)

    def test_unknown_group_rejected(self):
        self.run_shell('RUN_TEST_GROUPS=unknown-group; select_groups', ok=False)

    def test_case_name_selection_is_exact(self):
        self.run_shell('RUN_TEST_GROUPS=boot-config; select_groups; '
                       '[ "${RUN_GROUP_LIST[0]}" = boot-config ]')
        self.run_shell('RUN_TEST_GROUPS=boot-confg; select_groups', ok=False)

    def test_recycler_group_selects_and_records_ui_cases(self):
        self.run_shell('RUN_TEST_GROUPS=recycler; select_groups; '
                       'GROUP_CASES=(); CASE_REGISTRY=(); SELECTED_CASES=(); '
                       'for name in gui-lvgl registry-editor file-manager log-viewer; do '
                       'register_case "$name"; record_group_case "$name"; done; '
                       '[ "${#SELECTED_CASES[@]}" = 4 ] || exit 1; '
                       'for name in gui-lvgl registry-editor file-manager log-viewer; do '
                       'found=0; for pair in "${GROUP_CASES[@]}"; do '
                       '[ "$pair" = "recycler:$name" ] && found=1; done; '
                       '[ "$found" = 1 ] || exit 1; done')

    def test_exact_of_case_requires_its_baseline(self):
        self.run_shell('RUN_TEST_GROUPS=of-api-high-auto-smp1; select_groups', ok=False)
        self.run_shell('RUN_TEST_GROUPS=of-api-smp1,of-api-high-auto-smp1; '
                       'select_groups; validate_of_selection')

    def test_empty_selection_rejected(self):
        self.run_shell('RUN_TEST_GROUPS=; select_groups', ok=False)

    def test_per_group_zero_selection_is_not_masked(self):
        self.run_shell('RUN_TEST_GROUPS=boot,of-api; select_groups; '
                       'GROUP_CASES=(boot:boot-config); '
                       'found=0; for pair in "${GROUP_CASES[@]}";do '
                       '[ "${pair%%:*}" = boot ] && found=1; done; '
                       '[ "$found" = 1 ]; found=0; '
                       'for pair in "${GROUP_CASES[@]}";do '
                       '[ "${pair%%:*}" = of-api ] && found=1; done; '
                       '[ "$found" = 0 ]')

    def test_host_group_is_recorded(self):
        self.run_shell('GROUP_CASES=(); record_group_check early-userspace; '
                       '[ "${GROUP_CASES[0]}" = early-userspace:host-check ]')

    def test_missing_case_log_rejected(self):
        self.run_shell('CASE_LOGS=(case:/missing/log); '
                       'for pair in "${CASE_LOGS[@]}";do '
                       'name=${pair%%:*}; log=${pair#*:}; '
                       '[ -s "$log" ] || exit 1; done', ok=False)

    def test_f2fs_recovery_skip_conditions(self):
        self.run_shell('ARCH=riscv64; '
                       '[ "$(f2fs_recovery_skip_reason)" = "arm64 guest architecture" ]')
        self.run_shell('ARCH=arm64 PATH=/nonexistent QEMU=qemu-f2fs-missing '
                       'CC=aarch64-gcc-missing; '
                       '[ "$(f2fs_recovery_skip_reason)" = "mkfs.f2fs" ]')

    def test_mainline_coverage_groups(self):
        groups = ' '.join(re.findall(r'^VALID_GROUPS=.*$', SOURCE, re.M))
        cases = {
            'zram': ('zram', 'run_case "zram"'),
            'wallpaper': ('wallpaper', 'run_case "wallpaperd"',
                          'run_case "wallpaper-shell"'),
            'settings': ('gui-shell-prefs', 'run_case "gui-shell-prefs"'),
            'adb': ('adb', 'test-adb-service-creds.py'),
            'f2fs-recovery': ('f2fs-recovery',
                             'utils/tests/f2fs-recovery.py'),
            'ext4-disk': ('ext4-disk', 'utils/tests/ext4-disk.py'),
        }
        for group, required in cases.items():
            with self.subTest(group=group):
                self.assertIn(group, groups)
                for item in required[1:]:
                    self.assertIn(item, SOURCE)
                self.run_shell(f'RUN_GROUP_LIST=({group}); '
                               f'group_selected {group}')

    def test_guest_cpu_helper_clears_legacy_environment(self):
        code = (
            'import os, sys; '
            f'sys.path.insert(0, {str(RUNNER.parent)!r}); '
            'from qemu_env import capture_guest_cpu, default_guest_cpu; '
            'cpu = capture_guest_cpu(); '
            "assert cpu == 'cortex-a53'; "
            "assert 'QEMU_CPU' not in os.environ; "
            "assert default_guest_cpu('tcg', cpu) == 'cortex-a53'; "
            "assert default_guest_cpu('tcg') == 'cortex-a710'"
        )
        env = dict(os.environ, QEMU_CPU='cortex-a53')
        env.pop('GUEST_QEMU_CPU', None)
        result = subprocess.run([sys.executable, '-c', code], env=env,
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


class Runner(unittest.TestCase):
    def setUp(self):
        scratch_dir = os.environ.get(
            'RUNNER_TEST_TMPDIR', os.environ.get('O', RUNNER.parent.parent))
        self.scratch = tempfile.TemporaryDirectory(
            prefix='runner-groups-', dir=scratch_dir)
        self.addCleanup(self.scratch.cleanup)
        self.directory = Path(self.scratch.name)
        # Keep nested host checks away from the staged tree and build output.
        self.runner = self.directory / 'tree' / 'utils' / 'run-tests.sh'
        self.runner.parent.mkdir(parents=True)
        self.runner.symlink_to(RUNNER)
        (self.runner.parent / 'qemu-dumpdtb.sh').symlink_to(
            RUNNER.with_name('qemu-dumpdtb.sh'))
        (self.runner.parent / 'run-tests-isolate.py').symlink_to(
            RUNNER.with_name('run-tests-isolate.py'))
        for name in ('test-ipcbus-method-policy-checker.py',
                     'test-ipcbus-window-policy.py',
                     'test-ipcbus-session-policy.py',
                     'test-ipcbus-vm-policy.py',
                     'test-ipcbus-method-policy.py',
                     'test-confd-desktop.py',
                     'test-confd-desktop-harness.py',
                     'test-account-tables.py',
                     'atomic-warning-check.py', 'fat-test-image.py',
                     'klog-logfs-test.py', 'test-userdata-rw-fixture.py',
                     'rofs-fixture.py', 'rofs-faketime.c'):
            (self.runner.parent / name).symlink_to(RUNNER.with_name(name))
        ownership = self.runner.parent / 'check-esysmgr-network-ownership.sh'
        ownership.write_text('#!/bin/sh\nexit 0\n')
        ownership.chmod(0o755)
        for name in ('kernel/kernel/test.c', 'user/esysmgr/main.c'):
            source = self.runner.parent.parent / name
            source.parent.mkdir(parents=True)
            source.symlink_to(RUNNER.parent.parent / name)
        for name in ('ext-test-image.sh', 'rofs-test-image.sh'):
            image = self.runner.parent / name
            image.write_text('#!/bin/sh\nif [ "$1" = create ]; then : >"$2"; fi\nexit 0\n')
            image.chmod(0o755)
        for name in ('reserved-memory-fixture.sh', 'reserved-memory-failure-fixture.sh'):
            fixture = self.runner.parent / name
            fixture.write_text('#!/bin/sh\nexit 0\n')
            fixture.chmod(0o755)
        self.output = self.directory / 'output'
        self.output.mkdir()
        for name in ('kernel.kern', 'initramfs.cpio', 'test-initramfs.cpio',
                     'test-initramfs-concat.cpio', 'test-mac-initramfs.cpio',
                     'driver-initramfs.cpio', 'test-sync-file-initramfs.cpio',
                     'user/esysmgr.elf', 'user/ldso.elf',
                     'utils/efi-fixtures/net-probe.efi'):
            target = self.output / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text('fixture\n')
        (self.output / 'driver-initramfs.cpio').write_text('fixture\n')
        self.write_fixture_images()
        self.userdata_dir = self.directory / 'userdata-images'
        self.userdata_dir.mkdir()
        for name in ('manifest-ext4-fscrypt.json',
                     'manifest-ext4-android-stock.json',
                     'manifest-ext4-android-metadata-csum.json',
                     'manifest-f2fs-fscrypt.json',
                     'manifest-f2fs-default-key.json'):
            (self.userdata_dir / name).write_text('fixture\n')
        self.userdata_qemu = self.directory / 'userdata-qemu'
        self.userdata_qemu.mkdir()
        binary = self.directory / 'bin'
        binary.mkdir()
        for name in ('aarch64-linux-gnu-gcc', 'cpio', 'dtc', 'readelf'):
            target = binary / name
            if name == 'dtc':
                target.write_text(
                    '#!/bin/sh\n'
                    'while [ "$#" -gt 0 ]; do\n'
                    '    if [ "$1" = -o ]; then\n'
                    '        shift\n'
                    '        if [ -n "${FAKE_DTB_NO_PMU:-}" ]; then printf "\\001" >"$1"\n'
                    '        else printf "arm,armv8-pmuv3" >"$1"; fi\n'
                    '    fi\n'
                    '    shift\n'
                    'done\n'
                )
            else:
                target.write_text('#!/bin/sh\nexit 0\n')
            target.chmod(0o755)
        python = binary / 'python3'
        python.write_text(f'#!{sys.executable}\n' + r'''
from pathlib import Path
import os
import sys
arguments = sys.argv[1:]
while arguments and arguments[0].startswith('-'):
    arguments = arguments[1:]
name = Path(arguments[0]).name
if name in ('test-kconfig.py', 'test-kconfig-host.py', 'test-dtb-compatibles.py',
            'test-aux-app.py',
            'test-userdata-crypto.py', 'test-userdata-images.py',
            'userdata-image.py', 'userdata-qemu-test.py'):
    if name == 'userdata-qemu-test.py':
        print('userdata guest QEMU fixture stub')
    sys.exit(0)
if name == 'test-netctl-renew.py':
    sys.exit(int('--tether' not in sys.argv))
if name == 'test-netd-carrier.py':
    sys.exit(1)
if name == 'test-run-tests-groups.py':
    print('runner fixture host checks')
    sys.exit(int(os.environ.get('FAKE_RUNNER_GROUPS_FAILURE', '0')))
os.execv(sys.executable, [sys.executable, *arguments])
''')
        python.chmod(0o755)
        qemu = binary / 'fake-qemu'
        qemu.write_text(f'#!{sys.executable}\n' + r'''
import json
import os
from pathlib import Path
import sys
import subprocess
if 'QEMU_CPU' in os.environ:
    raise SystemExit('host QEMU inherited QEMU_CPU')
args = sys.argv[1:]
for arg in args:
    if 'dumpdtb=' in arg:
        with open(os.environ['FAKE_BOOTS'] + '.dumps', 'a') as log:
            log.write(json.dumps(args) + '\n')
        output = arg.split('dumpdtb=', 1)[1]
        subprocess.run(['dtc', '-I', 'dts', '-O', 'dtb', '-o', output],
                       input='/dts-v1/; / {};\n', text=True, check=True)
        sys.exit(0)
with open(os.environ['FAKE_BOOTS'], 'a') as log:
    log.write(json.dumps(args) + '\n')
cpus = int(args[args.index('-smp') + 1])
def serial_log_path(arguments):
    for index, arg in enumerate(arguments):
        if arg != '-chardev':
            continue
        fields = arguments[index + 1].split(',')
        if 'id=serial0' not in fields:
            continue
        for field in fields:
            if field.startswith('path='):
                return Path(field[5:])
    serial = arguments[arguments.index('-serial') + 1]
    return Path(serial.removeprefix('file:'))
for arg in args:
    if 'id=extdisk' in arg and not os.environ.get('FAKE_EXT_NO_WRITE'):
        with open(arg.split('file=', 1)[1].split(',', 1)[0], 'ab') as disk:
            disk.write(b'guest write\n')
output = serial_log_path(args)
if '-append' not in args:
    esp = next(Path(arg.split('file=fat:rw:', 1)[1].split(',', 1)[0])
               for arg in args if 'file=fat:rw:' in arg)
    cmdline = (esp / 'cmdline.txt').read_text()
    text = (f'Command line: usb_gadget_functions=adb\n'
            'Booting kernel via UEFI Loader\n'
            'loaded test-initramfs.cpio\n'
            'UEFI runtime services: 0x1\n')
    if cpus == 4 and 'loglevel=7' in cmdline:
        text += 'secondary handoff isolated=1 published=1 online=4\n'
    if 'driver_selftest=uefi-fdt-loader' in cmdline:
        text += 'UEFI FDT loader self test done: 1 passed, 0 failed\n'
    if 'ktest_only=applet:bootmgrd-firmware-test' in cmdline:
        text += ('firmware variables acceptance: passed\n'
                 'firmware variables: PASS real firmware readback\n'
                 'firmware variables: PASS real firmware deletion\n'
                 'firmware SetVariable returned 0x0000000000000000\n'
                 'PCI DMA stopped after EBS: 1 functions, 1 masters disabled\n')
    text += 'kernel-only tests finished, powering off\nPowering off\n'
    output.write_text(text)
    sys.exit(0)
cmdline = args[args.index('-append') + 1]
debug_enabled = 'loglevel=7' in cmdline
text = f'Command line: {cmdline}\nstarted {cpus-1}/{cpus-1} secondary cpus\n'
dtb = args[args.index('-dtb') + 1] if '-dtb' in args else ''
if 'nomap-failure' in dtb:
    text += 'PANIC: PCI DMA not stopped: earlier physical memory reservation failed\n'
    output.write_text(text)
    sys.exit(0)
if 'alloc-ranges-failure' in dtb:
    text += ('WARN: mm-fdt: no free range for dynamic reserved memory\n'
             'kernel boot completed\n')
    output.write_text(text)
    sys.exit(0)
if 'panic_early_test' in cmdline:
    text += ('PANIC: deliberate early panic test\n'
             'no clocksource, reboot in 1 seconds on the architecture counter\n')
    output.write_text(text)
    sys.exit(int(os.environ.get('FAKE_EARLY_PANIC_RC', '0')))
if 'driver_selftest=ipv4-masquerade' in cmdline:
    text += 'masquerade self test: 0 failures\n'
elif 'driver_selftest=dvfs' in cmdline:
    text += 'DVFS self test done: 1 passed, 0 failed\n'
    if not os.environ.get('FAKE_MISSING_SUITE'):
        text += 'SCMI cpufreq self test done: 1 passed, 0 failed\n'
elif 'driver_selftest=kconf' in cmdline:
    passed = 0 if os.environ.get('FAKE_ZERO_PASSED') else 1
    text += f'kconf self test done: {passed} passed, 0 failed\n'
elif 'rdinit=/bin/nettools-selftest' in cmdline:
    if 'driver_selftest=network,ipv6' in cmdline:
        text += 'network framework self test passed\n'
        text += 'IPv6 self test passed\n'
    text += 'nettools self test done: 16 suites passed, 0 failed\n'
elif ('kernel_only_test' in cmdline and 'driver_selftest=' not in cmdline
      and 'memtest' not in cmdline):
    text += ('iov_iter self test done: 1 passed, 0 failed\n'
             'cache sync self test done: 1 passed, 0 failed (rwsem loops=20)\n'
             'xarray self test done: 1 passed, 0 failed\n'
             'filemap self test done: 1 passed, 0 failed\n')
    if not os.environ.get('FAKE_MISSING_SUITE'):
        text += 'mounted kifs (kifs) on /kifs\n'
elif 'rdinit=/bin/wallpaperd-selftest' in cmdline:
    text += 'wallpaperd selftest: all checks passed\n'
elif 'rdinit=/bin/desktop-shell-wallpaper-selftest' in cmdline:
    text += 'desktop-shell-wallpaper-selftest: all checks passed\n'
elif 'driver_selftest=all ' in cmdline:
    failed = int(os.environ.get('FAKE_KERNEL_FAILURE', '0'))
    text += f'Driver self test done: 1 passed, {failed} failed\n'
    text += 'memory management self test done: 1 passed, 0 failed\n'
    text += 'EFI FormBrowser2 self test done: 1 passed, 0 failed\n'
    text += 'inode self test done: 1 passed, 0 failed\n'
    text += 'dcache-test: dcache self test done: 1 passed, 0 failed\n'
    text += 'dcache race self test done: 300 mutations, 1 reads, 0 reclaimed, 0 failures\n'
    text += 'node index self test done: 1 passed, 0 failed\n'
elif 'driver_selftest=arm64-stage1-nv,efi-nv,efi-translation-lease' in cmdline:
    text += 'ARM64 Stage1 NV registers self test done: 1 passed, 0 failed\n'
    text += 'EFI native EL2 self test done: 84 passed, 0 failed\n'
    if ',efi-vm' in cmdline:
        text += 'EFI VM self test done: 27 passed, 0 failed\n'
    if os.environ.get('FAKE_NV_WAIT_EXPIRED'):
        text += 'PANIC: selftest wait expired\n'
    elif not os.environ.get('FAKE_MISSING_SUITE'):
        text += 'EFI translation lease self test done: 1 passed, 0 failed\n'
    text += 'kernel-only tests finished, powering off\n'
elif 'driver_selftest=efi-el1,' in cmdline:
    text += 'VHE host uses EL2 with E2H/TGE\nEFI_EL1_BRIDGE_PASS\n'
    if not os.environ.get('FAKE_EL1_STALL'):
        if ',efi-device-window' in cmdline:
            text += 'EFI device window self test done: 1 passed, 0 failed\n'
        text += 'EFI EL1 self test done: 37 passed, 0 failed\n'
        text += 'EFI identity table self test done: 18 passed, 0 failed\n'
        if ',efi-vm' in cmdline:
            text += 'EFI VM self test done: 27 passed, 0 failed\n'
        if not os.environ.get('FAKE_MISSING_SUITE'):
            text += 'EFI translation lease self test done: 27 passed, 0 failed\n'
        text += 'kernel-only tests finished, powering off\n'
elif 'driver_selftest=of-api-conformance' in cmdline:
    text += ('of API conformance: 1 passed, 0 failed\n'
		     'blob budget=PASS scaling=PASS\n'
             'index budget=PASS scaling=PASS\n'
             'unflattened budget=PASS scaling=PASS\n'
             'OF boot inventory: 1 devices, 0 failed\n'
             'of-tree: index: fake\n'
             'boot device: fake\n')
elif 'driver_selftest=of-policy' in cmdline:
    backend = ('unflattened' if 'of.backend=unflattened' in cmdline or
               'of.backend=' not in cmdline else
               'blob' if 'of.backend=blob' in cmdline else 'index')
    text += ('OF boot inventory: 1 devices, 0 failed\n'
             f'of-tree: {backend}: fake\n'
             'boot device: fake\n')
elif 'driver_selftest=gunyah-rpc,gunyah-backend' in cmdline:
    text += ('Gunyah RM RPC self test done: 1 passed, 0 failed\n'
             'Gunyah backend self test done: 1 passed, 0 failed\n')
elif 'driver_selftest=riscv-task-irq' in cmdline:
    text += 'RISC-V task interrupt context passed\nselftest summary: 1 passed, 0 failed\n'
elif 'driver_selftest=smccc' in cmdline:
    text += 'SMCCC SOC ID conduit probing passed\nselftest summary: 1 passed, 0 failed\n'
elif 'driver_selftest=irq-action-race' in cmdline:
    if cpus == 1:
        mode = os.environ.get('FAKE_IRQ_ACTION_RACE_MODE')
        if mode == 'extra-skip':
            text += ('SKIP: IRQ action reader/reaper ordering: '
                     'Operation not supported\n')
            extra_skip = ('SKIP: unrelated optional selftest: '
                          'Operation not supported\n')
            text += extra_skip * 9
            text += ('selftest summary: 0 passed, 0 failed\n'
                     'selftests skipped: 10\n')
        elif mode == 'wrong-reason':
            text += ('SKIP: IRQ action reader/reaper ordering: No such device\n'
                     'selftest summary: 0 passed, 0 failed\n'
                     'selftests skipped: 1\n')
        elif mode == 'failed':
            text += ('FAIL: IRQ action reader/reaper ordering: Input/output error\n'
                     'selftest summary: 0 passed, 1 failed\n')
        else:
            text += ('SKIP: IRQ action reader/reaper ordering: Operation not supported\n'
                     'selftest summary: 0 passed, 0 failed\n'
                     'selftests skipped: 1\n')
    else:
        text += ('IRQ action reader/reaper ordering passed\n'
                 'selftest summary: 1 passed, 0 failed\n')
elif 'memtest=512K' in cmdline:
    text += ('kernel memory test done: 1 passed, 0 failed, 0 bad words\n'
             'testing 524288 bytes\n')
elif 'memtest' in cmdline:
    text += ('kernel memory test done: 1 passed, 0 failed, 0 bad words\n'
             'testing 262144 bytes\n'
             'memtest: stuck address: ok\nmemtest: walking ones: ok\n'
             'memtest: walking zeroes: ok\nmemtest: bit spread: ok\n'
             'memtest: bit flip: ok\nmemtest: checkerboard: ok\n'
             'memtest: narrow stores: ok\n')
elif 'driver_selftest=irq' in cmdline:
    text += ('scheduler self test done: 1 passed, 0 failed\n'
             '[    1.000] INFO: switching CPU 1 to scheduler\n'
             '100 interrupts serviced, 0 spurious\n')
    if debug_enabled:
        text += 'irq-selftest: irq 27/hw 100 arch_sys_timer: 1 interrupts (enabled)\n'
elif 'rdinit=/bin/boot-config-selftest' in cmdline:
    text += 'boot-config selftest: all checks passed\n'
    if os.environ.get('FAKE_OMIT_LOG'):
        text = ''
elif 'rdinit=/bin/boot-linux-selftest' in cmdline:
    text += 'boot-linux selftest: all checks passed\n'
elif 'rdinit=/bin' in cmdline:
    text += 'all checks passed\n'
elif 'kernel_only_test' in cmdline and 'memtest' not in cmdline:
    text += 'mounted kifs (kifs) on /kifs\n'
else:
    if (debug_enabled and
            'driver_selftest=input,network,usb,i2c,spi,mtd,scsi,ahci,pmu' in cmdline):
        text += ('page metadata covers pfn 0x0 - 0x3ff '
                 '(4096 bytes, saved 1000 bytes, 1 zones)\n')
    text += 'DVFS self test done: 1 passed, 0 failed\n'
    if not os.environ.get('FAKE_MISSING_SUITE'):
        text += 'SCMI cpufreq self test done: 1 passed, 0 failed\n'
    drivers = next((arg.split('=', 1)[1].split(',') for arg in cmdline.split()
                    if arg.startswith('driver_selftest=')), [])
    if 'i2c' in drivers:
        text += ('interrupt controller: gic-v3\n'
                 'clockevent: arch_sys_timer irq 27 at 100 Hz\n'
                 'pass: the cpu comes back from a task that never yields\n')
if os.environ.get('FAKE_IRQ_ACTION_RACE_MODE') == 'crlf':
    text = text.replace('\n', '\r\n')
    text += 'Powering off\r\n'
else:
    text += 'Powering off\n'
output.write_text(text)
if os.environ.get('FAKE_OMIT_LOG'):
    output.unlink()
''')
        qemu.chmod(0o755)
        self.boots = self.directory / 'boots.jsonl'
        self.env = dict(HOST_ENV, PATH=f'{binary}:{os.environ["PATH"]}', RUN_TEST_GROUPS='',
                        RUNNER_SLOT_DIRECTORY=str(self.directory),
                        O=str(self.output), ARCH='arm64', QEMU=str(qemu),
                        QEMU_ACCEL='tcg', QEMU_CPU='cortex-a710',
                        PREBUILT_TEST_IMAGES='1', FAKE_BOOTS=str(self.boots),
                        USERDATA_FIXTURE_DIR=str(self.userdata_dir),
                        USERDATA_QEMU_RUN_DIR=str(self.userdata_qemu),
                        UEFI_CODE=str(self.directory / 'AAVMF_CODE.fd'),
                        UEFI_VARS=str(self.directory / 'AAVMF_VARS.fd'))
        (self.directory / 'AAVMF_CODE.fd').write_text('firmware\n')
        (self.directory / 'AAVMF_VARS.fd').write_text('vars\n')

    def write_fixture_images(self):
        test_images = self.output / 'test-images'
        test_images.mkdir(exist_ok=True)
        for kind, names in (
                ('ext', ('utils/ext-test-image.sh',)),
                ('rofs', ('utils/rofs-test-image.sh', 'utils/rofs-fixture.py',
                          'utils/rofs-faketime.c'))):
            key_parts = [f'fixture-image-key-v2 {kind}\n']
            for name in names:
                digest = hashlib.sha256(
                    (self.runner.parent.parent / name).read_bytes()).hexdigest()
                key_parts.append(f'{name} {digest}\n')
            if kind == 'ext':
                key_parts.append('ktests-elf absent\n')
            key = hashlib.sha256(''.join(key_parts).encode()).hexdigest()
            image = test_images / f'{kind}-regression.img'
            image.write_bytes(b'fixture regression image\n')
            digest = hashlib.sha256(image.read_bytes()).hexdigest()
            image.with_name(image.name + '.sha256').write_text(
                f'{digest}  {image.name}\n')
            image.with_name(image.name + '.key').write_text(f'{key}\n')

    def run_runner(self, group, missing=False, zero_passed=False, omit_log=False,
                   arch=None, timeout=None, **overrides):
        env = dict(self.env, **overrides)
        timeout = host_scaled_timeout(30 if timeout is None else timeout)
        if group is not None:
            env['RUN_TEST_GROUPS'] = group
        if arch is not None:
            env['ARCH'] = arch
        if missing:
            env['FAKE_MISSING_SUITE'] = '1'
        if zero_passed:
            env['FAKE_ZERO_PASSED'] = '1'
        if omit_log:
            env['FAKE_OMIT_LOG'] = '1'
        return subprocess.run(['bash', str(self.runner), '-k', '-j', '2'], env=env,
                              capture_output=True, text=True, timeout=timeout)

    def test_real_runner_writes_ext_disk_before_verifying(self):
        import json
        for selection in ('ext memtest', 'ext,memtest'):
            self.boots.unlink(missing_ok=True)
            result = self.run_runner(selection)
            boots = [json.loads(line) for line in self.boots.read_text().splitlines()]
            self.assertTrue(any('ktest_only=ext' in args[args.index('-append') + 1]
                                for args in boots), result.stdout + result.stderr)
            self.assertIn('ok   ext2/ext3/ext4 images pass e2fsck', result.stdout)
        result = self.run_runner('ext all-smp1')
        self.assertEqual(result.stdout.count('ok   ext2/ext3/ext4 images pass e2fsck'), 2,
                         result.stdout + result.stderr)
        result = self.run_runner('ext', FAKE_EXT_NO_WRITE='1')
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL ext: no case wrote the ext disk; not verified', result.stdout)
        self.assertNotIn('images pass e2fsck', result.stdout)

    def test_real_runner_alias_and_logs(self):
        import json
        result = self.run_runner('dvfs')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('13 checks, 0 failures', result.stdout)
        boots = [json.loads(line) for line in self.boots.read_text().splitlines()]
        self.assertEqual(sorted(int(args[args.index('-smp') + 1]) for args in boots), [1, 4])
        for args in boots:
            self.assertIn('driver_selftest=dvfs,scmi-cpufreq', args[args.index('-append') + 1])
        self.assertEqual(len(list(self.output.glob('kernel-tests.*/dvfs-smp*.log'))), 2)

    def test_nested_runner_ignores_the_outer_suite(self):
        logs = self.directory / 'outer-logs'
        logs.mkdir()
        (logs / 'dvfs-smp1.log').write_text('real guest output\n')
        before = {path.name: (path.stat().st_mtime_ns, path.read_bytes())
                  for path in logs.iterdir()}
        env = dict(os.environ, O=str(self.directory), RUN_TESTS_LOGDIR=str(logs),
                   RUN_TESTS_FULL_LIMIT='bad', RUN_TEST_GROUPS='all', PREBUILT='1',
                   PREBUILT_TEST_IMAGES='0', TEST_FIXTURES='1', QEMU='/no/such/qemu',
                   QEMU_ACCEL='kvm', QEMU_CPU='host', QEMU_MACHINE='none',
                   MAC_ENFORCING_TEST='1', USERDATA_FIXTURE_DIR='/no/such/images')
        env.pop('RUNNER_TEST_TMPDIR', None)
        result = subprocess.run(
            [sys.executable, __file__, 'Runner.test_real_runner_alias_and_logs'],
            env=env, capture_output=True, text=True, timeout=host_scaled_timeout(60))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual({path.name: (path.stat().st_mtime_ns, path.read_bytes())
                          for path in logs.iterdir()}, before)

    def test_kernel_case_finishes_with_gesture_unselected(self):
        for name in ('ext-test-image.sh', 'rofs-test-image.sh'):
            tool = self.runner.with_name(name)
            tool.write_text('#!/bin/sh\nprintf fixture >"$2"\n')
            tool.chmod(0o755)
        self.write_fixture_images()
        # Make an alias loop fail promptly without overflowing Bash's stack.
        self.env['FUNCNEST'] = '64'
        for failed, status in ((0, 'PASS'), (1, 'FAIL')):
            with self.subTest(failed=failed):
                self.env['FAKE_KERNEL_FAILURE'] = str(failed)
                result = self.run_runner('all-kernel')
                self.assertEqual(result.returncode, failed, result.stdout + result.stderr)
                self.assertNotIn('function nesting level exceeded', result.stderr)
                self.assertRegex(result.stdout,
                                 rf'(?m)^{status}: [1-9][0-9]* checks, {failed} failures$')
        self.assertEqual(len(list(self.output.glob('kernel-tests.*/all-kernel-smp1.log'))), 2)

    def test_real_runner_keeps_guest_cpu_out_of_host_environment(self):
        import json
        result = self.run_runner('dvfs', timeout=60, QEMU_ACCEL='kvm', QEMU_CPU='host')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        boots = [json.loads(line) for line in self.boots.read_text().splitlines()]
        self.assertTrue(boots)
        for args in boots:
            self.assertEqual(args[args.index('-cpu') + 1], 'host')

    def test_real_runner_reaps_parallel_children(self):
        definitions = []
        for name in ('remove_pending_case', 'abort_cases', 'reap_case'):
            match = re.search(r'^' + name + r'\(\)\{\n.*?^\}',
                              SOURCE, re.M | re.S)
            self.assertIsNotNone(match)
            definitions.append(match[0])
        wait_log = self.directory / 'waits.log'
        pid_log = self.directory / 'pids.log'
        status_dir = self.directory / 'status'
        script = '\n'.join([
            '#!/bin/bash',
            'set -u',
            *definitions,
            'LOGDIR="$1"',
            'WAIT_LOG="$2"',
            'PID_LOG="$3"',
            'mkdir -p "$LOGDIR"',
            'declare -A CASE_PIDS=() CASE_STATUS=() CASE_NAMES=()',
            'declare -A CASE_STATUS_FILE=()',
            'CASE_PENDING=()',
            'wait(){ printf "wait:%s\\n" "$1" >>"$WAIT_LOG"; builtin wait "$@"; }',
            'set -m',
            '( printf "0\\n" >"$LOGDIR/status-1-valid"; sleep 0.2 ) & pid1=$!',
            '( sleep 0.01; printf "malformed\\n" >"$LOGDIR/status-2-malformed"; sleep 5 ) & pid2=$!',
            '( sleep 5 ) & pid3=$!',
            'set +m',
            'printf "%s,%s,%s\\n" "$pid1" "$pid2" "$pid3" >"$PID_LOG"',
            'CASE_PIDS[1]="$pid1"; CASE_PIDS[2]="$pid2"; CASE_PIDS[3]="$pid3"',
            'CASE_NAMES[1]=valid; CASE_NAMES[2]=malformed; CASE_NAMES[3]=missing',
            'CASE_STATUS_FILE[1]="$LOGDIR/status-1-valid"',
            'CASE_STATUS_FILE[2]="$LOGDIR/status-2-malformed"',
            'CASE_STATUS_FILE[3]="$LOGDIR/status-3-missing"',
            'CASE_PENDING=(1 2 3)',
            'RUN_TESTS_REAP_LIMIT=2',
            'while [ "${#CASE_PENDING[@]}" -gt 0 ];do reap_case;done',
        ])
        script_path = self.directory / 'reap-regression.sh'
        script_path.write_text(script)
        script_path.chmod(0o755)
        result = subprocess.run(
            [str(script_path), str(status_dir), str(wait_log), str(pid_log)],
            capture_output=True, text=True, timeout=host_scaled_timeout(10))
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        waits = [line.removeprefix('wait:')
                 for line in wait_log.read_text().splitlines()
                 if line.startswith('wait:')]
        pids = pid_log.read_text().strip().split(',')
        self.assertEqual(len(waits), 3, wait_log.read_text())
        self.assertEqual(sorted(waits), sorted(pids), wait_log.read_text())
        self.assertEqual(len(set(waits)), 3, wait_log.read_text())


    def test_real_runner_refills_slot_on_first_completion(self):
        definitions = []
        for name in ('remove_pending_case', 'abort_cases', 'reap_case'):
            match = re.search(r'^' + name + r'\(\)\{\n.*?^\}',
                              SOURCE, re.M | re.S)
            self.assertIsNotNone(match)
            definitions.append(match[0])
        status_dir = self.directory / 'refill-status'
        script = '\n'.join([
            '#!/bin/bash',
            'set -u',
            *definitions,
            'LOGDIR="$1"',
            'mkdir -p "$LOGDIR"',
            'declare -A CASE_PIDS=() CASE_STATUS=() CASE_NAMES=()',
            'declare -A CASE_STATUS_FILE=()',
            'CASE_PENDING=()',
            'set -m',
            '( printf "0\n" >"$LOGDIR/status-1-short" ) & pid1=$!',
            '( sleep 30 ) & pid2=$!',
            'set +m',
            'trap "kill -KILL -- -$pid2 2>/dev/null || true; wait $pid2 2>/dev/null || true" EXIT',
            'CASE_PIDS[1]="$pid1"; CASE_PIDS[2]="$pid2"',
            'CASE_NAMES[1]=short; CASE_NAMES[2]=long',
            'CASE_STATUS_FILE[1]="$LOGDIR/status-1-short"',
            'CASE_STATUS_FILE[2]="$LOGDIR/status-2-long"',
            'CASE_PENDING=(1 2)',
            'RUN_TESTS_REAP_LIMIT=5',
            'reap_case',
            'printf "pending=%s alive=%s\n" "${CASE_PENDING[*]}" "$(kill -0 "$pid2" 2>/dev/null && echo yes || echo no)"',
        ])
        script_path = self.directory / 'refill-regression.sh'
        script_path.write_text(script)
        script_path.chmod(0o755)
        result = subprocess.run(
            [str(script_path), str(status_dir)],
            capture_output=True, text=True, timeout=host_scaled_timeout(10))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('pending=2 alive=yes', result.stdout)

    def test_real_runner_keeps_status_written_while_reaping(self):
        definitions = []
        match = re.search(r'^remove_pending_case\(\)\{\n.*?^\}',
                          SOURCE, re.M | re.S)
        if match:
            definitions.append(match[0])
        else:
            definitions.append('\n'.join([
                'remove_pending_case(){',
                'local target="$1" id pending=()',
                'for id in "${CASE_PENDING[@]}";do',
                '[ "$id" = "$target" ]||pending+=("$id")',
                'done',
                'CASE_PENDING=("${pending[@]}")',
                '}',
            ]))
        for name in ('abort_cases', 'reap_case'):
            match = re.search(r'^' + name + r'\(\)\{\n.*?^\}',
                              SOURCE, re.M | re.S)
            self.assertIsNotNone(match)
            definitions.append(match[0])
        status_dir = self.directory / 'late-status'
        script = '\n'.join([
            '#!/bin/bash',
            'set -u',
            *definitions,
            'LOGDIR="$1"',
            'mkdir -p "$LOGDIR"',
            'STATUS_FILE="$LOGDIR/status-late"',
            'declare -A CASE_PIDS=() CASE_STATUS=() CASE_NAMES=()',
            'declare -A CASE_STATUS_FILE=()',
            'CASE_PENDING=()',
            'jobs(){ [ "${1-}" = "-pr" ] && return 0; builtin jobs "$@"; }',
            'kill(){ [ "${1-}" = "-0" ] && return 1; builtin kill "$@"; }',
            'set -m',
            '( sleep 0.05 ) & pid=$!',
            'set +m',
            '( sleep 0.01; printf "0\\n" >"$STATUS_FILE" ) & writer=$!',
            'CASE_PIDS[1]="$pid"; CASE_NAMES[1]=late-status',
            'CASE_STATUS_FILE[1]="$STATUS_FILE"; CASE_PENDING=(1)',
            'RUN_TESTS_REAP_LIMIT=2',
            'reap_case',
            'wait "$writer"',
            'printf "case=%s file=%s\\n" "${CASE_STATUS[1]}" "$(cat "$STATUS_FILE")"',
        ])
        script_path = self.directory / 'late-status-regression.sh'
        script_path.write_text(script)
        script_path.chmod(0o755)
        result = subprocess.run(
            [str(script_path), str(status_dir)], capture_output=True, text=True,
            timeout=host_scaled_timeout(10))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('case=0 file=0', result.stdout)

    def test_real_runner_rejects_unknown_group(self):
        result = self.run_runner('unknown-group')
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertIn('unknown test group', result.stderr)
        self.assertFalse(self.boots.exists())

    def test_real_runner_requires_suite_markers(self):
        result = self.run_runner('dvfs', missing=True)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('13 checks, 2 failures', result.stdout)

    def test_real_runner_rejects_zero_assertions(self):
        result = self.run_runner('kconf', zero_passed=True)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL kconf', result.stdout)

    def test_real_runner_boot_group_runs_boot_config(self):
        result = self.run_runner('boot')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(len(list(self.output.glob('kernel-tests.*/boot-config.log'))), 1)

    def test_real_runner_bare_group_runs_both_smp_cases(self):
        result = self.run_runner('bare')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(len(list(self.output.glob('kernel-tests.*/bare-smp*.log'))), 2)

    def test_real_runner_case_name_selects_one_case(self):
        result = self.run_runner('bare-smp4')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(len(list(self.output.glob('kernel-tests.*/bare-smp4.log'))), 1)
        self.assertFalse(list(self.output.glob('kernel-tests.*/bare-smp1.log')))

    def test_real_runner_uefi_alias_runs_both_boots(self):
        result = self.run_runner('uefi')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        logs = list(self.output.glob('kernel-tests.*'))
        self.assertEqual(len(logs), 1)
        self.assertTrue((logs[0] / 'uefi.log').is_file())
        self.assertTrue((logs[0] / 'uefi-smp4.log').is_file())
        self.assertIn('secondary handoff isolated=1 published=1 online=4',
                      (logs[0] / 'uefi-smp4.log').read_text())

    def test_real_runner_uefi_case_name_selects_one_boot(self):
        result = self.run_runner('uefi-smp4')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        logs = list(self.output.glob('kernel-tests.*'))
        self.assertEqual(len(logs), 1)
        self.assertFalse((logs[0] / 'uefi.log').exists())
        self.assertTrue((logs[0] / 'uefi-smp4.log').is_file())

    def test_real_runner_uefi_missing_firmware_is_a_clean_skip(self):
        self.env['UEFI_CODE'] = str(self.directory / 'missing-code.fd')
        self.env['UEFI_VARS'] = str(self.directory / 'missing-vars.fd')
        result = self.run_runner('uefi')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.count('no uefi firmware installed'), 3)
        self.assertNotIn('selected case produced no log', result.stdout)
        self.assertNotIn('produced no log', result.stdout)
        self.assertFalse(self.boots.exists())

    def test_real_runner_bootmgrd_missing_firmware_is_a_clean_skip(self):
        self.env['UEFI_CODE'] = str(self.directory / 'missing-code.fd')
        self.env['UEFI_VARS'] = str(self.directory / 'missing-vars.fd')
        result = self.run_runner('bootmgrd-firmware-result')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('no uefi firmware installed', result.stdout)
        self.assertNotIn('selected case produced no log', result.stdout)
        self.assertFalse(self.boots.exists())

    def test_real_runner_bootmgrd_firmware_executes_and_passes(self):
        result = self.run_runner('bootmgrd-firmware-result')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('bootmgrd-ovmf-firmware: OVMF acceptance passed', result.stdout)
        logs = list(self.output.glob('kernel-tests.*'))
        self.assertEqual(len(logs), 1)
        self.assertTrue((logs[0] / 'bootmgrd-ovmf-firmware.log').is_file())
        self.assertFalse(list(logs[0].glob('bootmgrd-ovmf-mock.log')))

    def test_real_runner_exact_of_case_selects_one_case(self):
        self.env['QEMU_ACCEL'] = 'kvm'
        result = self.run_runner('of-api-smp1')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        logs = list(self.output.glob('kernel-tests.*'))
        self.assertEqual(len(logs), 1)
        self.assertTrue((logs[0] / 'of-api-smp1.log').is_file())
        self.assertFalse(list(logs[0].glob('of-api-*.log'))[1:])

    def test_real_runner_rejects_exact_nonauto_of_without_baseline(self):
        self.env['QEMU_ACCEL'] = 'kvm'
        result = self.run_runner('of-api-high-auto-smp1')
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertIn('requires baseline', result.stdout + result.stderr)
        self.assertFalse(self.boots.exists())

    def test_real_runner_exact_nonauto_of_case_uses_selected_baseline(self):
        self.env['QEMU_ACCEL'] = 'kvm'
        result = self.run_runner('of-api-smp1,of-api-high-auto-smp1')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        logs = list(self.output.glob('kernel-tests.*'))
        self.assertEqual(len(logs), 1)
        self.assertTrue((logs[0] / 'of-api-smp1.log').is_file())
        self.assertTrue((logs[0] / 'of-api-high-auto-smp1.log').is_file())
        self.assertTrue((logs[0] / 'of-api-high-auto-smp1.devices').is_file())
        self.assertFalse((logs[0] / 'of-api-smp4.log').exists())

    def test_real_runner_mm_uses_kernel_log(self):
        result = self.run_runner('mm')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        logs, = self.output.glob('kernel-tests.*')
        self.assertTrue((logs / 'all-kernel-smp1.log').is_file())
        self.assertIn('memory management self test done:', (logs / 'all-smp1.log').read_text())
        self.assertFalse((logs / 'all-smp4.log').exists())

    def test_real_runner_exact_irq_smp1_runs_its_producer(self):
        result = self.run_runner('irq-smp1')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn('missing log', result.stdout)
        logs = list(self.output.glob('kernel-tests.*'))
        self.assertEqual(len(logs), 1)
        self.assertTrue((logs[0] / 'all-smp1.log').is_file())
        self.assertFalse((logs[0] / 'all-smp4.log').exists())

    def test_real_runner_exact_irq_smp4_runs_its_producer(self):
        result = self.run_runner('irq-smp4')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn('missing log', result.stdout)
        logs = list(self.output.glob('kernel-tests.*'))
        self.assertEqual(len(logs), 1)
        self.assertTrue((logs[0] / 'all-smp4.log').is_file())
        self.assertFalse((logs[0] / 'all-smp1.log').exists())

    def test_real_runner_exact_smccc_cases_run_their_producers(self):
        for case in ('smccc-smp1', 'smccc-smp4'):
            with self.subTest(case=case):
                result = self.run_runner(case)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                logs = list(self.output.glob('kernel-tests.*'))[-1]
                self.assertTrue((logs / f'{case}.log').is_file())

    def test_real_runner_exact_riscv_cases_run_their_producers(self):
        for case in ('riscv-task-irq-smp1', 'riscv-task-irq-smp4'):
            with self.subTest(case=case):
                result = self.run_runner(case, arch='riscv64')
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                logs = list(self.output.glob('kernel-tests.*'))[-1]
                self.assertTrue((logs / f'{case}.log').is_file())

    def test_real_runner_exact_irq_action_cases_run_their_producers(self):
        for case in ('irq-action-race-smp1', 'irq-action-race-smp4'):
            with self.subTest(case=case):
                overrides = ({'FAKE_IRQ_ACTION_RACE_MODE': 'crlf'}
                             if case == 'irq-action-race-smp1' else {})
                result = self.run_runner(case, **overrides)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                logs = list(self.output.glob('kernel-tests.*'))
                self.assertTrue(logs)
                logs = max(logs, key=lambda path: path.stat().st_mtime_ns)
                log = logs / f'{case}.log'
                self.assertTrue(log.is_file())
                text = log.read_text()
                if case == 'irq-action-race-smp1':
                    self.assertIn(
                        'SKIP: IRQ action reader/reaper ordering: Operation not supported', text)
                    self.assertIn('selftest summary: 0 passed, 0 failed', text)
                    self.assertIn('selftests skipped: 1', text)
                else:
                    self.assertIn('selftest summary: 1 passed, 0 failed', text)

    def test_real_runner_rejects_invalid_irq_action_smp1_results(self):
        cases = (
            ('extra-skip',
             'the uniprocessor guest skips exactly one cross-CPU probe'),
            ('wrong-reason',
             'the unavailable cross-CPU race is reported as a skip'),
            ('failed',
             'the uniprocessor guest reports no cross-CPU race failure'),
        )
        for mode, expected_failure in cases:
            with self.subTest(mode=mode):
                result = self.run_runner(
                    'irq-action-race-smp1', FAKE_IRQ_ACTION_RACE_MODE=mode)
                self.assertNotEqual(result.returncode, 0,
                                    result.stdout + result.stderr)
                self.assertIn(f'FAIL irq-action-race-smp1: {expected_failure}',
                              result.stdout)

    def test_real_runner_exact_gunyah_cases_run_their_producer(self):
        for case, marker in (('gunyah-rpc-smp4', 'Gunyah RM RPC'),
                             ('gunyah-backend-smp4', 'Gunyah backend')):
            with self.subTest(case=case):
                result = self.run_runner(case)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                logs = list(self.output.glob('kernel-tests.*'))[-1]
                self.assertTrue((logs / 'gunyah-smp4.log').is_file())
                self.assertIn(marker, (logs / 'gunyah-smp4.log').read_text())

    def test_real_runner_exact_gunyah_producer_runs_both_assertions(self):
        result = self.run_runner('gunyah-smp4')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('Gunyah RM parsing and transaction ownership pass', result.stdout)
        self.assertIn('Gunyah lifecycle and ownership fault injection pass', result.stdout)

    def test_real_runner_exact_bare_and_memtest_cases_run_assertions(self):
        result = self.run_runner('bare-smp1')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('the built in programs are mounted without an archive', result.stdout)
        result = self.run_runner('memtestdbg')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('the walking ones pattern runs', result.stdout)

    def test_real_runner_bootmem_selects_kernel_producers(self):
        result = self.run_runner('bootmem')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        logs = list(self.output.glob('kernel-tests.*'))[-1]
        self.assertTrue((logs / 'all-kernel-smp1.log').is_file())
        self.assertTrue((logs / 'all-smp1.log').is_file())

    def test_real_runner_reports_zero_group_alongside_working_group(self):
        result = self.run_runner('boot,of-api')
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("requested group 'of-api' selected no cases", result.stdout)

    def test_real_runner_rejects_empty_selection(self):
        result = self.run_runner(None)
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertIn('requested test selection is empty', result.stdout + result.stderr)

    def test_real_runner_rejects_missing_case_log(self):
        result = self.run_runner('boot', omit_log=True)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('produced no log', result.stdout + result.stderr)

    def test_real_runner_waits_for_early_panic_reset_event(self):
        result = self.run_runner('early-panic')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('8 checks, 0 failures', result.stdout)
        self.env['FAKE_EARLY_PANIC_RC'] = '1'
        result = self.run_runner('early-panic')
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL early-panic', result.stdout)

    def test_real_runner_runs_host_group(self):
        result = self.run_runner('runner-groups', timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('ok   runner-groups:', result.stdout)
        self.assertIn('esysmgr leaves network ownership to netd', result.stdout)
        self.assertIn('8 checks, 0 failures', result.stdout)
        self.assertFalse(self.boots.exists())
        self.env['FAKE_RUNNER_GROUPS_FAILURE'] = '1'
        result = self.run_runner('runner-groups')
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL runner-groups', result.stdout)
        self.assertIn('runner fixture host checks', result.stdout)
        self.assertIn('8 checks, 1 failures', result.stdout)

    def test_real_runner_records_each_host_only_group(self):
        # These helpers stand in for the host tools so each selection reaches
        # the production accounting path without booting an unrelated guest.
        poweroff = self.runner.parent / 'test-poweroff-desktop.py'
        poweroff.write_text('print("PASS: desktop poweroff exited QEMU")\n')
        sshd = self.runner.parent.parent / 'user/sshd/tests/openssh.py'
        sshd.parent.mkdir(parents=True)
        sshd.write_text('print("openssh host check passed")\n')
        maxcpus = self.runner.parent / 'test-maxcpus.py'
        maxcpus.write_text('print("maxcpus host check passed")\n')
        for group in ('driver', 'initramfs', 'rofs', 'poweroff', 'sshd', 'maxcpus'):
            with self.subTest(group=group):
                result = self.run_runner(group)
                self.assertEqual(result.returncode, 0,
                                 result.stdout + result.stderr)
                self.assertNotIn(
                    f"requested group '{group}' selected no cases",
                    result.stdout)

    def test_real_runner_records_each_splitwin_case(self):
        splitwin = self.runner.parent / 'test-splitwin-scene.py'
        splitwin.write_text(
            'print("PASS splitwin Scene: fake ownership checks")\n')
        result = self.run_runner('splitwin')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("requested group 'splitwin' selected no cases",
                          result.stdout)
        logs = list(self.output.glob('kernel-tests.*'))
        self.assertEqual(len(logs), 1)
        for case in ('splitwin-scene-smp1', 'splitwin-scene-smp4'):
            self.assertTrue((logs[0] / f'{case}.log').is_file())

    def test_real_runner_skips_efi_grub_without_kvm(self):
        for name in ('test-efi-grub-console.py', 'run-efi-grub-compat.py'):
            self.runner.with_name(name).symlink_to(RUNNER.with_name(name))
        result = self.run_runner('efi-grub')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('8 checks, 0 failures', result.stdout)
        self.assertFalse(self.boots.exists())

    def test_real_runner_records_early_userspace_host_group(self):
        fixture = self.runner.parent / 'test-early-userspace.py'
        fixture.write_text('import sys\nsys.exit(0)\n')
        result = self.run_runner('early-userspace')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('bare and resource boots reach core and a working shell',
                      result.stdout)

    def test_real_runner_checks_wallpaper_unit(self):
        unit_path = Path('user/esysmgr/units/wallpaperd.yaml')
        fixture = self.runner.parent.parent / unit_path
        fixture.parent.mkdir(parents=True)
        fixture.write_text((RUNNER.parent.parent / unit_path).read_text())
        result = self.run_runner('wallpaper')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('ok   wallpaperd publication', result.stdout)
        self.assertIn('ok   wallpaperd:', result.stdout)
        self.assertIn('ok   wallpaper-shell:', result.stdout)
        fixture.unlink()
        result = self.run_runner('wallpaper')
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL: wallpaperd publication reservation', result.stdout)

    def test_real_runner_executes_nettools_selftest(self):
        import json
        result = self.run_runner('nettools')
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('24 checks, 5 failures', result.stdout)
        self.assertIn('ok   nettools-smp2', result.stdout)
        self.assertIn('ok   nettools:', result.stdout)
        self.assertIn('ok   nettools-masquerade:', result.stdout)
        self.assertIn('ok   netctl-tether:', result.stdout)
        boots = [json.loads(line) for line in self.boots.read_text().splitlines()]
        nettools_boots = [args for args in boots
                          if '-append' in args and
                          'rdinit=/bin/nettools-selftest' in
                          args[args.index('-append') + 1]]
        self.assertEqual(len(nettools_boots), 2)
        self.assertEqual(sorted(int(args[args.index('-smp') + 1])
                                for args in nettools_boots), [1, 2])
        nettools_logs = list(self.output.glob('kernel-tests.*/nettools.log'))
        self.assertEqual(len(nettools_logs), 1)
        self.assertIn('nettools self test done: 16 suites passed, 0 failed',
                      nettools_logs[0].read_text())
        smp2, = (args for args in nettools_boots
                 if args[args.index('-smp') + 1] == '2')
        self.assertIn('driver_selftest=network,ipv6',
                      smp2[smp2.index('-append') + 1])

    def test_slot_keeper_rejects_dead_runner(self):
        isolate = self.runner.parent / 'run-tests-isolate.py'
        for parent in ('1', str(os.getppid())):
            with self.subTest(parent=parent):
                result = subprocess.run(
                    [sys.executable, str(isolate), '--hold-slot', parent],
                    capture_output=True, text=True, timeout=5)
                self.assertEqual(result.returncode, 1,
                                 result.stdout + result.stderr)

    def test_runner_sigkill_releases_slot_and_helpers(self):
        lock = self.directory / 'aux-slot.runner-test'
        wrapper = self.directory / 'locked-runner.sh'
        wrapper.write_text('#!/bin/sh\n'
                           'exec 9>"$1"\n'
                           'flock -n 9 || exit 99\n'
                           'shift\n'
                           'exec "$@"\n')
        wrapper.chmod(0o755)
        logs = set(self.output.glob('kernel-tests.*'))
        runner = subprocess.Popen(
            [str(wrapper), str(lock), 'bash', str(RUNNER), '-k'],
            env=dict(self.env, RUN_TEST_GROUPS='efi-net'), cwd=self.directory,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        owned = {}
        try:
            deadline = time.monotonic() + host_scaled_timeout(90)
            echo_pid = None
            echo_log = None
            while (time.monotonic() < deadline and
                   (echo_pid is None or echo_log is None)):
                for log in set(self.output.glob('kernel-tests.*')) - logs:
                    candidate = log / 'network-echo.log'
                    try:
                        ready = 'network echo server ready' in candidate.read_text(
                            errors='replace')
                    except FileNotFoundError:
                        ready = False
                    if ready:
                        echo_log = candidate
                        break
                for pid in process_descendants(runner.pid):
                    if b'network-echo-server.py' in process_command(pid):
                        echo_pid = pid
                        break
                if runner.poll() is not None:
                    detail = '\n'.join(
                        f'--- {path}\n{path.read_text(errors="replace")}'
                        for log in set(self.output.glob('kernel-tests.*')) - logs
                        for path in sorted(log.iterdir()) if path.is_file())
                    self.fail(f'runner exited before starting the echo helper: '
                              f'{runner.stdout.read()}\n{detail}')
                time.sleep(.02)
            self.assertIsNotNone(echo_pid, 'network echo helper did not start')
            self.assertIsNotNone(
                echo_log, 'network echo helper did not publish readiness')
            runner.send_signal(signal.SIGSTOP)
            time.sleep(.05)
            for pid in [runner.pid, *process_descendants(runner.pid)]:
                identity = process_identity(pid)
                if identity is not None:
                    owned[pid] = identity
            self.assertIn(echo_pid, owned,
                          'echo helper disappeared before the trap fired')

            os.kill(runner.pid, signal.SIGKILL)
            runner.wait(timeout=host_scaled_timeout(5))
            slot_deadline = time.monotonic() + host_scaled_timeout(3)
            slot_free = False
            while time.monotonic() < slot_deadline:
                probe = subprocess.run(['flock', '-n', str(lock), 'true'],
                                       stdout=subprocess.DEVNULL,
                                       stderr=subprocess.DEVNULL)
                if probe.returncode == 0:
                    slot_free = True
                    break
                time.sleep(.02)
            helper_deadline = time.monotonic() + host_scaled_timeout(3)
            survivors = list(owned)
            while time.monotonic() < helper_deadline:
                survivors = [pid for pid, identity in owned.items()
                             if process_identity(pid) == identity]
                if not survivors:
                    break
                time.sleep(.02)
            detail = ', '.join(
                f'pid {pid} identity {owned[pid]} cmd {process_command(pid)!r} '
                f'fds [{process_fds(pid)}]' for pid in survivors)
            self.assertTrue(slot_free and not survivors,
                            f'slot_free={slot_free} surviving helpers: '
                            f'{detail or "none"}')
        finally:
            if runner.poll() is None:
                runner.kill()
                runner.wait(timeout=host_scaled_timeout(5))
            for pid, identity in owned.items():
                if process_identity(pid) == identity:
                    try:
                        os.kill(pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
            try:
                lock.unlink()
            except FileNotFoundError:
                pass
            if runner.stdout is not None:
                runner.stdout.close()

    def test_runner_sigterm_keeps_slot_until_qemu_teardown(self):
        lock = self.directory / 'aux-slot.runner-test'
        pidfile = self.directory / 'slow-qemu.pid'
        slow_qemu = self.directory / 'slow-qemu'
        slow_qemu.write_text(f'#!{sys.executable}\n' + r'''
import os
from pathlib import Path
import signal
import sys
import time

for arg in sys.argv[1:]:
    if 'dumpdtb=' in arg:
        Path(arg.split('dumpdtb=', 1)[1]).write_bytes(b'\0')
        raise SystemExit

for number in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
    signal.signal(number, lambda _number, _frame: None)
Path(os.environ['SLOW_QEMU_PID']).write_text(str(os.getpid()))
while True:
    time.sleep(1)
''')
        slow_qemu.chmod(0o755)
        wrapper = self.directory / 'locked-runner.sh'
        wrapper.write_text('#!/bin/sh\n'
                           'exec 9>"$1"\n'
                           'flock -n 9 || exit 99\n'
                           'shift\n'
                           'exec "$@"\n')
        wrapper.chmod(0o755)
        env = dict(self.env, RUN_TEST_GROUPS='nettools', QEMU=str(slow_qemu),
                   SLOW_QEMU_PID=str(pidfile))
        env.pop('QEMU_CPU', None)
        runner = None
        runner_pgid = None
        qemu_pid = None
        qemu_start = None

        def slot_free():
            probe = subprocess.run(
                ['flock', '-n', str(lock), 'true'],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            return probe.returncode == 0

        try:
            runner = subprocess.Popen(
                [str(wrapper), str(lock), 'bash', str(RUNNER), '-k'],
                env=env, cwd=self.directory, preexec_fn=os.setsid,
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            runner_pgid = os.getpgid(runner.pid)
            deadline = time.monotonic() + host_scaled_timeout(30)
            while time.monotonic() < deadline and not pidfile.exists():
                if runner.poll() is not None:
                    output = runner.stdout.read() if runner.stdout is not None else ''
                    self.fail('runner exited before starting slow QEMU:\n' + output)
                time.sleep(.02)
            self.assertTrue(pidfile.exists(), 'slow QEMU did not start')
            qemu_pid = int(pidfile.read_text())
            qemu_stat = process_stat(qemu_pid)
            self.assertIsNotNone(qemu_stat, 'slow QEMU exited before the signal')
            qemu_start = qemu_stat[1]
            self.assertFalse(slot_free(), 'runner slot was not transferred')

            os.killpg(runner_pgid, signal.SIGTERM)
            observed_qemu = False
            while True:
                stat = process_stat(qemu_pid)
                if stat is None or stat[1] != qemu_start:
                    break
                observed_qemu = True
                self.assertFalse(slot_free(),
                                 'runner slot released before QEMU teardown')
                time.sleep(.02)
            self.assertTrue(observed_qemu, 'slow QEMU exited before SIGTERM')
            runner.wait(timeout=host_scaled_timeout(10))
            deadline = time.monotonic() + host_scaled_timeout(3)
            while time.monotonic() < deadline and not slot_free():
                time.sleep(.02)
            self.assertTrue(slot_free(), 'runner slot remained held after teardown')
        finally:
            if runner is not None and runner.poll() is None:
                try:
                    os.killpg(runner_pgid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                runner.wait(timeout=host_scaled_timeout(5))
            if qemu_pid is not None:
                stat = process_stat(qemu_pid)
                if stat is not None and stat[1] == qemu_start:
                    try:
                        os.kill(qemu_pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
            try:
                lock.unlink()
            except FileNotFoundError:
                pass
            if runner is not None and runner.stdout is not None:
                runner.stdout.close()

    def test_real_runner_executes_nv_smp1_under_tcg(self):
        import json
        # The NV guest must override the ordinary suite's KVM/host defaults.
        self.env.update(QEMU_ACCEL='kvm', QEMU_CPU='host')
        result = self.run_runner('efi-nv')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        boots = [json.loads(line) for line in self.boots.read_text().splitlines()]
        self.assertEqual(len(boots), 1)
        dumps = [json.loads(line) for line in
                 Path(str(self.boots) + '.dumps').read_text().splitlines()]
        self.assertEqual(len(dumps), 1)
        dump_machine = dumps[0][dumps[0].index('-machine') + 1]
        self.assertIn('gic-version=3', dump_machine)
        self.assertIn('dumpdtb=', dump_machine)
        args = boots[0]
        for option in ('-accel', '-cpu'):
            self.assertEqual(dumps[0][dumps[0].index(option) + 1], args[args.index(option) + 1])
        for option, value in [('-accel', 'tcg'), ('-cpu', 'max,sve=off,sme=off'),
                              ('-smp', '1')]:
            self.assertEqual(args[args.index(option) + 1], value)
        self.assertIn('virtualization=on', args[args.index('-machine') + 1])
        self.assertEqual(args[args.index('-initrd') + 1],
                         str(self.output / 'driver-initramfs.cpio'))
        self.assertIn('virt_test_engine=nvhe', args[args.index('-append') + 1])

    def test_real_runner_rejects_a_dtb_without_pmu(self):
        self.env.update(FAKE_DTB_NO_PMU='1')
        result = self.run_runner('efi-nv')
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('cannot build a device tree', result.stdout)
        self.assertFalse(self.boots.exists())

    def test_real_runner_requires_translation_after_nv(self):
        result = self.run_runner('efi-nv', missing=True)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL efi-nv-smp1', result.stdout)
        self.env['FAKE_NV_WAIT_EXPIRED'] = '1'
        result = self.run_runner('efi-nv')
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('PANIC: selftest wait expired', result.stdout)

    def test_real_runner_executes_vhe_smp4_under_tcg(self):
        import json
        self.env.update(QEMU_ACCEL='kvm', QEMU_CPU='host')
        result = self.run_runner('efi-el1')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        boots = [json.loads(line) for line in self.boots.read_text().splitlines()]
        self.assertEqual(len(boots), 1)
        dumps = [json.loads(line) for line in
                 Path(str(self.boots) + '.dumps').read_text().splitlines()]
        self.assertEqual(len(dumps), 1)
        dump_machine = dumps[0][dumps[0].index('-machine') + 1]
        self.assertIn('gic-version=3', dump_machine)
        self.assertIn('dumpdtb=', dump_machine)
        args = boots[0]
        for option in ('-accel', '-cpu'):
            self.assertEqual(dumps[0][dumps[0].index(option) + 1], args[args.index(option) + 1])
        for option, value in [('-accel', 'tcg'), ('-cpu', 'max'), ('-smp', '4')]:
            self.assertEqual(args[args.index(option) + 1], value)
        self.assertIn('virtualization=on', args[args.index('-machine') + 1])
        self.assertEqual(args[args.index('-initrd') + 1],
                         str(self.output / 'driver-initramfs.cpio'))
        self.assertEqual(args[args.index('-append') + 1].count('usb_gadget_functions=adb'), 1)

    def test_real_runner_requires_all_vhe_suites(self):
        result = self.run_runner('efi-el1', missing=True)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL efi-el1-vhe-smp4', result.stdout)
        self.env['FAKE_EL1_STALL'] = '1'
        result = self.run_runner('efi-el1')
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL efi-el1-vhe-smp4', result.stdout)

    def test_real_runner_executes_userdata_group(self):
        result = self.run_runner('userdata', USERDATA_QEMU_FILESYSTEMS='f2fs')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('ok   userdata-qemu-fixtures', result.stdout)
        logs = list(self.output.glob('kernel-tests.*/userdata-qemu-fixtures.log'))
        self.assertEqual(len(logs), 1)
        self.assertIn('userdata guest QEMU fixture stub', logs[0].read_text())
        p0_logs = list(self.output.glob('kernel-tests.*/userdata-p0-fixture.log'))
        self.assertEqual(len(p0_logs), 1)
        self.assertIn('Ran 4 tests', p0_logs[0].read_text())


    def test_real_runner_runs_bare_boot_assertions(self):
        result = self.run_runner('bare')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('ok   bare-smp1: the built in programs are mounted without an archive',
                      result.stdout)
        self.assertIn('PASS: 14 checks, 0 failures', result.stdout)
        boots = [json.loads(line) for line in self.boots.read_text().splitlines()]
        self.assertEqual(sorted(int(args[args.index('-smp') + 1]) for args in boots),
                         [1, 4])
        result = self.run_runner('bare', missing=True)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('FAIL bare-smp1: the built in programs are mounted without an archive',
                      result.stdout)

class BoundedSerial:
    def __init__(self, capacity=256):
        self.capacity = capacity
        self.accepted = 0
        self.offered = 0
        self.echo = bytearray()
        self.input = bytearray()
        self.response = bytearray()

    def settimeout(self, timeout):
        pass

    def sendall(self, data):
        self.offered += len(data)
        room = max(0, self.capacity - len(self.echo))
        accepted = data[:room]
        self.accepted += len(accepted)
        for byte in accepted:
            if byte in (10, 13):
                self.echo.extend(b"\r\n")
            else:
                self.echo.append(byte)
        self.input.extend(accepted)
        if b"\n" in accepted:
            line = bytes(self.input).split(b"\n", 1)[0]
            match = re.search(rb"__NETCTL_RENEW_(\d+)__", line)
            if match:
                marker = f"__NETCTL_RENEW_{int(match.group(1))}__"
                self.response.extend(
                    f"\r\n{marker}:0\r\n{marker}:BEGIN\r\n{{\"ok\":true}}\r\n"
                    f"{marker}:END 0\r\n".encode())

    def recv(self, size):
        for pending in (self.echo, self.response):
            if pending:
                data = bytes(pending[:size])
                del pending[:size]
                return data
        raise socket.timeout()


class SerialHarness(unittest.TestCase):
    def test_long_command_waits_for_serial_echo(self):
        from importlib.machinery import SourceFileLoader
        from importlib.util import module_from_spec, spec_from_loader
        loader = SourceFileLoader(
            'netctl_renew_serial_test',
            str(Path(__file__).with_name('test-netctl-renew.py')))
        spec = spec_from_loader(loader.name, loader)
        module = module_from_spec(spec)
        loader.exec_module(module)
        guest = object.__new__(module.Guest)
        guest.sequence = 0
        guest.history = bytearray()
        guest.log = io.BytesIO()
        guest.console = BoundedSerial()
        guest.wait_diagnostics = lambda: {}
        guest.check_process = lambda: None
        result = guest.command(
            "printf '%s' '" + 'x' * 350 + "'",
            wait=module.Wait('serial flow control', 0.5))
        self.assertEqual(result, {'ok': True})
        self.assertEqual(guest.console.accepted, guest.console.offered)

    def test_long_guest_command_fits_the_receive_ring(self):
        from test_wait import GuestWaitMixin, Wait

        class Guest(GuestWaitMixin):
            COMMAND_PREFIX = 'NETCTL_RENEW'
            sequence = 0
            history = ''
            serial = BoundedSerial()

            def check_running(self):
                try:
                    self.history += self.serial.recv(64).decode()
                except socket.timeout:
                    pass

        guest = Guest()
        guest.command("printf '%s' '" + 'x' * 600 + "'", timeout=5)
        self.assertEqual(guest.serial.accepted, guest.serial.offered)


def test_names(suite):
    for test in suite:
        if isinstance(test, unittest.TestSuite):
            yield from test_names(test)
        else:
            yield test.id().partition('.')[2]


def run_all():
    """Run each test in a process of its own; every one builds its own scratch tree."""
    names = sorted(test_names(unittest.defaultTestLoader.loadTestsFromModule(
        sys.modules['__main__'])))
    jobs = max(1, min(16, (os.cpu_count() or 1) // 2))

    def run(name):
        started = time.monotonic()
        result = subprocess.run([sys.executable, __file__, name], text=True, errors='replace',
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        return name, result, time.monotonic() - started

    started = time.monotonic()
    with ThreadPoolExecutor(jobs) as pool:
        results = list(pool.map(run, names))
    failed = [name for name, result, _ in results if result.returncode]
    for name, result, seconds in results:
        if result.returncode:
            print(f'===== {name}: exit {result.returncode} in {seconds:.1f}s\n{result.stdout}')
    for name, _, seconds in sorted(results, key=lambda item: -item[2])[:5]:
        print(f'{seconds:6.1f}s {name}')
    print(f'Ran {len(names)} tests in {time.monotonic() - started:.1f}s with {jobs} jobs')
    print(f'FAILED ({len(failed)}): {" ".join(failed)}' if failed else 'OK')
    return bool(failed) or not names


if __name__ == '__main__':
    if len(sys.argv) > 1:
        unittest.main()
    sys.exit(run_all())
