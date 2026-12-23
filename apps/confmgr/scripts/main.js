// SPDX-License-Identifier: LGPL-3.0-or-later
// Config Manager — XML + JS + the shared configuration model.

sys.import('/scripts/prelude.js');

const Ui = typeof ui === 'object' ? ui : null;
const App = typeof app === 'object' ? app : null;
const translate = typeof tr === 'function' ? tr : function (text) { return text; };
const T = translate;

function find(name) { return Ui ? Ui.find(name) : sys.call('ui.find', name); }
function setText(handle, value) {
  return Ui ? Ui.text(handle, String(value == null ? '' : value)) :
    sys.call('ui.text', handle, String(value == null ? '' : value));
}
function getText(handle) { return Ui ? Ui.text(handle) : sys.call('ui.text', handle); }
function clear(handle) { return Ui ? Ui.clear(handle) : sys.call('ui.clear', handle); }
function on(name, callback) { return Ui ? Ui.on(name, callback) : sys.call('ui.on', name, callback); }
function create(parent, kind, name) { return Ui ? Ui.create(parent, kind, name) : sys.call('ui.create', parent, kind, name); }
function listen(handle, trigger, callback, data) {
  return Ui ? Ui.listen(handle, trigger, callback, data) : sys.call('ui.listen', handle, trigger, callback, data);
}
function snackbar(text, timeout) { return Ui ? Ui.snackbar(T(text), timeout) : sys.call('ui.snackbar', T(text), timeout); }
function a11y(handle, label) {
  if (Ui && Ui.a11y) Ui.a11y(handle, { label: T(label), role: 'listitem' });
}
function callNative(name) {
  return sys.call.apply(sys, [name].concat(Array.prototype.slice.call(arguments, 1)));
}
function errorText(error) {
  if (!error) return T('Unknown error');
  const number = error.errno || error.code;
  const message = error.message || String(error);
  return number ? message + ' (' + number + ')' : message;
}
function dialog(options, callback) {
  return Ui && Ui.dialog ? Ui.dialog(options, callback) : sys.call('ui.dialog', options, callback);
}
function dialogAction(result) { return result && (result.id || result.action || result.response); }
function dialogValues(result) { return result && (result.values || result.fields) || {}; }

const pathLabel = find('path_lbl');
const searchInput = find('search_input');
const namespaceButton = find('btn_ns');
const treeList = find('tree_list');
const statusLabel = find('status_lbl');
const keyInput = find('key_input');
const typeInput = find('type_input');
const valueInput = find('val_input');

let namespace = 'system';
let currentPath = '/';
let rows = [];
let selected = null;
let treeState = null;
let appVisible = true;

function parentPath(path) {
  if (!path || path === '/') return '/';
  const slash = path.lastIndexOf('/');
  return slash <= 0 ? '/' : path.slice(0, slash);
}

function indent(path) {
  if (!path || path === '/') return 0;
  return path.split('/').length - 2;
}

function rowData(row) {
  const marker = row.branch ? '[DIR] ' : (row.secret ? '[PROTECTED] ' : '');
  const detail = row.preview || row.kindName || '';
  return { label: marker + row.name + (row.branch ? '/' : ''), detail: detail,
    icon: row.branch ? 'directory' : (row.secret ? 'protected' : row.kindName),
    enabled: !row.unavailable, selected: selected && selected.path === row.path,
    indent: indent(row.path) };
}

function renderRows() {
  const query = String(getText(searchInput) || '').trim();
  try {
    rows = query ? callNative('cfg.rows', namespace, query) : callNative('cfg.list', namespace, currentPath);
  } catch (error) {
    rows = [];
    setText(statusLabel, T('Cannot list configuration') + ': ' + errorText(error));
    return;
  }
  const spec = {
    count: rows.length,
    bind: function (payload) {
      return rows[payload.index] ? rowData(rows[payload.index]) :
        { label: T('No entries'), enabled: false };
    },
    activate: function (payload) {
      const row = rows[payload.index];
      if (!row) return;
      if (row.branch) browse(row.path); else selectRow(row);
    },
    select: function (payload) {
      const row = rows[payload.index];
      if (row && !row.branch) selectRow(row);
    }
  };
  if (Ui && Ui.vlist) {
    if (!treeState) {
      treeState = { rows: rows, list: Ui.vlist(treeList, {
        count: rows.length,
        bind: function (payload) {
          return treeState.rows[payload.index] ? rowData(treeState.rows[payload.index]) :
            { label: T('No entries'), enabled: false };
        },
        activate: function (payload) {
          const row = treeState.rows[payload.index];
          if (!row) return;
          if (row.branch) browse(row.path); else selectRow(row);
        },
        select: function (payload) {
          const row = treeState.rows[payload.index];
          if (row && !row.branch) selectRow(row);
        }
      }) };
    } else {
      treeState.rows = rows;
      treeState.list.setCount(rows.length);
      treeState.list.refresh();
    }
  } else {
    clear(treeList);
    for (let i = 0; i < rows.length; i++) {
      const object = create(treeList, 'm3_list_item', 'config_' + i);
      const data = rowData(rows[i]);
      setText(object, data.label + (data.detail ? '  ' + data.detail : ''));
      listen(object, 'clicked', 'on_row', String(i));
      a11y(object, data.label);
    }
  }
  setText(pathLabel, namespace + ' : ' + currentPath + ' (' + rows.length + ')');
}

function valueText(value) {
  if (value === null || value === undefined) return value === null ? 'null' : '';
  return typeof value === 'string' ? value : JSON.stringify(value);
}

function valueKind(value) {
  if (value === null) return 'null';
  if (Array.isArray(value)) return 'list';
  if (typeof value === 'boolean') return 'boolean';
  if (typeof value === 'number') return Number.isInteger(value) ? 'integer' : 'number';
  if (typeof value === 'string') return 'string';
  return 'json';
}

function setEnabled(handle, enabled) {
  if (Ui && Ui.enabled) Ui.enabled(handle, enabled);
}

function selectRow(row) {
  selected = row;
  setText(keyInput, row.path);
  setText(typeInput, row.kindName || 'string');
  setText(valueInput, row.preview || '');
  if (row.secret) {
    setText(statusLabel, T('Protected key') + ': ' + row.path);
    setEnabled(valueInput, false);
  } else if (row.unavailable) {
    setText(statusLabel, T('(unavailable)') + ': ' + row.path);
    setEnabled(valueInput, false);
  } else {
    setText(statusLabel, row.path + ' [' + (row.kindName || '') + ']');
    setEnabled(valueInput, !!row.editable);
  }
  if (!row.secret && !row.branch) {
    try {
      const value = callNative('cfg.get', namespace, row.path);
      setText(typeInput, valueKind(value));
      setText(valueInput, valueText(value));
    } catch (error) {
      setText(statusLabel, T('Cannot read value') + ': ' + errorText(error));
    }
  }
  if (treeState && treeState.list) {
    const index = rows.indexOf(row);
    if (index >= 0) treeState.list.updateRow(index);
    treeState.list.selection();
  }
}

function browse(path) {
  currentPath = path || '/';
  selected = null;
  setText(keyInput, currentPath);
  setText(typeInput, 'directory');
  setText(valueInput, '');
  setEnabled(valueInput, false);
  setText(statusLabel, T('Select an entry'));
  renderRows();
}

function reload() {
  try {
    const state = callNative('cfg.status');
    namespace = state.namespace || namespace;
    setText(namespaceButton, namespace);
  } catch (error) {}
  renderRows();
}

function saveSelected() {
  if (!selected || selected.branch || selected.secret) {
    setText(statusLabel, T('This key cannot be edited'));
    return;
  }
  try {
    callNative('cfg.set', namespace, selected.path, String(getText(typeInput) || selected.kindName),
      String(getText(valueInput) == null ? '' : getText(valueInput)));
    snackbar('Configuration saved', 1600);
    reload();
  } catch (error) {
    setText(statusLabel, T('Invalid value') + ': ' + errorText(error));
  }
}

function editSelected() {
  if (!selected || selected.branch || selected.secret) {
    setText(statusLabel, T('This key cannot be edited'));
    return;
  }
  dialog({
    title: T('Edit value'), text: selected.path,
    fields: [
      { name: 'type', label: T('Type'), value: getText(typeInput) || 'string', kind: 'select',
        options: ['boolean', 'integer', 'number', 'string', 'list'] },
      { name: 'value', label: T('Value'), value: getText(valueInput) || '', kind: 'text' }
    ],
    actions: [{ id: 'cancel', label: T('Cancel'), kind: 'cancel' },
      { id: 'save', label: T('Save'), kind: 'primary' }]
  }, function (result) {
    if (dialogAction(result) !== 'save') return;
    const values = dialogValues(result);
    setText(typeInput, values.type || 'string');
    setText(valueInput, values.value == null ? '' : values.value);
    saveSelected();
  });
}

function addEntry() {
  dialog({
    title: T('Add key'), text: namespace + ' : ' + currentPath,
    fields: [
      { name: 'name', label: T('Name'), value: '', validate: function (value) {
        return value && value.indexOf('/') < 0 && value !== '.' && value !== '..' ? '' : T('Invalid key name');
      } },
      { name: 'kind', label: T('Type'), value: 'string', kind: 'select',
        options: ['boolean', 'integer', 'number', 'string', 'list'] },
      { name: 'value', label: T('Value'), value: '', kind: 'text' }
    ],
    actions: [{ id: 'cancel', label: T('Cancel'), kind: 'cancel' },
      { id: 'add', label: T('Add'), kind: 'primary' }]
  }, function (result) {
    if (dialogAction(result) !== 'add') return;
    const values = dialogValues(result);
    try {
      callNative('cfg.add', namespace, currentPath, String(values.name || ''),
        String(values.kind || 'string'), String(values.value == null ? '' : values.value));
      snackbar('Key added', 1600);
      reload();
    } catch (error) {
      setText(statusLabel, T('Add failed') + ': ' + errorText(error));
    }
  });
}

function deleteSelected() {
  if (!selected || selected.path === '/' || selected.secret) {
    setText(statusLabel, T('This key cannot be deleted'));
    return;
  }
  dialog({
    title: T('Delete key'), text: selected.path + '\n' + T('This cannot be undone.'),
    actions: [{ id: 'cancel', label: T('Cancel'), kind: 'cancel' },
      { id: 'delete', label: T('Delete'), kind: 'danger' }]
  }, function (result) {
    if (dialogAction(result) !== 'delete') return;
    try {
      callNative('cfg.delete', namespace, selected.path);
      selected = null;
      snackbar('Key deleted', 1600);
      reload();
    } catch (error) {
      setText(statusLabel, T('Delete failed') + ': ' + errorText(error));
    }
  });
}

function importText() {
  dialog({
    title: T('Import configuration'), text: namespace + ' : ' + currentPath,
    fields: [
      { name: 'format', label: T('Format'), value: 'json', kind: 'select', options: ['json'] },
      { name: 'text', label: T('JSON object'), value: '{}', kind: 'text', validate: function (value) {
        return value && value.charAt(0) === '{' ? '' : T('JSON object expected');
      } }
    ],
    actions: [{ id: 'cancel', label: T('Cancel'), kind: 'cancel' },
      { id: 'import', label: T('Import'), kind: 'primary' }]
  }, function (result) {
    if (dialogAction(result) !== 'import') return;
    const values = dialogValues(result);
    try {
      callNative('cfg.import', namespace, currentPath, String(values.format || 'json'), String(values.text || '{}'));
      snackbar('Configuration imported', 1600);
      reload();
    } catch (error) {
      setText(statusLabel, T('Import failed') + ': ' + errorText(error));
    }
  });
}

function fileAction(kind) {
  const isLoad = kind === 'load';
  dialog({
    title: isLoad ? T('Load configuration file') : T('Save configuration file'),
    text: isLoad ? T('Select a JSON file and its destination.') : T('Export a configuration node to a JSON file.'),
    fields: [
      { name: 'path', label: isLoad ? T('Destination') : T('Node path'), value: currentPath },
      { name: 'file', label: T('File path'), value: '', validate: function (value) {
        return value && value.charAt(0) === '/' ? '' : T('Enter an absolute file path');
      } }
    ],
    actions: [{ id: 'cancel', label: T('Cancel'), kind: 'cancel' },
      { id: kind, label: isLoad ? T('Load') : T('Save'), kind: 'primary' }]
  }, function (result) {
    if (dialogAction(result) !== kind) return;
    const values = dialogValues(result);
    try {
      if (isLoad) callNative('cfg.load', namespace, String(values.path || '/'), String(values.file || ''));
      else callNative('cfg.save', namespace, String(values.path || currentPath), String(values.file || ''));
      snackbar(isLoad ? 'Configuration loaded' : 'Configuration saved', 1600);
      reload();
    } catch (error) {
      setText(statusLabel, (isLoad ? T('Load file failed') : T('Save file failed')) + ': ' + errorText(error));
    }
  });
}

function namespaceMenu() {
  let names;
  try { names = callNative('cfg.namespaces'); } catch (error) {
    setText(statusLabel, T('Cannot list namespaces') + ': ' + errorText(error));
    return;
  }
  const items = [];
  if (Array.isArray(names)) {
    for (let i = 0; i < names.length; i++) items.push({ id: String(names[i]), label: String(names[i]), enabled: true });
  } else if (names && typeof names === 'object') {
    Object.keys(names).forEach(function (name) { items.push({ id: name, label: name, enabled: true }); });
  }
  if (!items.length) items.push({ id: 'system', label: 'system', enabled: true });
  if (Ui && Ui.sheet) {
    Ui.sheet({ title: T('Namespace'), items: items }, function (result) {
      if (result && result.id) {
        namespace = result.id;
        currentPath = '/';
        reload();
      }
    });
  }
}

function fileMenu() {
  if (Ui && Ui.sheet) {
    Ui.sheet({ title: T('More actions'), items: [
      { id: 'import', label: T('Import'), enabled: true },
      { id: 'load', label: T('Load file'), enabled: true },
      { id: 'save', label: T('Save file'), enabled: true }
    ] }, function (result) {
      if (!result) return;
      if (result.id === 'import') importText();
      else if (result.id === 'load') fileAction('load');
      else if (result.id === 'save') fileAction('save');
    });
  } else importText();
}

on('on_ns_menu', namespaceMenu);
on('on_up', function () { browse(parentPath(currentPath)); });
on('on_refresh', function () { reload(); snackbar('Configuration refreshed', 1400); });
on('on_add', addEntry);
on('on_delete', deleteSelected);
on('on_edit', editSelected);
on('on_save', saveSelected);
on('on_file_menu', fileMenu);
on('on_search', renderRows);
on('on_row', function (event) {
  const row = rows[Number(event && event.user_data)];
  if (!row) return;
  if (row.branch) browse(row.path); else selectRow(row);
});

if (Ui && Ui.shortcut) {
  Ui.shortcut('Ctrl+S', saveSelected);
  Ui.shortcut('Ctrl+F', function () { if (Ui.focus) Ui.focus(searchInput); });
}
if (Ui && Ui.keys) {
  Ui.keys(searchInput, function (event) {
    if (event && event.code === 'Enter') renderRows();
  });
  Ui.keys(treeList, function (event) {
    if (event && event.code === 'Enter' && treeState && treeState.list) {
      const selection = treeState.list.selection();
      if (selection && rows[selection.index]) {
        if (rows[selection.index].branch) browse(rows[selection.index].path);
        else selectRow(rows[selection.index]);
      }
    }
  });
}
if (App && App.on) {
  App.on('hidden', function () { appVisible = false; });
  App.on('close', function () { appVisible = false; });
  App.on('visible', function () { appVisible = true; reload(); });
  App.on('newargs', function (args) {
    if (args && args.namespace) namespace = args.namespace;
    if (args && args.path) currentPath = args.path;
    reload();
  });
}
if (App && App.args) {
  const initialArgs = App.args();
  if (initialArgs && initialArgs.namespace) namespace = initialArgs.namespace;
  if (initialArgs && initialArgs.path) currentPath = initialArgs.path;
}

reload();
