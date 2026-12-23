// SPDX-License-Identifier: LGPL-3.0-or-later

const pathInput = ui.find('bcd_path');
const statusLbl = ui.find('status_lbl');
const detailTitle = ui.find('detail_title');
const detailType = ui.find('detail_type');
const detailDescription = ui.find('detail_description');
const detailPath = ui.find('detail_path');
const detailDevice = ui.find('detail_device');
const detailElements = ui.find('detail_elements');

let storePath = '';
let objects = [];
let order = [];
let bootInfo = {};
let selectedKey = '';
let selectedDetail = null;
let dialogOpen = false;
let askingClose = false;
let pendingOpen = null;
let hiddenDraft = null;

function getText(handle) { return ui.text(handle) || ''; }
function setText(handle, value) { ui.text(handle, value == null ? '' : String(value)); }
function notice(message, duration) { ui.snackbar(tr(message), duration || 1800); }
function fail(message) { setText(statusLbl, tr(message)); notice(message, 2200); }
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

function makeObjectList() {
  const container = ui.find('obj_list');
  const native = ui.vlist(container, {
    count: 0,
    rowHeight: 72,
    multiple: false,
    bind(row) {
      const item = objects[typeof row === 'number' ? row : row.index] || {};
      return {
        label: (item.description || item.key || 'Object') + (item.key === selectedKey ? ' *' : ''),
        detail: (item.type_name || '') + '  ' + (item.key || ''), icon: 'file', enabled: true,
        selected: item.key === selectedKey, indent: 0,
      };
    },
    activate(event) {
      const index = event && event.index;
      if (index != null && objects[index]) selectObject(objects[index].key);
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
const objectView = makeObjectList();

function updateObjects() { objectView.setCount(objects.length); objectView.refresh(); }
function selectedObject() { return objects.find(item => item.key === selectedKey) || null; }

function readStore(path) {
  const data = sys.call('bcd.list', path) || {};
  const listed = Array.isArray(data.objects) ? data.objects : [];
  const listedOrder = Array.isArray(data.order) ? data.order : [];
  const ordered = [];
  for (let i = 0; i < listedOrder.length; i++) {
    const item = listed.find(object => object.key === listedOrder[i]);
    if (item) ordered.push(item);
  }
  for (let i = 0; i < listed.length; i++) {
    if (!ordered.some(item => item.key === listed[i].key)) ordered.push(listed[i]);
  }
  return {objects: ordered, order: listedOrder, info: data.info || {}};
}

function applyStore(path, data) {
  storePath = path;
  objects = data.objects;
  order = data.order;
  bootInfo = data.info;
  if (!selectedKey || !objects.some(item => item.key === selectedKey))
    selectedKey = objects.length ? objects[0].key : '';
  updateObjects();
  setText(statusLbl, storePath + ' (' + objects.length + ' objects)');
  if (selectedKey) selectObject(selectedKey); else clearDetail();
}

function listStore() {
  if (!storePath) { objects = []; order = []; bootInfo = {}; selectedKey = ''; updateObjects(); clearDetail(); return; }
  try {
    applyStore(storePath, readStore(storePath));
  } catch (e) { fail('Cannot read BCD store; no changes were made'); }
}

function openStore(path) {
  const next = path || getText(pathInput);
  if (!safePath(next)) { fail('Enter a valid BCD store path first'); return; }
  try {
    const data = readStore(next);
    setText(pathInput, next);
    applyStore(next, data);
    notice('BCD store opened', 1400);
  } catch (e) { fail('Cannot open BCD store; the previous store remains open'); }
}

function clearDetail() {
  selectedDetail = null;
  setText(detailTitle, tr('Select a boot entry'));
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
    setText(detailTitle, detail.description || detail.key || tr('Object'));
    setText(detailType, (detail.type_name || '') + '  ' + (detail.key || ''));
    setText(detailDescription, tr('Description') + ': ' + (detail.description || tr('Not set')));
    setText(detailPath, tr('Path') + ': ' + (pathElement ? pathElement.text : tr('Not set')));
    setText(detailDevice, tr('Device') + ': ' + (deviceElement ? deviceElement.text : tr('Not set')));
    setText(detailElements, tr('Elements') + ': ' + elements.length);
    updateObjects();
  } catch (e) { fail('Cannot read the selected boot entry'); }
}

function apply(operation, options) {
  if (!storePath) { fail('Open a BCD store first'); return null; }
  try {
    const result = sys.call('bcd.apply', storePath, operation, options || {});
    if (result && result.key) selectedKey = result.key;
    listStore();
    return result;
  } catch (e) { fail('BCD operation failed; the original store was preserved'); return null; }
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

function confirmAction(title, callback) {
  showDialog({title: tr(title), text: tr('This change is destructive and cannot be undone.'), actions: [
    {id: 'delete', label: tr('Delete'), kind: 'danger'},
    {id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
  ]}, result => { if (result.id === 'delete') callback(); });
}

function editorDirty() { return !!storePath && getText(pathInput) !== storePath; }
function askDiscard(callback) {
  return showDialog({title: tr('Discard changes?'), actions: [
    {id: 'cancel', label: tr('Keep editing'), kind: 'cancel'},
    {id: 'discard', label: tr('Discard'), kind: 'danger'},
  ]}, result => { if (result.id === 'discard') callback(); });
}
function requestStore(path) {
  if (!safePath(path)) { fail('Invalid BCD store path'); return; }
  if (!editorDirty()) { openStore(path); return; }
  if (dialogOpen) return;
  pendingOpen = path;
  if (!askDiscard(() => {
    const next = pendingOpen;
    pendingOpen = null;
    setText(pathInput, storePath);
    openStore(next);
  })) pendingOpen = null;
}
function openArgs(args) {
  const path = fileArgument(args);
  if (path === null) return;
  if (path === false) { fail('Invalid BCD store path argument'); return; }
  requestStore(path);
}
function saveDraft() { hiddenDraft = {path: getText(pathInput)}; }
function restoreDraft() {
  if (!hiddenDraft) return;
  setText(pathInput, hiddenDraft.path);
  hiddenDraft = null;
}

function deleteSelected() {
  if (!selectedKey) { fail('Select a boot entry first'); return; }
  const id = selectedKey;
  confirmAction('Delete boot entry', () => {
    if (apply('delete', {id})) {
      selectedKey = '';
      selectedDetail = null;
      clearDetail();
      updateObjects();
      notice('Boot entry deleted');
    }
  });
}

ui.on('object_activate', event => { const item = objects[Number(event && event.user_data)]; if (item) selectObject(item.key); });
ui.on('on_open', () => editDialog('Open BCD store', [
  {name: 'path', label: tr('Store file'), value: getText(pathInput) || storePath},
], values => requestStore(values.path)));
ui.on('on_refresh', listStore);
ui.on('on_add', () => editDialog('New boot entry', [
  {name: 'description', label: tr('Description'), value: tr('New boot entry')},
  {name: 'type', label: tr('Object type'), value: '0x10200003'},
], values => { if (apply('create', values)) notice('Boot entry created'); }));
ui.on('on_copy', () => {
  if (!selectedKey) { fail('Select a boot entry first'); return; }
  const item = selectedObject();
  editDialog('Copy boot entry', [{name: 'description', label: tr('Description'), value: item ? (item.description || '') : ''}],
    values => { if (apply('copy', {id: selectedKey, description: values.description || ''})) notice('Boot entry copied'); });
});
ui.on('on_delete', deleteSelected);
ui.on('on_default', () => { if (!selectedKey) fail('Select a boot entry first'); else if (apply('default', {id: selectedKey})) notice('Default boot entry set'); });
ui.on('on_up', () => { if (selectedKey && apply('move', {id: selectedKey, delta: -1})) notice('Entry moved up'); });
ui.on('on_down', () => { if (selectedKey && apply('move', {id: selectedKey, delta: 1})) notice('Entry moved down'); });
ui.on('on_timeout', () => editDialog('Boot timeout', [{name: 'value', label: tr('Seconds'), value: '0', validate(value) {
  if (!/^[0-9]+$/.test(value) || Number(value) > 0xffffffff) return tr('Invalid timeout');
  return '';
}}], values => { if (apply('timeout', {value: Number(values.value)})) notice('Boot timeout saved'); }));
ui.on('on_info', () => {
  editDialog('Boot information', [
    {name: 'description', label: tr('Title'), value: bootInfo.description || ''},
    {name: 'timeout', label: tr('Timeout'), value: String(bootInfo.timeout || 0)},
    {name: 'locale', label: tr('Language'), value: bootInfo.locale || 'en-US'},
    {name: 'default_object', label: tr('Default object'), value: bootInfo.default_object || ''},
    {name: 'resume_object', label: tr('Resume object'), value: bootInfo.resume_object || ''},
    {name: 'display_order', label: tr('Display order'), value: bootInfo.display_order || ''},
    {name: 'boot_sequence', label: tr('Boot sequence'), value: bootInfo.boot_sequence || ''},
    {name: 'tools_display_order', label: tr('Tools display order'), value: bootInfo.tools_display_order || ''},
    {name: 'display_boot_menu', label: tr('Display boot menu'), type: 'switch', value: !!bootInfo.display_boot_menu},
    {name: 'disable_integrity_checks', label: tr('Disable integrity checks'), type: 'switch', value: !!bootInfo.disable_integrity_checks},
    {name: 'no_error_display', label: tr('Suppress boot errors'), type: 'switch', value: !!bootInfo.no_error_display},
    {name: 'attempt_resume', label: tr('Attempt resume'), type: 'switch', value: !!bootInfo.attempt_resume},
    {name: 'process_custom_actions_first', label: tr('Process custom actions first'), type: 'switch', value: !!bootInfo.process_custom_actions_first},
    {name: 'persist_boot_sequence', label: tr('Persist boot sequence'), type: 'switch', value: !!bootInfo.persist_boot_sequence},
    {name: 'display_advanced_options', label: tr('Display advanced options'), type: 'switch', value: !!bootInfo.display_advanced_options},
    {name: 'display_options_edit', label: tr('Display options editor'), type: 'switch', value: !!bootInfo.display_options_edit},
  ], values => { if (apply('boot-info', values)) notice('Boot settings saved'); });
});
ui.on('on_items', () => {
  const items = objects.filter(item => item.application);
  if (!items.length) { fail('No application items'); return; }
  editDialog('Application item', [
    {name: 'id', label: tr('Item'), type: 'select', options: items.map(item => ({value: item.key, label: item.description || item.key})), value: items[0].key},
    {name: 'description', label: tr('Title'), value: items[0].description || ''},
    {name: 'path', label: tr('Application path'), value: '\\Windows\\system32\\winload.efi'},
    {name: 'root', label: tr('System root'), value: '\\Windows'},
    {name: 'locale', label: tr('Language'), value: 'en-US'},
    {name: 'inherited', label: tr('Inherited objects'), value: ''},
    {name: 'pass_count', label: tr('Pass count'), value: '1'},
    {name: 'failure_count', label: tr('Failure count'), value: '0'},
    {name: 'resume_custom', label: tr('Use custom resume settings'), type: 'switch', value: false},
    {name: 'resume_debug', label: tr('Resume debug option'), type: 'switch', value: false},
  ], values => { if (apply('app-item', values)) notice('Application item saved'); });
});
ui.on('on_data', () => {
  if (!selectedKey) { fail('Select a boot entry first'); return; }
  editDialog('Boot data', [
    {name: 'element', label: tr('Element'), type: 'select', options: ['application', 'os'], value: 'application'},
    {name: 'form', label: tr('Device form'), type: 'select', options: [
      {value: 'boot', label: tr('Current boot')},
      {value: 'gpt-partition', label: tr('GPT partition')},
      {value: 'mbr-partition', label: tr('MBR partition')},
      {value: 'wim', label: tr('WIM image')},
      {value: 'locate', label: tr('Virtual disk locate')},
      {value: 'vhd', label: tr('VHD image')},
      {value: 'gpt-disk', label: tr('GPT disk')},
      {value: 'mbr-disk', label: tr('MBR disk')},
    ], value: 'boot'},
    {name: 'disk', label: tr('Disk'), value: ''},
    {name: 'partition', label: tr('Partition'), value: ''},
    {name: 'signature', label: tr('MBR signature'), value: ''},
    {name: 'offset', label: tr('MBR offset'), value: ''},
    {name: 'container', label: tr('File container'), value: 'boot'},
    {name: 'path', label: tr('File path'), value: '\\sources\\boot.wim'},
    {name: 'options', label: tr('WIM options'), value: ''},
  ], values => {
    let text = '';
    if (values.form === 'boot') text = 'boot';
    else if (values.form === 'gpt-partition') text = 'partition=' + values.disk + ':' + values.partition;
    else if (values.form === 'mbr-partition') text = 'partition=mbr:' + values.signature + ':' + values.offset;
    else if (values.form === 'wim') text = 'ramdisk=[' + values.container + ']' + values.path + ',' + values.options;
    else if (values.form === 'locate') text = 'locate=virtualdisk';
    else if (values.form === 'vhd') text = 'vhd=[' + values.container + ']' + values.path;
    else if (values.form === 'gpt-disk') text = 'disk=' + values.disk;
    else if (values.form === 'mbr-disk') text = 'disk=mbr:' + values.signature;
    if (!text) { fail('Device text is required'); return; }
    if (apply('boot-data', {id: selectedKey, element: values.element, text})) notice('Boot data saved');
  });
});
ui.on('on_element', () => {
  if (!selectedDetail || !Array.isArray(selectedDetail.elements) || !selectedDetail.elements.length) { fail('Select an entry with elements'); return; }
  const item = selectedDetail.elements[0];
  editDialog('BCD element', [
    {name: 'type', label: tr('Element type'), value: String(item.type || item.key || '')},
    {name: 'format', label: tr('Format'), type: 'select', options: ['string', 'integer', 'boolean', 'guid-list', 'device'], value: 'string'},
    {name: 'text', label: tr('Value'), value: item.text == null ? '' : String(item.text)},
  ], values => { if (apply('set-element', {id: selectedKey, type: values.type, format: values.format, text: values.text})) notice('BCD element saved'); });
});

ui.a11y(ui.find('btn_open'), {label: tr('Open BCD store'), role: 'button', state: 'enabled'});
ui.shortcut('Ctrl+R', listStore);
ui.keys(ui.find('obj_list'), event => {
  if (event && event.value === 1 && event.code === 'Delete') deleteSelected();
});
app.on('visible', restoreDraft);
app.on('hidden', saveDraft);
app.on('close', function() {
  if (!editorDirty() || dialogOpen) return true;
  if (!askingClose) {
    askingClose = true;
    if (!askDiscard(() => {
      askingClose = false;
      storePath = '';
      objects = [];
      order = [];
      selectedKey = '';
      selectedDetail = null;
      ui.close();
    })) askingClose = false;
  }
  return false;
});
app.on('newargs', openArgs);

setText(pathInput, '');
listStore();
openArgs(app.args());
