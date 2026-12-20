// SPDX-License-Identifier: LGPL-3.0-or-later
// Bus Manager — XML + JS + CSS + libaux-busmgr.so

const prefixLbl = sys.call('ui.find', 'prefix_lbl');
const nodeList = sys.call('ui.find', 'node_list');
const detailLbl = sys.call('ui.find', 'detail_lbl');

let curPrefix = '/';
let allEntries = [];

function parentOf(p) {
  if (!p || p === '/') return '/';
  const idx = p.lastIndexOf('/');
  return idx <= 0 ? '/' : p.slice(0, idx);
}

function reloadBus() {
  try {
    allEntries = sys.call('busm.list', '/') || [];
  } catch (e) {
    allEntries = [];
    sys.call('ui.text', prefixLbl, 'Failed to enumerate ipcbus');
    return;
  }
  renderLevel(curPrefix);
}

function renderLevel(prefix) {
  curPrefix = prefix;
  const dirs = {};
  const members = [];
  const base = prefix === '/' ? '/' : (prefix + '/');

  for (let i = 0; i < allEntries.length; i++) {
    const e = allEntries[i];
    const p = e.path || '';
    if (p === prefix) {
      members.push(e);
    } else if (p.indexOf(base) === 0) {
      const rest = p.slice(base.length);
      const slash = rest.indexOf('/');
      const seg = slash >= 0 ? rest.slice(0, slash) : rest;
      if (seg) dirs[seg] = true;
    }
  }

  const dirNames = Object.keys(dirs).sort();
  sys.call(
    'ui.text',
    prefixLbl,
    curPrefix + '  (' + dirNames.length + ' nodes, ' + members.length + ' members)'
  );
  sys.call('ui.clear', nodeList);

  let idx = 0;
  for (let i = 0; i < dirNames.length && idx < 80; i++, idx++) {
    const name = dirNames[i];
    const full = prefix === '/' ? ('/' + name) : (prefix + '/' + name);
    const row = sys.call('ui.create', nodeList, 'm3_list_item', 'd_' + idx);
    sys.call('ui.text', row, '[NODE] ' + name + '/');
    sys.call('ui.listen', row, 'clicked', 'on_node', 'D:' + full);
  }
  for (let i = 0; i < members.length && idx < 100; i++, idx++) {
    const m = members[i];
    const row = sys.call('ui.create', nodeList, 'm3_list_item', 'm_' + idx);
    sys.call('ui.text', row, '[' + (m.kind || 'member') + '] ' + (m.name || ''));
    sys.call('ui.listen', row, 'clicked', 'on_node', 'M:' + i);
  }
  if (members.length) {
    const lines = [];
    for (let i = 0; i < members.length && i < 16; i++) {
      lines.push((members[i].kind || '?') + ' ' + (members[i].name || ''));
    }
    sys.call('ui.text', detailLbl, curPrefix + '\n' + lines.join('\n'));
  } else {
    sys.call('ui.text', detailLbl, curPrefix + ' (' + dirNames.length + ' child nodes)');
  }
}

const subs = [];
subs.push(sys.call('ui.on', 'on_up', function () {
  renderLevel(parentOf(curPrefix));
}));
subs.push(sys.call('ui.on', 'on_refresh', function () {
  reloadBus();
  sys.call('ui.snackbar', 'Bus tree refreshed', 1400);
}));
subs.push(sys.call('ui.on', 'on_node', function (ev) {
  const ud = ev && ev.user_data ? ev.user_data : '';
  if (ud.slice(0, 2) === 'D:') {
    renderLevel(ud.slice(2));
  }
}));

reloadBus();
