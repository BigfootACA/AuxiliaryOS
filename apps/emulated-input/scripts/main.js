// SPDX-License-Identifier: LGPL-3.0-or-later

const statusLbl = ui.find('status_lbl');
const modifiers = [1, 2, 4, 8].map(bit => ({ bit: bit, handle: ui.find('mod' + bit) }));
const keys = [
  59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 87, 88,
  1, 15, 28, 14, 111, 110, 102, 107, 104, 109, 105, 103, 108, 106, 57,
  2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
  30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50, 49,
  24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44,
];

// printf for the %s of a translated message.
function format(message, value) {
  return tr(message).replace('%s', () => value);
}
function report(text, error) {
  ui.text(statusLbl, text);
  ui.class(statusLbl, error ? 'error-' + ui.theme() : '');
}
// The chips show what is held down, not what was last clicked.
function syncModifiers() {
  const held = sys.call('emu.status').modifiers;
  modifiers.forEach(item => ui.checked(item.handle, (held & item.bit) !== 0));
}
function attempt(call, done, failure) {
  try {
    call();
    report(done, false);
  } catch (error) {
    report(tr(failure) + ': ' + error.message, true);
  }
  syncModifiers();
}

ui.on('on_key', function (event) {
  const code = Number(event.target.substring(1));
  const label = ui.text(ui.find(event.target));
  attempt(() => sys.call('emu.press_key', code), format('Sent %s', label || tr('key')),
    'Cannot inject key');
});
ui.on('on_modifier', function (event) {
  const item = modifiers.find(entry => 'mod' + entry.bit === event.target);
  const pressed = ui.checked(item.handle);
  const label = ui.text(item.handle) || tr('modifier');
  attempt(() => sys.call('emu.modifier', item.bit, pressed),
    format(pressed ? 'Pressed %s' : 'Released %s', label), 'Cannot inject modifier');
});
ui.on('on_release', function () {
  attempt(() => sys.call('emu.release'), tr('Modifiers released'), 'Cannot release modifiers');
});
ui.on('on_exit', () => ui.close());

const state = sys.call('emu.status');
ui.text(ui.find('status_title'),
  tr(state.ready ? 'Keyboard input is ready' : 'No keyboard input device'));
ui.text(ui.find('hint_lbl'), tr(state.ready ?
  'Keys go through the input service; no device node is opened.' :
  'Start the input service and allow this user to open a keyboard.'));
if (state.ready) report(format('Device: %s', state.name), false);
else report(state.error_text, true);
if (!state.ready) {
  keys.forEach(code => ui.enabled(ui.find('k' + code), false));
  modifiers.forEach(item => ui.enabled(item.handle, false));
  ui.enabled(ui.find('release_btn'), false);
}
syncModifiers();
ui.a11y(ui.find('exit_btn'), { label: tr('Exit'), role: 'button' });
