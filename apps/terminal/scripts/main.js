// SPDX-License-Identifier: LGPL-3.0-or-later
// Terminal XML controller. The PTY, VT parser, selection and scrollback live
// in the shared C model; this script only connects them to the declarative UI.

const T = (msgid) => typeof tr === 'function' ? tr(msgid) : msgid;
const find = (name) => sys.call('ui.find', name);
const cmdInput = find('cmd_input');
const searchInput = find('search_input');
const serialPath = find('serial_path');
const serialBaud = find('serial_baud');
const statusLabel = find('status_lbl');
const termView = find('term_view');
const listeners = [];
let visible = true;

function status(text) {
  if (statusLabel) sys.call('ui.text', statusLabel, text || '');
}

function call(name, ...args) {
  try { return sys.call(name, ...args); }
  catch (e) { status(T('Operation failed')); return null; }
}

function sendText(text) {
  if (text) call('term.write', text);
}

function sendKey(name) {
  call('term.key', name);
}

listeners.push(sys.call('ui.on', 'on_send', function () {
  const line = sys.call('ui.text', cmdInput) || '';
  if (!line) return;
  sendText(line + '\n');
  sys.call('ui.text', cmdInput, '');
}));
listeners.push(sys.call('ui.on', 'on_ctrl', function (ev) {
  const code = parseInt(ev && ev.user_data ? ev.user_data : '0', 10);
  if (code > 0) call('term.send_byte', code);
}));
listeners.push(sys.call('ui.on', 'on_seq', function (ev) {
  const kind = ev && ev.user_data ? ev.user_data : '';
  if (kind === 'up' || kind === 'down') sendKey(kind);
}));
listeners.push(sys.call('ui.on', 'on_key', function (ev) {
  const name = ev && ev.user_data ? ev.user_data : '';
  if (name) sendKey(name);
}));
listeners.push(sys.call('ui.on', 'on_scroll', function (ev) {
  const lines = parseInt(ev && ev.user_data ? ev.user_data : '0', 10);
  if (!isNaN(lines)) call('term.scroll', lines);
}));
listeners.push(sys.call('ui.on', 'on_font', function (ev) {
  const delta = parseInt(ev && ev.user_data ? ev.user_data : '0', 10);
  if (isNaN(delta) || !delta) return;
  const px = call('term.font_size', delta);
  if (px !== null) status(T('Font size') + ': ' + px + 'px');
}));
listeners.push(sys.call('ui.on', 'on_clear', function () {
  call('term.clear');
}));
listeners.push(sys.call('ui.on', 'on_copy', function () {
  const text = call('term.copy');
  if (text === null || !text) {
    status(T('Select text first'));
    return;
  }
  try {
    sys.call('clipboard.set', text);
    status(T('Copied'));
  } catch (e) { status(T('Clipboard unavailable')); }
}));
listeners.push(sys.call('ui.on', 'on_paste', function () {
  try {
    const text = sys.call('clipboard.get');
    if (text) call('term.paste', text);
  } catch (e) { status(T('Clipboard unavailable')); }
}));
listeners.push(sys.call('ui.on', 'on_search', function () {
  const query = sys.call('ui.text', searchInput) || '';
  if (!query) { status(T('Enter a search term')); return; }
  const result = call('term.search', query);
  if (!result || result.not_found) status(T('No matches'));
  else status(T('Match found'));
}));
listeners.push(sys.call('ui.on', 'on_search_next', function () {
  const found = call('term.search_next');
  status(found ? T('Match found') : T('No matches'));
}));
listeners.push(sys.call('ui.on', 'on_search_previous', function () {
  const found = call('term.search_previous');
  status(found ? T('Match found') : T('No matches'));
}));
listeners.push(sys.call('ui.on', 'on_term_output', function () {
  if (visible) call('term.pump');
}));
listeners.push(sys.call('ui.on', 'on_selection', function () {
  status(T('Selection ready to copy'));
}));
listeners.push(sys.call('ui.on', 'on_tab_shell', function () {
  status(T('Shell session'));
}));
listeners.push(sys.call('ui.on', 'on_tab_new', function () {
  try { app.launch('org.auxiliaryos.terminal.Main', {}); }
  catch (e) { status(T('Unable to open a new tab')); }
}));
listeners.push(sys.call('ui.on', 'on_tab_serial', function () {
  status(T('Choose a serial device and baud rate'));
}));
listeners.push(sys.call('ui.on', 'on_serial_connect', function () {
  const path = sys.call('ui.text', serialPath) || '';
  const baudText = sys.call('ui.text', serialBaud) || '115200';
  const baud = parseInt(baudText, 10);
  if (!path || isNaN(baud) || baud < 1) {
    status(T('Enter a valid serial device and baud rate'));
    return;
  }
  if (call('term.open_serial', path, baud) !== null) {
    call('term.serial_save', path, baud);
    status(T('Serial connected') + ': ' + path);
  }
}));

try {
  const args = app.args();
  if (args && args.length) {
    const command = Array.isArray(args) ? args.join(' ') : '' + args;
    if (command) sendText(command + '\n');
  }
} catch (e) {}

app.on('visible', function () {
  visible = true;
  call('term.active', true);
  call('term.pump');
});
app.on('hidden', function () {
  visible = false;
  call('term.active', false);
});
app.on('close', function () {
  visible = false;
  call('term.active', false);
});

try {
  const defaults = sys.call('term.serial_defaults');
  if (defaults) {
    sys.call('ui.text', serialPath, defaults.port || '/dev/ttyS0');
    sys.call('ui.text', serialBaud, '' + (defaults.baud || 115200));
  }
} catch (e) {}

// xml-fw provides ui.keys for physical keyboards. Keep the call optional while
// older apphost builds are in circulation; the command field still accepts text.
try {
  sys.call('ui.keys', termView, function (ev) {
    if (!ev || ev.value === 0) return;
    const names = {
      103: 'up', 108: 'down', 105: 'left', 106: 'right',
      102: 'home', 107: 'end', 104: 'pageup', 109: 'pagedown',
      110: 'insert', 111: 'delete', 28: 'enter', 15: 'tab',
      1: 'escape', 14: 'backspace'
    };
    const key = names[ev.code];
    if (key) sendKey(key);
  });
} catch (e) {}

call('term.pump');
