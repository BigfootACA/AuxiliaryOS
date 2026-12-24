// SPDX-License-Identifier: LGPL-3.0-or-later

var snapshot = null, failure = null;
try { snapshot = sys.call('acpi.snapshot'); } catch (error) { failure = error; }
if (snapshot) {
  check(Array.isArray(snapshot.tables), 'ACPI snapshot returns every table');
  check(typeof snapshot.rejected === 'number', 'ACPI rejection count is reported');
} else {
  check(failure.errno === ENOENT, 'only firmware without ACPI has no snapshot');
  check(tables.length === 0 && empty === tr('No ACPI tables: the firmware boots from a device tree'),
    'the list says why it is empty');
}
check(sys.call('acpi.save', '/nonexistent', '/tmp/x.aml') !== '', 'a failed save says why');
