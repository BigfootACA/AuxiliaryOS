// SPDX-License-Identifier: LGPL-3.0-or-later

const ui = {
  find: name => sys.call('ui.find', name),
  text: (handle, value) => value === undefined ? sys.call('ui.text', handle) :
    sys.call('ui.text', handle, value),
  value: (handle, value) => sys.call('ui.value', handle, value),
  visible: (handle, value) => value === undefined ? sys.call('ui.visible', handle) :
    sys.call('ui.visible', handle, value),
  class: (handle, value) => sys.call('ui.class', handle, value),
  clear: handle => sys.call('ui.clear', handle),
  on: (...args) => args.length <= 3 ? sys.call('ui.on', ...args) :
    sys.call('ui.listen', ...args),
  vlist: (handle, options) => sys.call('ui.vlist', handle, options),
  snackbar: (message, timeout) => sys.call('ui.snackbar', message, timeout),
  dialog: (options, callback) => sys.call('ui.dialog', options, callback),
  shortcut: (key, callback) => sys.call('ui.shortcut', key, callback),
  keys: (handle, callback) => sys.call('ui.keys', handle, callback),
  a11y: (handle, options) => sys.call('ui.a11y', handle, options),
};
const T = typeof tr === 'function' ? tr : (s => s);
const root = ui.find('root');
const cpuValue = ui.find('cpu_value');
const cpuChart = ui.find('cpu_chart');
const memoryValue = ui.find('memory_value');
const memoryBar = ui.find('memory_bar');
const memoryDetail = ui.find('memory_detail');
const gpuValue = ui.find('gpu_value');
const gpuChart = ui.find('gpu_chart');
const networkValue = ui.find('network_value');
const networkChart = ui.find('network_chart');
const sensorValue = ui.find('sensor_value');
const sensorChart = ui.find('sensor_chart');
const meta = ui.find('meta_lbl');
const filter = ui.find('filter_input');
const sortButton = ui.find('btn_sort');
const pauseButton = ui.find('btn_pause');
const list = ui.find('proc_list');
const selectedLabel = ui.find('selected_lbl');
const errorLabel = ui.find('error_lbl');
const termButton = ui.find('btn_term');
const killButton = ui.find('btn_kill');

let snapshot = { procs: [] };
let selectedIndex = -1;
let sortMode = 0;
let paused = false;
let visible = true;
let timer = null;
const history = { cpu: [], gpu: [], network: [], sensor: [] };
const sortNames = ['CPU', 'Memory', 'PID', 'Name'];

function setText(handle, value) { ui.text(handle, T(value)); }
function cancelTimer() {
  if (timer !== null) { try { sys.call('timer.cancel', timer); } catch (error) {} timer = null; }
}
function schedule() {
  cancelTimer();
  if (!visible || paused) return;
  timer = sys.call('timer.after', 2500, function () {
    timer = null;
    if (!visible || paused) return;
    refresh();
    schedule();
  });
}
function pushHistory(name, value) {
  const values = history[name];
  values.push(Math.max(0, Math.min(100, Number(value) || 0)));
  if (values.length > 60) values.shift();
}
function spark(values) {
  const marks = '▁▂▃▄▅▆▇█';
  return values.map(value => marks[Math.max(0, Math.min(7, Math.round(value * 7 / 100))) ]).join('');
}
function metricValue(items, field) {
  if (!items || !items.length) return -1;
  let total = 0, count = 0;
  for (const item of items) {
    const value = Number(item[field]);
    if (value >= 0) { total += value; count++; }
  }
  return count ? total / count : -1;
}
function formatBytes(value) {
  if (value >= 1073741824) return (value / 1073741824).toFixed(1) + ' GiB';
  if (value >= 1048576) return (value / 1048576).toFixed(1) + ' MiB';
  if (value >= 1024) return (value / 1024).toFixed(1) + ' KiB';
  return value + ' B';
}
function bindRow(row) {
  const process = snapshot.procs[row.index];
  if (!process) return { label: T('No process'), enabled: false };
  return {
    label: (process.selected ? '* ' : '') + process.name + '  [' + process.state + ']',
    detail: 'PID ' + process.pid + '  CPU ' +
      ((process.cpu_basis_points || 0) / 100).toFixed(1) + '%  ' +
      formatBytes((process.rss_kib || 0) * 1024),
    enabled: true,
    selected: !!process.selected,
  };
}
function refreshList() {
  if (!listView) return;
  listView.setCount(snapshot.procs.length);
  listView.refresh();
}
function updateMetrics() {
  const total = Number(snapshot.mem_total_kib || 0);
  const used = Number(snapshot.mem_used_kib || 0);
  const memoryPct = total ? Math.round(used * 100 / total) : 0;
  const gpu = metricValue(snapshot.gpu && snapshot.gpu.devices, 'busy_percent');
  const network = Number(snapshot.network && snapshot.network.rx_bytes || 0) +
    Number(snapshot.network && snapshot.network.tx_bytes || 0);
  const sensors = snapshot.sensors || [];
  const maxTemp = sensors.reduce((value, item) => Math.max(value, Number(item.temperature_mC) || 0), 0);
  setText(cpuValue, 'CPU ' + (Number(snapshot.cpu_percent || 0).toFixed(0)) + '%');
  pushHistory('cpu', Number(snapshot.cpu_basis_points || 0) / 100);
  setText(memoryValue, 'Memory ' + formatBytes(used * 1024));
  ui.value(memoryBar, memoryPct);
  setText(memoryDetail, memoryPct + '% of ' + formatBytes(total * 1024));
  setText(gpuValue, gpu >= 0 ? 'GPU ' + gpu.toFixed(0) + '%' : 'GPU unavailable');
  pushHistory('gpu', gpu >= 0 ? gpu : 0);
  setText(networkValue, 'Network ' + formatBytes(network));
  pushHistory('network', Math.min(100, Math.log10(network + 1) * 12));
  setText(sensorValue, maxTemp ? 'Sensors ' + (maxTemp / 1000).toFixed(1) + '°C' : 'Sensors unavailable');
  pushHistory('sensor', maxTemp ? Math.min(100, maxTemp / 1000) : 0);
  setText(meta, 'Uptime: ' + (snapshot.uptime_s || 0) + 's | Processes: ' +
    (snapshot.process_count || snapshot.procs.length) + ' | Runnable: ' + (snapshot.runnable || 0));
  setText(sortButton, 'Sort: ' + sortNames[sortMode]);
  setText(pauseButton, paused ? 'Resume' : 'Pause');
  setText(errorLabel, snapshot.error || '');
  const process = selectedIndex >= 0 ? snapshot.procs[selectedIndex] : null;
  setText(selectedLabel, process ? process.name + ' (PID ' + process.pid + ')\n' +
    (process.command || process.name) : 'No process selected');
  ui.visible(termButton, !!process);
  ui.visible(killButton, !!process);
}
function refresh() {
  if (!visible) return;
  try {
    snapshot = sys.call('sysmon.snapshot') || { procs: [] };
    selectedIndex = snapshot.procs.findIndex(process => process.selected);
    paused = !!snapshot.paused;
    updateMetrics();
    refreshList();
  } catch (error) { setText(errorLabel, 'Snapshot failed: ' + error.message); }
}
function onPinch(event) {
  const scale = Number(event && (event.scale || event.user_data) || 1);
  if (!Number.isFinite(scale) || scale <= 0) return;
  if (scale < 0.9) ui.class(list, 'font-small');
  else if (scale > 1.1) ui.class(list, 'font-large');
  else ui.class(list, '');
}
function requestSignal(signal) {
  if (selectedIndex < 0 || !snapshot.procs[selectedIndex]) {
    ui.snackbar(T('Select a process first'), 1800);
    return;
  }
  const process = snapshot.procs[selectedIndex];
  try {
    sys.call('sysmon.select', selectedIndex);
    sys.call('sysmon.request_signal', signal);
    ui.dialog({
      title: signal === 9 ? T('Kill process') : T('Terminate process'),
      text: process.name + ' (PID ' + process.pid + ')',
      actions: [
        { id: 'cancel', label: T('Cancel'), kind: 'text' },
        { id: 'confirm', label: signal === 9 ? T('Kill') : T('Terminate'), kind: 'filled' },
      ],
    }, function (result) {
      if (result && result.id === 'confirm') {
        try { sys.call('sysmon.confirm_signal'); refresh(); }
        catch (error) { setText(errorLabel, 'Signal failed: ' + error.message); }
      } else sys.call('sysmon.cancel_signal');
    });
  } catch (error) { setText(errorLabel, 'Signal request failed: ' + error.message); }
}

const listView = ui.vlist(list, {
  count: 0,
  bind: bindRow,
  activate: function (row) {
    selectedIndex = row.index;
    try { sys.call('sysmon.select', selectedIndex); } catch (error) {}
    refresh();
  },
  select: function (row) { selectedIndex = row.index; updateMetrics(); },
});
ui.a11y(list, { label: T('Process list'), role: 'list', state: 'enabled' });
ui.a11y(filter, { label: T('Process filter'), role: 'text-field', state: 'enabled' });
ui.a11y(termButton, { label: T('Terminate selected process'), role: 'button', state: 'enabled' });
ui.a11y(killButton, { label: T('Kill selected process'), role: 'button', state: 'enabled' });

sys.call('ui.on', 'on_refresh', function () { refresh(); schedule(); });
sys.call('ui.on', 'on_filter', function () {
  try { sys.call('sysmon.filter', String(ui.text(filter) || '')); refresh(); }
  catch (error) { setText(errorLabel, 'Filter failed: ' + error.message); }
});
sys.call('ui.on', 'on_sort', function () {
  sortMode = (sortMode + 1) % sortNames.length;
  try { sys.call('sysmon.sort', sortMode); refresh(); } catch (error) { setText(errorLabel, error.message); }
});
sys.call('ui.on', 'on_pause', function () {
  try { sys.call('sysmon.pause'); refresh(); schedule(); } catch (error) { setText(errorLabel, error.message); }
});
sys.call('ui.on', 'on_term', function () { requestSignal(15); });
sys.call('ui.on', 'on_kill', function () { requestSignal(9); });
ui.on('root', 'pinch', onPinch);
ui.shortcut('F5', function () { refresh(); schedule(); });
ui.keys(root, function (event) {
  if (event.value === 0) return;
  if (event.code === 'Delete' || event.code === 111)
    requestSignal(event.shift ? 9 : 15);
  else if (event.code === 'F5' || event.code === 63) { refresh(); schedule(); }
  else if (event.code === 'ArrowUp' || event.code === 103)
    sys.call('sysmon.move', -1), refreshList();
  else if (event.code === 'ArrowDown' || event.code === 108)
    sys.call('sysmon.move', 1), refreshList();
  else if (event.code === 'PageUp' || event.code === 104)
    sys.call('sysmon.move', -10), refreshList();
  else if (event.code === 'PageDown' || event.code === 109)
    sys.call('sysmon.move', 10), refreshList();
  else if (event.code === 'Escape' || event.code === 1)
    ui.text(filter, '');
});

sys.call('app.on', 'visible', function () {
  visible = true;
  sys.call('sysmon.visible', true);
  refresh();
  schedule();
});
sys.call('app.on', 'hidden', function () {
  visible = false;
  cancelTimer();
  sys.call('sysmon.visible', false);
});
sys.call('app.on', 'close', function () {
  visible = false;
  cancelTimer();
  sys.call('sysmon.visible', false);
});

refresh();
schedule();
