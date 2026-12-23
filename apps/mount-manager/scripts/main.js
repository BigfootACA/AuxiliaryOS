// SPDX-License-Identifier: LGPL-3.0-or-later

const T = tr;
const native = (name, ...args) => sys.call(name, ...args);
const find = name => ui.find(name);
const get = handle => ui.text(handle);
const put = (handle, text) => ui.text(handle, text);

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
function onUnlock() {
  ui.dialog({ title: T('Unlock Android data'), fields: [{
    name: 'pin', label: T('Android lock screen PIN'), type: 'password',
    password: true, value: '', validate: value => value ? '' : T('Enter PIN'),
  }], actions: [
    { id: 'cancel', label: T('Cancel'), kind: 'cancel' },
    { id: 'unlock', label: T('Unlock'), kind: 'filled' },
  ] }, result => {
    if (!result || result.id === 'cancel' || result.response === 'cancel') return;
    let pin = result.values && result.values.pin || '';
    try {
      native('mnt.ce_unlock', pin);
      setStatus(T('Android data unlocked (read-only)'));
    } catch (error) { setStatus(nativeErrorText(error)); }
    if (result.values) result.values.pin = '';
    pin = '';
  });
}
function checkLaunch() {
  const args = app.args() || [];
  for (const arg of args) {
    if (arg === '--ramdisk') { onRamdisk(); return; }
    if (typeof arg === 'string' && arg.indexOf('--mount=') === 0) {
      put(sourceField, arg.slice(8)); onMount(); return;
    }
  }
  try { if (native('mnt.ce_state') === 0) onUnlock(); } catch (error) {}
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
      bind: bind, select: select,
    });
    ui.a11y(listHost, { label: T('Active mounts'),
      role: 'list', state: 'enabled' });
  }
  list.setCount(rows.length);
  list.refresh();
  setStatus((rows.length ? rows.length + ' ' + T('mount points') :
    T('No mount points found')) +
    (selectedTarget ? ' · ' + selectedTarget : ''));
}
function refresh() {
  try {
    rows = native('mnt.list', showAll) || [];
    if (selectedTarget && !rows.some(item => item.target === selectedTarget))
      selectedTarget = '';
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
    { name: 'target', label: T('Target'), value: '/mnt',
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
      refresh(); setStatus(T('Mounted'));
    } catch (error) { setStatus(errorText(error)); }
  });
}
function onUmount() {
  const target = selectedTarget;
  if (!target) { setStatus(T('Select a mount point')); return; }
  try {
    ui.dialog({ title: T('Unmount'), text: target,
      actions: [{ id: 'confirm', label: T('Unmount'), kind: 'filled' },
        { id: 'cancel', label: T('Cancel'), kind: 'cancel' }] }, result => {
          if (!result || result.id === 'cancel' || result.response === 'cancel') return;
          try { native('mnt.umount', target); selectedTarget = ''; refresh(); }
          catch (error) { setStatus(errorText(error)); }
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
      refresh(); setStatus(T('RAM disk created'));
    } catch (error) { setStatus(nativeErrorText(error)); }
  });
}
function onShowAll() { showAll = !!ui.checked(showAllButton); refresh(); }
function onRefresh() { refresh(); }

ui.on('on_mount', onMount);
ui.on('on_type', onType);
ui.on('on_umount', onUmount);
ui.on('on_ramdisk', onRamdisk);
ui.on('on_show_all', onShowAll);
ui.on('on_refresh', onRefresh);
ui.on('on_mount_select', onMountSelect);
ui.on('on_unlock', onUnlock);
app.on('visible', refresh);
app.on('hidden', () => {});
app.on('close', () => true);
refresh();
checkLaunch();
