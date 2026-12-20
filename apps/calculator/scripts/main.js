// SPDX-License-Identifier: LGPL-3.0-or-later
// Calculator — XML + JS + CSS system app

const exprLbl = sys.call('ui.find', 'expr');
const resultLbl = sys.call('ui.find', 'result');

let expr = '';
let lastResult = '0';
let justEvaluated = false;

function formatNumber(n) {
  if (!isFinite(n) || isNaN(n)) return 'Error';
  if (Math.abs(n) < 1e-12) return '0';
  const s = Number(n.toPrecision(12)).toString();
  return s;
}

// Recursive-descent arithmetic parser: +, -, *, /, %, unary -, parentheses
function evalExpression(input) {
  let i = 0;
  const s = input.replace(/\s+/g, '');
  if (!s.length) return 0;

  function peek() { return s[i] || ''; }
  function parseExpr() {
    let left = parseTerm();
    while (peek() === '+' || peek() === '-') {
      const op = s[i++];
      const right = parseTerm();
      left = op === '+' ? left + right : left - right;
    }
    return left;
  }
  function parseTerm() {
    let left = parseUnary();
    while (peek() === '*' || peek() === '/' || peek() === '%') {
      const op = s[i++];
      const right = parseUnary();
      if (op === '*') left *= right;
      else if (op === '/') {
        if (right === 0) throw new Error('div0');
        left /= right;
      } else {
        left = left * (right / 100);
      }
    }
    return left;
  }
  function parseUnary() {
    if (peek() === '-') { i++; return -parseUnary(); }
    if (peek() === '+') { i++; return parseUnary(); }
    return parsePrimary();
  }
  function parsePrimary() {
    if (peek() === '(') {
      i++;
      const v = parseExpr();
      if (peek() === ')') i++;
      return v;
    }
    const start = i;
    while ((peek() >= '0' && peek() <= '9') || peek() === '.') i++;
    if (i === start) throw new Error('syntax');
    const v = parseFloat(s.slice(start, i));
    if (isNaN(v)) throw new Error('nan');
    if (peek() === '%') { i++; return v / 100; }
    return v;
  }
  const value = parseExpr();
  if (i !== s.length) throw new Error('trailing');
  return value;
}

function prettyExpr(raw) {
  return raw.replace(/\*/g, ' x ').replace(/\//g, ' / ').replace(/\+/g, ' + ');
}

let saveTimer = null;

function saveStateNow() {
  saveTimer = null;
  try {
    sys.call('state.save', { expr: expr, result: lastResult });
  } catch (e) {}
}

function saveStateDeferred() {
  if (saveTimer) {
    try { sys.call('timer.cancel', saveTimer); } catch (e) {}
    saveTimer = null;
  }
  try {
    saveTimer = sys.call('timer.after', 400, saveStateNow);
  } catch (e) {
    saveStateNow();
  }
}

function refresh() {
  sys.call('ui.text', exprLbl, prettyExpr(expr));
  if (!expr) {
    sys.call('ui.text', resultLbl, lastResult);
    return;
  }
  try {
    const val = evalExpression(expr);
    sys.call('ui.text', resultLbl, formatNumber(val));
  } catch (e) {
    sys.call('ui.text', resultLbl, prettyExpr(expr));
  }
}

try {
  const saved = sys.call('state.restore');
  if (saved && typeof saved === 'object') {
    if (typeof saved.expr === 'string') expr = saved.expr;
    if (typeof saved.result === 'string') lastResult = saved.result;
  }
} catch (e) {}
refresh();

const subs = [];
subs.push(sys.call('ui.on', 'on_key', function (ev) {
  const k = (ev && ev.user_data) ? ev.user_data : '';
  if (k === 'AC') {
    expr = '';
    lastResult = '0';
    justEvaluated = false;
  } else if (k === 'BS') {
    if (justEvaluated) {
      expr = '';
      justEvaluated = false;
    } else if (expr.length > 0) {
      expr = expr.slice(0, -1);
    }
  } else if (k === 'PAREN') {
    let open = 0;
    for (let j = 0; j < expr.length; j++) {
      if (expr[j] === '(') open++;
      else if (expr[j] === ')') open--;
    }
    const last = expr.length ? expr[expr.length - 1] : '';
    if (open > 0 && ((last >= '0' && last <= '9') || last === ')')) {
      expr += ')';
    } else {
      if ((last >= '0' && last <= '9') || last === ')') expr += '*';
      expr += '(';
    }
    justEvaluated = false;
  } else if (k === '=') {
    if (!expr) return;
    try {
      const val = evalExpression(expr);
      const formatted = formatNumber(val);
      sys.call('ui.text', exprLbl, prettyExpr(expr) + ' =');
      lastResult = formatted;
      expr = formatted === 'Error' ? '' : formatted;
      sys.call('ui.text', resultLbl, formatted);
      justEvaluated = true;
      saveStateNow();
      return;
    } catch (e) {
      sys.call('ui.text', resultLbl, 'Error');
      sys.call('ui.snackbar', 'Invalid expression', 1500);
      return;
    }
  } else {
    const isOp = (k === '+' || k === '-' || k === '*' || k === '/' || k === '%');
    if (justEvaluated && !isOp) {
      expr = '';
    }
    justEvaluated = false;
    if (isOp && expr.length > 0) {
      const last = expr[expr.length - 1];
      if (last === '+' || last === '-' || last === '*' || last === '/') {
        expr = expr.slice(0, -1) + k;
      } else {
        expr += k;
      }
    } else {
      expr += k;
    }
  }
  refresh();
  saveStateDeferred();
}));
