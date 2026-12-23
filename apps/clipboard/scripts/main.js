// SPDX-License-Identifier: LGPL-3.0-or-later
// Clipboard ordering, limits and serialization are shared with user/clipboard.

const statusLbl = sys.call('ui.find', 'status_label');
const inputField = sys.call('ui.find', 'entry_input');
const historyList = sys.call('ui.find', 'history_list');
const root = sys.call('ui.find', 'root');
let items = [];
let selectedIdx = -1;
let confirmAction = '';

function translate(message) {
  return tr(message);
}
function utf8Bytes(text) {
  let bytes = 0;
  for (let i = 0; i < text.length; i++) {
    const code = text.charCodeAt(i);
    if (code < 0x80) bytes++;
    else if (code < 0x800) bytes += 2;
    else if (code >= 0xd800 && code <= 0xdbff && i + 1 < text.length &&
             text.charCodeAt(i + 1) >= 0xdc00 && text.charCodeAt(i + 1) <= 0xdfff) {
      bytes += 4; i++;
    } else bytes += 3;
  }
  return bytes;
}
function normalize(list) {
  const result = [];
  for (const value of (Array.isArray(list) ? list : [])) {
    if (typeof value !== 'string' || !value || utf8Bytes(value) > 1024) continue;
    const old = result.indexOf(value);
    if (old >= 0) result.splice(old, 1);
    result.push(value);
  }
  return result.slice(0, 16);
}
function setStatus(message, error) {
  sys.call('ui.text', statusLbl, translate(message));
  if (error) sys.call('ui.snackbar', translate(message), 2200);
}
function persist(next) {
  try {
    sys.call('clip.save', next);
    items = next.slice();
    return true;
  } catch (e) {
    setStatus('Clipboard history could not be saved', true);
    return false;
  }
}
function currentClipboard() {
  try { return sys.call('clipboard.get') || ''; } catch (e) { return ''; }
}
function render() {
  sys.call('ui.clear', historyList);
  if (!items.length) {
    const empty = sys.call('ui.create', historyList, 'm3_list_item', 'empty_item');
    sys.call('ui.text', empty, translate('No clipboard history yet'));
    return;
  }
  for (let i = 0; i < items.length; i++) {
    const row = sys.call('ui.create', historyList, 'm3_list_item', 'item_' + i);
    const preview = items[i].replace(/\n/g, ' ').slice(0, 96);
    const prefix = i === selectedIdx ? '• ' : '';
    sys.call('ui.text', row, prefix + (i + 1) + '. ' + preview);
    sys.call('ui.listen', row, 'clicked', 'on_select', '' + i);
    ui.a11y(row, { label: items[i], role: 'listitem' });
  }
}
function loadAll() {
  let loadError = '';
  try { items = normalize(sys.call('clip.load')); }
  catch (e) { items = []; loadError = 'Clipboard history could not be loaded'; }
  const current = currentClipboard();
  if (current && utf8Bytes(current) <= 1024 && items[0] !== current) {
    const next = normalize([current].concat(items));
    if (!persist(next)) {
      items = normalize(items);
      loadError = 'Clipboard history could not be saved';
    }
  }
  selectedIdx = -1;
  sys.call('ui.text', inputField, '');
  if (loadError)
    setStatus(loadError, true);
  else
    sys.call('ui.text', statusLbl, current ? translate('Current clipboard') + ': ' + current.slice(0, 80) : translate('System clipboard is empty'));
  render();
}
function selectedText() {
  return selectedIdx >= 0 && selectedIdx < items.length ? items[selectedIdx] : '';
}

ui.keys(root, function (event) {
  if (event && event.value === 1 && event.code === 'Escape') ui.close();
});

sys.call('ui.on', 'on_add', function () {
  const text = sys.call('ui.text', inputField) || '';
  if (!text) { setStatus('Enter text first', true); return; }
  if (utf8Bytes(text) > 1024) { setStatus('Clipboard entry is too long', true); return; }
  const next = normalize([text].concat(items));
  if (!persist(next)) return;
  selectedIdx = 0;
  try { sys.call('clipboard.set', text); }
  catch (e) { setStatus('Cannot update the system clipboard', true); }
  sys.call('ui.text', inputField, '');
  sys.call('ui.text', statusLbl, translate('Current clipboard') + ': ' + text.slice(0, 80));
  render();
});

sys.call('ui.on', 'on_edit', function () {
  if (selectedIdx < 0 || selectedIdx >= items.length) { setStatus('Select a clipboard item', true); return; }
  const text = sys.call('ui.text', inputField) || '';
  if (!text) { setStatus('Enter text first', true); return; }
  if (utf8Bytes(text) > 1024) { setStatus('Clipboard entry is too long', true); return; }
  const next = items.slice();
  next.splice(selectedIdx, 1);
  if (!persist(normalize([text].concat(next)))) return;
  selectedIdx = 0;
  sys.call('ui.text', statusLbl, translate('Clipboard item edited'));
  render();
});

sys.call('ui.on', 'on_use', function () {
  const text = selectedText();
  if (!text) { setStatus('Select a clipboard item', true); return; }
  try {
    sys.call('clipboard.set', text);
    sys.call('ui.text', inputField, text);
    sys.call('ui.text', statusLbl, translate('Copied to the clipboard'));
    sys.call('ui.snackbar', translate('Copied to the clipboard'), 1800);
  } catch (e) { setStatus('Cannot update the system clipboard', true); }
});

sys.call('ui.on', 'on_sync', function () {
  loadAll();
  sys.call('ui.snackbar', translate('Clipboard reloaded'), 1400);
});

sys.call('ui.on', 'on_remove', function () {
  if (selectedIdx < 0 || selectedIdx >= items.length) { setStatus('Select a clipboard item', true); return; }
  const next = items.slice();
  next.splice(selectedIdx, 1);
  if (!persist(next)) return;
  selectedIdx = -1;
  sys.call('ui.text', inputField, '');
  sys.call('ui.text', statusLbl, translate('Clipboard item removed'));
  render();
});

sys.call('ui.on', 'on_clear', function () {
  if (confirmAction !== 'clear') {
    confirmAction = 'clear';
    setStatus('Press Clear again to confirm');
    return;
  }
  confirmAction = '';
  if (!persist([])) return;
  selectedIdx = -1;
  try { sys.call('clipboard.set', ''); } catch (e) { setStatus('Cannot clear the system clipboard', true); }
  sys.call('ui.text', inputField, '');
  sys.call('ui.text', statusLbl, translate('Clipboard cleared'));
  render();
});

sys.call('ui.on', 'on_select', function (event) {
  const index = Number(event && event.user_data);
  if (!Number.isInteger(index) || index < 0 || index >= items.length) return;
  selectedIdx = index;
  confirmAction = '';
  sys.call('ui.text', inputField, items[index]);
  sys.call('ui.text', statusLbl, translate('Selected clipboard item') + ': ' + (index + 1));
  render();
});

loadAll();
