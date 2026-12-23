// SPDX-License-Identifier: LGPL-3.0-or-later
// Run inside apphost after the XML framework merge.

function check(condition, message) {
  if (!condition) throw new Error(message);
}

const first = sys.call('sysmon.snapshot');
check(Array.isArray(first.procs), 'snapshot returns a process array');
check(Array.isArray(first.gpu.devices), 'snapshot returns GPU devices');
check(Array.isArray(first.network.interfaces), 'snapshot returns network interfaces');
check(Array.isArray(first.sensors), 'snapshot returns sensors');
sys.call('sysmon.filter', '');
sys.call('sysmon.sort', 2);
sys.call('sysmon.visible', false);
const hidden = sys.call('sysmon.snapshot');
check(hidden.process_count === first.process_count, 'hidden snapshot does not resample');
sys.call('sysmon.visible', true);
sys.call('sysmon.select', 0);
// The UI test additionally activates terminate/kill and cancels the dialog.
