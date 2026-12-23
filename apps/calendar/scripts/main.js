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

sys.call('ui.on', 'on_day', function (event) {
  var date = dates[parseInt(event && event.user_data ? event.user_data : '-1', 10)];
  if (!date) return;
  selected = date;
  render();
});
sys.call('ui.on', 'on_prev', function () { showMonth(-1); });
sys.call('ui.on', 'on_next', function () { showMonth(1); });
sys.call('ui.on', 'on_today', function () {
  refreshToday();
  selected = { year: today.year, month: today.month, day: today.day };
  shown = { year: today.year, month: today.month };
  render();
});
ui.shortcut('Escape', function () { ui.close(); });

ui.a11y(ui.find('btn_home'), { label: ui.text(ui.find('btn_today')) });
render();
ui.focus(ui.find('btn_prev'));
sys.call('timer.after', 60000, tick);
