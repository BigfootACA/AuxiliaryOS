// SPDX-License-Identifier: LGPL-3.0-or-later
// Emulated Input — XML + JS + CSS + libaux-emulated-input.so

const statusLbl = sys.call('ui.find', 'status_lbl');
let sent = 0;

const subs = [];
subs.push(sys.call('ui.on', 'on_key', function (ev) {
  const code = parseInt(ev && ev.user_data ? ev.user_data : '0', 10);
  if (code <= 0) return;
  try {
    sys.call('emu.tap_key', code);
    sent += 1;
    sys.call('ui.text', statusLbl, 'Sent key code ' + code + ' (total ' + sent + ')');
  } catch (e) {
    sys.call('ui.text', statusLbl, 'Failed to send key ' + code);
    sys.call('ui.snackbar', 'Emulated input device unavailable', 1800);
  }
}));
