// SPDX-License-Identifier: LGPL-3.0-or-later
// Event driven log viewer backed by the shared C parser and XML vlist.

const filterInput = ui.find('filter_input');
const summary = ui.find('summary_lbl');
const pageLabel = ui.find('page_label');
const pageSlider = ui.find('page_slider');
const rowsHandle = ui.find('log_rows');
let level = 8;
let query = '';
let page = 1;
let perPage = 128;
let pageCount = 0;
let matching = 0;
let total = 0;
let rows = [];
let following = false;
let sourcePath = '/system/log';
let list = null;
let updatingSlider = false;
let zoom = 13;

function text(handle, value) {
  if (handle) ui.text(handle, value);
}

function errorText(message) {
  text(summary, message || tr('Unable to read log'));
}

function pageText() {
  text(pageLabel, pageCount ? page + '/' + pageCount : '0/0');
}

function bindRow(index) {
  const row = rows[index] || {};
  return {
    label: row.time || tr('No timestamp'),
    detail: row.message || '',
    icon: row.level >= 6 ? 'error' : (row.level >= 5 ? 'warning' : ''),
    enabled: true,
    selected: false
  };
}

function ensureList() {
  if (list) return;
  list = ui.vlist(rowsHandle, {
    count: 0,
    rowHeight: 64,
    bind: function (row) { return bindRow(row.index); },
    activate: function () {},
    select: function () {}
  });
}

function refreshList() {
  ensureList();
  list.setCount(rows.length);
  list.refresh();
  for (let index = 0; index < rows.length; index++) list.updateRow(index);
}

function loadLogs(keepPage) {
  let result;
  const offset = (keepPage ? page : 1) - 1;
  try {
    result = sys.call('logv.read_page', level, query, offset * perPage, perPage);
  } catch (e) {
    errorText(e && e.message ? e.message : tr('Unable to read log'));
    return;
  }
  rows = result && result.lines ? result.lines : [];
  matching = result && typeof result.matching === 'number' ? result.matching : 0;
  total = result && typeof result.total === 'number' ? result.total : matching;
  pageCount = matching ? Math.ceil(matching / perPage) : 0;
  if (pageCount && page > pageCount) page = pageCount;
  if (!pageCount) page = 1;
  refreshList();
  pageText();
  if (pageSlider) {
    updatingSlider = true;
    ui.value(pageSlider, pageCount ? page - 1 : 0);
    updatingSlider = false;
  }
  text(summary, tr('Showing') + ' ' + matching + ' / ' + total + ' ' + tr('lines'));
}

function setFilter(nextLevel) {
  level = nextLevel;
  page = 1;
  loadLogs(false);
}

function setPage(nextPage) {
  page = Math.max(1, Math.min(pageCount || 1, nextPage));
  loadLogs(true);
}

ui.on('on_filter', function () {
  query = ui.text(filterInput) || '';
  page = 1;
  loadLogs(false);
});
ui.on('on_level', function (event) {
  const nextLevel = parseInt(event && event.user_data ? event.user_data : '8', 10);
  if (!isNaN(nextLevel)) setFilter(nextLevel);
});
ui.on('on_refresh', function () {
  loadLogs(true);
});
ui.on('on_newest', function () {
  setPage(pageCount || 1);
  if (list && rows.length) list.scrollTo(rows.length - 1);
});
ui.on('on_page', function (event) {
  const action = event && event.user_data ? event.user_data : '';
  if (action === 'first') setPage(1);
  else if (action === 'previous') setPage(page - 1);
  else if (action === 'next') setPage(page + 1);
  else if (action === 'last') setPage(pageCount || 1);
});
ui.on('on_page_slider', function () {
  if (updatingSlider || !pageSlider) return;
  const index = ui.value(pageSlider);
  if (typeof index === 'number') setPage(index + 1);
});
ui.on('on_font', function (event) {
  const delta = parseInt(event && event.user_data ? event.user_data : '0', 10);
  if (!delta) return;
  zoom = Math.max(8, Math.min(26, zoom + delta));
  try { ui.class(rowsHandle, 'log-mono log-zoom-' + zoom); }
  catch (e) { text(summary, tr('Font controls unavailable')); }
});
ui.on('on_follow', function () {
  following = !following;
  try {
    if (following) sys.call('logv.follow');
    else sys.call('logv.stop_follow');
    text(summary, following ? tr('Following live log') : tr('Live follow stopped'));
  } catch (e) {
    following = false;
    errorText(tr('Unable to follow log'));
  }
});
ui.on('on_log', function () {
  if (following) loadLogs(true);
});
ui.on('on_log_fd', function (event) {
  if (!following) return;
  try {
    sys.call('logv.poll_follow', event && event.id ? event.id : 0);
  } catch (e) {
    following = false;
    errorText(tr('Unable to read live log'));
  }
});
ui.on('on_export', function () {
  ui.dialog({
    title: tr('Export log'),
    text: tr('Choose a private storage name for the export'),
    fields: [{name: 'name', label: tr('Name'), value: 'log-export.txt',
      validate: function (value, values) {
        return value && /^[A-Za-z0-9._-]+$/.test(value) ? '' :
          tr('Use letters, numbers, dot, dash or underscore');
      }}],
    actions: [{id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
      {id: 'save', label: tr('Export'), kind: 'filled'}]
  }, function (result) {
    if (!result || result.response === 'cancel' || result.id !== 'save') return;
    const name = result.values && result.values.name;
    try {
      const output = sys.call('logv.export', level, query);
      sys.call('storage.write', name, output);
      text(summary, tr('Exported') + ': ' + name);
    } catch (e) { errorText(tr('Export failed')); }
  });
});
ui.on('on_control', function () {
  ui.dialog({
    title: tr('Control'),
    fields: [{name: 'lines', label: tr('Lines per page'), value: '' + perPage,
      validate: function (value, values) {
        const number = Number(value);
        return number >= 64 && number <= 1000000 && Number.isInteger(number) ? '' :
          tr('Enter between 64 and 1000000');
      }}],
    actions: [{id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
      {id: 'apply', label: tr('Apply'), kind: 'filled'}]
  }, function (result) {
    if (!result || result.response === 'cancel' || result.id !== 'apply') return;
    const number = Number(result.values && result.values.lines);
    try {
      sys.call('logv.set_per_page', number);
      perPage = number;
      page = 1;
      loadLogs(false);
    } catch (e) { errorText(tr('Invalid page size')); }
  });
});

app.on('visible', function () {
  if (following) { try { sys.call('logv.follow'); } catch (e) {} }
  loadLogs(true);
});
app.on('hidden', function () {
  if (following) { try { sys.call('logv.stop_follow'); } catch (e) {} }
});
app.on('close', function () {
  try { sys.call('logv.stop_follow'); } catch (e) {}
  return true;
});

function applyArgs(args) {
  if (args && args.length && typeof args[0] === 'string' && args[0] &&
      args[0][0] === '/') {
    sourcePath = args[0];
    sys.call('logv.set_path', sourcePath);
    loadLogs(false);
  }
}
applyArgs(app.args());
app.on('newargs', applyArgs);
perPage = sys.call('logv.per_page') || perPage;
ui.a11y(rowsHandle, {label: tr('Log entries'), role: 'list', state: 'enabled'});
ui.keys(rowsHandle, function (event) {
  const escape = event && (event.code === 'Escape' || event.keycode === 1);
  if (escape && event.value) {
    query = '';
    ui.text(filterInput, '');
    page = 1;
    loadLogs(false);
  }
});
ensureList();
loadLogs(false);
try { sys.call('logv.follow'); following = true; } catch (e) {}
