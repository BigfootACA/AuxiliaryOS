// SPDX-License-Identifier: LGPL-3.0-or-later
// File, UTF-8, history and search behavior is provided by the shared C model.

const root = sys.call('ui.find', 'root');
const pathInput = sys.call('ui.find', 'path_input');
const statusLbl = sys.call('ui.find', 'status_lbl');
const encodingLbl = sys.call('ui.find', 'encoding_lbl');
const editorArea = sys.call('ui.find', 'editor_area');
const frameworkUi = typeof ui !== 'undefined' ? ui : null;
const frameworkApp = typeof app !== 'undefined' ? app : null;
let snapshot = sys.call('txted.snapshot');
let syncing = false;
let pending = null;

function translate(message) {
  try {
    if (typeof tr === 'function') return tr(message);
  } catch (e) {}
  try { return sys.call('tr', message); } catch (e) { return message; }
}
function showStatus(message) {
  sys.call('ui.text', statusLbl, translate(message));
}
function sync(next) {
  if (!next) return;
  snapshot = next;
  syncing = true;
  try {
    sys.call('ui.text', pathInput, next.path || '');
    sys.call('ui.text', editorArea, next.text || '');
  } finally {
    syncing = false;
  }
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
  if (frameworkUi && typeof frameworkUi.dialog === 'function') {
    frameworkUi.dialog({
      title: translate('Save changes?'),
      text: translate('This document has unsaved changes.'),
      actions: [
        { id: 'save', label: translate('Save'), kind: 'filled' },
        { id: 'discard', label: translate('Discard'), kind: 'tonal' },
        { id: 'cancel', label: translate('Cancel'), kind: 'text' }
      ]
    }, function (result) {
      if (!result || result.id === 'cancel') return;
      if (result.id === 'save') {
        if (operation('txted.save', [])) action();
      } else if (result.id === 'discard') action();
    });
    return;
  }
  pending = action;
  showStatus(translate('Save changes before continuing'));
}
function promptDialog(title, fields, done) {
  if (frameworkUi && typeof frameworkUi.dialog === 'function') {
    frameworkUi.dialog({
      title: translate(title), fields: fields, actions: [
        { id: 'ok', label: translate('OK'), kind: 'filled' },
        { id: 'cancel', label: translate('Cancel'), kind: 'text' }
      ]
    }, function (result) {
      if (result && result.id === 'ok') done(result.values || {});
    });
    return true;
  }
  return false;
}
function openPath(path) {
  if (!path) { showStatus('Enter a file path first'); return; }
  askUnsaved(function () {
    if (operation('txted.open', [path])) showStatus('Opened document');
  });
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

sys.call('ui.on', 'on_edit', function () {
  if (syncing) return;
  const text = sys.call('ui.text', editorArea) || '';
  if (!operation('txted.set', [text])) sync(snapshot);
});
sys.call('ui.on', 'on_open', function () { openPath(pathValue()); });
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
sys.call('ui.on', 'on_find', function () {
  promptDialog('Find text', [{ name: 'query', label: 'Find', value: '' }], function (values) {
    operation('txted.find', [values.query || '']);
  }) || showStatus('Enter text to find');
});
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

try { sys.call('ui.shortcut', 'Ctrl+S', function () { saveDocument(''); }); } catch (e) {}
try { sys.call('ui.shortcut', 'Ctrl+Shift+S', function () {
  saveAsDialog();
}); } catch (e) {}
try { sys.call('ui.shortcut', 'Ctrl+Z', function () { operation('txted.undo', []); }); } catch (e) {}
try { sys.call('ui.shortcut', 'Ctrl+Y', function () { operation('txted.redo', []); }); } catch (e) {}
try { sys.call('ui.keys', editorArea, function (event) {
  if (!event || event.value === 0) return;
  if (event.ctrl && event.code === 83) saveDocument('');
}); } catch (e) {}

function startupArgs() {
  try {
    if (frameworkApp && typeof frameworkApp.args === 'function') return frameworkApp.args();
    return sys.call('app.args');
  } catch (e) { return []; }
}
function acceptArgs(args) {
  if (Array.isArray(args) && args.length && typeof args[0] === 'string') openPath(args[0]);
}
acceptArgs(startupArgs());
try {
  if (frameworkApp && typeof frameworkApp.on === 'function')
    frameworkApp.on('newargs', acceptArgs);
  else sys.call('app.on', 'newargs', acceptArgs);
} catch (e) {}
try {
  if (frameworkApp && typeof frameworkApp.on === 'function') frameworkApp.on('close', function () {
    if (snapshot.dirty) { askUnsaved(function () {}); return false; }
    return true;
  });
} catch (e) {}

sync(snapshot);
