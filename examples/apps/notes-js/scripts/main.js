// AuxiliaryOS third-party JavaScript (QuickJS-ng) demo app
const meta = sys.call('ui.find', 'meta');
const quota = sys.call('ui.find', 'quota');
const input = sys.call('ui.find', 'note_input');
const picker = sys.call('ui.find', 'tag_picker');
const list = sys.call('ui.find', 'notes_list');

const tags = ['Work', 'Personal', 'Idea'];
const info = sys.call('app.info');
const theme = sys.call('ui.theme');
let notes = [
  '[Work] Verify M3 XML + QuickJS-ng sandbox',
  '[Idea] Test storage, timer, service & broadcast'
];

function renderList() {
  sys.call('ui.clear', list);
  for (let i = 0; i < notes.length; i++) {
    const row = sys.call('ui.create', list, 'lv_label', 'note_' + i);
    sys.call('ui.text', row, (i + 1) + '. ' + notes[i]);
  }
  const v = notes.length > 10 ? 10 : notes.length;
  sys.call('ui.value', quota, v);
  sys.call('ui.text', meta,
    info.id + ' · JS (' + theme + ') · ' + notes.length + ' notes');
}

function saveNotes() {
  try {
    sys.call('storage.write', 'notes.txt', notes.join('\n'));
  } catch (e) {
    // Private storage directory may be absent in read-only test roots
  }
}

try {
  const saved = sys.call('storage.read', 'notes.txt');
  if (saved && saved.length > 0) {
    notes = saved.split('\n').filter(function (line) { return line.length > 0; });
  }
} catch (e) {
  // First launch uses seed notes
}

renderList();

const listeners = [
  sys.call('ui.on', 'on_add', function () {
    let text = sys.call('ui.text', input);
    const tagIdx = sys.call('ui.value', picker);
    const tag = tags[tagIdx] || 'Note';
    if (!text) {
      text = 'Quick note #' + (notes.length + 1);
    }
    notes.push('[' + tag + '] ' + text);
    sys.call('ui.text', input, '');
    saveNotes();
    renderList();
    sys.call('ui.snackbar', 'Added note (' + tag + ')', 2500);
  }),
  sys.call('ui.on', 'on_clear', function () {
    notes = [];
    saveNotes();
    renderList();
    sys.call('ui.snackbar', 'Cleared all notes', 2500);
  })
];
