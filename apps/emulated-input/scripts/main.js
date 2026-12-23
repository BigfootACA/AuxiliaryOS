// SPDX-License-Identifier: LGPL-3.0-or-later

const ui = {
  find: name => sys.call('ui.find', name),
  text: (handle, value) => sys.call('ui.text', handle, value),
  clear: handle => sys.call('ui.clear', handle),
  create: (parent, tag, name) => sys.call('ui.create', parent, tag, name),
  snackbar: (message, timeout) => sys.call('ui.snackbar', message, timeout),
  close: () => sys.call('ui.close'),
  on: (...args) => args.length === 2 ? sys.call('ui.on', ...args) :
    sys.call('ui.listen', ...args),
};
const root = ui.find('root');
const statusLbl = ui.find('status_lbl');
const deviceLbl = ui.find('device_lbl');
const touchStatus = ui.find('touch_status');
const modifierList = ui.find('modifier_list');
const keyList = ui.find('key_list');
const touchList = ui.find('touch_list');
const touchPath = ui.find('touch_path');
const tapX = ui.find('tap_x');
const tapY = ui.find('tap_y');
const swipeX1 = ui.find('swipe_x1');
const swipeY1 = ui.find('swipe_y1');
const swipeX2 = ui.find('swipe_x2');
const swipeY2 = ui.find('swipe_y2');
const swipeMs = ui.find('swipe_ms');
const T = typeof tr === 'function' ? tr : (s => s);

function setText(handle, value) { ui.text(handle, T(value)); }
function value(handle) { return String(ui.text(handle) || '').trim(); }
function integer(handle) {
  const parsed = Number(value(handle));
  if (!Number.isInteger(parsed)) throw new Error(T('Enter an integer'));
  return parsed;
}
function report(prefix, error) {
  const reason = error && error.message ? error.message : String(error);
  setText(statusLbl, prefix + ': ' + reason);
  ui.snackbar(T(prefix), 2200);
}
function append(list, id, label, callback, data) {
  const item = ui.create(list, 'm3_list_item', id);
  ui.text(item, label);
  ui.on(item, 'clicked', callback, String(data));
  return item;
}

let description = { keys: [], modifiers: [] };
let touchDevices = [];
let modifierState = {};

function drawDescription() {
  ui.clear(modifierList);
  ui.clear(keyList);
  for (const modifier of description.modifiers || [])
    append(modifierList, 'modifier_' + modifier.modifier, modifier.label,
      'on_modifier', modifier.modifier);
  for (const key of description.keys || [])
    append(keyList, 'key_' + key.code, key.label + '  (' + key.code + ')',
      'on_key', key.code);
}

function updateStatus() {
  let state;
  try { state = sys.call('emu.status'); }
  catch (error) { state = { ready: false, error_text: error.message }; }
  if (state && state.ready) {
    setText(statusLbl, 'Keyboard input is ready');
    setText(deviceLbl, 'Device: ' + (state.name || state.device || 'unknown'));
  } else {
    setText(statusLbl, 'Keyboard input unavailable: ' +
      (state && state.error_text || 'unknown error'));
    setText(deviceLbl, 'Start the input service and grant input-control access');
  }
}

function refreshTouch() {
  try {
    touchDevices = sys.call('emu.touch_devices') || [];
  } catch (error) {
    setText(touchStatus, 'Touch devices unavailable: ' + error.message);
    return;
  }
  ui.clear(touchList);
  setText(touchStatus, 'Touch devices: ' + touchDevices.length);
  for (let index = 0; index < touchDevices.length; index++) {
    const device = touchDevices[index];
    append(touchList, 'touch_' + index,
      (device.name || device.path) + '  ' +
        (device.multitouch ? 'multitouch' : 'single touch') +
        '  X ' + device.x_min + '..' + device.x_max +
        '  Y ' + device.y_min + '..' + device.y_max,
      'on_touch_select', index);
  }
}

function onKey(event) {
  try {
    sys.call('emu.press_key', Number(event.user_data));
    setText(statusLbl, 'Key sent: ' + event.user_data);
  } catch (error) { report('Cannot inject key', error); }
}
function onModifier(event) {
  const modifier = Number(event.user_data);
  if (!modifier) return;
  modifierState[modifier] = !modifierState[modifier];
  try {
    sys.call('emu.modifier', modifier, modifierState[modifier]);
    setText(statusLbl, modifierState[modifier] ? 'Pressed modifier' : 'Released modifier');
  } catch (error) {
    modifierState[modifier] = !modifierState[modifier];
    report('Cannot inject modifier', error);
  }
}
function onRelease() {
  try { sys.call('emu.release'); modifierState = {}; setText(statusLbl, 'Modifiers released'); }
  catch (error) { report('Cannot release modifiers', error); }
}
function onTouchSelect(event) {
  const index = Number(event.user_data);
  if (index < 0 || index >= touchDevices.length) return;
  ui.text(touchPath, touchDevices[index].path);
  setText(touchStatus, 'Selected ' + touchDevices[index].path);
}
function onTap() {
  try { sys.call('emu.tap', value(touchPath), integer(tapX), integer(tapY)); setText(touchStatus, 'Tap sent'); }
  catch (error) { report('Tap failed', error); }
}
function onSwipe() {
  try {
    sys.call('emu.swipe', value(touchPath), integer(swipeX1), integer(swipeY1),
      integer(swipeX2), integer(swipeY2), integer(swipeMs));
    setText(touchStatus, 'Swipe sent');
  } catch (error) { report('Swipe failed', error); }
}
function onExit() { ui.close(); }

ui.on('on_key', onKey);
ui.on('on_modifier', onModifier);
ui.on('on_release', onRelease);
ui.on('on_touch_select', onTouchSelect);
ui.on('on_tap', onTap);
ui.on('on_swipe', onSwipe);
ui.on('on_exit', onExit);

try { description = sys.call('emu.describe') || description; }
catch (error) { report('Input description failed', error); }
drawDescription();
updateStatus();
refreshTouch();
sys.call('app.on', 'close', onRelease);
