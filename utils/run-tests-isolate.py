#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Own test helper sessions and keep slot locks out of their descendants."""

import ctypes
import os
import select
import signal
import sys
import time


PR_SET_PDEATHSIG = 1
SLOT_DIRECTORY = os.environ.get('RUNNER_SLOT_DIRECTORY', '/tmp')
SLOT_PREFIX = 'aux-slot.'


def set_parent_death_signal(number):
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.prctl(PR_SET_PDEATHSIG, int(number), 0, 0, 0) != 0:
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error))


def open_fds():
    try:
        return [int(name) for name in os.listdir('/proc/self/fd')]
    except FileNotFoundError:
        return []


def is_slot_fd(fd):
    try:
        target = os.readlink(f'/proc/self/fd/{fd}')
    except OSError:
        return False
    target = target.removesuffix(' (deleted)')
    return (os.path.dirname(target) == SLOT_DIRECTORY and
            os.path.basename(target).startswith(SLOT_PREFIX))


def close_fds(keep):
    for fd in open_fds():
        if fd not in keep:
            try:
                os.close(fd)
            except OSError:
                pass


def process_start_time(pid):
    try:
        with open(f'/proc/{pid}/stat') as stream:
            fields = stream.read().rpartition(')')[2].split()
        return fields[19]
    except (FileNotFoundError, OSError, IndexError, ValueError):
        return None


def process_descendants(parent):
    found = []
    pending = [parent]
    while pending:
        current = pending.pop()
        try:
            with open(f'/proc/{current}/task/{current}/children') as stream:
                values = stream.read().split()
        except (FileNotFoundError, OSError):
            continue
        for value in values:
            try:
                child = int(value)
            except ValueError:
                continue
            found.append(child)
            pending.append(child)
    return found


def hold_slot(parent):
    if parent <= 1 or os.getppid() != parent:
        return 1
    parent_start = process_start_time(parent)

    def wake(_number, _frame):
        pass

    for number in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        signal.signal(number, wake)
    try:
        os.setsid()
        set_parent_death_signal(signal.SIGTERM)
    except OSError as error:
        print(f'run-tests-isolate: cannot hold slot: {error}', file=sys.stderr,
              flush=True)
        return 1
    current_parent = os.getppid()
    if current_parent <= 1 or current_parent != parent:
        return 1
    locks = {fd for fd in open_fds() if is_slot_fd(fd)}
    if not locks:
        print('run-tests-isolate: no inherited slot lock', file=sys.stderr, flush=True)
        return 1
    os.write(1, f'{os.getpid()}\n'.encode())
    close_fds(locks | {0, 1, 2})
    tracked = {}
    while True:
        for pid in process_descendants(parent):
            if pid == os.getpid():
                continue
            start = process_start_time(pid)
            if start is not None:
                tracked[pid] = start
        if (os.getppid() != parent or
                (parent_start is not None and
                 process_start_time(parent) != parent_start)):
            break
        time.sleep(0.05)
    # The runner may have been SIGKILLed before its helper supervisors could
    # forward teardown.  Ask every still-live descendant to leave so the
    # keeper cannot retain the slot indefinitely.
    for pid, start in tracked.items():
        if process_start_time(pid) != start:
            continue
        try:
            os.kill(pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
    while tracked:
        tracked = {
            pid: start for pid, start in tracked.items()
            if process_start_time(pid) == start
        }
        if tracked:
            time.sleep(0.05)


def exit_code(status):
    if os.WIFEXITED(status):
        return os.WEXITSTATUS(status)
    if os.WIFSIGNALED(status):
        return 128 + os.WTERMSIG(status)
    return 1


def supervise(command):
    parent = os.getppid()
    supervisor = os.getpid()
    try:
        set_parent_death_signal(signal.SIGTERM)
    except OSError as error:
        print(f'run-tests-isolate: cannot supervise helper: {error}', file=sys.stderr,
              flush=True)
        return 1
    if os.getppid() != parent:
        return 1
    close_fds({fd for fd in open_fds() if not is_slot_fd(fd)})

    child = [None]
    blocked = {signal.SIGTERM, signal.SIGINT, signal.SIGHUP}

    def forward(number, _frame):
        pid = child[0]
        if pid is None:
            os._exit(128 + number)
        try:
            os.killpg(pid, number)
        except ProcessLookupError:
            pass
        signal.setitimer(signal.ITIMER_REAL, 1)

    def kill_group(_number, _frame):
        if child[0] is not None:
            try:
                os.killpg(child[0], signal.SIGKILL)
            except ProcessLookupError:
                pass

    signal.signal(signal.SIGTERM, forward)
    signal.signal(signal.SIGINT, forward)
    signal.signal(signal.SIGHUP, forward)
    signal.signal(signal.SIGALRM, kill_group)
    signal.pthread_sigmask(signal.SIG_BLOCK, blocked)
    pid = os.fork()
    if pid == 0:
        try:
            signal.pthread_sigmask(signal.SIG_UNBLOCK, blocked)
            signal.setitimer(signal.ITIMER_REAL, 0)
            signal.signal(signal.SIGTERM, signal.SIG_DFL)
            signal.signal(signal.SIGINT, signal.SIG_DFL)
            signal.signal(signal.SIGHUP, signal.SIG_DFL)
            signal.signal(signal.SIGALRM, signal.SIG_DFL)
            os.setsid()
            set_parent_death_signal(signal.SIGKILL)
            if os.getppid() != supervisor:
                os._exit(1)
            os.execvp(command[0], command)
        except BaseException as error:
            print(f'run-tests-isolate: cannot execute helper: {error}',
                  file=sys.stderr, flush=True)
        os._exit(127)
    child[0] = pid
    signal.pthread_sigmask(signal.SIG_UNBLOCK, blocked)
    while True:
        try:
            waited, status = os.waitpid(pid, 0)
        except InterruptedError:
            continue
        except ChildProcessError:
            return 1
        if waited == pid:
            break
    signal.setitimer(signal.ITIMER_REAL, 0)
    return exit_code(status)


def watch_parent(parent, group):
    current = os.getppid()
    try:
        set_parent_death_signal(signal.SIGKILL)
    except OSError as error:
        print(f'run-tests-isolate: cannot watch parent: {error}', file=sys.stderr,
              flush=True)
        return 1
    if os.getppid() != current or parent <= 1 or group <= 1:
        return 1
    if os.getpgid(0) != group:
        print(f'run-tests-isolate: refusing group {group}, watcher is in '
              f'{os.getpgid(0)}',
              file=sys.stderr, flush=True)
        return 2
    close_fds({0, 1, 2})
    try:
        pidfd = os.pidfd_open(parent)
    except ProcessLookupError:
        pidfd = None
    if pidfd is not None:
        poller = select.poll()
        poller.register(pidfd, select.POLLIN)
        while True:
            try:
                poller.poll()
                break
            except InterruptedError:
                continue
        os.close(pidfd)
    try:
        os.killpg(group, signal.SIGKILL)
    except ProcessLookupError:
        pass
    return 0


def main(argv):
    if argv[1:2] == ['--hold-slot']:
        if len(argv) != 3:
            print('usage: run-tests-isolate.py --hold-slot PID', file=sys.stderr)
            return 2
        try:
            parent = int(argv[2])
        except ValueError:
            print('run-tests-isolate: invalid parent PID', file=sys.stderr)
            return 2
        return hold_slot(parent)
    if argv[1:2] == ['--watch-parent']:
        if len(argv) != 4:
            print('usage: run-tests-isolate.py --watch-parent PID GROUP',
                  file=sys.stderr)
            return 2
        return watch_parent(int(argv[2]), int(argv[3]))
    if len(argv) < 2:
        print('usage: run-tests-isolate.py COMMAND [ARG...]', file=sys.stderr)
        return 2
    return supervise(argv[1:])


if __name__ == '__main__':
    raise SystemExit(main(sys.argv))
