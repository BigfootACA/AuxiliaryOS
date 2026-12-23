// SPDX-License-Identifier: LGPL-3.0-or-later

check(sys.call('logv.open', ['--no-such-option']).bad === true, 'an unknown option is refused');
check(sys.call('logv.open', ['one', 'two']).bad === true, 'one file only');
check(sys.call('logv.open', ['-h']).help === true, '-h asks for the usage');
check(sys.call('logv.open', ['--once']).once === true, '--once is not a file name');
check(sys.call('logv.open', ['-d', '4000000']).other_display === true, 'another display is told');
check(sys.call('logv.open', []).other_display === false, 'without -d it is this one');
check(sys.call('logv.open', ['--display=0']).other_display === false, 'the test\'s own display is fine');
check(sys.call('logv.open', ['-d', 'first']).bad === true, 'a display is a number');
check(sys.call('logv.open', ['-d']).bad === true, '-d needs its value');

const summary = ui.find('summary_lbl');
sys.call('logv.open', ['--', '/proc/version']);
await turn();
check(ui.text(summary).indexOf('1') === 0, 'the file has its one line');
sys.call('logv.query', 'no line has these words');
await turn();
check(ui.text(summary).indexOf('0') === 0, 'the words filter the lines');
check(sys.call('logv.open', []).query === 'no line has these words', 'a rebuilt view gets them back');
sys.call('logv.query', '');
click('chip_errors');
await turn();
check(ui.text(summary).indexOf('0') === 0, 'a plain line is no error');
click('chip_all');
await turn();
check(ui.text(summary).indexOf('1') === 0, 'all lines again');

let refused = false;
try { sys.call('logv.follow'); }
catch (e) { refused = true; }
check(refused, 'only the system log is followed');
