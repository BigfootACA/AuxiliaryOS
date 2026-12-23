// SPDX-License-Identifier: LGPL-3.0-or-later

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
const T = tr;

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
let description = { keys: [], modifiers: [] };
let touchDevices = [];
let modifierState = {};
let modifierView;
let keyView;
let touchView;

function drawDescription() {
  modifierView.setCount((description.modifiers || []).length);
  keyView.setCount((description.keys || []).length);
  modifierView.refresh();
  keyView.refresh();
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
    touchDevices = [];
    touchView.setCount(0);
    touchView.refresh();
    setText(touchStatus, 'Touch devices unavailable: ' + error.message);
    return;
  }
  touchView.setCount(touchDevices.length);
  touchView.refresh();
}

function onKey(event) {
  const key = description.keys[event.index];
  if (!key) return;
  try {
    sys.call('emu.press_key', key.code);
    setText(statusLbl, 'Key sent: ' + key.label);
  } catch (error) { report('Cannot inject key', error); }
}
function onModifier(event) {
  const item = description.modifiers[event.index];
  const modifier = item ? item.modifier : 0;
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
  const index = Number(event.index);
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
modifierView = ui.vlist(modifierList, {
  count: 0,
  bind: row => ({ label: (description.modifiers[row.index] || {}).label || '', enabled: true }),
  activate: onModifier,
});
keyView = ui.vlist(keyList, {
  count: 0,
  bind: row => {
    const key = description.keys[row.index];
    return key ? { label: key.label + '  (' + key.code + ')', enabled: true } :
      { label: '', enabled: false };
  },
  activate: onKey,
});
touchView = ui.vlist(touchList, {
  count: 0,
  bind: row => {
    const device = touchDevices[row.index];
    return device ? { label: (device.name || device.path) + '  ' +
      (device.multitouch ? 'multitouch' : 'single touch') + '  X ' +
      device.x_min + '..' + device.x_max + '  Y ' + device.y_min + '..' +
      device.y_max, enabled: true } : { label: '', enabled: false };
  },
  activate: onTouchSelect,
});
drawDescription();
updateStatus();
refreshTouch();
app.on('close', function () { onRelease(); return true; });
