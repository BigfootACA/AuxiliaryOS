// SPDX-License-Identifier: LGPL-3.0-or-later

check(!load('/nonexistent'), 'a missing store is not opened');
check(store === null && entries().length === 0 && selectedKey === '', 'nothing is shown for it');
let refused = false;
try { sys.call('bcd.apply', '/nonexistent', 'timeout', {stamp: '', value: 1}); }
catch (error) { refused = true; }
check(refused, 'a change to a missing store is refused');
const twice = numberEntries([{key: 'a'}, {key: 'a'}, {key: 'b'}]);
check(twice.length === 3 && twice[0].row !== twice[1].row && twice[1].occurrence === 1 &&
  twice[2].occurrence === 0, 'every appearance has a row of its own');
