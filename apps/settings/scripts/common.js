// Shared page helpers. Each page module registers one renderer here.

(function () {
  const pages = {};
  const handlers = {};
  let sequence = 0;
  let openDialogs = 0;
  let keypadHandler = null;

  function text(msg) {
    return tr(msg);
  }

  function register(id, title, render) {
    pages[id] = { title: title, render: render };
  }

  function clear() {
    sys.call('ui.clear', sys.call('ui.find', 'page_list'));
    for (const key in handlers) delete handlers[key];
    keypadHandler = null;
    sys.call('ui.visible', sys.call('ui.find', 'keypad'), false);
  }

  function row(label, supporting, callback) {
    const list = sys.call('ui.find', 'page_list');
    const object = sys.call('ui.create', list, 'm3_list_item', 'row_' + (++sequence));
    let value = text(label);
    if (supporting) value += '\n' + text(supporting);
    sys.call('ui.text', object, value);
    ui.a11y(object, { label: text(label), role: 'button', state: 'enabled' });
    if (callback) {
      const id = 'h_' + (++sequence);
      handlers[id] = callback;
      sys.call('ui.listen', object, 'clicked', 'on_page_action', id);
    }
    return object;
  }

  function section(label) {
    row(label, null, null);
  }

  function action(label, callback, supporting) {
    return row(label, supporting, callback);
  }

  function choice(label, selected, callback, supporting) {
    return row((selected ? '✓ ' : '') + label, supporting, callback);
  }

  function virtual(items, bind, activate) {
    const list = sys.call('ui.find', 'page_list');
    return sys.call('ui.vlist', list, {
      count: items.length,
      bind: function (row) {
        const value = bind(items[row.index], row.index) || {};
        return {
          label: value.label || '', detail: value.detail || '',
          icon: value.icon || '', enabled: value.enabled !== false,
          selected: !!value.selected, indent: value.indent || 0
        };
      },
      activate: function (row) { if (activate) activate(items[row.index], row.index); },
      rowHeight: 56
    });
  }

  function dialog(spec, callback) {
    openDialogs++;
    let answered = false;
    try {
      return ui.dialog(spec, function (result) {
        if (!answered) {
          answered = true;
          openDialogs--;
        }
        callback(result);
      });
    } catch (e) {
      openDialogs--;
      throw e;
    }
  }

  function keypad(sign, handler, submitLabel) {
    keypadHandler = handler;
    sys.call('ui.visible', sys.call('ui.find', 'keypad'), true);
    sys.call('ui.visible', sys.call('ui.find', 'key_sign'), !!sign);
    if (submitLabel)
      sys.call('ui.text', sys.call('ui.find', 'keypad_submit'), text(submitLabel));
  }

  function keypadPress(value) {
    if (keypadHandler) keypadHandler(value);
  }

  function snapshot() {
    return sys.call('settings.snapshot') || {};
  }

  function refresh() {
    if (typeof settingsRefresh === 'function') settingsRefresh();
    return snapshot();
  }

  function open(id) {
    if (typeof settingsNavigate === 'function') settingsNavigate(id);
  }

  function setInt(key, value) { sys.call('settings.set_int', key, value); }
  function setBool(key, value) { sys.call('settings.set_bool', key, !!value); }
  function fail(message) { sys.call('ui.snackbar', text(message), 2200); }

  globalThis.settings = {
    pages: pages,
    handlers: handlers,
    text: text,
    register: register,
    clear: clear,
    row: row,
    section: section,
    action: action,
    choice: choice,
    virtual: virtual,
    dialog: dialog,
    keypad: keypad,
    keypadPress: keypadPress,
    snapshot: snapshot,
    refresh: refresh,
    open: open,
    setInt: setInt,
    setBool: setBool,
    fail: fail,
    dialogActive: function () { return openDialogs !== 0; },
  };
}());
