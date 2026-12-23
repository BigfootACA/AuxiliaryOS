// SPDX-License-Identifier: LGPL-3.0-or-later

// The script has started the shell by now.
await turn(500);
check(sys.call('term.startup', []).running === true, 'the shell is started');
check(sys.call('term.start', true) === '', 'a second start keeps the session');

check(sys.call('term.back') === false, 'with nothing open Back is the host\'s');
click('act_find');
await turn();
check(sys.call('term.back') === true, 'Back closes Find');
check(sys.call('term.back') === false, 'Find stays closed');

check(sys.call('term.copy') === false, 'nothing is selected');
click('k_ctrlc');
await turn();
click('act_larger');
await turn();
check(sys.call('term.startup', []).running === true, 'the keys leave the session alone');
