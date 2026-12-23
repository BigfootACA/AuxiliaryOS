// SPDX-License-Identifier: LGPL-3.0-or-later
// Terminal XML controller backed by the shared C terminal model.

const cmdInput = ui.find('cmd_input');
const searchInput = ui.find('search_input');
const serialPath = ui.find('serial_path');
const serialBaud = ui.find('serial_baud');
const statusLabel = ui.find('status_lbl');
const termView = ui.find('term_view');
const bar = ui.find('bar');
let visible = true;
let commandDialogOpen = false;
let serialBauds = [50, 75, 110, 134, 150, 200, 300, 600, 1200, 1800,
  2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800,
  500000, 576000, 921600, 1000000, 1152000, 1500000, 2000000,
  2500000, 3000000, 3500000, 4000000];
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
  const result = call('term.search', query);
  if (!query) status(tr('Search cleared'));
  else if (!result || result.not_found) status(tr('No matches'));
  else status(tr('Match found'));
});
ui.on('on_search_input', function () {
  const query = ui.text(searchInput) || '';
  const result = call('term.search', query);
  if (query && (!result || result.not_found)) status(tr('No matches'));
});
ui.on('on_search_ready', function () {
  const query = ui.text(searchInput) || '';
  const result = call('term.search', query);
  if (query && (!result || result.not_found)) status(tr('No matches'));
});
ui.on('on_search_next', function () {
  const query = ui.text(searchInput) || '';
  if (!query) return;
  let found = call('term.search_next');
  if (found === null) {
    const result = call('term.search', query);
    found = result && !result.not_found;
  }
  status(found ? tr('Match found') : tr('No matches'));
});
ui.on('on_search_previous', function () {
  const query = ui.text(searchInput) || '';
  if (!query) return;
  let found = call('term.search_previous');
  if (found === null) {
    const result = call('term.search', query);
    found = result && !result.not_found;
  }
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
  const events = event && typeof event.events === 'number' ? event.events : 1;
  const id = event && typeof event.id === 'number' ? event.id : 0;
  call('term.service', events, id);
});
ui.on('on_selection', function (event) {
  const text = event && event.user_data ? event.user_data : '';
  if (!text) return;
  try {
    sys.call('clipboard.set', text);
    status(tr('Copied'));
  } catch (e) { status(tr('Clipboard unavailable')); }
});
ui.on('on_term_title', function (event) {
  const title = event && event.user_data ? event.user_data : 'Terminal';
  if (bar) ui.text(bar, title);
});
ui.on('on_term_exit', function () {
  ui.close();
});

function refreshSerialPorts() {
  try {
    const ports = call('term.serial_ports');
    if (Array.isArray(ports) && ports.length) serialPorts = ports;
    const bauds = call('term.serial_bauds');
    if (Array.isArray(bauds) && bauds.length) serialBauds = bauds;
    ui.options(serialBaud, serialBauds.join('\n'));
    if (serialPorts.length) {
      ui.placeholder(serialPath, tr('Serial device') + ': ' + serialPorts.join(', '));
    }
  } catch (e) { status(tr('Unable to list serial ports')); }
}

ui.on('on_serial_refresh', refreshSerialPorts);
ui.on('on_serial_connect', function () {
  const path = ui.text(serialPath) || '';
  const baudIndex = ui.value(serialBaud);
  const baud = serialBauds[baudIndex];
  if (!path || !baud) {
    status(tr('Select a valid serial device and baud rate'));
    return;
  }
  try {
    sys.call('term.open_serial', path, baud);
    sys.call('term.serial_save', path, baud);
    status(tr('Serial connected') + ': ' + path);
  } catch (e) { status(tr('Unable to open serial port')); }
});

function parseArgs(raw) {
  const parsed = {command: [], serial: '', baud: 115200, geometry: '',
    scrollback: 0, invalid: false, once: false};
  const args = Array.isArray(raw) ? raw.slice() : [];
  for (let index = 0; index < args.length; index++) {
    const arg = String(args[index]);
    const next = () => index + 1 < args.length ? String(args[++index]) : '';
    if (arg === '-g' || arg === '--geometry') parsed.geometry = next();
    else if (arg.startsWith('-g') && arg.length > 2) parsed.geometry = arg.slice(2);
    else if (arg.startsWith('--geometry=')) parsed.geometry = arg.slice(11);
    else if (arg === '-s' || arg === '--scrollback') parsed.scrollback = Number(next());
    else if (arg.startsWith('--scrollback=')) parsed.scrollback = Number(arg.slice(12));
    else if (arg.startsWith('-s') && arg.length > 2) parsed.scrollback = Number(arg.slice(2));
    else if (arg === '--serial') parsed.serial = next();
    else if (arg.startsWith('--serial=')) parsed.serial = arg.slice(9);
    else if (arg === '--baud') parsed.baud = Number(next());
    else if (arg.startsWith('--baud=')) parsed.baud = Number(arg.slice(7));
    else if (arg === '-d' || arg === '--display') next();
    else if (arg.startsWith('--display=')) {}
    else if (arg === '--once') parsed.once = true;
    else if (arg === '--') { while (++index < args.length) parsed.command.push(String(args[index])); }
    else if (arg.startsWith('-')) {
      parsed.invalid = true;
      status(tr('Unknown terminal option') + ': ' + arg);
    }
    else parsed.command.push(arg);
  }
  if (parsed.geometry) {
    const match = /^([1-9][0-9]*)[xX]([1-9][0-9]*)$/.exec(parsed.geometry);
    if (!match || Number(match[1]) > 240 || Number(match[2]) > 4096) {
      parsed.invalid = true;
      status(tr('Invalid terminal geometry'));
    }
  }
  if (!Number.isInteger(parsed.scrollback) || parsed.scrollback < 0 || parsed.scrollback > 65536) {
    parsed.invalid = true;
    status(tr('Invalid scrollback size'));
  }
  if (!Number.isInteger(parsed.baud) || serialBauds.indexOf(parsed.baud) < 0) {
    parsed.invalid = true;
    status(tr('Invalid baud rate'));
  }
  if (parsed.serial && parsed.serial.indexOf('/dev/') !== 0) {
    parsed.invalid = true;
    status(tr('Invalid serial device'));
  }
  return parsed;
}

function applyArgs(raw) {
  const parsed = parseArgs(raw);
  if (parsed.invalid) return;
  if (parsed.serial) {
    const baudIndex = serialBauds.indexOf(parsed.baud);
    if (baudIndex >= 0) ui.value(serialBaud, baudIndex);
    ui.text(serialPath, parsed.serial);
    try {
      sys.call('term.open_serial', parsed.serial, parsed.baud);
      sys.call('term.serial_save', parsed.serial, parsed.baud);
    } catch (e) { status(tr('Unable to open serial port')); }
  }
  if (parsed.command.length && !commandDialogOpen) {
    const command = parsed.command.join(' ');
    let columns = 100;
    let rows = 32;
    if (parsed.geometry) {
      const match = /^([0-9]+)x([0-9]+)$/i.exec(parsed.geometry);
      columns = Number(match[1]);
      rows = Number(match[2]);
    }
    commandDialogOpen = true;
    ui.dialog({title: tr('Run command'), text: command,
      actions: [{id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
        {id: 'run', label: tr('Run'), kind: 'filled'}]}, function (result) {
      commandDialogOpen = false;
      if (result && result.id === 'run') {
        try {
          sys.call('term.launch', parsed.command,
            {columns: columns, rows: rows, scrollback: parsed.scrollback});
        } catch (e) { status(tr('Unable to start command')); }
      }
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
  /* Keep the PTY watch alive while only the window is hidden. */
  call('term.active', true);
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
    ui.text(serialPath, defaults.port || '/dev/ttyS0');
    const baudIndex = serialBauds.indexOf(defaults.baud || 115200);
    if (baudIndex >= 0) ui.value(serialBaud, baudIndex);
  }
} catch (e) {}

call('term.pump');
ui.a11y(termView, {label: tr('Terminal output'), role: 'textbox', state: 'enabled'});
