// SPDX-License-Identifier: LGPL-3.0-or-later
// Config Manager — XML + JS + CSS + libaux-confmgr.so

const pathLbl = sys.call('ui.find', 'path_lbl');
const keyInput = sys.call('ui.find', 'key_input');
const valInput = sys.call('ui.find', 'val_input');
const treeList = sys.call('ui.find', 'tree_list');

let ns = 'system';
let curPath = '/';

function joinPath(base, child) {
  if (base === '/') return '/' + child;
  return base + '/' + child;
}

function parentPath(p) {
  if (!p || p === '/') return '/';
  const idx = p.lastIndexOf('/');
  return idx <= 0 ? '/' : p.slice(0, idx);
}

function loadNode(p) {
  let children = [];
  try {
    children = sys.call('cfg.list', ns, p) || [];
  } catch (e) {
    sys.call('ui.snackbar', 'Cannot list ' + p, 1800);
    return;
  }
  curPath = p;
  sys.call('ui.text', pathLbl, ns + ' : ' + curPath + ' (' + children.length + ')');
  sys.call('ui.clear', treeList);
  for (let i = 0; i < children.length; i++) {
    const ch = children[i];
    const row = sys.call('ui.create', treeList, 'm3_list_item', 'n_' + i);
    const full = joinPath(curPath, ch.name);
    let label = ch.name;
    if (ch.branch) label = '[DIR] ' + ch.name + '/';
    else if (ch.preview !== undefined) label = ch.name + ' = ' + ch.preview;
    sys.call('ui.text', row, label);
    sys.call('ui.listen', row, 'clicked', 'on_item', (ch.branch ? 'B:' : 'L:') + full);
  }
}

const subs = [];
subs.push(sys.call('ui.on', 'on_ns', function (ev) {
  const target = ev && ev.user_data ? ev.user_data : 'system';
  ns = target;
  loadNode('/');
  sys.call('ui.snackbar', 'Namespace: ' + ns, 1400);
}));
subs.push(sys.call('ui.on', 'on_up', function () {
  loadNode(parentPath(curPath));
}));
subs.push(sys.call('ui.on', 'on_refresh', function () {
  loadNode(curPath);
  sys.call('ui.snackbar', 'Refreshed ' + curPath, 1400);
}));
subs.push(sys.call('ui.on', 'on_item', function (ev) {
  const ud = ev && ev.user_data ? ev.user_data : '';
  const isBranch = ud.slice(0, 2) === 'B:';
  const full = ud.slice(2);
  if (isBranch) {
    loadNode(full);
  } else {
    sys.call('ui.text', keyInput, full);
    try {
      const val = sys.call('cfg.get', ns, full);
      sys.call('ui.text', valInput, typeof val === 'string' ? val : JSON.stringify(val));
    } catch (e) {}
  }
}));
subs.push(sys.call('ui.on', 'on_set', function () {
  const k = sys.call('ui.text', keyInput) || '';
  const v = sys.call('ui.text', valInput) || '';
  if (!k) { sys.call('ui.snackbar', 'Select or enter a key', 1600); return; }
  try {
    sys.call('cfg.set', ns, k, v);
    loadNode(curPath);
    sys.call('ui.snackbar', 'Updated ' + k, 1600);
  } catch (e) {
    sys.call('ui.snackbar', 'Set failed', 1800);
  }
}));
subs.push(sys.call('ui.on', 'on_delete', function () {
  const k = sys.call('ui.text', keyInput) || '';
  if (!k) { sys.call('ui.snackbar', 'Select a key first', 1600); return; }
  try {
    sys.call('cfg.delete', ns, k);
    loadNode(curPath);
    sys.call('ui.snackbar', 'Deleted ' + k, 1600);
  } catch (e) {
    sys.call('ui.snackbar', 'Delete failed', 1800);
  }
}));

loadNode('/');
