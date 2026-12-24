// SPDX-License-Identifier: LGPL-3.0-or-later
// Boot Manager — XML + JS + libaux-bootmenu.so

const statusLbl = sys.call('ui.find', 'status_lbl');
const entryList = sys.call('ui.find', 'entry_list');
const backBtn = sys.call('ui.find', 'back_btn');
const bootBtn = sys.call('ui.find', 'btn_boot');
const rescanBtn = sys.call('ui.find', 'btn_rescan');

/* bootmenu_action of the entries */
const actionContinue = 0;
const actionFolder = 2;

let entries = [];
let cli = { order: '', hidden: '', defaultId: '', nextId: '' };
let nextId = '';
let nextConsumed = false;
let oneShotError = '';
let selectedId = '';
/* Someone picked an entry: the default no longer replaces it. */
let chosen = false;
let folder = '';
let entryView = null;
let booting = null;
/* Entries that failed to start, until bootmgrd publishes them changed. */
const badEntries = {};

ui.a11y(entryList, { label: tr('Boot entries'), role: 'list', state: 'enabled' });
ui.a11y(statusLbl, { label: tr('Boot status'), role: 'status', state: 'enabled' });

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

function parseArgs() {
  const raw = app.args();
  const values = Array.isArray(raw) ? raw : [];
  const result = { order: '', hidden: '', defaultId: '', nextId: '' };
  const names = { '--order': 'order', '--hidden': 'hidden', '--default': 'defaultId', '--next': 'nextId' };
  for (let i = 0; i < values.length; i++) {
    if (typeof values[i] !== 'string') continue;
    const equals = values[i].indexOf('=');
    const name = names[equals < 0 ? values[i] : values[i].slice(0, equals)];
    if (name) result[name] = String((equals < 0 ? values[++i] : values[i].slice(equals + 1)) || '');
  }
  cli = result;
}

function visibleEntries() {
  return entries.filter((item) => item.parent === folder);
}

function entryById(id) {
  return visibleEntries().find((item) => item.id === id);
}

function title(item) {
  return item.action === actionContinue ? tr(item.title) : (item.title || item.id);
}

function syncBoot() {
  sys.call('ui.enabled', bootBtn, !booting && visibleEntries().length > 0);
}

function bindEntryList() {
  const rows = visibleEntries();
  if (!entryView) {
    entryView = ui.vlist(entryList, {
      count: rows.length,
      rowHeight: 64,
      bind: function (row) {
        const item = visibleEntries()[row.index];
        if (!item) return {};
        const builtin = item.action === actionContinue;
        const detail = builtin ? tr(item.detail) : item.detail;
        return {
          label: (item.bad ? '! ' : '') + title(item),
          detail: builtin || !item.badge ? detail : (detail ? detail + ' · ' + item.badge : item.badge),
          icon: builtin ? 'home' : 'drive',
          selected: item.id === selectedId
        };
      },
      key: function (index) {
        const item = visibleEntries()[index];
        return item ? item.id : '';
      },
      select: function (event) {
        const item = entryById(event.key);
        if (item) selectEntry(item);
      }
    });
  } else {
    entryView.setCount(rows.length);
    entryView.refresh();
  }
  syncBoot();
}

function selectEntry(item) {
  if (booting) return;
  selectedId = item.id;
  chosen = true;
  status(title(item) + (item.detail ? ' — ' + item.detail : ''));
  bindEntryList();
}

/* The picked entry, else BootNext, the default and the first usable one. */
function chooseVisible() {
  const rows = visibleEntries();
  if (chosen && entryById(selectedId)) return selectedId;
  const usable = rows.filter((item) => !item.bad);
  const found = usable.find((item) => item.id === nextId) ||
    usable.find((item) => item.id === cli.defaultId) || usable[0] || rows[0];
  return found ? found.id : '';
}

function refreshEntries() {
  let reply;
  try { reply = sys.call('bootm.list', cli.order, cli.hidden, cli.nextId); }
  catch (e) {
    status(format('Cannot read boot entries: %s', errorText(e)));
    syncBoot();
    return false;
  }
  nextId = nextConsumed ? '' : reply.next_id;
  entries = reply.entries;
  entries.forEach((item) => {
    const published = JSON.stringify(item);
    if (badEntries[item.id] === published) item.bad = true;
    else delete badEntries[item.id];
    item.published = published;
  });
  if (folder && !entries.some((item) => item.id === folder && item.action === actionFolder))
    folder = '';
  sys.call('ui.visible', backBtn, !!folder);
  selectedId = chooseVisible();
  bindEntryList();
  return true;
}

function showEntries() {
  if (refreshEntries() && !booting && !visibleEntries().length) status(tr('No boot entries found'));
}

function openFolder(id, selected) {
  folder = id;
  chosen = !!selected;
  selectedId = selected || '';
  selectedId = chooseVisible();
  sys.call('ui.visible', backBtn, !!folder);
  bindEntryList();
}

function bootSelected() {
  const item = entryById(selectedId);
  if (booting || !item) return;
  if (item.action === actionFolder) {
    openFolder(item.id);
    return;
  }
  oneShotError = '';
  if (!nextConsumed && nextId === item.id && item.action !== actionContinue) {
    try {
      sys.call('bootm.next', item.id);
      nextConsumed = true;
      nextId = '';
      cli.nextId = '';
    } catch (e) {
      oneShotError = format('Cannot set next boot: %s', errorText(e));
    }
  }
  if (item.action === actionContinue) {
    ui.close();
    return;
  }
  try {
    sys.call('bootm.boot', item.id);
    booting = { id: item.id, title: title(item), published: item.published };
    syncBoot();
    status(format('Starting %s...', booting.title) + (oneShotError ? ' ' + oneShotError : ''));
  } catch (e) {
    let text = format('Cannot start %s: %s', title(item), errorText(e));
    if (oneShotError) text = format('%s; %s', text, oneShotError);
    status(text);
  }
}

/* As the C menu: the next usable entry of the same folder, wrapping around. */
function fallback() {
  const rows = visibleEntries();
  const at = rows.findIndex((item) => item.id === selectedId);
  if (at < 0) return;
  for (let step = 1; step < rows.length; step++) {
    const item = rows[(at + step) % rows.length];
    if (item.bad) continue;
    selectedId = item.id;
    chosen = true;
    bindEntryList();
    entryView.scrollTo((at + step) % rows.length);
    return;
  }
  if (rows[at].bad) status(format('Cannot start %s: %s', title(rows[at]), tr('boot entry is unusable')));
}

function booted(state) {
  const failed = booting;
  if (!failed) return;
  booting = null;
  let text;
  let next = true;
  if (state.boot_error) {
    text = format('Cannot start %s: %s', failed.title, state.boot_error);
    badEntries[failed.id] = failed.published;
    entries.forEach((item) => { if (item.id === failed.id) item.bad = true; });
  } else if (state.boot_status) {
    text = format('%s returned an error', failed.title);
    next = false;
  } else {
    text = format('%s returned', failed.title);
  }
  if (oneShotError) text = format('%s; %s', text, oneShotError);
  bindEntryList();
  if (next) fallback();
  status(text);
}

function backFolder() {
  if (!folder) return false;
  const current = entries.find((item) => item.id === folder);
  openFolder(current ? current.parent : '', folder);
  return true;
}

const subs = [];
subs.push(sys.call('ui.on', 'on_boot', bootSelected));
subs.push(sys.call('ui.on', 'on_rescan', function () {
  try { sys.call('bootm.rescan'); }
  catch (e) {
    status(format('Cannot read boot entries: %s', errorText(e)));
    return;
  }
  showEntries();
}));
subs.push(sys.call('ui.on', 'on_back', backFolder));
subs.push(sys.call('ui.on', 'bootm.bus_ready', function () {
  let state;
  try { state = sys.call('bootm.poll'); }
  catch (e) { status(errorText(e)); return; }
  if (state.boot_done) booted(state);
  if (state.entries_changed) refreshEntries();
}));

/* Only keys of the list: buttons and the item manager keep theirs. */
ui.keys(entryList, function (event) {
  if (!event || event.value === 0) return;
  if (event.code === 'Tab') {
    sys.call('ui.focus', bootBtn);
    return;
  }
  const rows = visibleEntries();
  let index = rows.findIndex((item) => item.id === selectedId);
  /* The volume keys walk the rows, then the buttons below, and round again. */
  if (event.code === 'AudioVolumeUp' && index <= 0) {
    sys.call('ui.focus', rescanBtn);
    return;
  }
  if (event.code === 'AudioVolumeDown' && index === rows.length - 1) {
    sys.call('ui.focus', folder ? backBtn : rows.length && !booting ? bootBtn : rescanBtn);
    return;
  }
  if (!rows.length) return;
  if (event.code === 'AudioVolumeUp') index--;
  else if (event.code === 'AudioVolumeDown') index++;
  else if (event.code === 'ArrowUp' || event.code === 'ArrowLeft')
    index = index <= 0 ? rows.length - 1 : index - 1;
  else if (event.code === 'ArrowDown' || event.code === 'ArrowRight')
    index = (index + 1) % rows.length;
  else if (event.code === 'Home') index = 0;
  else if (event.code === 'End') index = rows.length - 1;
  else if (event.code === 'Backspace') { fallback(); return; }
  else if (event.code === 'Enter') { bootSelected(); return; }
  else return;
  entryView.scrollTo(index);
  selectEntry(rows[index]);
}, { capture: true });

app.on('back', backFolder);
app.on('newargs', function () { parseArgs(); nextConsumed = false; showEntries(); });
app.on('close', function () { return true; });

parseArgs();
sys.call('ui.visible', backBtn, false);
showEntries();
try { sys.call('ui.focus', entryList); } catch (e) {}
