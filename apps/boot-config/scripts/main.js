// SPDX-License-Identifier: LGPL-3.0-or-later
// Boot Configuration (BCD) — XML + JS + CSS + libaux-boot-config.so

const bcdPath = sys.call('ui.find', 'bcd_path');
const statusLbl = sys.call('ui.find', 'status_lbl');
const objList = sys.call('ui.find', 'obj_list');

sys.call('ui.text', bcdPath, '/efi/EFI/Microsoft/Boot/BCD');

const subs = [];
subs.push(sys.call('ui.on', 'on_open', function () {
  const p = sys.call('ui.text', bcdPath) || '';
  if (!p) { sys.call('ui.snackbar', 'Enter BCD path first', 1600); return; }
  let items;
  try {
    items = sys.call('bcd.list', p) || [];
  } catch (e) {
    sys.call('ui.text', statusLbl, 'Failed to open BCD store: ' + p);
    sys.call('ui.snackbar', 'Cannot open BCD store', 1800);
    return;
  }
  sys.call('ui.text', statusLbl, p + ' (' + items.length + ' objects)');
  sys.call('ui.clear', objList);
  for (let i = 0; i < items.length; i++) {
    const o = items[i];
    const row = sys.call('ui.create', objList, 'm3_list_item', 'bcd_' + i);
    sys.call('ui.text', row, (o.description || o.key || 'Object') + '  [' + (o.type || '') + ']');
  }
}));
