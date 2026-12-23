// SPDX-License-Identifier: LGPL-3.0-or-later

// The C program's default and range of -i, in milliseconds.
const INTERVAL_DEFAULT = 1000;
const INTERVAL_MIN = 100;
const INTERVAL_MAX = 60000;
// The C table's text sizes, 9 to 22 px, in the steps a pinch moves between.
const FONT_STEPS = [9, 11, 13, 16, 19, 22];
const FONT_DEFAULT = 13;
// Below this table width, in dp, the narrow columns without State are used.
const WIDE_TABLE = 520;
// The strips of the cards that fold away, and the scroll that folds them.
const CARD_EXTRA = 22;
const COLLAPSE_SCROLL = 20;
// The model's sort orders, and the column title of each.
const sortTitles = ['CPU', 'Memory', 'PID', 'Name'];
const sortButtons = sortTitles.map((title, sort) => ui.find('sort' + sort));
const cpuValue = ui.find('cpu_value');
const memoryValue = ui.find('memory_value');
const memoryBar = ui.find('memory_bar');
const memoryDetail = ui.find('memory_detail');
const loadValue = ui.find('load_value');
const uptimeLbl = ui.find('uptime_lbl');
const processValue = ui.find('process_value');
const processDetail = ui.find('process_detail');
const filter = ui.find('filter');
const pauseBtn = ui.find('pause_btn');
const resumeBtn = ui.find('resume_btn');
const noticeRow = ui.find('notice_row');
const noticeLbl = ui.find('notice_lbl');
const details = ui.find('details');
const detailsLbl = ui.find('details_lbl');
let state = sys.call('sysmon.read');
let visible = true;
let timer = null;
let dialog = null;
let failure = '';

// -i/--interval and -p/--paused. Whoever may launch the package chooses the
// arguments: anything else, or a number out of range, leaves the defaults.
function options(args) {
  const chosen = { interval: INTERVAL_DEFAULT, paused: false };
  if (!Array.isArray(args)) return null;
  for (let at = 0; at < args.length; at++) {
    const arg = args[at];
    if (typeof arg !== 'string') return null;
    if (arg === '-p' || arg === '--paused') {
      chosen.paused = true;
      continue;
    }
    const match = /^(?:-i|--interval(?:=|$))(.*)$/.exec(arg);
    if (!match) return null;
    const text = match[1] !== '' || arg === '--interval=' ? match[1] : args[++at];
    if (typeof text !== 'string' || !/^[0-9]{1,5}$/.test(text)) return null;
    chosen.interval = Number(text);
    if (chosen.interval < INTERVAL_MIN || chosen.interval > INTERVAL_MAX) return null;
  }
  return chosen;
}
const parsed = options(app.args());
const launch = parsed || options([]);

// The C view's units: KB below one MB, then one truncated decimal.
function sizeText(kib) {
  if (kib < 1024) return kib + ' KB';
  const units = ['MB', 'GB', 'TB'];
  let tenths = Math.floor(kib * 10 / 1024);
  let unit = 0;
  while (tenths >= 10240 && unit + 1 < units.length) {
    tenths = Math.floor(tenths / 1024);
    unit++;
  }
  return Math.floor(tenths / 10) + '.' + tenths % 10 + ' ' + units[unit];
}
function percentText(basis) {
  return Math.floor(basis / 100) + '.' + Math.floor(basis % 100 / 10) + '%';
}
function two(value) { return String(value).padStart(2, '0'); }
function loadText(milli) {
  return Math.floor(milli / 1000) + '.' + two(Math.floor(milli % 1000 / 10));
}
function showSummary() {
  const total = state.mem_total_kib;
  const used = Math.max(0, total - state.mem_avail_kib);
  const percent = total ? Math.floor(used * 100 / total) : 0;
  const seconds = state.uptime_s;
  ui.text(cpuValue, percentText(state.cpu_basis_points));
  ui.text(memoryValue, sizeText(used));
  ui.value(memoryBar, percent);
  ui.text(memoryDetail, tr('of') + ' ' + sizeText(total) + ', ' + percent + '%');
  ui.text(loadValue, state.load_valid ?
    loadText(state.load_1) + '  ' + loadText(state.load_5) + '  ' + loadText(state.load_15) : '--');
  ui.text(uptimeLbl, tr('Up') + ' ' + Math.floor(seconds / 86400) + 'd ' +
    two(Math.floor(seconds / 3600) % 24) + ':' + two(Math.floor(seconds / 60) % 60) + ':' +
    two(seconds % 60));
  ui.text(processValue, String(state.process_count));
  ui.text(processDetail, state.runnable + ' ' + tr('runnable') + ', ' + state.cpu_count + ' CPU');
}
// A row's key names its process, so that a click names it and not a place.
function processKey(process) { return process.pid + ':' + process.start; }
function rowKey(index) {
  return index >= state.rows ? 'none' : processKey(sys.call('sysmon.row', index));
}
// The process the user chose. The model moves on to a neighbour when it goes,
// which must not be signalled or shown as chosen.
let chosen = '';
function hasChosen() { return state.selected >= 0 && processKey(state) === chosen; }
let fontSize = FONT_DEFAULT;
let pinchFrom = FONT_DEFAULT;
let wide = true;
let collapsed = false;
function columns() {
  const widths = wide ? [80, 104, 112, 80] : [52, 74, 86, 0];
  return [
    { grow: 1 },
    { width: widths[0], align: 'right' },
    { width: widths[1], align: 'right' },
    { width: widths[2], align: 'right' },
    { width: widths[3] || 80, hidden: !wide },
  ];
}
function rowHeight() { return Math.round(fontSize * 1.3) + 12; }
// A row is used again for another process: every cell is set each time.
function bindRow(row, index) {
  const none = index >= state.rows;
  const process = none ? null : sys.call('sysmon.row', index);
  ui.text(row.find('name'), none ? (state.valid ? tr('No processes') : '...') : process.name);
  ui.text(row.find('pid'), none ? '' : String(process.pid));
  ui.text(row.find('cpu'), none ? '' : percentText(process.cpu_basis_points));
  ui.text(row.find('memory'), none ? '' : sizeText(process.rss_kib));
  ui.text(row.find('state'), none ? '' : process.state);
  return { selected: !none && processKey(process) === chosen, enabled: !none };
}
function collapse(fold) {
  if (fold === collapsed) return;
  collapsed = fold;
  ['cpu_chart', 'memory_bar', 'memory_detail', 'uptime_lbl', 'process_detail'].forEach(
    name => ui.visible(ui.find(name), !fold));
}
const list = ui.vlist(ui.find('rows'), {
  count: Math.max(1, state.rows),
  rowHeight: rowHeight(),
  template: 'process',
  header: 'header',
  columns: columns(),
  key: rowKey,
  bind: bindRow,
  select: function (event) {
    if (!event.key || event.key === 'none') return;
    const parts = event.key.split(':');
    chosen = event.key;
    sys.call('sysmon.select', Number(parts[0]), Number(parts[1]));
    render();
  },
  resize: function (view) {
    const now = view.width - 24 >= WIDE_TABLE;
    if (now === wide) return;
    wide = now;
    list.setColumns(columns());
  },
  // A table that would fit once the cards fold is left alone, or the fold
  // would scroll it back to the top and unfold them again.
  scroll: function (view) {
    const range = Math.max(1, state.rows) * rowHeight() - view.height;
    if (!collapsed && view.top > COLLAPSE_SCROLL && range > CARD_EXTRA + COLLAPSE_SCROLL) {
      collapse(true);
    } else if (view.top <= 0) {
      collapse(false);
    }
  },
});
list.setFontSize(fontSize);
function setFont(size) {
  const step = FONT_STEPS.reduce((best, next) =>
    Math.abs(next - size) < Math.abs(best - size) ? next : best);
  if (step === fontSize) return;
  fontSize = step;
  list.setRowHeight(rowHeight());
  list.setFontSize(fontSize);
}
// The signal question is the model's state; the dialog follows it.
function syncDialog() {
  if (!state.confirmation) {
    if (dialog) dialog.close();
    dialog = null;
    return;
  }
  if (dialog) return;
  const force = state.confirmation === 2;
  const action = tr(force ? 'Kill' : 'Terminate');
  dialog = ui.dialog({
    title: action,
    text: state.confirm_name + ' (' + state.confirm_pid + ')',
    actions: [
      { id: 'cancel', label: tr('Cancel'), kind: 'cancel' },
      { id: 'accept', label: action, kind: force ? 'danger' : 'filled' },
    ],
  }, function (result) {
    dialog = null;
    if (result.id === 'accept') {
      failure = sys.call('sysmon.confirm');
      sys.call('sysmon.sample', true);
    } else {
      sys.call('sysmon.cancel');
    }
    render();
  });
}
function render() {
  state = sys.call('sysmon.read');
  showSummary();
  sortButtons.forEach((button, sort) => ui.text(button, tr(sortTitles[sort]) +
    (sort !== state.sort ? '' : state.ascending ? ' \uf077' : ' \uf078')));
  ui.visible(pauseBtn, !state.paused);
  ui.visible(resumeBtn, !!state.paused);
  list.setCount(Math.max(1, state.rows));
  list.refresh();
  // Terminate and Kill are on the details bar: without the chosen process, gone.
  const found = hasChosen();
  ui.visible(details, found);
  if (found) {
    ui.text(detailsLbl, state.name + ' (' + state.pid + ')' +
      (state.command ? '  ' + state.command : ''));
  }
  const error = failure || state.error;
  ui.visible(noticeRow, !!error);
  // The model's messages are msgids; a translated one is left as it is.
  ui.text(noticeLbl, error ? tr(error) : '');
  syncDialog();
}
function stop() {
  if (timer !== null) sys.call('timer.cancel', timer);
  timer = null;
}
// One sample an interval, none while paused or out of sight.
function schedule() {
  stop();
  if (!visible || state.paused) return;
  timer = sys.call('timer.after', launch.interval, function () {
    // One already queued runs after the cancel.
    if (!visible || state.paused) return;
    timer = null;
    sys.call('sysmon.sample', false);
    render();
    schedule();
  });
}
function update(explicit) {
  sys.call('sysmon.sample', explicit);
  render();
  schedule();
}
function move(rows) {
  sys.call('sysmon.move', rows);
  state = sys.call('sysmon.read');
  if (state.selected >= 0) chosen = processKey(state);
  render();
  if (state.selected >= 0) list.scrollTo(state.selected, true);
}
// The process of the details bar, which the user sees named.
function signal(force) {
  if (dialog || !hasChosen()) return;
  failure = '';
  sys.call('sysmon.signal', force, state.pid, state.start);
  render();
  // A refusal stays until the next action, not only until the next sample.
  if (state.error) failure = state.error;
}

ui.on('on_refresh', () => update(true));
ui.on('on_pause', function () {
  sys.call('sysmon.pause');
  render();
  schedule();
});
ui.on('on_filter', function () {
  sys.call('sysmon.filter', String(ui.text(filter)));
  render();
});
ui.on('on_sort', function (event) {
  sys.call('sysmon.sort', Number(event.target.substring(4)));
  render();
});
ui.on('on_term', () => signal(false));
ui.on('on_kill', () => signal(true));
ui.on('on_dismiss', function () {
  failure = '';
  sys.call('sysmon.dismiss');
  render();
});
// Typing goes to the filter; arrows and Delete belong to the window.
ui.keys(ui.find('root'), function (event) {
  if (event.value === 0) return;
  if (event.code === 'ArrowUp') move(-1);
  else if (event.code === 'ArrowDown') move(1);
  else if (event.code === 'PageUp') move(-(list.metrics().rows || 1));
  else if (event.code === 'PageDown') move(list.metrics().rows || 1);
  else if (event.code === 'F5') update(true);
  else if (event.code === 'Delete') signal(event.shift);
  else if (event.code === 'Escape') {
    ui.text(filter, '');
    sys.call('sysmon.filter', '');
    render();
  }
});
ui.on('root', 'pinch', function (event) {
  if (event.phase === 'begin') pinchFrom = fontSize;
  else if (event.phase === 'update') setFont(pinchFrom * event.scale);
});
app.on('visible', function () {
  visible = true;
  update(false);
});
app.on('hidden', function () {
  visible = false;
  stop();
});

ui.a11y(pauseBtn, { label: tr('Pause'), role: 'button' });
ui.a11y(resumeBtn, { label: tr('Resume'), role: 'button' });
ui.a11y(ui.find('refresh_btn'), { label: tr('Refresh'), role: 'button' });
ui.a11y(ui.find('dismiss_btn'), { label: tr('Close'), role: 'button' });
ui.focus(filter);
if (!parsed) failure = tr('Invalid launch arguments');
if (launch.paused) sys.call('sysmon.pause');
render();
schedule();
