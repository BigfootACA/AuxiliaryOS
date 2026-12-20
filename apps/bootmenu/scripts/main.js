// SPDX-License-Identifier: LGPL-3.0-or-later
// Boot Manager — XML + JS + CSS + libaux-bootmenu.so

const statusLbl = sys.call('ui.find', 'status_lbl');
const entryList = sys.call('ui.find', 'entry_list');

let entries = [];
let selectedId = '';

function refresh() {
  try {
    const raw = sys.call('bootm.list');
    if (Array.isArray(raw)) {
      entries = raw;
    } else if (raw && Array.isArray(raw.items)) {
      entries = raw.items;
    } else {
      entries = [];
    }
  } catch (e) {
    entries = [];
  }
  sys.call(
    'ui.text',
    statusLbl,
    'Boot entries: ' + entries.length +
      (selectedId ? (' | Selected: ' + selectedId) : '')
  );
  sys.call('ui.clear', entryList);
  if (!entries.length) {
    const empty = sys.call('ui.create', entryList, 'm3_list_item', 'empty');
    sys.call('ui.text', empty, 'No boot entries discovered');
    return;
  }
  for (let i = 0; i < entries.length; i++) {
    const e = entries[i];
    const id = e.id || ('' + i);
    const title = e.title || e.name || id;
    const mark = (id === selectedId) ? '* ' : '';
    const row = sys.call('ui.create', entryList, 'm3_list_item', 'b_' + i);
    sys.call('ui.text', row, mark + title);
    sys.call('ui.listen', row, 'clicked', 'on_select', id);
  }
}

const subs = [];
subs.push(sys.call('ui.on', 'on_select', function (ev) {
  selectedId = ev && ev.user_data ? ev.user_data : '';
  refresh();
}));
subs.push(sys.call('ui.on', 'on_rescan', function () {
  try { sys.call('bootm.rescan'); } catch (e) {}
  refresh();
  sys.call('ui.snackbar', 'Rescanned boot entries', 1500);
}));
subs.push(sys.call('ui.on', 'on_boot', function () {
  if (!selectedId) {
    sys.call('ui.snackbar', 'Select a boot entry first', 1600);
    return;
  }
  try {
    sys.call('bootm.boot', selectedId);
    sys.call('ui.snackbar', 'Booting ' + selectedId, 2000);
  } catch (e) {
    sys.call('ui.snackbar', 'Boot failed', 2000);
  }
}));

refresh();
