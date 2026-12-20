// SPDX-License-Identifier: LGPL-3.0-or-later
// Text Editor — XML + JS + CSS + libaux-text-editor.so

const pathInput = sys.call('ui.find', 'path_input');
const statusLbl = sys.call('ui.find', 'status_lbl');
const editorArea = sys.call('ui.find', 'editor_area');

let currentPath = '/tmp/note.txt';
let dirty = false;

function updateStatus() {
  const txt = sys.call('ui.text', editorArea) || '';
  let lines = 1;
  for (let i = 0; i < txt.length; i++) {
    if (txt[i] === '\n') lines++;
  }
  const tag = dirty ? ' (modified)' : '';
  sys.call(
    'ui.text',
    statusLbl,
    (currentPath || 'Untitled') + tag + ' | ' + txt.length + ' chars, ' + lines + ' lines'
  );
}

try {
  const handoff = sys.call('txted.read', '/tmp/.aux-open-path').trim();
  if (handoff) {
    const content = sys.call('txted.read', handoff);
    currentPath = handoff;
    sys.call('ui.text', editorArea, content);
    try { sys.call('txted.write', '/tmp/.aux-open-path', ''); } catch (e) {}
  }
} catch (e) {
  try {
    const saved = sys.call('state.restore');
    if (saved && typeof saved === 'object') {
      if (typeof saved.path === 'string' && saved.path) currentPath = saved.path;
      if (typeof saved.text === 'string') sys.call('ui.text', editorArea, saved.text);
    }
  } catch (e2) {}
}

sys.call('ui.text', pathInput, currentPath);
updateStatus();

const subs = [];
subs.push(sys.call('ui.on', 'on_edit', function () {
  dirty = true;
  updateStatus();
  try {
    sys.call('state.save', { path: currentPath, text: sys.call('ui.text', editorArea) || '' });
  } catch (e) {}
}));

subs.push(sys.call('ui.on', 'on_open', function () {
  const p = sys.call('ui.text', pathInput) || '';
  if (!p) {
    sys.call('ui.snackbar', 'Enter a file path first', 1800);
    return;
  }
  try {
    const content = sys.call('txted.read', p);
    currentPath = p;
    sys.call('ui.text', editorArea, content);
    dirty = false;
    updateStatus();
    sys.call('ui.snackbar', 'Opened ' + p, 1800);
  } catch (e) {
    sys.call('ui.snackbar', 'Cannot open: ' + p, 2200);
  }
}));

subs.push(sys.call('ui.on', 'on_save', function () {
  const p = sys.call('ui.text', pathInput) || '';
  if (!p) {
    sys.call('ui.snackbar', 'Enter a file path to save', 1800);
    return;
  }
  const content = sys.call('ui.text', editorArea) || '';
  try {
    sys.call('txted.write', p, content);
    currentPath = p;
    dirty = false;
    updateStatus();
    sys.call('ui.snackbar', 'Saved ' + p, 1800);
  } catch (e) {
    sys.call('ui.snackbar', 'Save failed: ' + p, 2200);
  }
}));

subs.push(sys.call('ui.on', 'on_new', function () {
  currentPath = '/tmp/untitled.txt';
  sys.call('ui.text', pathInput, currentPath);
  sys.call('ui.text', editorArea, '');
  dirty = false;
  updateStatus();
  sys.call('ui.snackbar', 'New document', 1400);
}));
