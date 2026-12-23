// SPDX-License-Identifier: LGPL-3.0-or-later
// UEFI DXE Load — XML + JS + libaux-uefi-dxe-load.so

const efiPath = sys.call('ui.find', 'efi_path');
const efiOptions = sys.call('ui.find', 'efi_options');
const statusLbl = sys.call('ui.find', 'status_lbl');
const runtimeList = sys.call('ui.find', 'runtime_list');
const efiList = sys.call('ui.find', 'efi_list');
const loadBtn = sys.call('ui.find', 'btn_load');

const defaultRuntime = 1;
let runtimes = [];
let selectedKey = null;
let runtimeView = null;
let fileView = null;
let files = [];
let dialogOpen = false;
let loading = null;
let unloading = null;
let loadQuiet = false;

ui.a11y(efiPath, { label: tr('EFI image'), role: 'textbox', state: 'enabled' });
ui.a11y(runtimeList, { label: tr('Runtime'), role: 'list', state: 'enabled' });
ui.a11y(efiList, { label: tr('EFI files'), role: 'list', state: 'enabled' });

/* The C messages are printf formats; their values come in order. */
function format(text) {
  const values = Array.prototype.slice.call(arguments, 1);
  return tr(text).replace(/%(llu|zu|s|d)/g, function () { return String(values.shift()); });
}

function status(text) {
  sys.call('ui.text', statusLbl, text);
}

function errorText(error) {
  return error && error.message ? String(error.message) : String(error);
}

function syncBusy() {
  sys.call('ui.enabled', loadBtn, !loading);
}

function runtimeByKey(key) {
  return runtimes.find((item) => String(item.id) === String(key));
}

function refreshRuntimes(report) {
  let failed = '';
  try { runtimes = sys.call('dxe.runtimes') || []; }
  catch (e) {
    runtimes = [];
    failed = errorText(e);
  }
  if (!runtimeByKey(selectedKey)) selectedKey = null;
  const bind = function (row) {
    const item = runtimes[row.index];
    if (!item) return {};
    const kind = ['auto', 'el0', 'el1', 'native'][item.execution] || 'unknown';
    const state = ['live', 'dying', 'dead'][item.state] || 'unknown';
    return {
      label: format(item.id <= defaultRuntime ? 'Runtime %llu (default)' : 'Runtime %llu', item.id),
      detail: kind + ', ' + state + ', ' + item.free_pages + '/' + item.pages + ' pages free',
      selected: String(item.id) === String(selectedKey)
    };
  };
  if (!runtimeView) runtimeView = ui.vlist(runtimeList, {
    count: runtimes.length, rowHeight: 64, bind: bind,
    key: function (index) { return runtimes[index] ? runtimes[index].id : ''; },
    select: function (event) { selectedKey = event.key; }
  });
  else {
    runtimeView.setCount(runtimes.length);
    runtimeView.refresh();
  }
  if (failed) status(failed);
  else if (!runtimes.length) status(tr('No EFI runtime is registered'));
  else if (report) status(format('%zu runtimes', runtimes.length));
}

/* The selected runtime, or the default one when nothing is selected. */
function target() {
  const item = runtimeByKey(selectedKey);
  return item ? { id: item.id, generation: item.generation } :
    { id: defaultRuntime, generation: 0 };
}

/* A runtime that was released and created again has another generation. */
function targetChanged(captured) {
  if (!captured.generation) return false;
  refreshRuntimes(false);
  const item = runtimeByKey(captured.id);
  return !item || Number(item.generation) !== Number(captured.generation);
}

function scanFiles() {
  try { files = sys.call('dxe.files') || []; }
  catch (e) {
    files = [];
    status(errorText(e));
  }
  const bind = function (row) {
    return { label: files[row.index] || '' };
  };
  if (!fileView) fileView = ui.vlist(efiList, {
    count: files.length, rowHeight: 64, bind: bind,
    key: function (index) { return files[index] || ''; },
    select: function (event) {
      if (files.indexOf(event.key) >= 0) sys.call('ui.text', efiPath, event.key);
    }
  });
  else {
    fileView.setCount(files.length);
    fileView.refresh();
  }
}

function options() {
  return (sys.call('ui.text', efiOptions) || '').split('\n').filter((word) => word.length).join('\n');
}

function applyArgs() {
  const args = app.args();
  const values = Array.isArray(args) ? args : [];
  const path = values.find((value) => typeof value === 'string' && value.indexOf('/') === 0);
  if (path) sys.call('ui.text', efiPath, path);
}

const subs = [];
subs.push(sys.call('ui.on', 'on_refresh', function () { refreshRuntimes(true); }));
subs.push(sys.call('ui.on', 'on_scan', scanFiles));
subs.push(sys.call('ui.on', 'on_browse', function () {
  try { sys.call('dxe.choose', tr('Choose an EFI image')); }
  catch (e) { status(errorText(e)); }
}));
subs.push(sys.call('ui.on', 'dxe.chooser_ready', function () {
  let state;
  try { state = sys.call('dxe.choose_poll'); }
  catch (e) { status(errorText(e)); return; }
  if (!state || !state.done) return;
  if (state.error) {
    status(state.message === 'Operation canceled' ? tr('File selection canceled') : state.message);
    return;
  }
  sys.call('ui.text', efiPath, state.path);
  status(tr('Selected an EFI image'));
}));
subs.push(sys.call('ui.on', 'on_shell', function () {
  try {
    const image = sys.call('dxe.shell', sys.call('ui.text', efiPath) || '');
    if (image) status(format('UEFI Shell: %s', image));
  } catch (e) {
    status(tr('UEFI Shell image not found (/efi/Shell.efi). Mount ESP or select an image.') +
      ' (' + errorText(e) + ')');
  }
}));
subs.push(sys.call('ui.on', 'on_unload', function () {
  if (dialogOpen) return;
  const captured = target();
  dialogOpen = true;
  ui.dialog({ title: tr('Unload'), text: format('Unload runtime %llu?', captured.id) + '\n' +
    tr('Every EFI application in it stops; an idle runtime is released.'),
    actions: [{ id: 'cancel', label: tr('Cancel'), kind: 'cancel' },
      { id: 'unload', label: tr('Unload'), kind: 'filled' }] }, function (reply) {
    dialogOpen = false;
    if (!reply || reply.id !== 'unload') return;
    if (unloading) { status(tr('An unload is already running')); return; }
    if (targetChanged(captured)) {
      status(tr('The selected runtime changed; choose it again'));
      return;
    }
    status(format('Unloading runtime %llu...', captured.id));
    try {
      sys.call('dxe.unload', captured.id, captured.generation);
      unloading = captured;
      if (loading) loadQuiet = true;
    } catch (e) { status(errorText(e)); }
  });
}));
subs.push(sys.call('ui.on', 'dxe_unload_done', function (event) {
  const captured = unloading;
  unloading = null;
  sys.call('dxe.finish', 'unload');
  refreshRuntimes(false);
  if (event.error) status(event.result || String(event.error));
  else if (captured) status(format('Runtime %llu unloaded', captured.id));
}));
subs.push(sys.call('ui.on', 'dxe_load_done', function (event) {
  const path = loading;
  const quiet = loadQuiet;
  loading = null;
  loadQuiet = false;
  sys.call('dxe.finish', 'load');
  syncBusy();
  refreshRuntimes(false);
  if (quiet) return;
  if (event.error) status(event.result || String(event.error));
  else status(format('Loaded %s: %s', path, event.result || ''));
}));
subs.push(sys.call('ui.on', 'on_load', function () {
  if (dialogOpen) return;
  const path = sys.call('ui.text', efiPath) || '';
  if (path.indexOf('/efi/') !== 0) {
    status(tr('EFI images must be under /efi'));
    return;
  }
  let token;
  try { token = sys.call('dxe.pin', path); }
  catch (e) {
    status(path + ': ' + errorText(e));
    return;
  }
  const captured = target();
  const words = options();
  dialogOpen = true;
  ui.dialog({ title: tr('Load DXE'), text: format("Load UEFI Driver (DXE) '%s'?", path) + '\n' +
    tr('The image runs isolated in the selected EFI runtime.'),
    actions: [{ id: 'cancel', label: tr('Cancel'), kind: 'cancel' },
      { id: 'load', label: tr('Load'), kind: 'filled' }] }, function (reply) {
    dialogOpen = false;
    if (!reply || reply.id !== 'load') return;
    if (loading) { status(tr('A load is already running')); return; }
    if (targetChanged(captured)) {
      status(tr('The selected runtime changed; choose it again'));
      return;
    }
    status(format('Loading %s...', path));
    try {
      sys.call('dxe.load', {
        runtime: captured.id, generation: captured.generation,
        options: words, token: token
      });
      loading = path;
      syncBusy();
    } catch (e) { status(errorText(e)); }
  });
}));

app.on('newargs', function () { applyArgs(); scanFiles(); });
app.on('close', function () { return true; });
applyArgs();
refreshRuntimes(true);
scanFiles();
