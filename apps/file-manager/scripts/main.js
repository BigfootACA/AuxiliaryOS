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
/* The listing itself is native; rows are asked for as they are drawn. */
let total = 0;
let bookmarks = ['/'];
let list = null;
let sorting = { field: 'name', descending: false };
let showHidden = false;
let searching = false;
/* More of the listing is still being read or sorted. */
let loading = false;
/* A message that outlives the reload it came with. */
let notice = '';
let grid = false;
let wide = false;
let columnCount = 3;
let lastClick = { path: '', time: 0 };
let crumbTargets = [];
let activeProgress = null;
let operationTotal = 0;
let operationActive = false;
let transferPaths = [];
let transferDestination = '';
let transferMove = false;
let backStack = [];
let forwardStack = [];
let chooserCount = 0;
let chooserList = null;
/* The folder the chooser shows, which is what Choose takes. */
let chooserPath = '/';
let chooserOpen = false;
let chooserShown = false;
/* The folder the chooser is still opening, or null. */
let chooserOpening = null;

function failText(error) {
  return error && (error.message || error.error) || String(error || T('Operation failed'));
}
function setStatus(text) { ui.text(status, text); }
function keepStatus(text) { notice = text; setStatus(text); }
function report(text, error) { keepStatus(text + ': ' + failText(error)); }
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
function itemAt(index) {
  return index >= 0 && index < total ? native('fm.item', 0, index) : null;
}
function selectedPaths() { return native('fm.selected') || []; }
function selectedCount() { return native('fm.selected_count'); }
function select(index, mode) {
  if (!settled()) return;
  native('fm.select', index, mode);
  notice = '';
  updateSelection();
}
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
  return grid ? Math.ceil(total / columnCount) : total;
}
function bindEntry(row, index) {
  const item = itemAt(index);
  ui.text(row.find('name'), item ? icon(item) + '  ' + item.name : '');
  ui.text(row.find('detail'), item && !wide ? details(item) : '');
  ui.visible(row.find('detail'), !wide);
  ui.text(row.find('size'), item && item.type === 'file' ? sizeText(item.size) : '');
  ui.text(row.find('type'), item ? T(item.type || 'unknown') : '');
  ui.text(row.find('modified'), item ? dateText(item.modified) : '');
  return { selected: !!(item && item.selected) };
}
function bindTiles(row, index) {
  for (let at = 0; at < TILES; at++) {
    const item = at < columnCount ? itemAt(index * columnCount + at) : null;
    ui.text(row.find('i' + at), item ? icon(item) : '');
    ui.text(row.find('n' + at), item ? item.name : '');
    ui.class(row.find('t' + at), item && item.selected ? 'tile selected' : 'tile');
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
/* Rows move while batches arrive: events carry the entry, not the row. */
function rowKey(index) {
  return grid ? native('fm.key', 0, index * columnCount, columnCount) :
    native('fm.key', 0, index, 1);
}
/* The entry's position now, or -1: then the event is dropped. */
function eventEntry(event, column) {
  return typeof event.key === 'string' ? native('fm.locate', 0, event.key, column) : -1;
}
function installList() {
  ui.visible(head, wide && !grid);
  ui.visible(sorts, !wide || grid);
  const options = {
    count: listCount(), multiple: true, rowHeight: grid ? 96 : wide ? 40 : 56,
    template: grid ? 'tiles' : 'entry',
    columns: columns(), bind: grid ? bindTiles : bindEntry, resize: resized,
    key: rowKey,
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
  const count = selectedCount();
  const one = count === 1;
  let mountable = false;
  if (one) try { mountable = native('fm.mountable', selectedPaths()[0]); } catch (error) {}
  ui.visible(actionsRow, count > 0 && settled());
  ui.enabled(find('new_folder_btn'), settled());
  ['open_btn', 'open_with_btn', 'rename_btn', 'properties_btn'].forEach(name => {
    ui.visible(find(name), one);
  });
  ui.visible(find('mount_btn'), mountable);
  ui.enabled(find('back_btn'), backStack.length > 0);
  ui.enabled(find('forward_btn'), forwardStack.length > 0);
  ui.enabled(find('up_btn'), cwd !== '/');
}
function updateStatus() {
  const count = selectedCount();
  if (opening) {
    setStatus(T(opening.search ? 'Searching' : 'Loading') + ' ' + opening.path);
    return;
  }
  setStatus(count ? count + ' ' + T('selected') : notice ||
    (searching ? T('Search results') + ': ' : '') + total + ' ' + T('items') +
    (loading ? ' · ' + T(searching ? 'Searching' : 'Loading') : ''));
}
function updateSelection() {
  if (list) list.refresh();
  updateActions();
  updateStatus();
}
function refreshList() {
  if (!list) installList();
  list.setCount(listCount());
  list.refresh();
  ui.visible(emptyBox, total === 0 && !loading && shown);
  ui.visible(entriesHost, total > 0);
  setValue(pathField, cwd);
  updateSorts();
  updateCrumbs();
  updateActions();
  updateStatus();
}
/*
 * A folder is opened off the UI thread, and what is shown stays until the first
 * batch of the new one is in. This is the request still waiting, or null.
 */
let opening = null;
let shown = false;
/* File operations act on what is shown: none while something else is coming. */
function settled() { return shown && !opening; }
/* commit changes the history, once there is something to show. */
function beginOpening(id, path, search, commit) {
  opening = { id: id, path: path, search: search, commit: commit, drop: false };
  notice = '';
  updateActions();
  updateStatus();
}
function loadDirectory(path, commit) {
  let id;
  /* Reading the same directory again keeps the selection. */
  try { id = native('fm.load', path, showHidden, path === cwd && !searching); }
  catch (error) { report(T('Cannot read directory') + ' ' + path, error); return false; }
  beginOpening(id, path, false, commit);
  return true;
}
/* After an operation: read the folder again, unless another one is coming. */
function reload() { if (!opening || opening.path === cwd) loadDirectory(cwd); }
function openFailed(message) {
  const failed = opening;
  opening = null;
  /* A folder the system Back could not open is dropped, so Back gets out. */
  if (failed.drop) backStack.pop();
  updateActions();
  /* Nothing to stay on: the first folder could not be opened. */
  if (!shown && failed.path !== '/') loadDirectory('/');
  keepStatus(T('Cannot read directory') + ' ' + failed.path + ': ' + message);
}
/* The new listing is in: now it is where we are. */
function commitOpening() {
  const done = opening;
  const moved = done.path !== cwd || done.search;
  opening = null;
  shown = true;
  cwd = done.path;
  searching = done.search;
  if (done.commit) done.commit();
  saveState();
  return moved;
}
/* One batch is ready; taking it asks for the next. */
function viewStep(event) {
  const id = Number(event && event.result || 0);
  let found;
  try { found = native('fm.view_take', id); }
  catch (error) { report(cwd, error); return; }
  if (!found) return;
  if (found.view === 1) { chooserStep(id, found); return; }
  let moved = false;
  if (opening && id === opening.id) {
    if (found.failed) { openFailed(found.error); return; }
    moved = commitOpening();
  }
  total = found.count;
  loading = found.loading;
  refreshList();
  if (moved && total) list.scrollTo(0, false);
  if (found.error) report(cwd, found.error);
  else if (!loading && found.truncated)
    keepStatus(T('Too many results, showing the first') + ' ' + total);
  else if (!loading && found.unreadable)
    keepStatus(T('Search results') + ': ' + total + ' ' + T('items') + ', ' +
      found.unreadable + ' ' + T('folders not readable'));
}
function navigate(path) {
  const from = cwd;
  return loadDirectory(path, !shown || path === from ? null : () => {
    backStack.push(from);
    forwardStack = [];
  });
}
function activate(item) {
  if (item.type === 'directory') { navigate(item.path); return; }
  if (!settled()) return;
  try { native('fm.open', item.path); }
  catch (error) { report(item.path, error); }
}
/* As the C window: a tap opens or toggles, a click selects and a second one opens. */
function clickItem(index) {
  const item = itemAt(index);
  if (!item) return;
  const press = native('fm.press');
  /* Enter on a focused row is the key handler's. */
  if (press.key) return;
  if (press.touch) {
    if (selectedCount()) select(index, 'toggle');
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
  if (!settled()) return;
  const directory = cwd;
  askName('New folder', '', name => {
    if (!name) return;
    const path = join(directory, name);
    let failure = null;
    try { native('fm.mkdir', path); } catch (error) { failure = error; }
    reload();
    if (failure) report(path, failure);
  });
}
function onRename() {
  if (!settled()) return;
  const paths = selectedPaths();
  if (paths.length !== 1) { setStatus(T('Select one item')); return; }
  const path = paths[0];
  askName('Rename', baseName(path), name => {
    if (!name || name === baseName(path)) return;
    let failure = null;
    try { native('fm.rename', path, join(parent(path), name)); }
    catch (error) { failure = error; }
    reload();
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
    reload();
    keepStatus(T('Operation failed') + ': ' + text);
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
  reload();
  keepStatus(summary);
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
  if (!settled()) return;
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
  if (!settled()) return;
  const paths = selectedPaths();
  if (!paths.length) { setStatus(T('Select items')); return; }
  try {
    native('fm.clipboard_set', paths, move);
    setStatus(T(move ? 'Move' : 'Copy') + ' ' + paths.length + ' ' + T('selected'));
  } catch (error) { setStatus(failText(error)); }
}
function onPaste() {
  if (!settled()) return;
  try {
    const clip = native('fm.clipboard_get');
    runTransfer(clip.paths || [], cwd, !!clip.move);
  } catch (error) { setStatus(failText(error)); }
}
function onDelete() {
  if (!settled()) return;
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
        reload();
        keepStatus(message);
      });
}
function onOpen() {
  if (!settled()) return;
  const paths = selectedPaths();
  if (paths.length !== 1) { setStatus(T('Select one item')); return; }
  const item = itemAt(native('fm.find', paths[0]));
  if (item) activate(item);
}
function onOpenWith() {
  if (!settled()) return;
  const paths = selectedPaths();
  if (paths.length !== 1) { setStatus(T('Select one item')); return; }
  try { native('fm.open_choose', paths[0]); }
  catch (error) { report(paths[0], error); }
}
function onProperties() {
  if (!settled()) return;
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
  if (!settled()) return;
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
  if (navigate(value(pathField) || '/')) ui.visible(pathRow, false);
}
function onShowSearch() { showRow(searchRow, queryField, !ui.visible(searchRow)); }
function onSearch() {
  const query = value(queryField) || '';
  if (!query) { loadDirectory(cwd); return; }
  let id;
  try { id = native('fm.search_start', cwd, query); }
  catch (error) { report(cwd, error); return; }
  beginOpening(id, cwd, true, null);
}
/* What was found so far stays. */
function cancelSearch() {
  if (opening ? opening.search : searching && loading)
    try { native('fm.view_cancel'); } catch (error) {}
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
  loading = native('fm.sort', sorting.field, sorting.descending);
  refreshList();
}
function onBack() {
  const from = cwd;
  return !!backStack.length && loadDirectory(backStack[backStack.length - 1], () => {
    backStack.pop();
    forwardStack.push(from);
  });
}
function onForward() {
  const from = cwd;
  return !!forwardStack.length && loadDirectory(forwardStack[forwardStack.length - 1], () => {
    forwardStack.pop();
    backStack.push(from);
  });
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
      { id: 'all', label: T('Select all'), enabled: total > 0 },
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
  if (!settled()) return;
  native('fm.select_all');
  notice = '';
  updateSelection();
}
function clearSelection() {
  if (!settled()) return;
  native('fm.select_none');
  notice = '';
  updateSelection();
}
function moveCursor(delta, range) {
  if (!total) return;
  const at = native('fm.cursor');
  const index = Math.max(0, Math.min(total - 1,
    at < 0 ? (delta < 0 ? total - 1 : 0) : at + delta));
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
  Home: () => -total,
  End: () => total,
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
    cancelSearch();
    ui.visible(pathRow, false);
    ui.visible(searchRow, false);
    clearSelection();
  },
};
function onEnter(event) {
  if (!event || event.value !== 1 || event.code !== 'Enter' || chooserOpen) return;
  const item = itemAt(native('fm.cursor'));
  if (item) activate(item);
}

/* The chooser too keeps what it shows until the new folder is in. */
function loadChooser(path) {
  let id;
  try { id = native('fm.choose', path); }
  catch (error) { report(path, error); return; }
  chooserOpening = { id: id, path: path };
  ui.enabled(find('chooser_choose_btn'), false);
}
function chooserStep(id, found) {
  let moved = false;
  if (chooserOpening && id === chooserOpening.id) {
    const done = chooserOpening;
    chooserOpening = null;
    /* With nothing shown yet, Up starts from the folder that failed. */
    if (!found.failed || !chooserShown) chooserPath = done.path;
    if (!found.failed) chooserShown = moved = true;
    ui.enabled(find('chooser_choose_btn'), chooserShown);
    if (found.failed) { report(done.path, found.error); return; }
    ui.text(find('chooser_path_lbl'), chooserPath);
  }
  chooserCount = found.count;
  if (chooserList) { chooserList.setCount(chooserCount); chooserList.refresh(); }
  if (moved && chooserCount) chooserList.scrollTo(0, false);
  if (found.error) report(chooserPath, found.error);
}
function chooserItem(index) {
  return index >= 0 && index < chooserCount ? native('fm.item', 1, index) : null;
}
function closeChooser() {
  chooserOpen = false;
  chooserShown = false;
  chooserOpening = null;
  chooserCount = 0;
  native('fm.choose_close');
}
function openChooser(paths, move, start) {
  transferPaths = paths;
  transferMove = move;
  chooserPath = isDirectory(start) ? start : cwd;
  chooserOpen = true;
  chooserShown = false;
  chooserOpening = null;
  chooserCount = 0;
  ui.text(find('chooser_path_lbl'), chooserPath);
  try {
    nav.push('chooser', {});
    chooserList = ui.vlist(find('chooser_list'), {
      count: 0,
      rowHeight: 56,
      key: index => native('fm.key', 1, index, 1),
      bind: row => {
        const item = chooserItem(row.index);
        return item ? { label: item.name, icon: 'folder', enabled: true } :
          { label: '', enabled: false };
      },
      activate: event => {
        const item = chooserItem(typeof event.key === 'string' ?
          native('fm.locate', 1, event.key, 0) : -1);
        if (item) loadChooser(item.path);
      },
    });
    loadChooser(chooserPath);
  } catch (error) { chooserOpen = false; setStatus(failText(error)); }
}
function onChooserUp() {
  const next = parent(chooserPath);
  if (next !== chooserPath) loadChooser(next);
}
function onChooserChoose() {
  if (!chooserShown || chooserOpening) return;
  closeChooser();
  nav.pop();
  runTransfer(transferPaths, chooserPath, transferMove);
}
function onChooserCancel() {
  closeChooser();
  nav.pop();
}

/* System Back, as in the C window: a step back in the history, then leave. */
app.on('back', () => {
  /* Pressed again while Back still waits: give that folder up. */
  if (opening && opening.drop) backStack.pop();
  if (!backStack.length) return false;
  /* A folder that cannot be opened is dropped, so Back always gets out. */
  if (onBack()) opening.drop = true;
  else { backStack.pop(); updateActions(); }
  return true;
});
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
function onEntry(event, column, action) {
  const index = eventEntry(event, column);
  if (index >= 0) action(index);
}
ui.on('on_row', event => { onEntry(event, 0, clickItem); });
ui.on('on_row_long', event => { onEntry(event, 0, holdItem); });
ui.on('on_tile', event => { onEntry(event, Number(event.user_data), clickItem); });
ui.on('on_tile_long', event => { onEntry(event, Number(event.user_data), holdItem); });
ui.on('fm.view_step', viewStep);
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
/* The chooser resumes as it opens; the list does once it is left. */
nav.on('resume', event => { if (event.view === 'chooser') return; if (chooserOpen) closeChooser(); refreshList(); });
app.on('visible', () => { if (!searching && !loading && !opening) loadDirectory(cwd); });
app.on('hidden', saveState);
app.on('newargs', args => {
  if (args && launchPath(args[0])) navigate(args[0]);
});
app.on('close', () => {
  if (operationActive) setStatus(T('A transfer is already running'));
  else saveState();
  return !operationActive;
});
restoreState();
const args = app.args();
if (args && args.length && launchPath(args[0])) cwd = args[0];
if (!loadDirectory(cwd) && cwd !== '/') loadDirectory('/');
refreshList();
