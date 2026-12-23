// SPDX-License-Identifier: LGPL-3.0-or-later
// Month grid, header and selection; the date rules are those of the C calendar.

var CELLS = 42;
var cells = [];
for (var i = 0; i < CELLS; i++) cells.push(ui.find('d' + i));
var title = ui.find('month_lbl');
var detail = ui.find('detail');

var today = sys.call('cal.today');
var selected = { year: today.year, month: today.month, day: today.day };
var shown = { year: today.year, month: today.month };
var dates = [];

function sameDate(a, b) {
  return a.year === b.year && a.month === b.month && a.day === b.day;
}

function step(month, delta) {
  var at = month.year * 12 + month.month - 1 + delta;
  return { year: Math.floor(at / 12), month: at % 12 + 1 };
}

function render() {
  var first = sys.call('cal.weekday', shown.year, shown.month, 1);
  var days = sys.call('cal.month_days', shown.year, shown.month);
  var before = step(shown, -1);
  var after = step(shown, 1);
  var beforeDays = before.year < 1 ? 31 : sys.call('cal.month_days', before.year, before.month);
  ui.text(title, sys.call('cal.title', shown.year, shown.month));
  for (var i = 0; i < CELLS; i++) {
    var day = i - first + 1;
    var inside = day >= 1 && day <= days;
    var date = { year: shown.year, month: shown.month, day: day };
    if (day < 1) date = { year: before.year, month: before.month, day: beforeDays + day };
    else if (day > days) date = { year: after.year, month: after.month, day: day - days };
    dates[i] = inside ? date : null;
    ui.text(cells[i], String(date.day));
    ui.enabled(cells[i], inside);
    ui.checked(cells[i], inside && sameDate(date, selected));
    ui.class(cells[i], inside && sameDate(date, today) ? 'day today' : 'day');
  }
  ui.text(detail, sys.call('cal.format', selected.year, selected.month, selected.day));
}

function showMonth(delta) {
  var next = step(shown, delta);
  if (next.year < 1 || next.year > 9999) return;
  shown = next;
  render();
}

/* The day rolls over: a selection that sat on today follows it. */
function refreshToday() {
  var now = sys.call('cal.today');
  if (sameDate(now, today)) return;
  var following = sameDate(selected, today);
  today = now;
  if (following) {
    selected = { year: now.year, month: now.month, day: now.day };
    shown = { year: now.year, month: now.month };
  }
  render();
}

function tick() {
  refreshToday();
  sys.call('timer.after', 60000, tick);
}

/* The keyboard goes through the view as in the C calendar, where the month is
 * one stop of the Tab order and the arrows move inside it. */
var stops = ['btn_home', 'btn_prev', 'btn_next', 'grid', 'btn_today'];
var actions = { btn_home: chooseToday, btn_today: chooseToday, btn_prev: choosePrevious, btn_next: chooseNext };
var focused = 'btn_prev';
/* The day cell the keyboard is on, kept while the focus is elsewhere. */
var cursor = -1;

function focusCell(index) {
  cursor = index;
  focused = 'grid';
  ui.focus(cells[index]);
}

/* False when the stop takes no focus, like an app bar action that a narrow
 * window folded into the overflow menu. */
function focusStop(name) {
  if (name !== 'grid') {
    try { ui.focus(ui.find(name)); } catch (e) { return false; }
    focused = name;
    return true;
  }
  var index = cursor;
  if (index < 0 || !dates[index]) {
    var first = -1;
    var chosen = -1;
    for (var i = 0; i < CELLS; i++) {
      if (!dates[i]) continue;
      if (first < 0) first = i;
      if (sameDate(dates[i], selected)) chosen = i;
    }
    index = chosen >= 0 ? chosen : first;
  }
  if (index >= 0) focusCell(index);
  return index >= 0;
}

/* Left and right go round the days of the month; up and down stop at its ends. */
function moveCell(delta, around) {
  var index = cursor + delta;
  if (around) {
    index = cursor;
    do {
      index = (index + delta + CELLS) % CELLS;
    } while (!dates[index] && index !== cursor);
  }
  if (index >= 0 && index < CELLS && dates[index]) focusCell(index);
}

function key(event) {
  if (!event.value || event.ctrl || event.alt || event.meta) return;
  var code = event.code;
  if (focused === 'grid') {
    if (code === 'ArrowLeft') moveCell(-1, true);
    else if (code === 'ArrowRight') moveCell(1, true);
    else if (code === 'ArrowUp') moveCell(-7, false);
    else if (code === 'ArrowDown') moveCell(7, false);
  }
  if (event.value !== 1) return;
  if (code === 'Tab') {
    var at = stops.indexOf(focused);
    for (var tried = 0; tried < stops.length; tried++) {
      at = (at + (event.shift ? stops.length - 1 : 1)) % stops.length;
      if (focusStop(stops[at])) break;
    }
  } else if (code === 'Enter' || code === 'Space') {
    /* The window gives the widgets Space as Enter. */
    if (focused === 'grid') chooseDay({ user_data: String(cursor) });
    else actions[focused]({ user_data: focused });
  } else if (focused === 'btn_prev') {
    if (code === 'ArrowRight') focusStop('btn_next');
    else if (code === 'ArrowLeft') focusStop('btn_home');
  } else if (focused === 'btn_next') {
    if (code === 'ArrowRight') focusStop('grid');
    else if (code === 'ArrowLeft') focusStop('btn_prev');
  }
}

/* A click or a touch moves the focus too: the keys go on from there. */
function chooseDay(event) {
  var index = parseInt(event && event.user_data ? event.user_data : '-1', 10);
  var date = dates[index];
  if (!date) return;
  focused = 'grid';
  cursor = index;
  selected = date;
  render();
}

function choosePrevious() {
  focused = 'btn_prev';
  showMonth(-1);
}

function chooseNext() {
  focused = 'btn_next';
  showMonth(1);
}

function chooseToday(event) {
  if (event && event.user_data) focused = event.user_data;
  refreshToday();
  selected = { year: today.year, month: today.month, day: today.day };
  shown = { year: today.year, month: today.month };
  render();
}

sys.call('ui.on', 'on_day', chooseDay);
sys.call('ui.on', 'on_prev', choosePrevious);
sys.call('ui.on', 'on_next', chooseNext);
sys.call('ui.on', 'on_today', chooseToday);
ui.keys(ui.find('root'), key, { capture: true });
ui.shortcut('Escape', function () { ui.close(); });

ui.a11y(ui.find('btn_home'), { label: ui.text(ui.find('btn_today')) });
render();
focusStop('btn_prev');
sys.call('timer.after', 60000, tick);
