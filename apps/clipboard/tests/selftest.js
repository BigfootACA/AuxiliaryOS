// SPDX-License-Identifier: LGPL-3.0-or-later
// Without pkgd and confd: the history stays empty.

check(items.length === 0 && selected === null, 'there is nothing to select');
check(!ui.enabled(ui.find('btn_use')) && !ui.enabled(ui.find('btn_clear')), 'the actions are off');
click('btn_use');
await turn();
check(ui.text(statusLabel) === tr('Select a clipboard item'), 'an action without a row says so');
function refuses(name, id, text) {
  try {
    if (text === undefined) sys.call(name, id);
    else sys.call(name, id, text);
  } catch (e) { return true; }
  return false;
}
check(sys.call('clip.items').length === 0, 'the history itself is empty');
check(refuses('clip.text', 999) && refuses('clip.put', 999, 'x') && refuses('clip.remove', 999),
  'an id that names nothing reads, writes and removes nothing');

/* Two rows that read alike, as texts that are not UTF-8 can. */
items = [{ id: 7, text: 'same', utf8: true, size: 4 }, { id: 8, text: 'same', utf8: false, size: 4 }];
check(rowKey(0) === 7 && rowKey(1) === 8, 'each row has its own key');
choose({ key: 8 });
check(selected === 8, 'the second of them is selected');
items.reverse();
check(rowKey(0) === 8 && textOf(selected) === 'same' && rowOf(selected) === 0,
  'the id follows its entry');
click('btn_edit');
await turn();
check(ui.text(statusLabel) === tr('An item that is not UTF-8 text cannot be edited'),
  'an entry that is not UTF-8 is not edited');

var calls = [];
var call = sys.call;
sys.call = function (name, argument) {
  if (name === 'clipboard.set' || name === 'clip.remove') calls.push(name + ' ' + argument);
  else return call.apply(sys, arguments);
};
/* The history does not have the row the script shows: its id is out of date. */
click('btn_use');
await turn();
check(calls.length === 0, 'an entry that is gone is not used');

/* The history has no entries without confd: answer for the row instead. */
var record = sys.call;
sys.call = function (name, argument) {
  if (name === 'clip.text') return textOf(argument);
  return record.apply(sys, arguments);
};
click('btn_use');
await turn();
click('btn_delete');
await turn();
sys.call = call;
check(calls.join() === 'clipboard.set same,clip.remove 8', 'the actions take the selected entry');
