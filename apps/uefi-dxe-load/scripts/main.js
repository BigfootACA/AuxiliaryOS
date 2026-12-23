// SPDX-License-Identifier: LGPL-3.0-or-later
// UEFI DXE Load — XML + JS + libaux-uefi-dxe-load.so

const t = (value) => tr(value);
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
let dialogOpen = false;

function errorText(error, fallback) {
  return error && error.message ? String(error.message) : fallback;
}

ui.a11y(efiPath, { label: t('Image path'), role: 'textbox', state: 'enabled' });
ui.a11y(runtimeList, { label: t('EFI runtimes'), role: 'list', state: 'enabled' });
ui.a11y(efiList, { label: t('EFI files'), role: 'list', state: 'enabled' });

function runtimeText(item) {
  const kind = ['auto', 'el0', 'el1', 'native'][item.execution] || 'unknown';
  const state = ['live', 'dying', 'dead'][item.state] || 'unknown';
  return t('Runtime ') + item.id + (item.id <= 1 ? t(' (default)') : '') +
    ' — ' + kind + ', ' + state + ', ' + item.free_pages + '/' + item.pages + t(' pages free');
}

function refreshRuntimes() {
  let failed = false;
  try { runtimes = sys.call('dxe.runtimes') || []; }
  catch (e) {
    failed = true;
    runtimes = [];
    sys.call('ui.text', statusLbl, errorText(e, t('The EFI service is unavailable')));
  }
  if (runtimes.length && !runtimes.some((item) => item.id === selected.id))
    selected = { id: runtimes[0].id, generation: runtimes[0].generation };
  const bind = function (row) {
    const item = runtimes[row && row.index !== undefined ? row.index : row] || {};
    return { label: runtimeText(item), detail: '', enabled: true,
      selected: item.id === selected.id, indent: 0 };
  };
  if (!runtimeView) runtimeView = ui.vlist(runtimeList, {
    count: runtimes.length, rowHeight: 64, bind: bind,
    activate: function (event) { const item = runtimes[event.index]; if (item) { selected = { id: item.id, generation: item.generation }; refreshRuntimes(); } },
    select: function (event) { const item = runtimes[event.index]; if (item) selected = { id: item.id, generation: item.generation }; }
  });
  else {
    runtimeView.setCount(runtimes.length);
    runtimeView.refresh();
  }
  if (failed) return;
  if (!runtimes.length) sys.call('ui.text', statusLbl, t('No EFI runtime is registered'));
}

function scanFiles() {
  let failed = false;
  try { files = sys.call('dxe.files') || []; }
  catch (e) {
    failed = true;
    files = [];
    sys.call('ui.text', statusLbl, errorText(e, t('Cannot scan /efi')));
  }
  const bind = function (row) {
    const path = files[row && row.index !== undefined ? row.index : row] || '';
    return { label: path, detail: '', enabled: true, selected: false, indent: 0 };
  };
  if (!fileView) fileView = ui.vlist(efiList, {
    count: files.length, rowHeight: 64, bind: bind,
    activate: function (event) { const path = files[event.index]; if (path) sys.call('ui.text', efiPath, path); },
    select: function (event) { const path = files[event.index]; if (path) sys.call('ui.text', efiPath, path); }
  });
  else {
    fileView.setCount(files.length);
    fileView.refresh();
  }
  if (failed) return;
  sys.call('ui.text', statusLbl, t('Found ') + files.length + t(' EFI image(s) under /efi'));
}

function options() {
  return (sys.call('ui.text', efiOptions) || '').split('\n').filter((word) => word.length).join('\n');
}

function applyArgs() {
  const args = app.args();
  const values = Array.isArray(args) ? args : [];
  const path = values.find((value) => typeof value === 'string' &&
    value.indexOf('/efi/') === 0 && value.indexOf('/../') < 0);
  if (path) sys.call('ui.text', efiPath, path);
}

const subs = [];
subs.push(sys.call('ui.on', 'on_refresh', refreshRuntimes));
subs.push(sys.call('ui.on', 'on_scan', scanFiles));
subs.push(sys.call('ui.on', 'on_shell', function () {
  const path = sys.call('ui.text', efiPath) || '/efi/Shell.efi';
  try { sys.call('dxe.shell', path); sys.call('ui.text', statusLbl, t('UEFI Shell started')); }
  catch (e) {
    sys.call('ui.text', statusLbl, t('UEFI Shell failed: ') + errorText(e, path));
  }
}));
subs.push(sys.call('ui.on', 'on_unload', function () {
  if (dialogOpen) return;
  dialogOpen = true;
  ui.dialog({ title: t('Unload runtime'), text: t('Every EFI application in this runtime will stop.'),
    actions: [{ id: 'cancel', label: t('Cancel'), kind: 'cancel' },
      { id: 'unload', label: t('Unload'), kind: 'filled' }] }, function (reply) {
    dialogOpen = false;
    if (!reply || reply.id !== 'unload') return;
    try { sys.call('dxe.unload', selected.id, selected.generation); sys.call('ui.text', statusLbl, t('Runtime ') + selected.id + t(' unloaded')); refreshRuntimes(); }
    catch (e) {
      sys.call('ui.text', statusLbl, t('Runtime unload failed: ') + errorText(e, ''));
    }
  });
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
  if (dialogOpen) return;
  const path = sys.call('ui.text', efiPath) || '';
  if (!path) { sys.call('ui.text', statusLbl, t('Select an EFI image first')); return; }
  dialogOpen = true;
  ui.dialog({ title: t('Load DXE'), text: t('Load this EFI image in the selected runtime?'),
    actions: [{ id: 'cancel', label: t('Cancel'), kind: 'cancel' },
      { id: 'load', label: t('Load'), kind: 'filled' }] }, function (reply) {
    dialogOpen = false;
    if (!reply || reply.id !== 'load') return;
    sys.call('ui.text', statusLbl, t('Loading ') + path + '...');
    try {
      const result = sys.call('dxe.load', { path: path, runtime: selected.id,
        generation: selected.generation, options: options() });
      if (result && result.status !== undefined) {
        sys.call('ui.text', statusLbl, t('Loaded ') + path + ' (EFI_STATUS=0x' +
          Number(result.status).toString(16) + ', exit ' + result.exit_code + ')');
        refreshRuntimes();
      }
    } catch (e) {
      sys.call('ui.text', statusLbl, t('Failed to load ') + errorText(e, path));
    }
  });
}));

app.on('newargs', function () { applyArgs(); scanFiles(); });
app.on('hidden', function () { dialogOpen = false; });
app.on('close', function () { return true; });
applyArgs();
refreshRuntimes();
scanFiles();
