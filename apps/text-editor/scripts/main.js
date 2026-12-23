// SPDX-License-Identifier: LGPL-3.0-or-later
// Toolbar, menu, status line and prompts of the text editor. The edit area and
// the model are native and tell the script when something changed.

var names = { btn_new: 'New', btn_open: 'Open', btn_save: 'Save', btn_save_as: 'Save As',
  btn_undo: 'Undo', btn_redo: 'Redo', btn_menu: 'Menu', btn_find: 'Find', btn_replace: 'Replace' };
var dialog = null;
var menuOpen = false;
/* A file asked for while a prompt was up. */
var pending = null;
/* The mode the prompt was made for, so that each mode asks once. */
var asked = null;

function focusDocument() {
  ui.focus(ui.find('document'));
}

function answer(response, text) {
  dialog = null;
  sys.call('txted.control', response, text || '');
}

function prompt(state) {
  var actions = [{ id: 'cancel', label: tr('Cancel'), kind: 'cancel' }];
  if (state.secondary) actions.push({ id: 'secondary', label: state.secondary, kind: 'secondary' });
  actions.push({ id: 'accept', label: state.accept });
  var options = { title: state.confirm ? tr('Save changes?') : state.label, actions: actions };
  if (state.confirm) options.text = state.name;
  else options.fields = [{ name: 'text', value: state.prompt }];
  var handle = ui.dialog(options, function (result) {
    if (dialog === handle) answer(result.response, result.text);
  });
  dialog = handle;
}

/* The model says which prompt is up; the dialog follows it. */
function followMode(state) {
  if (state.mode === asked) return;
  if (dialog) {
    var handle = dialog;
    dialog = null;
    handle.close();
  }
  var before = asked;
  asked = state.mode;
  if (!state.editing) {
    prompt(state);
    return;
  }
  if (before !== null) focusDocument();
  if (pending !== null) {
    var path = pending;
    pending = null;
    sys.call('txted.open', path);
  }
}

function show() {
  var state = sys.call('txted.state');
  if (state.quit) {
    ui.close();
    return;
  }
  ui.text(ui.find('bar'), (state.name) + (state.modified ? ' \u2022' : ''));
  ui.enabled(ui.find('btn_undo'), state.undo);
  ui.enabled(ui.find('btn_redo'), state.redo);
  ui.text(ui.find('status'), state.status);
  ui.class(ui.find('status'), state.error ? 'status error' : 'status');
  ui.text(ui.find('position'), state.position);
  followMode(state);
}

function openArgs(args) {
  if (!Array.isArray(args) || typeof args[0] !== 'string') return;
  if (!args[0] || args[0].length >= 4096) return;
  /* A prompt being typed into is answered first. */
  if (dialog) pending = args[0];
  else sys.call('txted.open', args[0]);
}

function menu() {
  var items = [
    { id: 'copy', label: tr('Copy selected') },
    { id: 'cut', label: tr('Cut selected') },
    { id: 'paste', label: tr('Paste') },
    { id: 'open', label: tr('Open file') },
    { id: 'new', label: tr('New file') },
    { id: 'save', label: tr('Save') },
    { id: 'save_as', label: tr('Save as') },
    { id: 'find', label: tr('Search') },
    { id: 'close', label: tr('Close') }
  ];
  if (menuOpen) return;
  menuOpen = true;
  ui.sheet({ title: tr('Menu'), items: items }, function (result) {
    menuOpen = false;
    focusDocument();
    if (result.response === 'accept' && result.id !== 'close') sys.call('txted.action', result.id);
  });
}

sys.call('ui.on', 'on_editor_state', show);
sys.call('ui.on', 'on_action', function (event) {
  if (event && event.user_data) sys.call('txted.action', event.user_data);
});
sys.call('ui.on', 'on_menu', menu);
for (var name in names) ui.a11y(ui.find(name), { label: tr(names[name]) });
app.on('newargs', openArgs);
/* An exception would let the window close: keep it when the answer is unknown. */
app.on('close', function () {
  try { return sys.call('txted.close'); } catch (e) { return false; }
});
openArgs(app.args());
show();
