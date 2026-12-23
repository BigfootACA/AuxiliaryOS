// SPDX-License-Identifier: LGPL-3.0-or-later

const pathInput = ui.find('bcd_path');
const statusLbl = ui.find('status_lbl');
const detailTitle = ui.find('detail_title');
const detailType = ui.find('detail_type');
const detailDescription = ui.find('detail_description');
const detailPath = ui.find('detail_path');
const detailDevice = ui.find('detail_device');
const detailElements = ui.find('detail_elements');

const ESTALE = 116;

let storePath = '';
/* The store as it was read: bcd.list and bcd.object, each with its stamp. */
let store = null;
let detail = null;
let selectedKey = '';
/* Which appearance of it in the display order is selected. */
let selectedOccurrence = 0;
let dialogOpen = false;

function getText(handle) { return ui.text(handle) || ''; }
function setText(handle, value) { ui.text(handle, value == null ? '' : String(value)); }
function notice(message) { ui.snackbar(message, 2200); }
function fail(message, error) {
  const text = tr(message) + (error && error.message ? ': ' + error.message : '');
  setText(statusLbl, text);
  notice(text);
}
function safePath(path) {
  return typeof path === 'string' && path.length > 0 && path.length <= 4096 &&
    path.indexOf('\0') < 0 && path.indexOf('\r') < 0 && path.indexOf('\n') < 0;
}
function entries() { return store ? store.entries : []; }
function entryName(item) { return item.description || item.key; }
function selectedEntry() {
  return entries().find(item => item.key === selectedKey && item.occurrence === selectedOccurrence) ||
    entries().find(item => item.key === selectedKey) || null;
}

const objectView = ui.vlist(ui.find('obj_list'), {
  count: 0,
  rowHeight: 56,
  multiple: false,
  key: index => entries()[index].row,
  bind(row) {
    const item = entries()[row.index] || {};
    return {
      label: entryName(item) + (item.is_default ? ' *' : ''),
      detail: (item.type_name || '') + '  ' + (item.key || ''), icon: 'power', enabled: true,
      selected: item === selectedEntry(), indent: 0,
    };
  },
  activate(event) {
    /* By key, not by row: the rows may have changed since the click. */
    const chosen = entries().find(item => item.row === event.key);
    if (!chosen) return;
    selectedOccurrence = chosen.occurrence;
    selectObject(chosen.key);
  },
  select() {},
});

function updateObjects() { objectView.setCount(entries().length); objectView.refresh(); }

/* The toolbar acts on the selected entry only. */
const entryButtons = ['copy', 'delete', 'default', 'up', 'down', 'items', 'data',
  'description', 'path', 'device', 'locale'].map(name => ui.find('btn_' + name));
function enableEntryButtons(enabled) { entryButtons.forEach(button => ui.enabled(button, enabled)); }

function clearDetail() {
  detail = null;
  enableEntryButtons(false);
  setText(detailTitle, tr('Select a boot entry'));
  setText(detailType, '');
  setText(detailDescription, '');
  setText(detailPath, '');
  setText(detailDevice, '');
  setText(detailElements, '');
}

function selectObject(key) {
  selectedKey = key;
  clearDetail();
  try {
    detail = sys.call('bcd.object', storePath, key);
  } catch (e) { fail('Cannot read the selected boot entry', e); return; }
  setText(detailTitle, detail.description || detail.key);
  setText(detailType, (detail.type_name || '') + '  ' + detail.key);
  setText(detailDescription, tr('Description') + ': ' + (detail.description || tr('Not set')));
  setText(detailPath, tr('Path') + ': ' + (detail.path || tr('Not set')));
  setText(detailDevice, tr('Device') + ': ' + (detail.application.device || tr('Not set')));
  setText(detailElements, tr('Elements') + ': ' + detail.elements);
  enableEntryButtons(true);
  updateObjects();
}

/* A display order may name an entry twice: each row is one of its appearances. */
function numberEntries(list) {
  return list.map((item, index) => {
    const occurrence = list.slice(0, index).filter(other => other.key === item.key).length;
    return Object.assign({}, item, {occurrence, row: item.key + '#' + occurrence});
  });
}

/* Read a store and show it; the previous one stays when that fails. */
function load(path) {
  let data;
  try {
    data = sys.call('bcd.list', path);
  } catch (e) {
    fail('Cannot read boot entries', e);
    return false;
  }
  const opened = path !== storePath;
  storePath = path;
  data.entries = numberEntries(data.entries);
  store = data;
  /* An entry which has gone leaves nothing selected, not its neighbour. */
  if (opened) selectedKey = entries().length ? entries()[0].key : '';
  else if (!entries().some(item => item.key === selectedKey)) selectedKey = '';
  if (opened || !entries().some(item =>
      item.key === selectedKey && item.occurrence === selectedOccurrence)) selectedOccurrence = 0;
  updateObjects();
  setText(statusLbl, storePath + ' (' + entries().length + ' ' + tr('entries') + ')');
  if (selectedKey) selectObject(selectedKey); else clearDetail();
  return true;
}

function refresh() { if (storePath && !dialogOpen) load(storePath); }

/* Apply one change to the store that was shown, then show what it holds now. */
function apply(operation, options, message) {
  let result;
  try {
    result = sys.call('bcd.apply', storePath, operation, options);
  } catch (e) {
    if (e.errno === ESTALE) {
      load(storePath);
      fail('The store was changed by another program and has been read again');
    } else {
      fail('BCD operation failed; the store was not changed', e);
    }
    return false;
  }
  if (result && result.key && result.key !== selectedKey) {
    selectedKey = result.key;
    selectedOccurrence = 0;
  }
  load(storePath);
  /* The change is in the file, but flushing its directory may have failed. */
  notice(tr(result && result.unsynced ? 'Saved, but not yet safe on disk' : message));
  return true;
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

function editDialog(title, fields, callback) {
  showDialog({title: tr(title), fields, actions: [
    {id: 'save', label: tr('Save'), kind: 'filled'},
    {id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
  ]}, result => { if (result.id === 'save') callback(result.values || {}); });
}

/* The fields the user changed, out of those the dialog was filled with. */
function changed(fields, values) {
  const result = {};
  let any = false;
  for (const field of fields) {
    if (values[field.name] === undefined || values[field.name] === field.value) continue;
    result[field.name] = values[field.name];
    any = true;
  }
  return any ? result : null;
}

function requireStore() {
  if (store) return true;
  fail('Open a BCD store first');
  return false;
}

function requireEntry() {
  if (!requireStore()) return null;
  const item = selectedEntry();
  if (!item || !detail || detail.key !== item.key) { fail('Select a boot entry first'); return null; }
  return item;
}

function openDialog() {
  editDialog('Open BCD store', [
    {name: 'path', label: tr('Store file'), value: getText(pathInput) || storePath},
  ], values => requestStore(values.path));
}

function requestStore(path) {
  if (!safePath(path)) { fail('Invalid BCD store path'); return; }
  if (load(path)) {
    setText(pathInput, path);
    notice(tr('BCD store opened'));
  }
}

function openArgs(args) {
  if (!Array.isArray(args) || !args.length) return;
  const path = args[0];
  if (typeof path !== 'string' || path[0] !== '/' || !safePath(path)) { fail('Invalid BCD store path argument'); return; }
  /* A store does not change under an open dialog. */
  if (dialogOpen) { notice(tr('Close the dialog before opening another file')); return; }
  requestStore(path);
}

function addEntry() {
  if (!requireStore()) return;
  const stamp = store.stamp;
  editDialog('New boot entry', [{name: 'description', label: tr('Description'), value: tr('New boot entry')}],
    values => apply('create', {stamp, description: values.description}, 'Boot entry created'));
}

function copyEntry() {
  const item = requireEntry();
  if (!item) return;
  const stamp = store.stamp;
  editDialog('Copy boot entry', [{name: 'description', label: tr('Description'), value: item.description}],
    values => apply('copy', {stamp, id: item.key, description: values.description}, 'Boot entry copied'));
}

function deleteEntry() {
  const item = requireEntry();
  if (!item) return;
  if (!item.entry) { fail('This object cannot be deleted'); return; }
  const stamp = store.stamp;
  let text = entryName(item) + '\n' + item.key;
  if (entries().filter(other => other.key === item.key).length > 1)
    text += '\n' + tr('All of its places in the display order are removed');
  showDialog({title: tr('Delete boot entry'), text, actions: [
    {id: 'delete', label: tr('Delete'), kind: 'danger'},
    {id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
  ]}, result => {
    if (result.id === 'delete') apply('delete', {stamp, id: item.key}, 'Boot entry deleted');
  });
}

function setDefault() {
  const item = requireEntry();
  if (!item) return;
  if (!item.entry) { fail('This object cannot be the default'); return; }
  if (item.is_default) { notice(tr('No changes')); return; }
  apply('default', {stamp: store.stamp, id: item.key}, 'Default boot entry set');
}

function move(delta) {
  const item = requireEntry();
  if (!item) return;
  const index = entries().indexOf(item) + delta;
  if (index < 0 || index >= entries().length) return;
  const occurrence = item.occurrence;
  /* Passing another appearance of itself, the selection takes its number. */
  selectedOccurrence = occurrence + (entries()[index].key === item.key ? delta : 0);
  apply('move', {stamp: store.stamp, id: item.key, occurrence, delta},
    delta < 0 ? 'Entry moved up' : 'Entry moved down');
}

function editTimeout() {
  if (!requireStore()) return;
  const stamp = store.stamp;
  const initial = store.timeout === undefined ? '' : String(store.timeout);
  editDialog('Boot timeout', [{name: 'value', label: tr('Seconds'), value: initial, validate(value) {
    if (!/^[0-9]+$/.test(value) || Number(value) > 0xffffffff) return tr('Invalid timeout');
    return '';
  }}], values => {
    if (values.value === initial) { notice(tr('No changes')); return; }
    apply('timeout', {stamp, value: Number(values.value)}, 'Boot timeout saved');
  });
}

function editSettings() {
  if (!requireStore()) return;
  const info = store.info;
  if (!info) { fail('Cannot read boot information', {message: store.info_error}); return; }
  const stamp = store.stamp;
  const timeout = info.timeout_value === undefined ? '' : String(info.timeout_value);
  const text = (name, label) => ({name, label: tr(label), value: info[name]});
  const toggle = (name, label) => ({name, label: tr(label), type: 'switch', value: !!info[name]});
  const fields = [
    text('description', 'Title'),
    {name: 'timeout', label: tr('Timeout'), value: timeout, validate(value) {
      if (value === timeout) return '';
      if (!/^[0-9]+$/.test(value) || Number(value) > 0xffffffff) return tr('Invalid timeout');
      return '';
    }},
    text('locale', 'Language'),
    text('default_object', 'Default object'),
    text('resume_object', 'Resume object'),
    text('display_order', 'Display order'),
    text('boot_sequence', 'Boot sequence'),
    text('tools_display_order', 'Tools display order'),
    toggle('display_boot_menu', 'Display boot menu'),
    toggle('disable_integrity_checks', 'Disable integrity checks'),
    toggle('no_error_display', 'Suppress boot errors'),
    toggle('attempt_resume', 'Attempt resume'),
    toggle('process_custom_actions_first', 'Process custom actions first'),
    toggle('persist_boot_sequence', 'Persist boot sequence'),
    toggle('display_advanced_options', 'Display advanced options'),
    toggle('display_options_edit', 'Display options editor'),
  ];
  editDialog('Boot information', fields, values => {
    const options = changed(fields, values);
    if (!options) { notice(tr('No changes')); return; }
    if (options.timeout !== undefined) options.timeout = Number(options.timeout);
    options.stamp = stamp;
    apply('boot-info', options, 'Boot settings saved');
  });
}

function editItemForm(key) {
  let item;
  try { item = sys.call('bcd.object', storePath, key); }
  catch (e) { fail('Cannot read the selected boot entry', e); return; }
  const text = (name, label) => ({name, label: tr(label), value: item[name]});
  const count = (name, label) => ({name, label: tr(label), value: item[name], validate(value) {
    if (value === item[name] || value === '') return '';
    return /^([0-9]+|0x[0-9a-fA-F]+)$/.test(value) ? '' : tr('Invalid number');
  }});
  const fields = [
    text('description', 'Title'),
    text('path', 'Application path'),
    text('root', 'System root'),
    text('locale', 'Language'),
    text('inherited', 'Inherited objects'),
    count('pass_count', 'Pass count'),
    count('failure_count', 'Failure count'),
    {name: 'resume_custom', label: tr('Use custom resume settings'), type: 'switch', value: !!item.resume_custom},
    {name: 'resume_debug', label: tr('Resume debug option'), type: 'switch', value: !!item.resume_debug},
  ];
  editDialog('Application item', fields, values => {
    const options = changed(fields, values);
    if (!options) { notice(tr('No changes')); return; }
    options.stamp = item.stamp;
    options.id = key;
    apply('app-item', options, 'Application item saved');
  });
}

function editItems() {
  if (!requireStore()) return;
  const items = store.items;
  if (!items.length) { fail('No application items'); return; }
  const current = items.some(item => item.key === selectedKey) ? selectedKey : items[0].key;
  editDialog('Application item', [{
    name: 'id', label: tr('Item'), type: 'select', value: current,
    options: items.map(item => ({value: item.key, label: entryName(item)})),
  }], values => editItemForm(values.id));
}

const FORMS = ['Current boot', 'GPT partition', 'MBR partition', 'WIM image',
  'Virtual disk locate', 'VHD image', 'GPT disk', 'MBR disk'];

function editDeviceForm(object, element) {
  const device = object[element];
  const text = (name, label) => ({name, label: tr(label), value: device[name]});
  const fields = [
    {name: 'form', label: tr('Device form'), type: 'select', value: device.form,
      options: FORMS.map((name, value) => ({value, label: tr(name)}))},
    text('disk', 'Disk'),
    text('partition', 'Partition'),
    text('signature', 'MBR signature'),
    text('offset', 'MBR offset'),
    text('container', 'File container'),
    text('path', 'File path'),
    text('options', 'WIM options'),
  ];
  editDialog('Boot data', fields, values => {
    /* An absent device is made as soon as the user asks to save one. */
    if (!changed(fields, values) && device.present) { notice(tr('No changes')); return; }
    values.stamp = object.stamp;
    values.id = object.key;
    values.element = element;
    apply('boot-data', values, 'Boot data saved');
  });
}

function editBootData() {
  if (!requireEntry()) return;
  const object = detail;
  editDialog('Boot data', [{
    name: 'element', label: tr('Element'), type: 'select', value: object.os.present ? 'os' : 'application',
    options: [{value: 'application', label: tr('Application device')}, {value: 'os', label: tr('OS device')}],
  }], values => editDeviceForm(object, values.element));
}

/* One stored field of the selected entry, filled with what it holds now. */
function editField(operation, title, label, value, message, validate, replace) {
  const stamp = detail.stamp;
  const id = detail.key;
  editDialog(title, [{name: 'value', label: tr(label), value, validate}], values => {
    if (values.value === value && !replace) { notice(tr('No changes')); return; }
    apply(operation, {stamp, id, value: values.value}, message);
  });
}

function editDescription() {
  if (requireEntry()) editField('description', 'Edit description', 'Description', detail.description, 'Description saved');
}
function editPath() {
  if (requireEntry()) editField('path', 'Edit path', 'Windows path', detail.path, 'Path saved');
}
function editDevice() {
  if (requireEntry()) editField('device', 'Edit device', 'Device', detail.application.device, 'Device saved');
}
function editLocale() {
  if (!requireEntry()) return;
  if (detail.locale_invalid) notice(tr('Stored language is invalid'));
  /* An invalid one is shown as empty; saving that removes it, as the C view does. */
  editField('locale', 'Edit language', 'Language', detail.locale, 'Language saved', value =>
    value === '' || /^[A-Za-z0-9-]{2,84}$/.test(value) ? '' : tr('Invalid language tag'),
  detail.locale_invalid);
}

ui.on('on_open', openDialog);
ui.on('on_refresh', refresh);
ui.on('on_add', addEntry);
ui.on('on_copy', copyEntry);
ui.on('on_delete', deleteEntry);
ui.on('on_default', setDefault);
ui.on('on_up', () => move(-1));
ui.on('on_down', () => move(1));
ui.on('on_timeout', editTimeout);
ui.on('on_info', editSettings);
ui.on('on_items', editItems);
ui.on('on_data', editBootData);
ui.on('on_description', editDescription);
ui.on('on_path', editPath);
ui.on('on_device', editDevice);
ui.on('on_locale', editLocale);

ui.a11y(ui.find('btn_open'), {label: tr('Open BCD store'), role: 'button', state: 'enabled'});
ui.shortcut('Ctrl+R', refresh);
ui.keys(ui.find('obj_list'), event => {
  if (event && event.value === 1 && event.code === 'Delete') deleteEntry();
});
app.on('newargs', openArgs);

clearDetail();
openArgs(app.args());
