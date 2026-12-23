// SPDX-License-Identifier: LGPL-3.0-or-later
// Boot Manager — XML + JS + libaux-bootmenu.so

const t = (value) => tr(value);
const root = sys.call('ui.find', 'root');
const statusLbl = sys.call('ui.find', 'status_lbl');
const entryList = sys.call('ui.find', 'entry_list');
const itemPanel = sys.call('ui.find', 'item_panel');
const backBtn = sys.call('ui.find', 'back_btn');
const bootBtn = sys.call('ui.find', 'btn_boot');

let entries = [];
let servicePolicy = { order: '', hidden: '', nextId: '' };
let cliPolicy = { order: '', hidden: '', defaultId: 'auxiliaryos', nextId: '' };
let selectedId = '';
let selectedKey = '';
let folder = '';
let entryView = null;
let bootPending = false;
let bootingId = '';
let bootingKey = '';
let autobootCancelled = false;

ui.a11y(entryList, { label: t('Boot entries'), role: 'list', state: 'enabled' });
ui.a11y(statusLbl, { label: t('Boot status'), role: 'status', state: 'enabled' });

function parseArgs() {
  const raw = app.args();
  const values = Array.isArray(raw) ? raw : [];
  const result = { order: '', hidden: '', defaultId: 'auxiliaryos', nextId: '' };
  for (let i = 0; i < values.length; i++) {
    if (typeof values[i] !== 'string') continue;
    const arg = values[i];
    if (arg === '--order') result.order = String(values[++i] || '');
    else if (arg === '--hidden') result.hidden = String(values[++i] || '');
    else if (arg === '--default') result.defaultId = String(values[++i] || 'auxiliaryos');
    else if (arg === '--next') result.nextId = String(values[++i] || '');
    else if (arg.indexOf('--order=') === 0) result.order = arg.slice(8);
    else if (arg.indexOf('--hidden=') === 0) result.hidden = arg.slice(9);
    else if (arg.indexOf('--default=') === 0) result.defaultId = arg.slice(10);
    else if (arg.indexOf('--next=') === 0) result.nextId = arg.slice(7);
  }
  cliPolicy = result;
}

function cancelAutoboot() {
  if (autobootCancelled) return;
  try { sys.call('bootm.cancel_autoboot'); } catch (e) { /* app mode has none */ }
  autobootCancelled = true;
}

function csv(value) {
  return String(value || '').split(',').map((part) => part.trim()).filter((part) => part);
}

function policyEntries(source) {
  const hidden = csv(cliPolicy.hidden || servicePolicy.hidden);
  const order = csv(cliPolicy.order || servicePolicy.order);
  const result = source.filter((item) => hidden.indexOf(item.id) < 0);
  const ordered = [];
  order.forEach((id) => {
    const found = result.find((item) => item.id === id);
    if (found) ordered.push(found);
  });
  result.forEach((item) => { if (ordered.indexOf(item) < 0) ordered.push(item); });
  return ordered;
}

function visibleEntries() {
  return policyEntries(entries).filter((item) => (item.parent || '') === folder);
}

function keyMatches(item, key) {
  return !!item && key !== undefined && key !== null &&
    String(item.id) === String(key);
}

function entryLabel(item) {
  return (item.bad ? '! ' : '') + (item.id === selectedId ? '* ' : '') +
    (item.title || item.name || item.id);
}

function setBootBusy(busy) {
  bootPending = busy;
  try { sys.call('ui.enabled', bootBtn, !busy && visibleEntries().length > 0); } catch (e) {}
}

function bindEntryList() {
  const rows = visibleEntries();
  if (!entryView) {
    entryView = ui.vlist(entryList, {
      count: rows.length,
      rowHeight: 64,
      bind: function (row) {
        const index = row && row.index !== undefined ? row.index : row;
        const current = visibleEntries();
        const item = current[index] || {};
        return {
          label: entryLabel(item),
          detail: item.detail || item.backend || '',
          icon: item.icon || '',
          enabled: !item.bad,
          selected: item.id === selectedId,
          indent: item.parent ? 1 : 0
        };
      },
      key: function (index) {
        const item = visibleEntries()[index];
        return item && item.id ? item.id : '';
      },
      select: function (event) {
        const key = event && event.key;
        const item = visibleEntries().find((candidate) => keyMatches(candidate, key));
        if (item) selectEntry(item, key);
      }
    });
  } else {
    entryView.setCount(rows.length);
    entryView.refresh();
  }
}

function selectEntry(item, key) {
  if (!item || !item.id || !keyMatches(item, key === undefined ? item.id : key)) return false;
  selectedKey = key === undefined ? item.id : key;
  selectedId = item.id;
  cancelAutoboot();
  sys.call('ui.text', statusLbl, (item.title || item.id) +
    (item.detail ? ' — ' + item.detail : ''));
  bindEntryList();
  return true;
}

function chooseVisible() {
  const rows = visibleEntries();
  if (!rows.length) return '';
  let chosen = rows.find((item) => keyMatches(item, selectedKey));
  if (!chosen) chosen = rows.find((item) => item.id === selectedId);
  if (!chosen) chosen = rows.find((item) => item.id === cliPolicy.defaultId);
  if (!chosen) chosen = rows.find((item) => item.id === servicePolicy.nextId);
  if (!chosen) chosen = rows[0];
  selectedKey = chosen.id;
  return chosen.id;
}

function refreshEntries() {
  let reply;
  try {
    reply = sys.call('bootm.list');
    servicePolicy = {
      order: String(reply.order || ''),
      hidden: String(reply.hidden || ''),
      nextId: String(reply.next_id || '')
    };
    entries = Array.isArray(reply.entries) ? reply.entries.slice() : [];
  } catch (e) {
    entries = [];
    selectedId = '';
    selectedKey = '';
    bindEntryList();
    sys.call('ui.text', statusLbl, t('Cannot read boot entries: ') +
      (e && e.message ? String(e.message) : ''));
    return;
  }
  if (folder && !entries.some((item) => item.id === folder && item.action === 2)) {
    folder = '';
    sys.call('ui.visible', backBtn, false);
  }
  selectedId = chooseVisible();
  bindEntryList();
  sys.call('ui.text', statusLbl, visibleEntries().length ?
    t('Boot entries: ') + visibleEntries().length : t('No boot entries found'));
}

function bootSelected() {
  if (bootPending) return;
  const requestedKey = selectedKey;
  refreshEntries();
  cancelAutoboot();
  const item = visibleEntries().find((candidate) => keyMatches(candidate, requestedKey));
  if (!item || item.bad) {
    sys.call('ui.text', statusLbl, t('Select a visible boot entry first'));
    return;
  }
  selectedKey = requestedKey;
  selectedId = item.id;
  if (item.action === 2) {
    folder = item.id;
    sys.call('ui.visible', backBtn, true);
    selectedId = chooseVisible();
    bindEntryList();
    return;
  }
  if (item.action === 0 || item.id === 'auxiliaryos') {
    try { sys.call('bootm.continue'); }
    catch (e) { sys.call('ui.text', statusLbl, t('Cannot continue to the desktop: ') +
      (e && e.message ? String(e.message) : '')); }
    return;
  }
  let oneShotError = '';
  if ((cliPolicy.nextId || servicePolicy.nextId) === item.id) {
    try {
      sys.call('bootm.next', item.id);
      cliPolicy.nextId = '';
      servicePolicy.nextId = '';
    } catch (e) {
      oneShotError = t('Cannot set next boot: ') +
        (e && e.message ? String(e.message) : '');
    }
  }
  try {
    sys.call('bootm.boot', item.id);
    bootingId = item.id;
    bootingKey = requestedKey;
    setBootBusy(true);
    sys.call('ui.text', statusLbl, t('Starting ') + (item.title || item.id) +
      (oneShotError ? ' — ' + oneShotError : ''));
  } catch (e) {
    sys.call('ui.text', statusLbl, t('Cannot start ') + (item.title || item.id) +
      ': ' + (e && e.message ? String(e.message) : ''));
  }
}

function backFolder() {
  if (!folder) return;
  const current = entries.find((item) => item.id === folder);
  folder = current ? (current.parent || '') : '';
  cancelAutoboot();
  sys.call('ui.visible', backBtn, !!folder);
  selectedId = chooseVisible();
  bindEntryList();
}

function manage() {
  cancelAutoboot();
  sys.call('ui.visible', itemPanel, true);
}

function interaction(event) {
  if (event && event.value !== 0) cancelAutoboot();
}

const subs = [];
subs.push(sys.call('ui.on', 'on_boot', bootSelected));
subs.push(sys.call('ui.on', 'on_rescan', function () {
  cancelAutoboot();
  try { sys.call('bootm.rescan'); } catch (e) {
    sys.call('ui.text', statusLbl, t('Cannot rescan boot entries: ') +
      (e && e.message ? String(e.message) : ''));
    return;
  }
  refreshEntries();
}));
subs.push(sys.call('ui.on', 'on_manage', manage));
subs.push(sys.call('ui.on', 'on_back', backFolder));
subs.push(sys.call('ui.on', 'bootm.bus_ready', function () {
  let state;
  try { state = sys.call('bootm.poll'); } catch (e) { return; }
  if (state && state.entries_changed) refreshEntries();
  if (!state || !state.boot_done) return;
  setBootBusy(false);
  if (state.boot_error) {
    const failedKey = bootingKey;
    entries = entries.map((item) => keyMatches(item, failedKey) ?
      Object.assign({}, item, { bad: true }) : item);
    selectedId = chooseVisible();
    bindEntryList();
    sys.call('ui.text', statusLbl, t('Cannot start selected entry: ') + state.boot_error);
  } else {
    sys.call('ui.text', statusLbl, t('Selected entry returned'));
  }
  bootingId = '';
  bootingKey = '';
}));

ui.keys(root, interaction, { capture: true });
ui.keys(entryList, function (event) {
  if (!event || event.value === 0) return;
  cancelAutoboot();
  const rows = visibleEntries();
  if (!rows.length) return;
  const key = event.keycode;
  let index = rows.findIndex((item) => item.id === selectedId);
  if (key === 17 || event.code === 'ArrowUp' || key === 105 || event.code === 'ArrowLeft')
    index = index <= 0 ? rows.length - 1 : index - 1;
  else if (key === 18 || event.code === 'ArrowDown' || key === 106 || event.code === 'ArrowRight')
    index = index < 0 || index + 1 >= rows.length ? 0 : index + 1;
  else if (key === 102 || event.code === 'Home') index = 0;
  else if (key === 107 || event.code === 'End') index = rows.length - 1;
  else if (key === 10 || key === 28 || event.code === 'Enter') { bootSelected(); return; }
  else return;
  entryView.scrollTo(index);
  selectEntry(rows[index], rows[index].id);
}, { capture: true });

app.on('newargs', function () { parseArgs(); refreshEntries(); });
app.on('hidden', function () { cancelAutoboot(); });
app.on('visible', function () { refreshEntries(); });
app.on('close', function () { return true; });

parseArgs();
sys.call('ui.visible', itemPanel, false);
sys.call('ui.visible', backBtn, false);
setBootBusy(false);
refreshEntries();
