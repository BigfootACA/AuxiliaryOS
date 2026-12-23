// SPDX-License-Identifier: LGPL-3.0-or-later

const T = typeof tr === 'function' ? tr : (s => s);
const callUi = (name, ...args) =>
  typeof ui !== 'undefined' && ui && typeof ui[name] === 'function' ?
    ui[name](...args) : sys.call('ui.' + name, ...args);
const callApp = (name, ...args) =>
  typeof app !== 'undefined' && app && typeof app[name] === 'function' ?
    app[name](...args) : sys.call('app.' + name, ...args);
const callNav = (name, ...args) =>
  typeof nav !== 'undefined' && nav && typeof nav[name] === 'function' ?
    nav[name](...args) : sys.call('nav.' + name, ...args);
const native = (name, ...args) => sys.call(name, ...args);
const find = name => callUi('find', name);
const value = handle => callUi('text', handle);
const setValue = (handle, text) => callUi('text', handle, text);

const pathField = find('path_input');
const queryField = find('search_input');
const destinationField = find('destination_input');
const bookmarkField = find('bookmark_input');
const status = find('status_lbl');
const properties = find('properties_lbl');
const entriesHost = find('entries_list');
const bookmarksHost = find('bookmarks_list');
const progressBar = find('progress');

let cwd = '/';
let rows = [];
let bookmarks = ['/'];
let selected = Object.create(null);
let list = null;
let bookmarkList = null;
let sorting = { field: 'name', descending: false };
let showHidden = false;
let searching = false;
let activeProgress = null;
let operationActive = false;
let backStack = [];
let forwardStack = [];
let chooserRows = [];
let chooserPath = '/';
let chooserMove = false;

function failText(error) {
  return error && (error.message || error.error) || String(error || T('Operation failed'));
}
function setStatus(text) { callUi('text', status, text); }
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
function details(item) {
  const text = [T(item.type || 'unknown')];
  if (item.type === 'file') text.push(sizeText(item.size));
  if (item.modified) text.push(dateText(item.modified));
  if (item.symlink && item.target) text.push('→ ' + item.target);
  return text.join(' · ');
}
function icon(item) {
  return item.type === 'directory' ? '📁' :
    item.type === 'symlink' ? '🔗' :
    item.type === 'device' ? '💽' : '📄';
}
function selectedPaths() {
  return rows.filter(item => selected[item.path]).map(item => item.path);
}
function saveState() {
  try { sys.call('state.save', { cwd: cwd, bookmarks: bookmarks }); } catch (error) {}
}
function restoreState() {
  try {
    const state = sys.call('state.restore');
    if (state && state.cwd) cwd = state.cwd;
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
function bindRow(row) {
  const item = rows[row.index];
  return item ? {
    label: (selected[item.path] ? '✓ ' : '') + icon(item) + ' ' + item.name,
    detail: details(item), icon: icon(item), enabled: true,
    selected: !!selected[item.path],
  } : { label: '', detail: '', enabled: false };
}
function toggle(item) {
  selected[item.path] = !selected[item.path];
  if (!selected[item.path]) delete selected[item.path];
  if (list && list.updateRow) list.updateRow(rows.indexOf(item));
  updateProperties();
  setStatus(cwd + ' · ' + selectedPaths().length + ' ' + T('selected'));
}
function activateRow(row) {
  const item = rows[row.index];
  if (!item) return;
  if (item.type === 'directory') {
    backStack.push(cwd);
    forwardStack = [];
    loadDirectory(item.path);
  } else toggle(item);
}
function installList() {
  try {
    list = callUi('vlist', entriesHost, {
      count: rows.length, bind: bindRow, activate: activateRow,
      select: row => rows[row.index] && toggle(rows[row.index]),
    });
    callUi('a11y', entriesHost, { label: T('Directory contents'),
      role: 'list', state: 'enabled' });
  } catch (error) { list = null; }
}
function legacyList() {
  try { callUi('clear', entriesHost); } catch (error) { return; }
  rows.forEach((item, index) => {
    const row = callUi('create', entriesHost, 'm3_list_item', 'entry_' + index);
    callUi('text', row, bindRow({ index: index }).label + '  ' + details(item));
    callUi('listen', row, 'clicked', 'on_entry', String(index));
  });
}
function refreshList() {
  sortRows();
  if (!list) installList();
  if (list) {
    try { list.setCount(rows.length); list.refresh(); }
    catch (error) { legacyList(); }
  } else legacyList();
  setValue(pathField, cwd);
  setStatus(cwd + ' · ' + rows.length + ' ' + T('items') +
    (selectedPaths().length ? ' · ' + selectedPaths().length + ' ' + T('selected') : ''));
  updateProperties();
}
function refreshBookmarks() {
  if (!bookmarkList) {
    try {
      bookmarkList = callUi('vlist', bookmarksHost, {
        count: bookmarks.length,
        bind: row => ({ label: '★ ' + bookmarks[row.index], icon: '★', enabled: true }),
        activate: row => bookmarks[row.index] && loadDirectory(bookmarks[row.index]),
        select: row => bookmarks[row.index] && loadDirectory(bookmarks[row.index]),
      });
    } catch (error) { bookmarkList = null; }
  }
  if (bookmarkList) {
    try { bookmarkList.setCount(bookmarks.length); bookmarkList.refresh(); return; }
    catch (error) {}
  }
  try { callUi('clear', bookmarksHost); } catch (error) { return; }
  bookmarks.forEach((path, index) => {
    const row = callUi('create', bookmarksHost, 'm3_list_item', 'bookmark_' + index);
    callUi('text', row, '★ ' + path);
    callUi('listen', row, 'clicked', 'on_bookmark', path);
  });
}
function loadDirectory(path) {
  let listed;
  try { listed = native('fm.list', path) || []; }
  catch (error) { setStatus(T('Cannot read directory') + ': ' + failText(error)); return; }
  cwd = path;
  searching = false;
  selected = Object.create(null);
  rows = showHidden ? listed : listed.filter(item => item.name.charAt(0) !== '.');
  refreshList();
  saveState();
}
function updateProperties() {
  const paths = selectedPaths();
  if (!paths.length) { setValue(properties, T('No selection')); return; }
  try {
    const info = native('fm.stat', paths[0]);
    setValue(properties, info.path + '\n' + T('Type') + ': ' + info.type +
      '\n' + T('Size') + ': ' + sizeText(info.size) +
      '\n' + T('Modified') + ': ' + dateText(info.modified) +
      '\n' + T('Mode') + ': ' + info.mode + '\n' + T('Inode') + ': ' + info.inode +
      (info.target ? '\n→ ' + info.target : ''));
  } catch (error) { setValue(properties, failText(error)); }
}
function dialog(spec, done) {
  try { callUi('dialog', spec, done); }
  catch (error) { setStatus(failText(error)); }
}
function resultText(result, name) {
  return result && result.values && typeof result.values[name] === 'string' ?
    result.values[name] : result && typeof result.text === 'string' ? result.text : '';
}
function askName(title, initial, done) {
  dialog({ title: T(title), fields: [{
    name: 'name', label: T('Name'), value: initial || '',
    validate: text => !text || text === '.' || text === '..' || text.indexOf('/') >= 0 ?
      T('Enter one name without a slash') : '',
  }], actions: [{ id: 'confirm', label: T('Confirm'), kind: 'filled' },
    { id: 'cancel', label: T('Cancel'), kind: 'text' }] }, result => {
      if (result && result.id !== 'cancel' && result.response !== 'cancel')
        done(resultText(result, 'name'));
    });
}
function onNewFolder() {
  askName('New folder', '', name => {
    if (!name) return;
    try { native('fm.mkdir', join(cwd, name)); loadDirectory(cwd); }
    catch (error) { setStatus(failText(error)); }
  });
}
function onRename() {
  const paths = selectedPaths();
  if (paths.length !== 1) { setStatus(T('Select one item')); return; }
  const old = paths[0].slice(paths[0].lastIndexOf('/') + 1);
  askName('Rename', old, name => {
    if (!name) return;
    try { native('fm.rename', paths[0], join(cwd, name)); loadDirectory(cwd); }
    catch (error) { setStatus(failText(error)); }
  });
}
function closeProgress(done, total, message) {
  if (activeProgress) {
    try { activeProgress.update({ value: done, maximum: total, text: message }); } catch (error) {}
    try { activeProgress.close(); } catch (error) {}
  }
  activeProgress = null;
  operationActive = false;
}
function runTransfer(paths, destination, move, policy) {
  if (!paths.length || !destination) { setStatus(T('Select items and enter a destination')); return; }
  operationActive = true;
  try {
    activeProgress = callUi('progress', {
      title: T(move ? 'Move' : 'Copy'), value: 0, maximum: paths.length,
      cancellable: true,
    }, result => {
      if (result && result.response === 'cancel') {
        try { native('fm.cancel'); } catch (error) {}
      }
    });
  } catch (error) { activeProgress = null; }
  let result;
  try {
    result = policy ? native('fm.transfer_resolve', paths, destination, move, policy) :
      native('fm.transfer', paths, destination, move);
  } catch (error) {
    closeProgress(0, paths.length, failText(error)); setStatus(failText(error)); return;
  }
  if (result.conflicts && result.conflicts.length) {
    closeProgress(0, paths.length, T('File exists'));
    showConflicts(paths, destination, move);
    return;
  }
  const done = Number(result.completed || 0);
  const failed = Number(result.failed || 0);
  closeProgress(done, paths.length, done + '/' + paths.length + ' ' + T('items'));
  setStatus((move ? T('Move') : T('Copy')) + ': ' + done +
    (failed ? ', ' + failed + ' ' + T('failed') : ''));
  loadDirectory(cwd);
}
function showConflicts(paths, destination, move) {
  try {
    callUi('sheet', { title: T('File exists'), items: [
      { id: 'replace', label: T('Overwrite'), enabled: true },
      { id: 'rename', label: T('Keep both'), enabled: true },
      { id: 'skip', label: T('Skip'), enabled: true },
      { id: 'cancel', label: T('Cancel'), enabled: true },
    ] }, result => result && result.id !== 'cancel' &&
      runTransfer(paths, destination, move, result.id));
  } catch (error) { setStatus(failText(error)); }
}
function setClipboard(move) {
  const paths = selectedPaths();
  if (!paths.length) { setStatus(T('Select items')); return false; }
  try {
    native('fm.clipboard_set', paths, move);
    setValue(destinationField, cwd);
    setStatus(T(move ? 'Move' : 'Copy') + ' ' + paths.length + ' ' + T('selected'));
    return true;
  } catch (error) { setStatus(failText(error)); return false; }
}
function onCopy() { setClipboard(false); }
function onMove() { setClipboard(true); }
function onPaste() {
  try {
    const clip = native('fm.clipboard_get');
    runTransfer(clip.paths || [], value(destinationField) || cwd, !!clip.move);
  } catch (error) { setStatus(failText(error)); }
}
function onDelete() {
  const paths = selectedPaths();
  if (!paths.length) { setStatus(T('Select items')); return; }
  dialog({ title: T('Delete'), text: T('Delete selected items permanently?'),
    actions: [{ id: 'delete', label: T('Delete'), kind: 'filled' },
      { id: 'cancel', label: T('Cancel'), kind: 'text' }] }, result => {
        if (!result || result.id === 'cancel' || result.response === 'cancel') return;
        try { const outcome = native('fm.remove_many', paths);
          setStatus(outcome.failed ? T('Some items could not be deleted') : T('Deleted'));
          loadDirectory(cwd);
        } catch (error) { setStatus(failText(error)); }
      });
}
function onOpen() {
  const paths = selectedPaths();
  if (paths.length !== 1) { setStatus(T('Select one item')); return; }
  try { native('fm.open', paths[0]); } catch (error) { setStatus(failText(error)); }
}
function onOpenWith() {
  const paths = selectedPaths();
  if (paths.length !== 1) { setStatus(T('Select one item')); return; }
  try {
    callUi('sheet', { title: T('Open with'), items: [
      { id: 'image', label: T('Image viewer'), enabled: true },
      { id: 'text', label: T('Text editor'), enabled: true },
      { id: 'default', label: T('Default application'), enabled: true },
    ] }, result => {
      if (!result || result.id === 'default') {
        try { native('fm.open', paths[0]); } catch (error) { setStatus(failText(error)); }
        return;
      }
      const packageId = result.id === 'image' ?
        'org.auxiliaryos.image-viewer' : 'org.auxiliaryos.text-editor';
      try { callApp('launch', packageId, [paths[0]]); }
      catch (error) { try { native('fm.open', paths[0]); } catch (inner) {
        setStatus(failText(inner));
      } }
    });
  } catch (error) { setStatus(failText(error)); }
}
function onProperties() {
  const paths = selectedPaths();
  if (paths.length !== 1) { setStatus(T('Select one item')); return; }
  updateProperties();
  dialog({ title: T('Properties'), text: value(properties),
    actions: [{ id: 'close', label: T('Close'), kind: 'filled' }] }, () => {});
}
function onMount() {
  const paths = selectedPaths();
  if (paths.length !== 1) { setStatus(T('Select one item')); return; }
  try { native('fm.mount', paths[0]); setStatus(T('Mount manager opened')); }
  catch (error) { setStatus(failText(error)); }
}
function onRamdisk() {
  try { native('fm.ramdisk'); setStatus(T('Mount manager opened')); }
  catch (error) { setStatus(failText(error)); }
}
function onSearch() {
  const query = value(queryField) || '';
  if (!query) { loadDirectory(cwd); return; }
  try {
    rows = native('fm.search', cwd, query) || [];
    searching = true; selected = Object.create(null); refreshList();
    setStatus(T('Search results') + ': ' + rows.length);
  } catch (error) { setStatus(failText(error)); }
}
function onClearSearch() { setValue(queryField, ''); loadDirectory(cwd); }
function onHidden() { showHidden = !showHidden; loadDirectory(cwd); }
function sortBy(field) {
  if (sorting.field === field) sorting.descending = !sorting.descending;
  else { sorting.field = field; sorting.descending = false; }
  refreshList();
}
function onOpenLocation() { navigate(value(pathField) || '/'); }
function navigate(path) {
  if (path !== cwd) { backStack.push(cwd); forwardStack = []; }
  loadDirectory(path);
}
function onBack() {
  if (backStack.length) { forwardStack.push(cwd); loadDirectory(backStack.pop()); }
}
function onForward() {
  if (forwardStack.length) { backStack.push(cwd); loadDirectory(forwardStack.pop()); }
}
function onUp() { navigate(parent(cwd)); }
function onRefresh() { searching ? onSearch() : loadDirectory(cwd); }
function onBookmarkAdd() {
  const path = value(bookmarkField) || cwd;
  if (bookmarks.indexOf(path) < 0) bookmarks.push(path);
  setValue(bookmarkField, ''); refreshBookmarks(); saveState();
}
function onBookmark(event) {
  const path = event && event.user_data;
  if (path) loadDirectory(path);
}
function onMore() {
  try {
    callUi('menu', [
      { id: 'all', label: T('Select all'), enabled: true },
      { id: 'none', label: T('Clear selection'), enabled: true },
      { id: 'open_with', label: T('Open with'), enabled: true },
      { id: 'clear_clip', label: T('Clear clipboard'), enabled: true },
    ], result => {
      if (!result) return;
      if (result.id === 'all') rows.forEach(item => { selected[item.path] = true; });
      if (result.id === 'none') selected = Object.create(null);
      if (result.id === 'open_with') onOpenWith();
      if (result.id === 'clear_clip') try { native('fm.clipboard_clear'); } catch (error) {}
      refreshList();
    });
  } catch (error) { setStatus(failText(error)); }
}
function onLegacyEntry(event) {
  const item = rows[Number(event && event.user_data)];
  if (item) activateRow({ index: rows.indexOf(item) });
}
function onKeys(event) {
  if (!event || event.value === 0) return;
  const code = String(event.code).toLowerCase();
  if (event.ctrl && code === 'a') rows.forEach(item => { selected[item.path] = true; });
  else if (event.ctrl && code === 'c') onCopy();
  else if (event.ctrl && code === 'x') onMove();
  else if (event.ctrl && code === 'v') onPaste();
  else if (code === 'delete') onDelete();
  else if (code === 'enter') onOpen();
  else if (code === 'escape') selected = Object.create(null);
  refreshList();
}
function initChooser(params) {
  chooserPath = params && params.path || cwd;
  chooserMove = !!(params && params.move);
  const field = find('chooser_path_input');
  if (field) setValue(field, chooserPath);
  const host = find('chooser_list');
  if (!host) return;
  try {
    const chooserList = callUi('vlist', host, {
      count: 0,
      bind: row => chooserRows[row.index] ?
        { label: '📁 ' + chooserRows[row.index].name,
          detail: chooserRows[row.index].path, icon: '📁', enabled: true } :
        { label: '', enabled: false },
      activate: row => {
        if (chooserRows[row.index]) { chooserPath = chooserRows[row.index].path;
          loadChooser(chooserList); }
      },
      select: row => {
        if (chooserRows[row.index]) { chooserPath = chooserRows[row.index].path;
          loadChooser(chooserList); }
      },
    });
    loadChooser(chooserList);
  } catch (error) { setStatus(failText(error)); }
}
function loadChooser(chooserList) {
  const field = find('chooser_path_input');
  if (field) setValue(field, chooserPath);
  try {
    chooserRows = (native('fm.list', chooserPath) || []).filter(item =>
      item.type === 'directory');
    chooserList.setCount(chooserRows.length); chooserList.refresh();
  } catch (error) { setStatus(failText(error)); }
}
function onChooserBack() {
  const next = parent(chooserPath);
  if (next !== chooserPath) { chooserPath = next; initChooser({ path: chooserPath,
    move: chooserMove }); }
}
function onChooserChoose() { setValue(destinationField, chooserPath); callNav('pop'); }
function onChooserCancel() { callNav('pop'); }
function openChooser(move) {
  if (!setClipboard(move)) return;
  try { callNav('push', '/views/chooser.xml', { path: cwd, move: move });
    initChooser({ path: cwd, move: move }); }
  catch (error) { setStatus(failText(error)); }
}

const handlers = {
  on_back: onBack, on_forward: onForward, on_up: onUp,
  on_open_location: onOpenLocation, on_refresh: onRefresh,
  on_search: onSearch, on_clear_search: onClearSearch,
  on_sort_name: () => sortBy('name'), on_sort_size: () => sortBy('size'),
  on_sort_type: () => sortBy('type'), on_sort_modified: () => sortBy('modified'),
  on_hidden: onHidden, on_more: onMore, on_new_folder: onNewFolder,
  on_rename: onRename, on_copy: () => openChooser(false),
  on_move: () => openChooser(true), on_paste: onPaste, on_delete: onDelete,
  on_open: onOpen, on_open_with: onOpenWith, on_properties: onProperties, on_mount: onMount,
  on_ramdisk: onRamdisk, on_bookmark_add: onBookmarkAdd,
  on_bookmark: onBookmark, on_entry: onLegacyEntry, on_chooser_back: onChooserBack,
  on_chooser_up: onChooserBack, on_chooser_choose: onChooserChoose,
  on_chooser_cancel: onChooserCancel,
};
Object.keys(handlers).forEach(name => {
  try { callUi('on', name, handlers[name]); } catch (error) {}
});
try { callUi('keys', entriesHost, onKeys); } catch (error) {}
['Ctrl+A', 'Ctrl+C', 'Ctrl+X', 'Ctrl+V'].forEach(key => {
  try { callUi('shortcut', key, onKeys); } catch (error) {}
});
try {
  if (typeof nav !== 'undefined' && nav.on) {
    nav.on('leave', () => { if (activeProgress) closeProgress(0, 1, T('Paused')); });
    nav.on('resume', refreshList);
  }
  callApp('on', 'visible', refreshList);
  callApp('on', 'hidden', () => { if (activeProgress) closeProgress(0, 1, T('Paused')); });
  callApp('on', 'newargs', args => args && args[0] && navigate(args[0]));
  callApp('on', 'close', () => !operationActive);
} catch (error) {}
restoreState();
try {
  const args = callApp('args');
  if (args && args.length && typeof args[0] === 'string' && args[0])
    cwd = args[0];
} catch (error) {}
refreshBookmarks();
loadDirectory(cwd);
