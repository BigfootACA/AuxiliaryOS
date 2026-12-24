// SPDX-License-Identifier: LGPL-3.0-or-later

const T = tr;
const native = (name, ...args) => sys.call(name, ...args);
const find = name => ui.find(name);
const put = (handle, text) => ui.text(handle, text);

const status = find('status_lbl');
const listHost = find('mount_list');
const emptyLabel = find('empty_lbl');
const showAllButton = find('show_all_btn');
const unlockButton = find('unlock_btn');
const unmountButton = find('unmount_btn');
let rows = [];
let list = null;
let selectedKey = '';
let showAll = false;
let pinOpen = false;
/* What the list says once the PIN page is left. */
let pinNotice = '';
let pendingArgs = null;
let mountValues = { source: '', target: '/mnt', type: '', options: 'rw,noatime' };
let ramValues = { size: '16M', target: '/mnt/ramdisk' };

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
function cancelled(result) {
  return !result || result.id === 'cancel' || result.response === 'cancel';
}
function updateUnlock() {
  let locked = false;
  try { locked = native('mnt.ce_state') === 0; } catch (error) {}
  ui.visible(unlockButton, locked);
  return locked;
}
/* The digits are entered and checked in the native library. */
function onUnlock() {
  if (pinOpen) return;
  try {
    nav.push('pin_page', {});
    pinOpen = true;
    native('mnt.pin_open', T('PIN not accepted. Wait before retrying.'));
  } catch (error) {
    if (pinOpen) { pinOpen = false; pinNotice = nativeErrorText(error); nav.pop(); }
    else setStatus(nativeErrorText(error));
  }
}
function onPinDone(event) {
  if (!pinOpen) return;
  pinOpen = false;
  if (event && event.user_data === 'unlocked')
    pinNotice = T('Android data unlocked (read-only)');
  nav.pop();
  updateUnlock();
}
/* The PIN page resumes as it opens; the list does once it is left, also with the system's Back. */
function onResume(event) {
  if (event.view === 'pin_page') return;
  if (pinOpen) { pinOpen = false; native('mnt.pin_close'); }
  refresh();
  if (pinNotice) setStatus(pinNotice);
  pinNotice = '';
  /* A launch that came while the PIN was asked is answered now. */
  const args = pendingArgs;
  pendingArgs = null;
  if (args) launch(args);
}
/* Anyone may pass arguments: an absolute path with no .. and no control bytes. */
function launchPath(path) {
  return typeof path === 'string' && path.length <= 4096 && path.charAt(0) === '/' &&
    !/[\u0000-\u001f\u007f]/.test(path) && path.split('/').indexOf('..') < 0;
}
/* The declared options only; they fill in a dialog, which the user confirms. */
function launch(args) {
  if (args.length === 1 && args[0] === '--ramdisk') { showRamdisk(''); return true; }
  if (args.length === 2 && args[0] === '--mount' && launchPath(args[1])) {
    mountValues = { source: args[1], target: '/mnt', type: '', options: 'rw,noatime' };
    showMount('');
    return true;
  }
  return false;
}
/* Names one mount, not a row; the table changes on its own. */
function mountKey(item) {
  return item.mount_id + ':' + item.target.slice(-60);
}
function mountByKey(entries, key) { return entries.find(item => mountKey(item) === key); }
function bind(row) {
  const item = rows[row.index];
  return item ? {
    label: item.target, detail: item.detail || item.source + ' · ' + item.fstype +
      (item.readonly ? ' · ro' : ''), icon: 'drive',
    enabled: true, selected: mountKey(item) === selectedKey,
  } : { label: '', enabled: false };
}
function select(event) {
  const item = mountByKey(rows, event.key);
  if (!item) return;
  selectedKey = event.key;
  refreshRows();
}
function refreshRows() {
  if (!list) {
    list = ui.vlist(listHost, {
      count: rows.length, rowHeight: 56,
      bind: bind, activate: select, key: index => mountKey(rows[index]),
    });
    ui.a11y(listHost, { label: T('Active mounts'),
      role: 'list', state: 'enabled' });
  }
  list.setCount(rows.length);
  list.refresh();
  ui.visible(emptyLabel, rows.length === 0);
  const selected = mountByKey(rows, selectedKey);
  ui.enabled(unmountButton, !!selected);
  setStatus(rows.length + ' ' + T('mount points') +
    (selected ? ' · ' + selected.target : ''));
}
function refresh() {
  updateUnlock();
  try {
    rows = native('mnt.list', showAll) || [];
    if (selectedKey && !mountByKey(rows, selectedKey)) selectedKey = '';
    refreshRows();
  } catch (error) {
    rows = []; if (list) { list.setCount(0); list.refresh(); }
    setStatus(T('Read mount table failed') + ': ' + errorText(error));
  }
}
function filesystems() {
  let types = [];
  try { types = native('mnt.filesystems') || []; } catch (error) {}
  return types.length ? types : ['ext4'];
}
/* A failed attempt asks again with what was typed and why it failed. */
function showMount(message) {
  const types = filesystems();
  ui.dialog({ title: T('Add mount'), text: message, fields: [
    { name: 'source', label: T('Device'), value: mountValues.source,
      validate: text => text ? '' : T('Enter a device') },
    { name: 'target', label: T('Target'), value: mountValues.target,
      validate: text => text && text.charAt(0) === '/' ? '' : T('Enter an absolute target') },
    { name: 'type', label: T('Filesystem type'), type: 'select',
      options: types.map(type => ({ value: type, label: type })),
      value: types.indexOf(mountValues.type) >= 0 ? mountValues.type :
        types.indexOf('ext4') >= 0 ? 'ext4' : types[0] },
    { name: 'options', label: T('Options'), value: mountValues.options },
  ], actions: [
    { id: 'cancel', label: T('Cancel'), kind: 'cancel' },
    { id: 'mount', label: T('Mount'), kind: 'filled' },
  ] }, result => {
    if (cancelled(result)) return;
    const values = result.values || {};
    mountValues = { source: values.source || '', target: values.target || '',
      type: values.type || '', options: values.options || '' };
    try {
      native('mnt.mount', mountValues.source, mountValues.target, mountValues.type,
        mountValues.options);
    } catch (error) { showMount(nativeErrorText(error)); return; }
    refresh(); setStatus(T('Mounted'));
  });
}
function onMount() { showMount(''); }
function onUmount() {
  const item = mountByKey(rows, selectedKey);
  if (!item) { setStatus(T('Select a mount point')); return; }
  confirmUmount(selectedKey, item.target, '');
}
/*
 * The kernel unmounts by path, whatever is on top of it: go on only while the
 * mount confirmed is still that one.
 */
function stillOnTop(key, target) {
  let now = [];
  try { now = native('mnt.list', true) || []; } catch (error) { return false; }
  const there = now.filter(item => item.target === target);
  return there.length > 0 && mountKey(there[there.length - 1]) === key;
}
function confirmUmount(key, target, message) {
  ui.dialog({ title: T('Unmount'), text: message ? target + '\n' + message : target,
    actions: [{ id: 'cancel', label: T('Cancel'), kind: 'cancel' },
      { id: 'confirm', label: T('Unmount'), kind: 'filled' }] }, result => {
      if (cancelled(result)) return;
      if (!stillOnTop(key, target)) {
        selectedKey = ''; refresh();
        setStatus(T('The mount changed, select it again'));
        return;
      }
      try { native('mnt.umount', target); }
      catch (error) { confirmUmount(key, target, nativeErrorText(error)); return; }
      selectedKey = ''; refresh(); setStatus(T('Unmounted'));
    });
}
function showRamdisk(message) {
  ui.dialog({ title: T('RAM disk'), text: message, fields: [
    { name: 'size', label: T('Size'), value: ramValues.size,
      validate: text => text ? '' : T('Enter a size') },
    { name: 'target', label: T('Target'), value: ramValues.target,
      validate: text => text && text.charAt(0) === '/' ? '' : T('Enter an absolute target') },
  ], actions: [
    { id: 'cancel', label: T('Cancel'), kind: 'cancel' },
    { id: 'create', label: T('Create'), kind: 'filled' },
  ] }, result => {
    if (cancelled(result)) return;
    const values = result.values || {};
    ramValues = { size: values.size || '', target: values.target || '' };
    try {
      native('mnt.ramdisk_validate', ramValues.target, ramValues.size);
      native('mnt.ramdisk', ramValues.target, ramValues.size);
    } catch (error) { showRamdisk(nativeErrorText(error)); return; }
    refresh(); setStatus(T('RAM disk created'));
  });
}
function onRamdisk() { showRamdisk(''); }
function onShowAll() { showAll = !!ui.checked(showAllButton); refresh(); }

ui.on('on_mount', onMount);
ui.on('on_umount', onUmount);
ui.on('on_ramdisk', onRamdisk);
ui.on('on_show_all', onShowAll);
ui.on('on_refresh', refresh);
ui.on('on_unlock', onUnlock);
ui.on('mnt.pin_done', onPinDone);
nav.on('resume', onResume);
app.on('visible', refresh);
app.on('hidden', () => { if (pinOpen) { native('mnt.pin_close'); pinOpen = false; nav.pop(); } });
app.on('newargs', args => { if (pinOpen) pendingArgs = args || []; else launch(args || []); });
app.on('close', () => { native('mnt.pin_close'); return true; });
refresh();
if (!launch(app.args() || []) && updateUnlock()) onUnlock();
