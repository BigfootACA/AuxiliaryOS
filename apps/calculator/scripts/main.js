// SPDX-License-Identifier: LGPL-3.0-or-later
// The calculator model and parser are shared with the built-in C application.

const root = sys.call('ui.find', 'root');
const historyLbl = sys.call('ui.find', 'history');
const exprLbl = sys.call('ui.find', 'expr');
const resultLbl = sys.call('ui.find', 'result');

function translate(message) {
  return tr(message);
}

function pretty(text) {
  return String(text || '').replace(/\*/g, ' × ').replace(/\//g, ' ÷ ');
}

function show(snapshot) {
  if (!snapshot) return;
  sys.call('ui.text', historyLbl, pretty(snapshot.history || ''));
  sys.call('ui.text', exprLbl, pretty(snapshot.expression || ''));
  sys.call('ui.text', resultLbl,
    snapshot.error ? translate(snapshot.error) : pretty(snapshot.display || '0'));
}

function apply(action) {
  try {
    const snapshot = sys.call('calc.apply', action);
    show(snapshot);
    if (snapshot && snapshot.quit) ui.close();
  } catch (e) {
    sys.call('ui.snackbar', translate('Calculator action failed'), 1800);
  }
}

function keyboardAction(event) {
  if (!event) return;
  if (event.value === 0) {
    if (event.code === 'Shift' || event.code === 'Control' ||
        event.code === 'Alt' || event.code === 'Meta') {
      try { sys.call('calc.key', event.keycode, event.value); } catch (e) {}
    }
    return;
  }
  if (event && typeof event.keycode === 'number') {
    try {
      const snapshot = sys.call('calc.key', event.keycode,
        event.value === undefined ? 1 : event.value);
      show(snapshot);
      if (snapshot && snapshot.quit) ui.close();
      return;
    } catch (e) {}
  }
  const key = String(event.code || event.key || event.text || event.user_data || '').toLowerCase();
  const value = event && event.value !== undefined ? event.value : 1;
  const names = {
    '0': '0', '1': '1', '2': '2', '3': '3', '4': '4', '5': '5',
    '6': '6', '7': '7', '8': '8', '9': '9',
    'period': 'decimal', 'numpaddecimal': 'decimal', '.': 'decimal',
    'equal': 'equals', 'enter': 'equals', 'numpadenter': 'equals',
    'numpadadd': 'add', '+': 'add', 'minus': 'subtract', '-': 'subtract',
    'numpadsubtract': 'subtract', 'numpadmultiply': 'multiply', '*': 'multiply',
    'numpaddivide': 'divide', '/': 'divide', 'backspace': 'backspace',
    'delete': 'clear', 'clear': 'clear', 'c': 'clear',
    'f9': 'sign', '%': 'percent'
  };
  const action = names[key];
  if (!action) return;
  apply(action);
}

show(sys.call('calc.snapshot'));
sys.call('ui.on', 'on_key', function (event) {
  const action = event && event.user_data;
  if (action) apply(action);
});

ui.keys(root, keyboardAction);

for (const name of ['btn_clear', 'btn_sign', 'btn_percent', 'btn_backspace',
  'btn_divide', 'btn_multiply', 'btn_subtract', 'btn_equals', 'btn_add']) {
  ui.a11y(sys.call('ui.find', name), {
    label: translate(name.replace('btn_', '')), role: 'button'
  });
}
