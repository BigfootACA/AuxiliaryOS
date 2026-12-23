// SPDX-License-Identifier: LGPL-3.0-or-later
// Run inside apphost after the XML framework merge.

function check(condition, message) {
  if (!condition) throw new Error(message);
}

const snapshot = sys.call('acpi.snapshot');
check(Array.isArray(snapshot.tables), 'ACPI snapshot returns every table');
check(typeof snapshot.rejected === 'number', 'ACPI rejection count is reported');
// The UI test selects a table, validates a destination, then saves its bytes.
