// SPDX-License-Identifier: LGPL-3.0-or-later
// Terminal XML controller; the session, the grid and Find are the C terminal's.

function call(name, ...args) {
  try { return sys.call(name, ...args); }
  catch (e) { ui.snackbar(tr('Operation failed')); return null; }
}

ui.on('on_key', function (event) { call('term.send', event.user_data); });
ui.on('on_zoom', function (event) { call('term.zoom', parseInt(event.user_data, 10)); });
ui.on('on_find', function () { call('term.find'); });
ui.on('on_copy', function () {
  if (call('term.copy') === false) ui.snackbar(tr('Select text first'));
});
ui.on('on_paste', function () { call('term.paste'); });

function openSerial(error, chosen) {
  const info = call('term.serial_info');
  if (!info) return;
  const lines = [];
  if (error) lines.push(error);
  if (info.found) lines.push(tr('Discovered') + ': ' + info.found);
  ui.dialog({title: tr('Open serial port'), text: lines.join('\n'), fields: [
    {name: 'port', label: tr('Serial port'), value: chosen ? chosen.port : info.port},
    {name: 'baud', type: 'select', label: tr('Baud rate'), options: info.bauds,
      value: chosen ? chosen.baud : info.baud}
  ], actions: [
    {id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
    {id: 'connect', label: tr('Connect'), kind: 'filled'}
  ]}, function (result) {
    if (result.response !== 'accept') return;
    const failed = call('term.open_serial', result.values.port, result.values.baud);
    if (failed) openSerial(failed, result.values);
  });
}
ui.on('on_serial', function () { openSerial('', null); });

ui.on('on_term_fd', function (event) { call('term.service', event.events, event.id); });
ui.on('on_term_exit', function () {
  call('term.hidden', true);
  ui.close();
});

// Back puts the keyboard or Find away; a running program is never closed by it.
app.on('back', function () { return call('term.back') === true; });
app.on('visible', function () { call('term.hidden', false); });
app.on('hidden', function () { call('term.hidden', true); });
app.on('close', function () {
  call('term.hidden', true);
  return true;
});

function quit(message) {
  ui.dialog({title: tr('Terminal'), text: message}, function () { ui.close(); });
}

function run(accept) {
  const failed = call('term.start', accept);
  if (failed) quit(failed);
}

// The command line is another application's: what it names is run only when agreed to.
function start() {
  const info = call('term.startup', app.args());
  if (!info) return;
  call('term.attach');
  if (info.running) return;
  if (info.help) {
    quit('terminal [-d INDEX] [-g COLSxROWS] [-s LINES] [--serial PORT] [--baud RATE] [--] ' +
      '[COMMAND [ARG]...]');
  } else if (info.other_display) {
    // The launcher opens the window there; it does not know an abbreviated option.
    quit(tr('Write the display option in full: -d or --display'));
  } else if (info.bad_serial) {
    quit(tr('Invalid serial port or baud rate'));
  } else if (info.bad_option) {
    quit(tr('Invalid startup arguments'));
  } else if (info.serial || info.command) {
    ui.dialog({
      title: info.serial ? tr('Open serial port') : tr('Run command'),
      text: info.serial || info.command,
      actions: [
        {id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
        {id: 'run', label: info.serial ? tr('Connect') : tr('Run'), kind: 'filled'}
      ]
    }, function (result) { run(result.id === 'run'); });
  } else {
    run(true);
  }
}
start();
