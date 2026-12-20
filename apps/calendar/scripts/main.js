// SPDX-License-Identifier: LGPL-3.0-or-later
// Calendar — XML + JS + CSS system app

const monthLbl = sys.call('ui.find', 'month_label');
const selectedLbl = sys.call('ui.find', 'selected_label');
const todayLbl = sys.call('ui.find', 'today_label');
const weekRows = [];
for (let w = 0; w < 6; w++) weekRows.push(sys.call('ui.find', 'week_' + w));
const cells = [];
for (let i = 0; i < 42; i++) cells.push(sys.call('ui.find', 'c' + i));

const MONTHS = [
  'January', 'February', 'March', 'April', 'May', 'June',
  'July', 'August', 'September', 'October', 'November', 'December'
];
const DAYS = [
  'Sunday', 'Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday'
];

const now = new Date();
let viewYear = now.getFullYear();
let viewMonth = now.getMonth();
let selYear = viewYear;
let selMonth = viewMonth;
let selDay = now.getDate();
const cellDayMap = new Array(42);

try {
  const saved = sys.call('state.restore');
  if (saved && typeof saved === 'object') {
    if (typeof saved.viewYear === 'number') viewYear = saved.viewYear;
    if (typeof saved.viewMonth === 'number') viewMonth = saved.viewMonth;
    if (typeof saved.selYear === 'number') selYear = saved.selYear;
    if (typeof saved.selMonth === 'number') selMonth = saved.selMonth;
    if (typeof saved.selDay === 'number') selDay = saved.selDay;
  }
} catch (e) {}

function pad2(n) { return n < 10 ? '0' + n : '' + n; }
function daysInMonth(y, m) { return new Date(y, m + 1, 0).getDate(); }

function saveState() {
  try {
    sys.call('state.save', {
      viewYear: viewYear, viewMonth: viewMonth,
      selYear: selYear, selMonth: selMonth, selDay: selDay
    });
  } catch (e) {}
}

function render() {
  const today = new Date();
  const ty = today.getFullYear();
  const tm = today.getMonth();
  const td = today.getDate();

  sys.call('ui.text', monthLbl, MONTHS[viewMonth] + ' ' + viewYear);
  const firstDow = new Date(viewYear, viewMonth, 1).getDay();
  const totalDays = daysInMonth(viewYear, viewMonth);

  for (let i = 0; i < 42; i++) {
    const d = i - firstDow + 1;
    if (d < 1 || d > totalDays) {
      cellDayMap[i] = 0;
      sys.call('ui.text', cells[i], '');
      sys.call('ui.enabled', cells[i], false);
    } else {
      cellDayMap[i] = d;
      const isToday = (viewYear === ty && viewMonth === tm && d === td);
      const isSel = (viewYear === selYear && viewMonth === selMonth && d === selDay);
      let label = '' + d;
      if (isToday && isSel) label = '[' + d + ']';
      else if (isToday) label = '*' + d;
      else if (isSel) label = '(' + d + ')';
      sys.call('ui.text', cells[i], label);
      sys.call('ui.enabled', cells[i], true);
    }
  }
  const needRow5 = (firstDow + totalDays) > 35;
  sys.call('ui.visible', weekRows[5], needRow5);

  const selDate = new Date(selYear, selMonth, selDay);
  sys.call(
    'ui.text',
    selectedLbl,
    DAYS[selDate.getDay()] + ', ' + MONTHS[selMonth] + ' ' + selDay + ', ' + selYear
  );
  sys.call(
    'ui.text',
    todayLbl,
    'Today: ' + ty + '-' + pad2(tm + 1) + '-' + pad2(td)
  );
}

const subs = [];
subs.push(sys.call('ui.on', 'on_nav', function (ev) {
  const act = ev && ev.user_data ? ev.user_data : '';
  if (act === 'prev') {
    viewMonth -= 1;
    if (viewMonth < 0) { viewMonth = 11; viewYear -= 1; }
  } else if (act === 'next') {
    viewMonth += 1;
    if (viewMonth > 11) { viewMonth = 0; viewYear += 1; }
  } else if (act === 'today') {
    const t = new Date();
    viewYear = t.getFullYear();
    viewMonth = t.getMonth();
    selYear = viewYear;
    selMonth = viewMonth;
    selDay = t.getDate();
  }
  render();
  saveState();
}));

subs.push(sys.call('ui.on', 'on_cell', function (ev) {
  const idx = parseInt(ev && ev.user_data ? ev.user_data : '-1', 10);
  if (idx >= 0 && idx < 42 && cellDayMap[idx] > 0) {
    selYear = viewYear;
    selMonth = viewMonth;
    selDay = cellDayMap[idx];
    render();
    saveState();
  }
}));

render();
