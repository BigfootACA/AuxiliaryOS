# SPDX-License-Identifier: LGPL-3.0-or-later
"""Keep bounded historical observations without changing the owned guest."""
import json
import os
from pathlib import Path
import sys
import time

from keyboard import EfiInputQmp


class OwnerProgress:
    interval = 30
    query_budget = 25  # Connect/greeting, capabilities and three requests have five-second limits.

    def __init__(self, directory):
        self.directory = Path(directory)
        self.stream = (self.directory / 'owner-progress.jsonl').open('xb', buffering=0)
        self.started = time.monotonic()
        self.next = self.started

    def observe_qmp(self):
        observation = {'non_atomic': True}
        connection = EfiInputQmp(str(self.directory / 'qmp.sock'))
        try:
            observation['status'] = connection.command('query-status')
            blocks = connection.command('query-blockstats')
            observation['blocks'] = [{
                'device': block.get('device'),
                'read_bytes': block['stats']['rd_bytes'],
                'written_bytes': block['stats']['wr_bytes'],
                'failed_reads': block['stats']['failed_rd_operations'],
                'failed_writes': block['stats']['failed_wr_operations'],
            } for block in blocks]
            observation['registers'] = connection.command('human-monitor-command', {'command-line': 'info registers -a'})
        except (OSError, RuntimeError, ValueError, KeyError) as error:
            observation['error'] = str(error)
        finally:
            connection.close()
        return observation

    def record(self, phase, deadline, children, *, force=False, outcome=None):
        now = time.monotonic()
        if not force and now < self.next:
            return False
        self.next = now + self.interval
        try:
            state = {
                'phase': phase, 'outcome': outcome, 'elapsed': now - self.started,
                'monotonic': now, 'remaining': max(0, deadline - now), 'wall_time': time.time(),
                'owner_pid': os.getpid(), 'owner_parent': os.getppid(), 'owner_group': os.getpgrp(),
                'children': {name: {'pid': getattr(child, 'pid', None), 'returncode': child.poll()} for name, child in children.items()},
            }
            guest = state['children'].get('qemu.log')
            if phase in ('pre-ebs', 'native') and state['remaining'] > self.query_budget and guest and guest['returncode'] is None:
                controller = state['children'].get('native-commands.log')
                if controller and controller['returncode'] is None:
                    state['qmp'] = {'skipped': 'native command controller owns this monitor'}
                elif (prompt := state['children'].get('boot-prompt.log')) and prompt['returncode'] is None:
                    state['qmp'] = {'skipped': 'optical prompt controller owns this monitor'}
                else:
                    state['qmp'] = self.observe_qmp()
            self.stream.write((json.dumps(state) + '\n').encode())
            os.fsync(self.stream.fileno())
        except (OSError, RuntimeError, ValueError, KeyError) as error:
            print('Progress recording: ' + str(error), file=sys.stderr, flush=True)
            return False
        return True

    def close(self):
        self.stream.close()
