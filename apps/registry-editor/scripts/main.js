// SPDX-License-Identifier: LGPL-3.0-or-later
// Registry Editor — XML + JS + CSS + libaux-registry-editor.so

const hivePath = sys.call('ui.find', 'hive_path');
const statusLbl = sys.call('ui.find', 'status_lbl');
const regList = sys.call('ui.find', 'reg_list');

let curHive = '';
let curKey = '\\';

function browse(keyPath) {
  if (!curHive) return;
  let data;
  try {
    data = sys.call('reg.list', curHive, keyPath);
  } catch (e) {
    sys.call('ui.snackbar', 'Cannot read registry key', 1800);
    return;
  }
  curKey = keyPath;
  const subkeys = (data && data.subkeys) ? data.subkeys : [];
  const values = (data && data.values) ? data.values : [];
  sys.call('ui.text', statusLbl, curKey + ' (' + subkeys.length + ' keys, ' + values.length + ' values)');
  sys.call('ui.clear', regList);
  let idx = 0;
  for (let i = 0; i < subkeys.length && idx < 60; i++, idx++) {
    const k = subkeys[i];
    const next = curKey === '\\' ? ('\\' + k) : (curKey + '\\' + k);
    const row = sys.call('ui.create', regList, 'm3_list_item', 'k_' + idx);
    sys.call('ui.text', row, '[KEY] ' + k);
    sys.call('ui.listen', row, 'clicked', 'on_key', next);
  }
  for (let i = 0; i < values.length && idx < 100; i++, idx++) {
    const v = values[i];
    const row = sys.call('ui.create', regList, 'm3_list_item', 'v_' + idx);
    sys.call('ui.text', row, (v.name || '(Default)') + '  [' + (v.type || '') + ']');
  }
}

const subs = [];
subs.push(sys.call('ui.on', 'on_open', function () {
  const p = sys.call('ui.text', hivePath) || '';
  if (!p) { sys.call('ui.snackbar', 'Enter hive path first', 1600); return; }
  curHive = p;
  browse('\\');
}));
subs.push(sys.call('ui.on', 'on_up', function () {
  if (!curHive || curKey === '\\') return;
  const idx = curKey.lastIndexOf('\\');
  browse(idx <= 0 ? '\\' : curKey.slice(0, idx));
}));
subs.push(sys.call('ui.on', 'on_key', function (ev) {
  const next = ev && ev.user_data ? ev.user_data : '\\';
  browse(next);
}));
