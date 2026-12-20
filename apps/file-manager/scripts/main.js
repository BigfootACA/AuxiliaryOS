// SPDX-License-Identifier: LGPL-3.0-or-later
// Files — XML + JS + CSS + libaux-file-manager.so

const pathInput = sys.call('ui.find', 'path_input');
const statusLbl = sys.call('ui.find', 'status_lbl');
const entriesList = sys.call('ui.find', 'entries_list');

let cwd = '/';
let selectedPath = '';
let folderSeq = 1;

function fmtSize(sz) {
  if (sz >= 1048576) return (sz / 1048576).toFixed(1) + ' MB';
  if (sz >= 1024) return (sz / 1024).toFixed(1) + ' KB';
  return sz + ' B';
}

function joinPath(dir, name) {
  if (dir === '/') return '/' + name;
  return dir.replace(/\/+$/, '') + '/' + name;
}

function parentDir(dir) {
  const clean = dir.replace(/\/+$/, '');
  const idx = clean.lastIndexOf('/');
  if (idx <= 0) return '/';
  return clean.slice(0, idx);
}

function targetAppForPath(p) {
  const lower = p.toLowerCase();
  if (lower.endsWith('.png') || lower.endsWith('.jpg') ||
      lower.endsWith('.jpeg') || lower.endsWith('.svg') ||
      lower.endsWith('.bmp') || lower.endsWith('.gif')) {
    return 'org.auxiliaryos.image-viewer';
  }
  return 'org.auxiliaryos.text-editor';
}

function loadDir(dir) {
  let items;
  try {
    items = sys.call('fm.list', dir);
  } catch (e) {
    sys.call('ui.snackbar', 'Cannot read ' + dir, 1800);
    return;
  }
  cwd = dir;
  selectedPath = '';
  sys.call('ui.text', pathInput, cwd);
  sys.call('ui.text', statusLbl, cwd + '  (' + items.length + ' items)');
  sys.call('ui.clear', entriesList);

  items.sort(function (a, b) {
    if (a.dir !== b.dir) return a.dir ? -1 : 1;
    return a.name < b.name ? -1 : (a.name > b.name ? 1 : 0);
  });
  const limit = items.length > 100 ? 100 : items.length;
  for (let i = 0; i < limit; i++) {
    const it = items[i];
    const row = sys.call('ui.create', entriesList, 'm3_list_item', 'e_' + i);
    const label = it.dir ? ('[DIR] ' + it.name + '/') : (it.name + '  (' + fmtSize(it.size || 0) + ')');
    sys.call('ui.text', row, label);
    sys.call('ui.listen', row, 'clicked', 'on_entry', (it.dir ? 'D:' : 'F:') + it.name);
  }
}

try {
  const saved = sys.call('state.restore');
  if (saved && typeof saved.cwd === 'string' && saved.cwd) cwd = saved.cwd;
} catch (e) {}

const subs = [];
subs.push(sys.call('ui.on', 'on_bookmark', function (ev) {
  const target = ev && ev.user_data ? ev.user_data : '/';
  loadDir(target);
}));
subs.push(sys.call('ui.on', 'on_up', function () {
  loadDir(parentDir(cwd));
}));
subs.push(sys.call('ui.on', 'on_go', function () {
  if (selectedPath) {
    const pkg = targetAppForPath(selectedPath);
    try {
      sys.call('fm.open_with', pkg, selectedPath);
      sys.call('ui.snackbar', 'Opening in ' + pkg, 1600);
      return;
    } catch (e) {
      sys.call('ui.snackbar', 'Open failed', 1800);
      return;
    }
  }
  const p = sys.call('ui.text', pathInput) || '/';
  loadDir(p);
}));
subs.push(sys.call('ui.on', 'on_mkdir', function () {
  const target = joinPath(cwd, 'folder_' + (folderSeq++));
  try {
    sys.call('fm.mkdir', target);
    loadDir(cwd);
    sys.call('ui.snackbar', 'Created ' + target, 1600);
  } catch (e) {
    sys.call('ui.snackbar', 'mkdir failed (read-only?)', 2000);
  }
}));
subs.push(sys.call('ui.on', 'on_delete', function () {
  if (!selectedPath) {
    sys.call('ui.snackbar', 'Select a file first', 1600);
    return;
  }
  try {
    sys.call('fm.remove', selectedPath);
    sys.call('ui.snackbar', 'Deleted ' + selectedPath, 1600);
    loadDir(cwd);
  } catch (e) {
    sys.call('ui.snackbar', 'Delete failed', 2000);
  }
}));
subs.push(sys.call('ui.on', 'on_entry', function (ev) {
  const ud = ev && ev.user_data ? ev.user_data : '';
  const isDir = ud.slice(0, 2) === 'D:';
  const name = ud.slice(2);
  const full = joinPath(cwd, name);
  if (isDir) {
    loadDir(full);
    try { sys.call('state.save', { cwd: cwd }); } catch (e) {}
  } else {
    selectedPath = full;
    sys.call('ui.text', statusLbl, 'Selected: ' + full + ' (tap Open)');
  }
}));

loadDir(cwd);
