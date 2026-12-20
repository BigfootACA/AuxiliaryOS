// SPDX-License-Identifier: LGPL-3.0-or-later
// Terminal — XML + JS + CSS + libaux-terminal.so (libtsm VT100 + PTY)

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
  if (code > 0) {
    try { sys.call('term.send_byte', code); } catch (e) {}
  }
}));
subs.push(sys.call('ui.on', 'on_seq', function (ev) {
  const kind = ev && ev.user_data ? ev.user_data : '';
  const seq = kind === 'up' ? '\x1b[A' : (kind === 'down' ? '\x1b[B' : '');
  if (seq) {
    try { sys.call('term.write', seq); } catch (e) {}
  }
}));
subs.push(sys.call('ui.on', 'on_font', function (ev) {
  const delta = parseInt(ev && ev.user_data ? ev.user_data : '0', 10);
  if (!isNaN(delta) && delta !== 0) {
    try {
      const px = sys.call('term.font_size', delta);
      sys.call('ui.snackbar', 'Font: ' + px + 'px', 1200);
    } catch (e) {}
  }
}));
subs.push(sys.call('ui.on', 'on_clear', function () {
  try { sys.call('term.clear'); } catch (e) {}
}));
