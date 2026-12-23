// SPDX-License-Identifier: LGPL-3.0-or-later
// output: narrow

check(sameDate(selected, today) && shown.month === today.month, 'today is selected at first');
var next = step({ year: 2000, month: 12 }, 1);
check(next.year === 2001 && next.month === 1, 'the month after December is January');

click('btn_next');
await turn();
check(shown.month === step(today, 1).month, 'the next month is shown');
click('btn_today');
await turn();
check(shown.month === today.month && sameDate(selected, today), 'Today goes back');

var other = dates.findIndex(date => date && !sameDate(date, today));
click('d' + other);
await turn();
check(sameDate(selected, dates[other]), 'a clicked day is selected');

focusStop('btn_prev');
check(!focusStop('btn_home') && focused === 'btn_prev', 'the folded action takes no focus');
key({ value: 1, code: 'Tab', shift: true });
check(focused === 'btn_today', 'Shift+Tab passes over it');
key({ value: 1, code: 'Tab' });
check(focused === 'btn_prev', 'Tab passes over it');
key({ value: 1, code: 'ArrowLeft' });
check(focused === 'btn_prev', 'an arrow stays where it cannot go');
