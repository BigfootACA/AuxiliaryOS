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

let saveTimer = null;
let renderedYear = -1;
let renderedMonth = -1;
let lastSelCell = -1;
let todayY = 0;
let todayM = 0;
let todayD = 0;

function saveStateNow() {
  saveTimer = null;
  try {
    sys.call('state.save', {
      viewYear: viewYear, viewMonth: viewMonth,
      selYear: selYear, selMonth: selMonth, selDay: selDay
    });
  } catch (e) {}
}

function saveStateDeferred() {
  if (saveTimer) {
    try { sys.call('timer.cancel', saveTimer); } catch (e) {}
    saveTimer = null;
  }
  try {
    saveTimer = sys.call('timer.after', 400, saveStateNow);
  } catch (e) {
    saveStateNow();
  }
}

function formatCellLabel(d) {
  const isToday = (viewYear === todayY && viewMonth === todayM && d === todayD);
  const isSel = (viewYear === selYear && viewMonth === selMonth && d === selDay);
  if (isToday && isSel) return '[' + d + ']';
  if (isToday) return '*' + d;
  if (isSel) return '(' + d + ')';
  return '' + d;
}

function updateSelectedLabel() {
  const selDate = new Date(selYear, selMonth, selDay);
  sys.call(
    'ui.text',
    selectedLbl,
    DAYS[selDate.getDay()] + ', ' + MONTHS[selMonth] + ' ' + selDay + ', ' + selYear
  );
}

function render() {
  const today = new Date();
  todayY = today.getFullYear();
  todayM = today.getMonth();
  todayD = today.getDate();

  sys.call('ui.text', monthLbl, MONTHS[viewMonth] + ' ' + viewYear);
  const firstDow = new Date(viewYear, viewMonth, 1).getDay();
  const totalDays = daysInMonth(viewYear, viewMonth);
  lastSelCell = -1;

  for (let i = 0; i < 42; i++) {
    const d = i - firstDow + 1;
    if (d < 1 || d > totalDays) {
      cellDayMap[i] = 0;
      sys.call('ui.text', cells[i], '');
      sys.call('ui.enabled', cells[i], false);
    } else {
      cellDayMap[i] = d;
      if (viewYear === selYear && viewMonth === selMonth && d === selDay)
        lastSelCell = i;
      sys.call('ui.text', cells[i], formatCellLabel(d));
      sys.call('ui.enabled', cells[i], true);
    }
  }
  renderedYear = viewYear;
  renderedMonth = viewMonth;
  const needRow5 = (firstDow + totalDays) > 35;
  sys.call('ui.visible', weekRows[5], needRow5);

  updateSelectedLabel();
  sys.call(
    'ui.text',
    todayLbl,
    'Today: ' + todayY + '-' + pad2(todayM + 1) + '-' + pad2(todayD)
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
  saveStateDeferred();
}));

subs.push(sys.call('ui.on', 'on_cell', function (ev) {
  const idx = parseInt(ev && ev.user_data ? ev.user_data : '-1', 10);
  if (idx >= 0 && idx < 42 && cellDayMap[idx] > 0) {
    const prevIdx = lastSelCell;
    selYear = viewYear;
    selMonth = viewMonth;
    selDay = cellDayMap[idx];
    if (renderedYear === viewYear && renderedMonth === viewMonth) {
      if (prevIdx >= 0 && prevIdx < 42 && prevIdx !== idx && cellDayMap[prevIdx] > 0)
        sys.call('ui.text', cells[prevIdx], formatCellLabel(cellDayMap[prevIdx]));
      sys.call('ui.text', cells[idx], formatCellLabel(cellDayMap[idx]));
      lastSelCell = idx;
      updateSelectedLabel();
    } else {
      render();
    }
    saveStateDeferred();
  }
}));

render();
