// SPDX-License-Identifier: LGPL-3.0-or-later
// UEFI DXE Load — XML + JS + CSS + libaux-uefi-dxe-load.so

const efiPath = sys.call('ui.find', 'efi_path');
const statusLbl = sys.call('ui.find', 'status_lbl');
const efiList = sys.call('ui.find', 'efi_list');

function scan() {
  let files = [];
  try {
    files = sys.call('dxe.scan') || [];
  } catch (e) {}
  sys.call('ui.text', statusLbl, 'Found ' + files.length + ' EFI image(s) under /efi');
  sys.call('ui.clear', efiList);
  if (!files.length) {
    const empty = sys.call('ui.create', efiList, 'm3_list_item', 'empty');
    sys.call('ui.text', empty, 'No .efi binaries found in /efi');
    return;
  }
  for (let i = 0; i < files.length; i++) {
    const row = sys.call('ui.create', efiList, 'm3_list_item', 'e_' + i);
    sys.call('ui.text', row, files[i]);
    sys.call('ui.listen', row, 'clicked', 'on_select', files[i]);
  }
}

const subs = [];
subs.push(sys.call('ui.on', 'on_scan', function () {
  scan();
  sys.call('ui.snackbar', 'Scanned /efi', 1400);
}));
subs.push(sys.call('ui.on', 'on_select', function (ev) {
  const p = ev && ev.user_data ? ev.user_data : '';
  sys.call('ui.text', efiPath, p);
}));
subs.push(sys.call('ui.on', 'on_load', function () {
  const p = sys.call('ui.text', efiPath) || '';
  if (!p) { sys.call('ui.snackbar', 'Select an EFI file first', 1600); return; }
  try {
    sys.call('dxe.load', p);
    sys.call('ui.text', statusLbl, 'Loaded ' + p);
    sys.call('ui.snackbar', 'DXE image executed', 1800);
  } catch (e) {
    sys.call('ui.text', statusLbl, 'Failed to load ' + p);
    sys.call('ui.snackbar', 'UEFI DXE load failed', 2000);
  }
}));

scan();
