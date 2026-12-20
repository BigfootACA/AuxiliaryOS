// SPDX-License-Identifier: LGPL-3.0-or-later
// Mount Manager — XML + JS + CSS + libaux-mount-manager.so

const srcInput = sys.call('ui.find', 'src_input');
const tgtInput = sys.call('ui.find', 'tgt_input');
const fsInput = sys.call('ui.find', 'fs_input');
const statusLbl = sys.call('ui.find', 'status_lbl');
const mountList = sys.call('ui.find', 'mount_list');

let selectedTarget = '';

function refresh() {
  let items = [];
  try {
    items = sys.call('mnt.list') || [];
  } catch (e) {
    sys.call('ui.text', statusLbl, 'Failed to read /proc/mounts');
    return;
  }
  sys.call(
    'ui.text',
    statusLbl,
    'Active mounts: ' + items.length +
      (selectedTarget ? (' | Selected: ' + selectedTarget) : '')
  );
  sys.call('ui.clear', mountList);
  for (let i = 0; i < items.length; i++) {
    const m = items[i];
    const row = sys.call('ui.create', mountList, 'm3_list_item', 'm_' + i);
    const mark = (m.target === selectedTarget) ? '* ' : '';
    sys.call('ui.text', row, mark + m.target + '  [' + m.fstype + ']  ' + m.source);
    sys.call('ui.listen', row, 'clicked', 'on_select', m.target);
  }
}

const subs = [];
subs.push(sys.call('ui.on', 'on_refresh', function () {
  refresh();
  sys.call('ui.snackbar', 'Mounts refreshed', 1400);
}));
subs.push(sys.call('ui.on', 'on_select', function (ev) {
  selectedTarget = ev && ev.user_data ? ev.user_data : '';
  sys.call('ui.text', tgtInput, selectedTarget);
  refresh();
}));
subs.push(sys.call('ui.on', 'on_mount', function () {
  const src = sys.call('ui.text', srcInput) || 'tmpfs';
  const tgt = sys.call('ui.text', tgtInput) || '';
  const fs = sys.call('ui.text', fsInput) || 'tmpfs';
  if (!tgt) {
    sys.call('ui.snackbar', 'Enter target mount path', 1800);
    return;
  }
  try {
    sys.call('mnt.mount', src, tgt, fs);
    sys.call('ui.snackbar', 'Mounted ' + tgt, 1800);
    refresh();
  } catch (e) {
    sys.call('ui.snackbar', 'Mount failed: ' + tgt, 2000);
  }
}));
subs.push(sys.call('ui.on', 'on_umount', function () {
  const tgt = sys.call('ui.text', tgtInput) || selectedTarget;
  if (!tgt) {
    sys.call('ui.snackbar', 'Select or enter target to unmount', 1800);
    return;
  }
  try {
    sys.call('mnt.umount', tgt);
    selectedTarget = '';
    sys.call('ui.snackbar', 'Unmounted ' + tgt, 1800);
    refresh();
  } catch (e) {
    sys.call('ui.snackbar', 'Unmount failed: ' + tgt, 2000);
  }
}));

refresh();
