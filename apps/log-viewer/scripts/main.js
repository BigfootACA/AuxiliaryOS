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
let wide = true;
const fontSizes = [10, 12, 14, 16, 18, 20, 22, 24];
let zoom = 14;
let pinchBase = zoom;

function text(handle, value) {
  if (handle) ui.text(handle, value);
}

function errorText(message) {
  text(summary, sourcePath + ': ' + (message || tr('Unable to read log')));
}

function pageText() {
  text(pageLabel, pageCount ? page + '/' + pageCount : '0/0');
}

function levelText(levelValue) {
  if (levelValue >= 9) return 'EMERG';
  if (levelValue === 8) return 'ALERT';
  if (levelValue === 7) return 'CRIT';
  if (levelValue === 6) return 'ERROR';
  if (levelValue === 5) return 'WARN';
  if (levelValue === 4) return 'NOTICE';
  if (levelValue === 3) return 'INFO';
  if (levelValue === 2) return 'DEBUG';
  if (levelValue === 1) return 'VERB';
  return '';
}

function levelClass(levelValue) {
  if (levelValue >= 6) return 'error';
  if (levelValue === 5) return 'warning';
  if (levelValue >= 3) return 'notice';
  return 'normal';
}

function columns() {
  return [{width: 112}, {width: 72, hidden: !wide}, {grow: 1}];
}

function bindRow(itemHandle, index) {
  const item = rows[index] || {};
  ui.text(itemHandle.find('time'), item.time || '');
  ui.text(itemHandle.find('level'), levelText(item.level));
  ui.text(itemHandle.find('message'), item.message || '');
  ui.class(itemHandle.root, 'log-row log-level-' + levelClass(item.level));
  return {enabled: true, selected: false};
}

function ensureList() {
  if (list) return;
  list = ui.vlist(rowsHandle, {
    count: 0,
    rowHeight: 64,
    template: 'log_row',
    header: 'log_header',
    columns: columns(),
    key: function (index) {
      return rows[index] ? rows[index].sequence : 0;
    },
    bind: bindRow,
    activate: function () {},
    select: function () {},
    resize: function (view) {
      wide = view.width >= 520;
      list.setColumns(columns());
    },
    scroll: function () {}
  });
}

function refreshList() {
  ensureList();
  list.setCount(rows.length);
  list.refresh();
}

function scrollNewest() {
  if (list && rows.length) {
    try { list.scrollTo(rows.length - 1, true); } catch (e) {}
  }
}

function setZoom(px) {
  let closest = fontSizes[0];
  for (const size of fontSizes)
    if (Math.abs(size - px) < Math.abs(closest - px)) closest = size;
  zoom = closest;
  if (list) {
    try { list.setFontSize(zoom); }
    catch (e) { text(summary, tr('Font controls unavailable')); }
  }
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
  try { sys.call('logv.set_range', pageCount); } catch (e) {}
  if (rows.length) sys.call('timer.after', 1, scrollNewest);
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

function movePage(delta) {
  if (pageCount <= 1 && list) {
    try { list.page(delta); return; } catch (e) {}
  }
  setPage(page + delta);
}

ui.on('on_filter', function () {
  query = ui.text(filterInput) || '';
  page = 1;
  loadLogs(false);
});
ui.on('on_filter_input', function () {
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
});
ui.on('on_page', function (event) {
  const action = event && event.user_data ? event.user_data : '';
  if (action === 'first') setPage(1);
  else if (action === 'previous') movePage(-1);
  else if (action === 'next') movePage(1);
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
  setZoom(zoom + delta * 2);
});
ui.on('log_rows', 'pinch', function (event) {
  if (!event || typeof event.scale !== 'number') return;
  if (event.phase === 'begin') pinchBase = zoom;
  setZoom(Math.round(pinchBase * event.scale));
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
  if (args && args.length && typeof args[0] === 'string' && args[0]) {
    sourcePath = args[0];
    page = 1;
    try {
      sys.call('logv.set_path', sourcePath);
      loadLogs(false);
    } catch (e) { errorText(tr('Unable to open log')); }
  }
  if (args && args.indexOf('--once') >= 0) {
    loadLogs(false);
    ui.close();
  }
}
perPage = sys.call('logv.per_page') || perPage;
ui.a11y(rowsHandle, {label: tr('Log entries'), role: 'list', state: 'enabled'});
ui.keys(ui.find('root'), function (event) {
  const escape = event && (event.code === 'Escape' || event.keycode === 1);
  if (escape && event.value) {
    if (query) {
      query = '';
      ui.text(filterInput, '');
      page = 1;
      loadLogs(false);
    } else ui.close();
  }
});
ensureList();
setZoom(zoom);
applyArgs(app.args());
app.on('newargs', applyArgs);
loadLogs(false);
