// SPDX-License-Identifier: LGPL-3.0-or-later
// Log Viewer — XML + JS + CSS + libaux-log-viewer.so

const filterInput = sys.call('ui.find', 'filter_input');
const summaryLbl = sys.call('ui.find', 'summary_lbl');
const logBody = sys.call('ui.find', 'log_body');

let maxLevel = 8;

function loadLogs() {
  const query = sys.call('ui.text', filterInput) || '';
  let res;
  try {
    res = sys.call('logv.read', maxLevel, query, 120);
  } catch (e) {
    sys.call('ui.text', summaryLbl, 'Failed to read system log');
    sys.call('ui.text', logBody, '(no log access)');
    return;
  }
  const lines = (res && res.lines) ? res.lines : [];
  const total = (res && typeof res.total === 'number') ? res.total : lines.length;
  sys.call(
    'ui.text',
    summaryLbl,
    'Showing ' + lines.length + ' of ' + total + ' entries (max level ' + maxLevel + ')'
  );
  sys.call(
    'ui.text',
    logBody,
    lines.length ? lines.join('\n') : '(no matching log entries)'
  );
}

const subs = [];
subs.push(sys.call('ui.on', 'on_level', function (ev) {
  const lvl = parseInt(ev && ev.user_data ? ev.user_data : '8', 10);
  if (!isNaN(lvl)) maxLevel = lvl;
  loadLogs();
}));
subs.push(sys.call('ui.on', 'on_refresh', function () {
  loadLogs();
  sys.call('ui.snackbar', 'Logs refreshed', 1400);
}));

loadLogs();
