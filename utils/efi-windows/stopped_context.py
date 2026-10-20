# SPDX-License-Identifier: LGPL-3.0-or-later
"""Read kernel objects through stopped CPUs without changing target state."""


def read_stopped_context(debugger, read):
    """Materialize read() in one readable context, restoring the selected CPU."""
    selected = debugger.selected_thread()
    if selected is None:
        raise debugger.GdbError('kernel capture requires a selected stopped CPU')
    contexts = [selected] + [cpu for cpu in debugger.selected_inferior().threads() if cpu != selected]
    errors = []
    try:
        for cpu in contexts:
            if not cpu.is_stopped():
                errors.append(f'CPU thread {cpu.num}: not stopped')
                continue
            try:
                cpu.switch()
                return read()
            except (debugger.error, TypeError, ValueError) as error:
                errors.append(f'CPU thread {cpu.num}: {error}')
        raise debugger.GdbError('kernel capture unavailable: ' + '; '.join(errors))
    finally:
        selected.switch()
