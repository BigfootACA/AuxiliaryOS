// SPDX-License-Identifier: LGPL-3.0-or-later
// Gregorian rules and localized date formatting come from user/calendar/model.c.

const root = sys.call('ui.find', 'root');
const monthLbl = sys.call('ui.find', 'month_label');
const selectedLbl = sys.call('ui.find', 'selected_label');
const todayLbl = sys.call('ui.find', 'today_label');
const weekRows = [];
const cells = [];
for (let w = 0; w < 6; w++) weekRows.push(sys.call('ui.find', 'week_' + w));
for (let i = 0; i < 42; i++) cells.push(sys.call('ui.find', 'c' + i));

function translate(message) {
  try {
    if (typeof tr === 'function') return tr(message);
  } catch (e) {}
  try { return sys.call('tr', message); } catch (e) { return message; }
}

const MONTHS = ['January', 'February', 'March', 'April', 'May', 'June',
  'July', 'August', 'September', 'October', 'November', 'December'];
const DAYS = ['Sunday', 'Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday'];
const SHORT_DAYS = ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'];
for (let i = 0; i < 7; i++)
  try { sys.call('ui.text', sys.call('ui.find', 'dow' + i), translate(SHORT_DAYS[i])); } catch (e) {}

const today = sys.call('cal.today');
let viewYear = Number(today.year);
let viewMonth = Number(today.month);
let selYear = viewYear;
let selMonth = viewMonth;
let selDay = Number(today.day);
const cellDayMap = new Array(42);

try {
  const saved = sys.call('state.restore');
  if (saved && typeof saved === 'object') {
    if (Number.isInteger(saved.viewYear) && saved.viewYear >= 1) viewYear = saved.viewYear;
    if (Number.isInteger(saved.viewMonth) && saved.viewMonth >= 1 && saved.viewMonth <= 12)
      viewMonth = saved.viewMonth;
    if (Number.isInteger(saved.selYear) && saved.selYear >= 1) selYear = saved.selYear;
    if (Number.isInteger(saved.selMonth) && saved.selMonth >= 1 && saved.selMonth <= 12)
      selMonth = saved.selMonth;
    if (Number.isInteger(saved.selDay) && saved.selDay >= 1) selDay = saved.selDay;
  }
} catch (e) {}

function monthDays(year, month) {
  return Number(sys.call('cal.month_days', year, month));
}
function weekday(year, month, day) {
  return Number(sys.call('cal.weekday', year, month, day));
}
function validDate(year, month, day) {
  try { return !!sys.call('cal.valid', year, month, day); } catch (e) { return false; }
}
function pad2(value) { return value < 10 ? '0' + value : '' + value; }
function saveState() {
  try {
    sys.call('state.save', {
      viewYear: viewYear, viewMonth: viewMonth,
      selYear: selYear, selMonth: selMonth, selDay: selDay
    });
  } catch (e) {}
}
function selectedText() {
  try { return sys.call('cal.format', selYear, selMonth, selDay); }
  catch (e) { return translate('Invalid date'); }
}
function todayText(date) {
  return translate('Today') + ': ' + date.year + '-' + pad2(date.month) + '-' + pad2(date.day);
}
function cellLabel(day, date) {
  const isToday = date.year === Number(today.year) && date.month === Number(today.month) && day === Number(today.day);
  const isSelected = viewYear === selYear && viewMonth === selMonth && day === selDay;
  if (isToday && isSelected) return '[' + day + ']';
  if (isToday) return '*' + day;
  if (isSelected) return '(' + day + ')';
  return '' + day;
}

let selectedCell = -1;
function render() {
  const current = sys.call('cal.today');
  today.year = Number(current.year);
  today.month = Number(current.month);
  today.day = Number(current.day);
  if (!validDate(selYear, selMonth, selDay)) {
    selYear = today.year; selMonth = today.month; selDay = today.day;
  }
  const first = weekday(viewYear, viewMonth, 1);
  const total = monthDays(viewYear, viewMonth);
  selectedCell = -1;
  sys.call('ui.text', monthLbl, translate(MONTHS[viewMonth - 1]) + ' ' + viewYear);
  for (let i = 0; i < 42; i++) {
    const day = i - first + 1;
    if (day < 1 || day > total) {
      cellDayMap[i] = 0;
      sys.call('ui.text', cells[i], '');
      sys.call('ui.enabled', cells[i], false);
    } else {
      cellDayMap[i] = day;
      if (viewYear === selYear && viewMonth === selMonth && day === selDay) selectedCell = i;
      sys.call('ui.text', cells[i], cellLabel(day, today));
      sys.call('ui.enabled', cells[i], true);
    }
  }
  sys.call('ui.visible', weekRows[5], first + total > 35);
  sys.call('ui.text', selectedLbl, selectedText());
  sys.call('ui.text', todayLbl, todayText(today));
  saveState();
}

function navigate(action) {
  if (action === 'prev') {
    viewMonth--;
    if (viewMonth < 1) { viewMonth = 12; viewYear--; }
  } else if (action === 'next') {
    viewMonth++;
    if (viewMonth > 12) { viewMonth = 1; viewYear++; }
  } else if (action === 'today') {
    const current = sys.call('cal.today');
    viewYear = Number(current.year); viewMonth = Number(current.month);
    selYear = viewYear; selMonth = viewMonth; selDay = Number(current.day);
  }
  render();
}
function selectCell(index) {
  if (!Number.isInteger(index) || index < 0 || index >= 42 || !cellDayMap[index]) return;
  selYear = viewYear; selMonth = viewMonth; selDay = cellDayMap[index];
  render();
}
sys.call('ui.on', 'on_nav', function (event) {
  navigate(event && event.user_data);
});
sys.call('ui.on', 'on_cell', function (event) {
  const index = Number(event && event.user_data);
  selectCell(index);
});

try {
  sys.call('ui.keys', root, function (event) {
    const key = event && (event.key || event.code);
    if (key === 'ArrowLeft' || key === 'Left') navigate('prev');
    else if (key === 'ArrowRight' || key === 'Right') navigate('next');
    else if (key === 'Home' || key === 't' || key === 'T') navigate('today');
  });
} catch (e) {}
try {
  if (typeof app !== 'undefined' && typeof app.on === 'function')
    app.on('visible', render);
} catch (e) {}

render();
