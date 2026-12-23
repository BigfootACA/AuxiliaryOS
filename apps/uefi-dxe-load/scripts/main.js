// SPDX-License-Identifier: LGPL-3.0-or-later
// UEFI DXE Load — XML + JS + libaux-uefi-dxe-load.so

const t = (value) => typeof tr === 'function' ? tr(value) : value;
const efiPath = sys.call('ui.find', 'efi_path');
const efiOptions = sys.call('ui.find', 'efi_options');
const statusLbl = sys.call('ui.find', 'status_lbl');
const runtimeList = sys.call('ui.find', 'runtime_list');
const efiList = sys.call('ui.find', 'efi_list');

let runtimes = [];
let selected = { id: 1, generation: 0 };
let runtimeView = null;
let fileView = null;
let files = [];

try {
  sys.call('ui.a11y', efiPath, { label: t('Image path'), role: 'textbox', state: 'enabled' });
  sys.call('ui.a11y', runtimeList, { label: t('EFI runtimes'), role: 'list', state: 'enabled' });
  sys.call('ui.a11y', efiList, { label: t('EFI files'), role: 'list', state: 'enabled' });
} catch (e) {}

function runtimeText(item) {
  const kind = ['auto', 'el0', 'el1', 'native'][item.execution] || 'unknown';
  const state = ['live', 'dying', 'dead'][item.state] || 'unknown';
  return t('Runtime ') + item.id + (item.id <= 1 ? t(' (default)') : '') +
    ' — ' + kind + ', ' + state + ', ' + item.free_pages + '/' + item.pages + t(' pages free');
}

function refreshRuntimes() {
  try { runtimes = sys.call('dxe.runtimes') || []; }
  catch (e) { runtimes = []; sys.call('ui.text', statusLbl, t('The EFI service is unavailable')); }
  if (runtimes.length && !runtimes.some((item) => item.id === selected.id))
    selected = { id: runtimes[0].id, generation: runtimes[0].generation };
  const bind = function (row) {
    const item = runtimes[row && row.index !== undefined ? row.index : row] || {};
    return { label: runtimeText(item), detail: '', enabled: true,
      selected: item.id === selected.id, indent: 0 };
  };
  if (!runtimeView) runtimeView = sys.call('ui.vlist', runtimeList, {
    count: runtimes.length, bind: bind,
    activate: function (event) { const item = runtimes[event.index]; if (item) { selected = { id: item.id, generation: item.generation }; refreshRuntimes(); } },
    select: function (event) { const item = runtimes[event.index]; if (item) selected = { id: item.id, generation: item.generation }; }
  });
  else {
    sys.call('ui.vlist.setCount', runtimeView, runtimes.length);
    sys.call('ui.vlist.refresh', runtimeView);
  }
  if (!runtimes.length) sys.call('ui.text', statusLbl, t('No EFI runtime is registered'));
}

function scanFiles() {
  try { files = sys.call('dxe.files') || []; } catch (e) { files = []; }
  const bind = function (row) {
    const path = files[row && row.index !== undefined ? row.index : row] || '';
    return { label: path, detail: '', enabled: true, selected: false, indent: 0 };
  };
  if (!fileView) fileView = sys.call('ui.vlist', efiList, {
    count: files.length, bind: bind,
    activate: function (event) { const path = files[event.index]; if (path) sys.call('ui.text', efiPath, path); },
    select: function (event) { const path = files[event.index]; if (path) sys.call('ui.text', efiPath, path); }
  });
  else {
    sys.call('ui.vlist.setCount', fileView, files.length);
    sys.call('ui.vlist.refresh', fileView);
  }
  sys.call('ui.text', statusLbl, t('Found ') + files.length + t(' EFI image(s) under /efi'));
}

function options() {
  return (sys.call('ui.text', efiOptions) || '').split('\n').filter((word) => word.length).join('\n');
}

const subs = [];
subs.push(sys.call('ui.on', 'on_refresh', refreshRuntimes));
subs.push(sys.call('ui.on', 'on_scan', scanFiles));
subs.push(sys.call('ui.on', 'on_shell', function () {
  const path = sys.call('ui.text', efiPath) || '/efi/Shell.efi';
  try { sys.call('dxe.shell', path); sys.call('ui.text', statusLbl, t('UEFI Shell started')); }
  catch (e) { sys.call('ui.text', statusLbl, t('UEFI Shell image not found: ') + path); }
}));
subs.push(sys.call('ui.on', 'on_unload', function () {
  try { sys.call('dxe.unload', selected.id, selected.generation); sys.call('ui.text', statusLbl, t('Runtime ') + selected.id + t(' unloaded')); refreshRuntimes(); }
  catch (e) { sys.call('ui.text', statusLbl, t('Runtime unload failed')); }
}));
subs.push(sys.call('ui.on', 'dxe_load_done', function (event) {
  if (event && event.error) {
    sys.call('ui.text', statusLbl, t('Failed to load EFI image'));
    return;
  }
  sys.call('ui.text', statusLbl, t('EFI image finished') +
    (event && event.result ? ': ' + event.result : ''));
  refreshRuntimes();
}));
subs.push(sys.call('ui.on', 'dxe_shell_done', function (event) {
  sys.call('ui.text', statusLbl, event && event.error ?
    t('UEFI Shell failed') : t('UEFI Shell exited'));
}));
subs.push(sys.call('ui.on', 'on_load', function () {
  const path = sys.call('ui.text', efiPath) || '';
  if (!path) { sys.call('ui.text', statusLbl, t('Select an EFI image first')); return; }
  sys.call('ui.text', statusLbl, t('Loading ') + path + '...');
  try {
    const reply = sys.call('dxe.load', { path: path, runtime: selected.id,
      generation: selected.generation, options: options() });
    if (reply && reply.status !== undefined) {
      sys.call('ui.text', statusLbl, t('Loaded ') + path + ' (EFI_STATUS=0x' +
        Number(reply.status).toString(16) + ', exit ' + reply.exit_code + ')');
      refreshRuntimes();
    }
  } catch (e) { sys.call('ui.text', statusLbl, t('Failed to load ') + path); }
}));

refreshRuntimes();
scanFiles();
