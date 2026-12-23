// SPDX-License-Identifier: LGPL-3.0-or-later
// Bus Manager — XML + JS over the shared C bus manager model.

const T = tr;
function find(name) { return ui.find(name); }
function setText(handle, value) { if (handle) ui.text(handle, String(value == null ? '' : value)); }
function getText(handle) { return handle ? ui.text(handle) : ''; }
function visible(handle, value) { if (handle) ui.visible(handle, !!value); }
function snackbar(text, timeout) { return ui.snackbar(T(text), timeout); }
function callNative(name) {
  return sys.call.apply(sys, [name].concat(Array.prototype.slice.call(arguments, 1)));
}
function errorText(error) {
  if (!error) return T('Unknown error');
  const number = error.errno || error.code;
  const message = error.message || String(error);
  return number ? message + ' (' + number + ')' : message;
}
function dialog(options, callback) {
  if (overlayHandle) return null;
  overlayHandle = ui.dialog(options, function (result) {
    overlayHandle = null;
    callback(result);
  });
  return overlayHandle;
}
function action(result) { return result && result.id; }
function values(result) { return result && result.values ? result.values : {}; }

const prefixLabel = find('prefix_lbl');
const filterInput = find('filter_input');
const nodeList = find('node_list');
const emptyLabel = find('empty_lbl');
const errorLabel = find('error_lbl');
const liveLabel = find('live_lbl');
const detailPath = find('detail_path');
const detailLabel = find('detail_lbl');
const propertyList = find('property_list');
const methodList = find('method_list');
const channelList = find('channel_list');
const eventLog = find('event_log');
const callResult = find('call_result');
const crumbsRoot = find('crumb_root');
const crumbsParent = find('crumb_parent');
const tabProperties = find('tab_properties');
const tabMethods = find('tab_methods');
const tabChannels = find('tab_channels');
const tabEvents = find('tab_events');

ui.a11y(nodeList, { label: T('Bus Nodes'), role: 'list' });
ui.a11y(propertyList, { label: T('Properties'), role: 'list' });
ui.a11y(methodList, { label: T('Methods'), role: 'list' });
ui.a11y(channelList, { label: T('Channels'), role: 'list' });

let currentPrefix = '/bus';
let allEntries = [];
let visibleRows = [];
let selected = null;
let nodeState = null;
let propertyState = null;
let methodState = null;
let channelState = null;
let activeTab = 'properties';
let appVisible = true;
let overlayHandle = null;
let hiddenDraft = null;
let refreshTimer = null;
let lastRefresh = 0;
let pendingCall = null;
let launchOnce = false;
let launchDisplay = 0;

function parentPath(path) {
  if (!path || path === '/') return '/';
  const slash = path.lastIndexOf('/');
  return slash <= 0 ? '/' : path.slice(0, slash);
}
function hasPrefix(path, prefix) {
  return prefix === '/' ? path.charAt(0) === '/' :
    path === prefix || path.indexOf(prefix + '/') === 0;
}
function matches(entry, query) {
  if (!query) return true;
  const needle = query.toLowerCase();
  return String(entry.path || '').toLowerCase().indexOf(needle) >= 0 ||
    String(entry.name || '').toLowerCase().indexOf(needle) >= 0 ||
    String(entry.description || '').toLowerCase().indexOf(needle) >= 0;
}
function entryKey(entry) {
  return entry ? String(entry.path) + '\n' + String(entry.name) + '\n' + String(entry.kind) : '';
}
function stableKey(path, name, kind) {
  let left = 2166136261 >>> 0;
  let right = 2654435761 >>> 0;
  const text = String(path || '') + '\n' + String(name || '') + '\n' + String(kind || '');
  for (let i = 0; i < text.length; i++) {
    const code = text.charCodeAt(i);
    left = Math.imul(left ^ code, 16777619) >>> 0;
    right = Math.imul(right ^ (code + i), 2246822519) >>> 0;
  }
  return ('00000000' + left.toString(16)).slice(-8) +
    ('00000000' + right.toString(16)).slice(-8);
}
function busRowKey(item) {
  return item && item.entry ? stableKey(item.entry.path, item.entry.name, item.entry.kind) :
    stableKey(item && item.path, item && item.name, 'directory');
}
function detailRowKey(row) {
  const object = row && (row.property || row.method || row.channel);
  return stableKey(object && object.path ? object.path : selected && selected.path,
    object && object.name ? object.name : row && row.label,
    object && object.kind ? object.kind : row && row.icon);
}
function rowIcon(row) {
  if (row.kind === 'directory') return 'folder';
  if (row.kindName === 'property') return 'settings';
  if (row.kindName === 'method') return 'play';
  if (row.kindName === 'channel') return 'wifi';
  return 'file';
}
function rowText(row) {
  return row.kind === 'directory' ? row.name + '/' : row.name;
}
function showError(text) {
  setText(errorLabel, text || '');
  visible(errorLabel, !!text);
}
function showEmpty(text, enabled) {
  setText(emptyLabel, text || T('No entries'));
  visible(emptyLabel, enabled);
}
function setLive(ok) {
  setText(liveLabel, ok ? T('Live updates') : T('Live updates unavailable'));
  visible(liveLabel, true);
}
function renderCrumbs() {
  setText(crumbsRoot, '/bus');
  setText(crumbsParent, currentPrefix === '/bus' ? '' : parentPath(currentPrefix));
  visible(crumbsParent, currentPrefix !== '/bus');
}
function bindRows(handle, rows, render, emptyText, existing) {
  let state = existing;
  if (!state) {
    state = { rows: rows, revision: 1, selectedKey: null };
    state.list = ui.vlist(handle, {
      count: rows.length,
      bind: function (payload) {
        const row = state.rows[payload.index];
        return row ? render(row, false) : { label: T(emptyText || 'No entries'), enabled: false };
      },
      activate: function (payload) {
        const row = state.rows.find(function (candidate) {
          return detailRowKey(candidate) === payload.key;
        });
        if (row) render(row, true);
      },
      key: function (index) { return detailRowKey(state.rows[index]); },
      select: function (event) { state.selectedKey = event.key; }
    });
  } else {
    state.rows = rows;
    state.revision++;
    state.list.setCount(rows.length);
    state.list.refresh();
  }
  return state;
}
function busColumns(width) {
  const wide = width >= 620;
  return [{ width: 56 }, { grow: 2 }, { width: wide ? 220 : 128 }, { grow: 2 }];
}
function bindBusRows(rows, existing) {
  let state = existing;
  if (!state) {
    state = { rows: rows, font: 14, selectedKey: null };
    state.list = ui.vlist(nodeList, {
      count: rows.length, rowHeight: 56, template: 'bus_row', header: 'node_head',
      columns: busColumns(0),
      key: function (index) { return busRowKey(state.rows[index]); },
      bind: function (row, index) {
        const item = state.rows[index];
        const entry = item && item.entry;
        ui.text(row.find('kind'), item && item.kind === 'directory' ? T('Folder') :
          (item && item.kindName ? T(item.kindName) : ''));
        ui.text(row.find('name'), item ? rowText(item) : '');
        ui.text(row.find('path'), entry ? entry.path : (item ? item.path : ''));
        ui.text(row.find('description'), entry && entry.description ? entry.description : '');
        return { selected: !!(selected && entry && entryKey(entry) === entryKey(selected)) };
      },
      activate: function (event) {
        const item = state.rows.find(function (candidate) { return busRowKey(candidate) === event.key; });
        if (!item) return;
        if (item.kind === 'directory') browse(item.path); else inspect(item.entry);
      },
      select: function (event) { state.selectedKey = event.key; },
      resize: function (view) { state.list.setColumns(busColumns(view.width)); },
      scroll: function () {}
    });
  } else {
    state.rows = rows;
    state.list.setCount(rows.length);
    state.list.refresh();
  }
  return state;
}
function detailRows(handle, rows, render, existing) {
  return bindRows(handle, rows, function (row, activate) {
    const value = render(row, activate);
    return value || { label: T('No entries'), enabled: false };
  }, 'No entries', existing);
}

function renderTree() {
  const query = String(getText(filterInput) || '').trim();
  const scope = query ? '/' : currentPrefix;
  const directories = {};
  const members = [];
  for (let i = 0; i < allEntries.length; i++) {
    const entry = allEntries[i];
    if (!matches(entry, query) || !hasPrefix(entry.path, scope)) continue;
    if (entry.path === scope) {
      members.push({ kind: 'member', entry: entry, name: entry.name,
        kindName: entry.kindName, path: entry.path });
      continue;
    }
    const rest = scope === '/' ? entry.path.slice(1) :
      entry.path.slice(scope.length + 1);
    const slash = rest.indexOf('/');
    const name = slash < 0 ? rest : rest.slice(0, slash);
    if (name) {
      const path = scope === '/' ? '/' + name : scope + '/' + name;
      directories[path] = name;
    }
  }
  visibleRows = Object.keys(directories).map(function (path) {
    return { kind: 'directory', name: directories[path], path: path };
  }).concat(members);
  visibleRows.sort(function (a, b) {
    if (a.kind !== b.kind) return a.kind === 'directory' ? -1 : 1;
    return String(a.name).localeCompare(String(b.name));
  });
  setText(prefixLabel, (query ? T('Search') + ': ' : '') + scope +
    ' (' + visibleRows.length + ')');
  showEmpty(query ? T('No matching objects') : T('No entries'), visibleRows.length === 0);
  nodeState = bindBusRows(visibleRows, nodeState);
  renderCrumbs();
}

function propertyRows(details) {
  return (details.properties || []).map(function (property) {
    let state = T('(unavailable)');
    if (property.state === 0) state = property.value || T('(empty)');
    else if (property.state === 1) state = T('(no value)');
    return { label: property.name, detail: state, icon: 'settings', property: property };
  });
}
function methodRows(details) {
  return (details.methods || []).map(function (method) {
    return { label: method.name, detail: method.description || T('Call this method'),
      icon: 'play', method: method };
  });
}
function channelRows(details) {
  return (details.channels || []).map(function (channel) {
    return { label: channel.name,
      detail: details.listening && selected && channel.path === selected.path &&
        channel.name === details.listeningName ? T('Listening') : T('Listen'),
      icon: 'wifi', channel: channel };
  });
}
function setTab(name) {
  activeTab = name;
  visible(propertyList, name === 'properties');
  visible(methodList, name === 'methods');
  visible(channelList, name === 'channels');
  visible(eventLog, name === 'events');
  setText(detailLabel, name === 'events' ? T('Events') : getText(detailLabel));
}
function inspectProperty(property) {
  if (!selected || !property) return;
  const state = property.state === 0 ? (property.value || T('(empty)')) :
    property.state === 1 ? T('(no value)') :
    property.state === 2 ? T('(unavailable)') : T('(unreadable)');
  dialog({ title: property.name, text: selected.path + '/' + property.name,
    fields: [{ name: 'value', label: T('Value'), value: state, multiline: true }],
    actions: [{ id: 'close', label: T('Close'), kind: 'cancel' }] }, function () {});
}
function callMethod(method) {
  if (!method || !method.path || !method.name) return;
  const current = allEntries.find(function (entry) {
    return entry.path === method.path && entry.name === method.name &&
      entry.kind === 2;
  });
  if (!current) {
    showError(T('Method is no longer available'));
    return;
  }
  if (pendingCall) {
    snackbar('Another call is pending', 1800);
    return;
  }
  dialog({ title: method.name, text: method.path,
    fields: [
      { name: 'type', label: T('Argument type'), type: 'select', value: 'none',
        options: [
          { value: 'none', label: T('None') },
          { value: 'string', label: T('String') },
          { value: 'integer', label: T('Integer') },
          { value: 'boolean', label: T('Boolean') },
          { value: 'json', label: T('JSON') }
        ] },
      { name: 'value', label: T('Argument'), value: '', placeholder: T('Argument'),
        multiline: true }
    ],
    actions: [{ id: 'cancel', label: T('Cancel'), kind: 'cancel' },
      { id: 'call', label: T('Call'), kind: 'primary' }] }, function (result) {
    if (action(result) !== 'call') return;
    const v = values(result);
    const type = String(v.type || 'none');
    const text = type === 'none' ? '' : String(v.value == null ? '' : v.value);
    try {
      const reply = callNative('busm.call', method.path, method.name, type, text);
      pendingCall = { request: reply.request, method: method };
      setText(callResult, T('Calling...'));
      if (!reply.accepted) {
        pendingCall = null;
        setText(callResult, T('Method failed') + ': ' + (reply.error || T('Unknown error')));
      }
    } catch (error) {
      pendingCall = null;
      setText(callResult, T('Method failed') + ': ' + errorText(error));
    }
  });
}
function toggleChannel(channel) {
  if (!channel || !channel.path || !channel.name) return;
  const current = allEntries.find(function (entry) {
    return entry.path === channel.path && entry.name === channel.name && entry.kind === 1;
  });
  if (!current) {
    showError(T('Channel is no longer available'));
    return;
  }
  try {
    callNative('busm.channel', channel.path, channel.name);
    if (selected) inspect(selected);
  } catch (error) {
    showError(T('Could not subscribe') + ': ' + errorText(error));
  }
}
function updateDetails(details) {
  if (!details) return;
  setText(detailPath, details.path + '/' + details.name);
  setText(detailLabel, details.error || details.kindName || T('Select a node to inspect'));
  setText(callResult, details.call || '');
  propertyState = detailRows(propertyList, propertyRows(details), function (row, activate) {
    if (activate) inspectProperty(row.property);
    return { label: row.label, detail: row.detail, icon: row.icon, enabled: true };
  }, propertyState);
  methodState = detailRows(methodList, methodRows(details), function (row, activate) {
    if (activate) callMethod(row.method);
    return { label: row.label, detail: row.detail, icon: row.icon, enabled: true };
  }, methodState);
  channelState = detailRows(channelList, channelRows(details), function (row, activate) {
    if (activate) toggleChannel(row.channel);
    return { label: row.label, detail: row.detail, icon: row.icon, enabled: true };
  }, channelState);
  setText(eventLog, details.events || T('No entries'));
  setTab(activeTab);
  if (details.liveUpdates !== undefined) setLive(details.liveUpdates);
}
function inspect(entry) {
  if (!entry || !entry.path || !entry.name) return;
  selected = { path: String(entry.path), name: String(entry.name), kind: Number(entry.kind),
    kindName: entry.kindName, description: entry.description };
  if (nodeState && nodeState.list) {
    const index = visibleRows.findIndex(function (row) {
      return row.entry && entryKey(row.entry) === entryKey(selected);
    });
    if (index >= 0) nodeState.list.updateRow(index);
  }
  try { updateDetails(callNative('busm.inspect', selected.path, selected.name, selected.kind)); }
  catch (error) { showError(T('Could not read properties') + ': ' + errorText(error)); }
}
function refreshEvents() {
  if (!appVisible) return;
  try {
    const events = callNative('busm.events');
    setText(eventLog, events.log || T('No entries'));
  } catch (error) { showError(T('Could not read events') + ': ' + errorText(error)); }
}
function browse(path) {
  currentPrefix = path || '/';
  selected = null;
  renderTree();
  setText(detailPath, currentPrefix);
  setText(detailLabel, T('Select a node to inspect'));
  showError('');
  propertyState = detailRows(propertyList, [], function () {}, propertyState);
  methodState = detailRows(methodList, [], function () {}, methodState);
  channelState = detailRows(channelList, [], function () {}, channelState);
  setText(callResult, '');
}
function scheduleRefresh() {
  if (refreshTimer || !appVisible) return;
  const now = Date.now();
  const delay = lastRefresh && now - lastRefresh < 10000 ? 10000 - (now - lastRefresh) : 100;
  refreshTimer = sys.call('timer.after', delay, function () {
    refreshTimer = null;
    try { callNative('busm.refresh'); lastRefresh = Date.now(); reload(); }
    catch (error) { showError(T('Could not list objects') + ': ' + errorText(error)); }
  });
}
function reload() {
  const old = selected && { path: selected.path, name: selected.name, kind: selected.kind };
  try {
    allEntries = callNative('busm.list', '/');
    renderTree();
    selected = null;
    if (old) {
      const match = visibleRows.find(function (row) {
        return row.entry && row.entry.path === old.path && row.entry.name === old.name &&
          row.entry.kind === old.kind;
      });
      if (match) inspect(match.entry);
      else browse(currentPrefix);
    } else if (currentPrefix === '/bus') {
      const root = visibleRows.find(function (row) {
        return row.entry && row.entry.path === '/bus';
      });
      if (root) inspect(root.entry);
    }
    showError('');
    refreshEvents();
    lastRefresh = Date.now();
  } catch (error) {
    allEntries = [];
    showEmpty(T('No entries'), true);
    showError(T('Could not list objects') + ': ' + errorText(error));
  }
}
function pollBus() {
  try {
    const state = callNative('busm.poll');
    setLive(state.liveUpdates !== false);
    if (state.detailsDirty && selected) inspect(selected);
    if (state.logDirty) refreshEvents();
    if (state.callDirty && pendingCall && Number(state.callRequest) === Number(pendingCall.request)) {
      if (state.callPending) setText(callResult, T('Calling...'));
      else {
        pendingCall = null;
        const text = state.callText || T('Method completed');
        setText(callResult, text);
        snackbar(state.callKind === 1 || state.callKind === 0 ? 'Method completed' : 'Method failed', 1600);
      }
    }
    if (state.refresh) scheduleRefresh();
  } catch (error) { showError(T('Bus update failed') + ': ' + errorText(error)); }
}
function parseArgs(args) {
  if (!args) return;
  const list = Array.isArray(args) ? args : [args];
  for (let i = 0; i < list.length; i++) {
    if (typeof list[i] !== 'string' || list[i].length > 4096) continue;
    if (list[i].indexOf('--filter=') === 0) setText(filterInput, list[i].slice(9));
    else if (list[i].indexOf('--filter') === 0 && i + 1 < list.length && typeof list[i + 1] === 'string')
      setText(filterInput, list[++i]);
    else if (list[i] === '--once') launchOnce = true;
    else if (list[i].indexOf('--display=') === 0 && /^[0-9]{1,3}$/.test(list[i].slice(10)))
      launchDisplay = Number(list[i].slice(10));
  }
}

ui.on('on_root', function () { browse('/bus'); });
ui.on('on_parent', function () { browse(parentPath(currentPrefix)); });
ui.on('on_refresh', function () {
  try { callNative('busm.refresh'); lastRefresh = Date.now(); reload(); snackbar('Bus tree refreshed', 1400); }
  catch (error) { showError(T('Could not list objects') + ': ' + errorText(error)); }
});
ui.on('on_clear_events', function () {
  try { callNative('busm.clear_events'); refreshEvents(); }
  catch (error) { showError(T('Could not clear events') + ': ' + errorText(error)); }
});
ui.on('on_bus_fd', pollBus);
ui.on('on_bus_event', pollBus);
ui.on('on_filter', renderTree);
ui.on('on_tab_properties', function () { setTab('properties'); });
ui.on('on_tab_methods', function () { setTab('methods'); });
ui.on('on_tab_channels', function () { setTab('channels'); });
ui.on('on_tab_events', function () { setTab('events'); });
ui.shortcut('Ctrl+R', function () { callNative('busm.refresh'); lastRefresh = Date.now(); reload(); });
ui.shortcut('Ctrl+L', function () { ui.focus(filterInput); });
ui.shortcut('Escape', function () {
  if (overlayHandle && overlayHandle.close) { overlayHandle.close(); overlayHandle = null; return; }
  if (getText(filterInput)) { setText(filterInput, ''); renderTree(); return; }
  browse(parentPath(currentPrefix));
});
ui.keys(filterInput, function (event) {
  if (event && event.value === 1 && event.code === 'Enter') renderTree();
});
ui.keys(nodeList, function (event) {
  if (!event || event.value !== 1 || !nodeState || !nodeState.list) return;
  if (event.code === 'PageDown') nodeState.list.page(1);
  else if (event.code === 'PageUp') nodeState.list.page(-1);
});
ui.on('node_list', 'pinch', function (event) {
  if (!nodeState || !nodeState.list || !event) return;
  const levels = [12, 14, 16, 18, 20];
  const current = levels.indexOf(nodeState.font);
  const next = Math.max(0, Math.min(levels.length - 1,
    (current < 0 ? 1 : current) + (event.scale > 1.05 ? 1 : event.scale < 0.95 ? -1 : 0)));
  nodeState.font = levels[next];
  nodeState.list.setFontSize(nodeState.font);
});
app.on('hidden', function () { appVisible = false; hiddenDraft = { filter: getText(filterInput), prefix: currentPrefix }; });
app.on('close', function () { appVisible = false; return true; });
app.on('back', function () {
  if (overlayHandle && overlayHandle.close) { overlayHandle.close(); overlayHandle = null; return true; }
  if (getText(filterInput)) { setText(filterInput, ''); renderTree(); return true; }
  if (currentPrefix !== '/bus') { browse(parentPath(currentPrefix)); return true; }
  return false;
});
app.on('newargs', function (args) { parseArgs(args); reload(); });
app.on('visible', function () {
  appVisible = true;
  if (hiddenDraft) { setText(filterInput, hiddenDraft.filter || ''); currentPrefix = hiddenDraft.prefix || '/bus'; hiddenDraft = null; }
  reload();
});
parseArgs(app.args());
setTab('properties');
reload();
if (launchOnce) ui.close();
