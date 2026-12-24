// SPDX-License-Identifier: LGPL-3.0-or-later
// List, dialogs and flow of the clipboard; the history itself is the C model.
// An entry is named by the id the history gives it, never by its row or text.

var statusLabel = ui.find('status');
var rows = ui.find('rows');
var empty = ui.find('empty');
var items = [];
/* The id of the selected entry. */
var selected = null;
/* The window state the C program keeps: the selected row, as a number. The ids
 * last only as long as this run. */
var saved = null;
try { saved = sys.call('state.restore'); } catch (e) {}

function rowOf(id) {
  return items.findIndex(function (item) { return item.id === id; });
}

function textOf(id) {
  var item = items[rowOf(id)];
  return item ? item.text : '';
}

function saveSelection() {
  var at = rowOf(selected);
  if (at < 0) return;
  /* Every package shares the room for these; without it the row is not kept. */
  try { sys.call('state.save', { selected: at }); } catch (e) {}
}

function rowKey(index) {
  return items[index].id;
}

function choose(row) {
  if (rowOf(row.key) < 0) return;
  selected = row.key;
  sync();
}

var list = ui.vlist(rows, {
  count: 0,
  key: rowKey,
  bind: function (row) {
    var item = items[row.index];
    return {
      label: item.text,
      detail: tr('%zu characters').replace('%zu', String(item.size)),
      icon: 'copy',
      selected: item.id === selected
    };
  },
  select: choose
});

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
  if (saved && items[saved.selected] !== undefined) selected = items[saved.selected].id;
  if (items.length) saved = null;
  if (rowOf(selected) < 0) selected = items.length ? items[0].id : null;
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

/* old is the id of the entry being edited, 0 to add one. */
function editor(title, initial, old) {
  function save(value) {
    if (!value) return tr('Enter some text');
    try { old = sys.call('clip.put', old, value); } catch (e) {
      render();
      return message(e);
    }
    selected = old;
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

/* No field can hold text that is not UTF-8: it is added as it is, or not at all. */
function addBytes(value) {
  ui.dialog({
    title: tr('Add into clipboard'),
    text: tr('The clipboard text is not UTF-8. Add it unchanged?'),
    actions: [
      { id: 'cancel', label: tr('Cancel'), kind: 'cancel' },
      { id: 'save', label: tr('Save') }
    ]
  }, function (result) {
    if (result.response !== 'accept') return;
    var failed = '';
    try { selected = sys.call('clip.put', 0, value); } catch (e) { failed = message(e); }
    render();
    if (failed) status(failed, true);
    else sys.call('ui.snackbar', tr('Saved to clipboard'), 2500);
  });
}

/* Opening the dialog only reads the system clipboard. */
sys.call('ui.on', 'on_add', function () {
  var current = '', value = null;
  try { current = sys.call('clipboard.get') || ''; } catch (e) {
    try { value = sys.call('clipboard.get', true); } catch (error) { status(message(error), true); }
  }
  if (value && value.byteLength) addBytes(value);
  else editor(tr('Add into clipboard'), current, 0);
});

sys.call('ui.on', 'on_edit', function () {
  if (needSelection()) return;
  if (!items[rowOf(selected)].utf8) {
    status(tr('An item that is not UTF-8 text cannot be edited'), true);
    return;
  }
  editor(tr('Edit clipboard item'), textOf(selected), selected);
});

sys.call('ui.on', 'on_use', function () {
  if (needSelection()) return;
  /* The history answers for the id, as it does to put and remove. */
  try { sys.call('clipboard.set', sys.call('clip.text', selected)); } catch (e) {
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
