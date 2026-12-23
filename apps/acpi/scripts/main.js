// SPDX-License-Identifier: LGPL-3.0-or-later

const ENOENT = 2;
const status = ui.find('status_lbl');
const list = ui.find('table_list');
let tables = [];
// The one row shown when there is no table: why there is none.
let empty = '';

// printf for the %s, %u and %zu of a translated message.
function format(message) {
  const values = Array.prototype.slice.call(arguments, 1);
  return tr(message).replace(/%(s|u|zu)/g, () => String(values.shift()));
}
function setStatus(text, error) {
  ui.text(status, text);
  ui.class(status, error ? 'status error-' + ui.theme() : 'status');
}
function row(item) {
  if (!tables.length) return { label: empty, icon: 'list' };
  const table = tables[item.index];
  if (!table) return { label: '' };
  return {
    label: table.signature,
    detail: format('revision %u  ·  %u bytes  ·  %s', table.revision, table.length,
      table.oem_table_id),
    icon: 'file',
  };
}
function save(table, destination) {
  try { return sys.call('acpi.save', table.path, String(destination || '')); }
  catch (error) { return error.message; }
}
function showTable(table) {
  ui.dialog({
    title: table.signature,
    text: format('%u bytes  ·  revision %u  ·  %s %s', table.length, table.revision,
      table.oem_id, table.oem_table_id),
    fields: [{
      name: 'destination',
      label: tr('Save to'),
      value: '/tmp/' + table.signature + '.aml',
      // A failed save keeps the dialog and the path, with the reason under it.
      validate: value => save(table, value),
    }],
    actions: [
      { id: 'cancel', label: tr('Cancel'), kind: 'cancel' },
      { id: 'save', label: tr('Save'), kind: 'filled' },
    ],
  }, function (result) {
    if (result && result.id === 'save')
      setStatus(format('Saved %s to %s', table.signature, result.values.destination), false);
  });
}

const view = ui.vlist(list, {
  count: 0,
  bind: row,
  activate: item => { if (tables[item.index]) showTable(tables[item.index]); },
});

function refresh() {
  let rejected = 0;
  try {
    const snapshot = sys.call('acpi.snapshot');
    tables = snapshot.tables;
    rejected = snapshot.rejected;
    empty = tr('No ACPI tables found');
    if (!tables.length) setStatus(tr('0 tables'), false);
    else setStatus(rejected ? format('%zu tables  ·  %zu unreadable', tables.length, rejected) :
      format('%zu tables', tables.length), false);
  } catch (error) {
    tables = [];
    if (error.errno === ENOENT) {
      empty = tr('No ACPI tables: the firmware boots from a device tree');
      setStatus(tr('0 tables'), false);
    } else {
      empty = format('Read ACPI tables failed: %s', error.message);
      setStatus(empty, true);
    }
  }
  view.setCount(tables.length || 1);
  view.refresh();
}

ui.a11y(list, { label: tr('ACPI table list'), role: 'list' });
ui.a11y(ui.find('btn_refresh'), { label: tr('Refresh'), role: 'button' });
ui.on('on_refresh', refresh);
ui.shortcut('Escape', () => ui.close());
refresh();
