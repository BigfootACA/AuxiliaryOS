// SPDX-License-Identifier: LGPL-3.0-or-later
// Without pkgd and confd: the history stays empty.

check(bytes('a\u00e9\u20ac\ud83d\ude00') === 10, 'the count is of UTF-8 bytes');
check(keyOf('x') === keyOf('x') && keyOf('x') !== keyOf('y'), 'a text keeps its key');
check(items.length === 0 && selected === null, 'there is nothing to select');
check(!ui.enabled(ui.find('btn_use')) && !ui.enabled(ui.find('btn_clear')), 'the actions are off');
click('btn_use');
await turn();
check(ui.text(statusLabel) === tr('Select a clipboard item'), 'an action without a row says so');

items = ['a', 'b', 'a'];
check(new Set([0, 1, 2].map(rowKey)).size === 3, 'no two rows share a key');
items = [];
