// SPDX-License-Identifier: LGPL-3.0-or-later
// Clipboard — XML + JS + CSS + libaux-clipboard.so system app

const statusLbl = sys.call('ui.find', 'status_label');
const inputField = sys.call('ui.find', 'entry_input');
const historyList = sys.call('ui.find', 'history_list');

let items = [];
let selectedIdx = -1;

function loadAll() {
  try {
    const loaded = sys.call('clip.load');
    items = Array.isArray(loaded) ? loaded : [];
  } catch (e) {
    items = [];
  }
  let current = '';
  try {
    current = sys.call('clipboard.get') || '';
  } catch (e) {}
  if (current && (items.length === 0 || items[0] !== current)) {
    items = [current].concat(items.filter(function (x) { return x !== current; }));
    try { sys.call('clip.save', items); } catch (e) {}
  }
  sys.call(
    'ui.text',
    statusLbl,
    current ? ('Current: ' + current.slice(0, 80)) : 'System clipboard is empty'
  );
  render();
}

function render() {
  sys.call('ui.clear', historyList);
  if (!items.length) {
    const empty = sys.call('ui.create', historyList, 'm3_list_item', 'empty_item');
    sys.call('ui.text', empty, 'No clipboard history yet');
    return;
  }
  for (let i = 0; i < items.length; i++) {
    const row = sys.call('ui.create', historyList, 'm3_list_item', 'item_' + i);
    const preview = items[i].replace(/\n/g, ' ').slice(0, 96);
    const prefix = (i === selectedIdx) ? '* ' : '';
    sys.call('ui.text', row, prefix + (i + 1) + '. ' + preview);
    sys.call('ui.listen', row, 'clicked', 'on_select', '' + i);
  }
}

function persist() {
  try { sys.call('clip.save', items); } catch (e) {}
}

const subs = [];

subs.push(sys.call('ui.on', 'on_add', function () {
  const text = sys.call('ui.text', inputField);
  if (!text) {
    sys.call('ui.snackbar', 'Enter text first', 1800);
    return;
  }
  items = [text].concat(items.filter(function (x) { return x !== text; }));
  selectedIdx = 0;
  try { sys.call('clipboard.set', text); } catch (e) {}
  persist();
  sys.call('ui.text', inputField, '');
  sys.call('ui.text', statusLbl, 'Current: ' + text.slice(0, 80));
  render();
  sys.call('ui.snackbar', 'Copied to clipboard', 2000);
}));

subs.push(sys.call('ui.on', 'on_sync', function () {
  loadAll();
  sys.call('ui.snackbar', 'Synced clipboard', 1500);
}));

subs.push(sys.call('ui.on', 'on_clear', function () {
  items = [];
  selectedIdx = -1;
  persist();
  try { sys.call('clipboard.set', ''); } catch (e) {}
  sys.call('ui.text', statusLbl, 'System clipboard is empty');
  render();
  sys.call('ui.snackbar', 'Clipboard history cleared', 2000);
}));

subs.push(sys.call('ui.on', 'on_select', function (ev) {
  const idx = parseInt(ev && ev.user_data ? ev.user_data : '-1', 10);
  if (idx < 0 || idx >= items.length) return;
  selectedIdx = idx;
  const text = items[idx];
  try { sys.call('clipboard.set', text); } catch (e) {}
  sys.call('ui.text', inputField, text);
  sys.call('ui.text', statusLbl, 'Current: ' + text.slice(0, 80));
  render();
  sys.call('ui.snackbar', 'Copied entry #' + (idx + 1), 1800);
}));

loadAll();
