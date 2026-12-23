// Shared page helpers. Each page module registers one renderer here.

(function () {
  const pages = {};
  const handlers = {};
  let sequence = 0;
  let inputApply = null;
  let inputCancel = null;

  function text(msg) {
    return typeof tr === 'function' ? tr(msg) : msg;
  }

  function register(id, title, render) {
    pages[id] = { title: title, render: render };
  }

  function clear() {
    sys.call('ui.clear', sys.call('ui.find', 'page_list'));
    for (const key in handlers) delete handlers[key];
    inputApply = null;
    inputCancel = null;
    sys.call('ui.visible', sys.call('ui.find', 'page_input'), false);
    sys.call('ui.visible', sys.call('ui.find', 'page_input_actions'), false);
  }

  function row(label, supporting, callback) {
    const list = sys.call('ui.find', 'page_list');
    const object = sys.call('ui.create', list, 'm3_list_item', 'row_' + (++sequence));
    let value = text(label);
    if (supporting) value += '\n' + text(supporting);
    sys.call('ui.text', object, value);
    try { ui.a11y(object, { label: text(label), role: 'button', state: 'enabled' }); }
    catch (e) {}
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
      activate: function (row) { if (activate) activate(items[row.index], row.index); }
    });
  }

  function dialog(spec, callback) {
    return ui.dialog(spec, callback);
  }

  function showInput(label, value, apply, cancel, password) {
    const field = sys.call('ui.find', 'page_input');
    sys.call('ui.text', field, value || '');
    sys.call('ui.text', field, value || '');
    sys.call('ui.placeholder', field, text(label));
    inputApply = apply;
    inputCancel = cancel || null;
    sys.call('ui.visible', field, true);
    sys.call('ui.visible', sys.call('ui.find', 'page_input_actions'), true);
    if (password) sys.call('ui.class', field, 'secure-input');
    try { sys.call('ui.focus', field); } catch (e) {}
  }

  function hideInput() {
    inputApply = null;
    inputCancel = null;
    sys.call('ui.visible', sys.call('ui.find', 'page_input'), false);
    sys.call('ui.visible', sys.call('ui.find', 'page_input_actions'), false);
  }

  function inputValue() {
    return sys.call('ui.text', sys.call('ui.find', 'page_input')) || '';
  }

  function snapshot() {
    try { return sys.call('settings.snapshot') || {}; } catch (e) { return {}; }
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
    input: showInput,
    hideInput: hideInput,
    inputValue: inputValue,
    snapshot: snapshot,
    refresh: refresh,
    open: open,
    setInt: setInt,
    setBool: setBool,
    fail: fail,
    inputApply: function (value) { if (inputApply) inputApply(value); },
    inputCancel: function () { if (inputCancel) inputCancel(); }
  };
}());
