// SPDX-License-Identifier: LGPL-3.0-or-later
// List, dialogs and flow of the clipboard; the history itself is the C model.
// An entry is named by its text, which is distinct, never by its row.

var statusLabel = ui.find('status');
var rows = ui.find('rows');
var empty = ui.find('empty');
var items = [];
var selected = null;
/* The window state the C program keeps: the selected row, as a number. */
var saved = null;
try { saved = sys.call('state.restore'); } catch (e) {}
/* The list names each entry by number: a text can be longer than a key. */
var keys = new Map();
var lastKey = 0;

function keyOf(text) {
  if (!keys.has(text)) keys.set(text, ++lastKey);
  return keys.get(text);
}

function saveSelection() {
  var at = items.indexOf(selected);
  if (at < 0) return;
  /* Every package shares the room for these; without it the row is not kept. */
  try { sys.call('state.save', { selected: at }); } catch (e) {}
}

/* Rows must not share a key: texts that are not UTF-8 can read alike here. */
function rowKey(index) {
  var text = items[index];
  return items.indexOf(text) === index ? keyOf(text) : -1 - index;
}

var list = ui.vlist(rows, {
  count: 0,
  key: rowKey,
  bind: function (row) {
    var text = items[row.index];
    return {
      label: text,
      detail: tr('%zu characters').replace('%zu', String(bytes(text))),
      icon: 'copy',
      selected: text === selected
    };
  },
  select: function (row) {
    var found = items.filter(function (text) { return keyOf(text) === row.key; });
    if (!found.length) return;
    selected = found[0];
    sync();
  }
});

/* The C UI counts bytes of the UTF-8 form. */
function bytes(text) {
  var total = 0;
  for (var i = 0; i < text.length; i++) {
    var code = text.charCodeAt(i);
    if (code < 0x80) total += 1;
    else if (code < 0x800 || (code >= 0xd800 && code <= 0xdfff)) total += 2;
    else total += 3;
  }
  return total;
}

function status(text, failed) {
  ui.text(statusLabel, text);
  ui.class(statusLabel, failed ? 'status error' : 'status');
}

function message(error) {
  return String(error && error.message ? error.message : error);
}

function sync() {
  var has = selected !== null;
  ui.enabled(ui.find('btn_use'), has);
  ui.enabled(ui.find('btn_edit'), has);
  ui.enabled(ui.find('btn_delete'), has);
  ui.enabled(ui.find('btn_clear'), items.length > 0);
}

/* Reads the history again; a selection that is gone falls to the first entry. */
function render() {
  items = sys.call('clip.items');
  /* The kept row goes to the first history shown. */
  if (saved && items[saved.selected] !== undefined) selected = items[saved.selected];
  if (items.length) saved = null;
  if (selected === null || items.indexOf(selected) < 0)
    selected = items.length ? items[0] : null;
  ui.visible(empty, items.length === 0);
  ui.visible(rows, items.length > 0);
  list.setCount(items.length);
  list.refresh();
  status(items.length ? tr('%zu clipboard items').replace('%zu', String(items.length)) : tr('0 items'), false);
  sync();
}

function reload() {
  var failed = '';
  try { sys.call('clip.reload'); } catch (e) { failed = message(e); }
  render();
  if (failed) status(failed, true);
}

/* old is the entry being edited, '' to add one. */
function editor(title, initial, old) {
  function save(value) {
    if (!value) return tr('Enter some text');
    try { sys.call('clip.put', old, value); } catch (e) {
      render();
      return message(e);
    }
    old = value;
    selected = value;
    render();
    try { sys.call('clipboard.set', value); } catch (e) { return message(e); }
    return true;
  }
  ui.dialog({
    title: title,
    fields: [{ name: 'text', label: tr('Text'), value: initial, multiline: true, validate: save }],
    actions: [
      { id: 'cancel', label: tr('Cancel'), kind: 'cancel' },
      { id: 'save', label: tr('Save') }
    ]
  }, function (result) {
    if (result.response === 'accept') sys.call('ui.snackbar', tr('Saved to clipboard'), 2500);
  });
}

function needSelection() {
  if (selected !== null) return false;
  status(tr('Select a clipboard item'), true);
  return true;
}

/* Opening the dialog only reads the system clipboard. */
sys.call('ui.on', 'on_add', function () {
  var current = '';
  try { current = sys.call('clipboard.get') || ''; } catch (e) { status(message(e), true); }
  editor(tr('Add into clipboard'), current, '');
});

sys.call('ui.on', 'on_edit', function () {
  if (needSelection()) return;
  editor(tr('Edit clipboard item'), selected, selected);
});

sys.call('ui.on', 'on_use', function () {
  if (needSelection()) return;
  try { sys.call('clipboard.set', selected); } catch (e) {
    status(message(e), true);
    return;
  }
  status(tr('Copied to the clipboard'), false);
  sys.call('ui.snackbar', tr('Copied to the clipboard'), 2500);
});

sys.call('ui.on', 'on_delete', function () {
  if (needSelection()) return;
  try { sys.call('clip.remove', selected); } catch (e) {
    status(message(e), true);
    return;
  }
  selected = null;
  render();
  sys.call('ui.snackbar', tr('Clipboard item removed'), 2500);
});

sys.call('ui.on', 'on_clear', function () {
  try { sys.call('clip.clear'); } catch (e) {
    status(message(e), true);
    return;
  }
  selected = null;
  render();
  try { sys.call('clipboard.set', ''); } catch (e) {
    status(message(e), true);
    return;
  }
  status(tr('Clipboard cleared'), false);
  sys.call('ui.snackbar', tr('Clipboard cleared'), 2500);
});

sys.call('ui.on', 'on_reload', reload);
app.on('hidden', saveSelection);
app.on('close', function () {
  saveSelection();
  return true;
});
ui.shortcut('Escape', function () {
  saveSelection();
  ui.close();
});

ui.a11y(ui.find('btn_add'), { label: tr('Add into clipboard') });
ui.a11y(ui.find('btn_reload'), { label: tr('Reload') });
reload();
