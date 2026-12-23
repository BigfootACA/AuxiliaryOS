// SPDX-License-Identifier: LGPL-3.0-or-later
// Compatibility prelude; xml-fw's native prelude wins when present.
(function (g) {
  if (typeof g.tr !== 'function') g.tr = function (text) { return text; };
  if (!g.ui || typeof g.ui !== 'object') {
    g.ui = {
      find: function (name) { return sys.call('ui.find', name); },
      text: function (handle, value) {
        return arguments.length > 1 ? sys.call('ui.text', handle, value) :
          sys.call('ui.text', handle);
      },
      value: function (handle, value) {
        return arguments.length > 1 ? sys.call('ui.value', handle, value) :
          sys.call('ui.value', handle);
      },
      clear: function (handle) { return sys.call('ui.clear', handle); },
      create: function (parent, kind, name) {
        return sys.call('ui.create', parent, kind, name);
      },
      remove: function (handle) { return sys.call('ui.remove', handle); },
      listen: function (handle, trigger, callback, data) {
        return sys.call('ui.listen', handle, trigger, callback, data);
      },
      on: function (name, callback) { return sys.call('ui.on', name, callback); },
      focus: function (handle) { return sys.call('ui.focus', handle); },
      enabled: function (handle, value) {
        return arguments.length > 1 ? sys.call('ui.enabled', handle, value) :
          sys.call('ui.enabled', handle);
      },
      snackbar: function (text, timeout) {
        return sys.call('ui.snackbar', text, timeout);
      }
    };
  }
  if (!g.app || typeof g.app !== 'object') {
    g.app = {
      args: function () { return []; },
      on: function () { return null; },
      launch: function (id, args) { return sys.call('app.launch', id, args); }
    };
  }
  if (!g.nav || typeof g.nav !== 'object') {
    g.nav = {
      push: function (view, params) { return sys.call('nav.push', view, params); },
      pop: function () { return sys.call('nav.pop'); },
      replace: function (view, params) {
        return sys.call('nav.replace', view, params);
      },
      on: function (name, callback) { return sys.call('nav.on', name, callback); }
    };
  }
})(typeof globalThis === 'object' ? globalThis : this);

