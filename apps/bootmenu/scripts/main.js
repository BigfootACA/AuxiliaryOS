// SPDX-License-Identifier: LGPL-3.0-or-later
// Boot Manager — XML + JS + libaux-bootmenu.so

const t = (value) => tr(value);
const statusLbl = sys.call('ui.find', 'status_lbl');
const entryList = sys.call('ui.find', 'entry_list');
const itemPanel = sys.call('ui.find', 'item_panel');
const defaultIn = sys.call('ui.find', 'default_in');
const orderIn = sys.call('ui.find', 'order_in');
const hiddenIn = sys.call('ui.find', 'hidden_in');
const timeoutIn = sys.call('ui.find', 'timeout_in');

let entries = [];
let selectedId = '';
let folder = '';
let startup = false;
let timeout = -1;
let countdown = null;
let entryView = null;

ui.a11y(entryList, { label: t('Boot entries'), role: 'list', state: 'enabled' });
ui.a11y(statusLbl, { label: t('Boot status'), role: 'status', state: 'enabled' });

function parseArgs() {
  const raw = app.args();
  const values = Array.isArray(raw) ? raw : [];
  const result = { order: '', hidden: '', defaultId: 'auxiliaryos', timeout: -1 };
  for (let i = 0; i < values.length; i++) {
    const arg = String(values[i]);
    if (arg === '--startup') startup = true;
    else if (arg === '--order') result.order = String(values[++i] || '');
    else if (arg === '--hidden') result.hidden = String(values[++i] || '');
    else if (arg === '--default') result.defaultId = String(values[++i] || 'auxiliaryos');
    else if (arg === '--timeout') result.timeout = Number(values[++i]);
    else if (arg.indexOf('--order=') === 0) result.order = arg.slice(8);
    else if (arg.indexOf('--hidden=') === 0) result.hidden = arg.slice(9);
    else if (arg.indexOf('--default=') === 0) result.defaultId = arg.slice(10);
    else if (arg.indexOf('--timeout=') === 0) result.timeout = Number(arg.slice(10));
  }
  timeout = Number.isFinite(result.timeout) ? result.timeout : -1;
  sys.call('ui.text', defaultIn, result.defaultId);
  sys.call('ui.text', orderIn, result.order);
  sys.call('ui.text', hiddenIn, result.hidden);
  sys.call('ui.text', timeoutIn, '' + timeout);
  return result;
}

let policy = parseArgs();
startup = startup || policy.timeout >= 0;

function csv(value) {
  return String(value || '').split(',').map((part) => part.trim()).filter((part) => part);
}

function policyEntries(source) {
  const hidden = csv(sys.call('ui.text', hiddenIn));
  const order = csv(sys.call('ui.text', orderIn));
  let result = source.filter((item) => hidden.indexOf(item.id) < 0);
  const ordered = [];
  order.forEach((id) => {
    const found = result.find((item) => item.id === id);
    if (found) ordered.push(found);
  });
  result.forEach((item) => { if (ordered.indexOf(item) < 0) ordered.push(item); });
  return ordered;
}

function visibleEntries() {
  const source = policyEntries(entries);
  return source.filter((item) => (item.parent || '') === folder);
}

function entryLabel(item) {
  const prefix = item.bad ? '!' : (item.id === selectedId ? '* ' : '');
  return prefix + (item.title || item.name || item.id);
}

function bindEntryList() {
  const rows = visibleEntries();
  if (!entryView) {
    entryView = ui.vlist(entryList, {
      count: rows.length,
      bind: function (row) {
        const index = row && row.index !== undefined ? row.index : row;
        const item = rows[index] || {};
        return {
          label: entryLabel(item),
          detail: item.detail || item.backend || '',
          icon: item.icon || '',
          enabled: !item.bad,
          selected: item.id === selectedId,
          indent: item.parent ? 1 : 0
        };
      },
      activate: function (event) {
        const item = rows[event.index];
        if (item) selectEntry(item);
      },
      select: function (event) {
        const item = rows[event.index];
        if (item) selectEntry(item);
      }
    });
  } else {
    entryView.setCount(rows.length);
    entryView.refresh();
  }
}

function selectEntry(item) {
  selectedId = item.id || '';
  if (item.action === 2) {
    folder = selectedId;
    cancelCountdown();
    bindEntryList();
    sys.call('ui.text', statusLbl, t('Opened ') + selectedId);
    return;
  }
  sys.call('ui.text', statusLbl, (item.title || item.id) + (item.detail ? ' — ' + item.detail : ''));
  cancelCountdown();
  bindEntryList();
}

function refreshEntries() {
  let reply;
  try {
    reply = sys.call('bootm.list');
    entries = reply && Array.isArray(reply.entries) ? reply.entries.slice() :
      (Array.isArray(reply) ? reply.slice() : []);
  } catch (e) {
    entries = [];
    sys.call('ui.text', statusLbl, t('Cannot read boot entries'));
  }
  if (startup && !entries.some((item) => item.id === 'auxiliaryos')) {
    entries.unshift({ id: 'auxiliaryos', title: t('Continue to the desktop'),
      detail: t('Continue to the desktop'), action: 0, backend: 'builtin' });
  }
  if (!entries.some((item) => item.id === selectedId)) selectedId = policy.defaultId;
  bindEntryList();
  const count = visibleEntries().length;
  sys.call('ui.text', statusLbl, t('Boot entries: ') + count);
  armCountdown();
}

function cancelCountdown() {
  if (countdown !== null) {
    try { sys.call('timer.cancel', countdown); } catch (e) {}
  }
  countdown = null;
}

function armCountdown() {
  cancelCountdown();
  if (!startup || timeout < 0 || !selectedId || !entries.length) return;
  let remaining = timeout;
  const tick = function () {
    if (remaining <= 0) { countdown = null; bootSelected(true); return; }
    sys.call('ui.text', statusLbl, t('Booting ') + selectedId + ' in ' + remaining + '…');
    remaining--;
    countdown = sys.call('timer.after', 1000, tick);
  };
  countdown = sys.call('timer.after', 0, tick);
}

function bootSelected(automatic) {
  const item = entries.find((candidate) => candidate.id === selectedId);
  if (!item) {
    sys.call('ui.text', statusLbl, t('Select a boot entry first'));
    return;
  }
  cancelCountdown();
  if (item.action === 2) { selectEntry(item); return; }
  if (item.action === 0 || item.id === 'auxiliaryos') {
    try { sys.call('bootm.continue'); }
    catch (e) { sys.call('ui.text', statusLbl, t('Cannot continue to the desktop')); }
    return;
  }
  try {
    if (policy.nextId && policy.nextId === item.id) sys.call('bootm.next', item.id);
    sys.call('bootm.boot', item.id);
    sys.call('ui.text', statusLbl, t('Starting ') + (item.title || item.id) + (automatic ? '…' : ''));
  } catch (e) {
    sys.call('ui.text', statusLbl, t('Cannot start ') + (item.title || item.id));
  }
}

function applyPolicy() {
  policy = parseArgs();
  policy.defaultId = sys.call('ui.text', defaultIn) || 'auxiliaryos';
  policy.nextId = policy.nextId || '';
  timeout = Number(sys.call('ui.text', timeoutIn));
  if (!Number.isFinite(timeout)) timeout = -1;
  refreshEntries();
  sys.call('ui.text', statusLbl, t('Policy applied for this activity'));
}

function manage() {
  sys.call('ui.visible', itemPanel, true);
}

const subs = [];
subs.push(sys.call('ui.on', 'on_boot', function () { bootSelected(false); }));
subs.push(sys.call('ui.on', 'on_continue', function () { selectedId = 'auxiliaryos'; bootSelected(false); }));
subs.push(sys.call('ui.on', 'on_rescan', function () { try { sys.call('bootm.rescan'); } catch (e) {} refreshEntries(); }));
subs.push(sys.call('ui.on', 'on_apply_policy', applyPolicy));
subs.push(sys.call('ui.on', 'on_manage', manage));

ui.keys(entryList, function (event) {
  if (!event || event.value !== 1) return;
  const rows = visibleEntries();
  if (!rows.length) return;
  let index = rows.findIndex((item) => item.id === selectedId);
  if (event.code === 38 || event.key === 'ArrowUp') index = Math.max(0, index - 1);
  else if (event.code === 40 || event.key === 'ArrowDown') index = Math.min(rows.length - 1, index + 1);
  else if (event.code === 13 || event.key === 'Enter') { bootSelected(false); return; }
  else return;
  selectedId = rows[index].id;
  entryView.scrollTo(index);
  selectEntry(rows[index]);
});

app.on('newargs', function () { policy = parseArgs(); refreshEntries(); });

sys.call('ui.visible', itemPanel, false);
refreshEntries();
