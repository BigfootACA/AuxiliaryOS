// SPDX-License-Identifier: LGPL-3.0-or-later

check(!load('/nonexistent'), 'a missing store is not opened');
check(store === null && entries().length === 0 && selectedKey === '', 'nothing is shown for it');
let refused = false;
try { sys.call('bcd.apply', '/nonexistent', 'timeout', {stamp: '', value: 1}); }
catch (error) { refused = true; }
check(refused, 'a change to a missing store is refused');
const twice = uniqueEntries([{key: 'a'}, {key: 'b'}, {key: 'a'}]);
check(twice.length === 2 && twice[0].key === 'a' && twice[1].key === 'b', 'row keys are unique');
