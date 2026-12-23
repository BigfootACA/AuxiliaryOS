// SPDX-License-Identifier: LGPL-3.0-or-later

const T = tr;
const native = (name, ...args) => sys.call(name, ...args);
const find = name => ui.find(name);
const value = handle => ui.text(handle);
const setValue = (handle, text) => ui.text(handle, text);

const MOUNT_APP = 'org.auxiliaryos.mount-manager';
const DOUBLE_CLICK_MS = 500;
const CRUMBS = 8;
const TILES = 8;
const SORTS = ['name', 'size', 'type', 'modified'];
const SORT_LABELS = { name: 'Name', size: 'Size', type: 'Type', modified: 'Modified' };

const pathRow = find('path_row');
const pathField = find('path_input');
const searchRow = find('search_row');
const queryField = find('search_input');
const status = find('status_lbl');
const head = find('head');
const sorts = find('sorts');
const emptyBox = find('empty_box');
const entriesHost = find('entries_list');
const actionsRow = find('actions_row');

let cwd = '/';
let rows = [];
let bookmarks = ['/'];
let selected = Object.create(null);
let list = null;
let sorting = { field: 'name', descending: false };
let showHidden = false;
let searching = false;
let grid = false;
let wide = false;
let columnCount = 3;
let lastClick = { path: '', time: 0 };
let cursorPath = '';
let crumbTargets = [];
let activeProgress = null;
let operationTotal = 0;
let operationActive = false;
let transferPaths = [];
let transferDestination = '';
let transferMove = false;
let backStack = [];
let forwardStack = [];
let chooserRows = [];
let chooserList = null;
let chooserPath = '/';
let chooserOpen = false;

function failText(error) {
  return error && (error.message || error.error) || String(error || T('Operation failed'));
}
function setStatus(text) { ui.text(status, text); }
function report(text, error) { setStatus(text + ': ' + failText(error)); }
function lastError() {
  try {
    const info = native('fm.last_error');
    return info.text ? info.path + ': ' + info.text : '';
  } catch (error) { return ''; }
}
function sizeText(size) {
  const n = Number(size || 0);
  if (n >= 1099511627776) return (n / 1099511627776).toFixed(1) + ' TB';
  if (n >= 1073741824) return (n / 1073741824).toFixed(1) + ' GB';
  if (n >= 1048576) return (n / 1048576).toFixed(1) + ' MB';
  if (n >= 1024) return (n / 1024).toFixed(1) + ' KB';
  return n + ' B';
}
function dateText(value) {
  try { return value ? new Date(Number(value) * 1000).toLocaleString() : ''; }
  catch (error) { return String(value || ''); }
}
function join(dir, name) {
  return dir === '/' ? '/' + name : dir.replace(/\/+$/, '') + '/' + name;
}
function parent(path) {
  const clean = path.replace(/\/+$/, '');
  const at = clean.lastIndexOf('/');
  return at <= 0 ? '/' : clean.slice(0, at);
}
function baseName(path) { return path.slice(path.lastIndexOf('/') + 1); }
function launchPath(value) {
  return typeof value === 'string' && value.length > 0 && value.length <= 4096 &&
    value.charAt(0) === '/' && value.indexOf('\0') < 0;
}
function details(item) {
  const text = [];
  if (item.type === 'file') text.push(sizeText(item.size));
  else text.push(T(item.type || 'unknown'));
  if (item.modified) text.push(dateText(item.modified));
  if (item.symlink && item.target) text.push('→ ' + item.target);
  return text.join('  ');
}
function icon(item) {
  if (item.icon) return item.icon;
  return item.type === 'directory' ? '\uf07b' :
    item.type === 'device' ? '\uf0a0' : '\uf15b';
}
function selectedPaths() {
  return rows.filter(item => selected[item.path]).map(item => item.path);
}
function rowPaths() { return rows.map(item => item.path); }
function applySelection(paths) {
  selected = Object.create(null);
  (paths || []).forEach(path => { selected[path] = true; });
}
function select(index, mode) {
  cursorPath = rows[index].path;
  applySelection(native('fm.selection_select', rowPaths(), index, mode));
  updateSelection();
}
function cursorIndex() { return rows.findIndex(item => item.path === cursorPath); }
function saveState() {
  try { sys.call('state.save', { cwd: cwd, bookmarks: bookmarks, grid: grid }); }
  catch (error) {}
}
function restoreState() {
  try {
    const state = sys.call('state.restore');
    if (state && state.cwd) cwd = state.cwd;
    if (state) grid = !!state.grid;
    if (state && Array.isArray(state.bookmarks) && state.bookmarks.length)
      bookmarks = state.bookmarks.slice();
  } catch (error) {}
}
function sortRows() {
  rows.sort((a, b) => {
    if (a.type === 'directory' && b.type !== 'directory') return -1;
    if (b.type === 'directory' && a.type !== 'directory') return 1;
    let result;
    if (sorting.field === 'size') result = Number(a.size || 0) - Number(b.size || 0);
    else if (sorting.field === 'modified')
      result = Number(a.modified || 0) - Number(b.modified || 0);
    else if (sorting.field === 'type')
      result = String(a.type).localeCompare(String(b.type));
    else result = String(a.name).localeCompare(String(b.name), undefined,
      { sensitivity: 'base', numeric: true });
    return sorting.descending ? -result : result;
  });
}
function updateSorts() {
  SORTS.forEach(field => {
    const arrow = sorting.field !== field ? '' : sorting.descending ? ' \uf078' : ' \uf077';
    const text = T(SORT_LABELS[field]) + arrow;
    ui.text(find('head_' + field + '_lbl'), text);
    ui.checked(find('sort_' + field + '_btn'), sorting.field === field);
  });
}

function columns() {
  if (grid) {
    const out = [];
    for (let at = 0; at < TILES; at++) out.push({ grow: 1, hidden: at >= columnCount });
    return out;
  }
  return [{ grow: 1 }, { width: 80, align: 'right', hidden: !wide },
    { width: 80, hidden: !wide }, { width: 150, hidden: !wide }];
}
function listCount() {
  return grid ? Math.ceil(rows.length / columnCount) : rows.length;
}
function bindEntry(row, index) {
  const item = rows[index];
  ui.text(row.find('name'), item ? icon(item) + '  ' + item.name : '');
  ui.text(row.find('detail'), item && !wide ? details(item) : '');
  ui.visible(row.find('detail'), !wide);
  ui.text(row.find('size'), item && item.type === 'file' ? sizeText(item.size) : '');
  ui.text(row.find('type'), item ? T(item.type || 'unknown') : '');
  ui.text(row.find('modified'), item ? dateText(item.modified) : '');
  return { selected: !!(item && selected[item.path]) };
}
function bindTiles(row, index) {
  for (let at = 0; at < TILES; at++) {
    const item = at < columnCount ? rows[index * columnCount + at] : undefined;
    ui.text(row.find('i' + at), item ? icon(item) : '');
    ui.text(row.find('n' + at), item ? item.name : '');
    ui.class(row.find('t' + at),
      item && selected[item.path] ? 'tile selected' : 'tile');
    ui.enabled(row.find('t' + at), !!item);
  }
}
function resized(view) {
  const nextWide = view.width >= 560;
  const nextCount = Math.max(2, Math.min(TILES, Math.floor(view.width / 110)));
  const changed = nextWide !== wide || (grid && nextCount !== columnCount);
  wide = nextWide;
  columnCount = nextCount;
  ui.visible(head, wide && !grid);
  ui.visible(sorts, !wide || grid);
  if (!changed || !list) return;
  list.setColumns(columns());
  if (!grid) list.setRowHeight(wide ? 40 : 56);
  list.setCount(listCount());
  list.refresh();
}
function installList() {
  ui.visible(head, wide && !grid);
  ui.visible(sorts, !wide || grid);
  const options = {
    count: listCount(), multiple: true, rowHeight: grid ? 96 : wide ? 40 : 56,
    template: grid ? 'tiles' : 'entry',
    columns: columns(), bind: grid ? bindTiles : bindEntry, resize: resized,
    /* The list marks a clicked row on its own; put ours back. */
    activate: () => list.refresh(),
  };
  if (!grid) options.header = 'head';
  list = ui.vlist(entriesHost, options);
  ui.a11y(entriesHost, { label: T('Directory contents'), role: 'list', state: 'enabled' });
}
function updateCrumbs() {
  const names = cwd.split('/').filter(name => name);
  crumbTargets = ['/'];
  names.forEach((name, at) => { crumbTargets.push('/' + names.slice(0, at + 1).join('/')); });
  /* Deep paths keep the root and the last ones. */
  if (crumbTargets.length > CRUMBS)
    crumbTargets = ['/'].concat(crumbTargets.slice(crumbTargets.length - CRUMBS + 1));
  for (let at = 0; at < CRUMBS; at++) {
    const button = find('crumb' + at);
    const target = crumbTargets[at];
    ui.visible(button, !!target);
    if (!target) continue;
    ui.text(button, target === '/' ? '/' : baseName(target));
    ui.enabled(button, target !== cwd);
  }
}
function updateActions() {
  const paths = selectedPaths();
  const one = paths.length === 1;
  let mountable = false;
  if (one) try { mountable = native('fm.mountable', paths[0]); } catch (error) {}
  ui.visible(actionsRow, paths.length > 0);
  ['open_btn', 'open_with_btn', 'rename_btn', 'properties_btn'].forEach(name => {
    ui.visible(find(name), one);
  });
  ui.visible(find('mount_btn'), mountable);
  ui.enabled(find('back_btn'), backStack.length > 0);
  ui.enabled(find('forward_btn'), forwardStack.length > 0);
  ui.enabled(find('up_btn'), cwd !== '/');
}
function updateStatus() {
  const count = selectedPaths().length;
  setStatus(count ? count + ' ' + T('selected') :
    (searching ? T('Search results') + ': ' : '') + rows.length + ' ' + T('items'));
}
function updateSelection() {
  if (list) list.refresh();
  updateActions();
  updateStatus();
}
function refreshList() {
  sortRows();
  applySelection(native('fm.selection_sync', rowPaths()));
  if (!list) installList();
  list.setCount(listCount());
  list.refresh();
  ui.visible(emptyBox, rows.length === 0);
  ui.visible(entriesHost, rows.length > 0);
  setValue(pathField, cwd);
  updateSorts();
  updateCrumbs();
  updateActions();
  updateStatus();
}
function loadDirectory(path) {
  let listed;
  try { listed = native('fm.list', path) || []; }
  catch (error) { report(T('Cannot read directory') + ' ' + path, error); return false; }
  if (path !== cwd || searching) {
    native('fm.selection_clear', rowPaths());
    cursorPath = '';
  }
  cwd = path;
  searching = false;
  rows = showHidden ? listed : listed.filter(item => item.name.charAt(0) !== '.');
  refreshList();
  saveState();
  return true;
}
function navigate(path) {
  const from = cwd;
  if (!loadDirectory(path) || path === from) return;
  backStack.push(from);
  forwardStack = [];
  updateActions();
}
function activate(item) {
  if (item.type === 'directory') { navigate(item.path); return; }
  try { native('fm.open', item.path); }
  catch (error) { report(item.path, error); }
}
/* As the C window: a tap opens or toggles, a click selects and a second one opens. */
function clickItem(index) {
  const item = rows[index];
  const press = native('fm.press');
  /* Enter on a focused row is the key handler's. */
  if (press.key) return;
  if (press.touch) {
    if (selectedPaths().length) select(index, 'toggle');
    else activate(item);
    return;
  }
  if (press.ctrl || press.shift) {
    select(index, press.ctrl ? 'toggle' : 'range');
    return;
  }
  const now = Date.now();
  if (lastClick.path === item.path && now - lastClick.time <= DOUBLE_CLICK_MS) {
    lastClick = { path: '', time: 0 };
    activate(item);
    return;
  }
  lastClick = { path: item.path, time: now };
  select(index, 'replace');
}
/* Held long enough, with any pointer: the release is no click. */
function holdItem(index) {
  lastClick = { path: '', time: 0 };
  select(index, 'toggle');
}
function tileIndex(event) { return event.row * columnCount + Number(event.user_data); }

function resultText(result, name) {
  return result && result.values && typeof result.values[name] === 'string' ?
    result.values[name] : result && typeof result.text === 'string' ? result.text : '';
}
function cancelled(result) {
  return !result || result.id === 'cancel' || result.response === 'cancel';
}
function askName(title, initial, done) {
  ui.dialog({ title: T(title), fields: [{
    name: 'name', label: T('Name'), value: initial || '',
    validate: text => !text || text === '.' || text === '..' || text.indexOf('/') >= 0 ?
      T('Enter one name without a slash') : '',
  }], actions: [{ id: 'confirm', label: T('Confirm'), kind: 'filled' },
    { id: 'cancel', label: T('Cancel'), kind: 'cancel' }] }, result => {
      if (!cancelled(result)) done(resultText(result, 'name'));
    });
}
function onNewFolder() {
  const directory = cwd;
  askName('New folder', '', name => {
    if (!name) return;
    const path = join(directory, name);
    let failure = null;
    try { native('fm.mkdir', path); } catch (error) { failure = error; }
    loadDirectory(cwd);
    if (failure) report(path, failure);
  });
}
function onRename() {
  const paths = selectedPaths();
  if (paths.length !== 1) { setStatus(T('Select one item')); return; }
  const path = paths[0];
  askName('Rename', baseName(path), name => {
    if (!name || name === baseName(path)) return;
    let failure = null;
    try { native('fm.rename', path, join(parent(path), name)); }
    catch (error) { failure = error; }
    loadDirectory(cwd);
    if (failure) report(path, failure);
  });
}
function closeProgress(done, total, message) {
  if (activeProgress) {
    try { activeProgress.update({ value: done, maximum: total, text: message }); } catch (error) {}
    try { activeProgress.close(); } catch (error) {}
  }
  activeProgress = null;
  operationActive = false;
  operationTotal = 0;
}
function runTransfer(paths, destination, move, policy) {
  if (operationActive) { setStatus(T('A transfer is already running')); return; }
  if (!paths.length || !destination) { setStatus(T('Select items and enter a destination')); return; }
  operationActive = true;
  operationTotal = paths.length;
  transferPaths = paths.slice();
  transferDestination = destination;
  transferMove = !!move;
  try {
    activeProgress = ui.progress({
      title: T(move ? 'Move' : 'Copy'), value: 0, maximum: paths.length,
      cancellable: true,
    }, result => {
      if (result && result.response === 'cancel') {
        try { native('fm.cancel'); } catch (error) {}
      }
    });
  } catch (error) { activeProgress = null; }
  try {
    if (policy) native('fm.transfer_resolve', paths, destination, move, policy);
    else native('fm.transfer', paths, destination, move);
  } catch (error) {
    closeProgress(0, paths.length, failText(error));
    report(destination, error);
  }
}
function transferDone(event) {
  const parts = String(event && event.result || '').trim().split(/\s+/);
  const result = {
    completed: Number(parts[0] || 0), failed: Number(parts[1] || 0),
    cancelled: Number(parts[2] || 0), conflicts: Number(parts[3] || 0),
  };
  const total = operationTotal || result.completed + result.failed + result.cancelled || 1;
  try { native('fm.progress_close'); } catch (error) {}
  if (event && Number(event.error || 0)) {
    let text = lastError();
    if (!text) try { text = native('fm.error_text', Number(event.error)); } catch (error) {}
    closeProgress(0, total, T('Operation failed'));
    loadDirectory(cwd);
    setStatus(T('Operation failed') + ': ' + text);
    transferPaths = [];
    return;
  }
  if (result.conflicts) {
    closeProgress(0, total, T('File exists'));
    showConflicts(transferPaths, transferDestination, transferMove);
    return;
  }
  closeProgress(result.completed, total, result.completed + '/' + total + ' ' + T('items'));
  let summary = T('Transfer complete') + ': ' + result.completed +
    (result.cancelled ? ', ' + T('Cancelled') : '');
  if (result.failed)
    summary += ', ' + result.failed + ' ' + T('failed') + ' (' + lastError() + ')';
  transferPaths = [];
  transferDestination = '';
  loadDirectory(cwd);
  setStatus(summary);
}
function transferProgress() {
  try {
    const update = native('fm.progress_read');
    if (activeProgress && activeProgress.update)
      activeProgress.update({ value: Number(update.done || 0),
        maximum: Number(update.total || 1),
        text: update.done + '/' + update.total + ' ' + T('items') });
  } catch (error) {}
}
function showConflicts(paths, destination, move) {
  try {
    ui.sheet({ title: T('File exists'), items: [
      { id: 'rename', label: T('Keep both'), enabled: true },
      { id: 'skip', label: T('Skip'), enabled: true },
      { id: 'cancel', label: T('Cancel'), enabled: true },
    ] }, result => {
      if (result && result.id && result.id !== 'cancel')
        runTransfer(paths, destination, move, result.id);
      else { transferPaths = []; transferDestination = ''; }
    });
  } catch (error) { setStatus(failText(error)); }
}
function isDirectory(path) {
  if (!launchPath(path)) return false;
  try {
    const type = native('fm.stat', path).type;
    return type === 'directory' || type === 'symlink';
  } catch (error) { return false; }
}
function askDestination(move) {
  const paths = selectedPaths();
  if (!paths.length) { setStatus(T('Select items')); return; }
  ui.dialog({ title: T(move ? 'Move' : 'Copy'), fields: [{
    name: 'destination', label: T('Destination'), value: cwd,
    validate: text => isDirectory(text) ? '' : T('Enter an existing folder'),
  }], actions: [{ id: 'confirm', label: T('Confirm'), kind: 'filled' },
    { id: 'browse', label: T('Browse'), kind: 'secondary' },
    { id: 'cancel', label: T('Cancel'), kind: 'cancel' }] }, result => {
      if (cancelled(result)) return;
      const destination = resultText(result, 'destination');
      if (result.id === 'browse') openChooser(paths, move, destination);
      else runTransfer(paths, destination, move);
    });
}
function setClipboard(move) {
  const paths = selectedPaths();
  if (!paths.length) { setStatus(T('Select items')); return; }
  try {
    native('fm.clipboard_set', paths, move);
    setStatus(T(move ? 'Move' : 'Copy') + ' ' + paths.length + ' ' + T('selected'));
  } catch (error) { setStatus(failText(error)); }
}
function onPaste() {
  try {
    const clip = native('fm.clipboard_get');
    runTransfer(clip.paths || [], cwd, !!clip.move);
  } catch (error) { setStatus(failText(error)); }
}
function onDelete() {
  const paths = selectedPaths();
  if (!paths.length) { setStatus(T('Select items')); return; }
  const names = paths.slice(0, 4).map(baseName).join('\n') +
    (paths.length > 4 ? '\n…' : '');
  ui.dialog({ title: T('Delete'), text: T('Delete selected items permanently?') +
      '\n' + paths.length + ' ' + T('items') + '\n' + names,
    actions: [{ id: 'delete', label: T('Delete'), kind: 'danger' },
      { id: 'cancel', label: T('Cancel'), kind: 'cancel' }] }, result => {
        if (cancelled(result)) return;
        let message = '';
        try {
          const outcome = native('fm.remove_many', paths);
          message = outcome.failed ?
            T('Some items could not be deleted') + ': ' + lastError() : T('Deleted');
        } catch (error) { message = failText(error); }
        loadDirectory(cwd);
        setStatus(message);
      });
}
function onOpen() {
  const paths = selectedPaths();
  if (paths.length !== 1) { setStatus(T('Select one item')); return; }
  const item = rows.find(entry => entry.path === paths[0]);
  if (item) activate(item);
}
function onOpenWith() {
  const paths = selectedPaths();
  if (paths.length !== 1) { setStatus(T('Select one item')); return; }
  try { native('fm.open_choose', paths[0]); }
  catch (error) { report(paths[0], error); }
}
function onProperties() {
  const paths = selectedPaths();
  if (paths.length !== 1) { setStatus(T('Select one item')); return; }
  let info;
  try { info = native('fm.stat', paths[0]); }
  catch (error) { report(paths[0], error); return; }
  ui.dialog({ title: T('Properties'), text: info.path + '\n' + T('Type') + ': ' + T(info.type) +
      '\n' + T('Size') + ': ' + sizeText(info.size) +
      '\n' + T('Modified') + ': ' + dateText(info.modified) +
      '\n' + T('Mode') + ': ' + info.mode + '\n' + T('Inode') + ': ' + info.inode +
      (info.target ? '\n→ ' + info.target : ''),
    actions: [{ id: 'close', label: T('Close'), kind: 'filled' }] }, () => {});
}
function launchMount(args) {
  try { app.launch(MOUNT_APP, args); setStatus(T('Mount manager opened')); }
  catch (error) { report(T('Cannot open the mount manager'), error); }
}
function onMount() {
  const paths = selectedPaths();
  if (paths.length !== 1) { setStatus(T('Select one item')); return; }
  launchMount(['--mount', paths[0]]);
}
function showRow(row, field, shown) {
  ui.visible(row, shown);
  if (shown) try { ui.focus(field); } catch (error) {}
}
function onLocation() {
  setValue(pathField, cwd);
  showRow(pathRow, pathField, !ui.visible(pathRow));
}
function onOpenLocation() {
  navigate(value(pathField) || '/');
  if (cwd === (value(pathField) || '/')) ui.visible(pathRow, false);
}
function onShowSearch() { showRow(searchRow, queryField, !ui.visible(searchRow)); }
function onSearch() {
  const query = value(queryField) || '';
  if (!query) { loadDirectory(cwd); return; }
  try {
    const found = native('fm.search', cwd, query) || [];
    native('fm.selection_clear', rowPaths());
    rows = found;
    searching = true;
    refreshList();
  } catch (error) { report(cwd, error); }
}
function onClearSearch() {
  setValue(queryField, '');
  ui.visible(searchRow, false);
  loadDirectory(cwd);
}
function onHidden() { showHidden = !showHidden; loadDirectory(cwd); }
function onView() {
  grid = !grid;
  installList();
  refreshList();
  saveState();
}
function sortBy(field) {
  if (sorting.field === field) sorting.descending = !sorting.descending;
  else { sorting.field = field; sorting.descending = false; }
  refreshList();
}
function onBack() {
  const from = cwd;
  if (!backStack.length || !loadDirectory(backStack[backStack.length - 1])) return;
  backStack.pop();
  forwardStack.push(from);
  updateActions();
}
function onForward() {
  const from = cwd;
  if (!forwardStack.length || !loadDirectory(forwardStack[forwardStack.length - 1])) return;
  forwardStack.pop();
  backStack.push(from);
  updateActions();
}
function onUp() { if (cwd !== '/') navigate(parent(cwd)); }
function onRefresh() { searching ? onSearch() : loadDirectory(cwd); }
function showBookmarks() {
  ui.sheet({ title: T('Bookmarks'),
    items: bookmarks.map((path, at) => ({ id: String(at), label: path, enabled: true })) },
  result => {
    const path = result && bookmarks[Number(result.id)];
    if (result && result.id && path) navigate(path);
  });
}
function onMore() {
  try {
    ui.menu([
      { id: 'all', label: T('Select all'), enabled: rows.length > 0 },
      { id: 'none', label: T('Clear selection'), enabled: true },
      { id: 'paste', label: T('Paste'), enabled: true },
      { id: 'clear_clip', label: T('Clear clipboard'), enabled: true },
      { id: 'hidden', label: T('Hidden files'), enabled: true },
      { id: 'bookmarks', label: T('Bookmarks'), enabled: true },
      { id: 'bookmark', label: T('Add bookmark'), enabled: true },
      { id: 'ramdisk', label: T('RAM disk'), enabled: true },
    ], result => {
      if (!result) return;
      if (result.id === 'all') selectAll();
      if (result.id === 'none') clearSelection();
      if (result.id === 'paste') onPaste();
      if (result.id === 'clear_clip') try { native('fm.clipboard_clear'); } catch (error) {}
      if (result.id === 'hidden') onHidden();
      if (result.id === 'bookmarks') showBookmarks();
      if (result.id === 'bookmark' && bookmarks.indexOf(cwd) < 0) {
        bookmarks.push(cwd);
        saveState();
      }
      if (result.id === 'ramdisk') launchMount(['--ramdisk']);
    });
  } catch (error) { setStatus(failText(error)); }
}
function selectAll() {
  applySelection(native('fm.selection_all', rowPaths()));
  updateSelection();
}
function clearSelection() {
  applySelection(native('fm.selection_clear', rowPaths()));
  updateSelection();
}
function moveCursor(delta, range) {
  if (!rows.length) return;
  const at = cursorIndex();
  const index = Math.max(0, Math.min(rows.length - 1,
    at < 0 ? (delta < 0 ? rows.length - 1 : 0) : at + delta));
  select(index, range ? 'range' : 'replace');
  if (list) list.scrollTo(grid ? Math.floor(index / columnCount) : index, true);
}
function pageStep() {
  const shown = list ? Math.max(1, list.metrics().rows) : 1;
  return grid ? shown * columnCount : shown;
}
const MOVES = {
  Up: () => grid ? -columnCount : -1,
  Down: () => grid ? columnCount : 1,
  Home: () => -rows.length,
  End: () => rows.length,
  PageUp: () => -pageStep(),
  PageDown: () => pageStep(),
};
const SHORTCUTS = {
  'Ctrl+A': selectAll,
  'Ctrl+C': () => setClipboard(false),
  'Ctrl+X': () => setClipboard(true),
  'Ctrl+V': onPaste,
  'Ctrl+H': onHidden,
  'Ctrl+L': () => { setValue(pathField, cwd); showRow(pathRow, pathField, true); },
  'Ctrl+Shift+N': onNewFolder,
  'Alt+Left': onBack,
  'Alt+Right': onForward,
  'Alt+Up': onUp,
  'Left': () => { if (grid) moveCursor(-1, false); },
  'Right': () => { if (grid) moveCursor(1, false); },
  'Shift+Left': () => { if (grid) moveCursor(-1, true); },
  'Shift+Right': () => { if (grid) moveCursor(1, true); },
  'Backspace': onBack,
  'Delete': onDelete,
  'F2': onRename,
  'F5': onRefresh,
  'Escape': () => {
    ui.visible(pathRow, false);
    ui.visible(searchRow, false);
    clearSelection();
  },
};
function onEnter(event) {
  if (!event || event.value !== 1 || event.code !== 'Enter' || chooserOpen) return;
  const item = rows[cursorIndex()];
  if (item) activate(item);
}

function loadChooser() {
  ui.text(find('chooser_path_lbl'), chooserPath);
  try {
    chooserRows = (native('fm.list', chooserPath) || []).filter(item =>
      item.type === 'directory');
  } catch (error) { chooserRows = []; report(chooserPath, error); }
  chooserList.setCount(chooserRows.length);
  chooserList.refresh();
}
function openChooser(paths, move, start) {
  transferPaths = paths;
  transferMove = move;
  chooserPath = isDirectory(start) ? start : cwd;
  chooserOpen = true;
  try {
    nav.push('chooser', {});
    chooserList = ui.vlist(find('chooser_list'), {
      count: 0,
      rowHeight: 56,
      bind: row => chooserRows[row.index] ?
        { label: chooserRows[row.index].name, icon: 'folder', enabled: true } :
        { label: '', enabled: false },
      activate: row => {
        if (!chooserRows[row.index]) return;
        chooserPath = chooserRows[row.index].path;
        loadChooser();
      },
    });
    loadChooser();
  } catch (error) { chooserOpen = false; setStatus(failText(error)); }
}
function onChooserUp() {
  const next = parent(chooserPath);
  if (next !== chooserPath) { chooserPath = next; loadChooser(); }
}
function onChooserChoose() {
  chooserOpen = false;
  nav.pop();
  runTransfer(transferPaths, chooserPath, transferMove);
}
function onChooserCancel() {
  chooserOpen = false;
  nav.pop();
}

ui.on('on_back', onBack);
ui.on('on_forward', onForward);
ui.on('on_up', onUp);
ui.on('on_location', onLocation);
ui.on('on_open_location', onOpenLocation);
ui.on('on_refresh', onRefresh);
ui.on('on_view', onView);
ui.on('on_show_search', onShowSearch);
ui.on('on_search', onSearch);
ui.on('on_clear_search', onClearSearch);
ui.on('on_sort', event => sortBy(event.user_data));
ui.on('on_crumb', event => {
  const target = crumbTargets[Number(event.user_data)];
  if (target) navigate(target);
});
ui.on('on_row', event => { if (rows[event.row]) clickItem(event.row); });
ui.on('on_row_long', event => { if (rows[event.row]) holdItem(event.row); });
ui.on('on_tile', event => { if (rows[tileIndex(event)]) clickItem(tileIndex(event)); });
ui.on('on_tile_long', event => { if (rows[tileIndex(event)]) holdItem(tileIndex(event)); });
ui.on('on_more', onMore);
ui.on('on_new_folder', onNewFolder);
ui.on('on_rename', onRename);
ui.on('on_copy', () => askDestination(false));
ui.on('on_move', () => askDestination(true));
ui.on('on_delete', onDelete);
ui.on('on_open', onOpen);
ui.on('on_open_with', onOpenWith);
ui.on('on_properties', onProperties);
ui.on('on_mount', onMount);
ui.on('on_chooser_up', onChooserUp);
ui.on('on_chooser_choose', onChooserChoose);
ui.on('on_chooser_cancel', onChooserCancel);
ui.on('fm.transfer_done', transferDone);
ui.on('fm.transfer_progress', transferProgress);
ui.keys(entriesHost, onEnter);
Object.keys(SHORTCUTS).forEach(key => {
  ui.shortcut(key, () => { if (!chooserOpen) SHORTCUTS[key](); });
});
Object.keys(MOVES).forEach(key => {
  ui.shortcut(key, () => { if (!chooserOpen) moveCursor(MOVES[key](), false); });
  ui.shortcut('Shift+' + key, () => { if (!chooserOpen) moveCursor(MOVES[key](), true); });
});
nav.on('resume', () => { chooserOpen = false; refreshList(); });
app.on('visible', () => { if (!searching) loadDirectory(cwd); });
app.on('hidden', saveState);
app.on('newargs', args => {
  if (args && launchPath(args[0])) navigate(args[0]);
});
app.on('close', () => {
  if (operationActive) setStatus(T('A transfer is already running'));
  return !operationActive;
});
restoreState();
const args = app.args();
if (args && args.length && launchPath(args[0])) cwd = args[0];
if (!loadDirectory(cwd) && cwd !== '/') loadDirectory('/');
