// SPDX-License-Identifier: LGPL-3.0-or-later

const T = tr;
const native = (name, ...args) => sys.call(name, ...args);
const find = name => ui.find(name);
const get = handle => ui.text(handle);
const put = (handle, text) => ui.text(handle, text);
function listen(name, callback) {
  try { ui.off(name); } catch (error) {}
  ui.on(name, callback);
}

const sourceField = find('source_input');
const targetField = find('target_input');
const typeField = find('type_input');
const optionsField = find('options_input');
const ramTargetField = find('ramdisk_target_input');
const ramSizeField = find('ramdisk_size_input');
const status = find('status_lbl');
const listHost = find('mount_list');
const showAllButton = find('show_all_btn');
let rows = [];
let list = null;
let selectedTarget = '';
let showAll = false;

function errorText(error) {
  return error && (error.message || error.error) || String(error || T('Operation failed'));
}
function nativeErrorText(error) {
  const number = Number(error && error.errno);
  if (Number.isInteger(number) && number > 0) {
    try { return native('mnt.error_text', number); } catch (inner) {}
  }
  return errorText(error);
}
function setStatus(text) { put(status, text); }
function bind(row) {
  const item = rows[row.index];
  return item ? {
    label: item.target, detail: item.detail || item.source + ' · ' + item.fstype +
      (item.readonly ? ' · ro' : ''), icon: '💽',
    enabled: true, selected: item.target === selectedTarget,
  } : { label: '', enabled: false };
}
function select(row) {
  const item = rows[row.index];
  if (!item) return;
  selectedTarget = item.target;
  put(targetField, selectedTarget);
  refreshRows();
}
function refreshRows() {
  if (!list) {
    list = ui.vlist(listHost, {
      count: rows.length, rowHeight: 56,
      bind: bind, activate: select, select: select,
    });
    ui.a11y(listHost, { label: T('Active mounts'),
      role: 'list', state: 'enabled' });
  }
  list.setCount(rows.length);
  list.refresh();
  setStatus(rows.length + ' ' + T('mount points') +
    (selectedTarget ? ' · ' + selectedTarget : ''));
}
function refresh() {
  try {
    rows = native('mnt.list', showAll) || [];
    refreshRows();
  } catch (error) {
    rows = []; if (list) { list.setCount(0); list.refresh(); }
    setStatus(T('Read mount table failed') + ': ' + errorText(error));
  }
}
function onMountSelect(event) {
  selectedTarget = event && event.user_data || '';
  put(targetField, selectedTarget);
  refreshRows();
}
function onType() {
  try {
    const types = native('mnt.filesystems') || [];
    ui.sheet({
      title: T('Filesystem type'),
      items: types.map(type => ({ id: type, label: type, enabled: true })),
    }, result => { if (result && result.id) put(typeField, result.id); });
  } catch (error) { setStatus(nativeErrorText(error)); }
}
function onMount() {
  let types;
  try { types = native('mnt.filesystems') || []; }
  catch (error) { setStatus(nativeErrorText(error)); return; }
  ui.dialog({ title: T('Add mount'), fields: [
    { name: 'source', label: T('Device'), value: get(sourceField) || '',
      validate: text => text ? '' : T('Enter a device') },
    { name: 'target', label: T('Target'), value: get(targetField) || '/mnt',
      validate: text => text && text.charAt(0) === '/' ? '' : T('Enter an absolute target') },
    { name: 'type', label: T('Filesystem type'), type: 'select',
      options: types.map(type => ({ id: type, label: type })),
      value: get(typeField) || (types.indexOf('ext4') >= 0 ? 'ext4' : types[0] || '') },
    { name: 'options', label: T('Options'), value: get(optionsField) || 'rw,noatime' },
  ], actions: [
    { id: 'cancel', label: T('Cancel'), kind: 'cancel' },
    { id: 'mount', label: T('Mount'), kind: 'filled' },
  ] }, result => {
    if (!result || result.id === 'cancel' || result.response === 'cancel') return;
    const values = result.values || {};
    const source = values.source || '';
    const target = values.target || '';
    const type = values.type || '';
    const options = values.options || '';
    try {
      native('mnt.validate', source, target, type);
      native('mnt.mount', source, target, type, options);
      put(sourceField, source); put(targetField, target);
      put(typeField, type); put(optionsField, options);
      setStatus(T('Mounted')); refresh();
    } catch (error) { setStatus(nativeErrorText(error)); }
  });
}
function onUmount() {
  const target = selectedTarget || get(targetField) || '';
  if (!target) { setStatus(T('Select a mount point')); return; }
  try {
    ui.dialog({ title: T('Unmount'), text: target,
      actions: [{ id: 'confirm', label: T('Unmount'), kind: 'filled' },
        { id: 'cancel', label: T('Cancel'), kind: 'cancel' }] }, result => {
          if (!result || result.id === 'cancel' || result.response === 'cancel') return;
          try { native('mnt.umount', target); selectedTarget = ''; refresh(); }
          catch (error) { setStatus(nativeErrorText(error)); }
        });
  } catch (error) { setStatus(nativeErrorText(error)); }
}
function onRamdisk() {
  ui.dialog({ title: T('RAM disk'), fields: [
    { name: 'size', label: T('Size'), value: get(ramSizeField) || '16M',
      validate: text => text ? '' : T('Enter a size') },
    { name: 'target', label: T('Target'), value: get(ramTargetField) || '/mnt/ramdisk',
      validate: text => text && text.charAt(0) === '/' ? '' : T('Enter an absolute target') },
  ], actions: [
    { id: 'cancel', label: T('Cancel'), kind: 'cancel' },
    { id: 'create', label: T('Create'), kind: 'filled' },
  ] }, result => {
    if (!result || result.id === 'cancel' || result.response === 'cancel') return;
    const values = result.values || {};
    const target = values.target || '';
    const size = values.size || '';
    try {
      native('mnt.ramdisk_validate', target, size);
      native('mnt.ramdisk', target, size);
      put(ramTargetField, target); put(ramSizeField, size);
      setStatus(T('RAM disk created')); refresh();
    } catch (error) { setStatus(nativeErrorText(error)); }
  });
}
function onShowAll() { showAll = !!ui.checked(showAllButton); refresh(); }
function onRefresh() { refresh(); }

[
  ['on_mount', onMount], ['on_type', onType], ['on_umount', onUmount],
  ['on_ramdisk', onRamdisk], ['on_show_all', onShowAll], ['on_refresh', onRefresh],
  ['on_mount_select', onMountSelect],
].forEach(entry => {
  listen(entry[0], entry[1]);
});
app.on('visible', refresh);
app.on('hidden', () => {});
refresh();
