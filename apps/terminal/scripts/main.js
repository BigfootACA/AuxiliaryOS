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
const serialBauds = [50, 75, 110, 9600, 115200, 921600];
let serialPorts = ['/dev/ttyS0'];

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
listeners.push(sys.call('ui.on', 'on_search_close', function () {
  call('term.search_close');
}));
listeners.push(sys.call('ui.on', 'on_menu', function () {
  ui.menu([
    {id: 'serial', label: T('Serial port'), enabled: true},
    {id: 'smaller', label: T('Smaller text'), enabled: true},
    {id: 'larger', label: T('Larger text'), enabled: true},
    {id: 'close', label: T('Close search'), enabled: true}
  ], function (result) {
    if (!result) return;
    if (result.id === 'serial') status(T('Choose a port and baud rate below'));
    else if (result.id === 'smaller') call('term.font_size', -2);
    else if (result.id === 'larger') call('term.font_size', 2);
    else if (result.id === 'close') call('term.search_close');
  });
}));
listeners.push(sys.call('ui.on', 'on_term_fd', function (event) {
  if (!visible) return;
  const events = event && typeof event.events === 'number' ? event.events : 1;
  call('term.service', events);
}));
listeners.push(sys.call('ui.on', 'on_term_output', function () {
  if (visible) call('term.pump');
}));
listeners.push(sys.call('ui.on', 'on_selection', function () {
  status(T('Selection ready to copy'));
}));
function refreshSerialPorts() {
  try {
    const ports = call('term.serial_ports');
    if (Array.isArray(ports) && ports.length) serialPorts = ports;
    sys.call('ui.options', serialPath, serialPorts.join('\\n'));
    sys.call('ui.options', serialBaud, serialBauds.join('\\n'));
  } catch (e) { status(T('Unable to list serial ports')); }
}
listeners.push(sys.call('ui.on', 'on_serial_refresh', refreshSerialPorts));
listeners.push(sys.call('ui.on', 'on_serial_connect', function () {
  const pathIndex = call('ui.value', serialPath);
  const baudIndex = call('ui.value', serialBaud);
  const path = serialPorts[pathIndex] || '';
  const baud = serialBauds[baudIndex];
  if (!path || !baud) {
    status(T('Select a valid serial device and baud rate'));
    return;
  }
  if (call('term.open_serial', path, baud) !== null) {
    call('term.serial_save', path, baud);
    status(T('Serial connected') + ': ' + path);
  }
}));

function shellQuote(value) {
  return "'" + String(value).replace(/'/g, "'\\''") + "'";
}

function parseArgs(raw) {
  const parsed = {command: [], serial: '', baud: 115200, geometry: '', scrollback: 0};
  const args = Array.isArray(raw) ? raw.slice() : [];
  for (let index = 0; index < args.length; index++) {
    const arg = String(args[index]);
    const next = () => index + 1 < args.length ? String(args[++index]) : '';
    if (arg === '-g') parsed.geometry = next();
    else if (arg === '-s') parsed.scrollback = Number(next());
    else if (arg === '--serial') parsed.serial = next();
    else if (arg === '--baud') parsed.baud = Number(next());
    else if (arg === '-d') next();
    else if (arg === '--') { while (++index < args.length) parsed.command.push(String(args[index])); }
    else if (arg.startsWith('-')) { status(T('Unknown terminal option') + ': ' + arg); }
    else parsed.command.push(arg);
  }
  if (parsed.geometry && !/^([1-9][0-9]*)[xX]([1-9][0-9]*)$/.test(parsed.geometry))
    status(T('Invalid terminal geometry'));
  if (parsed.scrollback && (!Number.isInteger(parsed.scrollback) || parsed.scrollback < 0))
    status(T('Invalid scrollback size'));
  return parsed;
}

try {
  const parsed = parseArgs(app.args());
  if (parsed.serial) {
    refreshSerialPorts();
    const index = serialPorts.indexOf(parsed.serial);
    if (index >= 0) sys.call('ui.value', serialPath, index);
    const baudIndex = serialBauds.indexOf(parsed.baud);
    if (baudIndex >= 0) sys.call('ui.value', serialBaud, baudIndex);
    call('term.open_serial', parsed.serial, parsed.baud);
  }
  if (parsed.command.length) {
    const command = parsed.command.map(shellQuote).join(' ');
    ui.dialog({title: T('Run command'), text: command,
      actions: [{id: 'cancel', label: T('Cancel'), kind: 'text'},
        {id: 'run', label: T('Run'), kind: 'filled'}]}, function (result) {
      if (result && result.id === 'run') sendText(command + '\n');
    });
  }
} catch (e) { status(T('Invalid startup arguments')); }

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
    refreshSerialPorts();
    const portIndex = serialPorts.indexOf(defaults.port || '/dev/ttyS0');
    const baudIndex = serialBauds.indexOf(defaults.baud || 115200);
    if (portIndex >= 0) sys.call('ui.value', serialPath, portIndex);
    if (baudIndex >= 0) sys.call('ui.value', serialBaud, baudIndex);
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
    else if (ev.value && !ev.ctrl && !ev.alt && !ev.meta)
      sendText(String.fromCodePoint(ev.value));
    else if (ev.value && ev.ctrl && ev.value < 128)
      call('term.send_byte', ev.value & 31);
  });
} catch (e) {}

call('term.pump');
