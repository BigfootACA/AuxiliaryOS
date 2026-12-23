// SPDX-License-Identifier: LGPL-3.0-or-later

const bridgeUi = {
  find: name => sys.call('ui.find', name),
  text: (handle, value) => value === undefined ? sys.call('ui.text', handle) : sys.call('ui.text', handle, value),
  visible: (handle, value) => sys.call('ui.visible', handle, value),
  snackbar: (message, duration) => sys.call('ui.snackbar', message, duration),
  focus: handle => sys.call('ui.focus', handle),
  on: (name, callback) => sys.call('ui.on', name, callback),
  listen: (...args) => sys.call('ui.listen', ...args),
  create: (...args) => sys.call('ui.create', ...args),
  clear: handle => sys.call('ui.clear', handle),
  vlist: (...args) => sys.call('ui.vlist', ...args),
  vlistSetCount: (handle, count) => sys.call('ui.vlist.setCount', handle, count),
  vlistRefresh: handle => sys.call('ui.vlist.refresh', handle),
  dialog: (options, callback) => {
    try { return sys.call('ui.dialog', options, callback); }
    catch (e) {
      const clean = JSON.parse(JSON.stringify(options, (key, value) => typeof value === 'function' ? undefined : value));
      return sys.call('ui.dialog', clean, callback);
    }
  },
  a11y: (...args) => { try { return sys.call('ui.a11y', ...args); } catch (e) { return null; } },
  shortcut: (...args) => { try { return sys.call('ui.shortcut', ...args); } catch (e) { return null; } },
  keys: (...args) => { try { return sys.call('ui.keys', ...args); } catch (e) { return null; } },
};

(function(ui) {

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
const valueNewName = ui.find('value_new_name');
const keyTitle = ui.find('key_title');
const keyNewPath = ui.find('key_new_path');
const searchTitle = ui.find('search_title');

let curHive = '';
let curKey = '\\';
let selectedValue = null;
let keyRows = [];
let valueRows = [];
let searchRows = [];
let visible = true;

function makeList(name, rows, label, detail, activate) {
  const container = ui.find(name);
  let native = null;
  try {
    native = ui.vlist(container, {
      count: 0,
      bind(row) {
        const item = rows[typeof row === 'number' ? row : row.index] || {};
        return {label: label(item), detail: detail(item)};
      },
      activate(event) {
        const index = event && event.index;
        if (index != null && rows[index]) activate(rows[index]);
      },
    });
  } catch (e) {
    native = null;
  }
  return {
    setCount(count) {
      if (native) {
        try { ui.vlistSetCount(native, count); return; } catch (e) { native = null; }
      }
      ui.clear(container);
      for (let i = 0; i < count; i++) {
        const item = rows[i] || {};
        const row = ui.create(container, 'm3_list_item', name + '_' + i);
        ui.text(row, label(item) + '  ' + detail(item));
        ui.listen(row, 'clicked', name + '_activate', String(i));
      }
    },
    refresh() { if (native) { try { ui.vlistRefresh(native); return; } catch (e) { native = null; } } },
    activate,
  };
}
const keyView = makeList('key_list', keyRows,
  item => '[KEY] ' + (item.name || item.path || '\\'), item => item.path || '', item => browse(item.path));
const valueView = makeList('value_list', valueRows,
  item => item.name || '(Default)', item => (item.type || 'REG_NONE') + '  ' + (item.text || ''), item => selectValue(item.name || ''));
const searchView = makeList('search_list', searchRows,
  item => item.kind === 'value' ? '[VALUE] ' + (item.name || '(Default)') : '[KEY] ' + (item.path || ''),
  item => item.kind === 'value' ? (item.path || '') + '  ' + (item.type || '') + '  ' + (item.text || '') : (item.path || ''),
  item => { browse(item.path || '\\'); if (item.kind === 'value') selectValue(item.name || ''); });

function T(text) { return typeof tr === 'function' ? tr(text) : text; }
function getText(handle) { return ui.text(handle) || ''; }
function setText(handle, value) { ui.text(handle, value == null ? '' : String(value)); }
function notice(message, duration) { ui.snackbar(T(message), duration || 1800); }
function fail(message) { setText(statusLbl, T(message)); notice(message, 2200); }
function joinKey(parent, child) {
  return !parent || parent === '\\' ? '\\' + child : parent.replace(/\\+$/, '') + '\\' + child;
}
function rowIndex(row) { return typeof row === 'number' ? row : row.index; }
function updateList(view, count) {
  view.setCount(count);
  view.refresh();
}

function clearEditor() {
  selectedValue = null;
  setText(valueTitle, T('Select a value to edit'));
  setText(valueName, '');
  setText(valueType, 'REG_SZ');
  setText(valueText, '');
  setText(valueNewName, '');
}

function showPermission() {
  if (!curHive) { setText(permissionLbl, ''); return; }
  try {
    const p = sys.call('reg.permissions', curHive) || {};
    setText(permissionLbl, T('Read') + ': ' + (p.readable ? T('yes') : T('no')) +
      ' | ' + T('Write') + ': ' + (p.writable ? T('yes') : T('no')));
  } catch (e) { setText(permissionLbl, T('Permission information unavailable')); }
}

function renderList(data) {
  const children = data && Array.isArray(data.subkeys) ? data.subkeys : [];
  valueRows = data && Array.isArray(data.values) ? data.values : [];
  keyRows = [{name: curKey, path: curKey}];
  for (let i = 0; i < children.length; i++) keyRows.push({name: String(children[i]), path: joinKey(curKey, String(children[i]))});
  updateList(keyView, keyRows.length);
  updateList(valueView, valueRows.length);
  setText(statusLbl, curKey + ' (' + children.length + ' keys, ' + valueRows.length + ' values)');
  setText(keyTitle, T('Current key') + ': ' + curKey);
  setText(keyNewPath, curKey);
  clearEditor();
  showPermission();
}

function browse(path) {
  if (!curHive) return;
  try {
    const data = sys.call('reg.list', curHive, path || '\\');
    curKey = path || '\\';
    renderList(data);
  } catch (e) { fail('Cannot read registry key'); }
}

function openHive(path) {
  const file = path || getText(hivePath);
  if (!file) { fail('Enter a hive path first'); return; }
  try {
    const data = sys.call('reg.list', file, '\\');
    curHive = file;
    curKey = '\\';
    ui.visible(valueCard, true);
    ui.visible(keyCard, true);
    renderList(data);
    notice('Hive opened', 1400);
  } catch (e) { curHive = ''; fail('Cannot open hive; no changes were made'); }
}

function selectValue(name) {
  try {
    const item = sys.call('reg.value', curHive, curKey, name);
    selectedValue = name;
    setText(valueTitle, (name || T('(Default)')) + ' @ ' + curKey);
    setText(valueName, name);
    setText(valueType, item.type || 'REG_NONE');
    setText(valueText, item.text || '');
    setText(valueNewName, name);
    ui.visible(valueCard, true);
  } catch (e) { fail('Cannot read registry value'); }
}

function apply(operation, options) {
  if (!curHive) { fail('Open a hive first'); return false; }
  try { sys.call('reg.apply', curHive, operation, options || {}); return true; }
  catch (e) { fail('Registry operation failed; the original hive was preserved'); return false; }
}

function editDialog(title, fields, callback) {
  ui.dialog({title: T(title), fields, actions: [
    {id: 'save', label: T('Save'), kind: 'filled'},
    {id: 'cancel', label: T('Cancel'), kind: 'text'},
  ]}, result => { if (result && (result.id === 'save' || result.id === 'accept')) callback(result.values || {}); });
}

function search() {
  const query = getText(searchInput);
  if (!curHive || !query) { fail('Open a hive and enter search text'); return; }
  try {
    searchRows = sys.call('reg.search', curHive, query) || [];
    ui.visible(searchCard, true);
    setText(searchTitle, T('Search results') + ': ' + searchRows.length);
    updateList(searchView, searchRows.length);
    setText(statusLbl, T('Search complete') + ': ' + searchRows.length);
  } catch (e) { fail('Search failed; the hive was not changed'); }
}

function saveValue() {
  const name = getText(valueName);
  const type = getText(valueType).toUpperCase();
  if (apply('set-value', {key: curKey, name, type, text: getText(valueText)})) {
    browse(curKey); notice('Value saved', 1400);
  }
}

function deleteWithConfirm(kind, callback) {
  ui.dialog({title: T('Confirm deletion'), text: T('This change is destructive and cannot be undone.'), actions: [
    {id: 'delete', label: T('Delete'), kind: 'filled'},
    {id: 'cancel', label: T('Cancel'), kind: 'text'},
  ]}, result => { if (result && (result.id === 'delete' || result.id === 'accept')) callback(); });
}

ui.on('on_open', () => openHive());
ui.on('key_list_activate', event => { const index = Number(event && event.user_data); if (keyRows[index]) browse(keyRows[index].path); });
ui.on('value_list_activate', event => { const index = Number(event && event.user_data); if (valueRows[index]) selectValue(valueRows[index].name || ''); });
ui.on('search_list_activate', event => { const item = searchRows[Number(event && event.user_data)]; if (item) { browse(item.path || '\\'); if (item.kind === 'value') selectValue(item.name || ''); } });
ui.on('on_refresh', () => { if (curHive) browse(curKey); });
ui.on('on_up', () => {
  if (!curHive || curKey === '\\') return;
  const index = curKey.lastIndexOf('\\');
  browse(index <= 0 ? '\\' : curKey.slice(0, index));
});
ui.on('on_new_key', () => editDialog('New key', [
  {name: 'path', label: T('Key path'), value: curKey + '\\'},
], values => { if (apply('mkdir', {key: values.path})) { browse(curKey); notice('Key created'); } }));
ui.on('on_new_value', () => editDialog('New value', [
  {name: 'name', label: T('Value name'), value: ''},
  {name: 'type', label: T('Value type'), value: 'REG_SZ'},
  {name: 'text', label: T('Value'), value: ''},
], values => { if (apply('set-value', {key: curKey, name: values.name || '', type: values.type, text: values.text || ''})) { browse(curKey); notice('Value created'); } }));
ui.on('on_save_value', saveValue);
ui.on('on_rename_value', () => {
  const oldName = selectedValue == null ? getText(valueName) : selectedValue;
  const newName = getText(valueNewName);
  if (!newName && newName !== '') { fail('Enter a new value name'); return; }
  if (apply('rename-value', {key: curKey, name: oldName, new_name: newName})) { browse(curKey); notice('Value renamed'); }
});
ui.on('on_delete_value', () => {
  if (selectedValue == null) { fail('Select a value first'); return; }
  deleteWithConfirm('value', () => { if (apply('delete-value', {key: curKey, name: selectedValue})) { browse(curKey); notice('Value deleted'); } });
});
ui.on('on_rename_key', () => {
  const newPath = getText(keyNewPath);
  if (!newPath || newPath === curKey || curKey === '\\') { fail('Enter a different key path'); return; }
  if (apply('rename-key', {key: curKey, new_path: newPath})) { curKey = newPath; browse(curKey); notice('Key renamed'); }
});
ui.on('on_delete_key', () => {
  if (!curHive || curKey === '\\') { fail('The root key cannot be deleted'); return; }
  deleteWithConfirm('key', () => { if (apply('delete-key', {key: curKey})) { const i = curKey.lastIndexOf('\\'); curKey = i <= 0 ? '\\' : curKey.slice(0, i); browse(curKey); notice('Key deleted'); } });
});
ui.on('on_import', () => editDialog('Import registry file', [
  {name: 'file', label: T('Registry file'), value: getText(registryFile)},
  {name: 'prefix', label: T('Registry prefix'), value: getText(prefixInput)},
], values => { if (apply('import', {file: values.file, key: curKey, prefix: values.prefix || ''})) { browse(curKey); notice('Registry file imported'); } }));
ui.on('on_export', () => editDialog('Export registry file', [
  {name: 'file', label: T('Registry file'), value: getText(registryFile)},
  {name: 'prefix', label: T('Registry prefix'), value: getText(prefixInput)},
], values => { if (apply('export', {file: values.file, key: curKey, prefix: values.prefix || ''})) { setText(registryFile, values.file); notice('Registry file exported'); } }));
ui.on('on_search', search);
ui.on('on_clear_search', () => { setText(searchInput, ''); searchRows = []; updateList(searchView, 0); ui.visible(searchCard, false); });

ui.a11y(ui.find('btn_open'), {label: T('Open Hive'), role: 'button', state: 'enabled'});
ui.shortcut('Ctrl+F', () => ui.focus(searchInput));
ui.shortcut('Ctrl+S', saveValue);
ui.keys(searchInput, event => { if (event && event.value === 'Enter' && !event.repeat) search(); });
if (typeof app !== 'undefined' && app.on) {
  app.on('visible', () => { visible = true; });
  app.on('hidden', () => { visible = false; });
  app.on('close', () => true);
  app.on('newargs', args => { if (args && args.length) openHive(args[0]); });
}

ui.visible(valueCard, false);
ui.visible(keyCard, false);
ui.visible(searchCard, false);
setText(registryFile, '/tmp/registry-export.reg');
})(bridgeUi);
