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
let rows = [];
let list = null;
let selectedTarget = '';
let showAll = false;

function errorText(error) {
  return error && (error.message || error.error) || String(error || T('Operation failed'));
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
    try {
      list = ui.vlist(listHost, {
        count: rows.length, bind: bind, activate: select, select: select,
      });
      ui.a11y(listHost, { label: T('Active mounts'),
        role: 'list', state: 'enabled' });
    }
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
  } catch (error) { setStatus(errorText(error)); }
}
function onMount() {
  const source = get(sourceField) || '';
  const target = get(targetField) || '';
  const type = get(typeField) || '';
  const options = get(optionsField) || '';
  try {
    native('mnt.validate', source, target, type);
    native('mnt.mount', source, target, type, options);
    setStatus(T('Mounted')); refresh();
  } catch (error) { setStatus(errorText(error)); }
}
function onUmount() {
  const target = selectedTarget || get(targetField) || '';
  if (!target) { setStatus(T('Select a mount point')); return; }
  try {
    ui.dialog({ title: T('Unmount'), text: target,
      actions: [{ id: 'confirm', label: T('Unmount'), kind: 'filled' },
        { id: 'cancel', label: T('Cancel'), kind: 'text' }] }, result => {
          if (!result || result.id === 'cancel' || result.response === 'cancel') return;
          try { native('mnt.umount', target); selectedTarget = ''; refresh(); }
          catch (error) { setStatus(errorText(error)); }
        });
  } catch (error) { setStatus(errorText(error)); }
}
function onRamdisk() {
  const target = get(ramTargetField) || '';
  const size = get(ramSizeField) || '';
  try { native('mnt.ramdisk', target, size); setStatus(T('RAM disk created')); refresh(); }
  catch (error) { setStatus(errorText(error)); }
}
function onShowAll() { showAll = !showAll; refresh(); }
function onRefresh() { refresh(); }

[
  ['on_mount', onMount], ['on_type', onType], ['on_umount', onUmount],
  ['on_ramdisk', onRamdisk], ['on_show_all', onShowAll], ['on_refresh', onRefresh],
  ['on_mount_select', onMountSelect],
].forEach(entry => {
  ui.on(entry[0], entry[1]);
});
app.on('visible', refresh);
app.on('hidden', () => {});
refresh();
