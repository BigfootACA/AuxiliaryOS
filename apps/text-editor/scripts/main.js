// SPDX-License-Identifier: LGPL-3.0-or-later
// File, UTF-8, history and search behavior is provided by the shared C model.

const root = sys.call('ui.find', 'root');
const pathInput = sys.call('ui.find', 'path_input');
const statusLbl = sys.call('ui.find', 'status_lbl');
const encodingLbl = sys.call('ui.find', 'encoding_lbl');
let snapshot = sys.call('txted.snapshot');
let dialogOpen = false;

function translate(message) {
  return tr(message);
}
function showStatus(message) {
  sys.call('ui.text', statusLbl, translate(message));
}
function sync(next) {
  if (!next) return;
  snapshot = next;
  sys.call('ui.text', pathInput, next.path || '');
  const name = next.path || translate('Untitled');
  const dirty = next.dirty ? translate(' (modified)') : '';
  const lines = Number(next.line_count || 1);
  const columns = Number(next.max_columns || 1);
  sys.call('ui.text', statusLbl,
    name + dirty + ' | ' + (next.text || '').length + ' ' + translate('chars') +
    ', ' + lines + ' ' + translate('lines') + ', ' + columns + ' ' + translate('columns'));
  sys.call('ui.text', encodingLbl, translate('UTF-8'));
}
function operation(name, args) {
  try {
    sync(sys.call.apply(null, [name].concat(args || [])));
    return true;
  } catch (e) {
    showStatus(translate('Operation failed') + ': ' + translate(name));
    return false;
  }
}
function pathValue() {
  return String(sys.call('ui.text', pathInput) || '').trim();
}
function askUnsaved(action) {
  if (!snapshot.dirty) { action(); return; }
  if (dialogOpen) return;
  dialogOpen = true;
  ui.dialog({
      title: translate('Save changes?'),
      text: translate('This document has unsaved changes.'),
      actions: [
        { id: 'save', label: translate('Save'), kind: 'filled' },
        { id: 'discard', label: translate('Discard'), kind: 'tonal' },
        { id: 'cancel', label: translate('Cancel'), kind: 'cancel' }
      ]
    }, function (result) {
      dialogOpen = false;
      if (!result || result.id === 'cancel') return;
      if (result.id === 'save') {
        if (operation('txted.save', [])) action();
      } else if (result.id === 'discard') action();
    });
  return;
}
function promptDialog(title, fields, done) {
  if (dialogOpen) return false;
  dialogOpen = true;
  ui.dialog({
    title: translate(title), fields: fields, actions: [
      { id: 'ok', label: translate('OK'), kind: 'filled' },
      { id: 'cancel', label: translate('Cancel'), kind: 'cancel' }
    ]
  }, function (result) {
    dialogOpen = false;
    if (result && result.id === 'ok') done(result.values || {});
  });
  return true;
}
function openPath(path) {
  if (!path) { showStatus('Enter a file path first'); return; }
  askUnsaved(function () {
    if (operation('txted.open', [path])) showStatus('Opened document');
  });
}
function openDialog() {
  promptDialog('Open file', [{ name: 'path', label: 'File Path', value: pathValue() }], function (values) {
    openPath(values.path || '');
  }) || showStatus('Enter a file path first');
}
function newDocument() {
  askUnsaved(function () {
    if (operation('txted.new', [])) showStatus('New document');
  });
}
function saveDocument(path) {
  const target = path || pathValue();
  if (!target) {
    promptDialog('Save file as', [{ name: 'path', label: 'File Path', value: pathValue() }], function (values) {
      saveDocument(values.path || '');
    }) || showStatus('Enter a file path to save');
    return;
  }
  if (operation(path ? 'txted.save_as' : 'txted.save', path ? [target] : []))
    showStatus('Saved document');
}

sys.call('ui.on', 'on_open', openDialog);
sys.call('ui.on', 'on_save', function () { saveDocument(''); });
function saveAsDialog() {
  promptDialog('Save file as', [{ name: 'path', label: 'File Path', value: pathValue() }], function (values) {
    saveDocument(values.path || '');
  }) || showStatus('Enter a file path to save');
}
sys.call('ui.on', 'on_save_as', saveAsDialog);
sys.call('ui.on', 'on_new', function () { newDocument(); });
sys.call('ui.on', 'on_undo', function () { operation('txted.undo', []); });
sys.call('ui.on', 'on_redo', function () { operation('txted.redo', []); });
sys.call('ui.on', 'on_select_all', function () { operation('txted.select_all', []); });
sys.call('ui.on', 'on_copy', function () { operation('txted.copy', []); });
sys.call('ui.on', 'on_cut', function () { operation('txted.cut', []); });
sys.call('ui.on', 'on_paste', function () { operation('txted.paste', []); });
function findDialog() {
  promptDialog('Find text', [{ name: 'query', label: 'Find', value: '' }], function (values) {
    operation('txted.find', [values.query || '']);
  }) || showStatus('Enter text to find');
}
sys.call('ui.on', 'on_find', findDialog);
function replaceDialog(all) {
  promptDialog('Replace text', [
    { name: 'query', label: 'Find', value: '' },
    { name: 'replacement', label: 'Replace with', value: '' }
  ], function (values) {
    const name = all ? 'txted.replace_all' : 'txted.replace_next';
    operation(name, [values.query || '', values.replacement || '']);
  }) || showStatus('Enter search and replacement text');
}
sys.call('ui.on', 'on_replace', function () { replaceDialog(false); });
sys.call('ui.on', 'on_replace_all', function () { replaceDialog(true); });

ui.shortcut('Ctrl+S', function () { saveDocument(''); });
ui.shortcut('Ctrl+Shift+S', function () {
  saveAsDialog();
});
ui.shortcut('Ctrl+Z', function () { operation('txted.undo', []); });
ui.shortcut('Ctrl+Y', function () { operation('txted.redo', []); });
ui.shortcut('Ctrl+N', function () { newDocument(); });
ui.shortcut('Ctrl+O', openDialog);
ui.shortcut('Ctrl+X', function () { operation('txted.cut', []); });
ui.shortcut('Ctrl+C', function () { operation('txted.copy', []); });
ui.shortcut('Ctrl+V', function () { operation('txted.paste', []); });
ui.shortcut('Ctrl+A', function () { operation('txted.select_all', []); });
ui.shortcut('Ctrl+F', findDialog);
ui.shortcut('Ctrl+H', function () { replaceDialog(false); });
ui.shortcut('Ctrl+G', function () { operation('txted.find_next', []); });
ui.shortcut('F3', function () { operation('txted.find_next', []); });

ui.keys(root, function (event) {
  const modifiers = ['Control', 'Shift', 'Alt', 'Meta'];
  if (!event || typeof event.keycode !== 'number') return;
  if (event.value === 0 && modifiers.indexOf(event.code) < 0) return;
  if (modifiers.indexOf(event.code) >= 0 || event.value === 0 ||
      event.code === 'Enter' || event.code === 'PageUp' ||
      event.code === 'PageDown' || event.code === 'Escape') {
    try { sys.call('txted.key', event.keycode, event.value); } catch (e) {}
  }
  if (event.value !== 0 && event.ctrl && event.shift && event.code === 'i') {
    try { sys.call('txted.key', event.keycode, event.value); } catch (e) {}
  }
});

function startupArgs() {
  return app.args();
}
function acceptArgs(args) {
  if (!Array.isArray(args) || !args.length || typeof args[0] !== 'string') return;
  if (args[0][0] !== '/' || args[0].indexOf('\0') >= 0 || args[0].length >= 4096) return;
  openPath(args[0]);
}
acceptArgs(startupArgs());
app.on('newargs', acceptArgs);
app.on('hidden', function () {
  if (snapshot.dirty && snapshot.path) operation('txted.save', []);
});
app.on('close', function () {
  if (!snapshot.dirty) return true;
  if (dialogOpen) return false;
  dialogOpen = true;
  try {
    ui.dialog({
      title: translate('Save changes?'),
      text: translate('This document has unsaved changes.'),
      actions: [
        { id: 'save', label: translate('Save'), kind: 'filled' },
        { id: 'discard', label: translate('Discard'), kind: 'danger' },
        { id: 'cancel', label: translate('Cancel'), kind: 'cancel' }
      ]
    }, function (result) {
      dialogOpen = false;
      if (!result || result.id === 'cancel') return;
      if (result.id === 'save') {
        if (operation('txted.save', [])) ui.close();
      } else if (result.id === 'discard') {
        ui.close();
      }
    });
  } catch (error) {
    dialogOpen = false;
    return true;
  }
  return false;
});

sync(snapshot);
