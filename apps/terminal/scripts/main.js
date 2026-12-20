// SPDX-License-Identifier: LGPL-3.0-or-later
// Terminal — XML + JS + CSS + libaux-terminal.so (<aux_terminal/>)

const cmdInput = sys.call('ui.find', 'cmd_input');

const subs = [];
subs.push(sys.call('ui.on', 'on_send', function () {
  const line = sys.call('ui.text', cmdInput) || '';
  try {
    sys.call('term.write', line + '\n');
    sys.call('ui.text', cmdInput, '');
  } catch (e) {
    sys.call('ui.snackbar', 'PTY write failed', 1600);
  }
}));
subs.push(sys.call('ui.on', 'on_ctrl', function (ev) {
  const code = parseInt(ev && ev.user_data ? ev.user_data : '0', 10);
  if (code > 0 && code < 128) {
    try { sys.call('term.write_byte', code); } catch (e) {}
  }
}));
subs.push(sys.call('ui.on', 'on_clear', function () {
  try { sys.call('term.clear'); } catch (e) {}
}));
