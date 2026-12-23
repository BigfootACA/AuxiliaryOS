// SPDX-License-Identifier: LGPL-3.0-or-later
// Config Manager — XML + JS over the shared read-only configuration model.

const T = tr;
function find(name) { return ui.find(name); }
function setText(handle, value) { if (handle) ui.text(handle, String(value == null ? '' : value)); }
function getText(handle) { return handle ? ui.text(handle) : ''; }
function visible(handle, value) { if (handle) ui.visible(handle, !!value); }
function enabled(handle, value) { if (handle) ui.enabled(handle, !!value); }
function snackbar(text, timeout) { return ui.snackbar(T(text), timeout); }
function callNative(name) { return sys.call.apply(sys, [name].concat(Array.prototype.slice.call(arguments, 1))); }
function errorText(error) {
  if (!error) return T('Unknown error');
  const number = error.errno || error.code;
  const message = error.message || String(error);
  return number ? message + ' (' + number + ')' : message;
}
function dialog(options, callback) {
  if (overlayHandle) return null;
  overlayHandle = ui.dialog(options, function (result) {
    overlayHandle = null;
    callback(result);
  });
  return overlayHandle;
}
function action(result) { return result && result.id; }
function values(result) { return result && result.values ? result.values : {}; }

const root = find('root');
const pathLabel = find('path_lbl');
const searchInput = find('search_input');
const treeList = find('tree_list');
const emptyLabel = find('empty_lbl');
const errorCard = find('error_card');
const errorLabel = find('error_lbl');
const secretCard = find('secret_card');
const secretLabel = find('secret_lbl');
const liveLabel = find('live_lbl');
const statusLabel = find('status_lbl');
const keyLabel = find('key_lbl');
const typeLabel = find('type_lbl');
const valueLabel = find('value_lbl');
const crumbRoot = find('crumb_root');
const crumbParent = find('crumb_parent');
const crumbCurrent = find('crumb_current');
const treeCard = find('tree_card');
const detailCard = find('detail_card');
const keyInput = find('key_input');
const typeInput = find('type_input');
const valueInput = find('val_input');

ui.a11y(treeList, { label: T('Configuration entries'), role: 'list' });
ui.a11y(searchInput, { label: T('Search') });

let namespace = 'system';
let currentPath = '/';
let rows = [];
let selected = null;
let treeState = null;
let appVisible = true;
let overlayHandle = null;
let hiddenDraft = null;
let searchMode = false;
let liveUpdates = true;
let launchOnce = false;
let launchDisplay = 0;

function parentPath(path) {
  if (!path || path === '/') return '/';
  const slash = path.lastIndexOf('/');
  return slash <= 0 ? '/' : path.slice(0, slash);
}
function indent(path) { return !path || path === '/' ? 0 : path.split('/').length - 2; }
function safePath(value) {
  if (typeof value !== 'string' || value.length === 0 || value.length >= 256 || value.charAt(0) !== '/') return false;
  if (value === '/') return true;
  const parts = value.split('/');
  for (let i = 1; i < parts.length; i++) if (!parts[i] || parts[i] === '.' || parts[i] === '..') return false;
  return true;
}
function rowIcon(row) {
  if (row.branch) return 'folder';
  if (row.secret) return 'settings';
  if (row.unavailable) return 'warning';
  if (row.kindName === 'bool') return 'ok';
  return 'file';
}
function rowData(row) {
  const detail = row.branch ? T('Folder') + ' · ' + String(row.children || 0) :
    (row.secret ? T('Protected key') : row.unavailable ? T('(unavailable)') :
      (row.kindName || '') + (row.preview ? ' · ' + row.preview : ''));
  return { label: row.name + (row.branch ? '/' : ''), detail: detail,
    icon: rowIcon(row), enabled: true,
    selected: !!(selected && selected.path === row.path), indent: indent(row.path) };
}
function showError(text) {
  setText(errorLabel, text || '');
  visible(errorCard, !!text);
}
function showSecret(text) {
  setText(secretLabel, text || '');
  visible(secretCard, !!text);
}
function showEmpty(text, state) {
  setText(emptyLabel, text || T('No entries'));
  visible(emptyLabel, !!state);
}
function configColumns(width) {
  const wide = width >= 620;
  return [{ grow: 2 }, { width: 92 }, { grow: 2 }, { width: wide ? 240 : 128 }];
}
function bindConfigRows(nextRows, existing) {
  let state = existing;
  if (!state) {
    state = { rows: nextRows, font: 14, selectedKey: null };
    state.list = ui.vlist(treeList, {
      count: nextRows.length, rowHeight: 56, template: 'config_row', header: 'tree_head',
      columns: configColumns(0),
      key: function (index) { return state.rows[index] ? state.rows[index].path : ''; },
      bind: function (row, index) {
        const item = state.rows[index];
        ui.text(row.find('name'), item ? item.name + (item.branch ? '/' : '') : '');
        ui.text(row.find('type'), item ? (item.branch ? T('Folder') : item.kindName || '') : '');
        ui.text(row.find('value'), item ? (item.secret ? T('Protected key') :
          item.unavailable ? T('(unavailable)') : item.preview || '') : '');
        ui.text(row.find('path'), item ? item.path : '');
        return { selected: !!(selected && item && selected.path === item.path),
          enabled: true };
      },
      activate: function (event) {
        const item = state.rows.find(function (candidate) { return candidate.path === event.key; });
        if (!item) return;
        if (item.branch) browse(item.path); else selectRow(item);
      },
      select: function (event) { state.selectedKey = event.key; },
      resize: function (view) { state.list.setColumns(configColumns(view.width)); },
      scroll: function () {}
    });
  } else {
    state.rows = nextRows;
    state.list.setCount(nextRows.length);
    state.list.refresh();
  }
  return state;
}
function renderCrumbs() {
  setText(crumbRoot, namespace + ':/');
  setText(crumbParent, currentPath === '/' ? '' : parentPath(currentPath));
  setText(crumbCurrent, currentPath === '/' ? '' : currentPath);
  visible(crumbParent, currentPath !== '/');
  visible(crumbCurrent, currentPath !== '/');
}
function renderRows() {
  const query = String(getText(searchInput) || '').trim();
  searchMode = !!query;
  try {
    rows = query ? callNative('cfg.rows', namespace, query) : callNative('cfg.list', namespace, currentPath);
  } catch (error) {
    rows = [];
    showEmpty(T('No entries'), true);
    showError(T('Cannot list configuration') + ': ' + errorText(error));
    return;
  }
  rows.sort(function (a, b) {
    if (!searchMode && a.branch !== b.branch) return a.branch ? -1 : 1;
    return String(a.path).localeCompare(String(b.path));
  });
  showError('');
  showEmpty(searchMode ? T('No matching keys') : T('Empty folder'), rows.length === 0);
  treeState = bindConfigRows(rows, treeState);
  setText(pathLabel, namespace + ' : ' + currentPath + ' (' + rows.length + ')');
  renderCrumbs();
}
function valueDialog(row, text, kind) {
  dialog({ title: row.name, text: row.path + '\n' + (kind || row.kindName || ''),
    fields: [{ name: 'value', label: T('Value'), value: text || T('(empty)'), multiline: true }],
    actions: [{ id: 'close', label: T('Close'), kind: 'cancel' }] }, function () {});
}
function selectRow(row) {
  selected = { path: row.path, name: row.name, kindName: row.kindName, branch: row.branch,
    secret: row.secret, unavailable: row.unavailable, editable: row.editable };
  setText(keyLabel, row.path);
  setText(typeLabel, row.kindName || '');
  setText(valueLabel, row.preview || '');
  setText(keyInput, row.path);
  setText(typeInput, row.kindName || '');
  setText(valueInput, row.preview || '');
  enabled(valueInput, false);
  if (row.secret) {
    setText(statusLabel, T('Protected key') + ': ' + row.path);
    return;
  }
  if (row.unavailable) {
    setText(statusLabel, T('This key is unavailable') + ': ' + row.path);
    dialog({ title: T('Unavailable'), text: row.path + '\n' + T('This key is unavailable'),
      actions: [{ id: 'retry', label: T('Retry'), kind: 'primary' },
        { id: 'close', label: T('Close'), kind: 'cancel' }] }, function (result) {
      if (action(result) === 'retry') reload();
    });
    return;
  }
  setText(statusLabel, row.path + ' [' + (row.kindName || '') + ']');
  if (!row.branch) {
    try {
      const value = callNative('cfg.get', namespace, row.path);
      const text = value && value.text !== undefined ? String(value.text) : '';
      setText(typeLabel, value.kind || row.kindName || '');
      setText(valueLabel, text);
      setText(typeInput, value.kind || row.kindName || '');
      setText(valueInput, text);
      valueDialog(row, text, value.kind);
    } catch (error) {
      showError(T('Cannot read value') + ': ' + errorText(error));
    }
  }
  if (treeState && treeState.list) {
    const index = rows.indexOf(row);
    if (index >= 0) treeState.list.updateRow(index);
  }
}
function browse(path) {
  setText(searchInput, '');
  currentPath = safePath(path) ? path : '/';
  selected = null;
  setText(statusLabel, T('Select an entry'));
  setText(keyLabel, currentPath);
  setText(typeLabel, 'directory');
  setText(valueLabel, '');
  setText(keyInput, currentPath);
  setText(typeInput, 'directory');
  setText(valueInput, '');
  renderRows();
}
function reload() {
  try { callNative('cfg.status'); } catch (error) { showError(T('Configuration service unavailable') + ': ' + errorText(error)); }
  renderRows();
  try {
    const state = callNative('cfg.status');
    liveUpdates = state.liveUpdates !== false;
    setText(liveLabel, liveUpdates ? T('Live updates') : T('Live updates unavailable'));
    visible(liveLabel, true);
    if (state.secretError) showSecret(T('Secret list unavailable') + ': ' + state.secretError);
    else showSecret('');
  } catch (error) { showError(T('Configuration service unavailable') + ': ' + errorText(error)); }
}
function fileAction() {
  const selectedPath = treeState && treeState.selectedKey ? treeState.selectedKey :
    (selected && selected.path);
  const currentSelected = selectedPath && rows.find(function (row) {
    return row.path === selectedPath;
  });
  if (selectedPath && !currentSelected) {
    showError(T('Selected entry is no longer available'));
    return;
  }
  const defaultPath = currentSelected && !currentSelected.branch ? currentSelected.path : currentPath;
  dialog({ title: T('Save configuration file'),
    text: T("Choose a destination for '%s'.").replace('%s', defaultPath),
    fields: [{ name: 'path', label: T('Node path'), value: defaultPath,
      validate: function (value) { return safePath(value) ? '' : T('Invalid node path'); } }],
    actions: [{ id: 'cancel', label: T('Cancel'), kind: 'cancel' },
      { id: 'choose', label: T('Choose file'), kind: 'primary' }] }, function (result) {
    if (action(result) !== 'choose') return;
    const v = values(result);
    try {
      callNative('cfg.choose', String(v.path || defaultPath));
      setText(statusLabel, T('Choose a destination file'));
    } catch (error) {
      showError(T('File chooser failed') + ': ' + errorText(error));
    }
  });
}
function pollConfig() {
  try {
    const state = callNative('cfg.poll');
    setLive(state.liveUpdates !== false);
    if (state.changed && !overlayHandle) reload();
  } catch (error) { showError(T('Live updates unavailable') + ': ' + errorText(error)); }
}
function parseArgs(args) {
  if (!args) return;
  const list = Array.isArray(args) ? args : [args];
  for (let i = 0; i < list.length; i++) {
    if (typeof list[i] !== 'string' || list[i].length > 4096) continue;
    if (list[i].indexOf('--path=') === 0 && safePath(list[i].slice(7))) currentPath = list[i].slice(7);
    else if (list[i] === '--once') launchOnce = true;
    else if (list[i].indexOf('--display=') === 0 && /^[0-9]{1,3}$/.test(list[i].slice(10)))
      launchDisplay = Number(list[i].slice(10));
  }
}

ui.on('on_root', function () { browse('/'); });
ui.on('on_parent', function () { browse(parentPath(currentPath)); });
ui.on('on_current', function () { browse(currentPath); });
ui.on('on_refresh', function () {
  try { callNative('cfg.refresh'); reload(); snackbar('Configuration refreshed', 1400); }
  catch (error) { showError(T('Refresh failed') + ': ' + errorText(error)); }
});
ui.on('on_file', fileAction);
ui.on('on_search', renderRows);
ui.on('on_cfg_fd', pollConfig);
ui.on('on_cfg_choose', function (event) {
  const text = event && event.user_data ? event.user_data : '';
  if (text === 'ok') {
    snackbar('Configuration saved', 1600);
    reload();
  } else {
    showError(T('Save file failed') + ': ' + (text || T('Unknown error')));
  }
});
ui.shortcut('Ctrl+F', function () { ui.focus(searchInput); });
ui.shortcut('F5', function () { callNative('cfg.refresh'); reload(); });
ui.shortcut('F12', fileAction);
ui.shortcut('Escape', function () {
  if (overlayHandle && overlayHandle.close) { overlayHandle.close(); overlayHandle = null; return; }
  if (getText(searchInput)) { setText(searchInput, ''); renderRows(); return; }
  browse(parentPath(currentPath));
});
ui.keys(searchInput, function (event) {
  if (event && event.value === 1 && event.code === 'Enter') renderRows();
});
ui.keys(treeList, function (event) {
  if (!event || event.value !== 1 || !treeState || !treeState.list) return;
  if (event.code === 'PageDown') treeState.list.page(1);
  else if (event.code === 'PageUp') treeState.list.page(-1);
});
ui.on('tree_list', 'pinch', function (event) {
  if (!treeState || !treeState.list || !event) return;
  const levels = [12, 14, 16, 18, 20];
  const current = levels.indexOf(treeState.font);
  const next = Math.max(0, Math.min(levels.length - 1,
    (current < 0 ? 1 : current) + (event.scale > 1.05 ? 1 : event.scale < 0.95 ? -1 : 0)));
  treeState.font = levels[next];
  treeState.list.setFontSize(treeState.font);
});
app.on('hidden', function () {
  appVisible = false;
  hiddenDraft = { path: currentPath, search: getText(searchInput), key: getText(keyInput), value: getText(valueInput) };
});
app.on('close', function () { appVisible = false; return true; });
app.on('back', function () {
  if (overlayHandle && overlayHandle.close) { overlayHandle.close(); overlayHandle = null; return true; }
  if (getText(searchInput)) { setText(searchInput, ''); renderRows(); return true; }
  if (currentPath !== '/') { browse(parentPath(currentPath)); return true; }
  return false;
});
app.on('visible', function () {
  appVisible = true;
  if (hiddenDraft) {
    currentPath = hiddenDraft.path || '/';
    setText(searchInput, hiddenDraft.search || '');
    setText(keyInput, hiddenDraft.key || currentPath);
    setText(valueInput, hiddenDraft.value || '');
    hiddenDraft = null;
  }
  reload();
});
app.on('newargs', function (args) { parseArgs(args); reload(); });
parseArgs(app.args());
reload();
if (launchOnce) ui.close();
