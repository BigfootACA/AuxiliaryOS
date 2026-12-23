// SPDX-License-Identifier: LGPL-3.0-or-later

const ui = {
  find: name => sys.call('ui.find', name),
  text: (handle, value) => value === undefined ? sys.call('ui.text', handle) :
    sys.call('ui.text', handle, value),
  clear: handle => sys.call('ui.clear', handle),
  create: (parent, tag, name) => sys.call('ui.create', parent, tag, name),
  on: (...args) => args.length === 2 ? sys.call('ui.on', ...args) :
    sys.call('ui.listen', ...args),
  vlist: (handle, options) => sys.call('ui.vlist', handle, options),
  dialog: (options, callback) => sys.call('ui.dialog', options, callback),
  snackbar: (message, timeout) => sys.call('ui.snackbar', message, timeout),
  a11y: (handle, options) => sys.call('ui.a11y', handle, options),
};
const T = typeof tr === 'function' ? tr : (s => s);
const status = ui.find('status_lbl');
const detail = ui.find('detail_lbl');
const error = ui.find('error_lbl');
const list = ui.find('table_list');
let tables = [];
let listView;

function setText(handle, value) { ui.text(handle, T(value)); }
function showError(prefix, reason) {
  const message = reason && reason.message ? reason.message : String(reason);
  setText(error, prefix + ': ' + message);
  ui.snackbar(T(prefix), 2200);
}
function row(row) {
  const table = tables[row.index];
  if (!table) return { label: T('No ACPI table'), enabled: false };
  return {
    label: table.signature + '  (' + table.length + ' B)',
    detail: 'revision ' + table.revision + '  ' + (table.oem_table_id || ''),
    enabled: true,
  };
}
function showTable(index) {
  const table = tables[index];
  if (!table) return;
  setText(detail, 'Signature: ' + table.signature + '\n' +
    'OEM ID: ' + (table.oem_id || '') + '\n' +
    'OEM Table: ' + (table.oem_table_id || '') + '\n' +
    'Revision: ' + table.revision + '\nLength: ' + table.length + ' bytes\n' +
    'Path: ' + table.path);
  ui.dialog({
    title: table.signature,
    text: (table.length || 0) + ' bytes  ·  revision ' + table.revision,
    fields: [{
      name: 'destination', label: T('Save to'), value: '',
      validate: value => String(value || '').trim() ? '' : T('Enter a destination path'),
    }],
    actions: [
      { id: 'cancel', label: T('Cancel'), kind: 'text' },
      { id: 'save', label: T('Save'), kind: 'filled' },
    ],
  }, function (result) {
    if (!result || result.id !== 'save') return;
    try {
      sys.call('acpi.save', table.path, result.values.destination);
      setText(status, 'Saved ' + table.signature + ' to ' + result.values.destination);
    } catch (saveError) { showError('Save failed', saveError); }
  });
}

listView = ui.vlist(list, {
  count: 0,
  bind: row,
  activate: payload => showTable(payload.index),
  select: payload => showTable(payload.index),
});
ui.a11y(list, { label: T('ACPI table list'), role: 'list', state: 'enabled' });

function refresh() {
  try {
    const snapshot = sys.call('acpi.snapshot') || { tables: [], rejected: 0 };
    tables = snapshot.tables || [];
    listView.setCount(tables.length);
    listView.refresh();
    setText(status, snapshot.rejected ? tables.length + ' tables  ·  ' +
      snapshot.rejected + ' unreadable' : tables.length + ' tables');
    if (!tables.length) setText(detail, 'No ACPI tables found');
    setText(error, '');
  } catch (refreshError) {
    tables = [];
    listView.setCount(0);
    listView.refresh();
    setText(status, 'No ACPI tables: ' + refreshError.message);
    setText(detail, 'The firmware may boot from a device tree');
  }
}

sys.call('ui.on', 'on_refresh', function () { refresh(); ui.snackbar(T('ACPI snapshot refreshed'), 1400); });
sys.call('app.on', 'visible', refresh);
refresh();
