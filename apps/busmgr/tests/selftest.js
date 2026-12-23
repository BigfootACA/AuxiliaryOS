// SPDX-License-Identifier: LGPL-3.0-or-later
// Without services: paths, keys, messages and the states of the page.

check(format('%s/%s of %zu', 'a', 'b', 3) === 'a/b of 3', 'the conversions are replaced in order');
check(message({ format: '', text: '$& raw' }) === '$& raw', 'a plain result is kept as it is');
check(message({ format: 'Method returned status %d', text: '', number: 7 }).indexOf('7') >= 0,
  'a status is put into its message');
check(parentPath('/a/b') === '/a' && parentPath('/a') === '/' && parentPath('/') === '/',
  'the parent of a path');
const keys = uniqueKeys([rowText({ type: 'header', path: '/a', name: '', kind: 0 }),
  rowText({ type: 'folder', path: '/a', name: '', kind: 0 }), 'same', 'same']);
check(keys[0] !== keys[1], 'a header and a folder have own keys');
check(keys[2] !== keys[3], 'a taken key counts up');

check(currentDir === '/', 'the tree starts at the root');
check(!goBack(), 'back leaves at the root');
enterDir('/bus/a');
check(goBack() && currentDir === '/bus', 'back goes up a folder');
check(goBack() && currentDir === '/' && !goBack(), 'and leaves at the root again');

click('tab_events');
await turn();
check(activeTab === 'events' && ui.checked(find('tab_events')) && !ui.checked(find('tab_properties')),
  'the chip of the tab is checked');

openCall('/nowhere', 'Method');
await turn();
check(call.type === 'json' && ui.checked(find('arg_json')), 'a call starts with JSON');
click('arg_none');
await turn();
check(call.type === 'none' && !ui.visible(callInput), 'no argument has no input');
click('btn_call_close');
await turn();
