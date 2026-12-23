// SPDX-License-Identifier: LGPL-3.0-or-later
// Bus Manager — XML + JS + the shared bus manager model.

sys.import('/scripts/prelude.js');

const Ui = typeof ui === 'object' ? ui : null;
const App = typeof app === 'object' ? app : null;
const translate = typeof tr === 'function' ? tr : function (text) { return text; };
const T = translate;

function find(name) { return Ui ? Ui.find(name) : sys.call('ui.find', name); }
function setText(handle, value) {
  return Ui ? Ui.text(handle, String(value == null ? '' : value)) :
    sys.call('ui.text', handle, String(value == null ? '' : value));
}
function getText(handle) { return Ui ? Ui.text(handle) : sys.call('ui.text', handle); }
function clear(handle) { return Ui ? Ui.clear(handle) : sys.call('ui.clear', handle); }
function on(name, callback) {
  return Ui ? Ui.on(name, callback) : sys.call('ui.on', name, callback);
}
function listen(handle, trigger, callback, data) {
  return Ui ? Ui.listen(handle, trigger, callback, data) :
    sys.call('ui.listen', handle, trigger, callback, data);
}
function create(parent, kind, name) {
  return Ui ? Ui.create(parent, kind, name) : sys.call('ui.create', parent, kind, name);
}
function snackbar(text, timeout) {
  return Ui ? Ui.snackbar(T(text), timeout) : sys.call('ui.snackbar', T(text), timeout);
}
function a11y(handle, label, role) {
  if (Ui && Ui.a11y) Ui.a11y(handle, { label: T(label), role: role || 'listitem' });
}
function callNative(name) {
  const args = Array.prototype.slice.call(arguments, 1);
  return sys.call.apply(sys, [name].concat(args));
}
function errorText(error) {
  if (!error) return T('Unknown error');
  const number = error.errno || error.code;
  const message = error.message || String(error);
  return number ? message + ' (' + number + ')' : message;
}

const prefixLabel = find('prefix_lbl');
const filterInput = find('filter_input');
const nodeList = find('node_list');
const detailPath = find('detail_path');
const detailLabel = find('detail_lbl');
const propertyList = find('property_list');
const methodList = find('method_list');
const channelList = find('channel_list');
const eventLog = find('event_log');

let currentPrefix = '/';
let allEntries = [];
let visibleRows = [];
let selected = null;
let nodeVlist = null;
let propertyVlist = null;
let methodVlist = null;
let channelVlist = null;
let appVisible = true;
let fallbackPropertyRows = [];
let fallbackMethodRows = [];
let fallbackChannelRows = [];

function parentPath(path) {
  if (!path || path === '/') return '/';
  const slash = path.lastIndexOf('/');
  return slash <= 0 ? '/' : path.slice(0, slash);
}

function hasPrefix(path, prefix) {
  if (prefix === '/') return path.charAt(0) === '/';
  return path === prefix || path.indexOf(prefix + '/') === 0;
}

function matches(entry, query) {
  if (!query) return true;
  const needle = query.toLowerCase();
  return String(entry.path || '').toLowerCase().indexOf(needle) >= 0 ||
    String(entry.name || '').toLowerCase().indexOf(needle) >= 0 ||
    String(entry.description || '').toLowerCase().indexOf(needle) >= 0;
}

function rowText(row) {
  if (row.kind === 'directory') return '[NODE] ' + row.name + '/';
  return '[' + (row.kindName || T('object')) + '] ' + row.name;
}

function bindRows(handle, rows, callback, emptyText, existing) {
  const spec = {
    count: rows.length,
    bind: function (payload) {
      const row = rows[payload.index];
      if (!row) return { label: T(emptyText || 'No entries'), enabled: false };
      return callback(row, payload.index);
    },
    activate: function (payload) {
      const row = rows[payload.index];
      if (row) callback(row, payload.index, true);
    },
    select: function (payload) {
      const row = rows[payload.index];
      if (row) callback(row, payload.index, false, true);
    }
  };
  if (Ui && Ui.vlist) {
    let state = existing;
    if (!state) {
      state = { rows: rows };
      state.list = Ui.vlist(handle, {
        count: rows.length,
        bind: function (payload) {
          const row = state.rows[payload.index];
          return row ? callback(row, payload.index) :
            { label: T(emptyText || 'No entries'), enabled: false };
        },
        activate: function (payload) {
          const row = state.rows[payload.index];
          if (row) callback(row, payload.index, true);
        },
        select: function (payload) {
          const row = state.rows[payload.index];
          if (row) callback(row, payload.index, false, true);
        }
      });
    } else {
      state.rows = rows;
      state.list.setCount(rows.length);
      state.list.refresh();
    }
    return state;
  }
  clear(handle);
  for (let i = 0; i < rows.length; i++) {
    const row = rows[i];
    const object = create(handle, 'm3_list_item', 'row_' + i);
    setText(object, callback(row, i).label);
    listen(object, 'clicked', 'on_vlist_activate', String(i));
    a11y(object, callback(row, i).label);
  }
  return null;
}

function renderTree() {
  const query = String(getText(filterInput) || '').trim();
  const directories = {};
  const members = [];
  for (let i = 0; i < allEntries.length; i++) {
    const entry = allEntries[i];
    if (!matches(entry, query) || !hasPrefix(entry.path, currentPrefix)) continue;
    if (entry.path === currentPrefix) {
      members.push({ kind: 'member', entry: entry, name: entry.name,
        kindName: entry.kindName, path: entry.path });
      continue;
    }
    const rest = currentPrefix === '/' ? entry.path.slice(1) :
      entry.path.slice(currentPrefix.length + 1);
    const slash = rest.indexOf('/');
    const name = slash < 0 ? rest : rest.slice(0, slash);
    if (name) {
      const path = currentPrefix === '/' ? '/' + name : currentPrefix + '/' + name;
      directories[path] = name;
    }
  }
  visibleRows = Object.keys(directories).sort().map(function (path) {
    return { kind: 'directory', name: directories[path], path: path };
  }).concat(members);
  setText(prefixLabel, currentPrefix + ' (' + visibleRows.length + ')');
  nodeVlist = bindRows(nodeList, visibleRows, function (row, index, activate) {
    const label = rowText(row);
    if (activate) {
      if (row.kind === 'directory') browse(row.path);
      else inspect(row.entry);
    }
    return { label: label, detail: row.entry ? row.entry.description : '',
      icon: row.kind === 'directory' ? 'directory' : row.kindName,
      enabled: true, selected: selected && row.entry === selected, indent: row.kind === 'directory' ? 0 : 1 };
  }, 'No matching objects', nodeVlist);
}

function detailsRows(listHandle, rows, activate, existing, callbackName) {
  const spec = {
    count: rows.length,
    bind: function (payload) {
      const row = rows[payload.index];
      return row ? { label: row.label, detail: row.detail || '', icon: row.icon,
        enabled: row.enabled !== false, selected: false, indent: 0 } :
        { label: T('No entries'), enabled: false };
    },
    activate: function (payload) {
      if (rows[payload.index]) activate(rows[payload.index]);
    }
  };
  if (Ui && Ui.vlist) {
    if (!existing) {
      existing = { rows: rows };
      existing.list = Ui.vlist(listHandle, {
        count: rows.length,
        bind: function (payload) {
          const row = existing.rows[payload.index];
          return row ? { label: row.label, detail: row.detail || '', icon: row.icon,
            enabled: row.enabled !== false, selected: false, indent: 0 } :
            { label: T('No entries'), enabled: false };
        },
        activate: function (payload) {
          if (existing.rows[payload.index]) activate(existing.rows[payload.index]);
        }
      });
    }
    else {
      existing.rows = rows;
      existing.list.setCount(rows.length);
      existing.list.refresh();
    }
    return existing;
  }
  clear(listHandle);
  if (callbackName === 'on_property_activate') fallbackPropertyRows = rows;
  else if (callbackName === 'on_method_activate') fallbackMethodRows = rows;
  else if (callbackName === 'on_channel_activate') fallbackChannelRows = rows;
  for (let i = 0; i < rows.length; i++) {
    const object = create(listHandle, 'm3_list_item', 'detail_' + i);
    setText(object, rows[i].label + (rows[i].detail ? '  ' + rows[i].detail : ''));
    listen(object, 'clicked', callbackName, String(i));
  }
  return null;
}

function dialog(options, callback) {
  if (Ui && Ui.dialog) return Ui.dialog(options, callback);
  return sys.call('ui.dialog', options, callback);
}

function dialogValues(result) {
  if (!result) return {};
  return result.values || result.fields || {};
}

function dialogAction(result) {
  return result && (result.id || result.action || result.response);
}

function editProperty(property) {
  if (!selected) return;
  const initial = property.value == null ? '' : String(property.value);
  dialog({
    title: property.name,
    text: selected.path + '/' + property.name,
    fields: [
      { name: 'type', label: T('Type'), value: 'string',
        validate: function (value) {
          return ['string', 'integer', 'number', 'boolean', 'json', 'null'].indexOf(value) >= 0 ? '' : T('Unsupported value type');
        } },
      { name: 'value', label: T('Value'), value: initial }
    ],
    actions: [{ id: 'cancel', label: T('Cancel'), kind: 'cancel' },
      { id: 'save', label: T('Save'), kind: 'primary' }]
  }, function (result) {
    if (dialogAction(result) !== 'save') return;
    const values = dialogValues(result);
    try {
      callNative('busm.write', selected.path, property.name,
        String(values.type || 'string'), String(values.value == null ? '' : values.value));
      inspect(selected);
      snackbar('Property updated', 1600);
    } catch (error) {
      setText(detailLabel, T('Could not write property') + ': ' + errorText(error));
      snackbar('Property update failed', 2200);
    }
  });
}

function callMethod(method) {
  dialog({
    title: method.name,
    text: method.path,
    fields: [
      { name: 'type', label: T('Argument type'), value: 'json',
        validate: function (value) {
          return ['none', 'string', 'integer', 'boolean', 'json'].indexOf(value) >= 0 ? '' : T('Unsupported argument type');
        } },
      { name: 'value', label: T('Argument'), value: 'null' }
    ],
    actions: [{ id: 'cancel', label: T('Cancel'), kind: 'cancel' },
      { id: 'call', label: T('Call'), kind: 'primary' }]
  }, function (result) {
    if (dialogAction(result) !== 'call') return;
    const values = dialogValues(result);
    try {
      const reply = callNative('busm.call', method.path, method.name,
        String(values.type || 'none'), String(values.value == null ? '' : values.value));
      setText(detailLabel, method.path + '/' + method.name + '\n' + JSON.stringify(reply));
      snackbar('Method completed', 1600);
    } catch (error) {
      setText(detailLabel, T('Method failed') + ': ' + errorText(error));
      snackbar('Method failed', 2200);
    }
  });
}

function toggleChannel(channel) {
  try {
    const listening = callNative('busm.channel', channel.path, channel.name);
    snackbar(listening ? 'Listening' : 'Listening stopped', 1400);
    if (selected) inspect(selected);
  } catch (error) {
    setText(detailLabel, T('Could not subscribe') + ': ' + errorText(error));
  }
}

function inspect(entry) {
  let details;
  selected = entry;
  if (nodeVlist && nodeVlist.list) {
    const index = visibleRows.findIndex(function (row) { return row.entry === entry; });
    if (index >= 0) nodeVlist.list.updateRow(index);
    nodeVlist.list.selection();
  }
  try {
    details = callNative('busm.inspect', entry.path, entry.name, entry.kind);
  } catch (error) {
    setText(detailPath, entry.path + '/' + entry.name);
    setText(detailLabel, T('Could not read properties') + ': ' + errorText(error));
    return;
  }
  setText(detailPath, entry.path + '/' + entry.name);
  setText(detailLabel, (entry.description || entry.kindName || '') +
    (details.listening ? '\n' + T('Listening') : ''));
  const properties = (details.properties || []).map(function (property) {
    const state = property.state === 0 ? property.value :
      (property.state === 1 ? T('(no value)') : T('(unavailable)'));
    return { label: property.name, detail: state, icon: 'property', property: property };
  });
  const methods = (details.methods || []).map(function (method) {
    return { label: method.name, detail: method.description || T('Call this method'), icon: 'method', method: method };
  });
  const channels = (details.channels || []).map(function (channel) {
    return { label: channel.name, detail: T('Listen'), icon: 'channel', channel: channel };
  });
  propertyVlist = detailsRows(propertyList, properties, function (row) { editProperty(row.property); }, propertyVlist, 'on_property_activate');
  methodVlist = detailsRows(methodList, methods, function (row) { callMethod(row.method); }, methodVlist, 'on_method_activate');
  channelVlist = detailsRows(channelList, channels, function (row) { toggleChannel(row.channel); }, channelVlist, 'on_channel_activate');
  refreshEvents();
}

function refreshEvents() {
  if (!appVisible) return;
  try {
    const events = callNative('busm.events');
    setText(eventLog, (events.log || []).join('\n'));
  } catch (error) {
    setText(eventLog, T('Could not read events') + ': ' + errorText(error));
  }
}

function browse(path) {
  currentPrefix = path || '/';
  selected = null;
  renderTree();
  setText(detailPath, currentPrefix);
  setText(detailLabel, T('Select a node to inspect'));
  propertyVlist = detailsRows(propertyList, [], function () {}, propertyVlist, 'on_property_activate');
  methodVlist = detailsRows(methodList, [], function () {}, methodVlist, 'on_method_activate');
  channelVlist = detailsRows(channelList, [], function () {}, channelVlist, 'on_channel_activate');
}

function reload() {
  try {
    allEntries = callNative('busm.list', '/');
    renderTree();
    refreshEvents();
  } catch (error) {
    allEntries = [];
    setText(detailLabel, T('Could not list objects') + ': ' + errorText(error));
  }
}

on('on_up', function () { browse(parentPath(currentPrefix)); });
on('on_refresh', function () {
  try { callNative('busm.refresh'); reload(); snackbar('Bus tree refreshed', 1400); }
  catch (error) { setText(detailLabel, T('Could not list objects') + ': ' + errorText(error)); }
});
on('on_clear_events', function () {
  try { callNative('busm.clear_events'); refreshEvents(); } catch (error) {}
});
on('on_vlist_activate', function (event) {
  const row = visibleRows[Number(event && event.user_data)];
  if (!row) return;
  if (row.kind === 'directory') browse(row.path); else inspect(row.entry);
});
on('on_property_activate', function (event) {
  const row = fallbackPropertyRows[Number(event && event.user_data)];
  if (row) editProperty(row.property);
});
on('on_method_activate', function (event) {
  const row = fallbackMethodRows[Number(event && event.user_data)];
  if (row) callMethod(row.method);
});
on('on_channel_activate', function (event) {
  const row = fallbackChannelRows[Number(event && event.user_data)];
  if (row) toggleChannel(row.channel);
});
on('on_bus_event', function () { refreshEvents(); });
on('on_filter', function () { renderTree(); });

if (Ui && Ui.shortcut) {
  Ui.shortcut('Ctrl+R', function () { callNative('busm.refresh'); reload(); });
  Ui.shortcut('Ctrl+L', function () { if (Ui.focus) Ui.focus(filterInput); });
}
if (Ui && Ui.keys) {
  Ui.keys(filterInput, function (event) {
    if (event && event.code === 'Enter') renderTree();
  });
  Ui.keys(nodeList, function (event) {
    if (event && event.code === 'Enter' && nodeVlist && nodeVlist.list) {
      const selection = nodeVlist.list.selection();
      if (selection && visibleRows[selection.index]) {
        const row = visibleRows[selection.index];
        if (row.kind === 'directory') browse(row.path); else inspect(row.entry);
      }
    }
  });
}
if (App && App.on) {
  App.on('hidden', function () { appVisible = false; });
  App.on('close', function () { appVisible = false; });
  App.on('newargs', function (args) {
    if (args && args.filter) setText(filterInput, args.filter);
    reload();
  });
  App.on('visible', function () { appVisible = true; reload(); });
}

if (App && App.args) {
  const initialArgs = App.args();
  if (initialArgs && initialArgs.filter) setText(filterInput, initialArgs.filter);
}
reload();
