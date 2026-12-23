// SPDX-License-Identifier: LGPL-3.0-or-later
// Without pkgd and confd: the history stays empty.

check(bytes('a\u00e9\u20ac\ud83d\ude00') === 10, 'the count is of UTF-8 bytes');
check(items.length === 0 && selected === null, 'there is nothing to select');
check(!ui.enabled(ui.find('btn_use')) && !ui.enabled(ui.find('btn_clear')), 'the actions are off');
click('btn_use');
await turn();
check(ui.text(statusLabel) === tr('Select a clipboard item'), 'an action without a row says so');
var refused = false;
try { sys.call('clip.remove', 999); } catch (e) { refused = true; }
check(refused, 'an id that names nothing removes nothing');

/* Two rows that read alike, as texts that are not UTF-8 can. */
items = [{ id: 7, text: 'same' }, { id: 8, text: 'same' }];
check(rowKey(0) === 7 && rowKey(1) === 8, 'each row has its own key');
choose({ key: 8 });
check(selected === 8, 'the second of them is selected');
items.reverse();
check(rowKey(0) === 8 && textOf(selected) === 'same' && rowOf(selected) === 0,
  'the id follows its entry');

var calls = [];
var call = sys.call;
sys.call = function (name, argument) {
  if (name === 'clipboard.set' || name === 'clip.remove') calls.push(name + ' ' + argument);
  else return call.apply(sys, arguments);
};
click('btn_use');
await turn();
click('btn_delete');
await turn();
sys.call = call;
check(calls.join() === 'clipboard.set same,clip.remove 8', 'the actions take the selected entry');
