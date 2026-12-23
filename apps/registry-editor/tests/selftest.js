// SPDX-License-Identifier: LGPL-3.0-or-later

requestHive('/nonexistent');
check(curHive === '' && listing === null, 'a missing hive is not opened');
let refused = false;
try { sys.call('reg.apply', '/nonexistent', 'mkdir', {key: '\\X', stamp: ''}); }
catch (error) { refused = true; }
check(refused, 'a change to a missing hive is refused');
check(rowId('a') === rowId('a') && rowId('a') !== rowId('b'), 'a row key names one row');
