// SPDX-License-Identifier: LGPL-3.0-or-later

const hivePath = ui.find('hive_path');
const prefixInput = ui.find('registry_prefix');
const registryFile = ui.find('registry_file');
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
const valueBaseLabel = ui.find('value_base_label');
const valueBase = ui.find('value_base');
const valueNewName = ui.find('value_new_name');
const keyTitle = ui.find('key_title');
const keyNewPath = ui.find('key_new_path');
const searchTitle = ui.find('search_title');

let curHive = '';
let curKey = '\\';
let selectedValue = null;
let valueBaseline = null;
let keyRows = [];
let valueRows = [];
let searchRows = [];
let dialogOpen = false;
let askingClose = false;
let pendingOpen = null;
let hiddenDraft = null;

function getText(handle) { return ui.text(handle) || ''; }
function setText(handle, value) { ui.text(handle, value == null ? '' : String(value)); }
function notice(message, duration) { ui.snackbar(tr(message), duration || 1800); }
function fail(message) { setText(statusLbl, tr(message)); notice(message, 2200); }
function joinKey(parent, child) {
  return !parent || parent === '\\' ? '\\' + child : parent.replace(/\\+$/, '') + '\\' + child;
}
function rowIndex(row) { return typeof row === 'number' ? row : row && row.index; }
function updateList(view, count) {
  view.setCount(count);
  view.refresh();
}
function safePath(path) {
  return typeof path === 'string' && path.length > 0 && path.length <= 4096 &&
    path.indexOf('\0') < 0 && path.indexOf('\r') < 0 && path.indexOf('\n') < 0;
}
function fileArgument(args) {
  if (!Array.isArray(args) || !args.length) return null;
  const path = args[0];
  if (typeof path !== 'string' || path[0] !== '/' || !safePath(path)) return false;
  return path;
}

function makeList(name, rowsFor, label, detail, icon, activate, selected) {
  const container = ui.find(name);
  const native = ui.vlist(container, {
    count: 0,
    rowHeight: 72,
    multiple: false,
    bind(row) {
      const rows = rowsFor();
      const item = rows[rowIndex(row)] || {};
      return {
        label: label(item), detail: detail(item), icon: icon(item), enabled: true,
        selected: !!selected(item), indent: 0,
      };
    },
    activate(event) {
      const rows = rowsFor();
      const index = rowIndex(event);
      if (index != null && rows[index]) activate(rows[index]);
    },
    select() {},
  });
  return {
    setCount(count) { native.setCount(count); },
    refresh() { native.refresh(); },
    updateRow(index) { native.updateRow(index); },
    selection() { return native.selection(); },
    scrollTo(index) { native.scrollTo(index); },
  };
}
const keyView = makeList('key_list', () => keyRows,
  item => tr('[KEY]') + ' ' + (item.name || item.path || '\\'), item => item.path || '',
  () => 'directory', item => browse(item.path), item => item.path === curKey);
const valueView = makeList('value_list', () => valueRows,
  item => item.name || tr('(Default)'), item => (item.type || 'REG_NONE') + '  ' + (item.text || ''),
  () => 'file', item => selectValue(item.name || ''), item => item.name === selectedValue);
const searchView = makeList('search_list', () => searchRows,
  item => item.kind === 'value' ? tr('[VALUE]') + ' ' + (item.name || tr('(Default)')) : tr('[KEY]') + ' ' + (item.path || ''),
  item => item.kind === 'value' ? (item.path || '') + '  ' + (item.type || '') + '  ' + (item.text || '') : (item.path || ''),
  item => item.kind === 'value' ? 'file' : 'directory',
  item => { browse(item.path || '\\'); if (item.kind === 'value') selectValue(item.name || ''); },
  () => false);

function clearEditor() {
  selectedValue = null;
  valueBaseline = null;
  setText(valueTitle, tr('Select a value to edit'));
  setText(valueName, '');
  setText(valueType, 'REG_SZ');
  setText(valueText, '');
  ui.visible(valueBaseLabel, false);
  ui.visible(valueBase, false);
  ui.value(valueBase, 1);
  setText(valueNewName, '');
}

function showPermission() {
  if (!curHive) { setText(permissionLbl, ''); return; }
  try {
    const p = sys.call('reg.permissions', curHive) || {};
    setText(permissionLbl, tr('Read') + ': ' + (p.readable ? tr('yes') : tr('no')) +
      ' | ' + tr('Write') + ': ' + (p.writable ? tr('yes') : tr('no')));
  } catch (e) { setText(permissionLbl, tr('Permission information unavailable')); }
}

function renderList(data) {
  const children = data && Array.isArray(data.subkeys) ? data.subkeys : [];
  valueRows = data && Array.isArray(data.values) ? data.values : [];
  keyRows = [{name: curKey, path: curKey}];
  for (let i = 0; i < children.length; i++)
    keyRows.push({name: String(children[i]), path: joinKey(curKey, String(children[i]))});
  updateList(keyView, keyRows.length);
  updateList(valueView, valueRows.length);
  setText(statusLbl, curKey + ' (' + children.length + ' keys, ' + valueRows.length + ' values)');
  setText(keyTitle, tr('Current key') + ': ' + curKey);
  setText(keyNewPath, curKey);
  clearEditor();
  showPermission();
}

function browse(path) {
  if (!curHive) return;
  const next = path || '\\';
  try {
    const data = sys.call('reg.list', curHive, next);
    curKey = next;
    renderList(data);
  } catch (e) { fail('Cannot read registry key'); }
}

function openHive(path) {
  const file = path || getText(hivePath);
  if (!safePath(file)) { fail('Enter a valid hive path first'); return; }
  try {
    const data = sys.call('reg.list', file, '\\');
    curHive = file;
    curKey = '\\';
    setText(hivePath, file);
    ui.visible(valueCard, true);
    ui.visible(keyCard, true);
    renderList(data);
    notice('Hive opened', 1400);
  } catch (e) { fail('Cannot open hive; the previous hive remains open'); }
}

function selectValue(name) {
  try {
    const item = sys.call('reg.value', curHive, curKey, name);
    selectedValue = name;
    valueBaseline = {
      name, type: item.type || 'REG_NONE', text: item.text || '', base: 1,
    };
    setText(valueTitle, (name || tr('(Default)')) + ' @ ' + curKey);
    setText(valueName, name);
    setText(valueType, item.type || 'REG_NONE');
    setText(valueText, item.text || '');
    setText(valueNewName, name);
    const numeric = item.type === 'REG_DWORD' || item.type === 'REG_DWORD_BIG_ENDIAN' || item.type === 'REG_QWORD';
    ui.visible(valueBaseLabel, numeric);
    ui.visible(valueBase, numeric);
    ui.value(valueBase, 1);
    ui.visible(valueCard, true);
    const index = valueRows.findIndex(item => item.name === name);
    if (index >= 0) valueView.updateRow(index);
  } catch (e) { fail('Cannot read registry value'); }
}

function apply(operation, options) {
  if (!curHive) { fail('Open a hive first'); return false; }
  try { sys.call('reg.apply', curHive, operation, options || {}); return true; }
  catch (e) { fail('Registry operation failed; the original hive was preserved'); return false; }
}

function showDialog(options, callback) {
  if (dialogOpen) return false;
  dialogOpen = true;
  try {
    ui.dialog(options, result => { dialogOpen = false; callback(result || {}); });
    return true;
  } catch (e) {
    dialogOpen = false;
    fail('Cannot open dialog');
    return false;
  }
}

function editDialog(title, fields, callback) {
  showDialog({title: tr(title), fields, actions: [
    {id: 'save', label: tr('Save'), kind: 'filled'},
    {id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
  ]}, result => { if (result.id === 'save') callback(result.values || {}); });
}

function search() {
  const event = arguments[0];
  const query = getText(searchInput);
  if (!curHive || !query) {
    if (!event || event.trigger !== 'value_changed') fail('Open a hive and enter search text');
    return;
  }
  try {
    searchRows = sys.call('reg.search', curHive, query) || [];
    ui.visible(searchCard, true);
    setText(searchTitle, tr('Search results') + ': ' + searchRows.length);
    updateList(searchView, searchRows.length);
    setText(statusLbl, tr('Search complete') + ': ' + searchRows.length);
  } catch (e) { fail('Search failed; the hive was not changed'); }
}

function saveValue() {
  const name = getText(valueName);
  const type = getText(valueType).toUpperCase();
  const bases = ['octal', 'decimal', 'hexadecimal'];
  const base = bases[Number(ui.value(valueBase))] || 'decimal';
  if (apply('set-value', {key: curKey, name, type, text: getText(valueText), base})) {
    browse(curKey); notice('Value saved', 1400);
  }
}

function deleteWithConfirm(callback) {
  showDialog({title: tr('Confirm deletion'), text: tr('This change is destructive and cannot be undone.'), actions: [
    {id: 'delete', label: tr('Delete'), kind: 'danger'},
    {id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
  ]}, result => { if (result.id === 'delete') callback(); });
}

function editorDirty() {
  if (getText(hivePath) !== curHive) return true;
  if (!valueBaseline) return false;
  return getText(valueName) !== valueBaseline.name ||
    getText(valueType).toUpperCase() !== valueBaseline.type ||
    getText(valueText) !== valueBaseline.text ||
    getText(valueNewName) !== valueBaseline.name ||
    Number(ui.value(valueBase)) !== valueBaseline.base;
}

function discardDraft() {
  valueBaseline = null;
  selectedValue = null;
}

function askDiscard(callback) {
  return showDialog({title: tr('Discard changes?'), actions: [
    {id: 'cancel', label: tr('Keep editing'), kind: 'cancel'},
    {id: 'discard', label: tr('Discard'), kind: 'danger'},
  ]}, result => { if (result.id === 'discard') callback(); });
}

function requestHive(path) {
  if (!safePath(path)) { fail('Invalid hive path'); return; }
  if (!editorDirty()) { openHive(path); return; }
  if (dialogOpen) return;
  pendingOpen = path;
  if (!askDiscard(() => {
    const next = pendingOpen;
    pendingOpen = null;
    discardDraft();
    openHive(next);
  })) pendingOpen = null;
}

function openArgs(args) {
  const path = fileArgument(args);
  if (path === null) return;
  if (path === false) { fail('Invalid hive path argument'); return; }
  requestHive(path);
}

function saveDraft() {
  hiddenDraft = {
    hive: getText(hivePath), prefix: getText(prefixInput), file: getText(registryFile),
    name: getText(valueName), type: getText(valueType), text: getText(valueText),
    newName: getText(valueNewName), search: getText(searchInput),
  };
}

function restoreDraft() {
  if (!hiddenDraft) return;
  setText(hivePath, hiddenDraft.hive);
  setText(prefixInput, hiddenDraft.prefix);
  setText(registryFile, hiddenDraft.file);
  setText(valueName, hiddenDraft.name);
  setText(valueType, hiddenDraft.type);
  setText(valueText, hiddenDraft.text);
  setText(valueNewName, hiddenDraft.newName);
  setText(searchInput, hiddenDraft.search);
  hiddenDraft = null;
}

ui.on('on_open', () => requestHive(getText(hivePath)));
ui.on('key_list_activate', event => {
  const index = Number(event && event.user_data);
  if (keyRows[index]) browse(keyRows[index].path);
});
ui.on('value_list_activate', event => {
  const index = Number(event && event.user_data);
  if (valueRows[index]) selectValue(valueRows[index].name || '');
});
ui.on('search_list_activate', event => {
  const item = searchRows[Number(event && event.user_data)];
  if (item) { browse(item.path || '\\'); if (item.kind === 'value') selectValue(item.name || ''); }
});
ui.on('on_refresh', () => { if (curHive) browse(curKey); });
ui.on('on_up', () => {
  if (!curHive || curKey === '\\') return;
  const index = curKey.lastIndexOf('\\');
  browse(index <= 0 ? '\\' : curKey.slice(0, index));
});
ui.on('on_new_key', () => editDialog('New key', [
  {name: 'path', label: tr('Key path'), value: curKey + '\\'},
], values => { if (apply('mkdir', {key: values.path})) { browse(curKey); notice('Key created'); } }));
ui.on('on_new_value', () => editDialog('New value', [
  {name: 'name', label: tr('Value name'), value: ''},
  {name: 'text', label: tr('Value'), value: ''},
], values => { if (apply('set-value', {key: curKey, name: values.name || '', type: 'REG_SZ', text: values.text || ''})) { browse(curKey); notice('Value created'); } }));
ui.on('on_save_value', saveValue);
ui.on('on_rename_value', () => {
  const oldName = selectedValue == null ? getText(valueName) : selectedValue;
  const newName = getText(valueNewName);
  if (apply('rename-value', {key: curKey, name: oldName, new_name: newName})) { browse(curKey); notice('Value renamed'); }
});
ui.on('on_delete_value', () => {
  if (selectedValue == null) { fail('Select a value first'); return; }
  const key = curKey;
  const name = selectedValue;
  deleteWithConfirm(() => { if (apply('delete-value', {key, name})) { browse(key); notice('Value deleted'); } });
});
ui.on('on_rename_key', () => {
  const newPath = getText(keyNewPath);
  if (!newPath || newPath === curKey || curKey === '\\') { fail('Enter a different key path'); return; }
  if (apply('rename-key', {key: curKey, new_path: newPath})) { curKey = newPath; browse(curKey); notice('Key renamed'); }
});
ui.on('on_delete_key', () => {
  if (!curHive || curKey === '\\') { fail('The root key cannot be deleted'); return; }
  const key = curKey;
  const i = key.lastIndexOf('\\');
  const parent = i <= 0 ? '\\' : key.slice(0, i);
  deleteWithConfirm(() => { if (apply('delete-key', {key})) { curKey = parent; browse(parent); notice('Key deleted'); } });
});
ui.on('on_import', () => editDialog('Import registry file', [
  {name: 'file', label: tr('Registry file'), value: getText(registryFile)},
  {name: 'prefix', label: tr('Registry prefix'), value: getText(prefixInput)},
], values => { if (apply('import', {file: values.file, key: curKey, prefix: values.prefix || ''})) { browse(curKey); notice('Registry file imported'); } }));
ui.on('on_export', () => editDialog('Export registry file', [
  {name: 'file', label: tr('Registry file'), value: getText(registryFile)},
  {name: 'prefix', label: tr('Registry prefix'), value: getText(prefixInput)},
], values => { if (apply('export', {file: values.file, key: curKey, prefix: values.prefix || ''})) { setText(registryFile, values.file); notice('Registry file exported'); } }));
ui.on('on_search', search);
ui.on('on_clear_search', () => { setText(searchInput, ''); searchRows = []; updateList(searchView, 0); ui.visible(searchCard, false); });

ui.a11y(ui.find('btn_open'), {label: tr('Open Hive'), role: 'button', state: 'enabled'});
ui.shortcut('Ctrl+F', () => ui.focus(searchInput));
ui.shortcut('Ctrl+S', saveValue);
ui.keys(searchInput, event => {
  if (event && event.value === 1 && event.code === 'Enter') search();
});
app.on('visible', restoreDraft);
app.on('hidden', saveDraft);
app.on('close', function() {
  if (!editorDirty() || dialogOpen) return true;
  if (!askingClose) {
    askingClose = true;
    if (!askDiscard(() => { askingClose = false; discardDraft(); curHive = ''; keyRows = []; valueRows = []; searchRows = []; ui.close(); }))
      askingClose = false;
  }
  return false;
});
app.on('newargs', openArgs);

ui.visible(valueCard, false);
ui.visible(keyCard, false);
ui.visible(searchCard, false);
setText(registryFile, '');
ui.options(valueBase, tr('Octal') + '\n' + tr('Decimal') + '\n' + tr('Hexadecimal'));
ui.value(valueBase, 1);
openArgs(app.args());
