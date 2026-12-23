// SPDX-License-Identifier: LGPL-3.0-or-later

const hivePath = ui.find('hive_path');
const statusLbl = ui.find('status_lbl');
const permissionLbl = ui.find('permission_lbl');
const searchInput = ui.find('search_input');
const valueCard = ui.find('value_card');
const keyCard = ui.find('key_card');
const searchCard = ui.find('search_card');
const valueTitle = ui.find('value_title');
const valueName = ui.find('value_name');
const valueType = ui.find('value_type');
const valueText = ui.find('value_text');
const valueNote = ui.find('value_note');
const valueBaseLabel = ui.find('value_base_label');
const valueBase = ui.find('value_base');
const keyTitle = ui.find('key_title');
const pageRow = ui.find('page_row');
const searchTitle = ui.find('search_title');

const ENOENT = 2;
const EEXIST = 17;
const ESTALE = 116;
const DECIMAL = 1;
const PAGE = 128;

let curHive = '';
let curKey = '\\';
let listing = null;
/* The value in the editor, as it was read. */
let selected = null;
let keyRows = [];
let valueRows = [];
let searchRows = [];
let searching = '';
let dialogOpen = false;
/* Dialog values survive reopening nothing: each dialog captures its target. */
let registryFile = '';
let registryPrefix = '';

function getText(handle) { return ui.text(handle) || ''; }
function setText(handle, value) { ui.text(handle, value == null ? '' : String(value)); }
function notice(message) { ui.snackbar(message, 2200); }
function fail(message, error) {
  const text = tr(message) + (error && error.message ? ': ' + error.message : '');
  setText(statusLbl, text);
  notice(text);
}
function joinKey(parent, child) {
  return !parent || parent === '\\' ? '\\' + child : parent.replace(/\\+$/, '') + '\\' + child;
}
function parentKey(key) {
  const index = key.lastIndexOf('\\');
  return index <= 0 ? '\\' : key.slice(0, index);
}
function safePath(path) {
  return typeof path === 'string' && path.length > 0 && path.length <= 4096 &&
    path.indexOf('\0') < 0 && path.indexOf('\r') < 0 && path.indexOf('\n') < 0;
}

/* Row keys are short numbers: names in a hive may be longer than a key may. */
const rowIds = new Map();
function rowId(identity) {
  if (!rowIds.has(identity)) rowIds.set(identity, rowIds.size + 1);
  return rowIds.get(identity);
}

function makeList(name, rowsFor, identity, label, detail, icon, indent, activate, isSelected) {
  const keyOf = item => rowId(curHive + '\0' + identity(item));
  const list = ui.vlist(ui.find(name), {
    count: 0,
    rowHeight: 56,
    multiple: false,
    key: index => keyOf(rowsFor()[index]),
    bind(row) {
      const item = rowsFor()[row.index] || {};
      return {
        label: label(item), detail: detail(item), icon: icon(item), enabled: true,
        selected: !!isSelected(item), indent: indent(item),
      };
    },
    activate(event) {
      /* By key, not by row: the rows may have changed since the click. */
      const item = rowsFor().find(row => keyOf(row) === event.key);
      if (item) activate(item);
    },
    select() {},
  });
  return {
    update(count) { list.setCount(count); list.refresh(); },
  };
}
const keyView = makeList('key_list', () => keyRows, item => item.path,
  item => item.name, item => item.path, () => 'directory', item => item.depth,
  item => browse(item.path), item => item.path === curKey);
const valueView = makeList('value_list', () => valueRows, item => curKey + '\0' + item.name,
  item => item.name || tr('(Default)'), item => item.type_name + '  ' + item.summary,
  () => 'file', () => 0, item => selectValue(item.name),
  item => !!selected && item.name === selected.name);
const searchView = makeList('search_list', () => searchRows,
  item => item.path + '\0' + (item.value ? '=' + item.name : ''),
  item => item.value ? tr('[VALUE]') + ' ' + (item.name || tr('(Default)')) : tr('[KEY]') + ' ' + (item.path || '\\'),
  item => item.value ? (item.path || '\\') + '  ' + item.type_name + '  ' + item.summary : (item.path || '\\'),
  item => item.value ? 'file' : 'directory', () => 0,
  item => openMatch(item), () => false);

function textDirty() {
  return !!selected && selected.editable && getText(valueText) !== selected.shown;
}
function editorDirty() {
  return !!selected && (getText(valueName) !== selected.name || textDirty());
}

function showDialog(options, callback) {
  if (dialogOpen) return false;
  dialogOpen = true;
  try {
    ui.dialog(options, result => { dialogOpen = false; callback(result || {}); });
    return true;
  } catch (e) {
    dialogOpen = false;
    fail('Cannot open dialog', e);
    return false;
  }
}

/* Run an action that replaces the editor, asking first about unsaved edits. */
function guard(callback) {
  if (!editorDirty()) { callback(); return; }
  showDialog({title: tr('Discard changes?'), actions: [
    {id: 'cancel', label: tr('Keep editing'), kind: 'cancel'},
    {id: 'discard', label: tr('Discard'), kind: 'danger'},
  ]}, result => {
    if (result.id !== 'discard') return;
    clearEditor();
    callback();
  });
}

function editDialog(title, fields, callback) {
  showDialog({title: tr(title), fields, actions: [
    {id: 'save', label: tr('Save'), kind: 'filled'},
    {id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
  ]}, result => { if (result.id === 'save') callback(result.values || {}); });
}

function confirmDialog(title, text, action, callback) {
  showDialog({title: tr(title), text, actions: [
    {id: 'confirm', label: tr(action), kind: 'danger'},
    {id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
  ]}, result => { if (result.id === 'confirm') callback(); });
}

/* Both act on the selected value only. */
const valueButtons = [ui.find('btn_value_save'), ui.find('btn_value_delete')];
function enableValueButtons(enabled) { valueButtons.forEach(button => ui.enabled(button, enabled)); }

function clearEditor() {
  selected = null;
  enableValueButtons(false);
  setText(valueTitle, tr('Select a value to edit'));
  setText(valueName, '');
  setText(valueType, '');
  setText(valueText, '');
  setText(valueNote, '');
  ui.visible(valueBaseLabel, false);
  ui.visible(valueBase, false);
  ui.value(valueBase, DECIMAL);
}

function showPermission() {
  try {
    const p = sys.call('reg.permissions', curHive) || {};
    let text = tr('Read') + ': ' + (p.readable ? tr('yes') : tr('no')) +
      ' | ' + tr('Write') + ': ' + (p.writable ? tr('yes') : tr('no'));
    if (listing && listing.recovery) text += '\n' + tr('Read only: the hive needs recovery');
    if (listing && listing.logs) text += '\n' + tr('Transaction logs are present');
    setText(permissionLbl, text);
  } catch (e) { setText(permissionLbl, tr('Permission information unavailable')); }
}

function renderList() {
  const parts = curKey.split('\\').filter(part => part.length);
  keyRows = [{name: '\\', path: '\\', depth: 0}];
  let path = '\\';
  for (let i = 0; i < parts.length; i++) {
    path = joinKey(path, parts[i]);
    keyRows.push({name: parts[i], path, depth: i + 1});
  }
  for (const child of listing.subkeys)
    keyRows.push({name: child, path: joinKey(curKey, child), depth: parts.length + 1});
  valueRows = listing.values;
  keyView.update(keyRows.length);
  valueView.update(valueRows.length);
  setText(statusLbl, curKey + ' (' + listing.total + ' ' + tr('keys') + ', ' + valueRows.length + ' ' + tr('values') + ')');
  setText(keyTitle, tr('Current key') + ': ' + curKey);
  ui.visible(pageRow, listing.total > PAGE);
  showPermission();
}

/* Read a key and show it; the previous view stays when that fails. */
function load(hive, key, page) {
  let data;
  try {
    data = sys.call('reg.list', hive, key, page || 0);
  } catch (e) {
    fail('Cannot read registry key', e);
    return false;
  }
  curHive = hive;
  curKey = key;
  listing = data;
  clearEditor();
  ui.visible(valueCard, true);
  ui.visible(keyCard, true);
  renderList();
  return true;
}

function browse(path, page) {
  if (curHive) guard(() => load(curHive, path || '\\', page));
}

function requestHive(path) {
  if (!safePath(path)) { fail('Enter a valid hive path first'); return; }
  guard(() => {
    if (!load(path, '\\', 0)) return;
    setText(hivePath, path);
    searchRows = [];
    searchView.update(0);
    ui.visible(searchCard, false);
    notice(tr('Hive opened'));
  });
}

function showValue(name) {
  let item;
  try {
    item = sys.call('reg.value', curHive, curKey, name, DECIMAL);
  } catch (e) { fail('Cannot read registry value', e); return; }
  clearEditor();
  setText(valueTitle, (name || tr('(Default)')) + ' @ ' + curKey);
  setText(valueName, name);
  setText(valueType, item.type_name);
  setText(valueText, item.text);
  setText(valueNote, item.editable ? '' : tr('This value cannot be saved unchanged; its data is read only'));
  ui.enabled(valueText, item.editable);
  ui.visible(valueBaseLabel, item.numeric && item.editable);
  ui.visible(valueBase, item.numeric && item.editable);
  /* The widgets' own reading of the text is what edits are compared with. */
  selected = {
    name: getText(valueName), type: item.type, editable: item.editable,
    shown: getText(valueText), base: DECIMAL, stamp: item.stamp,
  };
  enableValueButtons(true);
  valueView.update(valueRows.length);
}

function selectValue(name) { guard(() => showValue(name)); }

function openMatch(item) {
  guard(() => {
    if (load(curHive, item.path || '\\', 0) && item.value) showValue(item.name);
  });
}

function changeBase() {
  if (!selected) return;
  const next = Number(ui.value(valueBase));
  if (next === selected.base) return;
  try {
    const shown = sys.call('reg.convert', selected.type, selected.base, next, selected.shown);
    const current = getText(valueText);
    if (current) setText(valueText, sys.call('reg.convert', selected.type, selected.base, next, current));
    selected.shown = shown;
    selected.base = next;
  } catch (e) {
    ui.value(valueBase, selected.base);
    fail('Invalid value', e);
  }
}

/* Apply one change to the file that was shown, then show what it holds now. */
/* The change is in the file, but flushing its directory failed. */
let unsynced = false;
function apply(operation, options) {
  try {
    unsynced = sys.call('reg.apply', curHive, operation, options) === false;
    return true;
  } catch (e) {
    if (e.errno === ESTALE) {
      load(curHive, curKey, listing.page);
      fail('The hive was changed by another program and has been read again');
    } else {
      fail('Registry operation failed; the hive was not changed', e);
    }
    return false;
  }
}

function reload(key, message) {
  const hive = curHive;
  if (!load(hive, key, key === curKey ? listing.page : 0) && key !== curKey) load(hive, curKey, 0);
  if (message) notice(tr(unsynced ? 'Saved, but not yet safe on disk' : message));
}

function saveValue() {
  if (dialogOpen) return;
  if (!curHive || !selected) { fail('Select a value first'); return; }
  const name = getText(valueName);
  const options = {
    stamp: selected.stamp, key: curKey, old_name: selected.name, name,
    base: selected.base,
  };
  if (textDirty()) options.text = getText(valueText);
  else if (name === selected.name) { notice(tr('No changes')); return; }
  if (apply('save-value', options)) {
    reload(curKey, 'Value saved');
    showValue(name);
  }
}

function newKey() {
  if (!curHive) { fail('Open a hive first'); return; }
  guard(() => {
    const stamp = listing.stamp;
    editDialog('New key', [{name: 'path', label: tr('Key path'), value: joinKey(curKey, '')}], values => {
      if (apply('mkdir', {stamp, key: values.path})) reload(values.path, 'Key created');
    });
  });
}

function newValue() {
  if (!curHive) { fail('Open a hive first'); return; }
  guard(() => {
    const stamp = listing.stamp;
    const key = curKey;
    editDialog('New value', [
      {name: 'name', label: tr('Value name'), value: ''},
      {name: 'text', label: tr('Value'), value: ''},
    ], values => {
      if (apply('save-value', {stamp, key, name: values.name, text: values.text}))
        reload(key, 'Value created');
    });
  });
}

function deleteValue() {
  if (!selected) { fail('Select a value first'); return; }
  const key = curKey;
  const name = selected.name;
  const stamp = selected.stamp;
  confirmDialog('Confirm deletion', tr('Delete value') + ' "' + (name || tr('(Default)')) + '" @ ' + key,
    'Delete', () => {
      if (apply('delete-value', {stamp, key, name})) reload(key, 'Value deleted');
    });
}

function deleteKey() {
  if (!curHive || curKey === '\\') { fail('The root key cannot be deleted'); return; }
  const key = curKey;
  const stamp = listing.stamp;
  confirmDialog('Confirm deletion', tr('Delete the key and everything below it') + ': ' + key,
    'Delete', () => {
      if (apply('delete-key', {stamp, key})) reload(parentKey(key), 'Key deleted');
    });
}

function fileDialog(title, callback) {
  const required = value => value ? '' : tr('A value is required');
  editDialog(title, [
    {name: 'file', label: tr('Registry file'), value: registryFile, validate: required},
    {name: 'prefix', label: tr('Registry prefix'), value: registryPrefix, validate: required},
  ], values => {
    registryFile = values.file;
    registryPrefix = values.prefix;
    callback(values);
  });
}

function importFile() {
  if (!curHive) { fail('Open a hive first'); return; }
  guard(() => {
    const stamp = listing.stamp;
    fileDialog('Import registry file', values => {
      if (apply('import', {stamp, file: values.file, prefix: values.prefix}))
        reload(curKey, 'Registry file imported');
    });
  });
}

function exportTo(options) {
  try {
    sys.call('reg.apply', curHive, 'export', options);
    notice(tr('Registry file exported'));
  } catch (e) {
    if (e.errno === EEXIST && !options.overwrite) {
      confirmDialog('Replace file?', options.file, 'Replace', () => {
        options.overwrite = true;
        exportTo(options);
      });
    } else {
      fail('Cannot export the registry file', e);
    }
  }
}

function exportFile() {
  if (!curHive) { fail('Open a hive first'); return; }
  const key = curKey;
  fileDialog('Export registry file', values => {
    exportTo({key, file: values.file, prefix: values.prefix, overwrite: false});
  });
}

function search() {
  const query = getText(searchInput);
  if (!curHive || !query) { fail('Open a hive and enter search text'); return; }
  if (searching) { notice(tr('A search is still running')); return; }
  try {
    sys.call('reg.search', curHive, query);
    searching = curHive;
    setText(statusLbl, tr('Searching'));
  } catch (e) { fail('Search failed; the hive was not changed', e); }
}

function searchDone(event) {
  const hive = searching;
  searching = '';
  let data;
  try { data = sys.call('reg.search_take'); }
  catch (e) { fail('Search failed; the hive was not changed', e); return; }
  if (event && event.error) { fail('Search failed; the hive was not changed'); return; }
  if (hive !== curHive) return;
  searchRows = data.matches;
  ui.visible(searchCard, true);
  setText(searchTitle, tr('Search results') + ': ' + searchRows.length +
    (data.truncated ? ' (' + tr('more matches were left out') + ')' : ''));
  searchView.update(searchRows.length);
  setText(statusLbl, tr('Search complete') + ': ' + searchRows.length);
}

function openArgs(args) {
  if (!Array.isArray(args) || !args.length) return;
  const path = args[0];
  if (typeof path !== 'string' || path[0] !== '/' || !safePath(path)) { fail('Invalid hive path argument'); return; }
  /* A file does not change under an open dialog. */
  if (dialogOpen) { notice(tr('Close the dialog before opening another file')); return; }
  requestHive(path);
}

ui.on('on_open', () => requestHive(getText(hivePath)));
ui.on('on_refresh', () => { if (curHive) browse(curKey, listing.page); });
ui.on('on_up', () => { if (curHive && curKey !== '\\') browse(parentKey(curKey)); });
ui.on('on_previous_page', () => { if (listing && listing.page) browse(curKey, Math.max(0, listing.page - PAGE)); });
ui.on('on_next_page', () => { if (listing && listing.page + PAGE < listing.total) browse(curKey, listing.page + PAGE); });
ui.on('on_base', changeBase);
ui.on('on_new_key', newKey);
ui.on('on_new_value', newValue);
ui.on('on_save_value', saveValue);
ui.on('on_delete_value', deleteValue);
ui.on('on_delete_key', deleteKey);
ui.on('on_import', importFile);
ui.on('on_export', exportFile);
ui.on('on_search', search);
ui.on('reg_search_done', searchDone);
ui.on('on_clear_search', () => { setText(searchInput, ''); searchRows = []; searchView.update(0); ui.visible(searchCard, false); });

ui.a11y(ui.find('btn_open'), {label: tr('Open Hive'), role: 'button', state: 'enabled'});
ui.shortcut('Ctrl+F', () => ui.focus(searchInput));
ui.shortcut('Ctrl+S', saveValue);
ui.keys(searchInput, event => {
  if (event && event.value === 1 && event.code === 'Enter') search();
});
app.on('close', function() {
  if (!editorDirty() || dialogOpen) return true;
  guard(() => ui.close());
  return false;
});
app.on('newargs', openArgs);

ui.options(valueBase, tr('Octal') + '\n' + tr('Decimal') + '\n' + tr('Hexadecimal'));
clearEditor();
ui.visible(valueCard, false);
ui.visible(keyCard, false);
ui.visible(searchCard, false);
ui.visible(pageRow, false);
openArgs(app.args());
