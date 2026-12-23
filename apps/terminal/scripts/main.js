// SPDX-License-Identifier: LGPL-3.0-or-later
// Terminal XML controller backed by the shared C terminal model.

const cmdInput = ui.find('cmd_input');
const searchInput = ui.find('search_input');
const serialPath = ui.find('serial_path');
const serialBaud = ui.find('serial_baud');
const statusLabel = ui.find('status_lbl');
const termView = ui.find('term_view');
let visible = true;
let commandDialogOpen = false;
const serialBauds = [50, 75, 110, 9600, 115200, 921600];
let serialPorts = ['/dev/ttyS0'];

function status(text) {
  if (statusLabel) ui.text(statusLabel, text || '');
}

function call(name, ...args) {
  try { return sys.call(name, ...args); }
  catch (e) { status(tr('Operation failed')); return null; }
}

function sendText(text) {
  if (text) call('term.write', text);
}

function sendKey(name) {
  call('term.key', name);
}

ui.on('on_send', function () {
  const line = ui.text(cmdInput) || '';
  if (!line) return;
  sendText(line + '\n');
  ui.text(cmdInput, '');
});
ui.on('on_ctrl', function (event) {
  const code = parseInt(event && event.user_data ? event.user_data : '0', 10);
  if (code > 0) call('term.send_byte', code);
});
ui.on('on_seq', function (event) {
  const kind = event && event.user_data ? event.user_data : '';
  if (kind === 'up' || kind === 'down') sendKey(kind);
});
ui.on('on_key', function (event) {
  const name = event && event.user_data ? event.user_data : '';
  if (name) sendKey(name);
});
ui.on('on_scroll', function (event) {
  const lines = parseInt(event && event.user_data ? event.user_data : '0', 10);
  if (!isNaN(lines)) call('term.scroll', lines);
});
ui.on('on_font', function (event) {
  const delta = parseInt(event && event.user_data ? event.user_data : '0', 10);
  if (isNaN(delta) || !delta) return;
  const px = call('term.font_size', delta);
  if (px !== null) status(tr('Font size') + ': ' + px + 'px');
});
ui.on('on_clear', function () {
  call('term.clear');
});
ui.on('on_copy', function () {
  const text = call('term.copy');
  if (text === null || !text) {
    status(tr('Select text first'));
    return;
  }
  try {
    sys.call('clipboard.set', text);
    status(tr('Copied'));
  } catch (e) { status(tr('Clipboard unavailable')); }
});
ui.on('on_paste', function () {
  try {
    const text = sys.call('clipboard.get');
    if (text) call('term.paste', text);
  } catch (e) { status(tr('Clipboard unavailable')); }
});
ui.on('on_search', function () {
  const query = ui.text(searchInput) || '';
  if (!query) { status(tr('Enter a search term')); return; }
  const result = call('term.search', query);
  if (!result || result.not_found) status(tr('No matches'));
  else status(tr('Match found'));
});
ui.on('on_search_input', function () {
  const query = ui.text(searchInput) || '';
  if (query) call('term.search', query);
});
ui.on('on_search_next', function () {
  const found = call('term.search_next');
  status(found ? tr('Match found') : tr('No matches'));
});
ui.on('on_search_previous', function () {
  const found = call('term.search_previous');
  status(found ? tr('Match found') : tr('No matches'));
});
ui.on('on_search_close', function () {
  call('term.search_close');
});
ui.on('on_menu', function () {
  ui.menu([
    {id: 'serial', label: tr('Serial port'), enabled: true},
    {id: 'smaller', label: tr('Smaller text'), enabled: true},
    {id: 'larger', label: tr('Larger text'), enabled: true},
    {id: 'close', label: tr('Close search'), enabled: true}
  ], function (result) {
    if (!result) return;
    if (result.id === 'serial') status(tr('Choose a port and baud rate below'));
    else if (result.id === 'smaller') call('term.font_size', -2);
    else if (result.id === 'larger') call('term.font_size', 2);
    else if (result.id === 'close') call('term.search_close');
  });
});
ui.on('on_term_fd', function (event) {
  if (!visible) return;
  const events = event && typeof event.events === 'number' ? event.events : 1;
  const id = event && typeof event.id === 'number' ? event.id : 0;
  call('term.service', events, id);
});
ui.on('on_selection', function () {
  status(tr('Selection ready to copy'));
});

function refreshSerialPorts() {
  try {
    const ports = call('term.serial_ports');
    if (Array.isArray(ports) && ports.length) serialPorts = ports;
    ui.options(serialPath, serialPorts);
    ui.options(serialBaud, serialBauds);
  } catch (e) { status(tr('Unable to list serial ports')); }
}

ui.on('on_serial_refresh', refreshSerialPorts);
ui.on('on_serial_connect', function () {
  const pathIndex = ui.value(serialPath);
  const baudIndex = ui.value(serialBaud);
  const path = serialPorts[pathIndex] || '';
  const baud = serialBauds[baudIndex];
  if (!path || !baud) {
    status(tr('Select a valid serial device and baud rate'));
    return;
  }
  if (call('term.open_serial', path, baud) !== null) {
    call('term.serial_save', path, baud);
    status(tr('Serial connected') + ': ' + path);
  }
});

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
    else if (arg.startsWith('-')) status(tr('Unknown terminal option') + ': ' + arg);
    else parsed.command.push(arg);
  }
  if (parsed.geometry && !/^([1-9][0-9]*)[xX]([1-9][0-9]*)$/.test(parsed.geometry))
    status(tr('Invalid terminal geometry'));
  if (parsed.scrollback && (!Number.isInteger(parsed.scrollback) || parsed.scrollback < 0))
    status(tr('Invalid scrollback size'));
  return parsed;
}

function applyArgs(raw) {
  const parsed = parseArgs(raw);
  if (parsed.serial) {
    refreshSerialPorts();
    const index = serialPorts.indexOf(parsed.serial);
    if (index >= 0) ui.value(serialPath, index);
    const baudIndex = serialBauds.indexOf(parsed.baud);
    if (baudIndex >= 0) ui.value(serialBaud, baudIndex);
    call('term.open_serial', parsed.serial, parsed.baud);
  }
  if (parsed.command.length && !commandDialogOpen) {
    const command = parsed.command.map(shellQuote).join(' ');
    commandDialogOpen = true;
    ui.dialog({title: tr('Run command'), text: command,
      actions: [{id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
        {id: 'run', label: tr('Run'), kind: 'filled'}]}, function (result) {
      commandDialogOpen = false;
      if (result && result.id === 'run') sendText(command + '\n');
    });
  }
}

try { applyArgs(app.args()); }
catch (e) { status(tr('Invalid startup arguments')); }
app.on('newargs', function (args) {
  try { applyArgs(args); }
  catch (e) { status(tr('Invalid startup arguments')); }
});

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
  return true;
});

try {
  const defaults = sys.call('term.serial_defaults');
  if (defaults) {
    refreshSerialPorts();
    const portIndex = serialPorts.indexOf(defaults.port || '/dev/ttyS0');
    const baudIndex = serialBauds.indexOf(defaults.baud || 115200);
    if (portIndex >= 0) ui.value(serialPath, portIndex);
    if (baudIndex >= 0) ui.value(serialBaud, baudIndex);
  }
} catch (e) {}

ui.keys(termView, function (event) {
  if (!event || event.value === 0) return;
  const names = {
    ArrowUp: 'up', ArrowDown: 'down', ArrowLeft: 'left', ArrowRight: 'right',
    Home: 'home', End: 'end', PageUp: 'pageup', PageDown: 'pagedown',
    Insert: 'insert', Delete: 'delete', Enter: 'enter', Tab: 'tab',
    Escape: 'escape', Backspace: 'backspace',
    103: 'up', 108: 'down', 105: 'left', 106: 'right',
    102: 'home', 107: 'end', 104: 'pageup', 109: 'pagedown',
    110: 'insert', 111: 'delete', 28: 'enter', 15: 'tab',
    1: 'escape', 14: 'backspace'
  };
  const key = names[event.code] || names[event.keycode];
  if (key === 'escape') call('term.search_close');
  if (key) sendKey(key);
  else if (event.text) sendText(event.text);
});

call('term.pump');
