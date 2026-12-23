// SPDX-License-Identifier: LGPL-3.0-or-later
// Config Manager — XML + JS over the shared read-only configuration model.

const T = tr;
function find(name) { return ui.find(name); }
function setText(handle, value) { if (handle) ui.text(handle, String(value == null ? '' : value)); }
function getText(handle) { return handle ? ui.text(handle) : ''; }
function visible(handle, value) { if (handle) ui.visible(handle, !!value); }
function callNative(name) { return sys.call.apply(sys, [name].concat(Array.prototype.slice.call(arguments, 1))); }
function errorText(error) {
  if (!error) return T('Unknown error');
  return error.message || String(error);
}
// Replaces the conversions of a C format one after the other.
function format(text) {
  const args = Array.prototype.slice.call(arguments, 1);
  let next = 0;
  return String(text).replace(/%(zu|s|d)/g, function () { return String(args[next++]); });
}

const MOBILE_WIDTH = 720;
const ENOTRECOVERABLE = 131;

const searchInput = find('search_input');
const treeList = find('tree_list');
const crumbRow = find('crumb_row');
const emptyLabel = find('empty_lbl');
const statusLabel = find('status_lbl');
const saveNode = find('save_node');
const saveFile = find('save_file');
const saveStatus = find('save_status');

ui.a11y(treeList, { label: T('Configuration entries'), role: 'list' });
ui.a11y(searchInput, { label: T('Search') });

let currentPath = '/';
let search = '';
let rows = [];
let selected = null;
let tree = null;
let listWidth = 0;
let crumbPath = null;
let mobile = false;
let overlayHandle = null;
let tracing = false;
let launchOnce = false;

function trace(line) { if (tracing) console.error('confmgr-test: ' + line); }
function setStatus(text) {
  setText(statusLabel, text || '');
  visible(find('status_card'), !!text);
}
function parentPath(path) {
  if (!path || path === '/') return '/';
  const slash = path.lastIndexOf('/');
  return slash <= 0 ? '/' : path.slice(0, slash);
}
function safePath(value) {
  if (typeof value !== 'string' || value.length === 0 || value.length >= 256 || value.charAt(0) !== '/') return false;
  if (value === '/') return true;
  const parts = value.split('/');
  for (let i = 1; i < parts.length; i++) if (!parts[i] || parts[i] === '.' || parts[i] === '..') return false;
  return true;
}
function typeText(row) {
  if (row.branch) return T(row.unavailable ? 'Unavailable' : 'Folder');
  return T(row.secret ? 'Secret' : row.kindName);
}
function valueText(row) {
  if (row.branch) return String(row.children);
  return row.secret ? T('Masked') : row.preview;
}

function columns(width) {
  const wide = width >= 560;
  return [{ grow: 2 }, { width: 96 }, { grow: 3, hidden: !wide && !!search },
    { grow: 3, hidden: !search }];
}
function bindRows() {
  if (tree) {
    tree.setColumns(columns(listWidth));
    tree.setCount(rows.length);
    tree.refresh();
    return;
  }
  tree = ui.vlist(treeList, {
    count: rows.length, rowHeight: 56, template: 'config_row', header: 'tree_head',
    columns: columns(listWidth),
    key: function (index) { return rows[index].path; },
    bind: function (row, index) {
      const item = rows[index];
      ui.text(row.find('name'), item.name + (item.branch ? '/' : ''));
      ui.text(row.find('type'), typeText(item));
      ui.text(row.find('value'), valueText(item));
      ui.text(row.find('path'), item.path);
      return { selected: !!(selected && selected.path === item.path) };
    },
    activate: function (event) {
      const item = rows.find(function (row) { return row.path === event.key; });
      if (item) openRow(item);
    },
    resize: function (view) {
      listWidth = view.width;
      tree.setColumns(columns(listWidth));
    }
  });
}
function crumb(label, path) {
  const button = ui.create(crumbRow, 'm3_button');
  ui.text(button, label);
  ui.listen(button, 'clicked', 'on_crumb', path);
}
// One button for the root and for each folder down to the one shown.
function renderCrumbs() {
  visible(crumbRow, !search);
  if (crumbPath === currentPath) return;
  crumbPath = currentPath;
  ui.clear(crumbRow);
  crumb('/', '/');
  let path = '';
  currentPath.split('/').forEach(function (part) {
    if (!part) return;
    path += '/' + part;
    crumb(part, path);
  });
}
function showDetails() {
  setText(find('detail_path'), selected ? selected.path : T('Select an entry'));
  setText(find('detail_type'), selected ? typeText(selected) : '');
  let text = selected ? valueText(selected) : '';
  if (selected && !selected.branch && !selected.secret && !selected.unavailable) {
    try {
      text = callNative('cfg.get', selected.path) || T('(empty)');
    } catch (error) {
      text = errorText(error);
    }
  }
  setText(find('detail_value'), text);
}
function renderRows() {
  try {
    const result = callNative('cfg.rows', currentPath, search);
    currentPath = result.dir;
    rows = result.rows;
    setText(find('secret_lbl'), T('Secret list unavailable') + ': ' + result.secretError);
    visible(find('secret_card'), !!result.secretError);
  } catch (error) {
    rows = [];
    setStatus(T('Load failed') + ': ' + errorText(error));
  }
  if (selected) {
    const path = selected.path;
    const current = rows.find(function (row) { return row.path === path; });
    if (current) selected = current;
  }
  setText(emptyLabel, T(search ? 'No matching keys' : 'Empty folder'));
  visible(emptyLabel, rows.length === 0);
  bindRows();
  renderCrumbs();
  showDetails();
  visible(find('btn_back'), currentPath !== '/');
}
function browse(path) {
  currentPath = safePath(path) ? path : '/';
  selected = null;
  renderRows();
  if (rows.length) tree.scrollTo(0);
}
function setSearch(text) {
  search = text;
  if (getText(searchInput) !== text) setText(searchInput, text);
  setStatus('');
  renderRows();
  trace('search applied');
}
function inspect(row) {
  try {
    const text = callNative('cfg.get', row.path);
    setText(find('value_title'), row.name);
    setText(find('value_path'), row.path);
    setText(find('value_type'), typeText(row));
    setText(find('value_text'), text || T('(empty)'));
    nav.push('value_page');
    trace('row readonly');
  } catch (error) {
    setStatus(T('Load failed') + ': ' + errorText(error));
  }
}
function openRow(row) {
  selected = row;
  trace('row selected path=' + row.path);
  if (row.branch) {
    if (row.unavailable) {
      setStatus(T('This key is unavailable'));
      trace('row unavailable');
      return;
    }
    search = '';
    setText(searchInput, '');
    setStatus('');
    browse(row.path);
    trace('row expand path=' + row.path);
    return;
  }
  if (row.secret) {
    setStatus(T('Secrets are read-only'));
    trace('row secret readonly');
  } else if (row.unavailable) {
    setStatus(T('This key is unavailable'));
    trace('row unavailable');
  } else {
    setStatus('');
  }
  tree.refresh();
  showDetails();
  if (!row.secret && !row.unavailable) inspect(row);
}

function openSave() {
  try { callNative('cfg.discard'); } catch (error) { setStatus(errorText(error)); }
  const node = selected ? selected.path : '/';
  setText(saveNode, node);
  setText(saveFile, '');
  setText(saveStatus, '');
  nav.push('save_page');
  trace('dialog save path=' + node);
}
function openMenu() {
  if (overlayHandle) return;
  overlayHandle = ui.dialog({ title: T('More actions'), text: T('Secrets are masked and never exported.'),
    actions: [{ id: 'close', label: T('Close'), kind: 'cancel' },
      { id: 'save', label: T('Save file'), kind: 'primary' }] }, function (result) {
    overlayHandle = null;
    if (result.id === 'save') openSave();
  });
  trace('dialog menu');
}
function chooseFile() {
  try {
    callNative('cfg.choose', T('Save configuration'));
    trace('save chooser opened');
  } catch (error) {
    setText(saveStatus, T('Choose file failed') + ': ' + errorText(error));
  }
}
function fileChosen(value) {
  if (value.charAt(0) === '!') {
    setText(saveStatus, T('Choose file failed') + ': ' + value.slice(1));
    return;
  }
  setText(saveFile, value);
  setText(saveStatus, format(T("Save configuration to '%s'?"), value));
  trace('save file selected path=' + value);
}
function save() {
  const node = String(getText(saveNode));
  const file = String(getText(saveFile));
  try {
    callNative('cfg.save', node, file);
  } catch (error) {
    if (error.errno === ENOTRECOVERABLE) {
      setText(saveStatus, T('Configuration written, but persistence could not be confirmed'));
      trace('file save durability unconfirmed path=' + file);
    } else {
      setText(saveStatus, T('Save file failed') + ': ' + errorText(error));
    }
    return;
  }
  trace('file save saved path=' + file);
  nav.pop();
  setStatus(T('Configuration saved'));
}

function refresh() {
  try {
    callNative('cfg.refresh');
    setStatus('');
  } catch (error) {
    setStatus(T('Refresh failed') + ': ' + errorText(error));
  }
  renderRows();
}
function pump() {
  try {
    const state = callNative('cfg.sync');
    visible(find('live_lbl'), !state.live);
    if (state.error) setStatus(T('Refresh failed') + ': ' + state.error);
    if (state.changed) {
      renderRows();
      trace('live refresh');
    }
  } catch (error) {
    setStatus(T('Configuration service unavailable') + ': ' + errorText(error));
  }
}
function goBack() {
  if (search) {
    setSearch('');
    return true;
  }
  if (currentPath !== '/') {
    browse(parentPath(currentPath));
    return true;
  }
  return false;
}
function parseArgs(args) {
  if (!args) return;
  const list = Array.isArray(args) ? args : [args];
  for (let i = 0; i < list.length; i++) {
    if (typeof list[i] !== 'string' || list[i].length > 4096) continue;
    if (list[i].indexOf('--path=') === 0 && safePath(list[i].slice(7))) {
      currentPath = list[i].slice(7);
      selected = null;
      search = '';
      setText(searchInput, '');
    } else if (list[i] === '--once') {
      launchOnce = true;
    } else if (list[i] === '--trace') {
      tracing = true;
    }
  }
}

ui.on('on_crumb', function (event) { browse(event.user_data); });
ui.on('on_back', function () { browse(parentPath(currentPath)); });
ui.on('on_refresh', refresh);
ui.on('on_more', openMenu);
ui.on('on_search', function () { setSearch(String(getText(searchInput) || '').trim()); });
ui.on('on_cfg_fd', pump);
ui.on('on_cfg_choose', function (event) { fileChosen(String(event.user_data || '')); });
ui.on('on_choose', chooseFile);
ui.on('on_save', save);
ui.on('on_page_close', function () { nav.pop(); });
ui.shortcut('Ctrl+F', function () { ui.focus(searchInput); });
ui.shortcut('F5', refresh);
ui.shortcut('Escape', function () {
  if (!nav.pop() && !goBack()) ui.close();
});
ui.keys(treeList, function (event) {
  if (!event || event.value !== 1 || !tree) return;
  if (event.code === 'PageDown') tree.page(1);
  else if (event.code === 'PageUp') tree.page(-1);
});
ui.vlist(find('probe'), {
  count: 0,
  bind: function () { return {}; },
  resize: function (view) {
    mobile = view.width < MOBILE_WIDTH;
    visible(find('detail_card'), !mobile);
  }
});
app.on('back', goBack);
app.on('newargs', function (args) { parseArgs(args); renderRows(); });
parseArgs(app.args());
renderRows();
pump();
trace('ready');
if (launchOnce) ui.close();
