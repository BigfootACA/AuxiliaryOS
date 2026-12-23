// SPDX-License-Identifier: LGPL-3.0-or-later
// The calculator model and parser are shared with the built-in C application.

const root = sys.call('ui.find', 'root');
const historyLbl = sys.call('ui.find', 'history');
const exprLbl = sys.call('ui.find', 'expr');
const resultLbl = sys.call('ui.find', 'result');

function translate(message) {
  try {
    if (typeof tr === 'function') return tr(message);
  } catch (e) {}
  try { return sys.call('tr', message); } catch (e) { return message; }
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
    show(sys.call('calc.apply', action));
  } catch (e) {
    sys.call('ui.snackbar', translate('Calculator action failed'), 1800);
  }
}

function keyboardAction(event) {
  if (event && typeof event.code === 'number') {
    try {
      const snapshot = sys.call('calc.key', event.code,
        event.value === undefined ? 1 : event.value);
      show(snapshot);
      if (snapshot && snapshot.quit) {
        try {
          if (typeof ui !== 'undefined' && typeof ui.close === 'function') ui.close();
          else sys.call('ui.close');
        } catch (e) {}
      }
      return;
    } catch (e) {}
  }
  const key = event && (event.key || event.code || event.user_data);
  const value = event && event.value !== undefined ? event.value : 1;
  const names = {
    '0': '0', '1': '1', '2': '2', '3': '3', '4': '4', '5': '5',
    '6': '6', '7': '7', '8': '8', '9': '9',
    'Period': 'decimal', 'NumpadDecimal': 'decimal', '.': 'decimal',
    'Equal': 'equals', 'Enter': 'equals', 'NumpadEnter': 'equals',
    'NumpadAdd': 'add', '+': 'add', 'Minus': 'subtract', '-': 'subtract',
    'NumpadSubtract': 'subtract', 'NumpadMultiply': 'multiply', '*': 'multiply',
    'NumpadDivide': 'divide', '/': 'divide', 'Backspace': 'backspace',
    'Delete': 'clear', 'Clear': 'clear', 'c': 'clear', 'C': 'clear',
    'F9': 'sign', '%': 'percent'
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

// The framework supplies complete key events when available.  Shortcuts keep
// the standard C application's keyboard bindings available to older hosts too.
try { sys.call('ui.keys', root, keyboardAction); } catch (e) {}
const shortcuts = {
  'Enter': 'equals', 'Backspace': 'backspace', 'F9': 'sign', 'Ctrl+5': 'percent'
};
for (const key in shortcuts) {
  try {
    sys.call('ui.shortcut', key, function () { apply(shortcuts[key]); });
  } catch (e) {}
}

for (const name of ['btn_clear', 'btn_sign', 'btn_percent', 'btn_backspace',
  'btn_divide', 'btn_multiply', 'btn_subtract', 'btn_equals', 'btn_add']) {
  try {
    sys.call('ui.a11y', sys.call('ui.find', name), {
      label: translate(name.replace('btn_', '')), role: 'button'
    });
  } catch (e) {}
}
