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
let selectedKey = 1;
let runtimeView = null;
let fileView = null;
let files = [];
let dialogOpen = false;
let busy = '';
let runtimeError = false;

const loadBtn = sys.call('ui.find', 'btn_load');
const unloadBtn = sys.call('ui.find', 'btn_unload');
const shellBtn = sys.call('ui.find', 'btn_shell');
const refreshBtn = sys.call('ui.find', 'btn_refresh');
const scanBtn = sys.call('ui.find', 'btn_scan');
const browseBtn = sys.call('ui.find', 'btn_browse');

function errorText(error, fallback) {
  return error && error.message ? String(error.message) : fallback;
}

ui.a11y(efiPath, { label: t('Image path'), role: 'textbox', state: 'enabled' });
ui.a11y(runtimeList, { label: t('EFI runtimes'), role: 'list', state: 'enabled' });
ui.a11y(efiList, { label: t('EFI files'), role: 'list', state: 'enabled' });
sys.call('ui.enabled', efiPath, false);

function runtimeText(item) {
  const kind = ['auto', 'el0', 'el1', 'native'][item.execution] || 'unknown';
  const state = ['live', 'dying', 'dead'][item.state] || 'unknown';
  return t('Runtime ') + item.id + (item.id <= 1 ? t(' (default)') : '') +
    ' — ' + kind + ', ' + state + ', ' + item.free_pages + '/' + item.pages + t(' pages free');
}

function runtimeByKey(key) {
  return runtimes.find((item) => item && key !== undefined && key !== null &&
    String(item.id) === String(key));
}

function refreshRuntimes() {
  let failed = false;
  try { runtimes = sys.call('dxe.runtimes') || []; }
  catch (e) {
    failed = true;
    runtimeError = true;
    runtimes = [];
    sys.call('ui.text', statusLbl, errorText(e, t('The EFI service is unavailable')));
  }
  const current = runtimeByKey(selectedKey);
  if (current) {
    selected = { id: current.id, generation: current.generation };
  } else if (runtimes.length) {
    selectedKey = runtimes[0].id;
    selected = { id: runtimes[0].id, generation: runtimes[0].generation };
  }
  const bind = function (row) {
    const item = runtimes[row && row.index !== undefined ? row.index : row] || {};
    return { label: runtimeText(item), detail: '', enabled: true,
      selected: item.id === selected.id, indent: 0 };
  };
  if (!runtimeView) runtimeView = ui.vlist(runtimeList, {
    count: runtimes.length, rowHeight: 64, bind: bind,
    key: function (index) { return runtimes[index] ? runtimes[index].id : ''; },
    select: function (event) {
      const key = event && event.key;
      const item = runtimeByKey(key);
      if (item) {
        selectedKey = key;
        selected = { id: item.id, generation: item.generation };
      }
    }
  });
  else {
    runtimeView.setCount(runtimes.length);
    runtimeView.refresh();
  }
  if (failed) return;
  runtimeError = false;
  if (!runtimes.length) {
    runtimeError = true;
    sys.call('ui.text', statusLbl, t('No EFI runtime is registered'));
  }
}

function setBusy(value) {
  busy = value || '';
  const enabled = !busy;
  [loadBtn, unloadBtn, shellBtn, refreshBtn, scanBtn, browseBtn].forEach((button) => {
    try { sys.call('ui.enabled', button, enabled); } catch (e) {}
  });
}

function runtimeMatches(snapshot) {
  const current = runtimes.find((item) => item.id === snapshot.id);
  return !!current && Number(current.generation) === Number(snapshot.generation);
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
    key: function (index) { return files[index] || ''; },
    select: function (event) {
      const key = event && event.key;
      const path = files.find((candidate) => candidate === key);
      if (path) {
        try { sys.call('dxe.clear_choice'); } catch (e) {}
        sys.call('ui.text', efiPath, path);
      }
    }
  });
  else {
    fileView.setCount(files.length);
    fileView.refresh();
  }
  if (failed) return;
  if (!runtimeError)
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
  if (path) {
    try { sys.call('dxe.clear_choice'); } catch (e) {}
    sys.call('ui.text', efiPath, path);
  }
}

const subs = [];
subs.push(sys.call('ui.on', 'on_refresh', refreshRuntimes));
subs.push(sys.call('ui.on', 'on_scan', scanFiles));
subs.push(sys.call('ui.on', 'on_browse', function () {
  if (busy) return;
  try {
    sys.call('dxe.choose');
    sys.call('ui.text', statusLbl, t('Choose an EFI image...'));
  } catch (e) {
    sys.call('ui.text', statusLbl, t('Cannot open file chooser: ') + errorText(e, ''));
  }
}));
subs.push(sys.call('ui.on', 'dxe.chooser_ready', function () {
  let state;
  try { state = sys.call('dxe.choose_poll'); } catch (e) { return; }
  if (!state || !state.done) return;
  if (state.error) {
    sys.call('ui.text', statusLbl, t('File selection failed: ') + state.error);
    return;
  }
  sys.call('ui.text', efiPath, state.path || '');
  sys.call('ui.text', statusLbl, t('Selected EFI image: ') + (state.path || ''));
}));
subs.push(sys.call('ui.on', 'on_shell', function () {
  if (busy) return;
  const typed = sys.call('ui.text', efiPath) || '';
  const candidates = typed ? [typed] :
    ['/efi/Shell.efi', '/efi/BOOT/Shell.efi', '/kifs/efi/Shell.efi', '/boot/efi/Shell.efi'];
  let lastError = t('UEFI Shell image not found');
  for (const path of candidates) {
    try {
      setBusy('shell');
      sys.call('dxe.shell', path);
      sys.call('ui.text', statusLbl, t('UEFI Shell started: ') + path);
      return;
    } catch (e) {
      lastError = errorText(e, path);
      setBusy('');
    }
  }
  sys.call('ui.text', statusLbl, t('UEFI Shell failed: ') + lastError);
}));
subs.push(sys.call('ui.on', 'on_unload', function () {
  if (dialogOpen || busy) return;
  const item = runtimeByKey(selectedKey);
  if (!item) {
    sys.call('ui.text', statusLbl, t('Select an EFI runtime first'));
    return;
  }
  const captured = { key: selectedKey, id: item.id, generation: item.generation };
  dialogOpen = true;
  ui.dialog({ title: t('Unload runtime'), text: t('Runtime ') + captured.id + t(': every EFI application will stop and idle pages will be released.'),
    actions: [{ id: 'cancel', label: t('Cancel'), kind: 'cancel' },
      { id: 'unload', label: t('Unload'), kind: 'filled' }] }, function (reply) {
    dialogOpen = false;
    if (!reply || reply.id !== 'unload') return;
    refreshRuntimes();
    if (!runtimeByKey(captured.key) || !runtimeMatches(captured)) {
      sys.call('ui.text', statusLbl, t('The selected runtime changed; choose it again'));
      return;
    }
    setBusy('unload');
    try { sys.call('dxe.unload', captured.id, captured.generation); sys.call('ui.text', statusLbl, t('Runtime ') + captured.id + t(' unloaded')); refreshRuntimes(); }
    catch (e) {
      sys.call('ui.text', statusLbl, t('Runtime unload failed: ') + errorText(e, ''));
    } finally { setBusy(''); }
  });
}));
subs.push(sys.call('ui.on', 'dxe_load_done', function (event) {
  try { sys.call('dxe.finish'); } catch (e) {}
  setBusy('');
  if (event && event.error) {
    sys.call('ui.text', statusLbl, t('Failed to load EFI image: ') +
      (event.result || event.error));
    return;
  }
  sys.call('ui.text', statusLbl, t('EFI image finished') +
    (event && event.result ? ': ' + event.result : ''));
  refreshRuntimes();
}));
subs.push(sys.call('ui.on', 'dxe_shell_done', function (event) {
  setBusy('');
  sys.call('ui.text', statusLbl, event && event.error ?
    t('UEFI Shell failed: ') + (event.result || event.error) : t('UEFI Shell exited'));
}));
subs.push(sys.call('ui.on', 'on_load', function () {
  if (dialogOpen || busy) return;
  const path = sys.call('ui.text', efiPath) || '';
  const runtime = runtimeByKey(selectedKey);
  let choiceReady = false;
  try { choiceReady = !!sys.call('dxe.choice_ready'); } catch (e) {}
  if (!path || !choiceReady) {
    sys.call('ui.text', statusLbl, t('Choose an EFI image first'));
    return;
  }
  if (!runtime) { sys.call('ui.text', statusLbl, t('Select an EFI runtime first')); return; }
  const captured = { path: path, runtimeKey: selectedKey, runtime: runtime.id,
    generation: runtime.generation,
    options: options() };
  dialogOpen = true;
  ui.dialog({ title: t('Load DXE'), text: t('Load ') + captured.path + t(' in runtime ') +
    captured.runtime + t(' (the image runs isolated in that runtime)?'),
    actions: [{ id: 'cancel', label: t('Cancel'), kind: 'cancel' },
      { id: 'load', label: t('Load'), kind: 'filled' }] }, function (reply) {
    dialogOpen = false;
    if (!reply || reply.id !== 'load') return;
    refreshRuntimes();
    if (!runtimeByKey(captured.runtimeKey) ||
        !runtimeMatches({ id: captured.runtime, generation: captured.generation })) {
      sys.call('ui.text', statusLbl, t('The selected runtime changed; choose it again'));
      return;
    }
    setBusy('load');
    sys.call('ui.text', statusLbl, t('Loading ') + captured.path + '...');
    try {
      const result = sys.call('dxe.load', {
        runtime: captured.runtime, generation: captured.generation,
        options: captured.options
      });
      if (result && result.status !== undefined) {
        sys.call('ui.text', statusLbl, t('Loaded ') + path + ' (EFI_STATUS=0x' +
          Number(result.status).toString(16) + ', exit ' + result.exit_code + ')');
        refreshRuntimes();
      }
    } catch (e) {
      setBusy('');
      sys.call('ui.text', statusLbl, t('Failed to load ') + errorText(e, captured.path));
    }
  });
}));

app.on('newargs', function () { applyArgs(); scanFiles(); });
app.on('hidden', function () { dialogOpen = false; });
app.on('close', function () { return true; });
applyArgs();
refreshRuntimes();
scanFiles();
