// SPDX-License-Identifier: LGPL-3.0-or-later
// System Monitor — XML + JS + CSS + libaux-system-monitor.so (in-place row recycling)

const memLbl = sys.call('ui.find', 'mem_lbl');
const memBar = sys.call('ui.find', 'mem_bar');
const metaLbl = sys.call('ui.find', 'meta_lbl');
const filterInput = sys.call('ui.find', 'filter_input');
const sortBtn = sys.call('ui.find', 'btn_sort');
const procList = sys.call('ui.find', 'proc_list');

let selectedPid = -1;
let selectedName = '';
let sortByMem = true;
let timerHandle = null;
const rows = [];

function fmtKiB(kib) {
  if (kib >= 1048576) return (kib / 1048576).toFixed(2) + ' GiB';
  if (kib >= 1024) return (kib / 1024).toFixed(1) + ' MiB';
  return kib + ' KiB';
}

function refresh() {
  let snap;
  try {
    snap = sys.call('sysmon.snapshot');
  } catch (e) {
    sys.call('ui.text', memLbl, 'Failed to read /proc');
    return;
  }
  const total = snap.mem_total_kib || 0;
  const avail = snap.mem_avail_kib || 0;
  const used = total > avail ? (total - avail) : 0;
  const pct = total > 0 ? Math.round((used * 100) / total) : 0;
  sys.call(
    'ui.text',
    memLbl,
    'Memory: ' + fmtKiB(used) + ' / ' + fmtKiB(total) + ' (' + pct + '%)'
  );
  sys.call('ui.value', memBar, pct);
  const allProcs = snap.procs || [];
  const q = (sys.call('ui.text', filterInput) || '').toLowerCase();
  const procs = allProcs.filter(function (p) {
    if (!q) return true;
    return ('' + p.pid).indexOf(q) >= 0 ||
      (p.name || '').toLowerCase().indexOf(q) >= 0;
  });
  procs.sort(function (a, b) {
    if (sortByMem) {
      const diff = (b.rss_kib || 0) - (a.rss_kib || 0);
      if (diff !== 0) return diff;
    }
    return (a.pid || 0) - (b.pid || 0);
  });
  sys.call(
    'ui.text',
    metaLbl,
    'Uptime: ' + (snap.uptime_s || 0) + 's | Tasks: ' + procs.length + '/' + allProcs.length +
      ' | Sort: ' + (sortByMem ? 'Mem' : 'PID') +
      (selectedPid > 0 ? (' | Sel: ' + selectedPid + ' ' + selectedName) : '')
  );

  const show = procs.length > 60 ? 60 : procs.length;
  for (let i = 0; i < show; i++) {
    const p = procs[i];
    const mark = (p.pid === selectedPid) ? '* ' : '';
    const text = mark + p.pid + '  ' + p.name + '  [' + p.state + ']  ' + fmtKiB(p.rss_kib || 0);
    if (i < rows.length) {
      rows[i].pid = p.pid;
      rows[i].name = p.name;
      if (rows[i].text !== text) {
        rows[i].text = text;
        sys.call('ui.text', rows[i].obj, text);
      }
    } else {
      const obj = sys.call('ui.create', procList, 'm3_list_item', 'p_' + i);
      sys.call('ui.text', obj, text);
      sys.call('ui.listen', obj, 'clicked', 'on_select', '' + i);
      rows.push({ obj: obj, text: text, pid: p.pid, name: p.name });
    }
  }
  while (rows.length > show) {
    const dropped = rows.pop();
    try { sys.call('ui.remove', dropped.obj); } catch (e) {}
  }
}

function scheduleNext() {
  timerHandle = sys.call('timer.after', 2500, function () {
    refresh();
    scheduleNext();
  });
}

const subs = [];
subs.push(sys.call('ui.on', 'on_refresh', function () {
  refresh();
  sys.call('ui.snackbar', 'Updated process list', 1200);
}));
subs.push(sys.call('ui.on', 'on_filter', function () {
  refresh();
}));
subs.push(sys.call('ui.on', 'on_sort', function () {
  sortByMem = !sortByMem;
  sys.call('ui.text', sortBtn, sortByMem ? 'Sort: Mem' : 'Sort: PID');
  refresh();
}));
subs.push(sys.call('ui.on', 'on_select', function (ev) {
  const idx = parseInt(ev && ev.user_data ? ev.user_data : '-1', 10);
  if (!isNaN(idx) && idx >= 0 && idx < rows.length) {
    selectedPid = rows[idx].pid;
    selectedName = rows[idx].name;
    refresh();
  }
}));
subs.push(sys.call('ui.on', 'on_kill', function () {
  if (selectedPid <= 1) {
    sys.call('ui.snackbar', 'Select a non-init process first', 1800);
    return;
  }
  try {
    sys.call('sysmon.signal', selectedPid, 15);
    sys.call('ui.snackbar', 'Sent SIGTERM to PID ' + selectedPid, 1800);
    selectedPid = -1;
    selectedName = '';
    refresh();
  } catch (e) {
    sys.call('ui.snackbar', 'Failed to signal PID ' + selectedPid, 2000);
  }
}));

refresh();
scheduleNext();
