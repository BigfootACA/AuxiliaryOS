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

const pathInput = ui.find('bcd_path');
const statusLbl = ui.find('status_lbl');
const detailTitle = ui.find('detail_title');
const detailType = ui.find('detail_type');
const detailDescription = ui.find('detail_description');
const detailPath = ui.find('detail_path');
const detailDevice = ui.find('detail_device');
const detailElements = ui.find('detail_elements');

let storePath = '/efi/EFI/Microsoft/Boot/BCD';
let objects = [];
let order = [];
let bootInfo = {};
let selectedKey = '';
let selectedDetail = null;
let visible = true;

function makeObjectList() {
  const container = ui.find('obj_list');
  let native = null;
  try {
    native = ui.vlist(container, {
      count: 0,
      bind(row) {
        const item = objects[typeof row === 'number' ? row : row.index] || {};
        return {label: (item.description || item.key || 'Object') + (item.key === selectedKey ? ' *' : ''), detail: (item.type_name || '') + '  ' + (item.key || '')};
      },
      activate(event) { const index = event && event.index; if (index != null && objects[index]) selectObject(objects[index].key); },
      select(event) { const index = event && event.index; if (index != null && objects[index]) selectObject(objects[index].key); },
    });
  } catch (e) { native = null; }
  return {
    setCount(count) {
      if (native) { try { ui.vlistSetCount(native, count); return; } catch (e) { native = null; } }
      ui.clear(container);
      for (let i = 0; i < count; i++) {
        const item = objects[i] || {};
        const row = ui.create(container, 'm3_list_item', 'object_' + i);
        ui.text(row, (item.description || item.key || 'Object') + '  [' + (item.type_name || '') + ']');
        ui.listen(row, 'clicked', 'object_activate', String(i));
      }
    },
    refresh() { if (native) { try { ui.vlistRefresh(native); } catch (e) { native = null; } } },
  };
}
const objectView = makeObjectList();

function T(text) { return typeof tr === 'function' ? tr(text) : text; }
function getText(handle) { return ui.text(handle) || ''; }
function setText(handle, value) { ui.text(handle, value == null ? '' : String(value)); }
function notice(message, duration) { ui.snackbar(T(message), duration || 1800); }
function fail(message) { setText(statusLbl, T(message)); notice(message, 2200); }
function updateObjects() { objectView.setCount(objects.length); objectView.refresh(); }
function selectedObject() { return objects.find(item => item.key === selectedKey) || null; }

function listStore() {
  if (!storePath) return;
  try {
    const data = sys.call('bcd.list', storePath) || {};
    objects = Array.isArray(data.objects) ? data.objects : [];
    order = Array.isArray(data.order) ? data.order : [];
    bootInfo = data.info || {};
    const ordered = [];
    for (let i = 0; i < order.length; i++) {
      const item = objects.find(object => object.key === order[i]);
      if (item) ordered.push(item);
    }
    for (let i = 0; i < objects.length; i++) {
      if (!ordered.some(item => item.key === objects[i].key)) ordered.push(objects[i]);
    }
    objects = ordered;
    if (!selectedKey || !objects.some(item => item.key === selectedKey)) selectedKey = objects.length ? objects[0].key : '';
    updateObjects();
    setText(statusLbl, storePath + ' (' + objects.length + ' objects)');
    if (selectedKey) selectObject(selectedKey); else clearDetail();
  } catch (e) { objects = []; updateObjects(); fail('Cannot read BCD store; no changes were made'); }
}

function openStore(path) {
  const next = path || getText(pathInput);
  if (!next) { fail('Enter a BCD store path first'); return; }
  try {
    sys.call('bcd.list', next);
    storePath = next;
    setText(pathInput, next);
    listStore();
    notice('BCD store opened', 1400);
  } catch (e) { fail('Cannot open BCD store; the previous store remains open'); }
}

function clearDetail() {
  selectedDetail = null;
  setText(detailTitle, T('Select a boot entry'));
  setText(detailType, '');
  setText(detailDescription, '');
  setText(detailPath, '');
  setText(detailDevice, '');
  setText(detailElements, '');
}

function selectObject(key) {
  selectedKey = key;
  try {
    selectedDetail = sys.call('bcd.object', storePath, key);
    const detail = selectedDetail || {};
    const elements = Array.isArray(detail.elements) ? detail.elements : [];
    const pathElement = elements.find(item => item.type === 0x12000002);
    const deviceElement = elements.find(item => item.type === 0x11000001 || item.type === 0x21000001);
    setText(detailTitle, (detail.description || detail.key || 'Object'));
    setText(detailType, (detail.type_name || '') + '  ' + (detail.key || ''));
    setText(detailDescription, T('Description') + ': ' + (detail.description || T('Not set')));
    setText(detailPath, T('Path') + ': ' + (pathElement ? pathElement.text : T('Not set')));
    setText(detailDevice, T('Device') + ': ' + (deviceElement ? deviceElement.text : T('Not set')));
    setText(detailElements, T('Elements') + ': ' + elements.length);
    updateObjects();
  } catch (e) { fail('Cannot read the selected boot entry'); }
}

function apply(operation, options) {
  if (!storePath) { fail('Open a BCD store first'); return null; }
  try {
    const result = sys.call('bcd.apply', storePath, operation, options || {});
    listStore();
    if (result && result.key) selectedKey = result.key;
    return result;
  } catch (e) { fail('BCD operation failed; the original store was preserved'); return null; }
}

function dialog(title, fields, callback) {
  ui.dialog({title: T(title), fields, actions: [
    {id: 'save', label: T('Save'), kind: 'filled'},
    {id: 'cancel', label: T('Cancel'), kind: 'text'},
  ]}, result => { if (result && (result.id === 'save' || result.id === 'accept')) callback(result.values || {}); });
}

function confirmAction(title, callback) {
  ui.dialog({title: T(title), text: T('This change is destructive and cannot be undone.'), actions: [
    {id: 'delete', label: T('Delete'), kind: 'filled'},
    {id: 'cancel', label: T('Cancel'), kind: 'text'},
  ]}, result => { if (result && (result.id === 'delete' || result.id === 'accept')) callback(); });
}

ui.on('object_activate', event => { const item = objects[Number(event && event.user_data)]; if (item) selectObject(item.key); });
ui.on('on_open', () => dialog('Open BCD store', [
  {name: 'path', label: T('Store file'), value: getText(pathInput) || storePath},
], values => openStore(values.path)));
ui.on('on_refresh', listStore);
ui.on('on_add', () => dialog('New boot entry', [
  {name: 'description', label: T('Description'), value: T('New boot entry')},
  {name: 'type', label: T('Object type'), value: '0x10200003'},
], values => { if (apply('create', values)) notice('Boot entry created'); }));
ui.on('on_copy', () => {
  if (!selectedKey) { fail('Select a boot entry first'); return; }
  const item = selectedObject();
  dialog('Copy boot entry', [{name: 'description', label: T('Description'), value: item ? (item.description || '') : ''}],
    values => { if (apply('copy', {id: selectedKey, description: values.description || ''})) notice('Boot entry copied'); });
});
ui.on('on_delete', () => {
  if (!selectedKey) { fail('Select a boot entry first'); return; }
  confirmAction('Delete boot entry', () => { if (apply('delete', {id: selectedKey})) { selectedKey = ''; notice('Boot entry deleted'); } });
});
ui.on('on_default', () => { if (!selectedKey) fail('Select a boot entry first'); else if (apply('default', {id: selectedKey})) notice('Default boot entry set'); });
ui.on('on_up', () => { if (selectedKey && apply('move', {id: selectedKey, delta: -1})) notice('Entry moved up'); });
ui.on('on_down', () => { if (selectedKey && apply('move', {id: selectedKey, delta: 1})) notice('Entry moved down'); });
ui.on('on_timeout', () => dialog('Boot timeout', [{name: 'value', label: T('Seconds'), value: '0', validate(value) {
  if (!/^[0-9]+$/.test(value) || Number(value) > 0xffffffff) return T('Invalid timeout');
  return '';
}}], values => { if (apply('timeout', {value: Number(values.value)})) notice('Boot timeout saved'); }));
ui.on('on_info', () => {
  dialog('Boot information', [
    {name: 'description', label: T('Title'), value: bootInfo.description || ''},
    {name: 'timeout', label: T('Timeout'), value: String(bootInfo.timeout || 0)},
    {name: 'locale', label: T('Language'), value: bootInfo.locale || 'en-US'},
    {name: 'default_object', label: T('Default object'), value: bootInfo.default_object || ''},
    {name: 'resume_object', label: T('Resume object'), value: bootInfo.resume_object || ''},
    {name: 'display_order', label: T('Display order'), value: bootInfo.display_order || ''},
    {name: 'boot_sequence', label: T('Boot sequence'), value: bootInfo.boot_sequence || ''},
    {name: 'tools_display_order', label: T('Tools display order'), value: bootInfo.tools_display_order || ''},
    {name: 'display_boot_menu', label: T('Display boot menu'), kind: 'switch', value: !!bootInfo.display_boot_menu},
    {name: 'disable_integrity_checks', label: T('Disable integrity checks'), kind: 'switch', value: !!bootInfo.disable_integrity_checks},
    {name: 'no_error_display', label: T('Suppress boot errors'), kind: 'switch', value: !!bootInfo.no_error_display},
    {name: 'attempt_resume', label: T('Attempt resume'), kind: 'switch', value: !!bootInfo.attempt_resume},
    {name: 'process_custom_actions_first', label: T('Process custom actions first'), kind: 'switch', value: !!bootInfo.process_custom_actions_first},
    {name: 'persist_boot_sequence', label: T('Persist boot sequence'), kind: 'switch', value: !!bootInfo.persist_boot_sequence},
    {name: 'display_advanced_options', label: T('Display advanced options'), kind: 'switch', value: !!bootInfo.display_advanced_options},
    {name: 'display_options_edit', label: T('Display options editor'), kind: 'switch', value: !!bootInfo.display_options_edit},
  ], values => { if (apply('boot-info', values)) notice('Boot settings saved'); });
});
ui.on('on_items', () => {
  const items = objects.filter(item => item.application);
  if (!items.length) { fail('No application items'); return; }
  dialog('Application item', [
    {name: 'id', label: T('Item'), kind: 'select', options: items.map(item => item.key), value: items[0].key},
    {name: 'description', label: T('Title'), value: items[0].description || ''},
    {name: 'path', label: T('Application path'), value: '\\Windows\\system32\\winload.efi'},
    {name: 'root', label: T('System root'), value: '\\Windows'},
    {name: 'locale', label: T('Language'), value: 'en-US'},
    {name: 'inherited', label: T('Inherited objects'), value: ''},
    {name: 'pass_count', label: T('Pass count'), value: '1'},
    {name: 'failure_count', label: T('Failure count'), value: '0'},
    {name: 'resume_custom', label: T('Use custom resume settings'), kind: 'switch', value: false},
    {name: 'resume_debug', label: T('Resume debug option'), kind: 'switch', value: false},
  ], values => { if (apply('app-item', values)) notice('Application item saved'); });
});
ui.on('on_data', () => {
  if (!selectedKey) { fail('Select a boot entry first'); return; }
  dialog('Boot data', [
    {name: 'element', label: T('Element'), kind: 'select', options: ['application', 'os'], value: 'application'},
    {name: 'text', label: T('Device text'), value: 'boot', validate(value) {
      if (!value) return T('Device text is required');
      return '';
    }},
  ], values => { if (apply('boot-data', {id: selectedKey, element: values.element, text: values.text})) notice('Boot data saved'); });
});
ui.on('on_element', () => {
  if (!selectedDetail || !Array.isArray(selectedDetail.elements) || !selectedDetail.elements.length) { fail('Select an entry with elements'); return; }
  const item = selectedDetail.elements[0];
  dialog('BCD element', [
    {name: 'type', label: T('Element type'), value: item.type || item.key},
    {name: 'format', label: T('Format'), kind: 'select', options: ['string', 'integer', 'boolean', 'guid-list', 'device'], value: 'string'},
    {name: 'text', label: T('Value'), value: item.text || ''},
  ], values => { if (apply('set-element', {id: selectedKey, type: values.type, format: values.format, text: values.text})) notice('BCD element saved'); });
});

ui.a11y(ui.find('btn_open'), {label: T('Open BCD store'), role: 'button', state: 'enabled'});
ui.shortcut('Ctrl+R', listStore);
ui.keys(ui.find('obj_list'), event => { if (event && event.value === 'Delete' && !event.repeat) ui.find('btn_delete'); });
if (typeof app !== 'undefined' && app.on) {
  app.on('visible', () => { visible = true; });
  app.on('hidden', () => { visible = false; });
  app.on('close', () => true);
  app.on('newargs', args => { if (args && args.length) openStore(args[0]); });
}

setText(pathInput, storePath);
try { listStore(); } catch (e) { fail('Enter a BCD store path to begin'); }
})(bridgeUi);
