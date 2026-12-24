// SPDX-License-Identifier: LGPL-3.0-or-later
// Bus Manager — XML + JS over the shared C bus manager model.

const T = tr;
function find(name) { return ui.find(name); }
function setText(handle, value) { if (handle) ui.text(handle, String(value == null ? '' : value)); }
function getText(handle) { return handle ? ui.text(handle) : ''; }
function visible(handle, value) { if (handle) ui.visible(handle, !!value); }
function callNative(name) {
  return sys.call.apply(sys, [name].concat(Array.prototype.slice.call(arguments, 1)));
}
function errorText(error) {
  if (!error) return T('Unknown error');
  return error.message || String(error);
}
// Replaces the conversions of a C format one after the other.
function format(text) {
  const args = Array.prototype.slice.call(arguments, 1);
  let next = 0;
  return String(text).replace(/%(zu|s|d)/g, function () { return String(args[next++]); });
}
// A message of the native model: a msgid and its argument, or plain text.
function message(value) {
  if (!value) return '';
  if (!value.format) return value.text || '';
  const argument = value.text ? (value.translate ? T(value.text) : value.text) : value.number;
  return format(T(value.format), argument);
}

const KIND_CHANNEL = 1;
const KIND_METHOD = 2;
const KIND_PROPERTY = 3;
// The symbols of the C view: a bell, play, a pen; folders and unknown members below.
const KIND_ICONS = { 1: '\uF0F3', 2: '\uF04B', 3: '\uF304' };
const MOBILE_WIDTH = 720;
const REFRESH_INTERVAL = 10000;
const SETTLE_DELAY = 250;
const TABS = ['properties', 'methods', 'channels', 'events'];
const ARGUMENT_TYPES = ['none', 'string', 'integer', 'boolean', 'json'];
const PLACEHOLDERS = {
  string: 'Text', integer: 'Integer, base 0', boolean: 'true or false', json: 'JSON value'
};

const filterInput = find('filter_input');
const nodeList = find('node_list');
const emptyLabel = find('empty_lbl');
const statusLabel = find('status_lbl');
const errorLabel = find('error_lbl');
const detailPath = find('detail_path');
const detailEmpty = find('detail_empty');
const propertyList = find('property_list');
const methodList = find('method_list');
const channelList = find('channel_list');
const eventsBox = find('events_box');
const eventsStatus = find('events_status');
const eventLog = find('event_log');
const callResult = find('call_result');
const callInput = find('call_input');

ui.a11y(nodeList, { label: T('Bus Nodes'), role: 'list' });
ui.a11y(filterInput, { label: T('Search') });
ui.a11y(propertyList, { label: T('Properties'), role: 'list' });
ui.a11y(methodList, { label: T('Methods'), role: 'list' });
ui.a11y(channelList, { label: T('Channels'), role: 'list' });

let currentDir = '/';
let rows = [];
let rowKeys = [];
let selection = { path: '', name: '', kind: 0 };
let details = null;
let activeTab = 'properties';
let mobile = false;
let detailsOpen = false;
let appVisible = true;
let stale = false;
let tracing = false;
let launchOnce = false;
let refreshTimer = null;
let timeoutTimer = null;
let lastRefresh = 0;
let call = null;
let nodes = null;
const lists = {};

function trace(line) { if (tracing) console.error('busmgr-trace: ' + line); }
function showError(text) {
  setText(errorLabel, text || '');
  visible(errorLabel, !!text);
}
function guard(what, work) {
  try {
    work();
  } catch (error) {
    showError(what + ': ' + errorText(error));
  }
}
function parentPath(path) {
  if (!path || path === '/') return '/';
  const slash = path.lastIndexOf('/');
  return slash <= 0 ? '/' : path.slice(0, slash);
}
function joinPath(path, name) {
  return path + (path !== '/' ? '/' : '') + name;
}
// A short and unique name for a row: paths may be longer than a list key.
function stableKey(text) {
  let left = 2166136261 >>> 0;
  let right = 2654435761 >>> 0;
  for (let i = 0; i < text.length; i++) {
    const code = text.charCodeAt(i);
    left = Math.imul(left ^ code, 16777619) >>> 0;
    right = Math.imul(right ^ (code + i), 2246822519) >>> 0;
  }
  return ('00000000' + left.toString(16)).slice(-8) +
    ('00000000' + right.toString(16)).slice(-8);
}
function rowText(row) {
  return [row.type, row.path, row.name, row.kind].join('\n');
}
// Keys for a list in its order: one that is taken already counts up, as in the C view.
function uniqueKeys(texts) {
  const used = Object.create(null);
  return texts.map(function (text) {
    const hash = stableKey(text);
    let key = hash;
    for (let i = 1; used[key]; i++) key = hash + '-' + i;
    used[key] = true;
    return key;
  });
}
function rowIcon(row) {
  return row.type === 'entry' ? KIND_ICONS[row.kind] || '\uF15B' : '\uF07B';
}
function headline(row) {
  if (row.type === 'folder') return row.name;
  return row.type === 'header' ? row.path : row.name;
}
function supporting(row) {
  if (row.type !== 'entry') return '';
  return row.description || T(row.kindName);
}

function applyMode() {
  visible(find('tree_card'), !mobile || !detailsOpen);
  visible(find('detail_card'), !mobile || detailsOpen);
  visible(find('btn_back'), (mobile && detailsOpen) || currentDir !== '/');
}
function rowSelected(row) {
  if (row.type === 'header') return !selection.name && selection.path === row.path;
  return row.type === 'entry' && selection.path === row.path && selection.name === row.name &&
    selection.kind === row.kind;
}
function nodeColumns(width) {
  const wide = width >= 560;
  return [{ width: 32 }, { width: 72 }, { grow: 2 }, { grow: 2, hidden: !wide }, { grow: 2 }];
}
function bindNodes() {
  rowKeys = uniqueKeys(rows.map(rowText));
  if (nodes) {
    nodes.setCount(rows.length);
    nodes.refresh();
    return;
  }
  nodes = ui.vlist(nodeList, {
    count: rows.length, rowHeight: 56, template: 'bus_row', header: 'node_head',
    columns: nodeColumns(0),
    key: function (index) { return rowKeys[index]; },
    bind: function (row, index) {
      const item = rows[index];
      ui.text(row.find('icon'), rowIcon(item));
      // The name a reader hears is that of a list item of the C view.
      ui.a11y(row.root, { label: [headline(item), supporting(item)].filter(Boolean).join(' ') });
      ui.text(row.find('kind'), item.type === 'folder' ? T('Folder') :
        item.type === 'entry' ? T(item.kindName) : '');
      ui.text(row.find('name'), item.type === 'folder' ? item.name + '/' :
        item.type === 'header' ? item.path : item.name);
      ui.text(row.find('path'), item.type === 'header' ? '' : item.path);
      ui.text(row.find('description'), item.description || '');
      return { selected: rowSelected(item) };
    },
    activate: function (event) {
      const item = rows[rowKeys.indexOf(event.key)];
      if (item) activateRow(item);
    },
    resize: function (view) { nodes.setColumns(nodeColumns(view.width)); }
  });
}
function renderCrumbs() {
  setText(find('crumb_current'), currentDir);
  visible(find('crumb_current'), currentDir !== '/');
}
function renderTree() {
  guard(T('Could not list objects'), function () {
    const result = callNative('busm.rows', String(getText(filterInput) || ''), currentDir);
    rows = result.rows;
    bindNodes();
    visible(emptyLabel, result.shown === 0);
    setText(statusLabel, result.error.format ? message(result.error) :
      format(T('%zu objects shown'), result.shown));
  });
  renderCrumbs();
  applyMode();
}
function propertyText(property) {
  if (property.state === 0) return property.value;
  if (property.state === 1) return T('(no value)');
  if (property.state === 2) return T('(unavailable)');
  return T('(unreadable)');
}
// One list of members: rows are {name, detail, icon, selected, open}.
function renderList(tab, handle, members) {
  let state = lists[tab];
  const keys = uniqueKeys(members.map(function (member) { return member.name; }));
  if (!state) {
    state = lists[tab] = { rows: members, keys: keys };
    state.list = ui.vlist(handle, {
      count: members.length, rowHeight: 56,
      key: function (index) { return state.keys[index]; },
      bind: function (payload) {
        const row = state.rows[payload.index];
        return { label: row.name, detail: row.detail, icon: row.icon, enabled: true,
          selected: row.selected, value: row.value, chevron: row.chevron };
      },
      activate: function (event) {
        const row = state.rows[state.keys.indexOf(event.key)];
        if (row) row.open();
      }
    });
    return;
  }
  state.rows = members;
  state.keys = keys;
  state.list.setCount(members.length);
  state.list.refresh();
}
// Opens a member only while the listing still has it, as the C view does.
function whileListed(path, name, kind, open) {
  return function () {
    guard(T('Could not read properties'), function () {
      if (callNative('busm.member', path, name, kind)) open();
    });
  };
}
function showTab() {
  const members = details && { properties: details.properties, methods: details.methods,
    channels: details.channels }[activeTab];
  const empty = { properties: 'No properties at this path', methods: 'No methods at this path',
    channels: 'No channels at this path' }[activeTab];
  TABS.forEach(function (name) { ui.checked(find('tab_' + name), name === activeTab); });
  visible(propertyList, activeTab === 'properties');
  visible(methodList, activeTab === 'methods');
  visible(channelList, activeTab === 'channels');
  visible(eventsBox, activeTab === 'events');
  setText(detailEmpty, empty ? T(empty) : '');
  visible(detailEmpty, !!empty && !(members && members.length));
}
function setTab(name) {
  activeTab = TABS.indexOf(name) >= 0 ? name : 'properties';
  showTab();
}
function renderDetails() {
  guard(T('Could not read properties'), function () {
    const next = callNative('busm.details');
    details = next;
    if (next.path !== selection.path || next.name !== selection.name)
      selection = { path: next.path, name: next.name, kind: next.name ? selection.kind : 0 };
    setText(detailPath, next.name ? joinPath(next.path, next.name) : next.path || '/');
    showError(message(next.error));
    renderList('properties', propertyList, next.properties.map(function (property) {
      const text = propertyText(property);
      trace('property-preview path=' + next.path + ' name=' + property.name + ' value=' + text);
      return { name: property.name, detail: text, icon: KIND_ICONS[KIND_PROPERTY], selected: false,
        open: whileListed(next.path, property.name, KIND_PROPERTY,
          function () { openValue(property.name, next.path, text); }) };
    }));
    renderList('methods', methodList, next.methods.map(function (method) {
      return { name: method.name, detail: method.description || T('Call this method'),
        icon: KIND_ICONS[KIND_METHOD], selected: false, chevron: true,
        open: whileListed(next.path, method.name, KIND_METHOD,
          function () { openCall(next.path, method.name); }) };
    }));
    renderList('channels', channelList, next.channels.map(function (channel) {
      const listening = next.listening && next.listeningPath === next.path &&
        next.listeningName === channel.name;
      return { name: channel.name, icon: KIND_ICONS[KIND_CHANNEL], selected: listening,
        value: listening ? T('Listening') : T('Listen'),
        detail: channel.description || T('Live event channel'),
        open: whileListed(next.path, channel.name, KIND_CHANNEL,
          function () { toggleChannel(next.path, channel.name); }) };
    }));
    setText(eventsStatus, next.listening ? format(T('Listening to %s%s%s'), next.listeningPath,
      next.listeningPath !== '/' ? '/' : '', next.listeningName) :
      T('Choose a channel and select Listen'));
    showTab();
  });
}
function renderEvents() {
  guard(T('Could not read events'), function () {
    const log = callNative('busm.log');
    setText(eventLog, log);
    if (log) trace('event ' + log.slice(log.lastIndexOf('\n') + 1));
  });
}
function renderAll() {
  renderTree();
  renderDetails();
  renderEvents();
}

// A change has to last a moment, and the bus is listed again at most every ten seconds.
function scheduleRefresh(needed) {
  if (!needed || refreshTimer || !appVisible) return;
  const now = Date.now();
  if (!lastRefresh) lastRefresh = now;
  const delay = Math.max(SETTLE_DELAY, lastRefresh + REFRESH_INTERVAL - now);
  refreshTimer = sys.call('timer.after', delay, function () {
    refreshTimer = null;
    lastRefresh = Date.now();
    guard(T('Could not list objects'), function () { callNative('busm.refresh', 0); });
    pump();
  });
}
// An overdue call ends only in a poll, and a silent bus wakes nobody.
function scheduleTimeout(delay) {
  // The delay is that of the call now pending: a timer of an earlier one is stale.
  if (timeoutTimer) sys.call('timer.cancel', timeoutTimer);
  timeoutTimer = null;
  if (delay < 0) return;
  timeoutTimer = sys.call('timer.after', delay + 10, function () {
    timeoutTimer = null;
    pump();
  });
}
function pump() {
  guard(T('Bus update failed'), function () {
    const state = callNative('busm.sync');
    visible(find('live_lbl'), !state.live);
    if (!appVisible) {
      stale = stale || state.tree || state.details || state.log;
    } else {
      if (state.tree) renderTree();
      if (state.details) renderDetails();
      if (state.log) renderEvents();
    }
    renderCall(state);
    scheduleRefresh(state.stale);
    scheduleTimeout(state.timeout);
  });
}

function select(path, name, kind) {
  selection = { path: path, name: name, kind: kind };
  guard(T('Could not read properties'), function () { callNative('busm.select', path, name, kind); });
}
function activateRow(row) {
  if (row.type === 'folder') {
    enterDir(row.path);
    return;
  }
  const kind = row.type === 'header' ? 0 : row.kind;
  select(row.path, row.type === 'header' ? '' : row.name, kind);
  setTab(kind === KIND_METHOD ? 'methods' : kind === KIND_CHANNEL ? 'channels' : 'properties');
  // The C view names the member a header was made from and that member's tab.
  const member = row.type === 'header' ? { name: row.member, kind: row.memberKind } : row;
  trace('selected path=' + row.path + ' name=' + member.name + ' kind=' + member.kind + ' tab=' +
    (member.kind === KIND_METHOD ? 1 : member.kind === KIND_CHANNEL ? 2 : 0));
  detailsOpen = true;
  renderDetails();
  if (nodes) nodes.refresh();
  applyMode();
  pump();
}
function enterDir(path) {
  currentDir = path || '/';
  detailsOpen = false;
  renderTree();
  if (nodes && rows.length) nodes.scrollTo(0);
}
function toggleChannel(path, name) {
  guard(T('Could not subscribe'), function () {
    const listening = callNative('busm.channel', path, name);
    trace('channel path=' + path + ' name=' + name + ' listening=' + (listening ? 1 : 0));
  });
  renderDetails();
  pump();
}
function openValue(name, path, text) {
  setText(find('value_title'), name);
  setText(find('value_path'), path);
  setText(find('value_text'), text === '' ? T('(empty)') : text);
  trace('value-body request=0 ' + text);
  trace('value path=' + path + ' name=' + name);
  nav.push('value_page');
}
function setArgumentType(type) {
  if (!call) return;
  call.type = type;
  ARGUMENT_TYPES.forEach(function (name) { ui.checked(find('arg_' + name), name === type); });
  visible(callInput, type !== 'none');
  if (PLACEHOLDERS[type]) ui.placeholder(callInput, T(PLACEHOLDERS[type]));
  trace('argument type=' + ARGUMENT_TYPES.indexOf(type));
}
function openCall(path, name) {
  call = { path: path, name: name, type: 'json', request: 0 };
  setText(find('call_title'), name);
  setText(find('call_path'), path);
  setText(callInput, '');
  setText(callResult, '');
  setArgumentType('json');
  trace('method path=' + path + ' name=' + name);
  nav.push('call_page');
  ui.focus(callInput);
}
function doCall() {
  if (!call) return;
  trace('call button path=' + call.path + ' name=' + call.name);
  try {
    const reply = callNative('busm.call', call.path, call.name, call.type,
      call.type === 'none' ? '' : String(getText(callInput)));
    call.request = reply.request;
    trace('call request=' + reply.request + ' path=' + call.path + ' name=' + call.name +
      ' result=' + (reply.accepted ? 0 : -1));
    setText(callResult, reply.accepted ? T('Calling...') : message(reply.message));
  } catch (error) {
    // Only one call can be on its way.
    call.request = 0;
    setText(callResult, error.errno === 16 ? T('Another call is pending') : errorText(error));
  }
  pump();
}
function renderCall(state) {
  if (!state.call || !call || !call.request || state.callPending ||
      state.callRequest !== call.request) return;
  setText(callResult, message(state.message));
  trace('reply request=' + call.request + ' kind=' + state.callKind + ' status=' +
    state.callStatus + ' length=' + state.callLength);
  trace('reply-body request=' + call.request + ' ' + state.callResult);
}

function goBack() {
  if (mobile && detailsOpen) {
    detailsOpen = false;
    applyMode();
    return true;
  }
  if (getText(filterInput)) {
    setText(filterInput, '');
    renderTree();
    return true;
  }
  if (currentDir !== '/') {
    enterDir(parentPath(currentDir));
    return true;
  }
  return false;
}
function refresh() {
  guard(T('Could not list objects'), function () {
    callNative('busm.refresh', 1);
    lastRefresh = Date.now();
  });
  renderAll();
  pump();
}
function parseArgs(args) {
  if (!args) return;
  const list = Array.isArray(args) ? args : [args];
  for (let i = 0; i < list.length; i++) {
    if (typeof list[i] !== 'string' || list[i].length > 4096) continue;
    if (list[i].indexOf('--filter=') === 0) setText(filterInput, list[i].slice(9));
    else if (list[i] === '--filter' && typeof list[i + 1] === 'string')
      setText(filterInput, list[++i]);
    else if (list[i] === '--once') launchOnce = true;
    else if (list[i] === '--trace') tracing = true;
  }
}

ui.on('on_root', function () { enterDir('/'); });
ui.on('on_current', function () { enterDir(currentDir); });
ui.on('on_back', function () {
  if (mobile && detailsOpen) {
    detailsOpen = false;
    applyMode();
  } else if (currentDir !== '/') {
    enterDir(parentPath(currentDir));
  }
});
ui.on('on_refresh', refresh);
ui.on('on_clear_events', function () {
  guard(T('Could not clear events'), function () { callNative('busm.clear_events'); });
  pump();
});
ui.on('on_bus_fd', pump);
ui.on('on_filter', renderTree);
ui.on('on_tab', function (event) { setTab(event.user_data); });
ui.on('on_arg_type', function (event) { setArgumentType(event.user_data); });
ui.on('on_call', doCall);
ui.on('on_page_close', function () { nav.pop(); });
ui.shortcut('F5', refresh);
ui.shortcut('Ctrl+R', refresh);
ui.shortcut('Ctrl+L', function () { ui.focus(filterInput); });
ui.shortcut('Escape', function () {
  if (!nav.pop()) goBack();
});
ui.keys(nodeList, function (event) {
  if (!event || event.value !== 1 || !nodes) return;
  if (event.code === 'PageDown') nodes.page(1);
  else if (event.code === 'PageUp') nodes.page(-1);
});
ui.vlist(find('probe'), {
  count: 0,
  bind: function () { return {}; },
  resize: function (view) {
    const narrow = view.width < MOBILE_WIDTH;
    if (narrow === mobile) return;
    mobile = narrow;
    trace('build path=' + selection.path + ' mobile=' + (mobile ? 1 : 0));
    applyMode();
  }
});
app.on('hidden', function () { appVisible = false; });
app.on('visible', function () {
  appVisible = true;
  if (stale) {
    stale = false;
    renderAll();
  }
  pump();
});
app.on('back', goBack);
app.on('newargs', function (args) {
  parseArgs(args);
  renderTree();
  pump();
});
parseArgs(app.args());
renderAll();
showTab();
pump();
if (launchOnce) ui.close();
