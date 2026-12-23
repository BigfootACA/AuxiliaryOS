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
let selectedTarget = '';
let showAll = false;
let pinOpen = false;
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
    native('mnt.pin_open', T('Enter PIN'), T('PIN not accepted. Wait before retrying.'));
  } catch (error) {
    if (pinOpen) { pinOpen = false; nav.pop(); }
    setStatus(nativeErrorText(error));
  }
}
function onPinDone(event) {
  if (!pinOpen) return;
  pinOpen = false;
  nav.pop();
  updateUnlock();
  if (event && event.user_data === 'unlocked')
    setStatus(T('Android data unlocked (read-only)'));
}
/* Left with the system's Back. */
function onResume() {
  if (pinOpen) { pinOpen = false; native('mnt.pin_close'); }
  refresh();
}
/* The options of the C program: -m/--mount SOURCE, a bare SOURCE, -r/--ramdisk. */
function launch(args) {
  let source = '';
  let ramdisk = false;
  for (let at = 0; at < args.length; at++) {
    const arg = args[at];
    if (typeof arg !== 'string') continue;
    if (arg === '--ramdisk' || arg === '-r') ramdisk = true;
    else if (arg === '--mount' || arg === '-m') source = String(args[++at] || '');
    else if (arg.indexOf('--mount=') === 0) source = arg.slice(8);
    else if (arg.indexOf('-m') === 0) source = arg.slice(2);
    else if (arg.charAt(0) !== '-') source = arg;
  }
  if (ramdisk && !source) { showRamdisk(''); return true; }
  if (source && !ramdisk) {
    mountValues = { source: source, target: '/mnt', type: '', options: 'rw,noatime' };
    showMount('');
    return true;
  }
  return false;
}
function bind(row) {
  const item = rows[row.index];
  return item ? {
    label: item.target, detail: item.detail || item.source + ' · ' + item.fstype +
      (item.readonly ? ' · ro' : ''), icon: 'drive',
    enabled: true, selected: item.target === selectedTarget,
  } : { label: '', enabled: false };
}
function select(row) {
  const item = rows[row.index];
  if (!item) return;
  selectedTarget = item.target;
  refreshRows();
}
function refreshRows() {
  if (!list) {
    list = ui.vlist(listHost, {
      count: rows.length, rowHeight: 56,
      bind: bind, activate: select,
    });
    ui.a11y(listHost, { label: T('Active mounts'),
      role: 'list', state: 'enabled' });
  }
  list.setCount(rows.length);
  list.refresh();
  ui.visible(emptyLabel, rows.length === 0);
  ui.enabled(unmountButton, !!selectedTarget);
  setStatus(rows.length + ' ' + T('mount points') +
    (selectedTarget ? ' · ' + selectedTarget : ''));
}
function refresh() {
  updateUnlock();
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
  const target = selectedTarget;
  if (!target) { setStatus(T('Select a mount point')); return; }
  confirmUmount(target, '');
}
function confirmUmount(target, message) {
  ui.dialog({ title: T('Unmount'), text: message ? target + '\n' + message : target,
    actions: [{ id: 'cancel', label: T('Cancel'), kind: 'cancel' },
      { id: 'confirm', label: T('Unmount'), kind: 'filled' }] }, result => {
      if (cancelled(result)) return;
      try { native('mnt.umount', target); }
      catch (error) { confirmUmount(target, nativeErrorText(error)); return; }
      selectedTarget = ''; refresh(); setStatus(T('Unmounted'));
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
app.on('newargs', args => { if (!pinOpen) launch(args || []); });
app.on('close', () => { native('mnt.pin_close'); return true; });
refresh();
if (!launch(app.args() || []) && updateUnlock()) onUnlock();
