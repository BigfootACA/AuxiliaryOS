// SPDX-License-Identifier: LGPL-3.0-or-later

const ui = {
  find: name => sys.call('ui.find', name),
  text: (handle, value) => sys.call('ui.text', handle, value),
  on: (...args) => sys.call('ui.on', ...args),
  keys: (handle, callback) => sys.call('ui.keys', handle, callback),
  a11y: (handle, options) => sys.call('ui.a11y', handle, options),
  close: () => sys.call('ui.close'),
};
const T = typeof tr === 'function' ? tr : (s => s);
const root = ui.find('root');
const pad = ui.find('pad');
const coord = ui.find('coord_lbl');
const clear = ui.find('btn_clear');
const close = ui.find('btn_close');

function setText(value) { ui.text(coord, T(value)); }
function onPointer(event) {
  setText(event && event.user_data ? event.user_data : 'Pointer active');
}
function onTouch(event) {
  if (event && event.user_data) setText(event.user_data);
}
function onPinch(event) {
  const scale = Number(event && (event.scale || event.user_data) || 1);
  setText('Pinch ' + scale.toFixed(2) + '×');
}
function onClear() {
  try { sys.call('ptr.reset'); setText('Touch or move pointer anywhere to draw trails'); }
  catch (error) { setText('Clear failed: ' + error.message); }
}
function onClose() { ui.close(); }

ui.on('on_pointer', onPointer);
ui.on('pad', 'touch', onTouch);
ui.on('pad', 'pinch', onPinch);
ui.on('on_clear', onClear);
ui.on('on_close', onClose);
ui.keys(root, function (event) {
  if (event.value === 0) return;
  if (event.code === 'Escape' || event.code === 1) onClose();
  else if (event.code === 'C' || event.code === 46 ||
    event.code === 'Delete' || event.code === 111) onClear();
});
ui.a11y(pad, { label: T('Pointer trail drawing area'), role: 'canvas', state: 'enabled' });
ui.a11y(clear, { label: T('Clear pointer trails'), role: 'button', state: 'enabled' });
ui.a11y(close, { label: T('Close pointer test'), role: 'button', state: 'enabled' });
