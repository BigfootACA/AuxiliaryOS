// SPDX-License-Identifier: LGPL-3.0-or-later
// ACPI Manager — XML + JS + CSS + libaux-acpi.so

const statusLbl = sys.call('ui.find', 'status_lbl');
const tableList = sys.call('ui.find', 'table_list');
const detailLbl = sys.call('ui.find', 'detail_lbl');

let tables = [];

function refresh() {
  let snap;
  try {
    snap = sys.call('acpi.snapshot');
  } catch (e) {
    sys.call('ui.text', statusLbl, 'ACPI firmware not present on this platform');
    sys.call('ui.clear', tableList);
    const empty = sys.call('ui.create', tableList, 'm3_list_item', 'empty');
    sys.call('ui.text', empty, 'No ACPI tables available');
    return;
  }
  tables = (snap && Array.isArray(snap.tables)) ? snap.tables : [];
  sys.call('ui.text', statusLbl, 'ACPI tables: ' + tables.length);
  sys.call('ui.clear', tableList);
  if (!tables.length) {
    const empty = sys.call('ui.create', tableList, 'm3_list_item', 'empty');
    sys.call('ui.text', empty, 'No ACPI tables reported');
    return;
  }
  for (let i = 0; i < tables.length; i++) {
    const t = tables[i];
    const row = sys.call('ui.create', tableList, 'm3_list_item', 'tbl_' + i);
    sys.call('ui.text', row, (t.signature || '????') + '  (' + (t.length || 0) + ' B)');
    sys.call('ui.listen', row, 'clicked', 'on_select', '' + i);
  }
}

const subs = [];
subs.push(sys.call('ui.on', 'on_refresh', function () {
  refresh();
  sys.call('ui.snackbar', 'ACPI snapshot refreshed', 1400);
}));
subs.push(sys.call('ui.on', 'on_select', function (ev) {
  const idx = parseInt(ev && ev.user_data ? ev.user_data : '-1', 10);
  if (idx < 0 || idx >= tables.length) return;
  const t = tables[idx];
  sys.call(
    'ui.text',
    detailLbl,
    'Signature: ' + (t.signature || '') +
      '\nOEM ID: ' + (t.oem_id || '') +
      '\nOEM Table: ' + (t.oem_table_id || '') +
      '\nRevision: ' + (t.revision || 0) +
      '\nLength: ' + (t.length || 0) + ' bytes'
  );
}));

refresh();
