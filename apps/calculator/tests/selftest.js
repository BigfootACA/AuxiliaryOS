// SPDX-License-Identifier: LGPL-3.0-or-later

check(evalExpression('2+3*4') === 14, 'products come before sums');
check(evalExpression('-(1.5+0.5)*2') === -4, 'a sign takes a parenthesis');
check(formatNumber(1 / 0) === 'Error', 'infinity is an error');

for (const key of ['btn_ac', 'btn_7', 'btn_mul', 'btn_8', 'btn_eq']) {
  click(key);
  await turn();
}
check(lastResult === '56', 'the keys calculate');
